// Native PSP front end for the Bitsy core: sceGu blit of the 256x256 buffer (1:1, centred on
// 480x272), vblank pacing, d-pad/analog input, 333 MHz, HOME exits cleanly.
// Start modes (TUPRP launch protocol, tuprp-launcher/DESIGN.md section 2):
//   - standalone: no arguments, the game files sit next to the EBOOT; quitting goes to the XMB
//   - argv[1] = game folder, argv[2] = EBOOT to start on quit ("none"/missing = XMB); the shared
//     player lives at ms0:/PSP/GAME/TUPRP/players/bitsy/EBOOT.PBP
// Quit = HOME -> Yes, or L + R + Start (Start alone restarts the game, as in Bitsy; an ending
// restarts the game too, as in Bitsy). The game folder holds game.bitsy, font.txt (else
// fonts/ascii_small.txt or font.txt next to the player EBOOT), music.mp3 (optional, the page's
// background music), bitsy.log (written) and psp.ini (optional; else the player's) with settings:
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
#include <pspsdk.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../src/bitsy.h"
#include "audio.h"
#include "psp_exec.h"
#include "lastrun.h"

PSP_MODULE_INFO("BitsyPSP", 0, 1, 0);
PSP_MAIN_THREAD_ATTR(THREAD_ATTR_USER | THREAD_ATTR_VFPU);
PSP_HEAP_SIZE_KB(-1024);

#define SCR_W 480
#define SCR_H 272
#define BUF_W 512

static volatile int exit_requested;
static char own_dir[256] = "ms0:/PSP/GAME/InThePines";
static char return_path[256];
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

static volatile int home_requested, leaving;
static int gu_ready;
static SceUID home_sema = -1;
static void leave(const char* reason) __attribute__((noreturn));

// HOME -> "Quit game? Yes": the callback raises the flags and returns; the main loop leaves. If it has not
// within 3 s, the watchdog thread leaves from there.
static int exit_callback(int a, int b, void* c) {
	home_requested = 1;
	exit_requested = 1;
	if (home_sema >= 0) sceKernelSignalSema(home_sema, 1);
	return 0;
}
static int home_watchdog(SceSize args, void* argp) {
	sceKernelWaitSema(home_sema, 1, NULL);
	sceKernelDelayThread(3000000);
	lr_line("note", "HOME: the main loop did not leave within 3 s");
	leave("home");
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

// Leaves the player, the ONE exit path: ends lastrun.log, stops audio, then chain-loads the return EBOOT (the
// launcher gets argv[1] = "tuprp-return=<reason>") when there is one, else the XMB. Runs once; a second caller
// (HOME watchdog vs main thread) parks. reason: quit | error | home | oom
static void leave(const char* reason) {
	int intr = sceKernelCpuSuspendIntr();
	int already = leaving;
	leaving = 1;
	sceKernelCpuResumeIntr(intr);
	if (already) for (;;) sceKernelSleepThread();
	lr_exit(reason);
	psp_audio_stop();
	if (return_path[0]) {
		static char err[256], tag[48];
		snprintf(tag, sizeof tag, "tuprp-return=%s", reason);
		const char* av[2] = { return_path, tag };
		lr_leave(return_path);
		psp_exec_eboot(return_path, 2, av, own_dir, err, sizeof err);
		FILE* f = log_path[0] ? fopen(log_path, "a") : NULL;
		if (f) { fprintf(f, "return failed: %s\n", err); fclose(f); }
		lr_printf("note", "chain-load failed: %s", err);
	}
	lr_leave(NULL);
	sceKernelExitGame();
	for (;;) sceKernelSleepThread();
}

// Error screen in the debug font (no heap); the message goes to the logs first. Any button (after 1 s),
// HOME -> Yes or 60 s: leave.
static void fatal(const char* msg) __attribute__((noreturn));
static void fatal(const char* msg) {
	static int in_fatal;
	if (in_fatal++) leave("error");
	if (!msg || !*msg) msg = "Error (details in lastrun.log)";
	lr_line("error", msg);
	if (log_path[0]) { FILE* f = fopen(log_path, "a"); if (f) { fprintf(f, "error: %s\n", msg); fclose(f); } }
	if (gu_ready) sceGuSync(0, 0);
	pspDebugScreenInitEx((void*)0x44000000, PSP_DISPLAY_PIXEL_FORMAT_8888, 1);
	pspDebugScreenSetBackColor(0xFF000066);
	pspDebugScreenSetTextColor(0xFFFFFFFF);
	pspDebugScreenClear();
	pspDebugScreenSetXY(0, 1);
	pspDebugScreenPrintf(" Bitsy player error:\n\n %s\n\n Details in lastrun.log.   Press any button to %s.", msg,
		return_path[0] ? "go back" : "quit");
	sceCtrlSetSamplingCycle(0);
	SceCtrlData pad;
	for (int i = 0; i < 3600 && !exit_requested; i++) {
		sceDisplayWaitVblankStart();
		if (i > 60) {
			sceCtrlPeekBufferPositive(&pad, 1);
			if (pad.Buttons & 0xF3F9) break;
		}
	}
	leave(home_requested ? "home" : "error");
}

// libc exit()/abort() must not go straight to the XMB: linked with -Wl,--wrap=exit,--wrap=abort
void __wrap_exit(int code) {
	(void)code;
	lr_line("note", "exit() called");
	leave(home_requested ? "home" : "quit");
}
void __wrap_abort(void) { fatal("abort() called (an assertion or a fatal library error)"); }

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
	gu_ready = 1;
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
	// L + R + Start quits (same as HOME; FAKE-08 uses the same combo)
	const unsigned quit = PSP_CTRL_LTRIGGER | PSP_CTRL_RTRIGGER | PSP_CTRL_START;
	if ((pad.Buttons & quit) == quit) exit_requested = 1;
	else if ((pad.Buttons & PSP_CTRL_START) && !(pad.Buttons & (PSP_CTRL_LTRIGGER | PSP_CTRL_RTRIGGER))) b |= BTN_START;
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
	pspSdkDisableFPUExceptions();
	lr_measure_heap_kb();
	home_sema = sceKernelCreateSema("bitsy home", 0, 0, 1, NULL);
	SceUID wd = sceKernelCreateThread("bitsy home wd", home_watchdog, 0x12, 0x2000, PSP_THREAD_ATTR_USER, NULL);
	if (wd >= 0) sceKernelStartThread(wd, 0, NULL);
	SceUID th = sceKernelCreateThread("bitsy callbacks", callback_thread, 0x11, 0x1000, PSP_THREAD_ATTR_USER, NULL);
	if (th >= 0) sceKernelStartThread(th, 0, NULL);

	if (argc > 0 && argv[0]) {
		snprintf(own_dir, sizeof own_dir, "%s", argv[0]);
		char* s = strrchr(own_dir, '/');
		if (s) *s = 0;
	}
	// game folder: argv[1] (launcher) or the EBOOT's own folder (standalone)
	char dir[256];
	snprintf(dir, sizeof dir, "%s", own_dir);
	if (argc > 1 && argv[1] && argv[1][0]) {
		if (strchr(argv[1], ':') || argv[1][0] == '/') snprintf(dir, sizeof dir, "%s", argv[1]);
		else snprintf(dir, sizeof dir, "%s/%s", own_dir, argv[1]);
		size_t n = strlen(dir);
		while (n > 1 && dir[n - 1] == '/' && dir[n - 2] != ':') dir[--n] = 0;
		if (argc > 2 && argv[2] && argv[2][0] && strcmp(argv[2], "none")) snprintf(return_path, sizeof return_path, "%s", argv[2]);
	}
	const int shared = strcmp(dir, own_dir) != 0;
	snprintf(log_path, sizeof log_path, "%s/bitsy.log", dir);
	FILE* lf = fopen(log_path, "w");
	if (lf) {
		fprintf(lf, "bitsy-psp: argv0=%s game=%s return=%s\n", argc > 0 ? argv[0] : "", dir, return_path[0] ? return_path : "none");
		fclose(lf);
	}

	{	// lastrun.log in the game folder
		char lp[320];
		snprintf(lp, sizeof lp, "%s/lastrun.log", dir);
		const char* gname = strrchr(dir, '/');
		lr_start(lp, "bitsy", BITSY_PSP_VERSION, gname ? gname + 1 : dir, dir, return_path);
		unsigned fr = (unsigned)sceKernelTotalFreeMemSize() / 1024;
		lr_printf("mem", "free_kb=%u max_kb=%u total_kb=%u heap_kb=%u", fr, (unsigned)sceKernelMaxFreeMemSize() / 1024,
		          lr_heap_kb_value() + fr, lr_heap_kb_value());
		lr_milestone("booted");
	}
	char path[320];
	snprintf(path, sizeof path, "%s/game.bitsy", dir);
	char* game = slurp(path);
	if (!game) fatal(shared ? "game.bitsy not found in the game folder" : "game.bitsy not found next to EBOOT.PBP");
	snprintf(path, sizeof path, "%s/font.txt", dir);
	char* font = slurp(path);
	if (!font && shared) {
		// the player's bundled font (the PC app ships Bitsy's ascii_small as fonts/ascii_small.txt)
		snprintf(path, sizeof path, "%s/fonts/ascii_small.txt", own_dir);
		font = slurp(path);
		if (!font) { snprintf(path, sizeof path, "%s/font.txt", own_dir); font = slurp(path); }
	}
	if (!font) fatal(shared ? "font.txt not found in the game folder or next to the player" : "font.txt not found next to EBOOT.PBP");
	if (bitsy_load(game, font) < 0) fatal(bitsy_error());
	lr_milestone("game_loaded");

	int hold_delay = -1, hold_repeat = 150, music_vol = 70, sound_vol = 100;
	snprintf(path, sizeof path, "%s/psp.ini", dir);
	FILE* ini = fopen(path, "r");
	if (!ini && shared) { snprintf(path, sizeof path, "%s/psp.ini", own_dir); ini = fopen(path, "r"); }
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
	lf = fopen(log_path, "a");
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
	unsigned frames = 0, worst_us = 0, under0 = 0;
	SceUInt64 lr_t = t_prev, f_prev = t_prev;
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
		if (++frames == 1) lr_milestone("first_frame");
		if ((unsigned)(now - f_prev) > worst_us) worst_us = (unsigned)(now - f_prev);
		f_prev = now;
		if (now - log_t >= 30000000ULL) {
			log_t = now; char w[32]; snprintf(w, sizeof w, "t=%us", (unsigned)(now / 1000000)); log_stats(w);
			char st[128];
			unsigned dt = (unsigned)(now - lr_t), f10 = (unsigned)((SceUInt64)frames * 10000000ULL / dt);
			snprintf(st, sizeof st, "fps=%u.%u worst_ms=%u underruns=%u free_kb=%u", f10 / 10, f10 % 10, worst_us / 1000,
			         psp_audio_stats.underruns - under0, (unsigned)sceKernelTotalFreeMemSize() / 1024);
			lr_stats(st);
			lr_t = now; frames = 1; worst_us = 0; under0 = psp_audio_stats.underruns;
		}
	}
	psp_audio_stop(); // audio threads end before the chain-load
	log_stats("exit");
	sceGuTerm();
	gu_ready = 0;
	leave(home_requested ? "home" : "quit");   // HOME -> Yes or L + R + Start
}
