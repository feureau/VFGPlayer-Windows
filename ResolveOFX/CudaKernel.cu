#include <cuda_runtime.h>
#include <cstddef>
#include <cstdint>
#include "SceneCut.h"

namespace {

__device__ __forceinline__ const float* RowPtr(const float* base, int rowBytes, int y) {
    return reinterpret_cast<const float*>(reinterpret_cast<const uint8_t*>(base) + static_cast<ptrdiff_t>(y) * rowBytes);
}

__device__ __forceinline__ float* RowPtr(float* base, int rowBytes, int y) {
    return reinterpret_cast<float*>(reinterpret_cast<uint8_t*>(base) + static_cast<ptrdiff_t>(y) * rowBytes);
}

__global__ void DetectCut(
    int w,
    int h,
    const float* a,
    int aRowBytes,
    const float* b,
    int bRowBytes,
    float sensitivity,
    FrameProbeResult* out)
{
    __shared__ CutStats stats[256];
    const int tid = threadIdx.x;
    CutStats local{};
    for (int i = tid; i < CutStats::count; i += 256) {
        const int x = CutStats::x(i, w);
        const int y = CutStats::y(i, h);
        const float* pa = RowPtr(a, aRowBytes, y) + static_cast<size_t>(x) * 4;
        const float* pb = RowPtr(b, bRowBytes, y) + static_cast<size_t>(x) * 4;
        local.sample(pa, pb);
    }
    stats[tid] = local;
    for (int step = 128; step; step /= 2) {
        __syncthreads();
        if (tid < step) stats[tid].add(stats[tid + step]);
    }
    if (!tid) {
        uint32_t flags = 0;
        if (stats[0].cut(sensitivity)) flags |= 1u;
        if (stats[0].identical()) flags |= 2u;
        out->flags = flags;
        out->minVal = stats[0].minVal;
        out->maxVal = stats[0].maxVal;
    }
}

__device__ __forceinline__ uint32_t FloatToU10Range(float v, float rangeLo, float invSpan) {
    float u = (v - rangeLo) * invSpan;
    if (u < 0.0f) u = 0.0f;
    if (u > 1.0f) u = 1.0f;
    return static_cast<uint32_t>(u * 1023.0f + 0.5f);
}

__global__ void CopyRGBA32FKernel(
    int width,
    int height,
    const float* src,
    int srcRowBytes,
    float* dst,
    int dstRowBytes)
{
    const int x = blockIdx.x * blockDim.x + threadIdx.x;
    const int y = blockIdx.y * blockDim.y + threadIdx.y;
    if (x >= width || y >= height) return;

    const float* s = RowPtr(src, srcRowBytes, y) + static_cast<size_t>(x) * 4;
    float* d = RowPtr(dst, dstRowBytes, y) + static_cast<size_t>(x) * 4;
    d[0] = s[0];
    d[1] = s[1];
    d[2] = s[2];
    d[3] = s[3];
}

__global__ void PackRGBA32FToRGB10A2Kernel(
    int width,
    int height,
    const float* srcRGBA,
    int srcRowBytes,
    uint32_t* dstRGB10A2,
    float rangeLo,
    float invSpan)
{
    const int x = blockIdx.x * blockDim.x + threadIdx.x;
    const int y = blockIdx.y * blockDim.y + threadIdx.y;
    if (x >= width || y >= height) return;

    const float* s = RowPtr(srcRGBA, srcRowBytes, y) + static_cast<size_t>(x) * 4;
    const size_t p = static_cast<size_t>(y) * width + x;
    const uint32_t r = FloatToU10Range(s[0], rangeLo, invSpan);
    const uint32_t g = FloatToU10Range(s[1], rangeLo, invSpan);
    const uint32_t b = FloatToU10Range(s[2], rangeLo, invSpan);
    dstRGB10A2[p] = r | (g << 10) | (b << 20) | (3u << 30);
}

__global__ void UnpackRGB10A2ToRGBA32FKernel(
    int width,
    int height,
    const uint32_t* srcRGB10A2,
    const float* src0RGBA,
    int src0RowBytes,
    const float* src1RGBA,
    int src1RowBytes,
    float alpha,
    float rangeLo,
    float span,
    float* dstRGBA,
    int dstRowBytes)
{
    const int x = blockIdx.x * blockDim.x + threadIdx.x;
    const int y = blockIdx.y * blockDim.y + threadIdx.y;
    if (x >= width || y >= height) return;

    const size_t p = static_cast<size_t>(y) * width + x;
    const uint32_t packed = srcRGB10A2[p];

    constexpr float inv1023 = 1.0f / 1023.0f;
    float* d = RowPtr(dstRGBA, dstRowBytes, y) + static_cast<size_t>(x) * 4;
    d[0] = rangeLo + (static_cast<float>(packed & 0x3FFu) * inv1023) * span;
    d[1] = rangeLo + (static_cast<float>((packed >> 10) & 0x3FFu) * inv1023) * span;
    d[2] = rangeLo + (static_cast<float>((packed >> 20) & 0x3FFu) * inv1023) * span;

    const float a0 = src0RGBA ? RowPtr(src0RGBA, src0RowBytes, y)[static_cast<size_t>(x) * 4 + 3] : 1.0f;
    const float a1 = src1RGBA ? RowPtr(src1RGBA, src1RowBytes, y)[static_cast<size_t>(x) * 4 + 3] : a0;
    d[3] = a0 * (1.0f - alpha) + a1 * alpha;
}

}  // namespace

void LaunchDetectCut(
    void* stream,
    int w,
    int h,
    const float* a,
    int aRowBytes,
    const float* b,
    int bRowBytes,
    float sensitivity,
    FrameProbeResult* d_out)
{
    DetectCut<<<1, 256, 0, static_cast<cudaStream_t>(stream)>>>(
        w, h, a, aRowBytes, b, bRowBytes, sensitivity, d_out);
}

void LaunchCopyRGBA32F(
    void* stream,
    int width,
    int height,
    const float* src,
    int srcRowBytes,
    float* dst,
    int dstRowBytes)
{
    dim3 threads(16, 16);
    dim3 blocks((width + threads.x - 1) / threads.x, (height + threads.y - 1) / threads.y);
    CopyRGBA32FKernel<<<blocks, threads, 0, static_cast<cudaStream_t>(stream)>>>(
        width, height, src, srcRowBytes, dst, dstRowBytes);
}

void LaunchPackRGBA32FToRGB10A2(
    void* stream,
    int width,
    int height,
    const float* srcRGBA,
    int srcRowBytes,
    uint32_t* dstRGB10A2,
    float rangeLo,
    float rangeHi)
{
    const float span = (rangeHi > rangeLo + 1e-6f) ? (rangeHi - rangeLo) : 1.0f;
    const float invSpan = 1.0f / span;
    dim3 threads(16, 16);
    dim3 blocks((width + threads.x - 1) / threads.x, (height + threads.y - 1) / threads.y);
    PackRGBA32FToRGB10A2Kernel<<<blocks, threads, 0, static_cast<cudaStream_t>(stream)>>>(
        width, height, srcRGBA, srcRowBytes, dstRGB10A2, rangeLo, invSpan);
}

void LaunchUnpackRGB10A2ToRGBA32F(
    void* stream,
    int width,
    int height,
    const uint32_t* srcRGB10A2,
    const float* src0RGBA,
    int src0RowBytes,
    const float* src1RGBA,
    int src1RowBytes,
    float alpha,
    float rangeLo,
    float rangeHi,
    float* dstRGBA,
    int dstRowBytes)
{
    const float span = (rangeHi > rangeLo + 1e-6f) ? (rangeHi - rangeLo) : 1.0f;
    dim3 threads(16, 16);
    dim3 blocks((width + threads.x - 1) / threads.x, (height + threads.y - 1) / threads.y);
    UnpackRGB10A2ToRGBA32FKernel<<<blocks, threads, 0, static_cast<cudaStream_t>(stream)>>>(
        width, height, srcRGB10A2, src0RGBA, src0RowBytes, src1RGBA, src1RowBytes,
        alpha, rangeLo, span, dstRGBA, dstRowBytes);
}
