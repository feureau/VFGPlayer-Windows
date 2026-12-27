#include "FrameMapping.h"
#include "MaxineEngine.h"

#include <cuda_runtime.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#define CHECK(cond)                                                               \
    do {                                                                          \
        if (!(cond)) {                                                            \
            std::fprintf(stderr, "CHECK failed: %s (%s:%d)\n", #cond, __FILE__, __LINE__); \
            std::exit(1);                                                         \
        }                                                                         \
    } while (0)

namespace {

bool Near(double a, double b, double eps = 1e-3) {
    return std::fabs(a - b) <= eps;
}

void TestFrameMapping() {
    // 1. Follow Timeline: 24 -> 60 fps
    {
        auto r0 = ComputeFrameMapping(0.0, 0.0, 100.0, 60.0, 24.0, TargetFpsMode::kFollowTimeline, 60.0);
        CHECK(r0.passthrough && Near(r0.passthroughTime, 0.0));

        // outFrame=1 -> virtualSrc = 0.4 -> t0=0 (0*2.5=0), t1=3 (round(1*2.5)=3), alpha=0.4
        auto r1 = ComputeFrameMapping(1.0, 0.0, 100.0, 60.0, 24.0, TargetFpsMode::kFollowTimeline, 60.0);
        CHECK(!r1.passthrough && Near(r1.fetchT0, 0.0) && Near(r1.fetchT1, 3.0) && Near(r1.alpha, 0.4));
    }

    // 2. Follow Timeline: 24 -> 120 fps (exact 5x cadence)
    {
        auto r2 = ComputeFrameMapping(2.0, 0.0, 200.0, 120.0, 24.0, TargetFpsMode::kFollowTimeline, 120.0);
        CHECK(!r2.passthrough && Near(r2.fetchT0, 0.0) && Near(r2.fetchT1, 5.0) && Near(r2.alpha, 0.4));

        auto r5 = ComputeFrameMapping(5.0, 0.0, 200.0, 120.0, 24.0, TargetFpsMode::kFollowTimeline, 120.0);
        CHECK(r5.passthrough && Near(r5.passthroughTime, 5.0));
    }

    // 3. Follow Timeline: 23.976 -> 60 fps
    {
        auto r = ComputeFrameMapping(1.0, 0.0, 100.0, 60.0, 24000.0 / 1001.0, TargetFpsMode::kFollowTimeline, 60.0);
        CHECK(!r.passthrough && r.alpha > 0.39f && r.alpha < 0.41f);
    }

    // 4. Manual Slow Motion: 24 fps clip on 24 fps timeline, target 120 fps (5x slow-mo)
    {
        auto r1 = ComputeFrameMapping(1.0, 0.0, 100.0, 24.0, 24.0, TargetFpsMode::kManualSlowMo, 120.0);
        CHECK(!r1.passthrough && Near(r1.fetchT0, 0.0) && Near(r1.fetchT1, 1.0) && Near(r1.alpha, 0.2));
    }

    // 5. Manual Custom Cadence: 24 fps clip on 60 fps timeline, cadence 48 fps
    {
        // outFrame=1 -> tSec=1/60=0.01666s -> floor(0.01666*48)=0 -> passthrough frame 0
        auto r1 = ComputeFrameMapping(1.0, 0.0, 100.0, 60.0, 24.0, TargetFpsMode::kManualCadence, 48.0);
        CHECK(r1.passthrough && Near(r1.passthroughTime, 0.0));

        // outFrame=2 -> tSec=2/60=0.03333s -> floor(0.03333*48)=1 -> qSec=1/48 -> virtualSrc=0.5
        auto r2 = ComputeFrameMapping(2.0, 0.0, 100.0, 60.0, 24.0, TargetFpsMode::kManualCadence, 48.0);
        CHECK(!r2.passthrough && Near(r2.alpha, 0.5));
    }

    std::printf("FrameMapping unit tests passed.\n");
}

void TestMaxineGpu() {
    constexpr int W = 640;
    constexpr int H = 360;
    constexpr size_t floatsPerFrame = static_cast<size_t>(W) * H * 4;
    constexpr size_t bytesPerFrame = floatsPerFrame * sizeof(float);

    std::vector<float> h0(floatsPerFrame, 0.0f);
    std::vector<float> h1(floatsPerFrame, 1.0f);
    for (size_t i = 0; i < static_cast<size_t>(W) * H; ++i) {
        h0[i * 4 + 3] = 1.0f;
        h1[i * 4 + 3] = 1.0f;
    }

    float *d0 = nullptr, *d1 = nullptr, *dout = nullptr;
    CHECK(cudaMalloc(&d0, bytesPerFrame) == cudaSuccess);
    CHECK(cudaMalloc(&d1, bytesPerFrame) == cudaSuccess);
    CHECK(cudaMalloc(&dout, bytesPerFrame) == cudaSuccess);

    CHECK(cudaMemcpy(d0, h0.data(), bytesPerFrame, cudaMemcpyHostToDevice) == cudaSuccess);
    CHECK(cudaMemcpy(d1, h1.data(), bytesPerFrame, cudaMemcpyHostToDevice) == cudaSuccess);

    cudaStream_t stream = nullptr;
    CHECK(cudaStreamCreate(&stream) == cudaSuccess);

    std::string err;
    const bool ok = MaxineEngine::Instance().InterpolateRGBA32F(
        stream, W, H, 1 /*Medium*/, true, 0.5f, false, d0, d1, dout, &err);
    if (!ok) {
        std::fprintf(stderr, "InterpolateRGBA32F failed: %s\n", err.c_str());
        std::exit(1);
    }

    CHECK(cudaStreamSynchronize(stream) == cudaSuccess);

    std::vector<float> hout(floatsPerFrame, 0.0f);
    CHECK(cudaMemcpy(hout.data(), dout, bytesPerFrame, cudaMemcpyDeviceToHost) == cudaSuccess);

    const size_t center = (static_cast<size_t>(H / 2) * W + (W / 2)) * 4;
    const float r = hout[center + 0];
    const float g = hout[center + 1];
    const float b = hout[center + 2];
    const float a = hout[center + 3];
    std::printf("Maxine GPU interpolation center pixel: R=%.4f G=%.4f B=%.4f A=%.4f\n", r, g, b, a);

    CHECK(r > 0.2f && r < 0.8f);
    CHECK(g > 0.2f && g < 0.8f);
    CHECK(b > 0.2f && b < 0.8f);
    CHECK(std::fabs(a - 1.0f) < 1e-3f);

    MaxineEngine::Instance().Release();
    cudaStreamDestroy(stream);
    cudaFree(d0);
    cudaFree(d1);
    cudaFree(dout);
    std::printf("Maxine GPU test passed.\n");
}

}  // namespace

int main() {
    TestFrameMapping();
    TestMaxineGpu();
    return 0;
}
