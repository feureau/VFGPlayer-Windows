#pragma once

#ifdef __CUDACC__
#define CUT_HD __host__ __device__
#else
#define CUT_HD
#endif

// Stateless, so parallel OFX requests and reverse scrubbing agree on each pair.
struct CutStats {
    static constexpr int cols = 64, rows = 36, count = cols * rows;
    float difference, energy;
    int changed;

    CUT_HD static int x(int i, int w) { return ((i % cols) * 2 + 1) * w / (2 * cols); }
    CUT_HD static int y(int i, int h) { return ((i / cols) * 2 + 1) * h / (2 * rows); }
    CUT_HD static float unit(float v) { return v > 1.f ? 1.f : v > 0.f ? v : 0.f; }

    CUT_HD void sample(const float* a, const float* b) {
        float diff = 0.f;
        for (int c = 0; c < 3; ++c) {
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
        changed += b.changed;
    }
    CUT_HD bool cut() const {
        // Require widespread change, plus a large absolute or relative RGB shift.
        return changed > count * .42f && difference > 3.f * count * .052f &&
               (difference > energy * .23f || difference > 3.f * count * .18f);
    }
};
#undef CUT_HD
