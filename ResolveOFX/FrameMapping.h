#pragma once

#include <algorithm>
#include <cmath>

enum class TargetFpsMode : int {
    kFollowTimeline = 0,
    kManualSlowMo = 1,
    kManualCadence = 2,
};

inline double SnapNTSC(double fps) {
    if (std::abs(fps - 23.976) < 0.005 || std::abs(fps - 23.98) < 0.005) return 24000.0 / 1001.0;
    if (std::abs(fps - 29.97) < 0.005) return 30000.0 / 1001.0;
    if (std::abs(fps - 59.94) < 0.01) return 60000.0 / 1001.0;
    if (std::abs(fps - 119.88) < 0.02) return 120000.0 / 1001.0;
    return fps;
}

// Resolve may expose the conformed rate in both properties. In that case
// there is no way to tell native high-rate media from repeated film frames.
inline double SelectSourceRate(double timeline, double unmapped, double mapped,
                               double fallback, bool manual) {
    auto valid = [](double fps) { return std::isfinite(fps) && fps > 0 && fps <= 1000; };
    timeline = SnapNTSC(timeline);
    unmapped = SnapNTSC(unmapped);
    mapped = SnapNTSC(mapped);
    fallback = SnapNTSC(fallback);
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

// One clock per clip. No playback history or per-render phase guesses.
inline FrameMapResult MapClock(double time, double maximum, double period,
                               double offset, int fixedPhase = -1) {
    FrameMapResult m;
    m.fetchT0 = m.passthroughTime = time;
    m.fetchT1 = time + 1;
    if (!(period > 1)) return m;
    const double pos = fixedPhase >= 0 ? (time - fixedPhase) / 2.5
                                       : time / period + offset;
    m.alpha = float(std::max(0., pos - std::floor(pos + 1e-8)));
    m.passthrough = m.alpha <= 1e-7f || m.fetchT1 > maximum;
    return m;
}

// Extend the last same-shot pair over both source exposures. End exactly
// on the outgoing picture at the final timeline tick before the cut.
inline float OutgoingAlpha(float alpha, double period, bool lastPicture) {
    const double pos = (lastPicture ? 1. : 0.) + alpha;
    const double remaining = std::max(0., std::ceil((2.-pos)*period - 1e-6) - 1.);
    return float(pos / (pos + remaining/period));
}

// Hybrid stateless-clock auto-calibrator:
// Learns the clip's exact double-precision clock offset arc [arcStart, arcStart + arcLen)
// ONLY from clean repeat transitions (where T-1 != T and either T-2 == T-1 or T == T+1),
// ignoring 60 fps Dynamic Zoom / grain bursts ([1,1,1...]) and static holds while rendering
// via the stateless MapClock.
class HybridClockCalibrator {
    static constexpr int kRingSize = 64;
    struct Entry {
        int tick = 0;
        unsigned pic = 0;
        uint8_t votedMask = 0;
        bool valid = false;
    };
    Entry ring_[kRingSize]{};
    int ringPos_ = 0;
    double period_ = 0.0;
    double arcStart_ = 0.0;
    double arcLen_ = 1.0;
    bool hasLock_ = false;

    static double posMod1(double x) {
        double r = std::fmod(x, 1.0);
        return r < 0.0 ? r + 1.0 : r;
    }

    static void intersectArc(double aS, double aL, double bS, double bL, double& outS, double& outL) {
        const double d = posMod1(bS - aS);
        outS = 0.0;
        outL = 0.0;
        for (double shift : {0.0, -1.0}) {
            const double lo = (std::max)(0.0, d + shift);
            const double hi = (std::min)(aL, d + shift + bL);
            if (hi - lo > outL) {
                outL = hi - lo;
                outS = posMod1(aS + lo);
            }
        }
    }

    Entry* findEntry(int tick) {
        for (auto& e : ring_) {
            if (e.valid && e.tick == tick) return &e;
        }
        return nullptr;
    }

    void resetForPeriod(double period) {
        period_ = period;
        arcStart_ = 0.0;
        arcLen_ = 1.0;
        hasLock_ = false;
        for (auto& e : ring_) e.valid = false;
        ringPos_ = 0;
    }

    void applyConstraint(int T, bool prevHeld, bool nextHeld) {
        const double P = period_;
        if (P <= 1.0) return;
        const double invP = 1.0 / P;
        double cS = posMod1(-static_cast<double>(T) / P);
        double cL = invP;
        if (nextHeld && 2.0 * invP < 1.0) {
            cL = (std::min)(cL, 1.0 - invP);
        }
        if (prevHeld && 2.0 * invP > 1.0) {
            const double extra = 2.0 * invP - 1.0;
            if (extra < cL) {
                cS = posMod1(cS + extra);
                cL -= extra;
            }
        }
        if (!hasLock_) {
            arcStart_ = cS;
            arcLen_ = cL;
            hasLock_ = true;
            return;
        }
        double nS = 0.0, nL = 0.0;
        intersectArc(arcStart_, arcLen_, cS, cL, nS, nL);
        if (nL > 1e-9) {
            arcStart_ = nS;
            arcLen_ = nL;
        } else {
            // Self-heal on clip trim/slip edit.
            arcStart_ = cS;
            arcLen_ = cL;
        }
    }

public:
    bool locked() const { return hasLock_; }

    double offset() const {
        if (!hasLock_) return 0.0;
        if (std::abs(period_ - 2.5) < 1e-6 && arcLen_ <= 0.25) {
            return posMod1(std::round(arcStart_ * 5.0) / 5.0);
        }
        if (std::abs(period_ - std::round(period_)) < 1e-6) {
            const double pInt = std::round(period_);
            if (arcLen_ <= (1.0 / pInt) + 1e-3) {
                return posMod1(std::round(arcStart_ * pInt) / pInt);
            }
        }
        return posMod1(arcStart_ + 0.5 * arcLen_);
    }

    double observe(int tick, unsigned picture, double period) {
        if (period <= 1.0) return 0.0;
        if (std::abs(period - period_) > 1e-4) {
            resetForPeriod(period);
        }
        if (Entry* existing = findEntry(tick)) {
            if (existing->pic != picture) {
                existing->pic = picture;
                existing->votedMask = 0;
            }
        } else {
            ring_[ringPos_] = {tick, picture, 0, true};
            ringPos_ = (ringPos_ + 1) % kRingSize;
        }

        for (int candT : {tick - 1, tick, tick + 1}) {
            Entry* cur = findEntry(candT);
            const Entry* prev = findEntry(candT - 1);
            if (!cur || !prev || cur->pic == prev->pic) continue;

            const Entry* prev2 = findEntry(candT - 2);
            const Entry* next1 = findEntry(candT + 1);
            const bool prevHeld = (prev2 != nullptr && prev2->pic == prev->pic);
            const bool nextHeld = (next1 != nullptr && next1->pic == cur->pic);
            const bool clean = (period >= 2.0) ? (prevHeld && nextHeld) : (prevHeld || nextHeld);
            const uint8_t mask = (prevHeld ? 1u : 0u) | (nextHeld ? 2u : 0u);
            if (clean && cur->votedMask != mask) {
                cur->votedMask = mask;
                applyConstraint(candT, prevHeld, nextHeld);
            }
        }
        return offset();
    }
};
