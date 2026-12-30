#pragma once

#include "SceneCut.h"

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

struct CUstream_st;
typedef struct CUstream_st* cudaStream_t;
struct CUevent_st;
typedef struct CUevent_st* cudaEvent_t;

struct NvCVImageRaw {
    uint32_t width;
    uint32_t height;
    int32_t pitch;
    uint32_t pixelFormat;
    uint32_t componentType;
    uint8_t pixelBytes;
    uint8_t componentBytes;
    uint8_t numComponents;
    uint8_t planar;
    uint8_t gpuMem;
    uint8_t colorspace;
    uint8_t reserved[2];
    void* pixels;
    void* deletePtr;
    void* deleteProc;
    uint64_t bufferBytes;
};

static_assert(sizeof(NvCVImageRaw) == 64, "NvCVImageRaw size mismatch");

inline bool ValidStride(int width, int height, int stride) {
    return width > 0 && height > 0 && width <= INT32_MAX / 16 &&
        (!stride || (stride % 4 == 0 && (stride >= width * 16 || stride <= -width * 16)));
}

// Populated only for diagnostic renders. No pixels leave the GPU.
struct ComparisonTrace {

    unsigned current = 0, neighbor = 0;
    float maxRGB = 0, maxAlpha = 0;
    const char* status = "unavailable";
};

class MaxineEngine {
public:
    static MaxineEngine& Instance();

    bool CutGridCUDA(void* stream, int w, int h, const float* a, int ar,
                     const float* b, int br, float sensitivity);

    bool FramesIdenticalCUDA(
        void* cudaStream,
        int width,
        int height,
        const float* d_a,
        int aRowBytes,
        const float* d_b,
        int bRowBytes, ComparisonTrace* trace = nullptr);

    void NotePassthrough(
        int width,
        int height,
        int quality,
        double timelineTime,
        uint64_t owner,
        bool sdkCuts = false);

    bool InterpolateRGBA32F(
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
        bool currentIsRight = false,
        float cutSensitivity = static_cast<float>(kDefaultCutSensitivity),
        int in0RowBytes = 0,
        int in1RowBytes = 0,
        int outRowBytes = 0,
        double timelineTime = -1e9, uint64_t owner = 0, const char** decision = nullptr,
        bool sdkCuts = false);

    void Release();

private:
    struct Slot {
        int width = 0;
        int height = 0;
        int quality = -1;
        bool sdkCuts = false;
        uint64_t owner = 0;
        double lastTime = -1e9;
        bool resetPending = false;
        uint64_t lastUsedTick = 0;

        void* effect = nullptr;
        cudaStream_t inferenceStream = nullptr;
        cudaEvent_t ready = nullptr;
        uint32_t* d_src0 = nullptr;
        uint32_t* d_src1 = nullptr;
        uint32_t* d_dst = nullptr;
        NvCVImageRaw im0{};
        NvCVImageRaw im1{};
        NvCVImageRaw imd{};
    };

    MaxineEngine() = default;
    ~MaxineEngine();
    MaxineEngine(const MaxineEngine&) = delete;
    MaxineEngine& operator=(const MaxineEngine&) = delete;

    bool LoadLibraries(std::string* errOut);
    bool EnsureLoaded(std::string* errOut);
    Slot* GetOrCreateSlot(int width, int height, int quality, std::string* errOut, bool sdkCuts);
    void DestroySlot(Slot& slot);

    std::mutex mu_, probeMutex_;
    unsigned* d_changed_ = nullptr;
    bool libsLoaded_ = false;
    uint64_t useTick_ = 0;
    std::vector<std::unique_ptr<Slot>> slots_;
    FrameProbeResult* d_probe_ = nullptr;
    cudaStream_t probeStream_ = nullptr;
    cudaEvent_t probeReady_ = nullptr;

    int (*fnNvCVImage_Init_)(NvCVImageRaw*, uint32_t, uint32_t, int32_t, void*, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) = nullptr;
    int (*fnNvVFX_CreateEffect_)(const char*, void**) = nullptr;
    void (*fnNvVFX_DestroyEffect_)(void*) = nullptr;
    int (*fnNvVFX_SetU32_)(void*, const char*, uint32_t) = nullptr;
    int (*fnNvVFX_SetF32_)(void*, const char*, float) = nullptr;
    int (*fnNvVFX_SetImage_)(void*, const char*, NvCVImageRaw*) = nullptr;
    int (*fnNvVFX_SetCudaStream_)(void*, const char*, void*) = nullptr;
    int (*fnNvVFX_Load_)(void*) = nullptr;
    int (*fnNvVFX_Run_)(void*, int) = nullptr;
};
