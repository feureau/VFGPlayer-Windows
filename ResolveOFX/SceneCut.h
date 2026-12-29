#pragma once

#include <cstdint>

#ifdef __CUDACC__
#define CUT_HD __host__ __device__
#else
#define CUT_HD
#endif

inline constexpr double kDefaultCutSensitivity = 0.550;

struct FrameProbeResult {
    uint32_t flags = 0;
    float minVal = 0.0f;
    float maxVal = 1.0f;
};

// Stateless, so parallel OFX requests and reverse scrubbing agree on each pair.
struct CutStats {
    static constexpr int cols = 64, rows = 36, count = cols * rows;
    static constexpr int kHistBins = 8;
    float difference = 0.0f;
    float energy = 0.0f;
    bool equal = true;
    int changed = 0;
    uint16_t histA[kHistBins]{};
    uint16_t histB[kHistBins]{};

    CUT_HD static int x(int i, int w) { return ((i % cols) * 2 + 1) * w / (2 * cols); }
    CUT_HD static int y(int i, int h) { return ((i / cols) * 2 + 1) * h / (2 * rows); }
    CUT_HD static float unit(float v) { return v > 1.f ? 1.f : v > 0.f ? v : 0.f; }
    CUT_HD static int binOf(float r, float g, float b) {
        const float y = 0.299f * r + 0.587f * g + 0.114f * b;
        int lb = static_cast<int>(y * 4.0f);
        if (lb < 0) lb = 0;
        if (lb > 3) lb = 3;
        const int cb = (r > b + 0.03f) ? 1 : 0;
        return lb * 2 + cb;
    }

    CUT_HD void sample(const float* a, const float* b) {
        equal = equal && a[3] == b[3];
        float diff = 0.f;
        float ua[3], ub[3];
        for (int c = 0; c < 3; ++c) {
            equal = equal && a[c] == b[c];
            float u = unit(a[c]), v = unit(b[c]);
            ua[c] = u;
            ub[c] = v;
            diff += u > v ? u - v : v - u;
            energy += u + v;
        }
        ++histA[binOf(ua[0], ua[1], ua[2])];
        ++histB[binOf(ub[0], ub[1], ub[2])];
        difference += diff;
        changed += diff > 3.f * .045f;
    }

    CUT_HD void add(const CutStats& b) {
        difference += b.difference;
        energy += b.energy;
        equal = equal && b.equal;
        changed += b.changed;
        for (int k = 0; k < kHistBins; ++k) {
            histA[k] += b.histA[k];
            histB[k] += b.histB[k];
        }
    }

    CUT_HD bool identical() const {
        return equal;
    }

    CUT_HD float histogramDiff() const {
        int sum = 0;
        for (int k = 0; k < kHistBins; ++k) {
            const int d = static_cast<int>(histA[k]) - static_cast<int>(histB[k]);
            sum += d < 0 ? -d : d;
        }
        return static_cast<float>(sum) / static_cast<float>(2 * count);
    }

    CUT_HD bool cut(float sensitivity = static_cast<float>(kDefaultCutSensitivity)) const {
        const float s = sensitivity < 0.f ? 0.f : (sensitivity > 1.f ? 1.f : sensitivity);
        const float minChangedRatio = 0.55f - 0.34f * s;  // 0.38 at s=0.5
        const float minMeanDiff = 0.080f - 0.060f * s;    // 0.050 at s=0.5
        const float minRelEnergy = 0.30f - 0.18f * s;     // 0.21 at s=0.5
        const float minAbsDiff = 0.24f - 0.18f * s;       // 0.15 at s=0.5

        // Prevent dark scenes from tripping relative-energy cut thresholds on 4-5% motion.
        const float energyFloor = 3.f * count * 0.30f;
        const float effectiveEnergy = energy > energyFloor ? energy : energyFloor;

        const bool pointwiseCut =
            changed > count * minChangedRatio &&
            difference > 3.f * count * minMeanDiff &&
            (difference > effectiveEnergy * minRelEnergy || difference > 3.f * count * minAbsDiff);
        if (!pointwiseCut) return false;

        // Camera pans shift edges across pixels without changing the frame's color distribution.
        // When histogram divergence is low, require widespread uncorrelated replacement.
        const float minHistDiff = 0.20f - 0.12f * s;
        if (histogramDiff() < minHistDiff) {
            return changed > count * (0.78f - 0.18f * s) &&
                   difference > 3.f * count * (0.28f - 0.12f * s);
        }
        return true;
    }
};
#undef CUT_HD
