// chaintest: a tiny stand-in for the PSPURP launcher, to test the launch protocol
// ("run this game, then return", pspurp-launcher/DESIGN.md section 2) in PPSSPP or on a PSP.
// Reads chain.txt next to its EBOOT:
//     eboot=ms0:/PSP/GAME/PSPURP/players/bitsy/EBOOT.PBP     EBOOT to start
//     argv0=...                                              optional, default = eboot
//     arg=ms0:/PSP/GAME/PSPURP/games/in-the-pines             argv[1..], repeatable
//     auto=1                                                 optional: launch at once on a fresh start
// and, like the launcher, appends its own EBOOT path as the last argument (the return path).
// X launches, O / HOME quits to the XMB. When the player chain-loads it back, the screen says
// RETURNED (chaintest.pending marker written before launching). Everything goes to chaintest.log.
#include <pspkernel.h>
#include <pspdisplay.h>
#include <pspctrl.h>
#include <psppower.h>
#include <pspdebug.h>
#include <pspsdk.h>
#include <stdio.h>
#include <string.h>
#include "../../psp/psp_exec.h"

PSP_MODULE_INFO("PSPURPChainTest", 0, 1, 0);
PSP_MAIN_THREAD_ATTR(THREAD_ATTR_USER | THREAD_ATTR_VFPU);
PSP_HEAP_SIZE_KB(1024);

static volatile int exit_requested;
static char dir[256] = "ms0:/PSP/GAME/PSPURP", logp[320];

static int exit_callback(int a, int b, void* c) {
	exit_requested = 1;
	for (int i = 0; i < 30; i++) sceKernelDelayThread(100000);
	sceKernelExitGame();
	return 0;
}
static int callback_thread(SceSize args, void* argp) {
	int cbid = sceKernelCreateCallback("chaintest exit", exit_callback, NULL);
	sceKernelRegisterExitCallback(cbid);
	sceKernelSleepThreadCB();
	return 0;
}

static void say(const char* fmt, const char* a, const char* b) {
	pspDebugScreenPrintf(fmt, a, b);
	FILE* f = fopen(logp, "a");
	if (f) { fprintf(f, fmt, a, b); fclose(f); }
}

static void trim(char* s) {
	char* e = s + strlen(s);
	while (e > s && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' ')) *--e = 0;
}

int main(int argc, char* argv[]) {
	scePowerSetClockFrequency(333, 333, 166);
	pspSdkDisableFPUExceptions();
	SceUID th = sceKernelCreateThread("chaintest cb", callback_thread, 0x11, 0x1000, PSP_THREAD_ATTR_USER, NULL);
	if (th >= 0) sceKernelStartThread(th, 0, NULL);
	const char* self = argc > 0 && argv[0] ? argv[0] : "ms0:/PSP/GAME/PSPURP/EBOOT.PBP";
	snprintf(dir, sizeof dir, "%s", self);
	char* sl = strrchr(dir, '/');
	if (sl) *sl = 0;
	snprintf(logp, sizeof logp, "%s/chaintest.log", dir);
	char path[320];

	int run = 0;
	snprintf(path, sizeof path, "%s/chaintest.count", dir);
	FILE* f = fopen(path, "r");
	if (f) { if (fscanf(f, "%d", &run) != 1) run = 0; fclose(f); }
	run++;
	if ((f = fopen(path, "w"))) { fprintf(f, "%d\n", run); fclose(f); }

	pspDebugScreenInit();
	char num[16];
	snprintf(num, sizeof num, "%d", run);
	say("PSPURP chaintest - start #%s%s\n", num, "");
	for (int i = 0; i < argc; i++) {
		char k[16];
		snprintf(k, sizeof k, "%d", i);
		say("  argv[%s] = %s\n", k, argv[i] ? argv[i] : "(null)");
	}
	char pending[320] = "";
	snprintf(path, sizeof path, "%s/chaintest.pending", dir);
	if ((f = fopen(path, "r"))) {
		if (fgets(pending, sizeof pending, f)) trim(pending);
		fclose(f);
		sceIoRemove(path);
		say("\n*** RETURNED from %s ***\n%s", pending, "");
	} else say("\nfresh start (no chaintest.pending)\n%s%s", "", "");

	// chain.txt
	static char lines[16][320];
	const char* args[16];
	int nargs = 1, autolaunch = 0;
	char eboot[320] = "", argv0[320] = "";
	snprintf(path, sizeof path, "%s/chain.txt", dir);
	if ((f = fopen(path, "r"))) {
		char line[320];
		while (fgets(line, sizeof line, f)) {
			trim(line);
			char* eq = strchr(line, '=');
			if (!eq || line[0] == '#') continue;
			*eq = 0;
			const char* v = eq + 1;
			if (!strcmp(line, "eboot")) snprintf(eboot, sizeof eboot, "%s", v);
			else if (!strcmp(line, "argv0")) snprintf(argv0, sizeof argv0, "%s", v);
			else if (!strcmp(line, "auto")) autolaunch = v[0] == '1';
			else if (!strcmp(line, "arg") && nargs < 15) { snprintf(lines[nargs], 320, "%s", v); args[nargs] = lines[nargs]; nargs++; }
		}
		fclose(f);
	}
	if (!eboot[0]) {
		say("\nno chain.txt (eboot=...) next to this EBOOT: nothing to launch.\nO / HOME = quit.\n%s%s", "", "");
	} else {
		args[0] = argv0[0] ? argv0 : eboot;
		args[nargs++] = self; // the return path, as the launcher does
		say("\nX = launch %s\n", eboot, "");
		for (int i = 0; i < nargs; i++) {
			char k[16];
			snprintf(k, sizeof k, "%d", i);
			say("    target argv[%s] = %s\n", k, args[i]);
		}
		say("O / HOME = quit to the XMB%s%s\n", autolaunch && !pending[0] ? "  (auto=1: launching now)" : "", "");
	}

	SceCtrlData pad;
	unsigned prev = ~0u;
	int go = eboot[0] && autolaunch && !pending[0];
	while (!exit_requested) {
		sceCtrlPeekBufferPositive(&pad, 1);
		unsigned pressed = pad.Buttons & ~prev;
		prev = pad.Buttons;
		if (pressed & PSP_CTRL_CIRCLE) break;
		if (eboot[0] && ((pressed & PSP_CTRL_CROSS) || go)) {
			go = 0;
			snprintf(path, sizeof path, "%s/chaintest.pending", dir);
			if ((f = fopen(path, "w"))) { fprintf(f, "%s\n", eboot); fclose(f); }
			say("launching %s ...\n", eboot, "");
			char err[256];
			psp_exec_eboot(eboot, nargs, args, dir, err, sizeof err);
			sceIoRemove(path);
			say("FAILED: %s\n", err, "");
		}
		sceDisplayWaitVblankStart();
	}
	say("quit%s%s\n", "", "");
	sceKernelExitGame();
	return 0;
}
