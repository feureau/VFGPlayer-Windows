#include <cuda_runtime.h>
#include <cstdint>
#include "SceneCut.h"

namespace {
__global__ void DetectCut(int w, int h, const float* a, const float* b, uint32_t* flag) {
    __shared__ CutStats stats[256];
    const int tid = threadIdx.x;
    CutStats local{};
    for (int i = tid; i < CutStats::count; i += 256) {
        const size_t off = (size_t(CutStats::y(i, h)) * w + CutStats::x(i, w)) * 4;
        local.sample(a + off, b + off);
    }
    stats[tid] = local;
    for (int step = 128; step; step /= 2) {
        __syncthreads();
        if (tid < step) stats[tid].add(stats[tid + step]);
    }
    if (!tid) *flag = stats[0].cut();
}


__device__ __forceinline__ uint32_t FloatToU10(float v) {
    if (v < 0.0f) v = 0.0f;
    if (v > 1.0f) v = 1.0f;
    return static_cast<uint32_t>(v * 1023.0f + 0.5f);
}

__global__ void CopyRGBA32FKernel(int width, int height, const float* src, float* dst) {
    const int x = blockIdx.x * blockDim.x + threadIdx.x;
    const int y = blockIdx.y * blockDim.y + threadIdx.y;
    if (x >= width || y >= height) return;

    const size_t idx = (static_cast<size_t>(y) * width + x) * 4;
    dst[idx + 0] = src[idx + 0];
    dst[idx + 1] = src[idx + 1];
    dst[idx + 2] = src[idx + 2];
    dst[idx + 3] = src[idx + 3];
}

__global__ void PackRGBA32FToRGB10A2Kernel(int width, int height, const float* srcRGBA, uint32_t* dstRGB10A2) {
    const int x = blockIdx.x * blockDim.x + threadIdx.x;
    const int y = blockIdx.y * blockDim.y + threadIdx.y;
    if (x >= width || y >= height) return;

    const size_t p = static_cast<size_t>(y) * width + x;
    const size_t idx = p * 4;
    const uint32_t r = FloatToU10(srcRGBA[idx + 0]);
    const uint32_t g = FloatToU10(srcRGBA[idx + 1]);
    const uint32_t b = FloatToU10(srcRGBA[idx + 2]);
    dstRGB10A2[p] = r | (g << 10) | (b << 20) | (3u << 30);
}

__global__ void UnpackRGB10A2ToRGBA32FKernel(
    int width,
    int height,
    const uint32_t* srcRGB10A2,
    const float* src0RGBA,
    const float* src1RGBA,
    float alpha,
    float* dstRGBA)
{
    const int x = blockIdx.x * blockDim.x + threadIdx.x;
    const int y = blockIdx.y * blockDim.y + threadIdx.y;
    if (x >= width || y >= height) return;

    const size_t p = static_cast<size_t>(y) * width + x;
    const size_t idx = p * 4;
    const uint32_t packed = srcRGB10A2[p];

    constexpr float inv1023 = 1.0f / 1023.0f;
    dstRGBA[idx + 0] = static_cast<float>(packed & 0x3FFu) * inv1023;
    dstRGBA[idx + 1] = static_cast<float>((packed >> 10) & 0x3FFu) * inv1023;
    dstRGBA[idx + 2] = static_cast<float>((packed >> 20) & 0x3FFu) * inv1023;

    const float a0 = src0RGBA ? src0RGBA[idx + 3] : 1.0f;
    const float a1 = src1RGBA ? src1RGBA[idx + 3] : a0;
    dstRGBA[idx + 3] = a0 * (1.0f - alpha) + a1 * alpha;
}

}  // namespace

void LaunchDetectCut(void* stream, int w, int h, const float* a, const float* b, uint32_t* flag) {
    DetectCut<<<1, 256, 0, static_cast<cudaStream_t>(stream)>>>(w, h, a, b, flag);
}

void LaunchCopyRGBA32F(void* stream, int width, int height, const float* src, float* dst) {
    dim3 threads(16, 16);
    dim3 blocks((width + threads.x - 1) / threads.x, (height + threads.y - 1) / threads.y);
    CopyRGBA32FKernel<<<blocks, threads, 0, static_cast<cudaStream_t>(stream)>>>(width, height, src, dst);
}

void LaunchPackRGBA32FToRGB10A2(void* stream, int width, int height, const float* srcRGBA, uint32_t* dstRGB10A2) {
    dim3 threads(16, 16);
    dim3 blocks((width + threads.x - 1) / threads.x, (height + threads.y - 1) / threads.y);
    PackRGBA32FToRGB10A2Kernel<<<blocks, threads, 0, static_cast<cudaStream_t>(stream)>>>(width, height, srcRGBA, dstRGB10A2);
}

void LaunchUnpackRGB10A2ToRGBA32F(
    void* stream,
    int width,
    int height,
    const uint32_t* srcRGB10A2,
    const float* src0RGBA,
    const float* src1RGBA,
    float alpha,
    float* dstRGBA)
{
    dim3 threads(16, 16);
    dim3 blocks((width + threads.x - 1) / threads.x, (height + threads.y - 1) / threads.y);
    UnpackRGB10A2ToRGBA32FKernel<<<blocks, threads, 0, static_cast<cudaStream_t>(stream)>>>(
        width, height, srcRGB10A2, src0RGBA, src1RGBA, alpha, dstRGBA);
}
