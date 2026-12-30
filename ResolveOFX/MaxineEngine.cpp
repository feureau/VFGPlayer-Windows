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
extern void LaunchTracePair(void*, int, int, const float*, int, const float*, int, unsigned*);
extern void LaunchCompare(void*, int, int, const float*, int, const float*, int, unsigned*);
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
    std::scoped_lock lock(mu_, probeMutex_);
    if (d_changed_) { cudaFree(d_changed_); d_changed_ = nullptr; }
    for (auto& slot : slots_) {
        DestroySlot(*slot);
    }
    slots_.clear();
    if (probeReady_) { cudaEventDestroy(probeReady_); probeReady_ = nullptr; }
    if (probeStream_) { cudaStreamDestroy(probeStream_); probeStream_ = nullptr; }
    if (d_probe_) { cudaFree(d_probe_); d_probe_ = nullptr; }
}

bool MaxineEngine::LoadLibraries(std::string* errOut) {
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

bool MaxineEngine::EnsureLoaded(std::string* errOut) {
    if (!LoadLibraries(errOut)) return false;
    if (!d_probe_ && cudaMalloc(&d_probe_, sizeof(FrameProbeResult)) != cudaSuccess) {
        if (errOut) *errOut = "Failed to initialize CUDA probe resources.";
        return false;
    }
    return true;
}

MaxineEngine::Slot* MaxineEngine::GetOrCreateSlot(int width, int height, int quality, std::string* errOut, bool sdkCuts) {
    for (auto& s : slots_) {
        if (s->width == width && s->height == height && s->quality == quality && s->sdkCuts == sdkCuts) {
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
    slot->sdkCuts = sdkCuts;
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
    rc |= fnNvVFX_SetU32_(slot->effect, "AutomaticShotChangeDetectionEnabled", sdkCuts ? 1u : 0u);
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

extern void LaunchCutGrid(void*, int, int, const float*, int, const float*, int, float, FrameProbeResult*);

bool MaxineEngine::CutGridCUDA(void* stream, int w, int h, const float* a, int ar,
                               const float* b, int br, float sensitivity) {
    if (!a || !b || a==b || !ValidStride(w,h,ar) || !ValidStride(w,h,br)) return false;
    std::lock_guard<std::mutex> lock(mu_);
    if (!d_probe_ && cudaMalloc(&d_probe_,sizeof(FrameProbeResult))!=cudaSuccess) return false;
    FrameProbeResult probe{};
    LaunchCutGrid(stream,w,h,a,ar,b,br,sensitivity,d_probe_);
    auto st = static_cast<cudaStream_t>(stream);
    return cudaGetLastError()==cudaSuccess &&
        cudaMemcpyAsync(&probe,d_probe_,sizeof(probe),cudaMemcpyDeviceToHost,st)==cudaSuccess &&
        cudaStreamSynchronize(st)==cudaSuccess && (probe.flags & 1u);
}

bool MaxineEngine::FramesIdenticalCUDA(
    void* cudaStream,
    int width,
    int height,
    const float* d_a,
    int aRowBytes,
    const float* d_b,
    int bRowBytes, ComparisonTrace* trace)
{
    if (trace) trace->status = "invalid-buffer";
    if (!d_a || !d_b || !ValidStride(width,height,aRowBytes) || !ValidStride(width,height,bRowBytes)) return false;
    const bool sameBuffer = d_a == d_b && aRowBytes == bRowBytes;
    if (sameBuffer && !trace) {
        return true;
    }
    if (trace) trace->status = "cuda-probe-error";
    if (aRowBytes == 0) aRowBytes = width * 16;
    if (bRowBytes == 0) bRowBytes = width * 16;

    std::lock_guard<std::mutex> lock(probeMutex_);
    if ((!d_changed_ && cudaMalloc(&d_changed_, 5 * sizeof(unsigned)) != cudaSuccess) ||
        (!probeStream_ && cudaStreamCreateWithFlags(&probeStream_, cudaStreamNonBlocking) != cudaSuccess) ||
        (!probeReady_ && cudaEventCreateWithFlags(&probeReady_, cudaEventDisableTiming) != cudaSuccess))
        return false;

    if (cudaEventRecord(probeReady_, static_cast<cudaStream_t>(cudaStream)) != cudaSuccess ||
        cudaStreamWaitEvent(probeStream_, probeReady_, 0) != cudaSuccess) {
        return false;
    }

    const size_t bytes = (trace ? 5 : 1) * sizeof(unsigned);
    if (cudaMemsetAsync(d_changed_, 0, bytes, probeStream_) != cudaSuccess) return false;
    if (!sameBuffer) LaunchCompare(probeStream_, width, height, d_a, aRowBytes, d_b, bRowBytes, d_changed_);
    if (trace) LaunchTracePair(probeStream_, width, height, d_a, aRowBytes, d_b, bRowBytes, d_changed_);
    unsigned res[5]{};
    if (cudaGetLastError() != cudaSuccess ||
        cudaMemcpyAsync(res, d_changed_, bytes, cudaMemcpyDeviceToHost, probeStream_) != cudaSuccess ||
        cudaStreamSynchronize(probeStream_) != cudaSuccess) {
        return false;
    }
    if (trace) {
        trace->status = res[0] ? "different" : "equal";
        trace->current = res[1];

        trace->neighbor = res[2];
        std::memcpy(&trace->maxRGB, res + 3, sizeof(float));
        std::memcpy(&trace->maxAlpha, res + 4, sizeof(float));
    }
    return res[0] == 0;
}

void MaxineEngine::NotePassthrough(
    int width,
    int height,
    int quality,
    double timelineTime,
    uint64_t owner,
    bool sdkCuts)
{
    if (timelineTime <= -1e8) return;
    std::lock_guard<std::mutex> lock(mu_);
    for (auto& s : slots_) {
        if (s->width == width && s->height == height && s->quality == quality && s->sdkCuts == sdkCuts) {
            if (!s->resetPending && s->lastTime != -1e9 &&
                s->owner == owner && std::abs(timelineTime - s->lastTime - 1.) <= 1e-6) {
                s->lastTime = timelineTime;
            } else {
                s->lastTime = timelineTime;
                s->owner = owner;
                s->resetPending = true;
            }
            break;
        }
    }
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
    double timelineTime, uint64_t owner, const char** decision, bool sdkCuts)
{
    if (!d_in0 || !d_in1 || !d_out || !ValidStride(width,height,in0RowBytes) ||
        !ValidStride(width,height,in1RowBytes) || !ValidStride(width,height,outRowBytes)) {
        if (errOut) *errOut = "Invalid RGBA buffer or pitch.";
        return false;
    }
    if (in0RowBytes == 0) in0RowBytes = width * 16;
    if (in1RowBytes == 0) in1RowBytes = width * 16;
    if (outRowBytes == 0) outRowBytes = width * 16;

    std::lock_guard<std::mutex> lock(mu_);
    if (!EnsureLoaded(errOut)) return false;
    Slot* slot = GetOrCreateSlot(width, height, quality, errOut, sdkCuts);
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

    const bool reset = slot->resetPending || (slot->lastTime != -1e9 &&
        (slot->owner != owner || std::abs(timelineTime - slot->lastTime - 1.) > 1e-6));
    slot->resetPending = true; // holds, cuts and failed runs invalidate history
    if (shotChange) {
        if (decision) *decision = "force-cut";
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
        if (decision) *decision = isCut ? "scene-cut" : "identical";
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
        rangeLo = probe.minVal;
        rangeHi = probe.maxVal;
    }

    LaunchPackRGBA32FToRGB10A2(stream, width, height, d_in0, in0RowBytes, slot->d_src0, rangeLo, rangeHi);
    LaunchPackRGBA32FToRGB10A2(stream, width, height, d_in1, in1RowBytes, slot->d_src1, rangeLo, rangeHi);

    const int rcMult = fnNvVFX_SetU32_(slot->effect, "FrameMultiplier", 0);
    // Maxine holds an endpoint on a ShotChange run. When not using Maxine's native
    // automatic shot-change detector, discard that reset output on genuine jumps.
    if (!sdkCuts && reset && (fnNvVFX_SetU32_(slot->effect, "ShotChange", 1u) ||
                              fnNvVFX_Run_(slot->effect, 0))) {
        cudaStreamSynchronize(stream);
        if (errOut) *errOut = "Maxine shot reset failed.";
        return false;
    }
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
    if (!check(cudaStreamSynchronize(stream)) || !check(cudaGetLastError())) return false;
    if (decision) *decision = (!sdkCuts && reset) ? "inference-after-reset" : "inference";
    slot->lastTime = timelineTime;
    slot->owner = owner;
    slot->resetPending = false;
    return true;
}
