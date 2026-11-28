// Headless test harness: runs the core with scripted input at 60 fps and writes PPM screenshots.
// Usage: bitsy-host <game.bitsy> <font.txt> <outdir> step...
//   w:MS          wait (no input)
//   h:DIR:MS      hold up/down/left/right for MS
//   a / start     press Cross / Start (one frame) then 2 frames released
//   s:NAME        screenshot NAME.ppm
//   until:dlg|nodlg|ending|room=ID   run (max 60 s) until the condition holds
#include "../src/bitsy.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char* slurp(const char* p) {
	FILE* f = fopen(p, "rb");
	if (!f) { perror(p); exit(1); }
	fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
	char* b = malloc(n + 1); fread(b, 1, n, f); b[n] = 0; fclose(f);
	return b;
}
static const char* outdir;
static void shot(const char* name) {
	char p[512]; snprintf(p, sizeof p, "%s/%s.ppm", outdir, name);
	FILE* f = fopen(p, "wb");
	fprintf(f, "P6\n256 256\n255\n");
	uint32_t* fb = bitsy_fb();
	for (int i = 0; i < 256 * 256; i++) { unsigned c = fb[i]; fputc(c & 255, f); fputc((c >> 8) & 255, f); fputc((c >> 16) & 255, f); }
	fclose(f);
}
static void frame(unsigned held, unsigned pressed) { bitsy_update(16, held, pressed); }
static unsigned dirbit(const char* d) {
	return !strcmp(d, "up") ? BTN_UP : !strcmp(d, "down") ? BTN_DOWN : !strcmp(d, "left") ? BTN_LEFT : BTN_RIGHT;
}
static void status(const char* step) {
	int x, y; bitsy_player_pos(&x, &y);
	printf("%-16s room=%s pos=%d,%d dlg=%d end=%d\n", step, bitsy_cur_room(), x, y, bitsy_dialog_active(), bitsy_is_ending());
}

static FILE* emu; // emulator step list (tools/play.sh syntax), when BITSY_EMU_STEPS is set
static void emu_step(const char* s) { if (emu) fprintf(emu, "%s ", s); }
static void skip_dialogs(void) {
	int n = 0;
	for (; n < 400 && bitsy_dialog_active(); n++) { frame(BTN_A, BTN_A); frame(0, 0); frame(0, 0); }
	for (int k = 0; k < n + 2; k++) emu_step("key:z:100");
}
// walk to x,y by BFS (avoiding exits/endings except the target); with "talk" stop next to it and bump
static void go(int tx, int ty, int talk) {
	int px, py; bitsy_player_pos(&px, &py);
	int prev[256]; for (int i = 0; i < 256; i++) prev[i] = -2;
	int q[256], qh = 0, qt = 0;
	q[qt++] = py * 16 + px; prev[py * 16 + px] = -1;
	while (qh < qt) {
		int c = q[qh++], cx = c % 16, cy = c / 16;
		if (cx == tx && cy == ty) break;
		static const int d[4][2] = { { 0, -1 }, { 0, 1 }, { -1, 0 }, { 1, 0 } };
		for (int k = 0; k < 4; k++) {
			int nx = cx + d[k][0], ny = cy + d[k][1];
			if (nx < 0 || ny < 0 || nx > 15 || ny > 15 || prev[ny * 16 + nx] != -2) continue;
			int f = bitsy_tile_info(nx, ny);
			int target = nx == tx && ny == ty;
			if (!target && (f & (1 | 2 | 4 | 8))) continue;
			if (target && (f & 1) && !(f & 2)) continue;
			prev[ny * 16 + nx] = c; q[qt++] = ny * 16 + nx;
		}
	}
	if (prev[ty * 16 + tx] == -2) { printf("  no path to %d,%d\n", tx, ty); return; }
	int path[256], n = 0;
	for (int c = ty * 16 + tx; c != -1; c = prev[c]) path[n++] = c;
	for (int i = n - 2; i >= 0; i--) {
		int cx, cy; bitsy_player_pos(&cx, &cy);
		int nx = path[i] % 16, ny = path[i] / 16;
		unsigned dir = nx < cx ? BTN_LEFT : nx > cx ? BTN_RIGHT : ny < cy ? BTN_UP : BTN_DOWN;
		frame(dir, dir); for (int t = 0; t < 6; t++) frame(0, 0);
		emu_step(dir == BTN_LEFT ? "key:Left:120" : dir == BTN_RIGHT ? "key:Right:120" : dir == BTN_UP ? "key:Up:120" : "key:Down:120");
		if (bitsy_dialog_active()) { printf("  dialog at %d,%d\n", nx, ny); if (i > 0 || !talk) skip_dialogs(); }
	}
	(void)talk;
}

int main(int argc, char** argv) {
	if (argc < 4) return 1;
	if (bitsy_load(slurp(argv[1]), slurp(argv[2])) < 0) { printf("load error: %s\n", bitsy_error()); return 1; }
	outdir = argv[3];
	setvbuf(stdout, NULL, _IONBF, 0);
	if (getenv("BITSY_EMU_STEPS")) emu = fopen(getenv("BITSY_EMU_STEPS"), "w");
	for (int i = 4; i < argc; i++) {
		char s[256]; snprintf(s, sizeof s, "%s", argv[i]);
		char* a = strtok(s, ":"); char* b = strtok(NULL, ":"); char* c = strtok(NULL, ":");
		if (!strcmp(a, "w")) {
			for (int t = 0; t < atoi(b); t += 16) frame(0, 0);
			char t[64]; snprintf(t, sizeof t, "wait:%.2f", atoi(b) / 1000.0); emu_step(t);
		}
		else if (!strcmp(a, "h")) { unsigned d = dirbit(b); frame(d, d); for (int t = 16; t < atoi(c); t += 16) frame(d, 0); frame(0, 0); }
		else if (!strcmp(a, "a")) { frame(BTN_A, BTN_A); frame(0, 0); frame(0, 0); emu_step("key:z:120"); }
		else if (!strcmp(a, "start")) { frame(BTN_START, BTN_START); frame(0, 0); }
		else if (!strcmp(a, "s")) { shot(b); char t[300]; snprintf(t, sizeof t, "shot:%s", b); emu_step(t); }
		else if (!strcmp(a, "e")) emu_step(argv[i] + 2); // raw emulator step (e:wait:2)
		else if (!strcmp(a, "go")) { int x, y; sscanf(b, "%d,%d", &x, &y); go(x, y, c != NULL); }
		else if (!strcmp(a, "skip")) skip_dialogs();
		else if (!strcmp(a, "until")) {
			for (int t = 0; t < 60000; t += 16) {
				int ok = !strcmp(b, "dlg") ? bitsy_dialog_active() : !strcmp(b, "nodlg") ? !bitsy_dialog_active()
					: !strcmp(b, "ending") ? bitsy_is_ending() : !strncmp(b, "room=", 5) ? !strcmp(bitsy_cur_room(), b + 5) : 1;
				if (ok) break;
				frame(0, 0);
			}
		}
		status(argv[i]);
	}
	if (emu) fclose(emu);
	return 0;
}
