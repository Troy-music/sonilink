#include "public.sdk/source/main/pluginfactory.h"
#include "plugin/SonilinkEffect.h"
#include "common/SonilinkIds.h"

static const Steinberg::FUID kSonilinkProcessorFUID(
    Sonilink::kProcessorUID[0],
    Sonilink::kProcessorUID[1],
    Sonilink::kProcessorUID[2],
    Sonilink::kProcessorUID[3]
);

BEGIN_FACTORY_DEF(
    Sonilink::kPluginVendor,
    Sonilink::kPluginUrl,
    Sonilink::kPluginEmail
)

    DEF_CLASS2(
        INLINE_UID_FROM_FUID(kSonilinkProcessorFUID),
        PClassInfo::kManyInstances,
        kVstAudioEffectClass,
        Sonilink::kPluginName,
        0, // SingleComponentEffect (Processor + Controller in one component)
        Steinberg::Vst::PlugType::kFxNetwork,
        Sonilink::kPluginVersion,
        kVstVersionString,
        Sonilink::SonilinkEffect::createInstance
    )

END_FACTORY
