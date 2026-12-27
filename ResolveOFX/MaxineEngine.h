#pragma once

#include <cstdint>
#include <mutex>
#include <cuda_runtime_api.h>
#include <string>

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

class MaxineEngine {
public:
    static MaxineEngine& Instance();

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
        bool currentIsRight = false);

    void Release();

private:
    MaxineEngine() = default;
    ~MaxineEngine();
    MaxineEngine(const MaxineEngine&) = delete;
    MaxineEngine& operator=(const MaxineEngine&) = delete;

    bool EnsureLoaded(std::string* errOut);
    bool EnsureConfigured(int width, int height, int quality, std::string* errOut);
    void ReleaseEffectLocked();

    std::mutex mu_;
    bool libsLoaded_ = false;
    void* effect_ = nullptr;
    int cfgWidth_ = 0;
    int cfgHeight_ = 0;
    int cfgQuality_ = -1;
    cudaStream_t inferenceStream_ = nullptr;
    cudaEvent_t ready_ = nullptr;

    uint32_t* d_src0_ = nullptr;
    uint32_t* d_src1_ = nullptr;
    uint32_t* d_dst_ = nullptr;
    size_t allocPixels_ = 0;

    NvCVImageRaw im0_{};
    NvCVImageRaw im1_{};
    NvCVImageRaw imd_{};

    // Function pointers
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
