#pragma once

#include "public.sdk/source/vst/vstsinglecomponenteffect.h"
#include "net/StreamingServer.h"
#include "common/SonilinkIds.h"

#include <atomic>
#include <memory>
#include <string>

namespace Sonilink {

class SonilinkEffect : public Steinberg::Vst::SingleComponentEffect {
public:
    SonilinkEffect();
    ~SonilinkEffect() override;

    static Steinberg::FUnknown* createInstance(void* /*context*/) {
        return static_cast<Steinberg::Vst::IAudioProcessor*>(new SonilinkEffect());
    }

    // IPluginBase
    Steinberg::tresult PLUGIN_API initialize(Steinberg::FUnknown* context) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API terminate() SMTG_OVERRIDE;

    // IComponent
    Steinberg::tresult PLUGIN_API setActive(Steinberg::TBool state) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API setState(Steinberg::IBStream* state) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API getState(Steinberg::IBStream* state) SMTG_OVERRIDE;

    // IAudioProcessor
    Steinberg::tresult PLUGIN_API setBusArrangements(
        Steinberg::Vst::SpeakerArrangement* inputs, Steinberg::int32 numIns,
        Steinberg::Vst::SpeakerArrangement* outputs, Steinberg::int32 numOuts) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API canProcessSampleSize(Steinberg::int32 symbolicSampleSize) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API setupProcessing(Steinberg::Vst::ProcessSetup& setup) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API setProcessing(Steinberg::TBool state) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API process(Steinberg::Vst::ProcessData& data) SMTG_OVERRIDE;

    // IEditController
    Steinberg::tresult PLUGIN_API setParamNormalized(
        Steinberg::Vst::ParamID tag, Steinberg::Vst::ParamValue value) SMTG_OVERRIDE;
    Steinberg::IPlugView* PLUGIN_API createView(Steinberg::FIDString name) SMTG_OVERRIDE;

    // Accessors for UI View
    StreamingServer& getServer() noexcept { return m_server; }
    float getPeakLevelL() const noexcept { return m_peakL.load(std::memory_order_relaxed); }
    float getPeakLevelR() const noexcept { return m_peakR.load(std::memory_order_relaxed); }

    // Synchronize parameter changes made from native UI back to host
    void setStreamingEnabledFromUI(bool enabled);
    void setQualityPresetFromUI(QualityPreset preset);
    void setDiscoveryEnabledFromUI(bool enabled);
    void setLocalOnlyFromUI(bool localOnly);

private:
    void applyParameterChange(Steinberg::Vst::ParamID id, Steinberg::Vst::ParamValue value);

    StreamingServer m_server;

    std::atomic<float> m_peakL{0.0f};
    std::atomic<float> m_peakR{0.0f};
    std::atomic<bool>  m_isProcessing{false};
};

} // namespace Sonilink
