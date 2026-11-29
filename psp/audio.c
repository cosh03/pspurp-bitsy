// PSP audio, two threads:
//  - decoder thread (below the output thread, above the game): owns the music file and sceMp3;
//    reads the memory stick and decodes into a 2 s PCM ring, then sleeps until there is room.
//    Memory-stick latency spikes only drain the ring, they never stall the output.
//  - output thread (highest): takes 2048 frames from the ring (never does file I/O or decoding),
//    mixes Bitsy's two pulse channels on top with saturation, feeds the SRC channel.
// Underruns (ring empty while music is on) are counted for bitsy.log.
// Sleep/resume: while psp_suspending is set neither thread touches the file, the decoder or the SRC
// channel. After a resume (psp_resume_gen changed) the decoder drops the file handle and the sceMp3
// handle (the memory stick handle and the Media Engine state may not survive sleep) and opens both
// again at about the position it had reached; read/decode errors reopen the same way, a bounded
// number of times, then the music stops (the game goes on). SRC output errors re-reserve the channel.
#include <pspkernel.h>
#include <pspsdk.h>
#include <pspaudio.h>
#include <pspmp3.h>
#include <psputility.h>
#include <string.h>
#include <stdio.h>
#include "../src/bitsy.h"
#include "audio.h"

#define BLOCK 2048                 // frames per output block (~46 ms at 44.1 kHz)
#define RING_FRAMES (44100 * 2)    // 2 s of decoded music

static unsigned char __attribute__((aligned(64))) mp3_buf[64 * 1024];
static short __attribute__((aligned(64))) pcm_buf[1152 * 2 * 4];
static short __attribute__((aligned(64))) out_buf[2][BLOCK * 2];
static short ring[RING_FRAMES * 2];
static volatile int ring_w, ring_r; // frame indices, written by one side each

static SceUID fd = -1;
static int mp3 = -1, mp3_channels = 2, rate = 44100;
static int music_volume = 70; // percent
static volatile int term;
static SceUID out_thread = -1, dec_thread = -1;
static char status[128] = "audio off";
static volatile int music_on, music_started;
PspAudioStats psp_audio_stats;
volatile int psp_suspending;
volatile unsigned psp_resume_gen;

// the music stream, for reopening
static char music_path[320];
static SceOff stream_start, stream_end; // after the ID3 tag .. end of file
static SceOff handle_start;              // where the current sceMp3 handle starts (> stream_start: resumed mid-file)
static unsigned handle_frames;           // PCM frames decoded by the current handle (all its loops)
static int bitrate_kbps;                 // of the first frame (approximate for VBR files)
static int fd_stale;                     // debug build: fd was closed under the decoder (lost handle)

const char* psp_audio_status(void) { return status; }

static int ring_used(void) { return (ring_w - ring_r + RING_FRAMES) % RING_FRAMES; }

static int fill_stream(void) {
	SceUChar8* dst; SceInt32 towrite, pos;
	if (sceMp3GetInfoToAddStreamData(mp3, &dst, &towrite, &pos) < 0) return -1;
	if (towrite <= 0) return 0;
	SceUInt32 t0 = sceKernelGetSystemTimeLow();
	if (sceIoLseek32(fd, pos, PSP_SEEK_SET) < 0) return -1;
	int r = sceIoRead(fd, dst, towrite);
	SceUInt32 dt = sceKernelGetSystemTimeLow() - t0;
	if (dt > psp_audio_stats.max_read_us) psp_audio_stats.max_read_us = dt;
	if (r < 0) return -1;
	return sceMp3NotifyAddStreamData(mp3, r);
}

// MPEG audio layer III frame header -> frame length in bytes (0 = not a header)
static int mp3_frame_len(const unsigned char* h, int* kbps) {
	static const short br1[16] = { 0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0 };
	static const short br2[16] = { 0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0 };
	static const int sr1[3] = { 44100, 48000, 32000 };
	if (h[0] != 0xFF || (h[1] & 0xE0) != 0xE0) return 0;
	int ver = (h[1] >> 3) & 3, layer = (h[1] >> 1) & 3, bi = h[2] >> 4, si = (h[2] >> 2) & 3, pad = (h[2] >> 1) & 1;
	if (ver == 1 || layer != 1 || bi == 0 || bi == 15 || si == 3) return 0;
	int sr = sr1[si] >> (ver == 3 ? 0 : ver == 2 ? 1 : 2);
	int br = (ver == 3 ? br1 : br2)[bi];
	if (kbps) *kbps = br;
	return (ver == 3 ? 144000 : 72000) * br / sr + pad;
}

// first frame start at or after `at` (two consecutive headers of the same stream), or -1. Reads 4 KB windows
// 2 KB apart, so every candidate in the first half has its whole frame (at most 1441 bytes) plus the next header.
static SceOff mp3_find_frame(SceOff at) {
	static unsigned char b[4096];
	for (int chunk = 0; chunk < 8 && at < stream_end; chunk++, at += 2048) {
		if (sceIoLseek32(fd, (int)at, PSP_SEEK_SET) < 0) return -1;
		int n = sceIoRead(fd, b, sizeof b);
		if (n < 8) return -1;
		for (int i = 0; i < 2048 && i + 4 <= n; i++) {
			int len = mp3_frame_len(b + i, NULL);
			if (len < 24 || i + len + 4 > n) continue;
			const unsigned char* nx = b + i + len;
			if (mp3_frame_len(nx, NULL) && nx[1] == b[i + 1] && (nx[2] & 0x0C) == (b[i + 2] & 0x0C)) return at + i;
		}
	}
	return -1;
}

static void mp3_close(void) {
	if (mp3 >= 0) { sceMp3ReleaseMp3Handle(mp3); sceMp3TermResource(); mp3 = -1; }
	if (fd >= 0 && !fd_stale) sceIoClose(fd);
	fd = -1; fd_stale = 0;
}

// Opens music_path with a sceMp3 handle that starts at `at` (stream_start, or a byte offset inside the stream:
// moved to the next frame header). first: the first open (finds the stream bounds, sets the output rate).
static int mp3_open_at(SceOff at, int first) {
	int r;
	fd = sceIoOpen(music_path, PSP_O_RDONLY, 0777);
	if (fd < 0) { snprintf(status, sizeof status, "no music.mp3 (%08x)", fd); fd = -1; return -1; }
	if (first) {
		r = sceUtilityLoadModule(PSP_MODULE_AV_AVCODEC);
		if (r < 0 && r != (int)0x80020139) { snprintf(status, sizeof status, "avcodec load %08x", r); return -1; }
		r = sceUtilityLoadModule(PSP_MODULE_AV_MP3);
		if (r < 0 && r != (int)0x80020139) { snprintf(status, sizeof status, "mp3 module load %08x", r); return -1; }
		// skip an ID3v2 tag
		unsigned char h[10];
		stream_start = 0;
		if (sceIoRead(fd, h, 10) == 10 && !memcmp(h, "ID3", 3))
			stream_start = 10 + ((h[6] & 0x7f) << 21 | (h[7] & 0x7f) << 14 | (h[8] & 0x7f) << 7 | (h[9] & 0x7f)) + ((h[5] & 0x10) ? 10 : 0);
		stream_end = sceIoLseek32(fd, 0, PSP_SEEK_END);
		// bitrate for the resume position: the first frame's, or for a VBR file with a Xing/Info header
		// (frame count) the average
		SceOff f0 = mp3_find_frame(stream_start);
		static unsigned char fh[192];
		bitrate_kbps = 0;
		if (f0 >= 0 && sceIoLseek32(fd, (int)f0, PSP_SEEK_SET) >= 0 && sceIoRead(fd, fh, sizeof fh) == sizeof fh &&
		    mp3_frame_len(fh, &bitrate_kbps)) {
			int ver = (fh[1] >> 3) & 3, si = (fh[2] >> 2) & 3;
			int sr = (si == 0 ? 44100 : si == 1 ? 48000 : 32000) >> (ver == 3 ? 0 : ver == 2 ? 1 : 2);
			int spf = ver == 3 ? 1152 : 576;
			for (int i = 4; i + 12 <= (int)sizeof fh; i++) {
				if (memcmp(fh + i, "Xing", 4) && memcmp(fh + i, "Info", 4)) continue;
				if (fh[i + 7] & 1) {
					unsigned nf = (unsigned)fh[i + 8] << 24 | fh[i + 9] << 16 | fh[i + 10] << 8 | fh[i + 11];
					long long bytes = (long long)(stream_end - f0);
					if (nf > 0 && bytes > 0) {
						int avg = (int)(bytes * 8 * sr / ((long long)nf * spf * 1000));
						if (avg >= 8 && avg <= 448) bitrate_kbps = avg;
					}
				}
				break;
			}
		}
	}
	if (at > stream_start) {
		SceOff f = mp3_find_frame(at);
		at = f > stream_start ? f : stream_start;
	} else at = stream_start;
	if ((r = sceMp3InitResource()) < 0) { snprintf(status, sizeof status, "sceMp3InitResource %08x", r); return -1; }
	SceMp3InitArg a;
	a.mp3StreamStart = at;
	a.mp3StreamEnd = stream_end;
	a.mp3Buf = mp3_buf; a.mp3BufSize = sizeof mp3_buf;
	a.pcmBuf = (SceUChar8*)pcm_buf; a.pcmBufSize = sizeof pcm_buf;
	mp3 = sceMp3ReserveMp3Handle(&a);
	if (mp3 < 0) { snprintf(status, sizeof status, "sceMp3ReserveMp3Handle %08x", mp3); mp3 = -1; sceMp3TermResource(); return -1; }
	fill_stream();
	if ((r = sceMp3Init(mp3)) < 0) { snprintf(status, sizeof status, "sceMp3Init %08x", r); return -1; }
	// a handle resumed mid-file plays to the end once; the decoder then reopens at the real start (which loops)
	sceMp3SetLoopNum(mp3, at > stream_start ? 0 : -1);
	int sr = sceMp3GetSamplingRate(mp3), ch = sceMp3GetMp3ChannelNum(mp3);
	if (first) {
		rate = sr > 0 ? sr : 44100;
		mp3_channels = ch >= 1 ? ch : 2;
	} else if (sr != rate || ch != mp3_channels) {
		snprintf(status, sizeof status, "reopen: %d Hz %d ch, expected %d Hz %d ch", sr, ch, rate, mp3_channels);
		return -1; // not a frame of this stream: the caller falls back to the start
	}
	handle_start = at;
	handle_frames = 0;
	if (first) snprintf(status, sizeof status, "music.mp3 %d Hz %d ch %d kbps", rate, mp3_channels, bitrate_kbps);
	return 0;
}

// byte offset the music had been decoded up to (frame-exact for CBR files, approximate for VBR)
static SceOff mp3_position(void) {
	SceOff len = stream_end - stream_start;
	if (bitrate_kbps <= 0 || rate <= 0 || len <= 0) return stream_start;
	long long bytes = (long long)(handle_start - stream_start) + (long long)handle_frames * bitrate_kbps * 125 / rate;
	return stream_start + (SceOff)(bytes % len);
}

// Drops the file and sceMp3 handles and opens them again at `at` (-1: the current position). Bounded: a few
// tries (the later ones from the start of the track), then the music stops. Returns 0 if the music goes on.
static int mp3_reopen(const char* why, SceOff at) {
	if (at < 0) at = mp3_position();
	mp3_close();
	psp_audio_stats.reopens++;
	for (int attempt = 0; attempt < 5 && !term; attempt++) {
		while (psp_suspending && !term) sceKernelDelayThread(50000);
		if (term) break;
		if (attempt >= 2) at = stream_start;
		if (mp3_open_at(at, 0) == 0) {
			snprintf(status, sizeof status, "music.mp3 %d Hz %d ch, reopened at %d (%s)", rate, mp3_channels, (int)handle_start, why);
			return 0;
		}
		mp3_close();
		sceKernelDelayThread(200000 * (attempt + 1));
	}
	char st[sizeof status];
	snprintf(st, sizeof st, "music off: reopen after %s failed (%s)", why, status);
	memcpy(status, st, sizeof status);
	music_on = 0;
	return -1;
}

#ifdef BITSY_SUSPEND_TEST
void psp_audio_test_drop_file(void) {
	if (fd >= 0 && !fd_stale) { sceIoClose(fd); fd_stale = 1; }
}
#endif

// decoder thread: keep the PCM ring full
static int decoder_main(SceSize args, void* argp) {
	pspSdkDisableFPUExceptions();
	int bad = 0, read_fail = 0, reopens_left = 3;
	unsigned gen = psp_resume_gen;
	while (!term && mp3 >= 0) {
		if (psp_suspending) { sceKernelDelayThread(20000); continue; }   // going to sleep: no file I/O, no decoding
		if (gen != psp_resume_gen) {
			gen = psp_resume_gen;
			if (mp3_reopen("resume", -1) < 0) break;
			bad = read_fail = 0;
			continue;
		}
		if (RING_FRAMES - 1 - ring_used() < 1152) { sceKernelDelayThread(10000); continue; }
		if (sceMp3CheckStreamDataNeeded(mp3) > 0) {
			if (fill_stream() < 0) {
				// lost memory stick handle (sleep), or a read error: retry, then reopen (bounded)
				if (++read_fail >= 3) {
					read_fail = 0;
					if (reopens_left-- <= 0 || mp3_reopen("read error", -1) < 0) {
						if (music_on) { snprintf(status, sizeof status, "music off: music.mp3 read errors"); music_on = 0; }
						break;
					}
					continue;
				}
				sceKernelDelayThread(20000);
			} else read_fail = 0;
		}
		short* pcm;
		SceUInt32 t0 = sceKernelGetSystemTimeLow();
		int bytes = sceMp3Decode(mp3, &pcm);
		SceUInt32 dt = sceKernelGetSystemTimeLow() - t0;
		if (dt > psp_audio_stats.max_decode_us) psp_audio_stats.max_decode_us = dt;
		if (bytes <= 0) {
			psp_audio_stats.loops++;
			if (handle_start > stream_start) {
				// the resumed part ended: start over from the real start (that handle loops)
				if (mp3_reopen("loop after resume", stream_start) < 0) break;
				continue;
			}
			// end of stream without looping, or an error: restart from the beginning
			sceMp3ResetPlayPosition(mp3);
			if (++bad >= 8) {
				bad = 0;
				if (reopens_left-- > 0 && mp3_reopen("decode error", stream_start) == 0) continue;
				char st[sizeof status];
				snprintf(st, sizeof st, "mp3 decode failed (%08x), music off", bytes);
				memcpy(status, st, sizeof status);
				music_on = 0;
				break;
			}
			continue;
		}
		bad = 0;
		reopens_left = 3;
		int frames = bytes / (2 * mp3_channels);
		handle_frames += frames;
		int w = ring_w;
		for (int i = 0; i < frames; i++) {
			short l = pcm[i * mp3_channels], r = mp3_channels > 1 ? pcm[i * mp3_channels + 1] : l;
			ring[w * 2] = l * music_volume / 100;
			ring[w * 2 + 1] = r * music_volume / 100;
			w = (w + 1) % RING_FRAMES;
		}
		ring_w = w; // publish after the data is written
		psp_audio_stats.decoded_frames += frames;
		if (!music_started && ring_used() >= BLOCK * 4) music_started = 1;
	}
	return 0;
}

static int output_main(SceSize args, void* argp) {
	pspSdkDisableFPUExceptions(); // the Bitsy synth (float) runs here
	if (sceAudioSRCChReserve(BLOCK, rate, 2) < 0) { snprintf(status, sizeof status, "sceAudioSRCChReserve failed"); return 0; }
	int cur = 0, out_err = 0;
	while (!term) {
		if (psp_suspending) { sceKernelDelayThread(10000); continue; } // going to sleep: leave the SRC channel alone
		short* o = out_buf[cur];
		int n = 0;
		if (music_on && music_started) {
			int avail = ring_used();
			n = avail < BLOCK ? avail : BLOCK;
			int r = ring_r;
			for (int i = 0; i < n; i++) {
				o[i * 2] = ring[r * 2];
				o[i * 2 + 1] = ring[r * 2 + 1];
				r = (r + 1) % RING_FRAMES;
			}
			ring_r = r;
			if (n < BLOCK) psp_audio_stats.underruns++;
		}
		memset(o + n * 2, 0, (BLOCK - n) * 4);
		bitsy_audio_mix(o, BLOCK, rate); // saturating add
		psp_audio_stats.blocks++;
		if (sceAudioSRCOutputBlocking(PSP_AUDIO_VOLUME_MAX, o) < 0) {
			// the channel is gone (e.g. after a resume): never spin here (this thread outranks the game and the
			// HOME watchdog); wait a block, then reserve the channel again
			psp_audio_stats.out_errors++;
			sceKernelDelayThread(BLOCK * 1000 / (rate / 1000));
			if (++out_err >= 3) {
				out_err = 0;
				sceAudioSRCChRelease();
				if (sceAudioSRCChReserve(BLOCK, rate, 2) < 0) sceKernelDelayThread(500000);
			}
		} else out_err = 0;
		cur ^= 1;
	}
	sceAudioSRCChRelease();
	return 0;
}

void psp_audio_start(const char* path, int music_vol) {
	music_volume = music_vol;
	if (path) {
		snprintf(music_path, sizeof music_path, "%s", path);
		if (mp3_open_at(0, 1) == 0) music_on = 1;
		else mp3_close();
	}
	term = 0;
	// game (main) thread is 0x20: output above it, decoder between
	out_thread = sceKernelCreateThread("bitsy audio out", output_main, 0x12, 0x4000, PSP_THREAD_ATTR_USER, NULL);
	if (out_thread >= 0) sceKernelStartThread(out_thread, 0, NULL);
	if (music_on) {
		dec_thread = sceKernelCreateThread("bitsy mp3", decoder_main, 0x18, 0x8000, PSP_THREAD_ATTR_USER, NULL);
		if (dec_thread >= 0) sceKernelStartThread(dec_thread, 0, NULL);
	}
}

void psp_audio_stop(void) {
	term = 1;
	// a thread that does not end in time is killed, never waited for (HOME must always work); if the decoder was
	// stuck inside sceMp3, the Media Engine is left alone as well
	int dec_stuck = 0;
	SceUInt t = 500000;
	if (dec_thread >= 0) {
		if (sceKernelWaitThreadEnd(dec_thread, &t) < 0) { sceKernelTerminateDeleteThread(dec_thread); dec_stuck = 1; }
		else sceKernelDeleteThread(dec_thread);
		dec_thread = -1;
	}
	t = 500000;
	if (out_thread >= 0) {
		if (sceKernelWaitThreadEnd(out_thread, &t) < 0) sceKernelTerminateDeleteThread(out_thread);
		else sceKernelDeleteThread(out_thread);
		out_thread = -1;
	}
	if (dec_stuck) mp3 = -1;
	mp3_close();
}
