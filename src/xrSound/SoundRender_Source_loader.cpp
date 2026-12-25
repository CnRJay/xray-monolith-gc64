#include "stdafx.h"
#pragma hdrstop

#include <msacm.h>

#include "SoundRender_Core.h"
#include "SoundRender_Source.h"

//	SEEK_SET	0	File beginning
//	SEEK_CUR	1	Current file pointer position
//	SEEK_END	2	End-of-file
int ov_seek_func(void* datasource, s64 offset, int whence)
{
	switch (whence)
	{
	case SEEK_SET: ((IReader*)datasource)->seek((int)offset);
		break;
	case SEEK_CUR: ((IReader*)datasource)->advance((int)offset);
		break;
	case SEEK_END: ((IReader*)datasource)->seek((int)offset + ((IReader*)datasource)->length());
		break;
	}
	return 0;
}

size_t ov_read_func(void* ptr, size_t size, size_t nmemb, void* datasource)
{
	IReader* F = (IReader*)datasource;
	const int elapsed = F->elapsed();
	if (elapsed <= 0 || size == 0 || nmemb == 0)
		return 0;
	const size_t exist_block = size_t(elapsed) / size;
	const size_t read_block = _min(exist_block, nmemb);
	if (read_block > 0)
		F->r(ptr, (int)(read_block * size));
	return read_block;
}

int ov_close_func(void* datasource)
{
	return 0;
}

long ov_tell_func(void* datasource)
{
	return ((IReader*)datasource)->tell();
}

void CSoundRender_Source::decompress(u32 line, OggVorbis_File* ovf)
{
	VERIFY(ovf);
	// decompression of one cache-line
	u32 line_size = SoundRender->cache.get_linesize();
	char* dest = (char*)SoundRender->cache.get_dataptr(CAT, line);
	if (m_wformat.nChannels == 0)
	{
		Memory.mem_fill(dest, 0, line_size);
		return;
	}
	const u64 byte_offs = u64(line) * u64(line_size);
	if (byte_offs >= dwBytesTotal)
	{
		Memory.mem_fill(dest, 0, line_size);
		return;
	}
	const u32 left_file = dwBytesTotal - u32(byte_offs);
	const u32 left = (u32)_min(left_file, line_size);
	const s64 pcm_offs = s64(byte_offs / (2ull * m_wformat.nChannels));

	// seek
	const s64 cur_pos = ov_pcm_tell(ovf);
	if (cur_pos != pcm_offs)
		ov_pcm_seek(ovf, pcm_offs);

	// decompress
	i_decompress_fr(ovf, dest, left);
	if (left < line_size)
		Memory.mem_fill(dest + left, 0, line_size - left);
}

namespace
{
	// Fast single-stream Ogg Vorbis metadata reader: reads rate, channels, X-Ray comment[0], and
	// last-page granulepos without unpacking Vorbis codebooks or CRC-scanning via ov_open_callbacks.
	// Returns false on any non-standard/chained/multi-page-comment OGG so LoadWave falls back to libvorbisfile.
	static bool FastParseOggMetadata(
		const u8* data, size_t size,
		u32& outRate, u16& outChannels, s64& outPcmTotal,
		const u8*& outComment0, u32& outComment0Len)
	{
		outComment0 = nullptr;
		outComment0Len = 0;

		if (!data || size < 85)
			return false;

		// ---- Page 0: Vorbis Identification Header ----
		if (memcmp(data, "OggS", 4) != 0 || data[4] != 0 || (data[5] & 0x02) == 0)
			return false;
		s64 p0Granule = 0;
		CopyMemory(&p0Granule, data + 6, sizeof(p0Granule));
		if (p0Granule != 0)
			return false;

		u32 serialno = 0;
		CopyMemory(&serialno, data + 14, sizeof(serialno));
		const u8 p0Segs = data[26];
		if (p0Segs == 0 || 27u + p0Segs > size)
			return false;

		size_t p0Body = 0;
		for (u8 i = 0; i < p0Segs; ++i)
			p0Body += data[27 + i];
		const size_t p0End = 27u + p0Segs + p0Body;
		if (p0Body < 30 || p0End + 27 > size)
			return false;

		const u8* idPkt = data + 27 + p0Segs;
		if (idPkt[0] != 0x01 || memcmp(idPkt + 1, "vorbis", 6) != 0)
			return false;
		u32 vorbisVer = 0;
		CopyMemory(&vorbisVer, idPkt + 7, sizeof(vorbisVer));
		if (vorbisVer != 0)
			return false;

		const u8 channels = idPkt[11];
		u32 rate = 0;
		CopyMemory(&rate, idPkt + 12, sizeof(rate));
		if (channels == 0 || rate != 44100)
			return false;

		// ---- Page 1: Vorbis Comment Header (must start uncontinued and complete within Page 1) ----
		const u8* p1 = data + p0End;
		const size_t p1Avail = size - p0End;
		if (p1Avail < 27 || memcmp(p1, "OggS", 4) != 0 || p1[4] != 0 || (p1[5] & 0x01) != 0)
			return false;
		u32 p1Serial = 0;
		CopyMemory(&p1Serial, p1 + 14, sizeof(p1Serial));
		if (p1Serial != serialno)
			return false;

		const u8 p1Segs = p1[26];
		if (p1Segs == 0 || 27u + p1Segs > p1Avail)
			return false;

		// Compute first packet length from segment lacing; require termination (< 255) on this page
		size_t cmtPktLen = 0;
		bool cmtComplete = false;
		for (u8 i = 0; i < p1Segs; ++i)
		{
			const u8 seg = p1[27 + i];
			cmtPktLen += seg;
			if (seg < 255)
			{
				cmtComplete = true;
				break;
			}
		}
		if (!cmtComplete || 27u + p1Segs + cmtPktLen > p1Avail || cmtPktLen < 15)
			return false;

		const u8* cmt = p1 + 27 + p1Segs;
		if (cmt[0] != 0x03 || memcmp(cmt + 1, "vorbis", 6) != 0)
			return false;

		size_t off = 7;
		u32 vendorLen = 0;
		CopyMemory(&vendorLen, cmt + off, sizeof(vendorLen));
		off += 4;
		if (off + vendorLen + 4 > cmtPktLen)
			return false;
		off += vendorLen;

		u32 userComments = 0;
		CopyMemory(&userComments, cmt + off, sizeof(userComments));
		off += 4;
		if (userComments > 0)
		{
			if (off + 4 > cmtPktLen)
				return false;
			u32 c0Len = 0;
			CopyMemory(&c0Len, cmt + off, sizeof(c0Len));
			off += 4;
			if (off + c0Len > cmtPktLen)
				return false;
			outComment0 = cmt + off;
			outComment0Len = c0Len;
		}

		// ---- Last OGG Page: scan backward for exact EOF EOS page matching serialno ----
		const size_t maxBack = (size > 65536) ? 65536 : size;
		const size_t minPos = size - maxBack;
		s64 lastGranule = -1;
		for (size_t pos = size - 27; ; --pos)
		{
			if (data[pos] == 'O' && data[pos + 1] == 'g' && data[pos + 2] == 'g' && data[pos + 3] == 'S' &&
				data[pos + 4] == 0 && (data[pos + 5] & 0x04) != 0)
			{
				u32 sNo = 0;
				CopyMemory(&sNo, data + pos + 14, sizeof(sNo));
				if (sNo == serialno)
				{
					const u8 nSegs = data[pos + 26];
					if (pos + 27u + nSegs <= size)
					{
						size_t body = 0;
						for (u8 i = 0; i < nSegs; ++i)
							body += data[pos + 27 + i];
						if (pos + 27u + nSegs + body == size)
						{
							CopyMemory(&lastGranule, data + pos + 6, sizeof(lastGranule));
							break;
						}
					}
				}
			}
			if (pos <= minPos)
				break;
		}

		if (lastGranule <= 0)
			return false;

		outRate = rate;
		outChannels = channels;
		outPcmTotal = lastGranule;
		return true;
	}
}

bool CSoundRender_Source::LoadWave(LPCSTR pName, bool prefetch)
{
	PROF_EVENT("Sound: Load ogg", PROF_CAT(Streaming));
	pname = pName;

	IReader* wave = FS.r_open(pname.c_str());
	if (prefetch && !(wave && wave->length()))
	{
		Msg("! Can't open wave file: %s", pname.c_str());
		if (wave)
			FS.r_close(wave);
		return false;
	}
	R_ASSERT3(wave&&wave->length(), "Can't open wave file:", pname.c_str());

	u32 rate = 0;
	u16 channels = 0;
	s64 pcm_total = 0;
	const u8* comment0 = nullptr;
	u32 comment0_len = 0;

	OggVorbis_File ovf{};
	bool used_ovf = false;

	if (!FastParseOggMetadata(static_cast<const u8*>(wave->pointer()), static_cast<size_t>(wave->length()),
	                          rate, channels, pcm_total, comment0, comment0_len))
	{
		// Fallback to full libvorbisfile parse for non-standard/chained/multi-page-comment OGGs
		ov_callbacks ovc = {ov_read_func, ov_seek_func, ov_close_func, ov_tell_func};
		if (ov_open_callbacks(wave, &ovf, NULL, 0, ovc) < 0)
		{
			Msg("! Failed to open wave stream: %s", pname.c_str());
			FS.r_close(wave);
			return false;
		}
		used_ovf = true;

		vorbis_info* ovi = ov_info(&ovf, -1);
		if (prefetch && !ovi)
		{
			Msg("! Invalid source info: %s", pname.c_str());
			ov_clear(&ovf);
			FS.r_close(wave);
			return false;
		}
		R_ASSERT3(ovi, "Invalid source info:", pname.c_str());

		if (ovi->rate != 44100 || ovi->channels <= 0)
		{
			Msg("! Warning: Invalid source rate/channels: %s", pname.c_str());
			ov_clear(&ovf);
			FS.r_close(wave);
			return false;
		}

		rate = u32(ovi->rate);
		channels = u16(ovi->channels);
		pcm_total = ov_pcm_total(&ovf, -1);
		if (pcm_total <= 0)
		{
			Msg("! Warning: Invalid source length: %s", pname.c_str());
			ov_clear(&ovf);
			FS.r_close(wave);
			return false;
		}

		vorbis_comment* ovm = ov_comment(&ovf, -1);
		if (ovm && ovm->comments)
		{
			comment0 = reinterpret_cast<const u8*>(ovm->user_comments[0]);
			comment0_len = u32(ovm->comment_lengths[0]);
		}
	}

#ifdef DEBUG
    if (channels == 2)
    {
        Msg("stereo sound source [%s]", pname.c_str());
    }
#endif // #ifdef DEBUG

	ZeroMemory(&m_wformat, sizeof( WAVEFORMATEX ));

	m_wformat.nSamplesPerSec = rate; //44100;
	m_wformat.wFormatTag = WAVE_FORMAT_PCM;
	m_wformat.nChannels = channels;
	m_wformat.wBitsPerSample = 16;

	m_wformat.nBlockAlign = m_wformat.wBitsPerSample / 8 * m_wformat.nChannels;
	m_wformat.nAvgBytesPerSec = m_wformat.nSamplesPerSec * m_wformat.nBlockAlign;

	dwBytesTotal = u32(pcm_total * m_wformat.nBlockAlign);
	fTimeTotal = s_f_def_source_footer + dwBytesTotal / float(m_wformat.nAvgBytesPerSec);

	if (comment0 && comment0_len >= sizeof(u32))
	{
		IReader F(const_cast<u8*>(comment0), int(comment0_len));
		u32 vers = F.r_u32();
		if (vers == 0x0001 && comment0_len >= 16)
		{
			m_fMinDist = F.r_float();
			m_fMaxDist = F.r_float();
			m_fBaseVolume = 1.0f;
			m_uGameType = F.r_u32();
			m_fMaxAIDist = m_fMaxDist;
		}
		else if (vers == 0x0002 && comment0_len >= 20)
		{
			m_fMinDist = F.r_float();
			m_fMaxDist = F.r_float();
			m_fBaseVolume = F.r_float();
			m_uGameType = F.r_u32();
			m_fMaxAIDist = m_fMaxDist;
		}
		else if (vers == OGG_COMMENT_VERSION && comment0_len >= 24)
		{
			m_fMinDist = F.r_float();
			m_fMaxDist = F.r_float();
			m_fBaseVolume = F.r_float();
			m_uGameType = F.r_u32();
			m_fMaxAIDist = F.r_float();
		} 
		else
		{
			if (Core.isDebug())
			{
				Log("! Invalid ogg-comment version or truncated header, file: ", pname.c_str());
			}
		}
	}
	else
	{
		if (Core.isDebug())
		{
			Log("! Missing ogg-comment, file: ", pname.c_str());
		}
	}
	if (prefetch && !((m_fMaxAIDist >= 0.1f) && (m_fMaxDist >= 0.1f)))
	{
		Msg("! Invalid max distance: %s", pname.c_str());
		if (used_ovf)
			ov_clear(&ovf);
		FS.r_close(wave);
		return false;
	}
	R_ASSERT3((m_fMaxAIDist >= 0.1f) && (m_fMaxDist >= 0.1f), "Invalid max distance.", pname.c_str());

	if (used_ovf)
		ov_clear(&ovf);
	FS.r_close(wave);

	return true;
}

bool CSoundRender_Source::load(LPCSTR name, bool prefetch)
{
	string_path fn, N;
	xr_strcpy(N, name);
	strlwr(N);
	if (strext(N)) *strext(N) = 0;

	fname = N;

	strconcat(sizeof(fn), fn, N, ".ogg");
	if (!FS.exist("$level$", fn))
		FS.update_path(fn, "$game_sounds$", fn);

	if (!FS.exist(fn)){ 
		{
			Msg("! Can't find sound '%s'", name);
			FS.update_path(fn, "$game_sounds$", "$no_sound.ogg");
		}
    }

	if (!LoadWave(fn, prefetch))
	{
		if (prefetch)
			return false;
		// Fall back to $no_sound.ogg when a modded OGG has an unsupported sample rate so m_wformat is valid
		string_path fallback_fn;
		FS.update_path(fallback_fn, "$game_sounds$", "$no_sound.ogg");
		if (_stricmp(fn, fallback_fn) != 0 && FS.exist(fallback_fn) && LoadWave(fallback_fn, false))
		{
			SoundRender->cache.cat_create(CAT, dwBytesTotal);
			return true;
		}
		return false;
	}
	SoundRender->cache.cat_create(CAT, dwBytesTotal);
	return true;
}

void CSoundRender_Source::unload()
{
	SoundRender->cache.cat_destroy(CAT);
	fTimeTotal = 0.0f;
	dwBytesTotal = 0;
}
