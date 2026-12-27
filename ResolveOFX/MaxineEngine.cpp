#include "MaxineEngine.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <cuda_runtime.h>

#include <algorithm>
#include <cstring>
#include <vector>

extern void LaunchPackRGBA32FToRGB10A2(void* stream, int width, int height, const float* srcRGBA, uint32_t* dstRGB10A2);
extern void LaunchUnpackRGB10A2ToRGBA32F(void* stream, int width, int height, const uint32_t* srcRGB10A2, const float* src0RGBA, const float* src1RGBA, float alpha, float* dstRGBA);

extern void LaunchDetectCut(void*, int, int, const float*, const float*, uint32_t*);
namespace {

constexpr uint32_t kNvcvFmtRGB10A2 = 13;
constexpr uint32_t kNvcvCompU10 = 11;
constexpr uint32_t kNvcvLayoutChunky = 0;
constexpr uint32_t kNvcvMemGpu = 1;
constexpr uint32_t kNvcvAlign1 = 1;

std::wstring GetCurrentModuleDir() {
    HMODULE hm = nullptr;
    if (!GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&GetCurrentModuleDir),
            &hm)) {
        return L"";
    }
    wchar_t buf[MAX_PATH] = {};
    DWORD len = GetModuleFileNameW(hm, buf, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) return L"";
    std::wstring path(buf, len);
    size_t pos = path.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? L"" : path.substr(0, pos);
}

bool DirExists(const std::wstring& dir) {
    if (dir.empty()) return false;
    DWORD attr = GetFileAttributesW(dir.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring FindMaxineLibsDir() {
    std::wstring modDir = GetCurrentModuleDir();
    if (!modDir.empty()) {
        std::wstring bundled = modDir + L"\\nvvfx_libs";
        if (DirExists(bundled)) return bundled;
    }

    wchar_t envBuf[1024] = {};
    DWORD envLen = GetEnvironmentVariableW(L"MAXINE_VFG_LIBS", envBuf, 1024);
    if (envLen > 0 && envLen < 1024) {
        std::wstring envDir(envBuf, envLen);
        if (DirExists(envDir)) return envDir;
    }

    wchar_t localApp[MAX_PATH] = {};
    DWORD appLen = GetEnvironmentVariableW(L"LOCALAPPDATA", localApp, MAX_PATH);
    if (appLen > 0 && appLen < MAX_PATH) {
        std::wstring pyRoot = std::wstring(localApp, appLen) + L"\\Programs\\Python";
        WIN32_FIND_DATAW fd = {};
        HANDLE hFind = FindFirstFileW((pyRoot + L"\\Python3*").c_str(), &fd);
        if (hFind != INVALID_HANDLE_VALUE) {
            do {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                    std::wstring candidate = pyRoot + L"\\" + fd.cFileName + L"\\Lib\\site-packages\\nvvfx\\libs";
                    if (DirExists(candidate)) {
                        FindClose(hFind);
                        return candidate;
                    }
                }
            } while (FindNextFileW(hFind, &fd));
            FindClose(hFind);
        }
    }
    return L"";
}

std::vector<std::wstring> ListDllsWithPrefix(const std::wstring& dir, const std::wstring& prefix) {
    std::vector<std::wstring> out;
    WIN32_FIND_DATAW fd = {};
    HANDLE hFind = FindFirstFileW((dir + L"\\" + prefix + L"*.dll").c_str(), &fd);
    if (hFind != INVALID_HANDLE_VALUE) {
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
                out.emplace_back(fd.cFileName);
            }
        } while (FindNextFileW(hFind, &fd));
        FindClose(hFind);
    }
    std::sort(out.begin(), out.end());
    return out;
}

HMODULE LoadDllFromDir(const std::wstring& dir, const std::wstring& name) {
    std::wstring full = dir + L"\\" + name;
    return LoadLibraryExW(full.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
}

}  // namespace

MaxineEngine& MaxineEngine::Instance() {
    static MaxineEngine inst;
    return inst;
}

MaxineEngine::~MaxineEngine() {
    Release();
}

void MaxineEngine::ReleaseEffectLocked() {
    if (inferenceStream_) cudaStreamSynchronize(inferenceStream_);
    if (effect_ && fnNvVFX_DestroyEffect_) {
        fnNvVFX_DestroyEffect_(effect_);
    }
    effect_ = nullptr;
    if (ready_) { cudaEventDestroy(ready_); ready_ = nullptr; }
    if (inferenceStream_) { cudaStreamDestroy(inferenceStream_); inferenceStream_ = nullptr; }
    cfgWidth_ = 0;
    cfgHeight_ = 0;
    cfgQuality_ = -1;

    if (d_src0_) { cudaFree(d_src0_); d_src0_ = nullptr; }
    if (d_src1_) { cudaFree(d_src1_); d_src1_ = nullptr; }
    if (d_dst_)  { cudaFree(d_dst_);  d_dst_ = nullptr; }
    allocPixels_ = 0;
}

void MaxineEngine::Release() {
    std::lock_guard<std::mutex> lock(mu_);
    ReleaseEffectLocked();
}

bool MaxineEngine::EnsureLoaded(std::string* errOut) {
    if (libsLoaded_) return true;

    std::wstring dir = FindMaxineLibsDir();
    if (dir.empty()) {
        if (errOut) *errOut = "Could not locate Maxine nvvfx_libs directory.";
        return false;
    }

    for (const auto& dll : ListDllsWithPrefix(dir, L"cudart")) LoadDllFromDir(dir, dll);
    for (const auto& dll : ListDllsWithPrefix(dir, L"cublas")) LoadDllFromDir(dir, dll);
    for (const auto& dll : ListDllsWithPrefix(dir, L"npp")) LoadDllFromDir(dir, dll);

    HMODULE hNvcv = LoadDllFromDir(dir, L"NVCVImage.dll");
    LoadDllFromDir(dir, L"nvngxruntime.dll");
    HMODULE hVfx = LoadDllFromDir(dir, L"NVVideoEffects.dll");
    for (const auto& dll : ListDllsWithPrefix(dir, L"nvVFX")) LoadDllFromDir(dir, dll);

    if (!hNvcv || !hVfx) {
        if (errOut) *errOut = "Failed to load NVCVImage.dll or NVVideoEffects.dll.";
        return false;
    }

    fnNvCVImage_Init_ = reinterpret_cast<decltype(fnNvCVImage_Init_)>(GetProcAddress(hNvcv, "NvCVImage_Init"));
    fnNvVFX_CreateEffect_ = reinterpret_cast<decltype(fnNvVFX_CreateEffect_)>(GetProcAddress(hVfx, "NvVFX_CreateEffect"));
    fnNvVFX_DestroyEffect_ = reinterpret_cast<decltype(fnNvVFX_DestroyEffect_)>(GetProcAddress(hVfx, "NvVFX_DestroyEffect"));
    fnNvVFX_SetU32_ = reinterpret_cast<decltype(fnNvVFX_SetU32_)>(GetProcAddress(hVfx, "NvVFX_SetU32"));
    fnNvVFX_SetF32_ = reinterpret_cast<decltype(fnNvVFX_SetF32_)>(GetProcAddress(hVfx, "NvVFX_SetF32"));
    fnNvVFX_SetImage_ = reinterpret_cast<decltype(fnNvVFX_SetImage_)>(GetProcAddress(hVfx, "NvVFX_SetImage"));
    fnNvVFX_SetCudaStream_ = reinterpret_cast<decltype(fnNvVFX_SetCudaStream_)>(GetProcAddress(hVfx, "NvVFX_SetCudaStream"));
    fnNvVFX_Load_ = reinterpret_cast<decltype(fnNvVFX_Load_)>(GetProcAddress(hVfx, "NvVFX_Load"));
    fnNvVFX_Run_ = reinterpret_cast<decltype(fnNvVFX_Run_)>(GetProcAddress(hVfx, "NvVFX_Run"));

    if (!fnNvCVImage_Init_ || !fnNvVFX_CreateEffect_ || !fnNvVFX_DestroyEffect_ ||
        !fnNvVFX_SetU32_ || !fnNvVFX_SetF32_ || !fnNvVFX_SetImage_ ||
        !fnNvVFX_SetCudaStream_ || !fnNvVFX_Load_ || !fnNvVFX_Run_) {
        if (errOut) *errOut = "Missing required NvVFX / NvCVImage exports.";
        return false;
    }

    libsLoaded_ = true;
    return true;
}

bool MaxineEngine::EnsureConfigured(int width, int height, int quality, std::string* errOut) {
    if (effect_ && cfgWidth_ == width && cfgHeight_ == height &&
        cfgQuality_ == quality) {
        return true;
    }

    ReleaseEffectLocked();

    const size_t pixels = static_cast<size_t>(width) * static_cast<size_t>(height);
    const size_t bytes = pixels * sizeof(uint32_t);
    if (cudaMalloc(&d_src0_, bytes) != cudaSuccess ||
        cudaMalloc(&d_src1_, bytes) != cudaSuccess ||
        cudaMalloc(&d_dst_, bytes) != cudaSuccess) {
        ReleaseEffectLocked();
        if (errOut) *errOut = "cudaMalloc failed for RGB10A2 buffers.";
        return false;
    }
    allocPixels_ = pixels;

    if (fnNvVFX_CreateEffect_("VideoFrameGeneration", &effect_) != 0 || !effect_) {
        ReleaseEffectLocked();
        if (errOut) *errOut = "NvVFX_CreateEffect(VideoFrameGeneration) failed.";
        return false;
    }

    // Changing the bound stream after Load invalidates this Maxine effect.
    if (cudaStreamCreateWithFlags(&inferenceStream_, cudaStreamNonBlocking) != cudaSuccess ||
        cudaEventCreateWithFlags(&ready_, cudaEventDisableTiming) != cudaSuccess ||
        fnNvVFX_SetCudaStream_(effect_, "CudaStream", inferenceStream_) != 0) {
        ReleaseEffectLocked();
        if (errOut) *errOut = "Could not bind Maxine inference stream.";
        return false;
    }

    im0_ = {};
    im1_ = {};
    imd_ = {};
    const int32_t pitch = width * 4;
    if (fnNvCVImage_Init_(&im0_, width, height, pitch, d_src0_, kNvcvFmtRGB10A2, kNvcvCompU10, kNvcvLayoutChunky, kNvcvMemGpu, kNvcvAlign1) != 0 ||
        fnNvCVImage_Init_(&im1_, width, height, pitch, d_src1_, kNvcvFmtRGB10A2, kNvcvCompU10, kNvcvLayoutChunky, kNvcvMemGpu, kNvcvAlign1) != 0 ||
        fnNvCVImage_Init_(&imd_, width, height, pitch, d_dst_, kNvcvFmtRGB10A2, kNvcvCompU10, kNvcvLayoutChunky, kNvcvMemGpu, kNvcvAlign1) != 0) {
        ReleaseEffectLocked();
        if (errOut) *errOut = "NvCVImage_Init(RGB10A2) failed.";
        return false;
    }

    int rc = 0;
    rc |= fnNvVFX_SetImage_(effect_, "SrcImage0", &im0_);
    rc |= fnNvVFX_SetImage_(effect_, "SrcImage1", &im1_);
    rc |= fnNvVFX_SetU32_(effect_, "InputWidth", static_cast<uint32_t>(width));
    rc |= fnNvVFX_SetU32_(effect_, "InputHeight", static_cast<uint32_t>(height));
    rc |= fnNvVFX_SetU32_(effect_, "Mode", static_cast<uint32_t>(quality));
    rc |= fnNvVFX_SetU32_(effect_, "AutomaticShotChangeDetectionEnabled", 0u);
    if (rc != 0) {
        ReleaseEffectLocked();
        if (errOut) *errOut = "NvVFX parameter setup failed before Load.";
        return false;
    }

    if (fnNvVFX_Load_(effect_) != 0) {
        ReleaseEffectLocked();
        if (errOut) *errOut = "NvVFX_Load failed.";
        return false;
    }

    if (fnNvVFX_SetImage_(effect_, "DstImage0", &imd_) != 0) {
        ReleaseEffectLocked();
        if (errOut) *errOut = "NvVFX_SetImage(DstImage0) failed.";
        return false;
    }

    cfgWidth_ = width;
    cfgHeight_ = height;
    cfgQuality_ = quality;
    return true;
}

bool MaxineEngine::InterpolateRGBA32F(
    void* cudaStream,
    int width,
    int height,
    int quality,
    bool autoShotChange,
    float timestep,
    bool shotChange,
    const float* d_in0,
    const float* d_in1,
    float* d_out,
    std::string* errOut,
    bool currentIsRight)
{
    std::lock_guard<std::mutex> lock(mu_);
    if (!EnsureLoaded(errOut)) return false;
    if (!EnsureConfigured(width, height, quality, errOut)) return false;

    // The engine owns one set of scratch surfaces. Resolve can use different
    // streams across requests, so finish their last use before releasing mu_.
    const auto stream = inferenceStream_;
    auto check = [errOut](cudaError_t status) {
        if (status == cudaSuccess) return true;
        if (errOut) *errOut = cudaGetErrorString(status);
        return false;
    };
    if (!check(cudaEventRecord(ready_, static_cast<cudaStream_t>(cudaStream))) ||
        !check(cudaStreamWaitEvent(stream, ready_, 0))) return false;
    uint32_t cut = 0;
    if (autoShotChange && !shotChange) {
        // d_dst_ is unused until inference. Only the decision crosses to the CPU.
        LaunchDetectCut(stream, width, height, d_in0, d_in1, d_dst_);
        if (!check(cudaGetLastError()) ||
            !check(cudaMemcpyAsync(&cut, d_dst_, sizeof(cut), cudaMemcpyDeviceToHost, stream)) ||
            !check(cudaStreamSynchronize(stream))) return false;
    }
    if (cut || shotChange) {
        // Follow Timeline must preserve Resolve's exact current picture.
        // Retiming modes pass false to hold the earlier endpoint.
        return check(cudaMemcpyAsync(d_out, currentIsRight ? d_in1 : d_in0, size_t(width)*height*4*sizeof(float),
                                     cudaMemcpyDeviceToDevice, stream)) &&
               check(cudaStreamSynchronize(stream));
    }

    LaunchPackRGBA32FToRGB10A2(stream, width, height, d_in0, d_src0_);
    LaunchPackRGBA32FToRGB10A2(stream, width, height, d_in1, d_src1_);

    const int rcMult = fnNvVFX_SetU32_(effect_, "FrameMultiplier", 0);
    const int rcShot = fnNvVFX_SetU32_(effect_, "ShotChange", 0u);
    const int rcT = fnNvVFX_SetF32_(effect_, "Timestep", timestep);
    const int rcRun = fnNvVFX_Run_(effect_, 0);
    if (rcMult != 0 || rcShot != 0 || rcT != 0 || rcRun != 0) {
        cudaStreamSynchronize(stream);
        if (errOut) {
            *errOut = "NvVFX_Run failed (mult=" + std::to_string(rcMult) +
                      ", shot=" + std::to_string(rcShot) +
                      ", t=" + std::to_string(rcT) +
                      ", run=" + std::to_string(rcRun) + ").";
        }
        return false;
    }

    LaunchUnpackRGB10A2ToRGBA32F(stream, width, height, d_dst_, d_in0, d_in1, timestep, d_out);
    return check(cudaStreamSynchronize(stream)) && check(cudaGetLastError());
}
