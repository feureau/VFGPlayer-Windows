#pragma once

#include <cstdint>

#ifdef __CUDACC__
#define CUT_HD __host__ __device__
#else
#define CUT_HD
#endif

struct FrameProbeResult {
    uint32_t flags = 0;
    float minVal = 0.0f;
    float maxVal = 1.0f;
};

// Stateless, so parallel OFX requests and reverse scrubbing agree on each pair.
struct CutStats {
    static constexpr int cols = 64, rows = 36, count = cols * rows;
    float difference = 0.0f;
    float energy = 0.0f;
    float minVal = 0.0f;
    float maxVal = 1.0f;
    int changed = 0;

    CUT_HD static int x(int i, int w) { return ((i % cols) * 2 + 1) * w / (2 * cols); }
    CUT_HD static int y(int i, int h) { return ((i / cols) * 2 + 1) * h / (2 * rows); }
    CUT_HD static float unit(float v) { return v > 1.f ? 1.f : v > 0.f ? v : 0.f; }
    CUT_HD static float safeRange(float v) {
        if (!(v >= -2.0f && v <= 16.0f)) {
            if (v > 16.0f) return 16.0f;
            if (v < -2.0f) return -2.0f;
            return 0.0f;
        }
        return v;
    }

    CUT_HD void sample(const float* a, const float* b) {
        float diff = 0.f;
        for (int c = 0; c < 3; ++c) {
            const float ra = safeRange(a[c]);
            const float rb = safeRange(b[c]);
            if (ra < minVal) minVal = ra;
            if (rb < minVal) minVal = rb;
            if (ra > maxVal) maxVal = ra;
            if (rb > maxVal) maxVal = rb;

            float u = unit(a[c]), v = unit(b[c]);
            diff += u > v ? u - v : v - u;
            energy += u + v;
        }
        difference += diff;
        changed += diff > 3.f * .045f;
    }
    CUT_HD void add(const CutStats& b) {
        difference += b.difference;
        energy += b.energy;
        if (b.minVal < minVal) minVal = b.minVal;
        if (b.maxVal > maxVal) maxVal = b.maxVal;
        changed += b.changed;
    }
    CUT_HD bool identical() const {
        return difference < 1e-5f * count;
    }
    CUT_HD bool cut(float sensitivity = 0.5f) const {
        const float s = sensitivity < 0.f ? 0.f : (sensitivity > 1.f ? 1.f : sensitivity);
        const float minChangedRatio = 0.55f - 0.34f * s;  // 0.38 at s=0.5
        const float minMeanDiff = 0.080f - 0.060f * s;     // 0.050 at s=0.5
        const float minRelEnergy = 0.30f - 0.18f * s;      // 0.21 at s=0.5
        const float minAbsDiff = 0.24f - 0.18f * s;        // 0.15 at s=0.5
        return changed > count * minChangedRatio &&
               difference > 3.f * count * minMeanDiff &&
               (difference > energy * minRelEnergy || difference > 3.f * count * minAbsDiff);
    }
};
#undef CUT_HD
