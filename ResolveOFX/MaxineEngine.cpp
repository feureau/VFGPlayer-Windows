#include "MaxineEngine.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <cuda_runtime.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

extern void LaunchCopyRGBA32F(void* stream, int width, int height, const float* src, int srcRowBytes, float* dst, int dstRowBytes);
extern void LaunchPackRGBA32FToRGB10A2(void* stream, int width, int height, const float* srcRGBA, int srcRowBytes, uint32_t* dstRGB10A2, float rangeLo, float rangeHi);
extern void LaunchUnpackRGB10A2ToRGBA32F(void* stream, int width, int height, const uint32_t* srcRGB10A2, const float* src0RGBA, int src0RowBytes, const float* src1RGBA, int src1RowBytes, float alpha, float rangeLo, float rangeHi, float* dstRGBA, int dstRowBytes);
extern void LaunchDetectCut(void* stream, int w, int h, const float* a, int aRowBytes, const float* b, int bRowBytes, float sensitivity, FrameProbeResult* d_out);

namespace {

constexpr uint32_t kNvcvFmtRGB10A2 = 13;
constexpr uint32_t kNvcvCompU10 = 11;
constexpr uint32_t kNvcvLayoutChunky = 0;
constexpr uint32_t kNvcvMemGpu = 1;
constexpr uint32_t kNvcvAlign1 = 1;
constexpr size_t kMaxCacheSlots = 3;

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

void MaxineEngine::DestroySlot(Slot& slot) {
    if (slot.inferenceStream) {
        cudaStreamSynchronize(slot.inferenceStream);
    }
    if (slot.effect && fnNvVFX_DestroyEffect_) {
        fnNvVFX_DestroyEffect_(slot.effect);
    }
    slot.effect = nullptr;
    if (slot.ready) {
        cudaEventDestroy(slot.ready);
        slot.ready = nullptr;
    }
    if (slot.inferenceStream) {
        cudaStreamDestroy(slot.inferenceStream);
        slot.inferenceStream = nullptr;
    }
    if (slot.d_src0) { cudaFree(slot.d_src0); slot.d_src0 = nullptr; }
    if (slot.d_src1) { cudaFree(slot.d_src1); slot.d_src1 = nullptr; }
    if (slot.d_dst)  { cudaFree(slot.d_dst);  slot.d_dst = nullptr; }
}

void MaxineEngine::Release() {
    std::lock_guard<std::mutex> lock(mu_);
    for (auto& slot : slots_) {
        DestroySlot(*slot);
    }
    slots_.clear();
    if (probeReady_) { cudaEventDestroy(probeReady_); probeReady_ = nullptr; }
    if (probeStream_) { cudaStreamDestroy(probeStream_); probeStream_ = nullptr; }
    if (d_probe_) { cudaFree(d_probe_); d_probe_ = nullptr; }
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

    if (!d_probe_) {
        if (cudaMalloc(&d_probe_, sizeof(FrameProbeResult)) != cudaSuccess ||
            cudaStreamCreateWithFlags(&probeStream_, cudaStreamNonBlocking) != cudaSuccess ||
            cudaEventCreateWithFlags(&probeReady_, cudaEventDisableTiming) != cudaSuccess) {
            if (errOut) *errOut = "Failed to initialize CUDA probe resources.";
            return false;
        }
    }

    libsLoaded_ = true;
    return true;
}

MaxineEngine::Slot* MaxineEngine::GetOrCreateSlot(int width, int height, int quality, std::string* errOut) {
    for (auto& s : slots_) {
        if (s->width == width && s->height == height && s->quality == quality) {
            s->lastUsedTick = ++useTick_;
            return s.get();
        }
    }

    if (slots_.size() >= kMaxCacheSlots) {
        auto oldest = std::min_element(
            slots_.begin(), slots_.end(),
            [](const std::unique_ptr<Slot>& a, const std::unique_ptr<Slot>& b) {
                return a->lastUsedTick < b->lastUsedTick;
            });
        if (oldest != slots_.end()) {
            DestroySlot(**oldest);
            slots_.erase(oldest);
        }
    }

    auto slot = std::make_unique<Slot>();
    slot->width = width;
    slot->height = height;
    slot->quality = quality;
    slot->lastUsedTick = ++useTick_;

    const size_t pixels = static_cast<size_t>(width) * static_cast<size_t>(height);
    const size_t bytes = pixels * sizeof(uint32_t);
    if (cudaMalloc(&slot->d_src0, bytes) != cudaSuccess ||
        cudaMalloc(&slot->d_src1, bytes) != cudaSuccess ||
        cudaMalloc(&slot->d_dst, bytes) != cudaSuccess) {
        DestroySlot(*slot);
        if (errOut) *errOut = "cudaMalloc failed for RGB10A2 buffers.";
        return nullptr;
    }

    if (fnNvVFX_CreateEffect_("VideoFrameGeneration", &slot->effect) != 0 || !slot->effect) {
        DestroySlot(*slot);
        if (errOut) *errOut = "NvVFX_CreateEffect(VideoFrameGeneration) failed.";
        return nullptr;
    }

    if (cudaStreamCreateWithFlags(&slot->inferenceStream, cudaStreamNonBlocking) != cudaSuccess ||
        cudaEventCreateWithFlags(&slot->ready, cudaEventDisableTiming) != cudaSuccess ||
        fnNvVFX_SetCudaStream_(slot->effect, "CudaStream", slot->inferenceStream) != 0) {
        DestroySlot(*slot);
        if (errOut) *errOut = "Could not bind Maxine inference stream.";
        return nullptr;
    }

    const int32_t pitch = width * 4;
    if (fnNvCVImage_Init_(&slot->im0, width, height, pitch, slot->d_src0, kNvcvFmtRGB10A2, kNvcvCompU10, kNvcvLayoutChunky, kNvcvMemGpu, kNvcvAlign1) != 0 ||
        fnNvCVImage_Init_(&slot->im1, width, height, pitch, slot->d_src1, kNvcvFmtRGB10A2, kNvcvCompU10, kNvcvLayoutChunky, kNvcvMemGpu, kNvcvAlign1) != 0 ||
        fnNvCVImage_Init_(&slot->imd, width, height, pitch, slot->d_dst, kNvcvFmtRGB10A2, kNvcvCompU10, kNvcvLayoutChunky, kNvcvMemGpu, kNvcvAlign1) != 0) {
        DestroySlot(*slot);
        if (errOut) *errOut = "NvCVImage_Init(RGB10A2) failed.";
        return nullptr;
    }

    int rc = 0;
    rc |= fnNvVFX_SetImage_(slot->effect, "SrcImage0", &slot->im0);
    rc |= fnNvVFX_SetImage_(slot->effect, "SrcImage1", &slot->im1);
    rc |= fnNvVFX_SetU32_(slot->effect, "InputWidth", static_cast<uint32_t>(width));
    rc |= fnNvVFX_SetU32_(slot->effect, "InputHeight", static_cast<uint32_t>(height));
    rc |= fnNvVFX_SetU32_(slot->effect, "Mode", static_cast<uint32_t>(quality));
    rc |= fnNvVFX_SetU32_(slot->effect, "AutomaticShotChangeDetectionEnabled", 0u);
    if (rc != 0) {
        DestroySlot(*slot);
        if (errOut) *errOut = "NvVFX parameter setup failed before Load.";
        return nullptr;
    }

    if (fnNvVFX_Load_(slot->effect) != 0) {
        DestroySlot(*slot);
        if (errOut) *errOut = "NvVFX_Load failed.";
        return nullptr;
    }

    if (fnNvVFX_SetImage_(slot->effect, "DstImage0", &slot->imd) != 0) {
        DestroySlot(*slot);
        if (errOut) *errOut = "NvVFX_SetImage(DstImage0) failed.";
        return nullptr;
    }

    Slot* ptr = slot.get();
    slots_.push_back(std::move(slot));
    return ptr;
}

bool MaxineEngine::FramesIdenticalCUDA(
    void* cudaStream,
    int width,
    int height,
    const float* d_a,
    int aRowBytes,
    const float* d_b,
    int bRowBytes)
{
    if (!d_a || !d_b || width <= 0 || height <= 0) return false;
    if (d_a == d_b) return true;
    if (aRowBytes <= 0) aRowBytes = width * 16;
    if (bRowBytes <= 0) bRowBytes = width * 16;

    std::lock_guard<std::mutex> lock(mu_);
    std::string err;
    if (!EnsureLoaded(&err) || !d_probe_ || !probeStream_ || !probeReady_) return false;

    if (cudaEventRecord(probeReady_, static_cast<cudaStream_t>(cudaStream)) != cudaSuccess ||
        cudaStreamWaitEvent(probeStream_, probeReady_, 0) != cudaSuccess) {
        return false;
    }

    LaunchDetectCut(probeStream_, width, height, d_a, aRowBytes, d_b, bRowBytes, 0.5f, d_probe_);
    FrameProbeResult res{};
    if (cudaGetLastError() != cudaSuccess ||
        cudaMemcpyAsync(&res, d_probe_, sizeof(res), cudaMemcpyDeviceToHost, probeStream_) != cudaSuccess ||
        cudaStreamSynchronize(probeStream_) != cudaSuccess) {
        return false;
    }
    return (res.flags & 2u) != 0;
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
    bool currentIsRight,
    float cutSensitivity,
    int in0RowBytes,
    int in1RowBytes,
    int outRowBytes,
    double timelineTime)
{
    if (in0RowBytes <= 0) in0RowBytes = width * 16;
    if (in1RowBytes <= 0) in1RowBytes = width * 16;
    if (outRowBytes <= 0) outRowBytes = width * 16;

    std::lock_guard<std::mutex> lock(mu_);
    if (!EnsureLoaded(errOut)) return false;
    Slot* slot = GetOrCreateSlot(width, height, quality, errOut);
    if (!slot) return false;

    const auto stream = slot->inferenceStream;
    auto check = [errOut](cudaError_t status) {
        if (status == cudaSuccess) return true;
        if (errOut) *errOut = cudaGetErrorString(status);
        return false;
    };
    if (!check(cudaEventRecord(slot->ready, static_cast<cudaStream_t>(cudaStream))) ||
        !check(cudaStreamWaitEvent(stream, slot->ready, 0))) {
        return false;
    }

    if (shotChange) {
        LaunchCopyRGBA32F(
            stream, width, height,
            currentIsRight ? d_in1 : d_in0,
            currentIsRight ? in1RowBytes : in0RowBytes,
            d_out, outRowBytes);
        return check(cudaGetLastError()) && check(cudaStreamSynchronize(stream));
    }

    LaunchDetectCut(stream, width, height, d_in0, in0RowBytes, d_in1, in1RowBytes, cutSensitivity, d_probe_);
    FrameProbeResult probe{};
    if (!check(cudaGetLastError()) ||
        !check(cudaMemcpyAsync(&probe, d_probe_, sizeof(probe), cudaMemcpyDeviceToHost, stream)) ||
        !check(cudaStreamSynchronize(stream))) {
        return false;
    }

    const bool isCut = autoShotChange && ((probe.flags & 1u) != 0);
    const bool isIdentical = (probe.flags & 2u) != 0;
    if (isCut || isIdentical) {
        LaunchCopyRGBA32F(
            stream, width, height,
            currentIsRight ? d_in1 : d_in0,
            currentIsRight ? in1RowBytes : in0RowBytes,
            d_out, outRowBytes);
        return check(cudaGetLastError()) && check(cudaStreamSynchronize(stream));
    }

    float rangeLo = 0.0f;
    float rangeHi = 1.0f;
    if (probe.minVal < 0.0f || probe.maxVal > 1.0f) {
        rangeLo = std::clamp(probe.minVal < 0.0f ? probe.minVal * 1.05f : 0.0f, -2.0f, 0.0f);
        rangeHi = std::clamp(probe.maxVal > 1.0f ? probe.maxVal * 1.05f : 1.0f, 1.0f, 16.0f);
    }

    LaunchPackRGBA32FToRGB10A2(stream, width, height, d_in0, in0RowBytes, slot->d_src0, rangeLo, rangeHi);
    LaunchPackRGBA32FToRGB10A2(stream, width, height, d_in1, in1RowBytes, slot->d_src1, rangeLo, rangeHi);

    const int rcMult = fnNvVFX_SetU32_(slot->effect, "FrameMultiplier", 0);
    const int rcShot = fnNvVFX_SetU32_(slot->effect, "ShotChange", 0u);
    const int rcT = fnNvVFX_SetF32_(slot->effect, "Timestep", timestep);
    const int rcRun = fnNvVFX_Run_(slot->effect, 0);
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

    LaunchUnpackRGB10A2ToRGBA32F(
        stream, width, height, slot->d_dst,
        d_in0, in0RowBytes, d_in1, in1RowBytes,
        timestep, rangeLo, rangeHi, d_out, outRowBytes);
    return check(cudaStreamSynchronize(stream)) && check(cudaGetLastError());
}
