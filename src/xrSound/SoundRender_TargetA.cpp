#include "stdafx.h"
#pragma hdrstop

#include "soundrender_TargetA.h"
#include "soundrender_emitter.h"
#include "soundrender_source.h"
#include "../xrServerEntities/ai_sounds.h"

xr_vector<u8> g_target_temp_data;
xr_vector<u8> g_target_temp_data_16;

CSoundRender_TargetA::CSoundRender_TargetA(): CSoundRender_Target()
{
	cache_gain = 0.f;
	cache_pitch = 1.f;
	pSource = 0;
	Slot = u32(-1);
	m_directFilter = 0;
	m_directFilterBound = FALSE;
	cache_filter_gainhf = -1.f;
}

CSoundRender_TargetA::~CSoundRender_TargetA()
{
}

void CSoundRender_TargetA::SetSlot(ALuint NewSlot)
{
	Slot = NewSlot;
}

BOOL CSoundRender_TargetA::_initialize()
{
	inherited::_initialize();
	// initialize buffer
	A_CHK(alGenBuffers (sdef_target_count, pBuffers));
	alGenSources(1, &pSource);
	ALenum error = alGetError();
	if (AL_NO_ERROR == error)
	{
		A_CHK(alSourcei (pSource, AL_LOOPING, AL_FALSE));
		A_CHK(alSourcef (pSource, AL_MIN_GAIN, 0.f));
		A_CHK(alSourcef (pSource, AL_MAX_GAIN, 1.f));
		A_CHK(alSourcef (pSource, AL_GAIN, cache_gain));
		A_CHK(alSourcef (pSource, AL_PITCH, cache_pitch));
		if (SoundRenderA)
			m_directFilter = SoundRenderA->create_lowpass_filter();
		m_directFilterBound = FALSE;
		invalidate_parameter_cache();
		startup_buffers_queued = 0;
		return TRUE;
	}
	else
	{
		Msg("! sound: OpenAL: Can't create source. Error: %s.", (LPCSTR)alGetString(error));
		return FALSE;
	}
}

void CSoundRender_TargetA::_destroy()
{
	// clean up target
	if (alIsSource(pSource))
	{
		if (m_directFilterBound)
			alSourcei(pSource, AL_DIRECT_FILTER, AL_FILTER_NULL);
		alDeleteSources(1, &pSource);
	}
	m_directFilterBound = FALSE;
	if (SoundRenderA)
		SoundRenderA->destroy_filter(m_directFilter);
	else
		m_directFilter = 0;
	A_CHK(alDeleteBuffers (sdef_target_count, pBuffers));
	inherited::_destroy();
}

void CSoundRender_TargetA::_restart()
{
	_destroy();
	_initialize();
}

void CSoundRender_TargetA::start(CSoundRender_Emitter* E)
{
	inherited::start(E);
	invalidate_parameter_cache();
	startup_buffers_queued = 0;

	// Calc storage (aligned to nBlockAlign; 0 if source failed to load valid PCM format)
	const WAVEFORMATEX& wfx = E->source()->m_wformat;
	const ALuint align = _max<ALuint>(1u, wfx.nBlockAlign);
	ALuint raw_block = (wfx.nAvgBytesPerSec > 0 && wfx.nSamplesPerSec > 0)
		? (sdef_target_block * wfx.nAvgBytesPerSec / 1000)
		: 0u;
	buf_block = (raw_block > 0u) ? _max<ALuint>(align, (raw_block / align) * align) : 0u;
	if (buf_block > 0u)
		prepare_block_storage();
}

void CSoundRender_TargetA::render()
{
	// Queue a single short initial block so streaming starts immediately without a 1.2s
	// decode/upload burst; remaining safety blocks prime incrementally in update().
	queue_initial_buffer();
	if (Slot != u32(-1) && !m_pEmitter->bIntro)
	{
		A_CHK(alSource3i(pSource, AL_AUXILIARY_SEND_FILTER, Slot, 0, AL_FILTER_NULL));
	}
	// demonized: explicitly disable effects by sending sounds to null slot, ie. not sending
	else
	{
		A_CHK(alSource3i(pSource, AL_AUXILIARY_SEND_FILTER, AL_EFFECTSLOT_NULL, 0, NULL));
	}
	if (buf_block > 0u)
		A_CHK(alSourcePlay(pSource));

	inherited::render();
}

void CSoundRender_TargetA::stop()
{
	if (rendering)
	{
		A_CHK(alSourceStop(pSource));
		A_CHK(alSourcei (pSource, AL_BUFFER, NULL));
		A_CHK(alSourcei (pSource, AL_SOURCE_RELATIVE, TRUE));
		if (m_directFilterBound)
		{
			alSourcei(pSource, AL_DIRECT_FILTER, AL_FILTER_NULL);
			m_directFilterBound = FALSE;
		}
	}
	startup_buffers_queued = 0;
	invalidate_parameter_cache();
	inherited::stop();
}

void CSoundRender_TargetA::rewind()
{
	inherited::rewind();

	A_CHK(alSourceStop(pSource));
	A_CHK(alSourcei (pSource, AL_BUFFER, NULL));
	queue_initial_buffer();
	if (buf_block > 0u)
		A_CHK(alSourcePlay (pSource));
}

void CSoundRender_TargetA::update()
{
	inherited::update();

	if (buf_block == 0u)
		return;

	ALint processed;
	// Get status
	A_CHK(alGetSourcei(pSource, AL_BUFFERS_PROCESSED, &processed));

	if (processed > 0)
	{
		while (processed)
		{
			ALuint BufferID;
			A_CHK(alSourceUnqueueBuffers(pSource, 1, &BufferID));
			fill_block(BufferID, buf_block);
			A_CHK(alSourceQueueBuffers(pSource, 1, &BufferID));
			--processed;
		}
	}

	if (startup_buffers_queued < sdef_target_count && SoundRender->try_begin_target_prime())
	{
		const u64 prime_started = CPU::qpc_freq ? CPU::QPC() : 0ull;
		const ALuint buffer = pBuffers[startup_buffers_queued];
		fill_block(buffer, buf_block);
		A_CHK(alSourceQueueBuffers(pSource, 1, &buffer));
		++startup_buffers_queued;
		SoundRender->finish_target_prime(prime_started ? (CPU::QPC() - prime_started) : 0ull);
	}

	ALint state;
	A_CHK(alGetSourcei(pSource, AL_SOURCE_STATE, &state));
	if (state != AL_PLAYING)
	{
		A_CHK(alSourcePlay(pSource));
	}
}

void CSoundRender_TargetA::fill_parameters()
{
	CSoundRender_Emitter* SE = m_pEmitter;
	VERIFY(SE);

	inherited::fill_parameters();

	// 3D params (cached to eliminate redundant OpenAL calls for unchanged emitters)
	VERIFY2(m_pEmitter, SE->source()->file_name());
	const float reference_distance = m_pEmitter->p_source.min_distance;
	if (!cache_parameters_valid || cache_reference_distance != reference_distance)
	{
		cache_reference_distance = reference_distance;
		A_CHK(alSourcef(pSource, AL_REFERENCE_DISTANCE, reference_distance));
	}

	VERIFY2(m_pEmitter, SE->source()->file_name());
	const float max_distance = m_pEmitter->p_source.max_distance;
	if (!cache_parameters_valid || cache_max_distance != max_distance)
	{
		cache_max_distance = max_distance;
		A_CHK(alSourcef(pSource, AL_MAX_DISTANCE, max_distance));
	}

	VERIFY2(m_pEmitter, SE->source()->file_name ());
	const Fvector& position = m_pEmitter->p_source.position;
	if (!cache_parameters_valid || cache_position.x != position.x ||
		cache_position.y != position.y || cache_position.z != position.z)
	{
		cache_position = position;
		A_CHK(alSource3f(pSource, AL_POSITION, position.x, position.y, -position.z));
	}

	VERIFY2(m_pEmitter, SE->source()->file_name());
	const Fvector& velocity = m_pEmitter->p_source.velocity;
	if (!cache_parameters_valid || cache_velocity.x != velocity.x ||
		cache_velocity.y != velocity.y || cache_velocity.z != velocity.z)
	{
		cache_velocity = velocity;
		A_CHK(alSource3f(pSource, AL_VELOCITY, velocity.x, velocity.y, -velocity.z));
	}

	VERIFY2(m_pEmitter, SE->source()->file_name());
	const BOOL relative = m_pEmitter->b2D;
	if (!cache_parameters_valid || cache_relative != relative)
	{
		cache_relative = relative;
		A_CHK(alSourcei(pSource, AL_SOURCE_RELATIVE, relative));
	}

	if (!cache_parameters_valid || cache_rolloff != psSoundRolloff)
	{
		cache_rolloff = psSoundRolloff;
		A_CHK(alSourcef(pSource, AL_ROLLOFF_FACTOR, psSoundRolloff));
	}
	cache_parameters_valid = TRUE;

	// Per-source EFX low-pass filtering: wall occlusion muffling + distance air absorption (3D effects only)
	if (m_directFilter != 0 && SoundRenderA && SoundRenderA->m_is_supported)
	{
		const bool eligible_3d =
			psSoundEfxOcclusionLpf &&
			!m_pEmitter->b2D &&
			!m_pEmitter->bIntro &&
			m_pEmitter->owner_data &&
			(m_pEmitter->owner_data->s_type != st_Music) &&
			(m_pEmitter->owner_data->g_type != SOUND_TYPE_WORLD_AMBIENT);

		if (eligible_3d)
		{
			// 1. Wall occlusion HF cut (maps occluder_volume 1.0 -> 1.0, psSoundOcclusionScale -> ~0.14)
			const float occ_span = _max(1.f - psSoundOcclusionScale, 0.1f);
			const float occ_amount = clampr((1.f - m_pEmitter->occluder_volume) / occ_span, 0.f, 1.f);
			const float wall_gain_hf = 1.f - 0.86f * (occ_amount * occ_amount * (3.f - 2.f * occ_amount));

			// 2. Distance air absorption HF rolloff beyond 15m (keeps close sounds crisp, distant gunfights bassy)
			const float dist = SoundRender->listener_position().distance_to(position);
			const float dist_gain_hf = (dist > 15.f)
				? clampr(expf(-(dist - 15.f) * 0.0055f), 0.22f, 1.f)
				: 1.f;

			const float target_gain_hf = clampr(wall_gain_hf * dist_gain_hf, 0.08f, 1.f);
			if (target_gain_hf < 0.985f)
			{
				if (!m_directFilterBound || !fsimilar(target_gain_hf, cache_filter_gainhf, 0.015f))
				{
					cache_filter_gainhf = target_gain_hf;
					SoundRenderA->update_lowpass_filter(m_directFilter, 1.0f, target_gain_hf);
					A_CHK(alSourcei(pSource, AL_DIRECT_FILTER, m_directFilter));
					m_directFilterBound = TRUE;
				}
			}
			else if (m_directFilterBound)
			{
				cache_filter_gainhf = 1.f;
				A_CHK(alSourcei(pSource, AL_DIRECT_FILTER, AL_FILTER_NULL));
				m_directFilterBound = FALSE;
			}
		}
		else if (m_directFilterBound)
		{
			cache_filter_gainhf = 1.f;
			A_CHK(alSourcei(pSource, AL_DIRECT_FILTER, AL_FILTER_NULL));
			m_directFilterBound = FALSE;
		}
	}

	VERIFY2(m_pEmitter, SE->source()->file_name());
	float _gain = m_pEmitter->smooth_volume;
	clamp(_gain, EPS_S, 1.f);
	if (!fsimilar(_gain, cache_gain, 0.01f))
	{
		cache_gain = _gain;
		A_CHK(alSourcef (pSource, AL_GAIN, _gain));
	}

	VERIFY2(m_pEmitter, SE->source()->file_name());
	float _pitch = m_pEmitter->p_source.freq;
	clamp(_pitch, EPS_L, 2.f);

	if (!fsimilar(cache_pitch, _pitch * psSpeedOfSound))
	{
		cache_pitch = _pitch * psSpeedOfSound;

		// Only update time to stop for non-looped sounds
		if (!m_pEmitter->iPaused && (m_pEmitter->m_current_state == CSoundRender_Emitter::stStarting || m_pEmitter->m_current_state == CSoundRender_Emitter::stPlaying || m_pEmitter->m_current_state == CSoundRender_Emitter::stSimulating))
			m_pEmitter->fTimeToStop = SoundRender->fTimer_Value + ((m_pEmitter->get_length_sec() - (SoundRender->fTimer_Value - m_pEmitter->fTimeStarted)) / cache_pitch);

		A_CHK(alSourcef(pSource, AL_PITCH, cache_pitch));
	}
	VERIFY2(m_pEmitter, SE->source()->file_name());
}

void CSoundRender_TargetA::prepare_block_storage()
{
	R_ASSERT(m_pEmitter);
	xr_vector<u8>& storage = (m_pEmitter->source()->m_wformat.nChannels == 1) ? g_target_temp_data : g_target_temp_data_16;
	if (storage.size() < buf_block)
		storage.resize(buf_block);
}

void CSoundRender_TargetA::queue_initial_buffer()
{
	R_ASSERT(sdef_target_count > 0);
	if (!m_pEmitter || buf_block == 0u)
	{
		startup_buffers_queued = sdef_target_count;
		return;
	}
	const WAVEFORMATEX& wfx = m_pEmitter->source()->m_wformat;
	if (wfx.nSamplesPerSec == 0 || wfx.nAvgBytesPerSec == 0)
	{
		buf_block = 0u;
		startup_buffers_queued = sdef_target_count;
		return;
	}
	const ALuint align = _max<ALuint>(1u, wfx.nBlockAlign);
	ALuint initial_block_size = _min<ALuint>(buf_block, sdef_target_initial_block * wfx.nAvgBytesPerSec / 1000);
	initial_block_size = (initial_block_size / align) * align;
	if (initial_block_size == 0u)
		initial_block_size = _min<ALuint>(align, buf_block);
	fill_block(pBuffers[0], initial_block_size);
	A_CHK(alSourceQueueBuffers(pSource, 1, pBuffers));
	startup_buffers_queued = 1;
}

void CSoundRender_TargetA::fill_block(ALuint BufferID, const ALuint block_size)
{
	R_ASSERT(m_pEmitter);
	if (buf_block == 0u || block_size == 0u)
		return;
	const ALuint clamped_size = _min<ALuint>(block_size, buf_block);
	const ALuint sample_rate = m_pEmitter->source()->m_wformat.nSamplesPerSec;
	if (sample_rate == 0u)
		return;
	const ALuint format = (m_pEmitter->source()->m_wformat.nChannels == 1) ? AL_FORMAT_MONO16 : AL_FORMAT_STEREO16;
	if (format == AL_FORMAT_MONO16)
	{
		prepare_block_storage();
		m_pEmitter->fill_block(&g_target_temp_data.front(), clamped_size);
		A_CHK(alBufferData(BufferID, format, &g_target_temp_data.front(), clamped_size, sample_rate));
	}
	else
	{
		prepare_block_storage();
		m_pEmitter->fill_block(&g_target_temp_data_16.front(), clamped_size);
		A_CHK(alBufferData(BufferID, format, &g_target_temp_data_16.front(), clamped_size, sample_rate));
	}
}

void CSoundRender_TargetA::source_changed()
{
	dettach();
	attach();
	if (m_pEmitter && m_pEmitter->source())
	{
		const WAVEFORMATEX& wfx = m_pEmitter->source()->m_wformat;
		const ALuint align = _max<ALuint>(1u, wfx.nBlockAlign);
		ALuint raw_block = (wfx.nAvgBytesPerSec > 0 && wfx.nSamplesPerSec > 0)
			? (sdef_target_block * wfx.nAvgBytesPerSec / 1000)
			: 0u;
		buf_block = (raw_block > 0u) ? _max<ALuint>(align, (raw_block / align) * align) : 0u;
		if (buf_block > 0u)
			prepare_block_storage();
	}
}
