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
        flags |= 2u; // FullProbe clears this for any unequal RGBA pixel.
        out->flags = flags;
        out->minVal = 0.f;
        out->maxVal = 1.f;
    }
}

// Reduce each block before updating the shared result. Negative IEEE floats
// have increasing unsigned bit patterns as their magnitudes increase.
__global__ void FullProbe(int w, int h, const float* a, int ar, const float* b, int br,
                          FrameProbeResult* out) {
    __shared__ float lows[256], highs[256];
    int t = threadIdx.x;
    float lo = -0.f, hi = 1.f;
    bool changed = false;
    for (size_t i = blockIdx.x * 256 + t; i < size_t(w) * h; i += gridDim.x * 256) {
        int y = int(i / w), x = int(i % w);
        auto p = RowPtr(a, ar, y) + x * 4;
        auto q = RowPtr(b, br, y) + x * 4;
        for (int c = 0; c < 4; ++c) {
            changed |= p[c] != q[c];
            if (c < 3) {
                lo = fminf(lo, fminf(p[c], q[c]));
                hi = fmaxf(hi, fmaxf(p[c], q[c]));
            }
        }
    }
    lows[t] = lo;
    highs[t] = hi;
    if (__syncthreads_or(changed) && !t) atomicAnd(&out->flags, ~2u);
    for (int step = 128; step; step /= 2) {
        if (t < step) {
            lows[t] = fminf(lows[t], lows[t + step]);
            highs[t] = fmaxf(highs[t], highs[t + step]);
        }
        __syncthreads();
    }
    if (!t) {
        if (lows[0] < 0) atomicMax(reinterpret_cast<unsigned*>(&out->minVal), __float_as_uint(lows[0]));
        if (highs[0] > 1) atomicMax(reinterpret_cast<unsigned*>(&out->maxVal), __float_as_uint(highs[0]));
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

// Cadence probes only need equality. Stop each block at its first difference.
__global__ void Compare(int w, int h, const float* a, int ar, const float* b, int br,
                        unsigned* changed) {
    for (size_t base = blockIdx.x * 256; base < size_t(w) * h; base += gridDim.x * 256) {
        size_t i = base + threadIdx.x;
        bool different = false;
        if (i < size_t(w) * h) {
            int y = int(i / w), x = int(i % w);
            auto p = RowPtr(a, ar, y) + x * 4;
            auto q = RowPtr(b, br, y) + x * 4;
            for (int c = 0; c < 4; ++c) different |= p[c] != q[c];
        }
        if (__syncthreads_or(different)) {
            if (!threadIdx.x) atomicExch(changed, 1u);
            break;
        }
    }
}

// Diagnostic fingerprints use the same fixed grid for every temporal fetch.
// Keep this independent from Compare's exact, early-exit equality test.
__global__ void TracePair(int w, int h, const float* a, int ar, const float* b, int br,
                          unsigned* result) {
    unsigned ha = 2166136261u, hb = ha;
    float rgb = 0, alpha = 0;
    for (int i = threadIdx.x; i < CutStats::count; i += blockDim.x) {
        int x = CutStats::x(i,w), y = CutStats::y(i,h);
        auto p = RowPtr(a,ar,y) + 4*x;
        auto q = RowPtr(b,br,y) + 4*x;

        for (int c = 0; c < 4; ++c) {
            ha = (ha ^ __float_as_uint(p[c])) * 16777619u;
            hb = (hb ^ __float_as_uint(q[c])) * 16777619u;
            float delta = fabsf(p[c] - q[c]);
            if (c < 3) rgb = fmaxf(rgb, delta);
            else alpha = fmaxf(alpha, delta);
        }
    }
    // Fold high float bits down before summation so uniform black and
    // white grids cannot cancel modulo 2^32 across 256 identical lanes.
    ha ^= ha >> 16;
    hb ^= hb >> 16;
    ha = (ha * 0x7feb352du) ^ threadIdx.x;
    hb = (hb * 0x7feb352du) ^ threadIdx.x;
    atomicAdd(result + 1, ha ^ (ha >> 15));
    atomicAdd(result + 2, hb ^ (hb >> 15));
    atomicMax(result + 3, __float_as_uint(rgb));
    atomicMax(result + 4, __float_as_uint(alpha));
}

void LaunchTracePair(void* stream, int w, int h, const float* a, int ar,
                     const float* b, int br, unsigned* result) {
    TracePair<<<1,256,0,static_cast<cudaStream_t>(stream)>>>(w,h,a,ar,b,br,result);
}

void LaunchCompare(void* stream, int w, int h, const float* a, int ar,
                   const float* b, int br, unsigned* changed) {
    Compare<<<1024,256,0,static_cast<cudaStream_t>(stream)>>>(w,h,a,ar,b,br,changed);
}

void LaunchCutGrid(void* stream, int w, int h, const float* a, int ar,
                   const float* b, int br, float sensitivity, FrameProbeResult* out) {
    DetectCut<<<1, 256, 0, static_cast<cudaStream_t>(stream)>>>(
        w,h,a,ar,b,br,sensitivity,out);
}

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
    FullProbe<<<1024, 256, 0, static_cast<cudaStream_t>(stream)>>>(
        w, h, a, aRowBytes, b, bRowBytes, d_out);
}

__global__ void WindowCopy(int w, int h, const float* src, int sr, int sw, int sh,
                           int dx, int dy, float* dst, int dr) {
    int x = blockIdx.x * blockDim.x + threadIdx.x;
    int y = blockIdx.y * blockDim.y + threadIdx.y;
    if (x >= w || y >= h) return;
    int sx = x + dx, sy = y + dy;
    bool inside = unsigned(sx) < unsigned(sw) && unsigned(sy) < unsigned(sh);
    for (int c = 0; c < 4; ++c)
        RowPtr(dst,dr,y)[4*x+c] = inside ? RowPtr(src,sr,sy)[4*sx+c] : 0.f;
}

void LaunchWindowCopy(void* stream, int w, int h, const float* src, int sr, int sw, int sh,
                      int dx, int dy, float* dst, int dr) {
    WindowCopy<<<dim3((w+15)/16,(h+15)/16), dim3(16,16), 0, static_cast<cudaStream_t>(stream)>>>(
        w,h,src,sr,sw,sh,dx,dy,dst,dr);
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
