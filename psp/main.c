// Native PSP front end for the Bitsy core: sceGu blit of the 256x256 buffer (1:1, centred on
// 480x272), vblank pacing, d-pad/analog input, 333 MHz, HOME exits cleanly.
// The game (game.bitsy) and font (font.txt) are read from the EBOOT's folder.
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

PSP_MODULE_INFO("BitsyPSP", 0, 1, 0);
PSP_MAIN_THREAD_ATTR(THREAD_ATTR_USER | THREAD_ATTR_VFPU);
PSP_HEAP_SIZE_KB(-1024);

#define SCR_W 480
#define SCR_H 272
#define BUF_W 512

static volatile int exit_requested;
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

	sceCtrlSetSamplingCycle(0);
	sceCtrlSetSamplingMode(PSP_CTRL_MODE_ANALOG);
	gu_init();

	unsigned prev = 0;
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
	}
	sceGuTerm();
	sceKernelExitGame();
	return 0;
}
