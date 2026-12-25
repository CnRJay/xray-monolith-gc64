#include "stdafx.h"
#pragma hdrstop

#include "SoundRender_CoreA.h"
#include "SoundRender_TargetA.h"
#include "SoundRender_Environment.h"

#include "../xrEngine/pure.h"
#include "../xrEngine/XR_IOConsole.h"

#include <AL/efx.h>
#include <AL/alext.h>

BOOL reverb_overwrite = FALSE;

float psReverbDensity                = AL_EAXREVERB_DEFAULT_DENSITY;
float psReverbDiffusion              = AL_EAXREVERB_DEFAULT_DIFFUSION;
float psReverbGain                   = AL_EAXREVERB_DEFAULT_GAIN;
float psReverbGainHF                 = AL_EAXREVERB_DEFAULT_GAINHF;
float psReverbGainLF                 = AL_EAXREVERB_DEFAULT_GAINLF;
float psReverbDecayTime              = AL_EAXREVERB_DEFAULT_DECAY_TIME;
float psReverbDecayHFRatio           = AL_EAXREVERB_DEFAULT_DECAY_HFRATIO;
float psReverbDecayLFRatio           = AL_EAXREVERB_DEFAULT_DECAY_LFRATIO;
float psReverbReflectionsGain        = AL_EAXREVERB_DEFAULT_REFLECTIONS_GAIN;
float psReverbReflectionsDelay       = AL_EAXREVERB_DEFAULT_REFLECTIONS_DELAY;
float psReverbLateReverbGain         = AL_EAXREVERB_DEFAULT_LATE_REVERB_GAIN;
float psReverbLateReverbDelay        = AL_EAXREVERB_DEFAULT_LATE_REVERB_DELAY;
float psReverbEchoTime               = AL_EAXREVERB_DEFAULT_ECHO_TIME;
float psReverbEchoDepth              = AL_EAXREVERB_DEFAULT_ECHO_DEPTH;
float psReverbModulationTime         = AL_EAXREVERB_DEFAULT_MODULATION_TIME;
float psReverbModulationDepth        = AL_EAXREVERB_DEFAULT_MODULATION_DEPTH;
float psReverbAirAbsorptionGainHF    = AL_EAXREVERB_DEFAULT_AIR_ABSORPTION_GAINHF;
float psReverbHFReference            = AL_EAXREVERB_DEFAULT_HFREFERENCE;
float psReverbLFReference            = AL_EAXREVERB_DEFAULT_LFREFERENCE;
float psReverbRoomRolloffFactor      = AL_EAXREVERB_DEFAULT_ROOM_ROLLOFF_FACTOR;
BOOL  psReverbDecayHFLimit           = AL_EAXREVERB_DEFAULT_DECAY_HFLIMIT;

namespace soundSmoothingParams {
	float distanceBasedDelayPower = 1.f;
	float distanceBasedDelayMinDistance = 50.f;
	float pitchVariationPower = 0.f;
	float power = 1.8;
	int steps = 15;
	float alpha = getAlpha();
	IC float getAlpha() {
		return 2.0f / (steps + 1);
	}
	IC float getTimeDeltaSmoothing() {
		return alpha;
		//return min(1.0f, alpha * (Device.fTimeDelta / steps));
	}
	IC float getSmoothedValue(float target, float current, float smoothing = getTimeDeltaSmoothing()) {
		return current + smoothing * (target - current);
	}
};

extern CConsole* Console;

CSoundRender_CoreA* SoundRenderA = nullptr;

CSoundRender_CoreA::CSoundRender_CoreA() : CSoundRender_Core()
{
	pDevice = nullptr;
	pDeviceList = nullptr;
	pContext = nullptr;
}

CSoundRender_CoreA::~CSoundRender_CoreA()
{
	DestroyEffect();
}

void CSoundRender_CoreA::DestroyEffect()
{
	if (pContext && alcGetCurrentContext() == pContext)
	{
		if (slot != 0 && alIsAuxiliaryEffectSlot && alDeleteAuxiliaryEffectSlots && alIsAuxiliaryEffectSlot(slot))
			alDeleteAuxiliaryEffectSlots(1, &slot);
		if (effect != 0 && alIsEffect && alDeleteEffects && alIsEffect(effect))
			alDeleteEffects(1, &effect);
	}
	slot = 0;
	effect = 0;
	m_is_supported = false;
}

void CSoundRender_CoreA::LoadEffect()
{
	DestroyEffect();

	if (!psSoundFlags.test(ss_EFX))
	{
		Msg("SOUND: OpenAL: EFX disabled");
		return;
	}

	if (!alGenEffects || !alDeleteEffects || !alIsEffect ||
		!alEffecti || !alEffectf || !alEffectfv ||
		!alGenAuxiliaryEffectSlots || !alDeleteAuxiliaryEffectSlots || !alIsAuxiliaryEffectSlot ||
		!alAuxiliaryEffectSlotf || !alAuxiliaryEffectSloti)
	{
		Msg("SOUND: OpenAL: EFX entry points unavailable");
		return;
	}

	alGetError();
	alGenEffects(1, &effect);
	ALenum err = alGetError();
	if (err != AL_NO_ERROR || effect == 0 || !load_reverb(effect, &reverbs[0]))
	{
		if (err == AL_NO_ERROR)
			err = alGetError();
		Msg("SOUND: OpenAL: Failed to init EFX: %s", alGetString(err));
		if (effect != 0 && alIsEffect(effect))
			alDeleteEffects(1, &effect);
		effect = 0;
		m_is_supported = false;
		return;
	}

	alGetError();
	alGenAuxiliaryEffectSlots(1, &slot);
	err = alGetError();
	if (err != AL_NO_ERROR || slot == 0)
	{
		Msg("SOUND: OpenAL: Failed to init EFX slot: %s", alGetString(err));
		if (slot != 0 && alIsAuxiliaryEffectSlot(slot))
			alDeleteAuxiliaryEffectSlots(1, &slot);
		slot = 0;
		if (effect != 0 && alIsEffect(effect))
			alDeleteEffects(1, &effect);
		effect = 0;
		m_is_supported = false;
		return;
	}

	Msg("SOUND: OpenAL: EFX supported");
	m_is_supported = true;
}

ALuint CSoundRender_CoreA::create_lowpass_filter()
{
	if (!alGenFilters || !alFilteri || !alFilterf || !psSoundFlags.test(ss_EFX))
		return 0;

	alGetError();
	ALuint flt = 0;
	alGenFilters(1, &flt);
	if (alGetError() != AL_NO_ERROR || flt == 0)
		return 0;

	alFilteri(flt, AL_FILTER_TYPE, AL_FILTER_LOWPASS);
	if (alGetError() != AL_NO_ERROR)
	{
		if (alDeleteFilters)
			alDeleteFilters(1, &flt);
		return 0;
	}

	alFilterf(flt, AL_LOWPASS_GAIN, 1.0f);
	alFilterf(flt, AL_LOWPASS_GAINHF, 1.0f);
	alGetError();
	return flt;
}

void CSoundRender_CoreA::destroy_filter(ALuint& filter)
{
	if (filter != 0 && alDeleteFilters && alIsFilter && alIsFilter(filter))
		alDeleteFilters(1, &filter);
	filter = 0;
}

void CSoundRender_CoreA::update_lowpass_filter(ALuint filter, float gain, float gain_hf)
{
	if (filter == 0 || !alFilterf)
		return;

	clamp(gain, 0.f, 1.f);
	clamp(gain_hf, 0.05f, 1.f);
	A_CHK(alFilterf(filter, AL_LOWPASS_GAIN, gain));
	A_CHK(alFilterf(filter, AL_LOWPASS_GAINHF, gain_hf));
}

static const char* hrtf_status_name(ALCint status)
{
	switch (status)
	{
	case ALC_HRTF_DISABLED_SOFT:            return "disabled";
	case ALC_HRTF_ENABLED_SOFT:             return "enabled";
	case ALC_HRTF_DENIED_SOFT:              return "denied";
	case ALC_HRTF_REQUIRED_SOFT:            return "required";
	case ALC_HRTF_HEADPHONES_DETECTED_SOFT: return "auto-headphones";
	case ALC_HRTF_UNSUPPORTED_FORMAT_SOFT:  return "unsupported-format";
	default:                                return "unknown";
	}
}

static const ALCint* build_context_attribs(int mode, ALCint out_attribs[7])
{
	out_attribs[0] = ALC_OUTPUT_LIMITER_SOFT;
	out_attribs[1] = ALC_TRUE;
	// Force stereo output when HRTF is explicitly requested so 5.1/7.1 virtual-surround
	// USB gaming headsets still get HRTF instead of failing with ALC_HRTF_UNSUPPORTED_FORMAT_SOFT.
	out_attribs[2] = ALC_OUTPUT_MODE_SOFT;
	out_attribs[3] = (mode == 1) ? ALC_STEREO_HRTF_SOFT : ALC_ANY_SOFT;
	out_attribs[4] = ALC_HRTF_SOFT;
	out_attribs[5] = (mode == 1) ? ALC_TRUE : ((mode == 2) ? ALC_FALSE : ALC_DONT_CARE_SOFT);
	out_attribs[6] = 0;
	return out_attribs;
}

static void log_device_audio_config(ALCdevice* dev, int hrtf_mode)
{
	if (!dev)
		return;
	ALCint freq = 0;
	ALCint hrtf_status = ALC_HRTF_DISABLED_SOFT;
	ALCint limiter = ALC_FALSE;
	alcGetIntegerv(dev, ALC_FREQUENCY, 1, &freq);
	alcGetIntegerv(dev, ALC_HRTF_STATUS_SOFT, 1, &hrtf_status);
	alcGetIntegerv(dev, ALC_OUTPUT_LIMITER_SOFT, 1, &limiter);
	Msg("SOUND: OpenAL: Auto-configured %d Hz, HRTF=%s (mode=%d), limiter=%s",
		(int)freq, hrtf_status_name(hrtf_status), hrtf_mode, (limiter == ALC_TRUE) ? "on" : "off");
}

void CSoundRender_CoreA::apply_hrtf_mode()
{
	if (!pDevice || m_applied_hrtf == psSoundHrtf)
		return;

	const auto resetDevice = FUNCTION_CAST(LPALCRESETDEVICESOFT, alcGetProcAddress(pDevice, "alcResetDeviceSOFT"));
	if (!resetDevice)
	{
		m_hrtf_retry_timer = 1.0f;
		return;
	}

	ALCint attribs[7]{};
	if (resetDevice(pDevice, build_context_attribs(psSoundHrtf, attribs)) == ALC_TRUE)
	{
		m_applied_hrtf = psSoundHrtf;
		m_failed_hrtf = -1;
		m_hrtf_retry_timer = 0.f;
		ALCint hrtf_status = ALC_HRTF_DISABLED_SOFT;
		alcGetIntegerv(pDevice, ALC_HRTF_STATUS_SOFT, 1, &hrtf_status);
		Msg("SOUND: OpenAL: HRTF mode=%d (%s)", psSoundHrtf, hrtf_status_name(hrtf_status));
	}
	else
	{
		if (m_failed_hrtf != psSoundHrtf)
		{
			const ALCenum err = alcGetError(pDevice);
			Msg("! SOUND: OpenAL: Failed to apply HRTF mode=%d (alcError=0x%04x)", psSoundHrtf, (int)err);
			m_failed_hrtf = psSoundHrtf;
		}
		m_hrtf_retry_timer = 0.5f;
	}
}

// load_reverb loads the given initial reverb properties into the given OpenAL
//  effect object, and returns non-zero on success.
int CSoundRender_CoreA::load_reverb(ALuint effect_, const EFXEAXREVERBPROPERTIES* reverb)
{
	ALenum err;

	// Prepare the effect for EAX Reverb.
	alEffecti(effect_, AL_EFFECT_TYPE, AL_EFFECT_EAXREVERB);
	if ((err = alGetError()) != AL_NO_ERROR)
	{
		Msg("Failed to load the EAX reverb effect: %s (0x%04x)\n", alGetString(err), err);
		return 0;
	}

	// Load the reverb properties.
	A_CHK(alEffectf(effect_, AL_EAXREVERB_DENSITY, reverb->flDensity));
	A_CHK(alEffectf(effect_, AL_EAXREVERB_DIFFUSION, reverb->flDiffusion));
	A_CHK(alEffectf(effect_, AL_EAXREVERB_GAIN, reverb->flGain));
	A_CHK(alEffectf(effect_, AL_EAXREVERB_GAINHF, reverb->flGainHF));
	A_CHK(alEffectf(effect_, AL_EAXREVERB_GAINLF, reverb->flGainLF));
	A_CHK(alEffectf(effect_, AL_EAXREVERB_DECAY_TIME, reverb->flDecayTime));
	A_CHK(alEffectf(effect_, AL_EAXREVERB_DECAY_HFRATIO, reverb->flDecayHFRatio));
	A_CHK(alEffectf(effect_, AL_EAXREVERB_DECAY_LFRATIO, reverb->flDecayLFRatio));
	A_CHK(alEffectf(effect_, AL_EAXREVERB_REFLECTIONS_GAIN, reverb->flReflectionsGain));
	A_CHK(alEffectf(effect_, AL_EAXREVERB_REFLECTIONS_DELAY, reverb->flReflectionsDelay));
	A_CHK(alEffectfv(effect_, AL_EAXREVERB_REFLECTIONS_PAN, reverb->flReflectionsPan));
	A_CHK(alEffectf(effect_, AL_EAXREVERB_LATE_REVERB_GAIN, reverb->flLateReverbGain));
	A_CHK(alEffectf(effect_, AL_EAXREVERB_LATE_REVERB_DELAY, reverb->flLateReverbDelay));
	A_CHK(alEffectfv(effect_, AL_EAXREVERB_LATE_REVERB_PAN, reverb->flLateReverbPan));
	A_CHK(alEffectf(effect_, AL_EAXREVERB_ECHO_TIME, reverb->flEchoTime));
	A_CHK(alEffectf(effect_, AL_EAXREVERB_ECHO_DEPTH, reverb->flEchoDepth));
	A_CHK(alEffectf(effect_, AL_EAXREVERB_MODULATION_TIME, reverb->flModulationTime));
	A_CHK(alEffectf(effect_, AL_EAXREVERB_MODULATION_DEPTH, reverb->flModulationDepth));
	A_CHK(alEffectf(effect_, AL_EAXREVERB_AIR_ABSORPTION_GAINHF, reverb->flAirAbsorptionGainHF));
	A_CHK(alEffectf(effect_, AL_EAXREVERB_HFREFERENCE, reverb->flHFReference));
	A_CHK(alEffectf(effect_, AL_EAXREVERB_LFREFERENCE, reverb->flLFReference));
	A_CHK(alEffectf(effect_, AL_EAXREVERB_ROOM_ROLLOFF_FACTOR, reverb->flRoomRolloffFactor));
	A_CHK(alEffecti(effect_, AL_EAXREVERB_DECAY_HFLIMIT, reverb->iDecayHFLimit));

	// Check if an error occured, and return failure if so.
	if ((err = alGetError()) != AL_NO_ERROR)
	{
		Msg("Error setting up reverb effect: %s\n", alGetString(err));
		return 0;
	}

	return 1;
}

void CSoundRender_CoreA::commit()
{
	if (!m_is_supported || !alAuxiliaryEffectSlotf || !alAuxiliaryEffectSloti || slot == 0 || effect == 0)
		return;
	// Tell the effect slot to use the loaded effect object. Note that this
	// effectively copies the effect properties. You can modify or delete the
	// effect object afterward without affecting the effect slot.
	A_CHK(alAuxiliaryEffectSlotf(slot, AL_EFFECTSLOT_GAIN, 1.f));
	A_CHK(alAuxiliaryEffectSloti(slot, AL_EFFECTSLOT_AUXILIARY_SEND_AUTO, false));
	A_CHK(alAuxiliaryEffectSloti(slot, AL_EFFECTSLOT_EFFECT, effect));
}

void CSoundRender_CoreA::set_listener(const CSoundRender_Environment& env)
{
    if (!m_is_supported || !alEffectf || !alEffecti || effect == 0)
        return;

    // Reverb overwrite
    if (reverb_overwrite) {
		A_CHK(alEffectf(effect, AL_EAXREVERB_DENSITY, psReverbDensity));
        A_CHK(alEffectf(effect, AL_EAXREVERB_DIFFUSION, psReverbDiffusion));
        A_CHK(alEffectf(effect, AL_EAXREVERB_GAIN, psReverbGain));
        A_CHK(alEffectf(effect, AL_EAXREVERB_GAINHF, psReverbGainHF));
        A_CHK(alEffectf(effect, AL_EAXREVERB_GAINLF, psReverbGainLF));
        A_CHK(alEffectf(effect, AL_EAXREVERB_DECAY_TIME, psReverbDecayTime));
        A_CHK(alEffectf(effect, AL_EAXREVERB_DECAY_HFRATIO, psReverbDecayHFRatio));
        A_CHK(alEffectf(effect, AL_EAXREVERB_DECAY_LFRATIO, psReverbDecayLFRatio));
        A_CHK(alEffectf(effect, AL_EAXREVERB_REFLECTIONS_GAIN, psReverbReflectionsGain));
        A_CHK(alEffectf(effect, AL_EAXREVERB_REFLECTIONS_DELAY, psReverbReflectionsDelay));
        A_CHK(alEffectf(effect, AL_EAXREVERB_LATE_REVERB_GAIN, psReverbLateReverbGain));
        A_CHK(alEffectf(effect, AL_EAXREVERB_LATE_REVERB_DELAY, psReverbLateReverbDelay));
        A_CHK(alEffectf(effect, AL_EAXREVERB_ECHO_TIME, psReverbEchoTime));
        A_CHK(alEffectf(effect, AL_EAXREVERB_ECHO_DEPTH, psReverbEchoDepth));
        A_CHK(alEffectf(effect, AL_EAXREVERB_MODULATION_TIME, psReverbModulationTime));
        A_CHK(alEffectf(effect, AL_EAXREVERB_MODULATION_DEPTH, psReverbModulationDepth));
        A_CHK(alEffectf(effect, AL_EAXREVERB_AIR_ABSORPTION_GAINHF, psReverbAirAbsorptionGainHF));
        A_CHK(alEffectf(effect, AL_EAXREVERB_HFREFERENCE, psReverbHFReference));
        A_CHK(alEffectf(effect, AL_EAXREVERB_LFREFERENCE, psReverbLFReference));
        A_CHK(alEffectf(effect, AL_EAXREVERB_ROOM_ROLLOFF_FACTOR, psReverbRoomRolloffFactor));
        A_CHK(alEffecti(effect, AL_EAXREVERB_DECAY_HFLIMIT, psReverbDecayHFLimit));
    }
    ////
    else 
    {
        A_CHK(alEffectf(effect, AL_EAXREVERB_DIFFUSION, env.EnvironmentDiffusion));
        A_CHK(alEffectf(effect, AL_EAXREVERB_GAIN, env.Room));
        A_CHK(alEffectf(effect, AL_EAXREVERB_GAINHF, env.RoomHF));
        A_CHK(alEffectf(effect, AL_EAXREVERB_DECAY_TIME, env.DecayTime));
        A_CHK(alEffectf(effect, AL_EAXREVERB_DECAY_HFRATIO, env.DecayHFRatio));
        A_CHK(alEffectf(effect, AL_EAXREVERB_REFLECTIONS_GAIN, env.Reflections));
        A_CHK(alEffectf(effect, AL_EAXREVERB_REFLECTIONS_DELAY, env.ReflectionsDelay));
        A_CHK(alEffectf(effect, AL_EAXREVERB_LATE_REVERB_GAIN, env.Reverb));
        A_CHK(alEffectf(effect, AL_EAXREVERB_AIR_ABSORPTION_GAINHF, env.AirAbsorptionHF));
        A_CHK(alEffectf(effect, AL_EAXREVERB_ROOM_ROLLOFF_FACTOR, env.RoomRolloffFactor));

        // Always upload extended EFX parameters (CSoundRender_Environment initializes/lerps them to defaults for v4)
        A_CHK(alEffectf(effect, AL_EAXREVERB_GAINLF, env.RoomLF));
        A_CHK(alEffecti(effect, AL_EAXREVERB_DECAY_HFLIMIT, env.DecayHFLimit));
        A_CHK(alEffectf(effect, AL_EAXREVERB_ECHO_TIME, env.EchoTime));
        A_CHK(alEffectf(effect, AL_EAXREVERB_ECHO_DEPTH, env.EchoDepth));
        A_CHK(alEffectf(effect, AL_EAXREVERB_LATE_REVERB_DELAY, env.ReverbDelay));
        A_CHK(alEffectf(effect, AL_EAXREVERB_DECAY_LFRATIO, env.DecayLFRatio));
        A_CHK(alEffectf(effect, AL_EAXREVERB_MODULATION_TIME, env.ModulationTime));
        A_CHK(alEffectf(effect, AL_EAXREVERB_MODULATION_DEPTH, env.ModulationDepth));
        A_CHK(alEffectf(effect, AL_EAXREVERB_HFREFERENCE, env.HFReference));
        A_CHK(alEffectf(effect, AL_EAXREVERB_LFREFERENCE, env.LFReference));
        A_CHK(alEffectf(effect, AL_EAXREVERB_DENSITY, env.Density));
    }

}

void CSoundRender_CoreA::get_listener(CSoundRender_Environment& env)
{
	if (!m_is_supported || !alGetEffectf || !alGetEffectfv || !alGetEffecti || effect == 0)
		return;

	A_CHK(alGetEffectf(effect, AL_EAXREVERB_DENSITY, &env.Density));
	A_CHK(alGetEffectf(effect, AL_EAXREVERB_DIFFUSION, &env.EnvironmentDiffusion));
	A_CHK(alGetEffectf(effect, AL_EAXREVERB_GAIN, &env.Room));
	A_CHK(alGetEffectf(effect, AL_EAXREVERB_GAINHF, &env.RoomHF));
	A_CHK(alGetEffectf(effect, AL_EAXREVERB_GAINLF, &env.RoomLF));
	A_CHK(alGetEffectf(effect, AL_EAXREVERB_DECAY_TIME, &env.DecayTime));
	A_CHK(alGetEffectf(effect, AL_EAXREVERB_DECAY_HFRATIO, &env.DecayHFRatio));
	A_CHK(alGetEffectf(effect, AL_EAXREVERB_DECAY_LFRATIO, &env.DecayLFRatio));
	A_CHK(alGetEffectf(effect, AL_EAXREVERB_REFLECTIONS_GAIN, &env.Reflections));
	A_CHK(alGetEffectf(effect, AL_EAXREVERB_REFLECTIONS_DELAY, &env.ReflectionsDelay));
	A_CHK(alGetEffectf(effect, AL_EAXREVERB_LATE_REVERB_GAIN, &env.Reverb));
	A_CHK(alGetEffectfv(effect, AL_EAXREVERB_REFLECTIONS_PAN, env.ReflectionsPan));
	A_CHK(alGetEffectf(effect, AL_EAXREVERB_LATE_REVERB_DELAY, &env.ReverbDelay));
	A_CHK(alGetEffectf(effect, AL_EAXREVERB_ECHO_TIME, &env.EchoTime));
	A_CHK(alGetEffectf(effect, AL_EAXREVERB_ECHO_DEPTH, &env.EchoDepth));
	A_CHK(alGetEffectfv(effect, AL_EAXREVERB_LATE_REVERB_PAN, env.ReverbPan));
	A_CHK(alGetEffectf(effect, AL_EAXREVERB_MODULATION_TIME, &env.ModulationTime));
	A_CHK(alGetEffectf(effect, AL_EAXREVERB_MODULATION_DEPTH, &env.ModulationDepth));
	A_CHK(alGetEffectf(effect, AL_EAXREVERB_AIR_ABSORPTION_GAINHF, &env.AirAbsorptionHF));
	A_CHK(alGetEffectf(effect, AL_EAXREVERB_HFREFERENCE, &env.HFReference));
	A_CHK(alGetEffectf(effect, AL_EAXREVERB_LFREFERENCE, &env.LFReference));
	A_CHK(alGetEffectf(effect, AL_EAXREVERB_ROOM_ROLLOFF_FACTOR, &env.RoomRolloffFactor));
	ALint decayHFLimit = AL_EAXREVERB_DEFAULT_DECAY_HFLIMIT;
	A_CHK(alGetEffecti(effect, AL_EAXREVERB_DECAY_HFLIMIT, &decayHFLimit));
	env.DecayHFLimit = decayHFLimit;
}

void  CSoundRender_CoreA::_restart()
{
	inherited::_restart();
}

void CSoundRender_CoreA::refresh_devices()
{
	if (!pDeviceList)
		return;

	pDeviceList->Enumerate();
	Msg("SOUND: OpenAL: Device list refreshed, %d devices found", pDeviceList->GetNumDevices());

	if (pDeviceList->GetNumDevices() == 0)
		return;

	const ALDeviceDesc* pDeviceDesc = pDeviceList->GetDeviceDescByName(snd_device_name.c_str());
	if (!pDeviceDesc)
    {
        Msg("! SOUND: Current device not found after refresh: %s. Switching to default", snd_device_name.c_str());
		switch_device(pDeviceList->GetDefaultDeviceName());
    }
}

void CSoundRender_CoreA::default_device_changed()
{
    if (!pDeviceList)
        return;

    pDeviceList->Enumerate();
    if (pDeviceList->GetNumDevices() == 0)
        return;

    if (_stricmp(snd_device_name.c_str(), pDeviceList->GetDefaultDeviceName()) == 0)
    {
        const ALCchar* curDevice = pDevice ? alcGetString(pDevice, ALC_ALL_DEVICES_SPECIFIER) : nullptr;
        const ALCchar* newDefault = alcGetString(nullptr, ALC_DEFAULT_ALL_DEVICES_SPECIFIER);
        if (curDevice && newDefault && *newDefault != '\0' && _stricmp(curDevice, newDefault) == 0)
            return;

        Msg("SOUND: Default device changed, switching to new default device");
        switch_device(pDeviceList->GetDefaultDeviceName());
    }
}

void CSoundRender_CoreA::switch_device(LPCSTR device_name)
{
	if (!pDevice || !pContext)
		return;

	if (!pDeviceList)
		return;

	const ALDeviceDesc* pDeviceDesc = pDeviceList->GetDeviceDescByName(device_name);
	if (!pDeviceDesc)
	{
		Msg("! SOUND: Device not found: %s", device_name);
		return;
	}

	const ALDeviceDesc& deviceDesc = *pDeviceDesc;
	Msg("SOUND: Attempting to open device: name='%s', name_al='%s'", deviceDesc.name, deviceDesc.name_al);

	ALCdevice* newDevice = alcOpenDevice(deviceDesc.name_al);
	if (!newDevice)
	{
		Msg("! SOUND: Failed to open device: %s", deviceDesc.name);
		return;
	}

	ALCint ctxAttribs[7]{};
	ALCcontext* newContext = alcCreateContext(newDevice, build_context_attribs(psSoundHrtf, ctxAttribs));
	if (!newContext)
	{
		Msg("! SOUND: Failed to create context for device: %s", deviceDesc.name);
		alcCloseDevice(newDevice);
		return;
	}
	log_device_audio_config(newDevice, psSoundHrtf);

	bReady = false;
	pause_emitters(true);
	s_targets_defer.clear();

	ALfloat prevMasterGain = 1.f;
	alGetListenerf(AL_GAIN, &prevMasterGain);

	for (u32 it = 0; it < s_targets.size(); it++)
	{
		CSoundRender_TargetA* AlTarget = (CSoundRender_TargetA*)s_targets[it];
		AlTarget->_destroy();
	}

	DestroyEffect();

	ALCdevice* oldDevice = pDevice;
	ALCcontext* oldContext = pContext;

	if (alcMakeContextCurrent(newContext) != ALC_TRUE)
	{
		Msg("! SOUND: Failed to activate context for device: %s", deviceDesc.name);
		alcDestroyContext(newContext);
		alcCloseDevice(newDevice);

		if (alcMakeContextCurrent(oldContext) == ALC_TRUE)
		{
			LoadEffect();
			for (size_t it = 0; it < s_targets.size(); )
			{
				CSoundRender_TargetA* AlTarget = (CSoundRender_TargetA*)s_targets[it];
				AlTarget->SetSlot(m_is_supported ? slot : u32(-1));
				AlTarget->priority = -1.f;
				if (!AlTarget->_initialize())
				{
					AlTarget->_destroy();
					xr_delete(s_targets[it]);
					s_targets.erase(s_targets.begin() + it);
				}
				else
				{
					++it;
				}
			}
			restart_emitters();
			bReady = true;
		}
		pause_emitters(false);
		return;
	}

	pDevice = newDevice;
	pContext = newContext;
	m_applied_hrtf = psSoundHrtf;
	m_failed_hrtf = -1;
	m_hrtf_retry_timer = 0.f;
	snd_device_name = deviceDesc.name;

	alcDestroyContext(oldContext);
	alcCloseDevice(oldDevice);

	alGetError();
	alcGetError(pDevice);
	A_CHK(alListener3f(AL_POSITION, Listener.position.x, Listener.position.y, -Listener.position.z));
	A_CHK(alListener3f(AL_VELOCITY, Listener.prevVelocity.x, Listener.prevVelocity.y, -Listener.prevVelocity.z));
	if (Listener.orientation[0].square_magnitude() > EPS_S && Listener.orientation[1].square_magnitude() > EPS_S)
	{
		A_CHK(alListenerfv(AL_ORIENTATION, &Listener.orientation[0].x));
	}
	else
	{
		Fvector orient[2] = { {0.f, 0.f, 1.f}, {0.f, 1.f, 0.f} };
		A_CHK(alListenerfv(AL_ORIENTATION, &orient[0].x));
	}
	A_CHK(alListenerf(AL_GAIN, prevMasterGain));

	LoadEffect();

	for (size_t it = 0; it < s_targets.size(); )
	{
		CSoundRender_TargetA* AlTarget = (CSoundRender_TargetA*)s_targets[it];
		AlTarget->SetSlot(m_is_supported ? slot : u32(-1));
		AlTarget->priority = -1.f;
		if (!AlTarget->_initialize())
		{
			AlTarget->_destroy();
			xr_delete(s_targets[it]);
			s_targets.erase(s_targets.begin() + it);
		}
		else
		{
			++it;
		}
	}

	restart_emitters();
	pause_emitters(false);
	bReady = true;

	Msg("SOUND: Switched to device: %s", deviceDesc.name);
}

void CSoundRender_CoreA::_initialize(int stage)
{
	if (stage == 0)
	{
		pDeviceList = xr_new<ALDeviceList>();

		if (0 == pDeviceList->GetNumDevices())
		{
			CHECK_OR_EXIT(0, "OpenAL: Can't create sound device.");
			xr_delete(pDeviceList);
		}
		return;
	}

	pDeviceList->SelectBestDevice();

	const ALDeviceDesc* pDeviceDesc = pDeviceList->GetDeviceDescByName(snd_device_name.c_str());
	if (!pDeviceDesc)
	{
		Msg("! SOUND: Saved device not found: %s. Falling back to default.", snd_device_name.c_str());
		snd_device_name = "";
		pDeviceList->SelectBestDevice();
		pDeviceDesc = pDeviceList->GetDeviceDescByName(snd_device_name.c_str());
	}
	R_ASSERT2(pDeviceDesc, make_string("Sound device not found: %s", snd_device_name.c_str()));
	const ALDeviceDesc& deviceDesc = *pDeviceDesc;
	// OpenAL device
	pDevice = alcOpenDevice(deviceDesc.name_al);
	if (pDevice == nullptr)
	{
		CHECK_OR_EXIT(0, "SOUND: OpenAL: Failed to create device.");
		bPresent = FALSE;
		return;
	}

	// Get the device specifier.
	const ALCchar* deviceSpecifier;
	deviceSpecifier = alcGetString(pDevice, ALC_DEVICE_SPECIFIER);

	// Create context
	ALCint ctxAttribs[7]{};
	pContext = alcCreateContext(pDevice, build_context_attribs(psSoundHrtf, ctxAttribs));
	if (pContext == nullptr) {
		CHECK_OR_EXIT(0, "SOUND: OpenAL: Failed to create context.");
		bPresent = FALSE;
		alcCloseDevice(pDevice);
		pDevice = nullptr;
		return;
	}
	m_applied_hrtf = psSoundHrtf;
	m_failed_hrtf = -1;
	m_hrtf_retry_timer = 0.f;
	log_device_audio_config(pDevice, psSoundHrtf);

	// clear errors
	alGetError();
	alcGetError(pDevice);

	// Set active context
	AC_CHK(alcMakeContextCurrent(pContext));

	// initialize listener
	A_CHK(alListener3f (AL_POSITION,0.f,0.f,0.f));
	A_CHK(alListener3f (AL_VELOCITY,0.f,0.f,0.f));
	Fvector orient[2] = {{0.f, 0.f, 1.f}, {0.f, 1.f, 0.f}};
	A_CHK(alListenerfv (AL_ORIENTATION,&orient[0].x));
	A_CHK(alListenerf (AL_GAIN,1.f));

	// Check for EFX extension

	// Define a macro to help load the function pointers.
#define LOAD_PROC(T, x)  ((x) = FUNCTION_CAST(T, alGetProcAddress(#x)))
	// Filter object functions
	LOAD_PROC(LPALGENFILTERS, alGenFilters);
	LOAD_PROC(LPALDELETEFILTERS, alDeleteFilters);
	LOAD_PROC(LPALISFILTER, alIsFilter);
	LOAD_PROC(LPALFILTERI, alFilteri);
	LOAD_PROC(LPALFILTERIV, alFilteriv);
	LOAD_PROC(LPALFILTERF, alFilterf);
	LOAD_PROC(LPALFILTERFV, alFilterfv);
	LOAD_PROC(LPALGETFILTERI, alGetFilteri);
	LOAD_PROC(LPALGETFILTERIV, alGetFilteriv);
	LOAD_PROC(LPALGETFILTERF, alGetFilterf);
	LOAD_PROC(LPALGETFILTERFV, alGetFilterfv);

	// Effect object functions
	LOAD_PROC(LPALGENEFFECTS, alGenEffects);
	LOAD_PROC(LPALDELETEEFFECTS, alDeleteEffects);
	LOAD_PROC(LPALISEFFECT, alIsEffect);
	LOAD_PROC(LPALEFFECTI, alEffecti);
	LOAD_PROC(LPALEFFECTIV, alEffectiv);
	LOAD_PROC(LPALEFFECTF, alEffectf);
	LOAD_PROC(LPALEFFECTFV, alEffectfv);
	LOAD_PROC(LPALGETEFFECTI, alGetEffecti);
	LOAD_PROC(LPALGETEFFECTIV, alGetEffectiv);
	LOAD_PROC(LPALGETEFFECTF, alGetEffectf);
	LOAD_PROC(LPALGETEFFECTFV, alGetEffectfv);

	// Auxiliary effect slot object functions
	LOAD_PROC(LPALGENAUXILIARYEFFECTSLOTS, alGenAuxiliaryEffectSlots);
	LOAD_PROC(LPALDELETEAUXILIARYEFFECTSLOTS, alDeleteAuxiliaryEffectSlots);
	LOAD_PROC(LPALISAUXILIARYEFFECTSLOT, alIsAuxiliaryEffectSlot);
	LOAD_PROC(LPALAUXILIARYEFFECTSLOTI, alAuxiliaryEffectSloti);
	LOAD_PROC(LPALAUXILIARYEFFECTSLOTIV, alAuxiliaryEffectSlotiv);
	LOAD_PROC(LPALAUXILIARYEFFECTSLOTF, alAuxiliaryEffectSlotf);
	LOAD_PROC(LPALAUXILIARYEFFECTSLOTFV, alAuxiliaryEffectSlotfv);
	LOAD_PROC(LPALGETAUXILIARYEFFECTSLOTI, alGetAuxiliaryEffectSloti);
	LOAD_PROC(LPALGETAUXILIARYEFFECTSLOTIV, alGetAuxiliaryEffectSlotiv);
	LOAD_PROC(LPALGETAUXILIARYEFFECTSLOTF, alGetAuxiliaryEffectSlotf);
	LOAD_PROC(LPALGETAUXILIARYEFFECTSLOTFV, alGetAuxiliaryEffectSlotfv);
#undef LOAD_PROC

	LoadEffect();

	// Init listener struct
	Listener.position.set(0.0f, 0.0f, 0.0f);
	Listener.prevVelocity.set(0.0f, 0.0f, 0.0f);
	Listener.curVelocity.set(0.0f, 0.0f, 0.0f);
	Listener.accVelocity.set(0.0f, 0.0f, 0.0f);
	Listener.orientation[0].set(0.0f, 0.0f, 1.0f);
	Listener.orientation[1].set(0.0f, 1.0f, 0.0f);

	inherited::_initialize(stage);

	if (stage == 1) //first initialize
	{
		// Pre-create targets
		CSoundRender_Target* T = nullptr;
		for (u32 tit = 0; tit < u32(psSoundTargets); tit++)
		{
			T = xr_new<CSoundRender_TargetA>();
			if (T->_initialize())
			{
				s_targets.push_back(T);
			}
			else
			{
				char command[256] = {0};
				Log("! SOUND: OpenAL: Max targets - ", tit);
				sprintf(command, "snd_targets %d", tit);
				Console->Execute(command);
				T->_destroy();
				xr_delete(T);
				break;
			}
		}
	}
}

void CSoundRender_CoreA::set_master_volume(float f)
{
	if (bPresent)
	{
		A_CHK(alListenerf (AL_GAIN,f));
	}
}

bool CSoundRender_CoreA::get_output_loudness(float& momentary, float& short_term, float& peak)
{
	if (!bPresent || !pDevice)
		return false;
	// Device independent: alcGetProcAddress reads the static ALC function table.
	static const auto get_loudness = FUNCTION_CAST(LPALCGETOUTPUTLOUDNESSDMN,
		alcGetProcAddress(nullptr, "alcGetOutputLoudnessDMN"));
	ALCfloat values[3];
	if (!get_loudness || get_loudness(pDevice, values) != ALC_TRUE)
		return false;
	momentary = values[0];
	short_term = values[1];
	peak = values[2];
	return true;
}

void CSoundRender_CoreA::_clear()
{
	inherited::_clear();
	// remove targets
	CSoundRender_Target* T = nullptr;
	for (u32 tit = 0; tit < s_targets.size(); tit++)
	{
		T = s_targets[tit];
		T->_destroy();
		xr_delete(T);
	}
	s_targets.clear();
	s_targets_defer.clear();

	DestroyEffect();

	// Reset the current context to NULL and release context/device if initialized.
	if (pContext)
	{
		alcMakeContextCurrent(NULL);
		alcDestroyContext(pContext);
		pContext = nullptr;
	}
	if (pDevice)
	{
		alcCloseDevice(pDevice);
		pDevice = nullptr;
	}
	xr_delete(pDeviceList);
}

void CSoundRender_CoreA::update_listener(const Fvector& P, const Fvector& D, const Fvector& N, float dt)
{
	PROF_EVENT("Sound: update_listener", PROF_CAT(Audio));
	inherited::update_listener(P, D, N, dt);

	if (m_applied_hrtf != psSoundHrtf)
	{
		if (m_hrtf_retry_timer > 0.f)
			m_hrtf_retry_timer -= _max(dt, 0.f);
		if (m_hrtf_retry_timer <= 0.f || m_failed_hrtf != psSoundHrtf)
			apply_hrtf_mode();
	}

	Listener.curVelocity.sub(P, Listener.position);

	if (dt > EPS_S)
	{
		const float a = soundSmoothingParams::getTimeDeltaSmoothing();
		const float p = soundSmoothingParams::power;
		const float scale = p / dt;
		Listener.accVelocity.x = soundSmoothingParams::getSmoothedValue(Listener.curVelocity.x * scale, Listener.accVelocity.x, a);
		Listener.accVelocity.y = soundSmoothingParams::getSmoothedValue(Listener.curVelocity.y * scale, Listener.accVelocity.y, a);
		Listener.accVelocity.z = soundSmoothingParams::getSmoothedValue(Listener.curVelocity.z * scale, Listener.accVelocity.z, a);
		if (!_valid(Listener.accVelocity))
			Listener.accVelocity.set(0.f, 0.f, 0.f);
	}
	
	Listener.prevVelocity.set(Listener.accVelocity);

	// Msg("listener sound update delta %.3f, velocity %.3f, %.3f, %.3f, power %.1f, alpha %.3f", dt, Listener.prevVelocity.x, Listener.prevVelocity.y, Listener.prevVelocity.z, soundSmoothingParams::power, soundSmoothingParams::alpha);

	if (!Listener.position.similar(P))
	{
		Listener.position.set(P);
		bListenerMoved = TRUE;
	}
	Listener.orientation[0].set(D.x, D.y, -D.z);
	Listener.orientation[1].set(N.x, N.y, -N.z);

	A_CHK(alListener3f (AL_POSITION,Listener.position.x,Listener.position.y,-Listener.position.z));
	A_CHK(alListener3f (AL_VELOCITY, Listener.prevVelocity.x, Listener.prevVelocity.y, -Listener.prevVelocity.z));
	A_CHK(alListenerfv (AL_ORIENTATION,&Listener.orientation[0].x));
}
