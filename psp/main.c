// Native PSP front end for the Bitsy core: sceGu blit of the 256x256 buffer (1:1, centred on
// 480x272), vblank pacing, d-pad/analog input, 333 MHz, HOME exits cleanly.
// The game (game.bitsy) and font (font.txt) are read from the EBOOT's folder; music.mp3 (optional)
// is the page's background music; psp.ini (optional) holds settings:
//   hold_delay_ms=150   hold a direction this long before the avatar repeats steps
//                       (PSP default = the repeat time: continuous walking; Bitsy itself uses 500)
//   hold_repeat_ms=150  time between repeated steps
// bitsy.log (next to the EBOOT): audio status and underrun counts every 30 s and at exit.
//   music_volume=70     background MP3 volume, percent
//   sound_volume=100    Bitsy tune/blip volume, percent
#include <pspkernel.h>
#include <pspdisplay.h>
#include <pspgu.h>
#include <pspctrl.h>
#include <psppower.h>
#include <pspdebug.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../src/bitsy.h"
#include "audio.h"

PSP_MODULE_INFO("BitsyPSP", 0, 1, 0);
PSP_MAIN_THREAD_ATTR(THREAD_ATTR_USER | THREAD_ATTR_VFPU);
PSP_HEAP_SIZE_KB(-1024);

#define SCR_W 480
#define SCR_H 272
#define BUF_W 512

static volatile int exit_requested;
static char log_path[320];
static void log_stats(const char* when) {
	FILE* f = fopen(log_path, "a");
	if (!f) return;
	PspAudioStats* s = &psp_audio_stats;
	fprintf(f, "%s: %s blocks=%u underruns=%u mp3_restarts=%u decoded=%u max_read=%uus max_decode=%uus\n", when,
		psp_audio_status(), s->blocks, s->underruns, s->loops, s->decoded_frames, s->max_read_us, s->max_decode_us);
	fclose(f);
}
static unsigned int __attribute__((aligned(64))) gu_list[8192];

static int exit_callback(int a, int b, void* c) {
	exit_requested = 1;
	for (int i = 0; i < 30; i++) sceKernelDelayThread(100000); // main loop exits first normally
	sceKernelExitGame();
	return 0;
}
static int callback_thread(SceSize args, void* argp) {
	int cbid = sceKernelCreateCallback("bitsy exit", exit_callback, NULL);
	sceKernelRegisterExitCallback(cbid);
	sceKernelSleepThreadCB();
	return 0;
}

static char* slurp(const char* path) {
	FILE* f = fopen(path, "rb");
	if (!f) return NULL;
	fseek(f, 0, SEEK_END);
	long n = ftell(f);
	fseek(f, 0, SEEK_SET);
	char* b = malloc(n + 1);
	if (b) { b[fread(b, 1, n, f)] = 0; }
	fclose(f);
	return b;
}

static void fatal(const char* msg) {
	pspDebugScreenInit();
	pspDebugScreenPrintf("Bitsy player error:\n\n%s\n\nPress HOME to quit.", msg);
	while (!exit_requested) sceDisplayWaitVblankStart();
	sceKernelExitGame();
}

static void gu_init(void) {
	sceGuInit();
	sceGuStart(GU_DIRECT, gu_list);
	sceGuDrawBuffer(GU_PSM_8888, (void*)0, BUF_W);
	sceGuDispBuffer(SCR_W, SCR_H, (void*)(BUF_W * SCR_H * 4), BUF_W);
	sceGuOffset(2048 - SCR_W / 2, 2048 - SCR_H / 2);
	sceGuViewport(2048, 2048, SCR_W, SCR_H);
	sceGuScissor(0, 0, SCR_W, SCR_H);
	sceGuEnable(GU_SCISSOR_TEST);
	sceGuDisable(GU_DEPTH_TEST);
	sceGuDisable(GU_BLEND);
	sceGuEnable(GU_TEXTURE_2D);
	sceGuClearColor(0xFF000000);
	sceGuClear(GU_COLOR_BUFFER_BIT);
	sceGuFinish();
	sceGuSync(0, 0);
	sceDisplayWaitVblankStart();
	sceGuDisplay(GU_TRUE);
}

struct Vertex { unsigned short u, v; short x, y, z; };

static void draw(void) {
	uint32_t* fb = bitsy_fb();
	sceKernelDcacheWritebackRange(fb, BITSY_FB_W * BITSY_FB_H * 4);
	sceGuStart(GU_DIRECT, gu_list);
	sceGuClearColor(bitsy_bg());
	sceGuClear(GU_COLOR_BUFFER_BIT);
	sceGuTexMode(GU_PSM_8888, 0, 0, 0);
	sceGuTexImage(0, BITSY_FB_W, BITSY_FB_H, BITSY_FB_W, fb);
	sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGB);
	sceGuTexFilter(GU_NEAREST, GU_NEAREST);
	sceGuTexWrap(GU_CLAMP, GU_CLAMP);
	sceGuTexFlush();
	// vertical strips of 64 px keep the texture cache happy
	const int x0 = (SCR_W - BITSY_FB_W) / 2, y0 = (SCR_H - BITSY_FB_H) / 2;
	for (int sx = 0; sx < BITSY_FB_W; sx += 64) {
		struct Vertex* v = (struct Vertex*)sceGuGetMemory(2 * sizeof(struct Vertex));
		v[0].u = sx; v[0].v = 0; v[0].x = x0 + sx; v[0].y = y0; v[0].z = 0;
		v[1].u = sx + 64; v[1].v = BITSY_FB_H; v[1].x = x0 + sx + 64; v[1].y = y0 + BITSY_FB_H; v[1].z = 0;
		sceGuDrawArray(GU_SPRITES, GU_TEXTURE_16BIT | GU_VERTEX_16BIT | GU_TRANSFORM_2D, 2, 0, v);
	}
	sceGuFinish();
	sceGuSync(0, 0);
	sceDisplayWaitVblankStart();
	sceGuSwapBuffers();
}

static unsigned read_input(void) {
	SceCtrlData pad;
	sceCtrlPeekBufferPositive(&pad, 1);
	unsigned b = 0;
	if (pad.Buttons & PSP_CTRL_UP) b |= BTN_UP;
	if (pad.Buttons & PSP_CTRL_DOWN) b |= BTN_DOWN;
	if (pad.Buttons & PSP_CTRL_LEFT) b |= BTN_LEFT;
	if (pad.Buttons & PSP_CTRL_RIGHT) b |= BTN_RIGHT;
	if (pad.Buttons & (PSP_CTRL_CROSS | PSP_CTRL_CIRCLE)) b |= BTN_A;
	if (pad.Buttons & PSP_CTRL_START) b |= BTN_START;
	// analog stick: dominant axis outside a 40% dead zone
	int dx = (int)pad.Lx - 128, dy = (int)pad.Ly - 128;
	const int dead = 52;
	if (abs(dx) > dead || abs(dy) > dead) {
		if (abs(dx) > abs(dy)) b |= dx < 0 ? BTN_LEFT : BTN_RIGHT;
		else b |= dy < 0 ? BTN_UP : BTN_DOWN;
	}
	return b;
}

int main(int argc, char* argv[]) {
	scePowerSetClockFrequency(333, 333, 166);
	SceUID th = sceKernelCreateThread("bitsy callbacks", callback_thread, 0x11, 0x1000, PSP_THREAD_ATTR_USER, NULL);
	if (th >= 0) sceKernelStartThread(th, 0, NULL);

	char dir[256] = "ms0:/PSP/GAME/InThePines";
	if (argc > 0 && argv[0]) {
		snprintf(dir, sizeof dir, "%s", argv[0]);
		char* s = strrchr(dir, '/');
		if (s) *s = 0;
	}
	char path[320];
	snprintf(path, sizeof path, "%s/game.bitsy", dir);
	char* game = slurp(path);
	if (!game) fatal("game.bitsy not found next to EBOOT.PBP");
	snprintf(path, sizeof path, "%s/font.txt", dir);
	char* font = slurp(path);
	if (!font) fatal("font.txt not found next to EBOOT.PBP");
	if (bitsy_load(game, font) < 0) fatal(bitsy_error());

	int hold_delay = -1, hold_repeat = 150, music_vol = 70, sound_vol = 100;
	snprintf(path, sizeof path, "%s/psp.ini", dir);
	FILE* ini = fopen(path, "r");
	if (ini) {
		char line[128], key[64];
		int v;
		while (fgets(line, sizeof line, ini)) {
			if (sscanf(line, " %63[^= ] = %d", key, &v) != 2) continue;
			if (!strcmp(key, "hold_delay_ms")) hold_delay = v;
			else if (!strcmp(key, "hold_repeat_ms")) hold_repeat = v;
			else if (!strcmp(key, "music_volume")) music_vol = v;
			else if (!strcmp(key, "sound_volume")) sound_vol = v;
		}
		fclose(ini);
	}
	if (hold_delay < 0) hold_delay = hold_repeat; // walk continuously while held
	bitsy_set_hold_timing(hold_delay, hold_repeat);
	bitsy_set_synth_volume(sound_vol);
	snprintf(path, sizeof path, "%s/music.mp3", dir);
	FILE* m = fopen(path, "rb");
	if (m) fclose(m);
	psp_audio_start(m ? path : NULL, music_vol);
	snprintf(log_path, sizeof log_path, "%s/bitsy.log", dir);
	FILE* lf = fopen(log_path, "w");
	if (lf) {
		fprintf(lf, "bitsy-psp: %s, hold %d/%d ms, music %d%%, sound %d%%\n", psp_audio_status(), hold_delay, hold_repeat, music_vol, sound_vol);
		fclose(lf);
	}

	sceCtrlSetSamplingCycle(0);
	sceCtrlSetSamplingMode(PSP_CTRL_MODE_ANALOG);
	gu_init();

	unsigned prev = 0;
	SceUInt64 log_t = sceKernelGetSystemTimeWide();
	SceUInt64 t_prev = sceKernelGetSystemTimeWide();
	while (!exit_requested) {
		unsigned held = read_input();
		unsigned pressed = held & ~prev;
		prev = held;
		SceUInt64 now = sceKernelGetSystemTimeWide();
		int dt = (int)((now - t_prev) / 1000);
		if (dt < 1) dt = 1;
		t_prev += (SceUInt64)dt * 1000;
		bitsy_update(dt, held, pressed);
		draw();
		if (now - log_t >= 30000000ULL) { log_t = now; char w[32]; snprintf(w, sizeof w, "t=%us", (unsigned)(now / 1000000)); log_stats(w); }
	}
	psp_audio_stop();
	log_stats("exit");
	sceGuTerm();
	sceKernelExitGame();
	return 0;
}
