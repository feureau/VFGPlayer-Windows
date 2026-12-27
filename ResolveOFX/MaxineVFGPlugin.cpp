#include "MaxineVFGPlugin.h"

#include "FrameMapping.h"
#include "SceneCut.h"
#include "MaxineEngine.h"

#include "ofxsImageEffect.h"
#include "ofxsLog.h"
#include "ofxsMultiThread.h"
#include "ofxsProcessing.h"

#include <algorithm>
#include <memory>
#include <string>

#define kPluginName "Maxine VFG"
#define kPluginGrouping "NVIDIA Maxine"
#define kPluginDescription "GPU-accelerated frame rate up-conversion and smooth slow motion using NVIDIA Maxine Video Frame Generation."
#define kPluginIdentifier "com.VFGPlayer.MaxineVFG"
#define kPluginVersionMajor 1
#define kPluginVersionMinor 3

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

}  // namespace

extern void LaunchCopyRGBA32F(void* stream, int width, int height, const float* src, float* dst);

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

    void setParams(float alpha, bool passthrough, int quality, bool autoShotChange) {
        _alpha = alpha;
        _passthrough = passthrough;
        _quality = quality;
        _autoShotChange = autoShotChange;
    }

private:
    OFX::Image* _src0 = nullptr;
    OFX::Image* _src1 = nullptr;
    float _alpha = 0.0f;
    bool _currentIsRight = false;
    bool _passthrough = true;
    int _quality = 1;
    bool _autoShotChange = true;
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

    if (_passthrough || !in1 || in0 == in1) {
        LaunchCopyRGBA32F(_pCudaStream, width, height, in0, out);
        return;
    }

    std::string err;
    if (!MaxineEngine::Instance().InterpolateRGBA32F(
            _pCudaStream, width, height, _quality, _autoShotChange,
            _alpha, false, in0, in1, out, &err, _currentIsRight)) {
        OFX::Log::print("MaxineVFG fallback to copy: %s\n", err.c_str());
        LaunchCopyRGBA32F(_pCudaStream, width, height, _currentIsRight ? in1 : in0, out);
    }
}

void MaxineVFGProcessor::multiThreadProcessImages(OfxRectI p_ProcWindow) {
    bool hold = _passthrough;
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
        hold = stats.cut();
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
    FrameMapResult computeMappingAt(double time) const;
    void updateParamStates(double time);

    OFX::Clip* m_DstClip = nullptr;
    OFX::Clip* m_SrcClip = nullptr;

    OFX::ChoiceParam* m_TargetFpsMode = nullptr;
    OFX::DoubleParam* m_ManualTargetFps = nullptr;
    OFX::ChoiceParam* m_SourceFpsMode = nullptr;
    OFX::DoubleParam* m_ManualSourceFps = nullptr;
    OFX::ChoiceParam* m_Quality = nullptr;
    OFX::BooleanParam* m_AutoShotChange = nullptr;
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

    updateParamStates(0.0);
}

void MaxineVFGPlugin::updateParamStates(double time) {
    int targetMode = 0;
    m_TargetFpsMode->getValueAtTime(time, targetMode);
    m_ManualTargetFps->setEnabled(targetMode != static_cast<int>(TargetFpsMode::kFollowTimeline));
}

void MaxineVFGPlugin::changedParam(const OFX::InstanceChangedArgs& p_Args, const std::string& p_ParamName) {
    if (p_ParamName == kParamTargetFpsMode || p_ParamName == kParamSourceFpsMode) {
        updateParamStates(p_Args.time);
    }
}

FrameMapResult MaxineVFGPlugin::computeMappingAt(double time) const {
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
        if (srcFps >= timelineFps) map.passthrough = true;
        return AnchorTimelinePair(map, time, range.min, range.max);
    }
    return map;
}

void MaxineVFGPlugin::getFramesNeeded(const OFX::FramesNeededArguments& p_Args, OFX::FramesNeededSetter& p_Setter) {
    const FrameMapResult map = computeMappingAt(p_Args.time);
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

    const FrameMapResult map = computeMappingAt(p_Args.time);
    std::unique_ptr<OFX::Image> dst(m_DstClip->fetchImage(p_Args.time));
    if (!dst) {
        OFX::throwSuiteStatusException(kOfxStatFailed);
    }

    std::unique_ptr<OFX::Image> src0;
    std::unique_ptr<OFX::Image> src1;
    bool passthrough = map.passthrough;

    if (passthrough) {
        src0.reset(m_SrcClip->fetchImage(map.passthroughTime));
        if (!src0) {
            src0.reset(m_SrcClip->fetchImage(p_Args.time));
        }
    } else {
        // Request the exact host frame first, even for the second half of a pair.
        if (map.currentIsRight) {
            src1.reset(m_SrcClip->fetchImage(map.fetchT1));
            src0.reset(m_SrcClip->fetchImage(map.fetchT0));
        } else {
            src0.reset(m_SrcClip->fetchImage(map.fetchT0));
            src1.reset(m_SrcClip->fetchImage(map.fetchT1));
        }
        if (!src0 && src1) {
            src0 = std::move(src1);
            passthrough = true;
        } else if (src0 && !src1) {
            passthrough = true;
        }
    }

    if (!src0) {
        OFX::throwSuiteStatusException(kOfxStatFailed);
    }

    if (src0->getPixelDepth() != dst->getPixelDepth() ||
        src0->getPixelComponents() != dst->getPixelComponents()) {
        OFX::throwSuiteStatusException(kOfxStatErrValue);
    }

    int quality = 1;
    bool autoShot = true;
    m_Quality->getValueAtTime(p_Args.time, quality);
    m_AutoShotChange->getValueAtTime(p_Args.time, autoShot);

    MaxineVFGProcessor proc(*this);
    proc.setDstImg(dst.get());
    proc.setSrcImgs(src0.get(), src1.get(), map.currentIsRight && !passthrough);
    proc.setGPURenderArgs(p_Args);
    proc.setRenderWindow(p_Args.renderWindow);
    proc.setParams(map.alpha, passthrough, quality, autoShot);
    proc.process();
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
    manualSrc->setIncrement(0.01);
    page->addChild(*manualSrc);

    auto* quality = p_Desc.defineChoiceParam(kParamQuality);
    quality->setLabel("Quality");
    quality->setHint("NVIDIA Maxine Video Frame Generation quality preset.");
    quality->appendOption("Low");
    quality->appendOption("Medium");
    quality->appendOption("High");
    quality->setDefault(1);
    page->addChild(*quality);

    auto* autoShot = p_Desc.defineBooleanParam(kParamAutoShotChange);
    autoShot->setLabel("Auto Scene Cut Detection");
    autoShot->setHint("Follow Timeline keeps the original timeline picture at a cut. Retiming modes hold the previous source picture.");
    autoShot->setDefault(true);
    page->addChild(*autoShot);
}

OFX::ImageEffect* MaxineVFGPluginFactory::createInstance(OfxImageEffectHandle p_Handle, OFX::ContextEnum /*p_Context*/) {
    return new MaxineVFGPlugin(p_Handle);
}

void OFX::Plugin::getPluginIDs(PluginFactoryArray& p_FactoryArray) {
    static MaxineVFGPluginFactory factory;
    p_FactoryArray.push_back(&factory);
}
