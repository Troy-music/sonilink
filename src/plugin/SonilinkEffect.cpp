#include "plugin/SonilinkEffect.h"
#include "plugin/SonilinkView.h"

#include "base/source/fstreamer.h"
#include "pluginterfaces/base/ustring.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "pluginterfaces/vst/vstspeaker.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace Sonilink {

using namespace Steinberg;
using namespace Steinberg::Vst;

SonilinkEffect::SonilinkEffect() = default;

SonilinkEffect::~SonilinkEffect() {
    m_server.stop();
}

tresult PLUGIN_API SonilinkEffect::initialize(FUnknown* context) {
    tresult res = SingleComponentEffect::initialize(context);
    if (res != kResultOk) return res;

    // Stereo input & output buses (transparent passthrough)
    addAudioInput(STR16("Stereo In"), SpeakerArr::kStereo);
    addAudioOutput(STR16("Stereo Out"), SpeakerArr::kStereo);

    // Register accessible VST3 parameters (also usable in REAPER/OSARA generic FX window)
    parameters.addParameter(STR16("Streaming Enabled"), STR16(""), 1, 0.0,
        ParameterInfo::kCanAutomate, kParamStreamingEnabled);

    auto* qualityParam = new StringListParameter(STR16("Streaming Quality"), kParamQualityPreset, nullptr,
        ParameterInfo::kCanAutomate | ParameterInfo::kIsList);
    qualityParam->appendString(STR16("Low Bandwidth (24 kHz Mono)"));
    qualityParam->appendString(STR16("Standard (48 kHz Stereo)"));
    qualityParam->appendString(STR16("High Quality Studio (48 kHz Stereo)"));
    qualityParam->setNormalized(0.5); // Default: Standard (index 1 of 0..2)
    parameters.addParameter(qualityParam);

    parameters.addParameter(STR16("Automatic Device Discovery"), STR16(""), 1, 1.0,
        ParameterInfo::kCanAutomate, kParamDiscoveryEnabled);

    parameters.addParameter(STR16("Local Network Only"), STR16(""), 1, 1.0,
        ParameterInfo::kCanAutomate, kParamLocalOnly);

    parameters.addParameter(STR16("Input Level Left"), STR16("dB"), 0, 0.0,
        ParameterInfo::kIsReadOnly, kParamInputLevelL);

    parameters.addParameter(STR16("Input Level Right"), STR16("dB"), 0, 0.0,
        ParameterInfo::kIsReadOnly, kParamInputLevelR);

    parameters.addParameter(STR16("Connected Devices"), STR16(""), 0, 0.0,
        ParameterInfo::kIsReadOnly, kParamConnectedClients);

    m_server.setQualityPreset(QualityPreset::Standard);
    m_server.setDiscoveryEnabled(true);
    m_server.setLocalOnly(true);

    return kResultOk;
}

tresult PLUGIN_API SonilinkEffect::terminate() {
    m_server.stop();
    return SingleComponentEffect::terminate();
}

tresult PLUGIN_API SonilinkEffect::setActive(TBool state) {
    if (!state) {
        m_isProcessing.store(false);
        m_peakL.store(0.0f);
        m_peakR.store(0.0f);
    }
    return SingleComponentEffect::setActive(state);
}

tresult PLUGIN_API SonilinkEffect::setBusArrangements(
    SpeakerArrangement* inputs, int32 numIns,
    SpeakerArrangement* outputs, int32 numOuts) {
    if (numIns == 1 && numOuts == 1 &&
        inputs[0] == SpeakerArr::kStereo && outputs[0] == SpeakerArr::kStereo) {
        return SingleComponentEffect::setBusArrangements(inputs, numIns, outputs, numOuts);
    }
    if (numIns == 1 && numOuts == 1 &&
        inputs[0] == SpeakerArr::kMono && outputs[0] == SpeakerArr::kMono) {
        return SingleComponentEffect::setBusArrangements(inputs, numIns, outputs, numOuts);
    }
    return kResultFalse;
}

tresult PLUGIN_API SonilinkEffect::canProcessSampleSize(int32 symbolicSampleSize) {
    if (symbolicSampleSize == kSample32 || symbolicSampleSize == kSample64) {
        return kResultTrue;
    }
    return kResultFalse;
}

tresult PLUGIN_API SonilinkEffect::setupProcessing(ProcessSetup& setup) {
    m_server.setHostSampleRate(setup.sampleRate);
    return SingleComponentEffect::setupProcessing(setup);
}

tresult PLUGIN_API SonilinkEffect::setProcessing(TBool state) {
    m_isProcessing.store(state != 0);
    return kResultOk;
}

tresult PLUGIN_API SonilinkEffect::process(ProcessData& data) {
    // 1. Handle incoming parameter automation changes (never blocking)
    if (data.inputParameterChanges) {
        int32 numParamsChanged = data.inputParameterChanges->getParameterCount();
        for (int32 i = 0; i < numParamsChanged; ++i) {
            IParamValueQueue* queue = data.inputParameterChanges->getParameterData(i);
            if (!queue) continue;
            int32 numPoints = queue->getPointCount();
            if (numPoints > 0) {
                int32 sampleOffset = 0;
                ParamValue value = 0.0;
                if (queue->getPoint(numPoints - 1, sampleOffset, value) == kResultOk) {
                    applyParameterChange(queue->getParameterId(), value);
                }
            }
        }
    }

    // 2. Transparent audio passthrough + non-blocking capture to ring buffer
    if (data.numInputs == 0 || data.numOutputs == 0 || data.numSamples <= 0) {
        return kResultOk;
    }

    AudioBusBuffers& inBus  = data.inputs[0];
    AudioBusBuffers& outBus = data.outputs[0];
    const int32 numInCh     = inBus.numChannels;
    const int32 numOutCh    = outBus.numChannels;
    const int32 numSamples  = data.numSamples;

    float maxL = 0.0f;
    float maxR = 0.0f;

    if (data.symbolicSampleSize == kSample32) {
        float* inL = (numInCh > 0 && inBus.channelBuffers32) ? inBus.channelBuffers32[0] : nullptr;
        float* inR = (numInCh > 1 && inBus.channelBuffers32) ? inBus.channelBuffers32[1] : inL;

        // Exact transparent passthrough (skip copy if host processes in-place)
        for (int32 ch = 0; ch < numOutCh; ++ch) {
            float* dst = outBus.channelBuffers32[ch];
            float* src = (ch < numInCh) ? inBus.channelBuffers32[ch] : inL;
            if (dst && src && dst != src) {
                std::memcpy(dst, src, static_cast<size_t>(numSamples) * sizeof(float));
            } else if (dst && !src) {
                std::memset(dst, 0, static_cast<size_t>(numSamples) * sizeof(float));
            }
        }

        // Non-blocking peak meter
        if (inL) {
            for (int32 i = 0; i < numSamples; ++i) {
                float a = std::fabs(inL[i]);
                if (a > maxL) maxL = a;
            }
        }
        if (inR) {
            for (int32 i = 0; i < numSamples; ++i) {
                float a = std::fabs(inR[i]);
                if (a > maxR) maxR = a;
            }
        }

        // Push to lock-free ring buffer for network streaming thread
        if (inL) {
            m_server.pushAudioFromAudioThread(inL, inR, static_cast<size_t>(numSamples));
        }
    } else if (data.symbolicSampleSize == kSample64) {
        double* inL = (numInCh > 0 && inBus.channelBuffers64) ? inBus.channelBuffers64[0] : nullptr;
        double* inR = (numInCh > 1 && inBus.channelBuffers64) ? inBus.channelBuffers64[1] : inL;

        // Exact transparent 64-bit passthrough
        for (int32 ch = 0; ch < numOutCh; ++ch) {
            double* dst = outBus.channelBuffers64[ch];
            double* src = (ch < numInCh) ? inBus.channelBuffers64[ch] : inL;
            if (dst && src && dst != src) {
                std::memcpy(dst, src, static_cast<size_t>(numSamples) * sizeof(double));
            } else if (dst && !src) {
                std::memset(dst, 0, static_cast<size_t>(numSamples) * sizeof(double));
            }
        }

        // Downcast in small stack chunks for lock-free ring buffer (zero heap allocations)
        constexpr int32 kChunk = 256;
        float tmpL[kChunk];
        float tmpR[kChunk];
        int32 offset = 0;
        while (offset < numSamples) {
            int32 n = std::min(kChunk, numSamples - offset);
            for (int32 i = 0; i < n; ++i) {
                float l = inL ? static_cast<float>(inL[offset + i]) : 0.0f;
                float r = inR ? static_cast<float>(inR[offset + i]) : l;
                tmpL[i] = l;
                tmpR[i] = r;
                float al = std::fabs(l);
                float ar = std::fabs(r);
                if (al > maxL) maxL = al;
                if (ar > maxR) maxR = ar;
            }
            m_server.pushAudioFromAudioThread(tmpL, tmpR, static_cast<size_t>(n));
            offset += n;
        }
    }

    // Smooth peak decay
    float prevL = m_peakL.load(std::memory_order_relaxed);
    float prevR = m_peakR.load(std::memory_order_relaxed);
    m_peakL.store((maxL > prevL) ? maxL : (prevL * 0.85f), std::memory_order_relaxed);
    m_peakR.store((maxR > prevR) ? maxR : (prevR * 0.85f), std::memory_order_relaxed);

    return kResultOk;
}

void SonilinkEffect::applyParameterChange(ParamID id, ParamValue value) {
    switch (id) {
        case kParamStreamingEnabled:
            // Note: starting/stopping sockets shouldn't block the audio thread;
            // we only mirror parameter updates safely from UI / setParamNormalized.
            break;
        case kParamQualityPreset: {
            int idx = static_cast<int>(std::lround(value * 2.0));
            if (idx < 0) idx = 0;
            if (idx > 2) idx = 2;
            m_server.setQualityPresetFromAudioThread(static_cast<QualityPreset>(idx));
            break;
        }
        case kParamDiscoveryEnabled:
            m_server.setDiscoveryEnabledFromAudioThread(value >= 0.5);
            break;
        case kParamLocalOnly:
            m_server.setLocalOnlyFromAudioThread(value >= 0.5);
            break;
        default:
            break;
    }
}

tresult PLUGIN_API SonilinkEffect::setParamNormalized(ParamID tag, ParamValue value) {
    tresult res = SingleComponentEffect::setParamNormalized(tag, value);
    if (tag == kParamStreamingEnabled) {
        if (value >= 0.5 && !m_server.isRunning()) {
            m_server.start();
        } else if (value < 0.5 && m_server.isRunning()) {
            m_server.stop();
        }
    } else {
        applyParameterChange(tag, value);
    }
    return res;
}

void SonilinkEffect::setStreamingEnabledFromUI(bool enabled) {
    ParamValue val = enabled ? 1.0 : 0.0;
    beginEdit(kParamStreamingEnabled);
    SingleComponentEffect::setParamNormalized(kParamStreamingEnabled, val);
    performEdit(kParamStreamingEnabled, val);
    endEdit(kParamStreamingEnabled);
    if (enabled) m_server.start();
    else m_server.stop();
}

void SonilinkEffect::setQualityPresetFromUI(QualityPreset preset) {
    ParamValue val = static_cast<double>(static_cast<int>(preset)) / 2.0;
    beginEdit(kParamQualityPreset);
    SingleComponentEffect::setParamNormalized(kParamQualityPreset, val);
    performEdit(kParamQualityPreset, val);
    endEdit(kParamQualityPreset);
    m_server.setQualityPreset(preset);
}

void SonilinkEffect::setDiscoveryEnabledFromUI(bool enabled) {
    ParamValue val = enabled ? 1.0 : 0.0;
    beginEdit(kParamDiscoveryEnabled);
    SingleComponentEffect::setParamNormalized(kParamDiscoveryEnabled, val);
    performEdit(kParamDiscoveryEnabled, val);
    endEdit(kParamDiscoveryEnabled);
    m_server.setDiscoveryEnabled(enabled);
}

void SonilinkEffect::setLocalOnlyFromUI(bool localOnly) {
    ParamValue val = localOnly ? 1.0 : 0.0;
    beginEdit(kParamLocalOnly);
    SingleComponentEffect::setParamNormalized(kParamLocalOnly, val);
    performEdit(kParamLocalOnly, val);
    endEdit(kParamLocalOnly);
    m_server.setLocalOnly(localOnly);
}

tresult PLUGIN_API SonilinkEffect::setState(IBStream* state) {
    if (!state) return kResultFalse;
    IBStreamer streamer(state, kLittleEndian);

    int32 version = 0;
    if (!streamer.readInt32(version)) return kResultFalse;

    int32 quality = 1;
    int32 discovery = 1;
    int32 localOnly = 1;

    if (!streamer.readInt32(quality)) return kResultFalse;
    if (!streamer.readInt32(discovery)) return kResultFalse;
    if (!streamer.readInt32(localOnly)) return kResultFalse;

    quality = std::clamp(quality, 0, 2);
    m_server.setQualityPreset(static_cast<QualityPreset>(quality));
    m_server.setDiscoveryEnabled(discovery != 0);
    m_server.setLocalOnly(localOnly != 0);

    SingleComponentEffect::setParamNormalized(kParamQualityPreset, static_cast<double>(quality) / 2.0);
    SingleComponentEffect::setParamNormalized(kParamDiscoveryEnabled, discovery ? 1.0 : 0.0);
    SingleComponentEffect::setParamNormalized(kParamLocalOnly, localOnly ? 1.0 : 0.0);

    return kResultOk;
}

tresult PLUGIN_API SonilinkEffect::getState(IBStream* state) {
    if (!state) return kResultFalse;
    IBStreamer streamer(state, kLittleEndian);

    streamer.writeInt32(1); // state format version
    streamer.writeInt32(static_cast<int32>(m_server.getQualityPreset()));
    streamer.writeInt32(m_server.isDiscoveryEnabled() ? 1 : 0);
    streamer.writeInt32(m_server.isLocalOnly() ? 1 : 0);

    return kResultOk;
}

IPlugView* PLUGIN_API SonilinkEffect::createView(FIDString name) {
    if (FIDStringsEqual(name, ViewType::kEditor)) {
        return new SonilinkView(this);
    }
    return nullptr;
}

} // namespace Sonilink
