#include "FrameMapping.h"
#include "SceneCut.h"
#include <fcntl.h>
#include <io.h>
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
    CHECK(SelectSourceRate(60, 25, 60, 24, false) == 25);
    CHECK(SelectSourceRate(60, 60, 30, 24, false) == 30);
    CHECK(SelectSourceRate(60, 60, 60, 24, false) == 24);
    CHECK(SelectSourceRate(60, 0, 60, 25, false) == 25);
    CHECK(SelectSourceRate(60, 60, 60, 60, false) == 60);
    CHECK(SelectSourceRate(60, 24, 60, 30, true) == 30);
    CHECK(SelectSourceRate(24, 24, 24, 12, false) == 24);
    for (int i = 0; i < 205; ++i) {
        auto m = AnchorTimelinePair(ComputeFrameMapping(i, 0, 204, 60, 24,
                                    TargetFpsMode::kFollowTimeline, 60), i, 0, 204);
        CHECK(m.passthroughTime == i);
        if (m.passthrough) continue;
        CHECK(m.fetchT0 >= 0 && m.fetchT1 <= 204);
        CHECK(m.fetchT1 == m.fetchT0 + 1);
        CHECK((m.currentIsRight ? m.fetchT1 : m.fetchT0) == i);
    }

    // The trimmed 205-frame Resolve sample starts two ticks into a
    // five-tick cycle. Host pictures repeat AAA BB, then CCC DD.
    for (bool manual : {false, true}) {
        const double fps = SelectSourceRate(60, 60, 60, 24, manual);
        for (int t = 0; t < 205; ++t) {
            const double time = t + 2;
            auto m = AnchorTimelinePair(ComputeFrameMapping(time, 0, 208, 60, fps,
                TargetFpsMode::kFollowTimeline, 60), time, 0, 208);
            const int host = (t / 5) * 2 + (t % 5 >= 3);
            const double position = host + (m.passthrough ? 0.0 :
                m.alpha - (m.currentIsRight ? 1.0 : 0.0));
            CHECK(std::abs(position - (0.4 * t - 0.2)) < 1e-5);
        }
    }
    for (int repeat : {2, 5}) {
        for (int t = 1; t < repeat; ++t) {
            auto m = AnchorTimelinePair(ComputeFrameMapping(t, 0, 200, 24 * repeat, 24,
                TargetFpsMode::kFollowTimeline, 120), t, 0, 200);
            CHECK(!m.passthrough && m.fetchT0 == t && m.fetchT1 == t + 1);
        }
    }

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
    // Query the same hard cut out of order, as Resolve can do when scrubbing.
    std::vector<float> held(floatsPerFrame);
    for (float phase : {0.8f, 0.2f, 0.6f, 0.4f, 0.8f}) {
        CHECK(MaxineEngine::Instance().InterpolateRGBA32F(
            stream, W, H, 1, true, phase, false, d0, d1, dout, &err));
        CHECK(cudaMemcpy(held.data(), dout, bytesPerFrame, cudaMemcpyDeviceToHost) == cudaSuccess);
        CHECK(held == h0);
    }
    std::printf("Out-of-order cut hold passed.\n");
    const bool ok = MaxineEngine::Instance().InterpolateRGBA32F(
        stream, W, H, 2 /*High*/, false, 0.5f, false, d0, d1, dout, &err);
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

    // Resolve may supply a different stream on the next render. The engine
    // must not rebind its loaded effect (Maxine returns -12 on the next run).
    cudaStream_t other = nullptr;
    CHECK(cudaStreamCreateWithFlags(&other, cudaStreamNonBlocking) == cudaSuccess);
    for (auto st : {other, stream, other}) {
        CHECK(MaxineEngine::Instance().InterpolateRGBA32F(
            st, W, H, 2, false, 0.5f, false, d0, d1, dout, &err));
        CHECK(cudaMemcpy(hout.data(), dout, bytesPerFrame, cudaMemcpyDeviceToHost) == cudaSuccess);
        CHECK(hout[center] > 0.2f && hout[center] < 0.8f);
    }

    // Identical frames bypass inference cleanly, and Force Scene Cut holds cleanly.
    CHECK(MaxineEngine::Instance().InterpolateRGBA32F(
        stream, W, H, 2, true, 0.5f, false, d0, d0, dout, &err));
    CHECK(cudaMemcpy(hout.data(), dout, bytesPerFrame, cudaMemcpyDeviceToHost) == cudaSuccess);
    CHECK(hout == h0);

    CHECK(MaxineEngine::Instance().InterpolateRGBA32F(
        stream, W, H, 2, false, 0.4f, true, d0, d1, dout, &err, false));
    CHECK(cudaMemcpy(hout.data(), dout, bytesPerFrame, cudaMemcpyDeviceToHost) == cudaSuccess);
    CHECK(hout == h0);

    CHECK(MaxineEngine::Instance().InterpolateRGBA32F(
        stream, W, H, 2, false, 0.6f, true, d0, d1, dout, &err, true));
    CHECK(cudaMemcpy(hout.data(), dout, bytesPerFrame, cudaMemcpyDeviceToHost) == cudaSuccess);
    CHECK(hout == h1);

    // CutStats unit checks: identical frames and tunable sensitivity (letterboxed / subtle cuts).
    {
        CutStats same{};
        const float px[4] = {0.4f, 0.4f, 0.4f, 1.0f};
        for (int i = 0; i < CutStats::count; ++i) same.sample(px, px);
        CHECK(same.identical() && !same.cut(0.5f));

        CutStats subtle{};
        const float a[4] = {0.75f, 0.75f, 0.75f, 1.0f};
        const float b[4] = {0.62f, 0.62f, 0.62f, 1.0f};
        for (int i = 0; i < CutStats::count; ++i) {
            // Simulate ~30% letterbox bars (unchanged) + ~70% active picture changing by 0.13
            if (i < (CutStats::count * 3) / 10) subtle.sample(px, px);
            else subtle.sample(a, b);
        }
        CHECK(!subtle.cut(0.2f) && subtle.cut(0.85f));
    }

    // ComputeRunAlpha checks (trimmed 3:2 pulldown, 120 fps, animation-on-2s).
    CHECK(Near(ComputeRunAlpha(0, 3), 0.0f));
    CHECK(Near(ComputeRunAlpha(1, 3), 1.0f / 3.0f));
    CHECK(Near(ComputeRunAlpha(2, 3), 2.0f / 3.0f));
    CHECK(Near(ComputeRunAlpha(1, 2), 0.5f));
    CHECK(Near(ComputeRunAlpha(2, 5), 0.4f));

    // HDR > 1.0 preservation check (0.0 -> 4.0 must not clamp to 1.0).
    {
        std::vector<float> hdr1(floatsPerFrame, 4.0f);
        for (size_t i = 0; i < static_cast<size_t>(W) * H; ++i) hdr1[i * 4 + 3] = 1.0f;
        CHECK(cudaMemcpy(d1, hdr1.data(), bytesPerFrame, cudaMemcpyHostToDevice) == cudaSuccess);
        CHECK(MaxineEngine::Instance().InterpolateRGBA32F(
            stream, W, H, 2, false, 0.5f, false, d0, d1, dout, &err));
        CHECK(cudaMemcpy(hout.data(), dout, bytesPerFrame, cudaMemcpyDeviceToHost) == cudaSuccess);
        CHECK(hout[center] > 1.5f && hout[center] < 3.5f);
        CHECK(cudaMemcpy(d1, h1.data(), bytesPerFrame, cudaMemcpyHostToDevice) == cudaSuccess);
    }

    // Padded rowBytes stride check + multi-resolution LRU cache check (320x180 & 640x360).
    {
        constexpr int PW = 320, PH = 180;
        const int rowBytes = PW * 16 + 256;
        const size_t paddedBytes = static_cast<size_t>(rowBytes) * PH;
        std::vector<uint8_t> p0(paddedBytes, 0), p1(paddedBytes, 0), pout(paddedBytes, 0);
        for (int y = 0; y < PH; ++y) {
            float* r0 = reinterpret_cast<float*>(p0.data() + static_cast<size_t>(y) * rowBytes);
            float* r1 = reinterpret_cast<float*>(p1.data() + static_cast<size_t>(y) * rowBytes);
            for (int x = 0; x < PW; ++x) {
                r0[x * 4 + 3] = 1.0f;
                r1[x * 4 + 0] = 1.0f;
                r1[x * 4 + 1] = 1.0f;
                r1[x * 4 + 2] = 1.0f;
                r1[x * 4 + 3] = 1.0f;
            }
        }
        float *dp0 = nullptr, *dp1 = nullptr, *dpout = nullptr;
        CHECK(cudaMalloc(&dp0, paddedBytes) == cudaSuccess);
        CHECK(cudaMalloc(&dp1, paddedBytes) == cudaSuccess);
        CHECK(cudaMalloc(&dpout, paddedBytes) == cudaSuccess);
        CHECK(cudaMemcpy(dp0, p0.data(), paddedBytes, cudaMemcpyHostToDevice) == cudaSuccess);
        CHECK(cudaMemcpy(dp1, p1.data(), paddedBytes, cudaMemcpyHostToDevice) == cudaSuccess);

        CHECK(MaxineEngine::Instance().FramesIdenticalCUDA(stream, PW, PH, dp0, rowBytes, dp0, rowBytes));
        CHECK(!MaxineEngine::Instance().FramesIdenticalCUDA(stream, PW, PH, dp0, rowBytes, dp1, rowBytes));
        CHECK(MaxineEngine::Instance().InterpolateRGBA32F(
            stream, PW, PH, 2, false, 0.5f, false, dp0, dp1, dpout, &err,
            false, 0.5f, rowBytes, rowBytes, rowBytes, 10.0));
        CHECK(cudaMemcpy(pout.data(), dpout, paddedBytes, cudaMemcpyDeviceToHost) == cudaSuccess);
        const float* mid = reinterpret_cast<const float*>(pout.data() + static_cast<size_t>(PH / 2) * rowBytes) + (PW / 2) * 4;
        CHECK(mid[0] > 0.2f && mid[0] < 0.8f && std::fabs(mid[3] - 1.0f) < 1e-3f);

        // Switch back to 640x360 to verify LRU cache holds both resolutions.
        CHECK(MaxineEngine::Instance().InterpolateRGBA32F(
            stream, W, H, 2, false, 0.5f, false, d0, d1, dout, &err,
            false, 0.5f, 0, 0, 0, 11.0));

        cudaFree(dp0);
        cudaFree(dp1);
        cudaFree(dpout);
    }
    MaxineEngine::Instance().Release();
    cudaStreamDestroy(other);
    cudaStreamDestroy(stream);
    cudaFree(d0);
    cudaFree(d1);
    cudaFree(dout);
    std::printf("Maxine GPU test passed.\n");
}

}  // namespace

// Optional input: four 640x360 RGBA float frames A0,A1,B0,B1 around a cut.
void CheckCutSequence() {
    _setmode(_fileno(stdin), _O_BINARY);
    constexpr int W = 640, H = 360, N = W*H*4;
    constexpr size_t bytes = N*sizeof(float);
    std::vector<float> frames[4], out(N);
    for (auto& frame : frames) {
        frame.resize(N);
        CHECK(fread(frame.data(), sizeof(float), N, stdin) == N);
    }
    float *a, *b, *dst;
    CHECK(cudaMalloc(&a, bytes) == cudaSuccess);
    CHECK(cudaMalloc(&b, bytes) == cudaSuccess);
    CHECK(cudaMalloc(&dst, bytes) == cudaSuccess);
    cudaStream_t streams[2];
    for (auto& st : streams) CHECK(cudaStreamCreate(&st) == cudaSuccess);
    std::string err;
    int n = 0;
    for (int pair : {1, 2, 0, 1, 2}) {
        const auto& x = frames[pair];
        const auto& y = frames[pair+1];
        CutStats stats{};
        for (int i=0;i<CutStats::count;++i) {
            int j = 4*(CutStats::y(i,H)*W+CutStats::x(i,W));
            stats.sample(x.data()+j,y.data()+j);
        }
        CHECK(stats.cut() == (pair == 1));
        CHECK(cudaMemcpy(a,x.data(),bytes,cudaMemcpyHostToDevice)==cudaSuccess);
        CHECK(cudaMemcpy(b,y.data(),bytes,cudaMemcpyHostToDevice)==cudaSuccess);
        for (float phase : {0.8f, 0.2f, 0.6f, 0.4f}) {
            if (!MaxineEngine::Instance().InterpolateRGBA32F(
                streams[n++%2],W,H,1,true,phase,false,a,b,dst,&err)) {
                std::fprintf(stderr, "pair=%d render=%d: %s\n", pair,n,err.c_str());
                std::exit(1);
            }
            CHECK(cudaMemcpy(out.data(),dst,bytes,cudaMemcpyDeviceToHost)==cudaSuccess);
            CHECK((out == x) == (pair == 1));
            double diff[2]{};
            for (int j=0; j<N; ++j) {
                diff[0] += std::abs(out[j]-frames[1][j]);
                diff[1] += std::abs(out[j]-frames[2][j]);
            }
            CHECK((diff[1]<diff[0]) == (pair == 2));
        }
    }
    // The Resolve test edit cuts at record frame 103. The earlier test
    // checked only A->B pairs with A expected, missing the first B frames.
    for (bool manual : {false, true}) {
        double fps = SelectSourceRate(60, 60, 60, 24, manual);
        for (int t : {104, 99, 103, 105, 100, 102, 101, 106, 104}) {
            auto map = AnchorTimelinePair(ComputeFrameMapping(t, 3, 207, 60, fps,
                        TargetFpsMode::kFollowTimeline, 60), t, 3, 207);
            if (map.passthrough) {
                CHECK(map.passthroughTime == t);
                continue;
            }
            // Force a cross-cut pair in either direction so only the
            // timestamp-matched endpoint can give the right answer.
            const auto& current = frames[t < 103 ? 1 : 2];
            const auto& other = frames[t < 103 ? 2 : 1];
            const auto& left = map.currentIsRight ? other : current;
            const auto& right = map.currentIsRight ? current : other;
            CHECK(cudaMemcpy(a,left.data(),bytes,cudaMemcpyHostToDevice)==cudaSuccess);
            CHECK(cudaMemcpy(b,right.data(),bytes,cudaMemcpyHostToDevice)==cudaSuccess);
            CHECK(MaxineEngine::Instance().InterpolateRGBA32F(
                streams[n++%2],W,H,1,true,map.alpha,false,a,b,dst,&err,map.currentIsRight));
            CHECK(cudaMemcpy(out.data(),dst,bytes,cudaMemcpyDeviceToHost)==cudaSuccess);
            CHECK(out == current);
        }
    }
    std::puts("Auto and Manual 24: both sides of the cut preserved.");
    MaxineEngine::Instance().Release();
    for (auto st : streams) cudaStreamDestroy(st);
    cudaFree(a); cudaFree(b); cudaFree(dst);
    std::puts("Source cut sequence passed (20 shuffled CUDA renders, two streams).");
}

int main(int argc, char** argv) {
    if (argc == 2 && std::string(argv[1]) == "--cut-stdin") {
        CheckCutSequence();
        return 0;
    }
    TestFrameMapping();
    TestMaxineGpu();
    return 0;
}
