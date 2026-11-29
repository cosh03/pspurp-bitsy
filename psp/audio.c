// PSP audio, two threads:
//  - decoder thread (below the output thread, above the game): owns the music file and sceMp3;
//    reads the memory stick and decodes into a 2 s PCM ring, then sleeps until there is room.
//    Memory-stick latency spikes only drain the ring, they never stall the output.
//  - output thread (highest): takes 2048 frames from the ring (never does file I/O or decoding),
//    mixes Bitsy's two pulse channels on top with saturation, feeds the SRC channel.
// Underruns (ring empty while music is on) are counted for bitsy.log.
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

static int mp3_open(const char* path) {
	fd = sceIoOpen(path, PSP_O_RDONLY, 0777);
	if (fd < 0) { snprintf(status, sizeof status, "no music.mp3"); return -1; }
	int r = sceUtilityLoadModule(PSP_MODULE_AV_AVCODEC);
	if (r < 0 && r != (int)0x80020139) { snprintf(status, sizeof status, "avcodec load %08x", r); return -1; }
	r = sceUtilityLoadModule(PSP_MODULE_AV_MP3);
	if (r < 0 && r != (int)0x80020139) { snprintf(status, sizeof status, "mp3 module load %08x", r); return -1; }
	if ((r = sceMp3InitResource()) < 0) { snprintf(status, sizeof status, "sceMp3InitResource %08x", r); return -1; }
	// skip an ID3v2 tag
	unsigned char h[10];
	SceOff start = 0;
	if (sceIoRead(fd, h, 10) == 10 && !memcmp(h, "ID3", 3))
		start = 10 + ((h[6] & 0x7f) << 21 | (h[7] & 0x7f) << 14 | (h[8] & 0x7f) << 7 | (h[9] & 0x7f)) + ((h[5] & 0x10) ? 10 : 0);
	SceMp3InitArg a;
	a.mp3StreamStart = start;
	a.mp3StreamEnd = sceIoLseek32(fd, 0, PSP_SEEK_END);
	a.mp3Buf = mp3_buf; a.mp3BufSize = sizeof mp3_buf;
	a.pcmBuf = (SceUChar8*)pcm_buf; a.pcmBufSize = sizeof pcm_buf;
	mp3 = sceMp3ReserveMp3Handle(&a);
	if (mp3 < 0) { snprintf(status, sizeof status, "sceMp3ReserveMp3Handle %08x", mp3); return -1; }
	fill_stream();
	if ((r = sceMp3Init(mp3)) < 0) { snprintf(status, sizeof status, "sceMp3Init %08x", r); sceMp3ReleaseMp3Handle(mp3); mp3 = -1; return -1; }
	sceMp3SetLoopNum(mp3, -1);
	rate = sceMp3GetSamplingRate(mp3);
	mp3_channels = sceMp3GetMp3ChannelNum(mp3);
	if (rate <= 0) rate = 44100;
	if (mp3_channels < 1) mp3_channels = 2;
	snprintf(status, sizeof status, "music.mp3 %d Hz %d ch", rate, mp3_channels);
	return 0;
}

// decoder thread: keep the PCM ring full
static int decoder_main(SceSize args, void* argp) {
	pspSdkDisableFPUExceptions();
	int bad = 0;
	while (!term && mp3 >= 0) {
		if (RING_FRAMES - 1 - ring_used() < 1152) { sceKernelDelayThread(10000); continue; }
		if (sceMp3CheckStreamDataNeeded(mp3) > 0) fill_stream();
		short* pcm;
		SceUInt32 t0 = sceKernelGetSystemTimeLow();
		int bytes = sceMp3Decode(mp3, &pcm);
		SceUInt32 dt = sceKernelGetSystemTimeLow() - t0;
		if (dt > psp_audio_stats.max_decode_us) psp_audio_stats.max_decode_us = dt;
		if (bytes <= 0) {
			// end of stream without looping, or an error: restart from the beginning
			sceMp3ResetPlayPosition(mp3);
			psp_audio_stats.loops++;
			if (++bad >= 8) { snprintf(status, sizeof status, "mp3 decode failed (%08x), music off", bytes); music_on = 0; break; }
			continue;
		}
		bad = 0;
		int frames = bytes / (2 * mp3_channels);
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
	int cur = 0;
	while (!term) {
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
		sceAudioSRCOutputBlocking(PSP_AUDIO_VOLUME_MAX, o);
		cur ^= 1;
	}
	sceAudioSRCChRelease();
	return 0;
}

void psp_audio_start(const char* music_path, int music_vol) {
	music_volume = music_vol;
	if (music_path && mp3_open(music_path) == 0) music_on = 1;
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
	SceUInt t = 500000;
	if (dec_thread >= 0) { sceKernelWaitThreadEnd(dec_thread, &t); sceKernelDeleteThread(dec_thread); dec_thread = -1; }
	t = 500000;
	if (out_thread >= 0) { sceKernelWaitThreadEnd(out_thread, &t); sceKernelDeleteThread(out_thread); out_thread = -1; }
	if (mp3 >= 0) { sceMp3ReleaseMp3Handle(mp3); sceMp3TermResource(); mp3 = -1; }
	if (fd >= 0) { sceIoClose(fd); fd = -1; }
}
