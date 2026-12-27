#pragma once

#include <algorithm>
#include <cmath>

enum class TargetFpsMode : int {
    kFollowTimeline = 0,
    kManualSlowMo = 1,
    kManualCadence = 2,
};

struct FrameMapResult {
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
