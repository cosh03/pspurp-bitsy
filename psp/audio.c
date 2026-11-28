// PSP audio: one thread that streams the optional background MP3 (music.mp3 next to the EBOOT,
// decoded by the PSP's MP3 hardware via sceMp3, read from the memory stick in 64 KB chunks, looped)
// and mixes Bitsy's two pulse channels on top, then feeds the SRC channel.
#include <pspkernel.h>
#include <pspaudio.h>
#include <pspmp3.h>
#include <psputility.h>
#include <string.h>
#include <stdio.h>
#include "../src/bitsy.h"
#include "audio.h"

#define BLOCK 1024                // frames per output block (~23 ms at 44.1 kHz)
#define FIFO_FRAMES 8192

static unsigned char __attribute__((aligned(64))) mp3_buf[64 * 1024];
static short __attribute__((aligned(64))) pcm_buf[1152 * 2 * 4];
static short __attribute__((aligned(64))) out_buf[2][BLOCK * 2];
static short fifo[FIFO_FRAMES * 2];
static int fifo_r, fifo_n;

static SceUID fd = -1;
static int mp3 = -1, mp3_channels = 2, rate = 44100;
static int music_volume = 70; // percent
static volatile int term;
static SceUID thread = -1;
static char status[128] = "audio off";

const char* psp_audio_status(void) { return status; }

static int fill_stream(void) {
	SceUChar8* dst; SceInt32 towrite, pos;
	if (sceMp3GetInfoToAddStreamData(mp3, &dst, &towrite, &pos) < 0) return -1;
	if (sceIoLseek32(fd, pos, PSP_SEEK_SET) < 0) return -1;
	int r = sceIoRead(fd, dst, towrite);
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
	snprintf(status, sizeof status, "music.mp3 %d Hz %d ch", rate, mp3_channels);
	return 0;
}

static int decode_frame(void) {
	if (sceMp3CheckStreamDataNeeded(mp3) > 0) fill_stream();
	short* pcm;
	int bytes = sceMp3Decode(mp3, &pcm);
	if (bytes <= 0) { sceMp3ResetPlayPosition(mp3); return bytes == 0 ? 0 : -1; }
	int frames = bytes / (2 * mp3_channels);
	for (int i = 0; i < frames && fifo_n < FIFO_FRAMES; i++) {
		int w = (fifo_r + fifo_n) % FIFO_FRAMES;
		short l = pcm[i * mp3_channels], r = mp3_channels > 1 ? pcm[i * mp3_channels + 1] : l;
		fifo[w * 2] = l * music_volume / 100;
		fifo[w * 2 + 1] = r * music_volume / 100;
		fifo_n++;
	}
	return frames;
}

static int audio_main(SceSize args, void* argp) {
	if (sceAudioSRCChReserve(BLOCK, rate, 2) < 0) { snprintf(status, sizeof status, "sceAudioSRCChReserve failed"); return 0; }
	int bad = 0, cur = 0;
	while (!term) {
		while (mp3 >= 0 && fifo_n < BLOCK && bad < 8) {
			int r = decode_frame();
			if (r <= 0) bad++; else bad = 0;
		}
		if (bad >= 8 && mp3 >= 0) { snprintf(status, sizeof status, "mp3 decode failed, music off"); mp3 = -1; }
		short* o = out_buf[cur];
		int n = fifo_n < BLOCK ? fifo_n : BLOCK;
		for (int i = 0; i < n; i++) {
			o[i * 2] = fifo[fifo_r * 2];
			o[i * 2 + 1] = fifo[fifo_r * 2 + 1];
			fifo_r = (fifo_r + 1) % FIFO_FRAMES;
		}
		fifo_n -= n;
		memset(o + n * 2, 0, (BLOCK - n) * 4);
		bitsy_audio_mix(o, BLOCK, rate);
		sceAudioSRCOutputBlocking(PSP_AUDIO_VOLUME_MAX, o);
		cur ^= 1;
	}
	sceAudioSRCChRelease();
	return 0;
}

void psp_audio_start(const char* music_path, int music_vol) {
	music_volume = music_vol;
	if (music_path) mp3_open(music_path);
	term = 0;
	thread = sceKernelCreateThread("bitsy audio", audio_main, 0x12, 0x4000, PSP_THREAD_ATTR_USER, NULL);
	if (thread >= 0) sceKernelStartThread(thread, 0, NULL);
}

void psp_audio_stop(void) {
	if (thread < 0) return;
	term = 1;
	SceUInt t = 500000;
	sceKernelWaitThreadEnd(thread, &t);
	sceKernelDeleteThread(thread);
	thread = -1;
	if (mp3 >= 0) { sceMp3ReleaseMp3Handle(mp3); sceMp3TermResource(); mp3 = -1; }
	if (fd >= 0) { sceIoClose(fd); fd = -1; }
}
