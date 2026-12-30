#include "MaxineVFGPlugin.h"

#include "FrameMapping.h"
#include "RenderTrace.h"
#include "SceneCut.h"
#include "MaxineEngine.h"

#include "ofxsImageEffect.h"
#include "ofxsLog.h"
#include "ofxsMultiThread.h"
#include "ofxsProcessing.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <cmath>
#include <memory>
#include <string>

#define kPluginName "Maxine VFG"
#define kPluginGrouping "NVIDIA Maxine"
#define kPluginDescription "GPU-accelerated frame rate up-conversion and smooth slow motion using NVIDIA Maxine Video Frame Generation."
#define kPluginIdentifier "com.VFGPlayer.MaxineVFG"
#define kPluginVersionMajor 1
#define kPluginVersionMinor 13

#define kSupportsTiles false
#define kSupportsMultiResolution false
#define kSupportsMultipleClipPARs false

namespace {

constexpr const char* kParamTargetFpsMode = "targetFpsMode";
constexpr const char* kParamManualTargetFps = "manualTargetFps";
constexpr const char* kParamSourceFpsMode = "sourceFpsMode";
constexpr const char* kParamManualSourceFps = "manualSourceFps";
constexpr const char* kParamQuality = "quality";
constexpr const char* kParamAutoShotChange = "autoShotChange";
constexpr const char* kParamSdkCuts = "useMaxineSdkCuts";
constexpr const char* kParamCutSensitivity = "cutSensitivity";
constexpr const char* kParamCadenceMode = "cadenceMode";
constexpr const char* kParamPhase = "pulldownPhase";
constexpr const char* kParamDiagnostic = "diagnosticMode";
constexpr const char* kParamForceCut = "forceCut";

}  // namespace

static std::atomic<uint64_t> nextOwner{1};

static bool SameBounds(OfxRectI a, OfxRectI b) {
    return a.x1 == b.x1 && a.y1 == b.y1 && a.x2 == b.x2 && a.y2 == b.y2;
}

static bool IsPulldown32(double period) {
    return std::abs(period - 2.5) < 0.01;
}

static bool IsUpsampleFollow(double period) {
    return period > 1.0 + 1e-4;
}

static bool ValidImage(OFX::Image* image) {
    if (!image || !image->getPixelData() || !image->getRowBytes() ||
        image->getPixelComponents() != OFX::ePixelComponentRGBA ||
        image->getPixelDepth() != OFX::eBitDepthFloat) return false;
    const auto b = image->getBounds();
    return ValidStride(b.x2 - b.x1, b.y2 - b.y1, image->getRowBytes());
}

extern void LaunchWindowCopy(void*, int, int, const float*, int, int, int, int, int, float*, int);
extern void LaunchCopyRGBA32F(void* stream, int width, int height, const float* src, int srcRowBytes, float* dst, int dstRowBytes);

class MaxineVFGProcessor : public OFX::ImageProcessor {
public:
    explicit MaxineVFGProcessor(OFX::ImageEffect& p_Instance)
        : OFX::ImageProcessor(p_Instance) {}

    virtual void processImagesCUDA() override;
    virtual void multiThreadProcessImages(OfxRectI p_ProcWindow) override;

    void setSrcImgs(OFX::Image* src0, OFX::Image* src1, bool currentIsRight) {
        _currentIsRight = currentIsRight;
        _src0 = src0;
        _src1 = src1;
    }

    RenderTrace* trace = nullptr;
    uint64_t owner = 0;
    void setParams(float alpha, bool passthrough, int quality, bool autoShotChange, bool sdkCuts, float cutSensitivity, bool forceCut, double timelineTime) {
        _alpha = alpha;
        _passthrough = passthrough;
        _quality = quality;
        _autoShotChange = autoShotChange;
        _sdkCuts = sdkCuts;
        _cutSensitivity = cutSensitivity;
        _forceCut = forceCut;
        _timelineTime = timelineTime;
    }

private:
    OFX::Image* _src0 = nullptr;
    OFX::Image* _src1 = nullptr;
    float _alpha = 0.0f;
    bool _currentIsRight = false;
    bool _passthrough = true;
    int _quality = 2;
    bool _autoShotChange = true;
    bool _sdkCuts = true;
    float _cutSensitivity = static_cast<float>(kDefaultCutSensitivity);
    bool _forceCut = false;
    double _timelineTime = -1e9;
};

void MaxineVFGProcessor::processImagesCUDA() {
    if (!_src0 || !_dstImg) return;

    const OfxRectI& bounds = _src0->getBounds();
    const int width = bounds.x2 - bounds.x1;
    const int height = bounds.y2 - bounds.y1;
    if (width <= 0 || height <= 0) return;

    const float* in0 = static_cast<const float*>(_src0->getPixelData());
    const float* in1 = _src1 ? static_cast<const float*>(_src1->getPixelData()) : in0;
    float* out = static_cast<float*>(_dstImg->getPixelData());
    const int rb0 = _src0->getRowBytes();
    const int rb1 = _src1 ? _src1->getRowBytes() : rb0;
    const int rbOut = _dstImg->getRowBytes();

    const auto db = _dstImg->getBounds();
    if (!SameBounds(bounds, db) || !SameBounds(db, _renderWindow)) {
        if (trace) *trace << " result=window-copy";
        const auto r = _renderWindow;
        auto dst = reinterpret_cast<unsigned char*>(out) +
            ptrdiff_t(r.y1 - db.y1) * rbOut + ptrdiff_t(r.x1 - db.x1) * 16;
        LaunchWindowCopy(_pCudaStream, r.x2-r.x1, r.y2-r.y1,
            _currentIsRight ? in1 : in0, _currentIsRight ? rb1 : rb0,
            width, height, r.x1-bounds.x1, r.y1-bounds.y1,
            reinterpret_cast<float*>(dst), rbOut);
        return;
    }
    if (_passthrough || !in1 || in0 == in1) {
        if (trace) *trace << (_passthrough ? " result=passthrough" : " result=same-buffer");
        MaxineEngine::Instance().NotePassthrough(width, height, _quality, _timelineTime, owner, _sdkCuts);
        LaunchCopyRGBA32F(_pCudaStream, width, height, in0, rb0, out, rbOut);
        return;
    }

    std::string err;
    const char* decision = "unknown";
    if (!MaxineEngine::Instance().InterpolateRGBA32F(
            _pCudaStream, width, height, _quality, _autoShotChange && !_sdkCuts,
            _alpha, _forceCut, in0, in1, out, &err, _currentIsRight,
            _cutSensitivity, rb0, rb1, rbOut, _timelineTime, owner, trace ? &decision : nullptr, _sdkCuts)) {
        if (trace) *trace << " result=fallback error=" << err;
        OFX::Log::print("MaxineVFG fallback to copy: %s\n", err.c_str());
        LaunchCopyRGBA32F(
            _pCudaStream, width, height,
            _currentIsRight ? in1 : in0,
            _currentIsRight ? rb1 : rb0,
            out, rbOut);
    } else if (trace) *trace << " result=" << decision;
}

void MaxineVFGProcessor::multiThreadProcessImages(OfxRectI p_ProcWindow) {
    bool hold = _passthrough || _forceCut;
    if (_autoShotChange && !hold && _src0 && _src1) {
        const auto bounds = _src0->getBounds();
        CutStats stats{};
        for (int i = 0; i < CutStats::count; ++i) {
            const int x = bounds.x1 + CutStats::x(i, bounds.x2 - bounds.x1);
            const int y = bounds.y1 + CutStats::y(i, bounds.y2 - bounds.y1);
            auto a = static_cast<const float*>(_src0->getPixelAddress(x, y));
            auto b = static_cast<const float*>(_src1->getPixelAddress(x, y));
            if (a && b) stats.sample(a, b);
        }
        hold = stats.cut(_cutSensitivity);
    }
    for (int y = p_ProcWindow.y1; y < p_ProcWindow.y2; ++y) {
        if (_effect.abort()) break;
        float* dstPix = static_cast<float*>(_dstImg->getPixelAddress(p_ProcWindow.x1, y));

        for (int x = p_ProcWindow.x1; x < p_ProcWindow.x2; ++x) {
            const float* p0 = _src0 ? static_cast<const float*>(_src0->getPixelAddress(x, y)) : nullptr;
            const float* p1 = _src1 ? static_cast<const float*>(_src1->getPixelAddress(x, y)) : p0;
            if (p0 && p1 && !hold) {
                const float inv = 1.0f - _alpha;
                for (int c = 0; c < 4; ++c) {
                    dstPix[c] = p0[c] * inv + p1[c] * _alpha;
                }
            } else if (p0) {
                for (int c = 0; c < 4; ++c) {
                    dstPix[c] = (_currentIsRight && p1 ? p1 : p0)[c];
                }
            } else {
                for (int c = 0; c < 4; ++c) {
                    dstPix[c] = 0.0f;
                }
            }
            dstPix += 4;
        }
    }
}

class MaxineVFGPlugin : public OFX::ImageEffect {
public:
    explicit MaxineVFGPlugin(OfxImageEffectHandle p_Handle);

    virtual void render(const OFX::RenderArguments& p_Args) override;
    virtual void getFramesNeeded(const OFX::FramesNeededArguments& p_Args, OFX::FramesNeededSetter& p_Setter) override;
    virtual void changedParam(const OFX::InstanceChangedArgs& p_Args, const std::string& p_ParamName) override;

private:
    const uint64_t owner = nextOwner++;
    FrameMapResult computeMappingAt(double time, double& period) const;
    std::mutex calibratorMutex;
    HybridClockCalibrator clockCalibrator;
    OFX::ChoiceParam* m_CadenceMode = nullptr;
    OFX::DoubleParam* m_Offset = nullptr;
    OFX::IntParam* m_Phase = nullptr;
    void updateParamStates(double time);

    OFX::Clip* m_DstClip = nullptr;
    OFX::Clip* m_SrcClip = nullptr;

    OFX::ChoiceParam* m_TargetFpsMode = nullptr;
    OFX::DoubleParam* m_ManualTargetFps = nullptr;
    OFX::ChoiceParam* m_SourceFpsMode = nullptr;
    OFX::DoubleParam* m_ManualSourceFps = nullptr;
    OFX::ChoiceParam* m_Quality = nullptr;
    OFX::BooleanParam* m_AutoShotChange = nullptr;
    OFX::BooleanParam* m_SdkCuts = nullptr;
    OFX::DoubleParam* m_CutSensitivity = nullptr;
    OFX::BooleanParam* m_Diagnostic = nullptr;
    OFX::BooleanParam* m_ForceCut = nullptr;
};

MaxineVFGPlugin::MaxineVFGPlugin(OfxImageEffectHandle p_Handle)
    : OFX::ImageEffect(p_Handle) {
    m_DstClip = fetchClip(kOfxImageEffectOutputClipName);
    m_SrcClip = fetchClip(kOfxImageEffectSimpleSourceClipName);

    m_TargetFpsMode = fetchChoiceParam(kParamTargetFpsMode);
    m_ManualTargetFps = fetchDoubleParam(kParamManualTargetFps);
    m_SourceFpsMode = fetchChoiceParam(kParamSourceFpsMode);
    m_ManualSourceFps = fetchDoubleParam(kParamManualSourceFps);
    m_Quality = fetchChoiceParam(kParamQuality);
    m_AutoShotChange = fetchBooleanParam(kParamAutoShotChange);
    m_SdkCuts = fetchBooleanParam(kParamSdkCuts);
    m_CutSensitivity = fetchDoubleParam(kParamCutSensitivity);
    m_CadenceMode = fetchChoiceParam(kParamCadenceMode);
    m_Offset = fetchDoubleParam("sourceClockOffset");
    m_Phase = fetchIntParam(kParamPhase);
    m_Diagnostic = fetchBooleanParam(kParamDiagnostic);
    m_ForceCut = fetchBooleanParam(kParamForceCut);

    updateParamStates(0.0);
}

void MaxineVFGPlugin::updateParamStates(double time) {
    int targetMode = 0;
    int cadenceMode = 0;
    bool autoShot = true;
    bool sdkCuts = true;
    m_TargetFpsMode->getValueAtTime(time, targetMode);
    m_CadenceMode->getValueAtTime(time, cadenceMode);
    m_AutoShotChange->getValueAtTime(time, autoShot);
    m_SdkCuts->getValueAtTime(time, sdkCuts);

    const bool follow = (targetMode == static_cast<int>(TargetFpsMode::kFollowTimeline));
    m_ManualTargetFps->setEnabled(!follow);
    m_CadenceMode->setEnabled(follow);
    m_Phase->setEnabled(follow && cadenceMode != 0);
    m_Offset->setEnabled(follow && cadenceMode != 0);
    m_SdkCuts->setEnabled(autoShot);
    m_CutSensitivity->setEnabled(autoShot && !sdkCuts);
}

void MaxineVFGPlugin::changedParam(const OFX::InstanceChangedArgs& p_Args, const std::string& p_ParamName) {
    if (p_ParamName == kParamTargetFpsMode ||
        p_ParamName == kParamSourceFpsMode ||
        p_ParamName == kParamCadenceMode ||
        p_ParamName == kParamAutoShotChange ||
        p_ParamName == kParamSdkCuts) {
        updateParamStates(p_Args.time);
    }
}

FrameMapResult MaxineVFGPlugin::computeMappingAt(double time, double& period) const {
    const OfxRangeD range = m_SrcClip->getFrameRange();
    const double timelineFps = m_DstClip ? m_DstClip->getFrameRate() : 24.0;

    int srcMode = 0;
    m_SourceFpsMode->getValueAtTime(time, srcMode);
    double fallback = 24.0;
    m_ManualSourceFps->getValueAtTime(time, fallback);
    double unmapped = 0.0;
    if (!srcMode) {
        try {
            unmapped = m_SrcClip->getUnmappedFrameRate();
        } catch (const std::exception&) {
            // Some hosts omit the unmapped property or return an error for it.
        }
    }
    const double srcFps = SelectSourceRate(timelineFps, unmapped,
        srcMode ? 0.0 : m_SrcClip->getFrameRate(), fallback, srcMode != 0);

    int targetModeInt = 0;
    m_TargetFpsMode->getValueAtTime(time, targetModeInt);
    double manualTargetFps = timelineFps;
    m_ManualTargetFps->getValueAtTime(time, manualTargetFps);

    auto map = ComputeFrameMapping(
        time,
        range.min,
        range.max,
        timelineFps,
        srcFps,
        static_cast<TargetFpsMode>(targetModeInt),
        manualTargetFps);
    if (targetModeInt == static_cast<int>(TargetFpsMode::kFollowTimeline)) {
        period = srcFps > 0 ? timelineFps / srcFps : 0.;
        if (srcFps >= timelineFps) map.passthrough = true;
        return AnchorTimelinePair(map, time, range.min, range.max);
    }
    return map;
}

void MaxineVFGPlugin::getFramesNeeded(const OFX::FramesNeededArguments& p_Args, OFX::FramesNeededSetter& p_Setter) {
    double period = 0;
    const FrameMapResult map = computeMappingAt(p_Args.time, period);
    if (IsUpsampleFollow(period) || std::abs(period - 1.) < 1e-6) {
        const auto range = m_SrcClip->getFrameRange();
        OfxRangeD frames{std::max(range.min, p_Args.time - (IsUpsampleFollow(period) ? 0. : 2.)),
                         std::min(range.max, p_Args.time + 1.)};
        p_Setter.setFramesNeeded(*m_SrcClip, frames);
        return;
    }
    OfxRangeD frameRange{};
    if (map.passthrough) {
        frameRange.min = map.passthroughTime;
        frameRange.max = map.passthroughTime;
    } else {
        frameRange.min = (std::min)(map.fetchT0, map.fetchT1);
        frameRange.max = (std::max)(map.fetchT0, map.fetchT1);
    }
    p_Setter.setFramesNeeded(*m_SrcClip, frameRange);
}

void MaxineVFGPlugin::render(const OFX::RenderArguments& p_Args) {
    if (m_DstClip->getPixelDepth() != OFX::eBitDepthFloat ||
        m_DstClip->getPixelComponents() != OFX::ePixelComponentRGBA) {
        OFX::throwSuiteStatusException(kOfxStatErrUnsupported);
    }

    RenderTrace trace;
    m_Diagnostic->getValueAtTime(p_Args.time, trace.enabled);
    if (trace.enabled) {
        int mode = 0;
        m_TargetFpsMode->getValueAtTime(p_Args.time, mode);
        trace << "instance=" << owner << " t=" << p_Args.time << " mode=" << mode
              << " cuda=" << p_Args.isEnabledCudaRender << " fps=" << m_DstClip->getFrameRate()
              << " mapped=" << m_SrcClip->getFrameRate();
        static std::atomic<uint64_t> request{0};
        trace << " version=1.13 request=" << ++request
              << " sequential=" << p_Args.sequentialRenderStatus
              << " interactive=" << p_Args.interactiveRenderStatus
              << " draft=" << p_Args.renderQualityDraft
              << " scale=" << p_Args.renderScale.x << "/" << p_Args.renderScale.y
              << " context=" << int(getContext());
        if (auto host=OFX::getImageEffectHostDescription()) {
            const auto& contexts=host->_supportedContexts;
            trace << " temporal=" << host->temporalClipAccess
                  << " retimerAdvertised=" << (std::find(contexts.begin(),contexts.end(),
                      OFX::eContextRetimer)!=contexts.end());
        }
        try {
            const auto range=m_SrcClip->getFrameRange();
            const auto output=m_DstClip->getFrameRange();
            trace << " range=" << range.min << "/" << range.max
                  << " outputRange=" << output.min << "/" << output.max;
        } catch (...) { trace << " rangeUnavailable=1"; }
        try {
            double rate=m_SrcClip->getUnmappedFrameRate();
            trace << " unmapped=" << rate;
            auto raw=m_SrcClip->getUnmappedFrameRange();
            trace << " unmappedRange=" << raw.min << "/" << raw.max;
        } catch (...) { trace << " unmappedUnavailable=1"; }
    }
    std::unique_ptr<OFX::Image> dst(m_DstClip->fetchImage(p_Args.time));
    if (!dst) {
        OFX::throwSuiteStatusException(kOfxStatFailed);
    }

    std::unique_ptr<OFX::Image> src0;
    std::unique_ptr<OFX::Image> src1;
    bool passthrough = true;
    float alpha = 0.0f;
    bool currentIsRight = false;

    double period = 0;
    auto map = computeMappingAt(p_Args.time, period);
    trace << " period=" << period;

    int quality = 2;
    bool autoShot = true;
    bool useSdkCuts = true;
    double cutSensitivity = kDefaultCutSensitivity;
    bool forceCut = false;
    m_Quality->getValueAtTime(p_Args.time, quality);
    m_AutoShotChange->getValueAtTime(p_Args.time, autoShot);
    m_SdkCuts->getValueAtTime(p_Args.time, useSdkCuts);
    m_CutSensitivity->getValueAtTime(p_Args.time, cutSensitivity);
    m_ForceCut->getValueAtTime(p_Args.time, forceCut);

    if (IsUpsampleFollow(period)) {
        const auto range = m_SrcClip->getFrameRange();
        const double t = p_Args.time;
        src0.reset(m_SrcClip->fetchImage(t));
        if (!ValidImage(src0.get())) OFX::throwSuiteStatusException(kOfxStatFailed);

        int cadenceMode = 0;
        m_CadenceMode->getValueAtTime(t, cadenceMode);
        if (cadenceMode == 0) {
            const auto b = src0->getBounds();
            const int w = b.x2 - b.x1, h = b.y2 - b.y1;
            unsigned fingerprint = 2166136261u;
            bool ok = true;
            if (p_Args.isEnabledCudaRender) {
                ComparisonTrace sample;
                auto data = static_cast<const float*>(src0->getPixelData());
                int pitch = src0->getRowBytes();
                ok = MaxineEngine::Instance().FramesIdenticalCUDA(
                    p_Args.pCudaStream, w, h, data, pitch, data, pitch, &sample);
                fingerprint = sample.current;
            } else {
                for (int j = 0; j < CutStats::count; ++j) {
                    auto pixel = static_cast<const unsigned char*>(src0->getPixelAddress(
                        b.x1 + CutStats::x(j, w), b.y1 + CutStats::y(j, h)));
                    if (!pixel) { ok = false; break; }
                    for (int c = 0; c < 16; ++c) fingerprint = (fingerprint ^ pixel[c]) * 16777619u;
                }
            }
            double learnedOffset = 0.0;
            bool isLocked = false;
            {
                std::lock_guard<std::mutex> lock(calibratorMutex);
                if (ok) learnedOffset = clockCalibrator.observe(static_cast<int>(std::llround(t)), fingerprint, period);
                else learnedOffset = clockCalibrator.offset();
                isLocked = clockCalibrator.locked();
            }
            map = MapClock(t, range.max, period, learnedOffset, -1);
            trace << " cadence=auto locked=" << isLocked << " offset=" << learnedOffset << " clockAlpha=" << map.alpha;
        } else {
            int phase = -1;
            if (IsPulldown32(period)) m_Phase->getValueAtTime(t, phase);
            double offset = 0;
            m_Offset->getValueAtTime(t, offset);
            map = MapClock(t, range.max, period, offset, phase);
            trace << " cadence=manual phase=" << phase << " offset=" << offset << " clockAlpha=" << map.alpha;
        }
    }
    if (std::abs(period - 1.) < 1e-6) {
        // Native-rate animation on twos: only interpolate the second exposure.
        const auto range = m_SrcClip->getFrameRange();
        std::unique_ptr<OFX::Image> curr(m_SrcClip->fetchImage(p_Args.time));
        if (!ValidImage(curr.get())) OFX::throwSuiteStatusException(kOfxStatFailed);
        const int maxSpan = 2;
        auto isSame = [&](OFX::Image* a, OFX::Image* b) -> bool {
            if (!ValidImage(b)) { trace << ":invalid-image"; return false; }
            const OfxRectI& ba = a->getBounds();
            const OfxRectI& bb = b->getBounds();
            const int wa = ba.x2 - ba.x1;
            const int ha = ba.y2 - ba.y1;
            if (!SameBounds(ba, bb)) {
                trace << ":bounds-mismatch";
                return false;
            }
            if (p_Args.isEnabledCudaRender) {
                ComparisonTrace pair;
                bool same = MaxineEngine::Instance().FramesIdenticalCUDA(
                    p_Args.pCudaStream, wa, ha,
                    static_cast<const float*>(a->getPixelData()), a->getRowBytes(),
                    static_cast<const float*>(b->getPixelData()), b->getRowBytes(), trace.enabled ? &pair : nullptr);
                if (trace.enabled) trace << ":" << pair.status << ":" << pair.current << "/"
                    << pair.neighbor << ":rgb=" << pair.maxRGB << ":alpha=" << pair.maxAlpha;
                return same;
            }
            for (int y = ba.y1; y < ba.y2; ++y) {
                if (std::memcmp(a->getPixelAddress(ba.x1,y), b->getPixelAddress(ba.x1,y),
                                size_t(wa) * 16)) { trace << ":cpu-different"; return false; }
            }
            trace << ":cpu-equal";
            return true;
        };

        double runStart = p_Args.time;
        for (int k = 1; k <= maxSpan; ++k) {
            const double t = p_Args.time - k;
            if (t < range.min) break;
            trace << " probe=" << t;
            std::unique_ptr<OFX::Image> probe(m_SrcClip->fetchImage(t));
            if (!isSame(curr.get(), probe.get())) break;
            runStart = t;
        }

        const int offset = static_cast<int>(std::llround(p_Args.time - runStart));
        const double next = p_Args.time + 1.;
        if (offset == 1 && next <= range.max) {
            trace << " probe=" << next;
            std::unique_ptr<OFX::Image> probe(m_SrcClip->fetchImage(next));
            if (probe && !isSame(curr.get(), probe.get())) src1 = std::move(probe);
        }
        src0 = std::move(curr);
        passthrough = !src1;
        alpha = passthrough ? 0.f : .5f;
        trace << " offset=" << offset << " next=" << bool(src1);
    } else {
        trace << " map=" << map.fetchT0 << "/" << map.fetchT1 << " hold=" << map.passthroughTime;
        passthrough = map.passthrough;
        alpha = map.alpha;
        currentIsRight = map.currentIsRight;

        if (passthrough) {
            if (!src0) src0.reset(m_SrcClip->fetchImage(map.passthroughTime));
            if (!src0) {
                src0.reset(m_SrcClip->fetchImage(p_Args.time));
            }
        } else {
            if (map.currentIsRight) {
                if (!src1) src1.reset(m_SrcClip->fetchImage(map.fetchT1));
                src0.reset(m_SrcClip->fetchImage(map.fetchT0));
            } else {
                if (!src0) src0.reset(m_SrcClip->fetchImage(map.fetchT0));
                if (!src1) src1.reset(m_SrcClip->fetchImage(map.fetchT1));
            }
            if (!src0 && src1) {
                src0 = std::move(src1);
                passthrough = true;
            } else if (src0 && !src1) {
                passthrough = true;
            }
        }
    }

    if (!src0) {
        OFX::throwSuiteStatusException(kOfxStatFailed);
    }

    if (!ValidImage(dst.get()) || !ValidImage(src0.get()))
        OFX::throwSuiteStatusException(kOfxStatErrValue);
    if (src1 && (!ValidImage(src1.get()) || !SameBounds(src0->getBounds(), src1->getBounds()))) {
        if (currentIsRight && ValidImage(src1.get())) src0 = std::move(src1);
        src1.reset();
        passthrough = true;
    }
    if (src0->getPixelDepth() != dst->getPixelDepth() ||
        src0->getPixelComponents() != dst->getPixelComponents()) {
        OFX::throwSuiteStatusException(kOfxStatErrValue);
    }

    MaxineVFGProcessor proc(*this);
    trace << " alpha=" << alpha << " pass=" << passthrough << " autoCut=" << autoShot
          << " sdkCut=" << (autoShot && useSdkCuts) << " forceCut=" << forceCut << " quality=" << quality;
    if (trace.enabled) proc.trace = &trace;
    proc.owner = owner;
    proc.setDstImg(dst.get());
    proc.setSrcImgs(src0.get(), src1.get(), currentIsRight && !passthrough);
    proc.setGPURenderArgs(p_Args);
    proc.setRenderWindow(p_Args.renderWindow);
    proc.setParams(alpha, passthrough, quality, autoShot, autoShot && useSdkCuts, static_cast<float>(cutSensitivity), forceCut, p_Args.time);
    proc.process();
    if (!trace.enabled || !IsUpsampleFollow(period)) return;

    // Inspect the actual pair and output after rendering. Additional host
    // requests are read-only and never participate in frame selection.
    auto describeImage=[&](const char* label, OFX::Image* image) {
        trace << " " << label << "=";
        if (!ValidImage(image)) { trace << "missing"; return; }
        auto r=image->getBounds();
        int w=r.x2-r.x1,h=r.y2-r.y1;
        if (p_Args.isEnabledCudaRender) {
            ComparisonTrace pair;
            auto data=static_cast<const float*>(image->getPixelData());
            int pitch=image->getRowBytes();
            if (MaxineEngine::Instance().FramesIdenticalCUDA(p_Args.pCudaStream,
                    w,h,data,pitch,data,pitch,&pair)) trace << pair.current;
            else trace << "probe-error";
        } else {
            unsigned hash=2166136261u;
            for(int i=0;i<CutStats::count;++i) {
                auto p=static_cast<const unsigned char*>(image->getPixelAddress(
                    r.x1+CutStats::x(i,w),r.y1+CutStats::y(i,h)));
                if(!p) { trace << "missing"; return; }
                for(int j=0;j<16;++j) hash=(hash^p[j])*16777619u;
            }
            trace << hash;
        }
    };
    try {
        describeImage("left",src0.get());
        describeImage("right",src1.get());
        describeImage("output",dst.get());
        auto range=m_SrcClip->getFrameRange();
        auto sample=[&](const char* label,double delta) {
            const double time=p_Args.time+delta;
            if(time<range.min || time>range.max) { trace << " " << label << "=outside"; return; }
            try {
                std::unique_ptr<OFX::Image> img(m_SrcClip->fetchImage(time));
                describeImage(label,img.get());
            } catch (...) { trace << " " << label << "=unsupported"; }
        };
        sample("prev",-1.);
        sample("minusHalf",-.5);
        sample("current",0.);
        sample("plusHalf",.5);
        sample("next",1.);
        sample("next2",2.);
    } catch (...) { trace << " probeUnavailable=1"; }
}

MaxineVFGPluginFactory::MaxineVFGPluginFactory()
    : OFX::PluginFactoryHelper<MaxineVFGPluginFactory>(kPluginIdentifier, kPluginVersionMajor, kPluginVersionMinor) {}

void MaxineVFGPluginFactory::describe(OFX::ImageEffectDescriptor& p_Desc) {
    p_Desc.setLabels(kPluginName, kPluginName, kPluginName);
    p_Desc.setPluginGrouping(kPluginGrouping);
    p_Desc.setPluginDescription(kPluginDescription);

    p_Desc.addSupportedContext(OFX::eContextFilter);
    p_Desc.addSupportedContext(OFX::eContextGeneral);
    p_Desc.addSupportedBitDepth(OFX::eBitDepthFloat);

    p_Desc.setSingleInstance(false);
    p_Desc.setHostFrameThreading(false);
    p_Desc.setSupportsMultiResolution(kSupportsMultiResolution);
    p_Desc.setSupportsTiles(kSupportsTiles);
    p_Desc.setTemporalClipAccess(true);
    p_Desc.setRenderTwiceAlways(false);
    p_Desc.setSupportsMultipleClipPARs(kSupportsMultipleClipPARs);

#ifndef __APPLE__
    p_Desc.setSupportsCudaRender(true);
    p_Desc.setSupportsCudaStream(true);
#endif
}

void MaxineVFGPluginFactory::describeInContext(OFX::ImageEffectDescriptor& p_Desc, OFX::ContextEnum /*p_Context*/) {
    OFX::ClipDescriptor* srcClip = p_Desc.defineClip(kOfxImageEffectSimpleSourceClipName);
    srcClip->addSupportedComponent(OFX::ePixelComponentRGBA);
    srcClip->setTemporalClipAccess(true);
    srcClip->setSupportsTiles(kSupportsTiles);
    srcClip->setIsMask(false);

    OFX::ClipDescriptor* dstClip = p_Desc.defineClip(kOfxImageEffectOutputClipName);
    dstClip->addSupportedComponent(OFX::ePixelComponentRGBA);
    dstClip->setSupportsTiles(kSupportsTiles);

    OFX::PageParamDescriptor* page = p_Desc.definePageParam("Controls");

    auto* targetMode = p_Desc.defineChoiceParam(kParamTargetFpsMode);
    targetMode->setLabel("Target Frame Rate");
    targetMode->setHint("Follow Timeline matches the Resolve timeline frame rate by default; Manual modes override it.");
    targetMode->appendOption("Follow Timeline");
    targetMode->appendOption("Manual (Slow Motion)");
    targetMode->appendOption("Manual (Custom Cadence)");
    targetMode->setDefault(0);
    page->addChild(*targetMode);

    auto* manualTarget = p_Desc.defineDoubleParam(kParamManualTargetFps);
    manualTarget->setLabel("Manual Target FPS");
    manualTarget->setHint("Target frame rate used when Target Frame Rate is set to Manual.");
    manualTarget->setDefault(60.0);
    manualTarget->setRange(1.0, 240.0);
    manualTarget->setDisplayRange(12.0, 120.0);
    manualTarget->setIncrement(1.0);
    page->addChild(*manualTarget);

    auto* srcMode = p_Desc.defineChoiceParam(kParamSourceFpsMode);
    srcMode->setLabel("Source Frame Rate");
    srcMode->setHint("Auto checks original and mapped OFX rates. If both match a 47+ fps timeline, it uses the fallback below.");
    srcMode->appendOption("Auto (Clip FPS)");
    srcMode->appendOption("Manual");
    srcMode->setDefault(0);
    page->addChild(*srcMode);

    auto* manualSrc = p_Desc.defineDoubleParam(kParamManualSourceFps);
    manualSrc->setLabel("Manual / Auto Fallback FPS");
    manualSrc->setHint("Set this to the original media rate when Resolve only reports the timeline rate. For native high-rate footage set it to the timeline rate.");
    manualSrc->setDefault(24.0);
    manualSrc->setRange(1.0, 240.0);
    manualSrc->setDisplayRange(12.0, 60.0);
    manualSrc->setIncrement(0.001);
    manualSrc->setDigits(3);
    page->addChild(*manualSrc);

    auto* quality = p_Desc.defineChoiceParam(kParamQuality);
    quality->setLabel("Quality");
    quality->setHint("NVIDIA Maxine Video Frame Generation quality preset.");
    quality->appendOption("Low");
    quality->appendOption("Medium");
    quality->appendOption("High");
    quality->setDefault(2);
    page->addChild(*quality);

    auto* autoShot = p_Desc.defineBooleanParam(kParamAutoShotChange);
    autoShot->setLabel("Auto Scene Cut Detection");
    autoShot->setHint("Avoids warping across hard cuts (uses Maxine's native SDK detector by default, or the plugin's custom cut hold if unchecked below).");
    autoShot->setDefault(true);
    page->addChild(*autoShot);

    auto* sdkCuts = p_Desc.defineBooleanParam(kParamSdkCuts);
    sdkCuts->setLabel("Use Maxine Native Cut Detector");
    sdkCuts->setHint("Enabled by default: lets Maxine's native SDK handle scene cuts directly with no heuristic false positives. Uncheck to opt in to the plugin's custom cut hold and Scene Cut Sensitivity.");
    sdkCuts->setDefault(true);
    sdkCuts->setAnimates(false);
    page->addChild(*sdkCuts);

    auto* cutSens = p_Desc.defineDoubleParam(kParamCutSensitivity);
    cutSens->setLabel("Scene Cut Sensitivity");
    cutSens->setHint("Adjusts auto scene cut detection sensitivity (higher catches subtler or letterboxed cuts; lower avoids false triggers on fast pans).");
    cutSens->setDefault(kDefaultCutSensitivity);
    cutSens->setRange(0.0, 1.0);
    cutSens->setDisplayRange(0.0, 1.0);
    cutSens->setIncrement(0.05);
    page->addChild(*cutSens);

    auto* forceCut = p_Desc.defineBooleanParam(kParamForceCut);
    forceCut->setLabel("Force Scene Cut");
    forceCut->setHint("Keyframeable override to force a clean non-interpolated frame at this timestamp.");
    forceCut->setDefault(false);
    page->addChild(*forceCut);

    auto* cadenceMode = p_Desc.defineChoiceParam(kParamCadenceMode);
    cadenceMode->setLabel("Cadence Timing");
    cadenceMode->setHint("Auto calibrates the stateless clock automatically from clean repeats (ignoring 60 fps zoom bursts). Manual enables 3:2 Phase and Cadence Offset.");
    cadenceMode->appendOption("Auto (Calibrated Clock)");
    cadenceMode->appendOption("Manual (Offset / 3:2 Phase)");
    cadenceMode->setDefault(0);
    cadenceMode->setAnimates(false);
    page->addChild(*cadenceMode);

    auto* phase = p_Desc.defineIntParam(kParamPhase);
    phase->setLabel("3:2 Phase");
    phase->setHint("-1 uses OFX time, source rate and Cadence Offset. For fixed timing enter the first OFX frame of a three-frame hold modulo 5.");
    phase->setRange(-1,4);
    phase->setDisplayRange(-1,4);
    phase->setDefault(-1);
    phase->setAnimates(false);
    page->addChild(*phase);

    auto* offset = p_Desc.defineDoubleParam("sourceClockOffset");
    offset->setLabel("Cadence Offset");
    offset->setHint("Source-frame fraction added to the OFX source clock. Ignored for a fixed 3:2 Phase.");
    offset->setRange(0.,1.);
    offset->setDisplayRange(0.,1.);
    offset->setDigits(5);
    offset->setIncrement(.001);
    offset->setDefault(0.);
    offset->setAnimates(false);
    page->addChild(*offset);

    auto* diagnostic = p_Desc.defineBooleanParam(kParamDiagnostic);
    diagnostic->setLabel("Diagnostic Mode");
    diagnostic->setHint("Probe neighboring and half-frame images and log timing and render decisions to %LOCALAPPDATA%\\MaxineVFG-trace.log. Disable after testing.");
    diagnostic->setDefault(false);
    diagnostic->setAnimates(false);
    page->addChild(*diagnostic);
}

OFX::ImageEffect* MaxineVFGPluginFactory::createInstance(OfxImageEffectHandle p_Handle, OFX::ContextEnum /*p_Context*/) {
    return new MaxineVFGPlugin(p_Handle);
}

void OFX::Plugin::getPluginIDs(PluginFactoryArray& p_FactoryArray) {
    static MaxineVFGPluginFactory factory;
    p_FactoryArray.push_back(&factory);
}
