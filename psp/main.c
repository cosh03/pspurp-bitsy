// Native PSP front end for the Bitsy core: sceGu blit of the 256x256 buffer (1:1, centred on
// 480x272), vblank pacing, d-pad/analog input, 333 MHz, HOME exits cleanly.
// Start modes (PSPURP launch protocol, pspurp-launcher/DESIGN.md section 2):
//   - standalone: no arguments, the game files sit next to the EBOOT; quitting goes to the XMB
//   - argv[1] = game folder, argv[2] = EBOOT to start on quit ("none"/missing = XMB); the shared
//     player lives at ms0:/PSP/GAME/PSPURP/players/bitsy/EBOOT.PBP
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
#include "pspurp_flip.h"
#include "pspurp_controls.h"

PSP_MODULE_INFO("BitsyPSP", 0, 1, 0);
PSP_MAIN_THREAD_ATTR(THREAD_ATTR_USER | THREAD_ATTR_VFPU);
PSP_HEAP_SIZE_KB(-1024);
PSP_HEAP_THRESHOLD_SIZE_KB(3072);   /* this PSPSDK ignores a negative heap size: the heap is the largest free block minus
                                     * this threshold (default 512 KB). 3 MB stay outside it: thread stacks, audio and the
                                     * PSPURP HOME menu's 272 KB overlay (without it HOME fell through to the XMB dialog) */

#define SCR_W 480
#define SCR_H 272
#define BUF_W 512

static volatile int exit_requested;
static char own_dir[256] = "ms0:/PSP/GAME/InThePines";
static char return_path[256];
static char log_path[320];
/* bitsy.log: one writer at a time (the PSP FAT driver corrupts the card with two handles on one file, HW 2026-12-04);
 * log_open() returns NULL when the log is busy for 1 s (the line is dropped) and log_close() releases the lock. */
static FILE* log_open(const char* mode) {
	if (!log_path[0] || !lr_io_lock()) return NULL;
	FILE* f = fopen(log_path, mode);
	if (!f) lr_io_unlock();
	return f;
}
static void log_close(FILE* f) { fclose(f); lr_io_unlock(); }
static void log_stats(const char* when) {
	FILE* f = log_open("a");
	if (!f) return;
	PspAudioStats* s = &psp_audio_stats;
	fprintf(f, "%s: %s blocks=%u underruns=%u mp3_restarts=%u decoded=%u max_read=%uus max_decode=%uus reopens=%u out_errors=%u\n", when,
		psp_audio_status(), s->blocks, s->underruns, s->loops, s->decoded_frames, s->max_read_us, s->max_decode_us,
		s->reopens, s->out_errors);
	log_close(f);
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
// Sleep/resume: flags, plus lr_suspend (card-write safety, HW 2026-12-04: a card write across a suspend + wake lost
// the card's whole free space): it takes the card locks (3 s for a write in flight), syncs and keeps them while
// asleep, and gives them back 500 ms after resume. The audio threads park while psp_suspending is set and reopen
// the music after psp_resume_gen changes; the main loop logs both (bitsy.log + lastrun.log).
static volatile SceUInt64 suspend_at_us, resume_at_us;
static volatile unsigned suspends;
static int power_callback(int unknown, int flags, void* arg) {
	if (flags & (PSP_POWER_CB_SUSPENDING | PSP_POWER_CB_STANDBY)) {
		if (!psp_suspending) { suspend_at_us = sceKernelGetSystemTimeWide(); suspends++; }
		psp_suspending = 1;
		lr_suspend(1);
	} else if (flags & PSP_POWER_CB_RESUME_COMPLETE) {
		lr_suspend(0);
		resume_at_us = sceKernelGetSystemTimeWide();
		psp_suspending = 0;
		psp_resume_gen++;
	}
	return 0;
}
static int power_cb_slot = -99;
static int callback_thread(SceSize args, void* argp) {
	int cbid = sceKernelCreateCallback("bitsy exit", exit_callback, NULL);
	sceKernelRegisterExitCallback(cbid);
	int pcb = sceKernelCreateCallback("bitsy power", power_callback, NULL);
	power_cb_slot = scePowerRegisterCallback(-1, pcb); // -1: any free slot
	for (int slot = 0; power_cb_slot < 0 && slot < 16; slot++)
		if (scePowerRegisterCallback(slot, pcb) >= 0) power_cb_slot = slot;
	sceKernelSleepThreadCB();
	return 0;
}

static void log_line(const char* text) {
	FILE* f = log_open("a");
	if (f) { fprintf(f, "%s\n", text); log_close(f); }
}

#ifdef BITSY_SUSPEND_TEST
// Debug build only (make SUSPEND_TEST=1): L + R + Select runs the sleep path without sleeping: the power flags as the
// callback sets them, the music file handle closed under the decoder (as if lost in sleep), then "resume".
// L + R + Square only closes the music file handle (the read-error path).
static void fake_suspend(void) {
	log_line("debug: simulated suspend (L+R+Select)");
	suspend_at_us = sceKernelGetSystemTimeWide(); suspends++;
	psp_suspending = 1;
	sceKernelDelayThread(300000);  // the audio threads park
	psp_audio_test_drop_file();
	sceKernelDelayThread(1200000);
	resume_at_us = sceKernelGetSystemTimeWide();
	psp_suspending = 0;
	psp_resume_gen++;
}
#endif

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
// launcher gets argv[1] = "pspurp-return=<reason>") when there is one, else the XMB. Runs once; a second caller
// (HOME watchdog vs main thread) parks. reason: quit | error | home | oom
static void leave(const char* reason) {
	int intr = sceKernelCpuSuspendIntr();
	int already = leaving;
	leaving = 1;
	sceKernelCpuResumeIntr(intr);
	if (already) for (;;) sceKernelSleepThread();
	// HOME -> "Quit game? Yes" goes to the XMB like every PSP game (exit=home + leave=xmb, sceKernelExitGame), never to
	// the launcher: the system stays in its exiting state after a HOME quit, so a chain-loaded launcher would get the
	// leftover request and hang on "Please wait" at its own HOME.
	if (home_requested || !strcmp(reason, "home")) lr_home_exit_game();
	lr_exit(reason);
	psp_audio_stop();
	if (return_path[0]) {
		static char err[256], tag[48];
		snprintf(tag, sizeof tag, "pspurp-return=%s", reason);
		const char* av[2] = { return_path, tag };
		lr_leave(return_path);
		psp_exec_eboot(return_path, 2, av, own_dir, err, sizeof err);
		FILE* f = log_open("a");
		if (f) { fprintf(f, "return failed: %s\n", err); log_close(f); }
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
	{ FILE* f = log_open("a"); if (f) { fprintf(f, "error: %s\n", msg); log_close(f); } }
	if (gu_ready) sceGuSync(0, 0);
	pspDebugScreenInitEx((void*)0x44000000, PSP_DISPLAY_PIXEL_FORMAT_8888, 1);
	pspDebugScreenSetBackColor(0xFF1E1212);   /* PSPURP theme bg #12121E (pspurp-theme/theme.json) */
	pspDebugScreenSetTextColor(0xFFF2ECEC);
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

// three 512x272 RGBA8888 screen buffers in VRAM (0x000000-0x198000), flips latched at vblank (pspurp_flip.c)
#define FB_BYTES (BUF_W * SCR_H * 4)
static PspurpFlip flip;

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
	void* bufs[3] = { (void*)0x04000000, (void*)(0x04000000 + FB_BYTES), (void*)(0x04000000 + 2 * FB_BYTES) };
	pspurp_flip_init(&flip, 3, bufs, BUF_W, PSP_DISPLAY_PIXEL_FORMAT_8888);   // shows the cleared buffer 0
	gu_ready = 1;
}

struct Vertex { unsigned short u, v; short x, y, z; };

static void draw(void) {
	uint32_t* fb = bitsy_fb();
	sceKernelDcacheWritebackRange(fb, BITSY_FB_W * BITSY_FB_H * 4);
	void* buf = pspurp_flip_next_draw(&flip);   // neither on screen nor latched: never waits
	sceGuStart(GU_DIRECT, gu_list);
	sceGuDrawBufferList(GU_PSM_8888, pspurp_flip_vram_off(buf), BUF_W);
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
	pspurp_flip_present(&flip, buf);   // shown at the next vblank (no tearing)
	pspurp_flip_pace(&flip);           // the frame clock: one frame per vblank, a slow frame never waits
}

// Per-game controls.cfg (PSPURP, pspurp-launcher docs/CONTROLS.md): ctl_btn[i] = PSP buttons that press Bitsy button
// i (up down left right a start), built at start and again when the HOME menu signals a change (stage 3, live).
// No file: the built-in layout below.
static int ctl_active = 0, ctl_stick = 1;
static unsigned ctl_btn[6];
static const unsigned ctl_bits[6] = { BTN_UP, BTN_DOWN, BTN_LEFT, BTN_RIGHT, BTN_A, BTN_START };
static char ctl_dir[256];
// after a live reload: the Bitsy buttons still held under the new map read as released until let go (no stuck or
// phantom press across the swap); ctl_block_next = take the snapshot at the next read
static unsigned ctl_block = 0;
static int ctl_block_next = 0;

static void load_controls(const char* dir, int reload) {
	static pspurp_controls c;
	static const char* const names[6] = { "up", "down", "left", "right", "a", "start" };
	ctl_active = 0;
	ctl_stick = 1;
	memset(ctl_btn, 0, sizeof ctl_btn);
	int have = pspurp_controls_load(&c, dir, "bitsy");
	if (have) {
		ctl_active = 1;
		for (int i = 0; i < PCTL_N; i++) {
			const char* v = c.act[i];
			pspurp_action a;
			while (pspurp_action_next(&v, &a))
				if (!strcmp(a.kind, "bitsy"))
					for (int k = 0; k < 6; k++) if (pctl_strieq(a.arg, names[k])) ctl_btn[k] |= pspurp_ctl_masks[i];
		}
		ctl_stick = !pctl_strieq(c.stick, "off") && !pctl_strieq(c.stick, "none");
		lr_printf("controls", "preset=%s stick=%s up=%x down=%x left=%x right=%x a=%x start=%x", c.preset,
		          ctl_stick ? "dpad" : "off", ctl_btn[0], ctl_btn[1], ctl_btn[2], ctl_btn[3], ctl_btn[4], ctl_btn[5]);
	}
	if (reload) {
		char line[128];
		snprintf(line, sizeof line, "controls: reloaded (preset %s)", have ? c.preset : "built-in");
		log_line(line);
		lr_line("note", line);
		ctl_block_next = 1;
	} else {
		snprintf(ctl_dir, sizeof ctl_dir, "%s", dir);
		pspurp_controls_watch(dir);
	}
}

static unsigned read_input_mapped(const SceCtrlData* pad) {
	unsigned p = pad->Buttons, b = 0;
	const unsigned quit = PSP_CTRL_LTRIGGER | PSP_CTRL_RTRIGGER | PSP_CTRL_START;
	if ((p & quit) == quit) { exit_requested = 1; p &= ~quit; }   // reserved: L + R + Start quits
	if (ctl_stick) {   // stick = d-pad (dominant axis, 40% dead zone)
		int dx = (int)pad->Lx - 128, dy = (int)pad->Ly - 128;
		if (abs(dx) > 52 || abs(dy) > 52) {
			if (abs(dx) > abs(dy)) p |= dx < 0 ? PSP_CTRL_LEFT : PSP_CTRL_RIGHT;
			else p |= dy < 0 ? PSP_CTRL_UP : PSP_CTRL_DOWN;
		}
	}
	for (int k = 0; k < 6; k++) if (p & ctl_btn[k]) b |= ctl_bits[k];
	return b;
}

static unsigned read_input_raw(void) {
	SceCtrlData pad;
	sceCtrlPeekBufferPositive(&pad, 1);
	if (ctl_active) return read_input_mapped(&pad);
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

static unsigned read_input(void) {
	if (pspurp_controls_changed()) load_controls(ctl_dir, 1);   // the HOME menu saved new controls (stage 3)
	unsigned b = read_input_raw();
	if (ctl_block_next) { ctl_block_next = 0; ctl_block = b; }
	if (ctl_block) { ctl_block &= b; b &= ~ctl_block; }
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
	FILE* lf = log_open("w");
	if (lf) {
		fprintf(lf, "bitsy-psp: argv0=%s game=%s return=%s\n", argc > 0 ? argv[0] : "", dir, return_path[0] ? return_path : "none");
		log_close(lf);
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
	load_controls(dir, 0);
	char path[320];
	snprintf(path, sizeof path, "%s/game.bitsy", dir);
	char* game = slurp(path);
	if (!game) fatal(shared ? "game.bitsy not found in the game folder" : "game.bitsy not found next to EBOOT.PBP");
	char fname[64];
	int own_font = bitsy_font_name(game, fname, sizeof fname); // DEFAULT_FONT (FONT block in the data: used as is)
	snprintf(path, sizeof path, "%s/font.txt", dir);
	char* font = slurp(path);
	if (!font && shared) {
		// the player's bundled fonts (the PC app ships Bitsy's fonts as fonts/<name>.txt)
		snprintf(path, sizeof path, "%s/fonts/%s.txt", own_dir, fname);
		font = slurp(path);
		if (!font) { snprintf(path, sizeof path, "%s/fonts/ascii_small.txt", own_dir); font = slurp(path); }
		if (!font) { snprintf(path, sizeof path, "%s/font.txt", own_dir); font = slurp(path); }
	}
	if (!font && !own_font) fatal(shared ? "font.txt not found in the game folder or next to the player" : "font.txt not found next to EBOOT.PBP");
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
	lf = log_open("a");
	if (lf) {
		fprintf(lf, "bitsy-psp: %s, hold %d/%d ms, music %d%%, sound %d%%\n", psp_audio_status(), hold_delay, hold_repeat, music_vol, sound_vol);
		log_close(lf);
	}

	sceCtrlSetSamplingCycle(0);
	sceCtrlSetSamplingMode(PSP_CTRL_MODE_ANALOG);
	gu_init();

	{
		char pl[64];
		snprintf(pl, sizeof pl, "power callback: slot %d", power_cb_slot);
		log_line(pl);
	}
	unsigned prev = 0, seen_gen = psp_resume_gen, seen_suspends = 0;
	SceUInt64 log_t = sceKernelGetSystemTimeWide();
	SceUInt64 t_prev = sceKernelGetSystemTimeWide();
	unsigned frames = 0, worst_us = 0, under0 = 0;
	SceUInt64 lr_t = t_prev, f_prev = t_prev;
	while (!exit_requested) {
		lr_mem_low();   // memory floor poll (card-write safety: below 1 MB free no log write reaches the card)
		if (seen_suspends != suspends || seen_gen != psp_resume_gen) {
			char sl[160];
			if (seen_suspends != suspends) {
				seen_suspends = suspends;
				snprintf(sl, sizeof sl, "suspend: t=%us", (unsigned)(suspend_at_us / 1000000));
				log_line(sl);
				lr_line("note", "suspend");
			}
			if (seen_gen != psp_resume_gen && !psp_suspending) {
				seen_gen = psp_resume_gen;
				snprintf(sl, sizeof sl, "resume: t=%us, asleep %u ms", (unsigned)(resume_at_us / 1000000),
				         (unsigned)((resume_at_us - suspend_at_us) / 1000));
				log_line(sl);
				lr_line("note", "resume");
				// the frame clock: no catch-up for the time asleep
				t_prev = sceKernelGetSystemTimeWide();
				f_prev = t_prev;
			}
		}
		unsigned held = read_input();
#ifdef BITSY_SUSPEND_TEST
		{
			SceCtrlData tp;
			static int combo_was;
			sceCtrlPeekBufferPositive(&tp, 1);
			const unsigned c = PSP_CTRL_LTRIGGER | PSP_CTRL_RTRIGGER | PSP_CTRL_SELECT;
			int combo = (tp.Buttons & c) == c;
			if (combo && !combo_was) fake_suspend();
			combo_was = combo;
			// L + R + Square: only lose the music file handle (read-error path, no resume)
			static int drop_was;
			const unsigned d = PSP_CTRL_LTRIGGER | PSP_CTRL_RTRIGGER | PSP_CTRL_SQUARE;
			int drop = (tp.Buttons & d) == d;
			if (drop && !drop_was) { log_line("debug: music file handle dropped (L+R+Square)"); psp_audio_test_drop_file(); }
			drop_was = drop;
		}
#endif
		unsigned pressed = held & ~prev;
		prev = held;
		SceUInt64 now = sceKernelGetSystemTimeWide();
		int dt = (int)((now - t_prev) / 1000);
		if (dt < 1) dt = 1;
		t_prev += (SceUInt64)dt * 1000;
		bitsy_update(dt, held, pressed);
		draw();
		if (++frames == 1) { lr_milestone("first_frame"); lr_printf("mem", "after_init free_kb=%u max_kb=%u (the HOME menu overlay needs a 272 KB block)", (unsigned)sceKernelTotalFreeMemSize() / 1024, (unsigned)sceKernelMaxFreeMemSize() / 1024); }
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
