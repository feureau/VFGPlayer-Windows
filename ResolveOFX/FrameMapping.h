#pragma once

#include <algorithm>
#include <cmath>

enum class TargetFpsMode : int {
    kFollowTimeline = 0,
    kManualSlowMo = 1,
    kManualCadence = 2,
};

// Resolve may expose the conformed rate in both properties. In that case
// there is no way to tell native high-rate media from repeated film frames.
inline double SelectSourceRate(double timeline, double unmapped, double mapped,
                               double fallback, bool manual) {
    auto valid = [](double fps) { return std::isfinite(fps) && fps > 0 && fps <= 1000; };
    if (manual) return fallback;
    if (valid(unmapped) && std::abs(unmapped - timeline) > 1e-3) return unmapped;
    if (valid(mapped) && std::abs(mapped - timeline) > 1e-3) return mapped;
    if (timeline >= 47 && valid(fallback) && fallback < timeline) return fallback;
    return timeline;
}

struct FrameMapResult {
    bool currentIsRight = false;
    double fetchT0 = 0.0;
    double fetchT1 = 0.0;
    float alpha = 0.0f;
    bool passthrough = true;
    double passthroughTime = 0.0;
};

inline FrameMapResult ComputeFrameMapping(
    double outTime,
    double clipMin,
    double clipMax,
    double timelineFps,
    double srcFps,
    TargetFpsMode mode,
    double manualTargetFps)
{
    if (timelineFps <= 0.0) timelineFps = 24.0;
    if (srcFps <= 0.0) srcFps = 24.0;
    if (manualTargetFps <= 0.0) manualTargetFps = timelineFps;
    if (clipMax < clipMin) clipMax = clipMin;

    const double rel = (outTime > clipMin) ? (outTime - clipMin) : 0.0;
    double virtualSrcFrame = 0.0;

    switch (mode) {
    case TargetFpsMode::kFollowTimeline:
        virtualSrcFrame = rel * (srcFps / timelineFps);
        break;
    case TargetFpsMode::kManualSlowMo:
        virtualSrcFrame = rel * (srcFps / manualTargetFps);
        break;
    case TargetFpsMode::kManualCadence: {
        const double tSec = rel / timelineFps;
        const double qSec = std::floor(tSec * manualTargetFps + 1e-6) / manualTargetFps;
        virtualSrcFrame = qSec * srcFps;
        break;
    }
    }

    const double idx0 = std::floor(virtualSrcFrame + 1e-6);
    float alpha = static_cast<float>(virtualSrcFrame - idx0);
    if (alpha < 0.0f) alpha = 0.0f;
    if (alpha > 1.0f) alpha = 1.0f;

    const double scale = timelineFps / srcFps;
    const double fetchT0 = std::clamp(clipMin + std::round(idx0 * scale), clipMin, clipMax);
    const double fetchT1 = std::clamp(clipMin + std::round((idx0 + 1.0) * scale), clipMin, clipMax);

    FrameMapResult res;
    res.fetchT0 = fetchT0;
    res.fetchT1 = fetchT1;
    res.alpha = alpha;
    // Resolve samples the conformed picture at the timeline frame center.
    // At 24 -> 60, phase .6 still belongs to the left picture, while
    // .8 reaches the next one. A half *source* frame switches too early.
    if (mode == TargetFpsMode::kFollowTimeline && srcFps < timelineFps)
        res.currentIsRight = virtualSrcFrame + 0.5 / scale + 1e-6 >= idx0 + 1.0;

    if (alpha <= 1e-4f || fetchT0 == fetchT1) {
        res.passthrough = true;
        res.passthroughTime = fetchT0;
    } else if (alpha >= 1.0f - 1e-4f) {
        res.passthrough = true;
        res.passthroughTime = fetchT1;
    } else {
        res.passthrough = false;
        res.passthroughTime = fetchT0;
    }
    return res;
}

// A regular-speed Resolve effect must always include the host picture at
// exactly outTime. Relative temporal requests can step through original
// pictures even when the clip has already been conformed to the timeline.
inline FrameMapResult AnchorTimelinePair(FrameMapResult map, double outTime,
                                         double minimum, double maximum) {
    map.passthroughTime = outTime;
    if (map.passthrough) return map;
    map.fetchT0 = map.currentIsRight ? outTime - 1.0 : outTime;
    map.fetchT1 = map.currentIsRight ? outTime : outTime + 1.0;
    if (map.fetchT0 < minimum || map.fetchT1 > maximum)
        map.passthrough = true;
    return map;
}

// Resolve supplies adjacent source pictures to temporal probes. Learn the
// 3:2 phase only from pictures delivered as CURRENT on different renders.
class PulldownPhase {
    int last = 0, mask = 31, locked = -1, transitions = 0;
    unsigned previous = 0;
    bool haveLast = false;
public:
    static int cycle(int tick, int origin) { return ((tick % 5) - origin + 10) % 5; }
    int origin() const { return locked; }

    int observe(int tick, unsigned picture) {
        if (locked >= 0) return locked;
        if (haveLast && std::abs(double(tick) - last) == 1) {
            const int later = std::max(tick, last);
            int compatible = 0;
            for (int phase = 0; phase < 5; ++phase) {
                const int step = cycle(later, phase);
                if ((step == 0 || step == 3) == (picture != previous))
                    compatible |= 1 << phase;
            }
            if (picture != previous) ++transitions;
            mask &= compatible;
            if (!mask) {
                mask = compatible;
                transitions = picture != previous ? 1 : 0;
            }
            for (int phase = 0; phase < 5; ++phase)
                if (transitions >= 2 && mask == (1 << phase)) locked = phase;
        } else if (!haveLast || tick != last) {
            mask = 31;
            transitions = 0;
        }
        previous = picture;
        last = tick;
        haveLast = true;
        return locked;
    }
};

inline FrameMapResult MapPulldown(double time, double maximum, int phase) {
    FrameMapResult map;
    map.passthroughTime = map.fetchT0 = time;
    map.fetchT1 = time + 1;
    const int step = PulldownPhase::cycle(static_cast<int>(std::llround(time)), phase);
    map.alpha = ((step * 2) % 5) / 5.f;
    map.passthrough = step == 0 || map.fetchT1 > maximum;
    return map;
}
