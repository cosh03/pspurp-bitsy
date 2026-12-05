// Bitsy player core (platform independent). Two behaviour sets:
//  - 6.x (VER_MAJ < 7): Bitsy 6.1 engine (bitsy.js / script.js / dialog.js of the 6.1 export).
//  - 7.x/8.x: Bitsy 8.7 engine: new dialog parser (line rules, indented conditionals and lists),
//    {pg} page breaks, {exit} {end} {pal} {ava} {tune} {blip}, closing effect tags, {clr n},
//    exit dialogs + transition effects, room tunes/avatars, item/sprite blips, tune + blip synth.
// Script evaluation is eager (the whole script runs when the dialog starts); everything that
// Bitsy 8 does lazily while the dialog is shown (exit, end, palette/avatar/tune/blip changes) is
// queued as a control entry in the dialog buffer and runs when the reader reaches it.
// Also: drawings in text ({drwt}/{drws}/{drwi}, 6.x {printTile}/{printSprite}/{printItem}),
// {property locked} on exit and ending dialogs, FONT / DEFAULT_FONT (custom fonts in the game data),
// TEXT_DIRECTION RTL (+ Bitsy's Arabic shaping), the LOREZ text mode flag (! TXT_MODE 1).
// Not ported: 6.x sprite walkingPath (the engine never fills it; dead click-to-walk leftover).
#include "bitsy.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <ctype.h>

// ---------------------------------------------------------------------------------------------
// arena: everything that belongs to the loaded world (reset on restart)
static char* arena;
static size_t arena_size = 4 << 20, arena_used;

static void* aalloc(size_t n) {
	n = (n + 7) & ~(size_t)7;
	if (arena_used + n > arena_size) return NULL;
	void* p = arena + arena_used;
	arena_used += n;
	memset(p, 0, n);
	return p;
}
static char* astrndup(const char* s, int n) {
	if (n < 0) n = 0;
	char* r = aalloc(n + 1);
	if (!r) return NULL;
	memcpy(r, s, n);
	r[n] = 0;
	return r;
}
static char* astrdup(const char* s) { return astrndup(s, strlen(s)); }

static char err_msg[256];
const char* bitsy_error(void) { return err_msg; }

// ---------------------------------------------------------------------------------------------
// world
typedef struct { uint8_t rows[8]; } Frame;
typedef struct {
	char* id;
	Frame* frames; int nframes;
	int col;
	int bgc;       // background colour index; -16 = transparent ("*")
	int wall;      // -1 = not set (room WAL list), 0/1
	char* dlg;     // dialog id (NULL = default)
	char* blip;
	char* name;
} Drawing;

typedef struct { int r, g, b; } Rgb;
#define MAXCOL 16
typedef struct { char* id; char* name; Rgb c[MAXCOL]; int n; } Palette;

typedef struct { int item; int x, y; } ItemPlace;
typedef enum { V_NULL, V_NUM, V_BOOL, V_STR } VType;
typedef struct { VType t; double n; const char* s; } Value;
// property.locked lives on the exit / ending (Bitsy: state.exits / state.endings, reset by initRoom)
typedef struct { int x, y; char* dest; int destRoom; int dx, dy; char* fx; char* dlg; Value locked; } Exit;
typedef struct { char* id; int x, y; Value locked; } EndPlace;

typedef struct {
	char* id; char* name;
	int16_t tiles[16][16]; // tile index, -1 = empty ("0")
	char* tileIds[16][16];
	char** walls; int nwalls;
	ItemPlace* items; int nitems, capitems;
	Exit* exits; int nexits;
	EndPlace* ends; int nends;
	char* pal; char* tune; char* ava;
	int palIdx;
} Room;

typedef struct {
	Drawing d;
	char* name;
	int room, x, y;
	int* inv; // count per item index
} Sprite;

typedef struct { char* id; char* name; char* text; struct Node* compiled; } Script;
typedef struct { char* id; char* value; } VarDef;

// sound data
typedef struct { int beats, note, octave, blip; } Pitch; // blip = index or -1
typedef struct {
	char* id; char* name;
	Pitch mel[16][16], har[16][16]; int nbars;
	int hasKey; int keyNotes[7]; int keyScale[7]; int nscale;
	int tempo, instA, instB, arp;
} Tune;
typedef struct {
	char* id; char* name;
	Pitch a, b, c;
	int attack, decay, sustain, length, release;
	int beatTime, beatDelay, instrument, doRepeat;
} Blip;

#define MAXN 1024
static Palette pals[64]; static int npals;
static Room rooms[256]; static int nrooms;
static Drawing tiles[MAXN]; static int ntiles;
static Drawing items[MAXN]; static int nitems;
static Sprite sprites[MAXN]; static int nsprites;
static Script dialogs[MAXN]; static int ndialogs;
static Script endings[256]; static int nendings; // 6.x END blocks
static VarDef vardefs[256]; static int nvardefs;
static Tune* tunes; static int ntunes;
static Blip blips[64]; static int nblips;
static char* title;
static int room_format, ver_maj = -1, ver_min = -1, dlg_compat;
static float ver_comment = -1;
static int v8;                 // 7.x+ behaviour
static int text_rtl;           // TEXT_DIRECTION RTL
static int txt_lorez;          // ! TXT_MODE 1: text at 1x (8.x)
static int player_idx = -1;
static int cur_room = -1;
static int ava_idx = -1;       // avatar drawing override (sprite index), -1 = player

static int find_id(const char* id, int n, size_t stride, const void* base) {
	if (!id) return -1;
	for (int i = 0; i < n; i++) {
		const char* s = *(char* const*)((const char*)base + i * stride);
		if (s && !strcmp(s, id)) return i;
	}
	return -1;
}
#define FIND(arr, n, id) find_id(id, n, sizeof(arr[0]), arr)
static int find_tile(const char* id) { return FIND(tiles, ntiles, id); }
static int find_item(const char* id) { return FIND(items, nitems, id); }
static int find_room(const char* id) { return FIND(rooms, nrooms, id); }
static int find_pal(const char* id) { return FIND(pals, npals, id); }
static int find_dialog(const char* id) { return FIND(dialogs, ndialogs, id); }
static int find_ending(const char* id) { return FIND(endings, nendings, id); }
static int find_blip(const char* id) { return FIND(blips, nblips, id); }
static int find_tune(const char* id) { return tunes ? find_id(id, ntunes, sizeof(Tune), tunes) : -1; }
static int find_sprite(const char* id) {
	if (!id) return -1;
	for (int i = 0; i < nsprites; i++) if (!strcmp(sprites[i].d.id, id)) return i;
	return -1;
}
// by id, then by NAME (8.x scripts may use names)
static int find_room_or_name(const char* id) {
	int r = find_room(id);
	if (r < 0 && id) for (int i = 0; i < nrooms; i++) if (rooms[i].name && !strcmp(rooms[i].name, id)) return i;
	return r;
}
// ---------------------------------------------------------------------------------------------
// lines
static char** lines; static int nlines;

static void split_lines(const char* text) {
	int n = 1;
	for (const char* p = text; *p; p++) if (*p == '\n') n++;
	lines = aalloc(sizeof(char*) * (n + 1));
	nlines = 0;
	const char* s = text;
	for (;;) {
		const char* e = strchr(s, '\n');
		int len = e ? (int)(e - s) : (int)strlen(s);
		if (len > 0 && s[len - 1] == '\r') len--;
		lines[nlines++] = astrndup(s, len);
		if (!e) break;
		s = e + 1;
	}
}
static const char* L(int i) { return (i >= 0 && i < nlines) ? lines[i] : NULL; }
static int line_empty(int i) { return i >= nlines || lines[i][0] == 0; }

static int is_type(const char* line, const char* t) {
	size_t n = strlen(t);
	return !strncmp(line, t, n) && (line[n] == ' ' || line[n] == 0);
}
static char* get_arg(const char* line, int k) { // k-th space separated token
	const char* p = line;
	for (int i = 0; i < k; i++) {
		p = strchr(p, ' ');
		if (!p) return astrdup("");
		p++;
	}
	const char* e = strchr(p, ' ');
	return astrndup(p, e ? (int)(e - p) : (int)strlen(p));
}
static char* get_id(const char* line) { return get_arg(line, 1); }
static char* get_name(const char* line) { const char* s = strchr(line, ' '); return astrdup(s ? s + 1 : ""); }
static void parse_coord(const char* s, int* x, int* y) {
	*x = atoi(s);
	const char* c = strchr(s, ',');
	*y = c ? atoi(c + 1) : 0;
}

static int parse_drawing_core(int i, Drawing* d) {
	Frame fr[16];
	int nf = 0;
	for (;;) {
		Frame f;
		memset(&f, 0, sizeof f);
		for (int y = 0; y < 8; y++) {
			const char* l = L(i + y);
			uint8_t row = 0;
			for (int x = 0; x < 8 && l && l[x]; x++) if (l[x] == '1') row |= 0x80 >> x;
			f.rows[y] = row;
		}
		if (nf < 16) fr[nf++] = f;
		i += 8;
		if (L(i) && L(i)[0] == '>') { i++; continue; }
		break;
	}
	d->frames = aalloc(sizeof(Frame) * nf);
	memcpy(d->frames, fr, sizeof(Frame) * nf);
	d->nframes = nf;
	return i;
}

static int read_dialog_script(int i, char** out) {
	if (L(i) && !strcmp(L(i), "\"\"\"")) {
		size_t len = 0;
		int j = i + 1;
		while (j < nlines && strcmp(lines[j], "\"\"\"")) j++;
		for (int k = i; k <= j && k < nlines; k++) len += strlen(lines[k]) + 1;
		char* s = aalloc(len + 1);
		for (int k = i; k <= j && k < nlines; k++) {
			strcat(s, lines[k]);
			if (k < j) strcat(s, "\n");
		}
		*out = s;
		return j + 1;
	}
	*out = astrdup(L(i) ? L(i) : "");
	return v8 ? i + 1 : i; // 6.x leaves the single text line to the main loop
}

static int parse_palette(int i) {
	Palette* p = &pals[npals++];
	p->id = get_id(L(i));
	i++;
	while (!line_empty(i)) {
		if (is_type(L(i), "NAME")) p->name = get_name(L(i));
		else if (p->n < MAXCOL) {
			const char* s = L(i);
			Rgb c;
			c.r = atoi(s);
			s = strchr(s, ',');
			c.g = s ? atoi(++s) : 0;
			s = s ? strchr(s, ',') : NULL;
			c.b = s ? atoi(++s) : 0;
			p->c[p->n++] = c;
		}
		i++;
	}
	return i;
}

typedef struct { char* spr; char* room; int x, y; } StartLoc;
static StartLoc starts[MAXN]; static int nstarts;
static char** room_item_ids[256];
static void set_start(char* spr, char* room, int x, int y) {
	for (int k = 0; k < nstarts; k++)
		if (!strcmp(starts[k].spr, spr)) { starts[k].room = room; starts[k].x = x; starts[k].y = y; return; }
	if (nstarts < MAXN) { starts[nstarts].spr = spr; starts[nstarts].room = room; starts[nstarts].x = x; starts[nstarts].y = y; nstarts++; }
}

static int parse_room(int i) {
	Room* r = &rooms[nrooms++];
	r->id = get_id(L(i));
	i++;
	for (int y = 0; y < 16; y++, i++) {
		const char* l = L(i);
		for (int x = 0; x < 16; x++) {
			char buf[16] = "0";
			if (l) {
				if (room_format == 0) { buf[0] = l[x] ? l[x] : '0'; buf[1] = 0; }
				else {
					const char* p = l;
					for (int k = 0; k < x && p; k++) { p = strchr(p, ','); if (p) p++; }
					if (p) {
						int n = 0;
						while (p[n] && p[n] != ',' && n < 15) { buf[n] = p[n]; n++; }
						buf[n] = 0;
					}
				}
			}
			r->tileIds[y][x] = astrdup(buf);
		}
	}
	r->capitems = 64;
	r->items = aalloc(sizeof(ItemPlace) * r->capitems);
	room_item_ids[nrooms - 1] = aalloc(sizeof(char*) * 4096);
	while (!line_empty(i)) {
		const char* l = L(i);
		if (is_type(l, "SPR")) {
			char* sid = get_id(l);
			char* co = get_arg(l, 2);
			if (!strchr(sid, ',') && co[0]) {
				int x, y; parse_coord(co, &x, &y);
				set_start(sid, r->id, x, y);
			}
		} else if (is_type(l, "ITM")) {
			char* iid = get_id(l);
			int x, y; parse_coord(get_arg(l, 2), &x, &y);
			if (r->nitems == r->capitems) {
				ItemPlace* n = aalloc(sizeof(ItemPlace) * r->capitems * 2);
				memcpy(n, r->items, sizeof(ItemPlace) * r->nitems);
				r->items = n; r->capitems *= 2;
			}
			if (r->nitems < 4096) {
				r->items[r->nitems].item = -1; // resolved after all items are parsed
				r->items[r->nitems].x = x; r->items[r->nitems].y = y;
				room_item_ids[nrooms - 1][r->nitems] = iid;
				r->nitems++;
			}
		} else if (is_type(l, "WAL")) {
			char* ids = get_id(l);
			int n = 1;
			for (char* p = ids; *p; p++) if (*p == ',') n++;
			r->walls = aalloc(sizeof(char*) * n);
			char* p = ids;
			while (p) {
				char* c = strchr(p, ',');
				if (c) *c = 0;
				r->walls[r->nwalls++] = p;
				p = c ? c + 1 : NULL;
			}
		} else if (is_type(l, "EXT")) {
			if (!r->exits) r->exits = aalloc(sizeof(Exit) * 64);
			if (r->nexits < 64) {
				Exit* e = &r->exits[r->nexits++];
				parse_coord(get_arg(l, 1), &e->x, &e->y);
				e->dest = get_arg(l, 2);
				parse_coord(get_arg(l, 3), &e->dx, &e->dy);
				for (int k = 4;; k++) {
					char* a = get_arg(l, k);
					if (!a[0]) break;
					if (!strcmp(a, "FX")) { e->fx = get_arg(l, k + 1); k++; }
					else if (!strcmp(a, "DLG")) { e->dlg = get_arg(l, k + 1); k++; }
				}
			}
		} else if (is_type(l, "END")) {
			if (!r->ends) r->ends = aalloc(sizeof(EndPlace) * 64);
			if (r->nends < 64) {
				EndPlace* e = &r->ends[r->nends++];
				e->id = get_id(l);
				parse_coord(get_arg(l, 2), &e->x, &e->y);
			}
		} else if (is_type(l, "PAL")) r->pal = get_id(l);
		else if (is_type(l, "TUNE")) r->tune = get_id(l);
		else if (is_type(l, "AVA")) r->ava = get_id(l);
		else if (is_type(l, "NAME")) r->name = get_name(l);
		i++;
	}
	return i;
}

static int parse_drawing_props(int i, Drawing* d, Sprite* s) {
	while (!line_empty(i)) {
		const char* l = L(i);
		if (is_type(l, "COL")) d->col = atoi(get_arg(l, 1));
		else if (is_type(l, "BGC")) { char* a = get_arg(l, 1); d->bgc = !strcmp(a, "*") ? -16 : atoi(a); }
		else if (is_type(l, "WAL")) {
			char* a = get_arg(l, 1);
			if (!strcmp(a, "true")) d->wall = 1;
			else if (!strcmp(a, "false")) d->wall = 0;
		} else if (is_type(l, "DLG")) d->dlg = get_id(l);
		else if (is_type(l, "BLIP")) d->blip = get_id(l);
		else if (is_type(l, "NAME")) { d->name = get_name(l); if (s) s->name = d->name; }
		else if (is_type(l, "POS") && s) {
			char* rm = get_arg(l, 1);
			char* co = get_arg(l, 2);
			if (co[0]) { int x, y; parse_coord(co, &x, &y); set_start(d->id, rm, x, y); }
		}
		i++;
	}
	return i;
}

static int parse_drawing_obj(int i, Drawing* d, int col, Sprite* s) {
	d->id = get_id(L(i));
	d->col = col;
	d->wall = -1;
	i++;
	if (L(i) && is_type(L(i), "DRW")) i++; // shared drawings (old format) not supported
	i = parse_drawing_core(i, d);
	return parse_drawing_props(i, d, s);
}

// pitch "4C#5" / "d" (solfa) / "0"
enum { NOTE_COUNT = 12, SOLFA_COUNT = 7 };
static Pitch parse_pitch(const char* s) {
	Pitch p = { 1, 0, 2, -1 };
	int i = 0;
	if (isdigit((unsigned char)s[0])) { p.beats = atoi(s); while (isdigit((unsigned char)s[i])) i++; }
	if (s[i] && s[i] != '~') {
		static const char* notes = "C D EF G A B"; // index = semitone, letters only at naturals
		char c = s[i];
		if (isupper((unsigned char)c)) {
			const char* f = strchr(notes, c);
			int n = (f && c != ' ') ? (int)(f - notes) : -1;
			i++;
			if (s[i] == '#') { if (n >= 0) n++; i++; }
			if (n >= 0) p.note = n;
		} else {
			static const char* solfa = "drmfslt";
			const char* f = strchr(solfa, c);
			if (f) p.note = (int)(f - solfa);
			i++;
		}
	}
	if (s[i] >= '2' && s[i] <= '5') p.octave = s[i] - '2';
	return p;
}

static char* tune_blip_ids[64][2][16][16];
static int parse_tune(int i) {
	if (!tunes) tunes = aalloc(sizeof(Tune) * 64);
	if (ntunes >= 64) return i + 1;
	int ti = ntunes++;
	Tune* t = &tunes[ti];
	t->id = get_id(L(i));
	t->tempo = 1; t->instA = t->instB = 2;
	i++;
	while (t->nbars < 16) {
		for (int h = 0; h < 2; h++) {
			const char* l = L(i) ? L(i) : "";
			Pitch* bar = h ? t->har[t->nbars] : t->mel[t->nbars];
			const char* p = l;
			for (int j = 0; j < 16; j++) {
				Pitch pt = { 0, 0, 2, -1 };
				if (p && *p) {
					const char* e = strchr(p, ',');
					char tok[32]; int n = e ? (int)(e - p) : (int)strlen(p);
					if (n > 31) n = 31;
					memcpy(tok, p, n); tok[n] = 0;
					pt = parse_pitch(tok);
					char* tl = strchr(tok, '~');
					if (tl) tune_blip_ids[ti][h][t->nbars][j] = astrdup(tl + 1);
					p = e ? e + 1 : NULL;
				}
				pt.blip = -1;
				bar[j] = pt;
			}
			i++;
		}
		t->nbars++;
		if (L(i) && !strcmp(L(i), ">")) i++;
		else break;
	}
	while (!line_empty(i)) {
		const char* l = L(i);
		if (is_type(l, "KEY")) {
			t->hasKey = 1;
			for (int k = 0; k < 7; k++) t->keyNotes[k] = -1;
			char* notes = get_arg(l, 1);
			char* p = notes; int k = 0;
			while (p && *p && k < 7) { char* c = strchr(p, ','); if (c) *c = 0; t->keyNotes[k++] = parse_pitch(p).note; p = c ? c + 1 : NULL; }
			char* scale = get_arg(l, 2);
			p = scale;
			while (p && *p && t->nscale < 7) {
				char* c = strchr(p, ','); if (c) *c = 0;
				Pitch sp = parse_pitch(p);
				if (sp.note >= 0 && sp.note < SOLFA_COUNT) t->keyScale[t->nscale++] = sp.note;
				p = c ? c + 1 : NULL;
			}
		} else if (is_type(l, "TMP")) {
			char* a = get_arg(l, 1);
			t->tempo = !strcmp(a, "SLW") ? 0 : !strcmp(a, "MED") ? 1 : !strcmp(a, "FST") ? 2 : !strcmp(a, "XFST") ? 3 : t->tempo;
		} else if (is_type(l, "SQR")) {
			char* a = get_arg(l, 1); char* b = get_arg(l, 2);
			if (!strcmp(a, "P8")) t->instA = 0; else if (!strcmp(a, "P4")) t->instA = 1; else if (!strcmp(a, "P2")) t->instA = 2;
			if (!strcmp(b, "P8")) t->instB = 0; else if (!strcmp(b, "P4")) t->instB = 1; else if (!strcmp(b, "P2")) t->instB = 2;
		} else if (is_type(l, "ARP")) {
			char* a = get_arg(l, 1);
			t->arp = !strcmp(a, "UP") ? 1 : !strcmp(a, "DWN") ? 2 : !strcmp(a, "INT5") ? 3 : !strcmp(a, "INT8") ? 4 : 0;
		} else if (is_type(l, "NAME")) t->name = get_name(l);
		i++;
	}
	return i;
}

static int parse_blip(int i) {
	if (nblips >= 64) return i + 1;
	Blip* b = &blips[nblips++];
	b->id = get_id(L(i));
	b->instrument = 2;
	Pitch z = { 0, 0, 2, -1 };
	b->a = b->b = b->c = z;
	i++;
	const char* l = L(i) ? L(i) : "";
	char buf[128]; snprintf(buf, sizeof buf, "%s", l);
	char* p = buf; int k = 0;
	while (p && k < 3) {
		char* c = strchr(p, ','); if (c) *c = 0;
		Pitch pt = parse_pitch(p);
		if (k == 0) b->a = pt; else if (k == 1) b->b = pt; else b->c = pt;
		k++;
		p = c ? c + 1 : NULL;
	}
	i++;
	while (!line_empty(i)) {
		const char* s = L(i);
		if (is_type(s, "ENV")) {
			b->attack = atoi(get_arg(s, 1)); b->decay = atoi(get_arg(s, 2)); b->sustain = atoi(get_arg(s, 3));
			b->length = atoi(get_arg(s, 4)); b->release = atoi(get_arg(s, 5));
		} else if (is_type(s, "BEAT")) { b->beatTime = atoi(get_arg(s, 1)); b->beatDelay = atoi(get_arg(s, 2)); }
		else if (is_type(s, "SQR")) {
			char* a = get_arg(s, 1);
			b->instrument = !strcmp(a, "P8") ? 0 : !strcmp(a, "P4") ? 1 : 2;
		} else if (is_type(s, "RPT")) b->doRepeat = atoi(get_arg(s, 1)) == 1;
		else if (is_type(s, "NAME")) b->name = get_name(s);
		i++;
	}
	return i;
}

static int parse_world(const char* text) {
	split_lines(text);
	room_format = 0; ver_maj = ver_min = -1; ver_comment = -1; dlg_compat = 0; text_rtl = 0; txt_lorez = 0;
	// version first: it decides how scripts are read
	for (int k = 0; k < nlines && k < 64; k++) {
		const char* l = lines[k];
		if (!strncmp(l, "# BITSY VERSION ", 16)) ver_comment = atof(l + 16);
		if (!strncmp(l, "! VER_MAJ ", 10)) ver_maj = atoi(l + 10);
		if (!strncmp(l, "! VER_MIN ", 10)) ver_min = atoi(l + 10);
	}
	if (ver_maj < 0 && ver_comment >= 0) ver_maj = (int)ver_comment;
	v8 = ver_maj >= 7;
	int i = 0;
	while (i < nlines) {
		const char* l = lines[i];
		if (i == 0) {
			if (v8) { i = read_dialog_script(0, &title); i++; }
			else { title = astrdup(l); i++; }
		}
		else if (!l[0] || l[0] == '#') i++;
		else if (is_type(l, "PAL") && npals < 64) i = parse_palette(i);
		else if ((is_type(l, "ROOM") || is_type(l, "SET")) && nrooms < 256) i = parse_room(i);
		else if (is_type(l, "TIL") && ntiles < MAXN) i = parse_drawing_obj(i, &tiles[ntiles++], 1, NULL);
		else if (is_type(l, "SPR") && nsprites < MAXN) { Sprite* s = &sprites[nsprites++]; i = parse_drawing_obj(i, &s->d, 2, s); }
		else if (is_type(l, "ITM") && nitems < MAXN) i = parse_drawing_obj(i, &items[nitems++], 2, NULL);
		else if (is_type(l, "DLG") && ndialogs < MAXN) {
			Script* s = &dialogs[ndialogs++];
			s->id = get_id(l);
			i = read_dialog_script(i + 1, &s->text);
			if (v8 && L(i) && is_type(L(i), "NAME")) { s->name = get_name(L(i)); i++; }
		} else if (is_type(l, "END") && nendings < 256) {
			Script* s = &endings[nendings++];
			s->id = get_id(l);
			i = read_dialog_script(i + 1, &s->text);
		} else if (is_type(l, "VAR") && nvardefs < 256) {
			vardefs[nvardefs].id = get_id(l);
			vardefs[nvardefs].value = astrdup(L(i + 1) ? L(i + 1) : "");
			nvardefs++;
			i += 2;
		} else if (is_type(l, "TEXT_DIRECTION")) { text_rtl = !strcmp(get_arg(l, 1), "RTL"); i++; }
		else if (is_type(l, "FONT")) { i++; while (i < nlines && lines[i][0]) i++; } // read by bitsy_load
		else if (is_type(l, "TUNE")) i = parse_tune(i);
		else if (is_type(l, "BLIP")) i = parse_blip(i);
		else if (l[0] == '!') {
			if (strstr(l, "ROOM_FORMAT")) room_format = atoi(get_arg(l, 2));
			if (strstr(l, "DLG_COMPAT")) dlg_compat = atoi(get_arg(l, 2));
			if (strstr(l, "TXT_MODE")) txt_lorez = atoi(get_arg(l, 2)) == 1;
			i++;
		} else i++;
	}
	if (ver_maj < 7) dlg_compat = 1;
	// resolve references
	for (int r = 0; r < nrooms; r++) {
		Room* rm = &rooms[r];
		for (int y = 0; y < 16; y++)
			for (int x = 0; x < 16; x++) {
				const char* id = rm->tileIds[y][x];
				rm->tiles[y][x] = strcmp(id, "0") ? find_tile(id) : -1;
			}
		int k = 0;
		for (int j = 0; j < rm->nitems; j++) {
			int it = find_item(room_item_ids[r][j]);
			if (it >= 0) { rm->items[k] = rm->items[j]; rm->items[k].item = it; k++; }
		}
		rm->nitems = k;
		for (int j = 0; j < rm->nexits; j++) rm->exits[j].destRoom = find_room(rm->exits[j].dest);
		// palette: explicit, else palette named like the room, else "0" (6.x) / "default" (8.x)
		int p = rm->pal ? find_pal(rm->pal) : -1;
		if (p < 0) p = find_pal(rm->id);
		if (p < 0) p = v8 ? -1 : find_pal("0");
		if (p < 0 && !v8) p = 0;
		rm->palIdx = p; // -1 = default palette (black, white, white)
	}
	for (int t = 0; t < ntunes; t++)
		for (int h = 0; h < 2; h++)
			for (int b = 0; b < tunes[t].nbars; b++)
				for (int j = 0; j < 16; j++) {
					char* id = tune_blip_ids[t][h][b][j];
					Pitch* pt = h ? &tunes[t].har[b][j] : &tunes[t].mel[b][j];
					pt->blip = id ? find_blip(id) : -1;
				}
	for (int s = 0; s < nsprites; s++) {
		sprites[s].room = -1;
		sprites[s].inv = aalloc(sizeof(int) * (nitems + 1));
	}
	for (int k = 0; k < nstarts; k++) {
		int s = find_sprite(starts[k].spr);
		if (s < 0) continue;
		sprites[s].room = find_room(starts[k].room);
		sprites[s].x = starts[k].x;
		sprites[s].y = starts[k].y;
	}
	player_idx = find_sprite("A");
	if (player_idx >= 0 && sprites[player_idx].room >= 0) cur_room = sprites[player_idx].room;
	else cur_room = nrooms > 0 ? 0 : -1;
	return (nrooms > 0 && (npals > 0 || v8)) ? 0 : -1;
}

// ---------------------------------------------------------------------------------------------
// font
typedef struct { int w, h, ox, oy, spacing; uint8_t* data; } Glyph;
static Glyph* glyphs; static int nglyphs; // index = codepoint (0..nglyphs-1)
static int font_w = 6, font_h = 8;
static Glyph invalid_glyph;

static void load_font(const char* text) {
	// parsed once into malloc'd memory (survives restarts). Bitsy font.js: SIZE w h, CHAR n,
	// optional CHAR_SIZE / CHAR_OFFSET / CHAR_SPACING, then one row per char pixel row.
	if (glyphs) { for (int i = 0; i < nglyphs; i++) free(glyphs[i].data); free(glyphs); glyphs = NULL; }
	free(invalid_glyph.data); invalid_glyph.data = NULL;
	font_w = 6; font_h = 8;
	if (!text) text = "";
	const char* p = text;
	int maxcp = 255;
	while ((p = strstr(p, "\nCHAR "))) { int cp = atoi(p + 6); if (cp > maxcp && cp < 0x10000) maxcp = cp; p += 6; }
	nglyphs = maxcp + 1;
	glyphs = calloc(nglyphs, sizeof(Glyph));
	p = text;
	int cur = -1, row = 0, props = 0;
	while (*p) {
		const char* e = strchr(p, '\n');
		int len = e ? (int)(e - p) : (int)strlen(p);
		if (len > 0 && p[len - 1] == '\r') len--;
		char line[256];
		if (len > 255) len = 255;
		memcpy(line, p, len); line[len] = 0;
		if (line[0] == '#') {}
		else if (cur < 0) {
			if (!strncmp(line, "SIZE ", 5)) sscanf(line + 5, "%d %d", &font_w, &font_h);
			else if (!strncmp(line, "CHAR ", 5)) {
				int cp = atoi(line + 5);
				if (cp >= 0 && cp < nglyphs) {
					cur = cp; row = 0; props = 1;
					Glyph* g = &glyphs[cur];
					g->w = font_w; g->h = font_h; g->spacing = font_w;
				}
			}
		} else {
			Glyph* g = &glyphs[cur];
			if (props && !strncmp(line, "CHAR_", 5)) {
				if (!strncmp(line, "CHAR_SIZE ", 10)) { sscanf(line + 10, "%d %d", &g->w, &g->h); g->spacing = g->w; }
				else if (!strncmp(line, "CHAR_OFFSET ", 12)) sscanf(line + 12, "%d %d", &g->ox, &g->oy);
				else if (!strncmp(line, "CHAR_SPACING ", 13)) sscanf(line + 13, "%d", &g->spacing);
			} else {
				if (props) {
					props = 0;
					if (g->w < 1) g->w = 1;
					if (g->w > 32) g->w = 32;
					if (g->h > 32) g->h = 32;
					if (g->h < 1) g->h = 1;
					g->data = calloc(g->w * g->h, 1);
				}
				for (int x = 0; x < g->w && line[x]; x++) if (row < g->h) g->data[row * g->w + x] = line[x] == '1';
				row++;
				if (row >= g->h) cur = -1;
			}
		}
		if (!e) break;
		p = e + 1;
	}
	// Bitsy draws a missing character as a box (font size, last column and row empty)
	invalid_glyph.w = font_w; invalid_glyph.h = font_h; invalid_glyph.spacing = font_w;
	invalid_glyph.data = calloc(font_w * font_h > 0 ? font_w * font_h : 1, 1);
	for (int y = 0; y < font_h - 1; y++) for (int x = 0; x < font_w - 1; x++) invalid_glyph.data[y * font_w + x] = 1;
}
// start of the line in text that begins with "key " (or is exactly key), NULL if none
static const char* find_line(const char* text, const char* key) {
	size_t n = strlen(key);
	for (const char* p = text; p && *p; ) {
		if (!strncmp(p, key, n) && (p[n] == ' ' || p[n] == '\n' || p[n] == '\r' || p[n] == 0)) return p;
		p = strchr(p, '\n');
		if (p) p++;
	}
	return NULL;
}
// the game's own FONT <name> block (Bitsy: a FONT block in the game data registers that font; it
// is used when DEFAULT_FONT names it), malloc'd up to the first empty line, or NULL
static char* embedded_font(const char* gamedata, const char* name) {
	for (const char* p = gamedata; (p = find_line(p, "FONT")); ) {
		const char* a = p + 4; while (*a == ' ') a++;
		size_t nl = strlen(name);
		const char* e = p;
		while (*e) { // block ends at an empty line
			const char* nx = strchr(e, '\n');
			if (!nx) { e += strlen(e); break; }
			if (nx[1] == '\n' || (nx[1] == '\r' && nx[2] == '\n') || nx[1] == 0) { e = nx; break; }
			e = nx + 1;
		}
		if (!strncmp(a, name, nl) && (a[nl] == '\n' || a[nl] == '\r' || a[nl] == ' ')) { char* r = malloc(e - p + 1); if (r) { memcpy(r, p, e - p); r[e - p] = 0; } return r; }
		p = e;
	}
	return NULL;
}
// DEFAULT_FONT of the game data ("ascii_small" when absent), written to out; 1 = the game has it
int bitsy_font_name(const char* gamedata, char* out, int n) {
	const char* l = gamedata ? find_line(gamedata, "DEFAULT_FONT") : NULL;
	int k = 0;
	if (l) { l += 12; while (*l == ' ') l++; while (l[k] && l[k] != '\n' && l[k] != '\r' && l[k] != ' ' && k < n - 1) k++; }
	if (k == 0) snprintf(out, n, "ascii_small");
	else { memcpy(out, l, k); out[k] = 0; }
	char* f = gamedata ? embedded_font(gamedata, out) : NULL;
	int has = f != NULL;
	free(f);
	return has;
}
static const Glyph* glyph(int cp) {
	if (cp >= 0 && cp < nglyphs && glyphs[cp].data) return &glyphs[cp];
	return &invalid_glyph;
}

// ---------------------------------------------------------------------------------------------
// variables
static struct { char* name; Value v; } vars[256]; static int nvars;

static Value vnull(void) { Value v = { V_NULL, 0, NULL }; return v; }
static Value vnum(double n) { Value v = { V_NUM, n, NULL }; return v; }
static Value vbool(int b) { Value v = { V_BOOL, b ? 1 : 0, NULL }; return v; }
static Value vstr(const char* s) { Value v = { V_STR, 0, s }; return v; }

static Value get_var(const char* name) {
	for (int i = 0; i < nvars; i++) if (!strcmp(vars[i].name, name)) return vars[i].v;
	return vnull();
}
static void set_var(const char* name, Value v) {
	for (int i = 0; i < nvars; i++) if (!strcmp(vars[i].name, name)) { vars[i].v = v; return; }
	if (nvars < 256) { vars[nvars].name = astrdup(name); vars[nvars].v = v; nvars++; }
}
static int parse_number(const char* s, double* out) { // JS parseFloat: leading number
	char* end;
	while (*s == ' ' || *s == '\t' || *s == '\n') s++;
	if (!*s || (!isdigit((unsigned char)*s) && *s != '-' && *s != '+' && *s != '.')) return 0;
	double d = strtod(s, &end);
	if (end == s) return 0;
	*out = d;
	return 1;
}

// ---------------------------------------------------------------------------------------------
// script AST
enum { N_BLOCK, N_FUNC, N_LIT, N_VAR, N_EXP, N_IF, N_ELSE, N_SEQ, N_CYCLE, N_SHUFFLE };
typedef struct Node {
	int type;
	int code;            // block mode: 1 = code block, 0 = dialog block
	char* name;          // func / var name, operator
	Value lit;
	struct Node *first, *last, *next; // children: block children, func args
	struct Node *left, *right;        // exp operands
	struct Node** conds; struct Node** results; int n; // if / sequence options (results)
	int idx;             // sequence state
	int* order; int norder; // shuffle
} Node;

static Node* new_node(int type) { Node* n = aalloc(sizeof(Node)); if (n) n->type = type; return n; }
static void add_child(Node* p, Node* c) {
	if (!p || !c) return;
	c->next = NULL;
	if (p->last) p->last->next = c; else p->first = c;
	p->last = c;
}

typedef struct { const char* src; int len; int i; Node* root; } PState;
static PState ps_new(Node* root, const char* s) { PState p = { s, (int)strlen(s), 0, root }; return p; }
static int ps_done(PState* s) { return s->i >= s->len; }
static char ps_char(PState* s) { return s->i < s->len ? s->src[s->i] : 0; }
static int ps_match(PState* s, const char* str) {
	int n = strlen(str);
	if (s->i + n > s->len) return 0;
	return !strncmp(s->src + s->i, str, n);
}
static char* ps_peak(PState* s, const char* stops) { // read until any char of stops ("" = to the end)
	int j = s->i;
	while (j < s->len && !strchr(stops, s->src[j])) j++;
	if (!stops[0]) j = s->len;
	return astrndup(s->src + s->i, j - s->i);
}
static char* ps_consume_block(PState* s, const char* open, const char* close, int incl) {
	int start = s->i, count = 0;
	int ol = strlen(open), cl = strlen(close);
	if (ps_match(s, open)) { count++; s->i += ol; }
	while (count > 0 && !ps_done(s)) {
		if (ps_match(s, close)) { count--; s->i += cl; }
		else if (ps_match(s, open)) { count++; s->i += ol; }
		else s->i++;
	}
	if (incl) return astrndup(s->src + start, s->i - start);
	int a = start + ol, b = s->i - cl;
	if (b < a) b = a;
	return astrndup(s->src + a, b - a);
}

static const char* FUNCS6[] = { "print", "say", "br", "item", "rbw", "clr1", "clr2", "clr3", "wvy", "shk",
	"printSprite", "printTile", "printItem", "debugOnlyPrintFont", NULL };
static const char* FUNCS8[] = { "say", "br", "pg", "wvy", "/wvy", "shk", "/shk", "rbw", "/rbw", "clr", "/clr",
	"drwt", "drws", "drwi", "end", "exit", "pal", "ava", "item", "property", "tune", "blip", "clr1", "clr2", "clr3",
	"print", "printTile", "printSprite", "printItem", "_debugOnlyPrintFont", NULL };
static int has_function(const char* n) {
	const char** f = v8 ? FUNCS8 : FUNCS6;
	for (int i = 0; f[i]; i++) if (!strcmp(f[i], n)) return 1;
	return 0;
}

static void parse_dialog(PState* st);
static void parse_dialog8(PState* st);
static void parse_code(PState* st);
static void parse_code8(PState* st);
static Node* create_expression(const char* s);

static Node* func_node(const char* name, Node* arg) {
	Node* n = new_node(N_FUNC);
	n->name = astrdup(name);
	add_child(n, arg);
	return n;
}
static Node* lit_str(const char* s) { Node* n = new_node(N_LIT); n->lit = vstr(astrdup(s)); return n; }

static Node* parse_dialog_str(const char* s) {
	Node* root = new_node(N_BLOCK);
	PState st = ps_new(root, s);
	if (v8) parse_dialog8(&st); else parse_dialog(&st);
	return root;
}

static int is_multiline_list_block(Node* b) {
	return b && b->type == N_BLOCK && b->first &&
		(b->first->type == N_SEQ || b->first->type == N_CYCLE || b->first->type == N_SHUFFLE || b->first->type == N_IF);
}

static Node* parse_code_str(const char* code) {
	Node* blk = new_node(N_BLOCK);
	blk->code = 1;
	PState cs = ps_new(blk, code);
	if (v8) parse_code8(&cs); else parse_code(&cs);
	return blk;
}

// --- 6.x dialog parser ---
static void parse_dialog(PState* st) {
	int hasBlock = 0, hasDialog = 0, isFirstLine = 1;
	char* text = aalloc(st->len + 1);
	int tl = 0;
#define ADD_TEXT() do { if (tl > 0) { text[tl] = 0; add_child(st->root, func_node("print", lit_str(text))); tl = 0; hasDialog = 1; } } while (0)
	while (!ps_done(st)) {
		if (ps_match(st, "{")) {
			ADD_TEXT();
			add_child(st->root, parse_code_str(ps_consume_block(st, "{", "}", 0)));
			if (is_multiline_list_block(st->root->last)) hasDialog = 1;
			hasBlock = 1;
		} else {
			if (ps_match(st, "\n")) {
				ADD_TEXT();
				int isLastLine = (st->i + 1) == st->len;
				int isEmptyLine = !hasBlock && !hasDialog;
				int isValidEmptyLine = isEmptyLine && !(isFirstLine || isLastLine);
				if ((hasDialog || isValidEmptyLine) && !isLastLine) add_child(st->root, func_node("br", NULL));
				isFirstLine = 0; hasBlock = 0; hasDialog = 0; tl = 0;
			} else {
				text[tl++] = ps_char(st);
			}
			st->i++;
		}
	}
	ADD_TEXT();
#undef ADD_TEXT
}

// --- 8.x dialog parser: a {br} goes in front of every line that follows a dialog line ---
static void parse_dialog8(PState* st) {
	Node* line[512]; int nl = 0;
	char* text = aalloc(st->len + 1);
	int tl = 0;
	int lineEmpty = 1, lineHasText = 0, prevDialogLine = 0;
#define TRY_TEXT() do { if (tl > 0) { text[tl] = 0; if (nl < 511) line[nl++] = func_node("say", lit_str(text)); tl = 0; lineEmpty = 0; lineHasText = 1; } } while (0)
#define FLUSH_LINE() do { \
		if (prevDialogLine) add_child(st->root, func_node("br", NULL)); \
		for (int k = 0; k < nl; k++) add_child(st->root, line[k]); \
		nl = 0; } while (0)
	while (!ps_done(st)) {
		if (ps_match(st, "{")) {
			TRY_TEXT();
			Node* cb = parse_code_str(ps_consume_block(st, "{", "}", 0));
			if (nl < 511) line[nl++] = cb;
			lineEmpty = 0;
			if (is_multiline_list_block(cb)) lineHasText = 1;
		} else if (ps_match(st, "\n")) {
			TRY_TEXT();
			FLUSH_LINE();
			prevDialogLine = lineHasText || lineEmpty;
			lineHasText = 0; lineEmpty = 1; tl = 0;
			st->i++;
		} else {
			text[tl++] = ps_char(st);
			st->i++;
		}
	}
	TRY_TEXT();
	FLUSH_LINE();
#undef TRY_TEXT
#undef FLUSH_LINE
}

static char* trim_dup(const char* s) {
	while (*s && isspace((unsigned char)*s)) s++;
	int n = strlen(s);
	while (n > 0 && isspace((unsigned char)s[n - 1])) n--;
	return astrndup(s, n);
}

// --- 6.x lists ---
static void parse_if(PState* st) {
	char* conds[64]; char* res[64];
	int cur = -1, isNewline = 1, condDone = 0, depth = 0;
	int cl[64], rl[64];
	while (!ps_done(st)) {
		char c = ps_char(st);
		if (c == '{') depth++;
		else if (c == '}') depth--;
		int isWs = c == ' ' || c == '\t';
		int skipWs = isNewline && isWs;
		int newItem = isNewline && depth <= 0 && c == '-';
		if (newItem) {
			if (cur < 63) {
				cur++; condDone = 0;
				conds[cur] = aalloc(st->len + 1); res[cur] = aalloc(st->len + 1);
				cl[cur] = rl[cur] = 0;
			}
		} else if (cur > -1) {
			if (!condDone) {
				if (c == '?' || c == '\n') condDone = 1;
				else conds[cur][cl[cur]++] = c;
			} else if (!skipWs) res[cur][rl[cur]++] = c;
		}
		isNewline = c == '\n' || skipWs || newItem;
		st->i++;
	}
	Node* n = new_node(N_IF);
	n->n = cur + 1;
	n->conds = aalloc(sizeof(Node*) * (n->n + 1));
	n->results = aalloc(sizeof(Node*) * (n->n + 1));
	for (int k = 0; k <= cur; k++) {
		conds[k][cl[k]] = 0; res[k][rl[k]] = 0;
		char* c = trim_dup(conds[k]);
		n->conds[k] = !strcmp(c, "else") ? new_node(N_ELSE) : create_expression(c);
		n->results[k] = parse_dialog_str(res[k]);
	}
	add_child(st->root, n);
}

static Node* seq_node(const char* type, char** strs, int n) {
	Node* s = new_node(!strcmp(type, "sequence") ? N_SEQ : !strcmp(type, "cycle") ? N_CYCLE : N_SHUFFLE);
	s->n = n;
	s->results = aalloc(sizeof(Node*) * (n + 1));
	for (int k = 0; k < n; k++) s->results[k] = parse_dialog_str(strs[k]);
	return s;
}

static void parse_sequence(PState* st, const char* type) {
	char* items_[64]; int il[64];
	int cur = -1, isNewline = 0, depth = 0;
	while (!ps_done(st)) {
		char c = ps_char(st);
		if (c == '{') depth++;
		else if (c == '}') depth--;
		int isWs = c == ' ' || c == '\t';
		int skipWs = isNewline && isWs;
		int newItem = isNewline && depth <= 0 && c == '-';
		if (newItem) {
			if (cur < 63) { cur++; items_[cur] = aalloc(st->len + 1); il[cur] = 0; }
		} else if (cur > -1 && !skipWs) items_[cur][il[cur]++] = c;
		isNewline = c == '\n' || skipWs || newItem;
		st->i++;
	}
	for (int k = 0; k <= cur; k++) items_[k][il[k]] = 0;
	add_child(st->root, seq_node(type, items_, cur + 1));
}

// --- 8.x lists: items/conditions start with "-", nesting by indentation ---
typedef struct { char* text; int ws; int isNew; } ListLine;
static ListLine list_line(PState* st, int conditional) {
	ListLine r = { NULL, 0, 0 };
	char* buf = aalloc(st->len + 1);
	int bl = 0, nonWs = 0, condEnd = 0;
	while (!ps_done(st) && ps_char(st) != '\n') {
		char c = ps_char(st);
		if (!nonWs) {
			if (c == ' ' || c == '\t') r.ws++;
			else { nonWs = 1; if (c == '-') { r.isNew = 1; r.ws += 2; } }
		}
		if (conditional && r.isNew && !condEnd && c == '?') condEnd = 1;
		if (c == '{') {
			char* blk = ps_consume_block(st, "{", "}", 1);
			int n = strlen(blk);
			memcpy(buf + bl, blk, n); bl += n;
		} else {
			if (!condEnd) buf[bl++] = c;
			st->i++;
		}
	}
	if (ps_char(st) == '\n') st->i++;
	buf[bl] = 0;
	r.text = buf;
	return r;
}
static char* str_append(char* a, const char* b, int nl) {
	int la = a ? strlen(a) : 0, lb = strlen(b);
	char* r = aalloc(la + lb + 2);
	if (a) memcpy(r, a, la);
	memcpy(r + la, b, lb);
	if (nl) r[la + lb] = '\n';
	return r;
}
static const char* slice_from(const char* s, int n) { int l = strlen(s); return n < 0 ? s : (n >= l ? "" : s + n); }

static void parse_conditional8(PState* st) {
	char* conds[64] = { 0 }; char* res[64] = { 0 };
	int cur = -1, req = -1;
	while (!ps_done(st)) {
		ListLine l = list_line(st, 1);
		if (l.isNew && cur < 63) { req = l.ws; cur++; conds[cur] = astrdup(""); res[cur] = astrdup(""); }
		if (l.ws >= req && cur >= 0) {
			const char* t = slice_from(l.text, req);
			if (l.isNew) conds[cur] = str_append(conds[cur], t, 0);
			else res[cur] = str_append(res[cur], t, 1);
		}
	}
	Node* n = new_node(N_IF);
	n->n = cur + 1;
	n->conds = aalloc(sizeof(Node*) * (n->n + 1));
	n->results = aalloc(sizeof(Node*) * (n->n + 1));
	for (int k = 0; k <= cur; k++) {
		int rl = strlen(res[k]);
		if (rl > 0) res[k][rl - 1] = 0; // drop the last newline
		char* c = trim_dup(conds[k]);
		n->conds[k] = !strcmp(c, "else") ? new_node(N_ELSE) : create_expression(c);
		n->results[k] = parse_dialog_str(res[k]);
	}
	add_child(st->root, n);
}

static void parse_sequence8(PState* st, const char* type) {
	char* its[64] = { 0 };
	int cur = -1, req = -1;
	while (!ps_done(st)) {
		ListLine l = list_line(st, 0);
		if (l.isNew && cur < 63) { req = l.ws; cur++; its[cur] = astrdup(""); }
		if (l.ws >= req && cur >= 0) its[cur] = str_append(its[cur], slice_from(l.text, req), 1);
	}
	for (int k = 0; k <= cur; k++) { int n = strlen(its[k]); if (n > 0) its[k][n - 1] = 0; }
	add_child(st->root, seq_node(type, its, cur + 1));
}

static int valid_var_name(const char* s) {
	if (!s[0] || !(isalpha((unsigned char)s[0]) || s[0] == '_' || s[0] == '$')) return 0;
	for (const char* p = s; *p; p++) if (!(isalnum((unsigned char)*p) || *p == '_' || *p == '$')) return 0;
	return 1;
}

static Node* string_to_value(const char* s) {
	Node* n;
	if (s[0] == '{') {
		PState t = ps_new(NULL, s);
		return parse_code_str(ps_consume_block(&t, "{", "}", 0));
	}
	n = new_node(N_LIT);
	double d;
	if (s[0] == '"') {
		int k = 1;
		while (s[k] && s[k] != '"') k++;
		n->lit = vstr(astrndup(s + 1, k - 1));
	} else if (!strcmp(s, "true")) n->lit = vbool(1);
	else if (!strcmp(s, "false")) n->lit = vbool(0);
	else if (parse_number(s, &d)) n->lit = vnum(d);
	else if (valid_var_name(s)) { n->type = N_VAR; n->name = astrdup(s); }
	else n->lit = vnull();
	return n;
}

static void parse_function(PState* st, const char* name) {
	Node* f = new_node(N_FUNC);
	f->name = astrdup(name);
	char sym[512]; int sl = 0;
	while (!(ps_char(st) == '\n' || ps_done(st))) {
		if (ps_match(st, "{")) {
			add_child(f, parse_code_str(ps_consume_block(st, "{", "}", 0)));
			sl = 0;
			continue;
		} else if (ps_match(st, "\"")) {
			char* str = ps_consume_block(st, "\"", "\"", 0);
			Node* n = new_node(N_LIT); n->lit = vstr(str);
			add_child(f, n);
			sl = 0;
			continue;
		} else if (ps_char(st) == ' ' && sl > 0) {
			sym[sl] = 0;
			add_child(f, string_to_value(trim_dup(sym)));
			sl = 0;
		} else if (sl < 511) sym[sl++] = ps_char(st);
		st->i++;
	}
	if (sl > 0) {
		sym[sl] = 0;
		char* t = trim_dup(sym);
		if (t[0]) add_child(f, string_to_value(t));
	}
	add_child(st->root, f);
}

static int inside_quotes(const char* s, int idx) {
	int in = 0;
	for (int i = 0; s[i]; i++) { if (s[i] == '"') in = !in; if (i == idx) return in; }
	return 0;
}
static int inside_code(const char* s, int idx) {
	int c = 0;
	for (int i = 0; s[i]; i++) { if (s[i] == '{') c++; else if (s[i] == '}') c--; if (i == idx) return c > 0; }
	return 0;
}

static const char* OPS6[] = { "==", ">", "<", ">=", "<=", "-", "+", "/", "*", NULL };
static const char* OPS8[] = { "==", ">=", "<=", ">", "<", "-", "+", "/", "*", NULL };

static Node* create_expression(const char* in) {
	char* s = trim_dup(in);
	const char* eq = strchr(s, '=');
	if (eq) {
		int k = eq - s;
		if (!inside_quotes(s, k) && !inside_code(s, k) && s[k + 1] != '=' && !(k > 0 && (s[k - 1] == '>' || s[k - 1] == '<'))) {
			Node* e = new_node(N_EXP);
			e->name = astrdup("=");
			char* vn = trim_dup(astrndup(s, k));
			if (valid_var_name(vn)) { e->left = new_node(N_VAR); e->left->name = vn; }
			else { e->left = new_node(N_LIT); e->left->lit = vnull(); }
			e->right = create_expression(s + k + 1);
			return e;
		}
	}
	const char* q = strchr(s, '?');
	if (q) {
		int k = q - s;
		if (!inside_quotes(s, k) && !inside_code(s, k)) {
			Node* nd = new_node(N_IF);
			char* rest = astrdup(s + k + 1);
			char* colon = strchr(rest, ':');
			nd->n = colon ? 2 : 1;
			nd->conds = aalloc(sizeof(Node*) * 2);
			nd->results = aalloc(sizeof(Node*) * 2);
			nd->conds[0] = create_expression(astrndup(s, k));
			if (colon) {
				*colon = 0;
				nd->conds[1] = new_node(N_ELSE);
				nd->results[0] = parse_dialog_str(trim_dup(rest));
				nd->results[1] = parse_dialog_str(trim_dup(colon + 1));
			} else nd->results[0] = parse_dialog_str(trim_dup(rest));
			return nd;
		}
	}
	const char** ops = v8 ? OPS8 : OPS6;
	for (int o = 0; ops[o]; o++) {
		const char* p = strstr(s, ops[o]);
		if (!p) continue;
		int k = p - s;
		if (inside_quotes(s, k) || inside_code(s, k)) continue;
		Node* e = new_node(N_EXP);
		e->name = astrdup(ops[o]);
		e->left = create_expression(astrndup(s, k));
		e->right = create_expression(s + k + strlen(ops[o]));
		return e;
	}
	return string_to_value(s);
}

static int is_expression6(const char* s) {
	PState t = ps_new(NULL, s);
	int cnt = 0;
	while (!ps_done(&t)) {
		char c = ps_char(&t);
		if (c == ' ' || c == '\t' || c == '\n') t.i++;
		else if (c == '{') ps_consume_block(&t, "{", "}", 0);
		else { cnt++; t.i++; }
	}
	return cnt > 0;
}

static void parse_code(PState* st) {
	while (ps_char(st) == ' ' || ps_char(st) == '\t' || ps_char(st) == '\n') st->i++;
	char* word = ps_peak(st, " ");
	char* word2 = ps_peak(st, " \n");
	if (ps_char(st) == '-' && strchr(st->src + st->i, '?')) {
		parse_if(st);
	} else if (has_function(word)) {
		st->i += strlen(word);
		parse_function(st, word);
	} else if (!strcmp(word2, "sequence") || !strcmp(word2, "cycle") || !strcmp(word2, "shuffle")) {
		st->i += strlen(word2);
		parse_sequence(st, word2);
	} else if (is_expression6(st->src)) {
		add_child(st->root, create_expression(st->src));
		st->i = st->len;
	} else {
		while (!ps_done(st)) {
			if (ps_match(st, "{")) add_child(st->root, parse_code_str(ps_consume_block(st, "{", "}", 0)));
			else st->i++;
		}
	}
	st->i = st->len;
}

static int is_conditional_block8(const char* s) {
	const char* dash = strchr(s, '-');
	if (!dash) return 0;
	for (const char* p = s; p < dash; p++) if (!(*p == ' ' || *p == '\t' || *p == '\n')) return 0;
	const char* q = strchr(s, '?');
	const char* end = q ? q : s + strlen(s);
	if (end < dash) return 0;
	for (const char* p = dash; p < end; p++) if (*p == '\n') return 0;
	return 1;
}
static int is_literal8(const char* s) {
	double d;
	int n = strlen(s);
	return !strcmp(s, "true") || !strcmp(s, "false") || parse_number(s, &d) || (n > 0 && s[0] == '"' && s[n - 1] == '"')
		|| valid_var_name(s) || n == 0;
}
static int is_expression8(const char* s) {
	PState t = ps_new(NULL, s);
	char* out = aalloc(strlen(s) + 1); int ol = 0;
	while (!ps_done(&t)) {
		if (ps_match(&t, "{")) ps_consume_block(&t, "{", "}", 0);
		else out[ol++] = s[t.i++];
	}
	out[ol] = 0;
	if (strchr(out, '?') || strchr(out, '=')) return 1;
	for (int o = 0; OPS8[o]; o++) if (strstr(out, OPS8[o])) return 1;
	return 0;
}

static void parse_code8(PState* st) {
	if (is_conditional_block8(st->src)) parse_conditional8(st);
	else {
		char* word = ps_peak(st, " ");
		char* word2 = ps_peak(st, " \n");
		if (has_function(word)) {
			st->i += strlen(word);
			parse_function(st, word);
		} else if (!strcmp(word2, "sequence") || !strcmp(word2, "cycle") || !strcmp(word2, "shuffle")) {
			st->i += strlen(word2);
			parse_sequence8(st, word2);
		} else if (is_literal8(st->src) || is_expression8(st->src)) {
			add_child(st->root, create_expression(st->src));
		} else {
			// unknown code: bitsy prints it highlighted
			char* t = aalloc(st->len + 3);
			sprintf(t, "{%s}", st->src);
			add_child(st->root, func_node("say", lit_str(t)));
		}
	}
	st->i = st->len;
}

static Node* compile(const char* script) {
	Node* root = new_node(N_BLOCK);
	PState st = ps_new(root, script);
	if (ps_match(&st, "\"\"\"")) {
		char* inner = v8 ? ps_consume_block(&st, "\"\"\"\n", "\n\"\"\"", 0) : ps_consume_block(&st, "\"\"\"", "\"\"\"", 0);
		PState s2 = ps_new(root, inner);
		if (v8) parse_dialog8(&s2); else parse_dialog(&s2);
	} else if (v8) parse_dialog8(&st);
	else parse_dialog(&st);
	return root;
}

// ---------------------------------------------------------------------------------------------
// sound (Bitsy 8 SoundPlayer + the system's two pulse channels)
typedef struct { int duration; int freq; int volume; int pulse; } Channel; // freq in Hz*100, volume 0..15
static volatile Channel chans[2];
static Tune* cur_tune; static int tune_paused, bar_index, beat16, beat16_timer, beat16_index, mute_timer;
static Pitch cur_arp[4]; static int n_arp;
static struct { int active; Blip* blip; float freqs[3]; int nfreq; int pitchIndex; int timer, duration; } sfx;
static int music_paused_for_blip;
static int cur_tune_id = -1; // state.tune (-1 = "0" / off)
static const float FREQS[12] = { 261.7f, 277.2f, 293.7f, 311.2f, 329.7f, 349.3f, 370.0f, 392.0f, 415.3f, 440.0f, 466.2f, 493.9f };
static const int TEMPOS[4] = { 250, 188, 125, 94 };
static const int ARP[5][4] = { { 0 }, { 0, 2, 4, 7 }, { 7, 4, 2, 0 }, { 0, 4 }, { 0, 7 } };
static const int ARPN[5] = { 0, 4, 4, 2, 2 };

static void sys_sound(int ch, int duration, float freq, int volume, int pulse) {
	chans[ch].duration = duration; chans[ch].freq = (int)(freq * 100); chans[ch].volume = volume; chans[ch].pulse = pulse;
}
static void sys_sound_update(int dt) {
	for (int c = 0; c < 2; c++) {
		int t = chans[c].duration - dt;
		if (t <= 0) { t = 0; chans[c].volume = 0; }
		chans[c].duration = t;
	}
}
static int pitch_steps(Pitch p) { return p.octave * NOTE_COUNT + p.note; }
static Pitch steps_to_pitch(int steps) {
	Pitch p = { 1, 0, 0, -1 };
	while (steps >= NOTE_COUNT) { p.octave = (p.octave + 1) % 4; steps -= NOTE_COUNT; }
	p.note += steps;
	if (p.note <= -1) p.note = 0; else if (p.note >= NOTE_COUNT) p.note = 11;
	if (p.octave <= -1) p.octave = 0; else if (p.octave >= 4) p.octave = 3;
	return p;
}
static float pitch_freq(Pitch p) {
	int note = p.note < 0 ? 0 : p.note > 11 ? 11 : p.note;
	int oct = p.octave < 0 ? 0 : p.octave > 3 ? 3 : p.octave;
	return FREQS[note] * powf(2.0f, (float)(oct - 2));
}
static int pitch_playable(Pitch p, Tune* key) {
	if (p.beats <= 0) return 0;
	if (!key || !key->hasKey) return 1;
	int inScale = 0;
	for (int i = 0; i < key->nscale; i++) if (key->keyScale[i] == p.note) inScale = 1;
	if (!inScale || p.note < 0 || p.note >= SOLFA_COUNT) return 0;
	return key->keyNotes[p.note] > -1 && key->keyNotes[p.note] < NOTE_COUNT;
}
static Pitch to_chromatic(Pitch p, Tune* key) {
	if (!key || !key->hasKey) return p;
	Pitch r = p;
	r.octave = p.octave + (p.note >= SOLFA_COUNT ? 1 : 0);
	r.note = key->keyNotes[(p.note % SOLFA_COUNT + SOLFA_COUNT) % SOLFA_COUNT];
	return r;
}
static void arpeggiate(Pitch* bar, Tune* t) {
	n_arp = 0;
	if (t->hasKey && pitch_playable(bar[0], t))
		for (int i = 0; i < ARPN[t->arp]; i++) {
			Pitch p = { 1, bar[0].note + ARP[t->arp][i], bar[0].octave, -1 };
			cur_arp[n_arp++] = to_chromatic(p, t);
		}
}
static void play_note(Pitch p, int inst, int ch, Tune* key, int beatLen) {
	if (p.beats <= 0) return;
	if (pitch_playable(p, key)) sys_sound(ch, p.beats * beatLen, pitch_freq(to_chromatic(p, key)), 5, inst);
}
static void play_blip(Blip* b, int interrupt, Pitch* pitch, int randomize) {
	if (!b) return;
	music_paused_for_blip = interrupt;
	sfx.active = 1; sfx.blip = b; sfx.pitchIndex = -1; sfx.timer = 0;
	sfx.duration = b->attack + b->decay + b->length + b->release;
	int step = 0;
	if (pitch) step = pitch_steps(*pitch) - pitch_steps(b->a);
	else if (randomize) step = rand() % 6;
	sfx.nfreq = 0;
	if (b->a.beats > 0) sfx.freqs[sfx.nfreq++] = pitch_freq(steps_to_pitch(pitch_steps(b->a) + step));
	if (b->b.beats > 0) sfx.freqs[sfx.nfreq++] = pitch_freq(steps_to_pitch(pitch_steps(b->b) + step));
	if (b->c.beats > 0) sfx.freqs[sfx.nfreq++] = pitch_freq(steps_to_pitch(pitch_steps(b->c) + step));
	sys_sound(0, sfx.duration * 10, sfx.nfreq > 0 ? sfx.freqs[0] : 0, 0, b->instrument);
}
static float sfx_freq_at(int time) {
	Blip* b = sfx.blip;
	float delta;
	int t = time - b->beatDelay; if (t < 0) t = 0;
	if (b->beatTime > 0) delta = (float)t / b->beatTime;
	else delta = t > 0 ? 1e9f : 0;
	float pd = b->doRepeat ? fmodf(delta, (float)sfx.nfreq) : (delta < sfx.nfreq - 1 ? delta : sfx.nfreq - 1);
	sfx.pitchIndex = (int)floorf(pd);
	if (sfx.pitchIndex < 0) sfx.pitchIndex = 0;
	if (sfx.pitchIndex >= sfx.nfreq) sfx.pitchIndex = sfx.nfreq - 1;
	return sfx.freqs[sfx.pitchIndex];
}
static int sfx_volume_at(int time) {
	Blip* b = sfx.blip;
	const int peak = 10;
	int a = b->attack, d = b->decay, l = b->length, r = b->release;
	if (time < a) return (int)floorf(peak * ((float)time / a));
	if (time < a + d) return (int)floorf(peak + (b->sustain - peak) * ((float)(time - a) / d));
	if (time < a + d + l) return b->sustain;
	if (time < a + d + l + r) return (int)floorf(b->sustain * (1 - (float)(time - (a + d + l)) / r));
	return 0;
}
static void update_sfx(int dt) {
	if (dt > 32) dt = 32;
	int playing = 0;
	if (sfx.active) {
		playing = 1;
		sfx.timer += dt;
		if (sfx.timer >= sfx.duration) sfx.timer = sfx.duration;
		if (sfx.nfreq > 0) {
			int prev = sfx.pitchIndex;
			float f = sfx_freq_at(sfx.timer);
			if (prev != sfx.pitchIndex) chans[0].freq = (int)(f * 100);
			chans[0].volume = sfx_volume_at(sfx.timer);
		}
		if (sfx.timer >= sfx.duration) { chans[0].volume = 0; sfx.active = 0; }
	}
	if (music_paused_for_blip && !playing) music_paused_for_blip = 0;
}
static void update_tune(int dt) {
	Tune* t = cur_tune;
	if (!t) return;
	beat16_timer += dt;
	if (mute_timer > 0) mute_timer -= dt;
	if (beat16_timer >= beat16) {
		beat16_timer = 0;
		beat16_index++;
		if (beat16_index >= 16) {
			beat16_index = 0;
			bar_index = (bar_index + 1) % t->nbars;
			if (t->arp != 0 && t->hasKey) arpeggiate(t->har[bar_index], t);
		}
		if (mute_timer <= 0) {
			Pitch a = t->mel[bar_index][beat16_index];
			if (a.beats > 0) sfx.active = 0;
			if (a.blip >= 0 && a.beats > 0) play_blip(&blips[a.blip], 0, &(Pitch){ a.beats, to_chromatic(a, t).note, to_chromatic(a, t).octave, -1 }, 0);
			else play_note(a, t->instA, 0, t, beat16);
			if (t->arp == 0) {
				Pitch b = t->har[bar_index][beat16_index];
				if (b.blip >= 0 && b.beats > 0) play_blip(&blips[b.blip], 0, &(Pitch){ b.beats, to_chromatic(b, t).note, to_chromatic(b, t).octave, -1 }, 0);
				else play_note(b, t->instB, 1, t, beat16);
			} else if (n_arp > 0) {
				Pitch ap = cur_arp[beat16_index % n_arp];
				if (ap.beats > 0) play_note(ap, t->instB, 1, NULL, beat16);
			}
		}
	}
}
static void sound_update(int dt) {
	update_sfx(dt);
	if (!tune_paused && !music_paused_for_blip) update_tune(dt);
}
static void play_tune(int ti) {
	if (ti < 0 || ti >= ntunes || tunes[ti].nbars == 0) { cur_tune = NULL; return; }
	cur_tune = &tunes[ti];
	beat16_timer = 0; beat16_index = -1; bar_index = 0;
	beat16 = TEMPOS[cur_tune->tempo & 3];
	if (cur_tune->arp != 0 && cur_tune->hasKey) arpeggiate(cur_tune->har[0], cur_tune);
}
static void stop_tune(void) { cur_tune = NULL; }
// state.tune handling (room enter, {tune})
static void set_tune(int ti) {
	if (ti < 0) { cur_tune_id = -1; stop_tune(); }
	else if (ti != cur_tune_id) { cur_tune_id = ti; play_tune(ti); }
}

// synth (audio thread): 2 pulse channels, phase accumulators, Bitsy's 0.15 max gain
static uint32_t phase[2];
static int synth_volume = 100;
void bitsy_set_synth_volume(int percent) { synth_volume = percent; }
void bitsy_audio_mix(int16_t* out, int frames, int rate) {
	for (int c = 0; c < 2; c++) {
		int vol = chans[c].volume, f = chans[c].freq, pulse = chans[c].pulse;
		if (vol <= 0 || f <= 0) continue;
		if (vol > 15) vol = 15;
		// amplitude: volume/15 * 0.15 of full scale
		int amp = (int)((int64_t)vol * 4915 * synth_volume / (15 * 100));
		uint32_t inc = (uint32_t)(((uint64_t)f << 32) / ((uint64_t)rate * 100));
		uint32_t thr = pulse == 0 ? 0xE0000000u : pulse == 1 ? 0xC0000000u : 0x80000000u; // high for 1/8, 1/4, 1/2
		uint32_t ph = phase[c];
		for (int i = 0; i < frames; i++) {
			int s = ph >= thr ? amp : -amp;
			int l = out[i * 2] + s, r = out[i * 2 + 1] + s;
			out[i * 2] = l > 32767 ? 32767 : l < -32768 ? -32768 : l;
			out[i * 2 + 1] = r > 32767 ? 32767 : r < -32768 ? -32768 : r;
			ph += inc;
		}
		phase[c] = ph;
	}
}

// ---------------------------------------------------------------------------------------------
// palette state (8.x keeps a system palette that transitions/{pal} change)
static Rgb cur_colors[MAXCOL]; static int ncur_colors;
static const Rgb DEFAULT_PAL[3] = { { 0, 0, 0 }, { 255, 255, 255 }, { 255, 255, 255 } };
static void set_colors(const Rgb* c, int n) {
	if (n > MAXCOL) n = MAXCOL;
	memcpy(cur_colors, c, sizeof(Rgb) * n);
	ncur_colors = n;
}
static void set_palette_idx(int p) {
	if (p >= 0 && p < npals) set_colors(pals[p].c, pals[p].n);
	else set_colors(DEFAULT_PAL, 3);
}
static Rgb color_at(int idx) {
	Rgb black = { 0, 0, 0 };
	if (idx >= 0 && idx < ncur_colors) return cur_colors[idx];
	if (!v8) return idx == 0 ? black : (Rgb){ 255, 255, 255 };
	return black;
}

// ---------------------------------------------------------------------------------------------
// dialog buffer
enum { FX_WVY = 1, FX_SHK = 2 };
enum { CK_GLYPH, CK_ACTION, CK_PAGEBREAK, CK_DRAWING };
enum { DS_TILE, DS_SPRITE, DS_ITEM };
enum { COL_DEFAULT = -1, COL_RBW = -2 };
#define MAXPAGES 256
#define MAXROWCH 128
typedef struct { uint16_t cp; uint8_t kind, fx, fired; int8_t color; int16_t action; uint8_t dsrc; } DChar; // drawing: cp = index, dsrc = DS_*
typedef struct { DChar c[2][MAXROWCH]; int len[2]; int rows; } Page;
static Page* pages; static int npages;
static int page_i, row_i, char_i;
static int next_char_timer, ready_to_continue, dialog_active, after_manual_pb;
static float effect_time;
static int centered;
// dialog.js GetPixelsPerRow: (104 - 2 * 4) * text scale
static int pixels_per_row(void) { return txt_lorez ? 96 : 192; }
// effect stack (name, parameter)
static struct { char name[8]; int param; } fxstack[32]; static int nfx;

// deferred actions
enum { A_EXIT, A_END, A_PAL, A_AVA, A_TUNE, A_BLIP };
typedef struct { int type; int target; int x, y; char fx[16]; } Action;
static Action actions[256]; static int nactions;

static void db_reset(void) {
	if (!pages) pages = malloc(sizeof(Page) * MAXPAGES);
	npages = 1;
	memset(&pages[0], 0, sizeof(Page));
	pages[0].rows = 1;
	page_i = row_i = char_i = 0;
	ready_to_continue = 0;
	nfx = 0;
	dialog_active = 0;
	after_manual_pb = 0;
	next_char_timer = 0;
	nactions = 0;
}
static int fx_has(const char* n) { for (int i = 0; i < nfx; i++) if (!strcmp(fxstack[i].name, n)) return 1; return 0; }
static void fx_push(const char* n, int param) { if (nfx < 32) { snprintf(fxstack[nfx].name, 8, "%s", n); fxstack[nfx].param = param; nfx++; } }
static void fx_pop(const char* n, int last) {
	int k = -1;
	for (int i = 0; i < nfx; i++) if (!strcmp(fxstack[i].name, n)) { k = i; if (!last) break; }
	if (k < 0) return;
	memmove(&fxstack[k], &fxstack[k + 1], sizeof(fxstack[0]) * (nfx - k - 1));
	nfx--;
}
static void fx_toggle(const char* n) { if (fx_has(n)) fx_pop(n, v8); else fx_push(n, 0); }
static void cur_fx(uint8_t* fx, int8_t* color) {
	*fx = 0; *color = COL_DEFAULT;
	for (int i = 0; i < nfx; i++) {
		const char* n = fxstack[i].name;
		if (!strcmp(n, "wvy")) *fx |= FX_WVY;
		else if (!strcmp(n, "shk")) *fx |= FX_SHK;
		else if (!strcmp(n, "rbw")) *color = COL_RBW;
		else if (!strcmp(n, "clr1")) *color = 0;
		else if (!strcmp(n, "clr2")) *color = 1;
		else if (!strcmp(n, "clr3")) *color = 2;
		else if (!strcmp(n, "clr")) *color = fxstack[i].param;
	}
}

static int dchar_spacing(const DChar* d) {
	if (d->kind == CK_GLYPH) return glyph(d->cp)->spacing;
	if (d->kind == CK_DRAWING) return 8; // DialogDrawingChar: 8x8, spacing 8
	return 0;
}
static int row_width(int p, int r) {
	int w = 0;
	for (int k = 0; k < pages[p].len[r]; k++) w += dchar_spacing(&pages[p].c[r][k]);
	return w;
}
static int utf8_next(const char** s) {
	const unsigned char* p = (const unsigned char*)*s;
	int c = *p++;
	if (c >= 0xC0 && (*p & 0xC0) == 0x80) {
		if (c < 0xE0) { c = ((c & 0x1F) << 6) | (*p++ & 0x3F); }
		else if (c < 0xF0) { c = ((c & 0x0F) << 12) | ((p[0] & 0x3F) << 6) | (p[1] & 0x3F); p += 2; }
		else { c = ((c & 0x07) << 18) | ((p[0] & 0x3F) << 12) | ((p[1] & 0x3F) << 6) | (p[2] & 0x3F); p += 3; }
	}
	*s = (const char*)p;
	return c;
}
// Arabic contextual forms (dialog.js ArabicHandler, applied per word before layout)
static const uint16_t AR_FORMS[46][4] = { // 0x0621..0x064E: isolated, final, initial, middle (dialog.js)
	{ 0xFE80, 0xFE80, 0xFE80, 0xFE80 }, { 0xFE81, 0xFE82, 0xFE81, 0xFE82 }, { 0xFE83, 0xFE84, 0xFE83, 0xFE84 },
	{ 0xFE85, 0xFE86, 0xFE85, 0xFE86 }, { 0xFE87, 0xFE88, 0xFE87, 0xFE88 }, { 0xFE89, 0xFE8A, 0xFE8B, 0xFE8C },
	{ 0xFE8D, 0xFE8E, 0xFE8D, 0xFE8E }, { 0xFE8F, 0xFE90, 0xFE91, 0xFE92 }, { 0xFE93, 0xFE94, 0xFE93, 0xFE94 },
	{ 0xFE95, 0xFE96, 0xFE97, 0xFE98 }, { 0xFE99, 0xFE9A, 0xFE9B, 0xFE9C }, { 0xFE9D, 0xFE9E, 0xFE9F, 0xFEA0 },
	{ 0xFEA1, 0xFEA2, 0xFEA3, 0xFEA4 }, { 0xFEA5, 0xFEA6, 0xFEA7, 0xFEA8 }, { 0xFEA9, 0xFEAA, 0xFEA9, 0xFEAA },
	{ 0xFEAB, 0xFEAC, 0xFEAB, 0xFEAC }, { 0xFEAD, 0xFEAE, 0xFEAD, 0xFEAE }, { 0xFEAF, 0xFEB0, 0xFEAF, 0xFEB0 },
	{ 0xFEB1, 0xFEB2, 0xFEB3, 0xFEB4 }, { 0xFEB5, 0xFEB6, 0xFEB7, 0xFEB8 }, { 0xFEB9, 0xFEBA, 0xFEBB, 0xFEBC },
	{ 0xFEBD, 0xFEBE, 0xFEBF, 0xFEC0 }, { 0xFEC1, 0xFEC2, 0xFEC3, 0xFEC4 }, { 0xFEC5, 0xFEC6, 0xFEC7, 0xFEC8 },
	{ 0xFEC9, 0xFECA, 0xFECB, 0xFECC }, { 0xFECD, 0xFECE, 0xFECF, 0xFED0 }, { 0x0000, 0x0000, 0x0000, 0x0000 },
	{ 0x0000, 0x0000, 0x0000, 0x0000 }, { 0x0000, 0x0000, 0x0000, 0x0000 }, { 0x0000, 0x0000, 0x0000, 0x0000 },
	{ 0x0000, 0x0000, 0x0000, 0x0000 }, { 0x0640, 0x0640, 0x0640, 0x0640 }, { 0xFED1, 0xFED2, 0xFED3, 0xFED4 },
	{ 0xFED5, 0xFED6, 0xFED7, 0xFED8 }, { 0xFED9, 0xFEDA, 0xFEDB, 0xFEDC }, { 0xFEDD, 0xFEDE, 0xFEDF, 0xFEE0 },
	{ 0xFEE1, 0xFEE2, 0xFEE3, 0xFEE4 }, { 0xFEE5, 0xFEE6, 0xFEE7, 0xFEE8 }, { 0xFEE9, 0xFEEA, 0xFEEB, 0xFEEC },
	{ 0xFEED, 0xFEEE, 0xFEED, 0xFEEE }, { 0xFEEF, 0xFEF0, 0xFBE8, 0xFBE9 }, { 0xFEF1, 0xFEF2, 0xFEF3, 0xFEF4 },
	{ 0xFEF5, 0xFEF6, 0xFEF5, 0xFEF6 }, { 0xFEF7, 0xFEF8, 0xFEF7, 0xFEF8 }, { 0xFEF9, 0xFEFA, 0xFEF9, 0xFEFA },
	{ 0xFEFB, 0xFEFC, 0xFEFB, 0xFEFC },
};
static const uint16_t AR_DISCONNECTED[] = { 0x0621, 0x0622, 0x0623, 0x0624, 0x0625, 0x0627, 0x062f, 0x0630, 0x0631, 0x0632, 0x0648, 0x0649, 0x064b, 0x064c, 0x064d, 0x064e };

static int is_arabic(int c) { return c >= 0x0621 && c <= 0x064E; }
static int ar_disconnected(int c) {
	for (unsigned i = 0; i < sizeof AR_DISCONNECTED / sizeof AR_DISCONNECTED[0]; i++) if (AR_DISCONNECTED[i] == c) return 1;
	return 0;
}
static int shape_arabic(const int* w, int n, int* out) {
	int k = 0;
	for (int i = 0; i < n; i++) {
		int c = w[i];
		if (!is_arabic(c)) { out[k++] = c; continue; }
		int prev = i - 1 >= 0 && is_arabic(w[i - 1]) && !ar_disconnected(w[i - 1]);
		int next = i + 1 < n && is_arabic(w[i + 1]) && !ar_disconnected(c);
		int form = !prev && !next ? 0 : prev && !next ? 1 : !prev && next ? 2 : 3;
		if (c == 0x0644 && next) { // lam + alef ligatures
			int nc = w[i + 1], sp = nc == 0x0622 ? 0x064B : nc == 0x0623 ? 0x064C : nc == 0x0625 ? 0x064D : nc == 0x0627 ? 0x064E : 0;
			if (sp) { out[k++] = AR_FORMS[sp - 0x0621][form]; i++; continue; }
		}
		out[k++] = form == 0 ? c : AR_FORMS[c - 0x0621][form];
	}
	return k;
}
#define MAXWORD 256
// one space separated word as code points (shaped when it has Arabic letters)
static int word_cps(const char* s, int n, int* out) {
	int tmp[MAXWORD], k = 0, ar = 0;
	const char* e = s + n;
	while (s < e && k < MAXWORD) { tmp[k] = utf8_next(&s); ar |= is_arabic(tmp[k]); k++; }
	if (ar) return shape_arabic(tmp, k, out);
	memcpy(out, tmp, sizeof(int) * k);
	return k;
}
static int cps_width(const int* w, int n) {
	int x = 0;
	for (int i = 0; i < n; i++) x += glyph(w[i])->spacing;
	return x;
}
static DChar* push_char(int p, int r) {
	if (pages[p].len[r] >= MAXROWCH) return NULL;
	DChar* d = &pages[p].c[r][pages[p].len[r]++];
	memset(d, 0, sizeof *d);
	d->action = -1;
	return d;
}
static void add_word(int p, int r, const int* w, int n) {
	uint8_t fx; int8_t col;
	cur_fx(&fx, &col);
	for (int i = 0; i < n; i++) {
		DChar* d = push_char(p, r);
		if (d) { d->cp = w[i]; d->kind = CK_GLYPH; d->fx = fx; d->color = col; }
	}
}
static int new_page(void) {
	if (npages >= MAXPAGES) return npages - 1;
	memset(&pages[npages], 0, sizeof(Page));
	pages[npages].rows = 1;
	return npages++;
}
static void db_add_text(const char* str) {
	int p = npages - 1, r = pages[p].rows - 1;
	const char* s = str;
	int first = 1;
	static const int space = ' ';
	int w[MAXWORD];
	for (;;) {
		const char* sp = strchr(s, ' ');
		int n = word_cps(s, sp ? (int)(sp - s) : (int)strlen(s), w);
		int spw = first ? 0 : glyph(' ')->spacing;
		int wordLength = spw + cps_width(w, n);
		int rowLength = row_width(p, r);
		if (after_manual_pb) {
			p = new_page(); r = 0;
			add_word(p, r, w, n);
			after_manual_pb = 0;
		} else if (rowLength + wordLength <= pixels_per_row() || rowLength <= 0) {
			if (!first) add_word(p, r, &space, 1);
			add_word(p, r, w, n);
		} else if (r == 0) {
			pages[p].rows = 2; r = 1;
			add_word(p, r, w, n);
		} else {
			p = new_page(); r = 0;
			add_word(p, r, w, n);
		}
		first = 0;
		if (!sp) break;
		s = sp + 1;
	}
	// drop an empty last row / page
	Page* lp = &pages[npages - 1];
	if (lp->len[lp->rows - 1] == 0) lp->rows--;
	if (lp->rows == 0) { if (npages > 1) npages--; else lp->rows = 1; }
	dialog_active = 1;
}
// dialog.js AddDrawing: an 8x8 drawing (frame 0) laid out like one 8 px wide character
static void db_add_drawing(int src, int idx) {
	int p = npages - 1, r = pages[p].rows - 1;
	int rowLength = row_width(p, r);
	if (after_manual_pb) { p = new_page(); r = 0; after_manual_pb = 0; }
	else if (rowLength + 8 <= pixels_per_row() || rowLength <= 0) {}
	else if (r == 0) { pages[p].rows = 2; r = 1; }
	else { p = new_page(); r = 0; }
	DChar* d = push_char(p, r);
	if (d) { d->kind = CK_DRAWING; d->cp = idx; d->dsrc = src; cur_fx(&d->fx, &d->color); }
	dialog_active = 1;
}
static void db_add_linebreak(void) {
	Page* lp = &pages[npages - 1];
	if (lp->rows <= 1) { lp->rows = 2; lp->len[1] = 0; }
	else new_page();
	dialog_active = 1;
}
static void db_add_pagebreak(void) {
	if (after_manual_pb) { new_page(); after_manual_pb = 0; }
	Page* lp = &pages[npages - 1];
	DChar* d = push_char(npages - 1, lp->rows - 1);
	if (d) d->kind = CK_PAGEBREAK;
	after_manual_pb = 1;
	dialog_active = 1;
}
static void db_add_action(Action a) {
	if (nactions >= 256) return;
	actions[nactions] = a;
	Page* lp = &pages[npages - 1];
	DChar* d = push_char(npages - 1, lp->rows - 1);
	if (d) { d->kind = CK_ACTION; d->action = nactions; }
	nactions++;
}
static int cur_char_count(void) { return pages[page_i].len[row_i]; }
static DChar* cur_char(void) {
	if (char_i < 0 || char_i >= cur_char_count()) return NULL;
	return &pages[page_i].c[row_i][char_i];
}

static void run_action(int a);
// fire actions on the current page up to the cursor
static void fire_upto_cursor(void) {
	Page* pg = &pages[page_i];
	for (int r = 0; r <= row_i && r < pg->rows; r++) {
		int n = r < row_i ? pg->len[r] : char_i + 1;
		if (n > pg->len[r]) n = pg->len[r];
		for (int c = 0; c < n; c++) {
			DChar* d = &pg->c[r][c];
			if (d->kind == CK_ACTION && !d->fired) { d->fired = 1; run_action(d->action); }
		}
	}
}
static void fire_rest_of_page(void) {
	Page* pg = &pages[page_i];
	for (int r = 0; r < pg->rows; r++)
		for (int c = 0; c < pg->len[r]; c++) {
			DChar* d = &pg->c[r][c];
			if (d->kind == CK_ACTION && !d->fired) { d->fired = 1; run_action(d->action); }
		}
}
static void db_next_char(void) {
	next_char_timer = 0;
	if (char_i + 1 < cur_char_count()) char_i++;
	else if (row_i + 1 < pages[page_i].rows) { row_i++; char_i = 0; }
	else ready_to_continue = 1;
	DChar* d = cur_char();
	if (d && d->kind == CK_PAGEBREAK) ready_to_continue = 1;
	fire_upto_cursor();
}
static void db_update(int dt) {
	if (ready_to_continue) return;
	next_char_timer += dt;
	if (next_char_timer > 50) db_next_char();
}
static void db_skip(void) {
	if (v8) {
		int guard = 0;
		while (!ready_to_continue && guard++ < 10000) db_next_char();
		return;
	}
	row_i = pages[page_i].rows - 1;
	char_i = cur_char_count() - 1;
	if (char_i < 0) char_i = 0;
	ready_to_continue = 1;
}
// returns 1 if more dialog
static int db_continue(void) {
	DChar* d = cur_char();
	if (d && d->kind == CK_PAGEBREAK) fire_rest_of_page();
	if (page_i + 1 < npages) {
		ready_to_continue = 0;
		page_i++; row_i = 0; char_i = 0;
		fire_upto_cursor();
		DChar* f = cur_char();
		if (f && f->kind == CK_PAGEBREAK) ready_to_continue = 1;
		return 1;
	}
	dialog_active = 0;
	return 0;
}
static int db_has_visible(void) {
	for (int p = 0; p < npages; p++)
		for (int r = 0; r < pages[p].rows; r++)
			for (int c = 0; c < pages[p].len[r]; c++) if (pages[p].c[r][c].kind != CK_ACTION) return 1;
	return 0;
}

// ---------------------------------------------------------------------------------------------
// evaluation
static int truthy(Value v) {
	if (v8) return (v.t == V_BOOL || v.t == V_NUM) ? v.n != 0 : v.t == V_STR ? v.s[0] != 0 : 0;
	return (v.t == V_BOOL || v.t == V_NUM) && v.n == 1; // 6.x: val == true
}
static double num(Value v) {
	if (v.t == V_NUM || v.t == V_BOOL) return v.n;
	if (v.t == V_STR) { double d; return parse_number(v.s, &d) ? d : NAN; }
	return 0;
}
static int strict_eq(Value a, Value b) {
	if (a.t != b.t) return 0;
	if (a.t == V_NULL) return 1;
	if (a.t == V_STR) return !strcmp(a.s, b.s);
	return a.n == b.n;
}
static const char* to_str(Value v) {
	static char buf[8][64]; static int k;
	char* b = buf[k++ & 7];
	switch (v.t) {
	case V_NULL: return "null";
	case V_BOOL: return v.n ? "true" : "false";
	case V_STR: return v.s;
	default:
		if (v.n == (long long)v.n) snprintf(b, 64, "%lld", (long long)v.n);
		else snprintf(b, 64, "%g", v.n);
		return b;
	}
}

// the object whose script is running (Bitsy's objectContext: exits and endings, property "locked")
static Value* cur_obj_locked;
static Drawing* drawing_at(int src, int i) { return src == DS_TILE ? &tiles[i] : src == DS_SPRITE ? &sprites[i].d : &items[i]; }
// drwt / drws / drwi: a name first, else an id (script.js drawTileFunc...)
static int find_drawing(int src, const char* key) {
	int n = src == DS_TILE ? ntiles : src == DS_SPRITE ? nsprites : nitems;
	for (int i = 0; i < n; i++) { const char* nm = drawing_at(src, i)->name; if (nm && !strcmp(nm, key)) return i; }
	for (int i = 0; i < n; i++) { const char* id = drawing_at(src, i)->id; if (id && !strcmp(id, key)) return i; }
	return -1;
}
static Value eval(Node* n);
static Value eval_func(Node* n) {
	Value args[8]; int na = 0;
	if (v8 && !strcmp(n->name, "property")) {
		// script.js: the first argument must be a bare symbol (its name is used, not its value);
		// only existing properties of the running object can be read or set
		Node* a0 = n->first;
		if (!a0 || a0->type != N_VAR) return vnull();
		for (Node* a = a0->next; a && na < 8; a = a->next) args[na++] = eval(a);
		Value* slot = (cur_obj_locked && !strcmp(a0->name, "locked")) ? cur_obj_locked : NULL;
		if (!slot) return vnull();
		if (na > 0) *slot = args[0];
		return *slot;
	}
	for (Node* a = n->first; a && na < 8; a = a->next) args[na++] = eval(a);
	const char* f = n->name;
	if (!strcmp(f, "print") || !strcmp(f, "say")) { if (na > 0 && args[0].t != V_NULL) db_add_text(to_str(args[0])); }
	else if (!strcmp(f, "br")) db_add_linebreak();
	else if (!strcmp(f, "pg")) db_add_pagebreak();
	else if (!strcmp(f, "rbw") || !strcmp(f, "clr1") || !strcmp(f, "clr2") || !strcmp(f, "clr3") || !strcmp(f, "wvy") || !strcmp(f, "shk"))
		fx_toggle(f);
	else if (f[0] == '/' && (!strcmp(f + 1, "rbw") || !strcmp(f + 1, "wvy") || !strcmp(f + 1, "shk") || !strcmp(f + 1, "clr"))) {
		if (fx_has(f + 1)) fx_pop(f + 1, 1);
	}
	else if (!strcmp(f, "clr")) fx_push("clr", na > 0 ? (int)num(args[0]) : 0);
	else if (!strcmp(f, "_debugOnlyPrintFont") || !strcmp(f, "debugOnlyPrintFont")) {
		// script.js printFontFunc: every character of the font, each followed by a space
		int n = 0;
		for (int i = 0; i < nglyphs; i++) if (glyphs[i].data) n++;
		char* t = aalloc(n * 5 + 1);
		if (t) {
			char* o = t;
			for (int c = 0; c < nglyphs; c++) {
				if (!glyphs[c].data || c == 0) continue; // NUL cannot travel in a C string
				if (c < 0x80) *o++ = c;
				else if (c < 0x800) { *o++ = 0xC0 | (c >> 6); *o++ = 0x80 | (c & 63); }
				else { *o++ = 0xE0 | (c >> 12); *o++ = 0x80 | ((c >> 6) & 63); *o++ = 0x80 | (c & 63); }
				*o++ = ' ';
			}
			*o = 0;
			db_add_text(t);
		}
	}
	else if (!strcmp(f, "drwt") || !strcmp(f, "printTile") || !strcmp(f, "drws") || !strcmp(f, "printSprite")
	         || !strcmp(f, "drwi") || !strcmp(f, "printItem")) {
		int src = (!strcmp(f, "drwt") || !strcmp(f, "printTile")) ? DS_TILE
		        : (!strcmp(f, "drws") || !strcmp(f, "printSprite")) ? DS_SPRITE : DS_ITEM;
		int i = na > 0 ? find_drawing(src, to_str(args[0])) : -1;
		if (i >= 0) db_add_drawing(src, i);
	}
	else if (!strcmp(f, "item")) {
		int it = na > 0 ? find_item(to_str(args[0])) : -1;
		if (it < 0 || player_idx < 0) return vnum(0);
		if (na > 1) { int c = (int)num(args[1]); sprites[player_idx].inv[it] = c < 0 ? 0 : c; }
		return vnum(sprites[player_idx].inv[it]);
	} else if (v8 && !strcmp(f, "exit")) {
		Action a = { A_EXIT, -1, -1, -1, "" };
		if (na >= 1) a.target = find_room_or_name(to_str(args[0]));
		if (na >= 3) { a.x = (int)num(args[1]); a.y = (int)num(args[2]); }
		if (na >= 4) snprintf(a.fx, sizeof a.fx, "%s", to_str(args[3]));
		db_add_action(a);
	} else if (v8 && !strcmp(f, "end")) { Action a = { A_END }; db_add_action(a); }
	else if (v8 && !strcmp(f, "pal") && na > 0) {
		Action a = { A_PAL }; a.target = find_pal(to_str(args[0]));
		if (a.target < 0) for (int i = 0; i < npals; i++) if (pals[i].name && !strcmp(pals[i].name, to_str(args[0]))) a.target = i;
		db_add_action(a);
	} else if (v8 && !strcmp(f, "ava") && na > 0) {
		Action a = { A_AVA }; a.target = find_sprite(to_str(args[0]));
		if (a.target < 0) for (int i = 0; i < nsprites; i++) if (sprites[i].name && !strcmp(sprites[i].name, to_str(args[0]))) a.target = i;
		db_add_action(a);
	} else if (v8 && !strcmp(f, "tune") && na > 0) {
		Action a = { A_TUNE }; const char* id = to_str(args[0]);
		a.target = !strcmp(id, "0") ? -1 : find_tune(id);
		if (a.target < 0 && strcmp(id, "0")) for (int i = 0; i < ntunes; i++) if (tunes[i].name && !strcmp(tunes[i].name, id)) a.target = i;
		db_add_action(a);
	} else if (v8 && !strcmp(f, "blip") && na > 0) {
		Action a = { A_BLIP }; a.target = find_blip(to_str(args[0]));
		if (a.target < 0) for (int i = 0; i < nblips; i++) if (blips[i].name && !strcmp(blips[i].name, to_str(args[0]))) a.target = i;
		db_add_action(a);
	}
	return vnull();
}
static Value eval(Node* n) {
	if (!n) return vnull();
	switch (n->type) {
	case N_BLOCK: {
		Value last = vnull();
		for (Node* c = n->first; c; c = c->next) last = eval(c);
		return last;
	}
	case N_FUNC: return eval_func(n);
	case N_LIT: return n->lit;
	case N_VAR: return get_var(n->name);
	case N_ELSE: return vbool(1);
	case N_IF:
		for (int i = 0; i < n->n; i++)
			if (truthy(eval(n->conds[i]))) return eval(n->results[i]);
		return vnull();
	case N_SEQ: {
		if (n->n == 0) return vnull();
		Value v = eval(n->results[n->idx]);
		if (n->idx + 1 < n->n) n->idx++;
		return v;
	}
	case N_CYCLE: {
		if (n->n == 0) return vnull();
		Value v = eval(n->results[n->idx]);
		n->idx = (n->idx + 1) % n->n;
		return v;
	}
	case N_SHUFFLE: {
		if (n->n == 0) return vnull();
		if (!n->order) n->order = aalloc(sizeof(int) * n->n);
		if (n->norder == 0 || n->idx >= n->norder) {
			for (int i = 0; i < n->n; i++) n->order[i] = i;
			for (int i = n->n - 1; i > 0; i--) { int j = rand() % (i + 1); int t = n->order[i]; n->order[i] = n->order[j]; n->order[j] = t; }
			n->norder = n->n; n->idx = 0;
		}
		return eval(n->results[n->order[n->idx++]]);
	}
	case N_EXP: {
		const char* op = n->name;
		if (!strcmp(op, "=")) {
			if (!n->left || n->left->type != N_VAR) return vnull();
			Value r = eval(n->right);
			set_var(n->left->name, r);
			return get_var(n->left->name);
		}
		Value r = eval(n->right), l = eval(n->left);
		if (!strcmp(op, "==")) return vbool(strict_eq(l, r));
		if (!strcmp(op, ">")) return vbool(num(l) > num(r));
		if (!strcmp(op, "<")) return vbool(num(l) < num(r));
		if (!strcmp(op, ">=")) return vbool(num(l) >= num(r));
		if (!strcmp(op, "<=")) return vbool(num(l) <= num(r));
		if (!strcmp(op, "+")) {
			if (l.t == V_STR || r.t == V_STR) {
				const char *a = to_str(l), *b = to_str(r);
				char* s = aalloc(strlen(a) + strlen(b) + 1);
				if (s) { strcpy(s, a); strcat(s, b); return vstr(s); }
				return vnull();
			}
			return vnum(num(l) + num(r));
		}
		if (!strcmp(op, "-")) return vnum(num(l) - num(r));
		if (!strcmp(op, "*")) return vnum(num(l) * num(r));
		if (!strcmp(op, "/")) return vnum(num(l) / num(r));
		return vnull();
	}
	}
	return vnull();
}

// ---------------------------------------------------------------------------------------------
// transitions (8.x exit effects): 128x128 colour-index images, one step every 125 ms
enum { TR_NONE, TR_FADE_W, TR_FADE_B, TR_WAVE, TR_TUNNEL, TR_SLIDE_U, TR_SLIDE_D, TR_SLIDE_L, TR_SLIDE_R };
static struct {
	int active, effect, step, steps, time;
	uint8_t* start; uint8_t* end;
	Rgb spal[MAXCOL], epal[MAXCOL]; int sn, en;
	int scx, scy, ecx, ecy;
	int destRoom, dx, dy;
} tr;
static int transition_effect(const char* n) {
	if (!n || !n[0]) return TR_NONE;
	if (!strcmp(n, "fade_w")) return TR_FADE_W;
	if (!strcmp(n, "fade_b")) return TR_FADE_B;
	if (!strcmp(n, "wave")) return TR_WAVE;
	if (!strcmp(n, "tunnel")) return TR_TUNNEL;
	if (!strcmp(n, "slide_u")) return TR_SLIDE_U;
	if (!strcmp(n, "slide_d")) return TR_SLIDE_D;
	if (!strcmp(n, "slide_l")) return TR_SLIDE_L;
	if (!strcmp(n, "slide_r")) return TR_SLIDE_R;
	return TR_NONE;
}
static int anim_tick;
static void draw_index_tile(uint8_t* img, const Drawing* d, int tx, int ty) {
	int f = d->nframes > 1 ? anim_tick % d->nframes : 0;
	for (int y = 0; y < 8; y++)
		for (int x = 0; x < 8; x++)
			img[(ty * 8 + y) * 128 + tx * 8 + x] = (d->frames[f].rows[y] & (0x80 >> x)) ? d->col : 0;
}
static void room_index_image(uint8_t* img, int room, int with_player) {
	memset(img, 0, 128 * 128);
	Room* r = &rooms[room];
	for (int y = 0; y < 16; y++)
		for (int x = 0; x < 16; x++)
			if (r->tiles[y][x] >= 0) draw_index_tile(img, &tiles[r->tiles[y][x]], x, y);
	for (int k = 0; k < r->nitems; k++) draw_index_tile(img, &items[r->items[k].item], r->items[k].x, r->items[k].y);
	for (int i = 0; i < nsprites; i++) {
		if (i == player_idx && !with_player) continue;
		Sprite* s = &sprites[i];
		if (s->room == room && s->x >= 0 && s->x < 16 && s->y >= 0 && s->y < 16) draw_index_tile(img, &s->d, s->x, s->y);
	}
}
static void room_pal(int room, Rgb* out, int* n) {
	int p = rooms[room].palIdx;
	if (p >= 0) { memcpy(out, pals[p].c, sizeof(Rgb) * pals[p].n); *n = pals[p].n; }
	else { memcpy(out, DEFAULT_PAL, sizeof DEFAULT_PAL); *n = 3; }
}
static void begin_transition(int effect, int destRoom, int dx, int dy) {
	Sprite* p = &sprites[player_idx];
	int showStart = effect == TR_WAVE || effect == TR_TUNNEL;
	if (!tr.start) { tr.start = malloc(128 * 128); tr.end = malloc(128 * 128); }
	int sr = p->room, sx = p->x, sy = p->y;
	room_index_image(tr.start, sr, showStart);
	room_pal(sr, tr.spal, &tr.sn);
	int orr = p->room, ox = p->x, oy = p->y;
	p->room = destRoom; p->x = dx; p->y = dy;
	room_index_image(tr.end, destRoom, 1);
	room_pal(destRoom, tr.epal, &tr.en);
	(void)orr; (void)ox; (void)oy;
	tr.scx = sx * 8 + 4; tr.scy = sy * 8 + 4; tr.ecx = dx * 8 + 4; tr.ecy = dy * 8 + 4;
	tr.effect = effect;
	tr.steps = (effect == TR_FADE_W || effect == TR_FADE_B) ? 6 : (effect == TR_WAVE || effect == TR_TUNNEL) ? 12 : 8;
	tr.step = 0; tr.time = 0; tr.active = 1;
	tr.destRoom = destRoom; tr.dx = dx; tr.dy = dy;
}
static Rgb lerp(Rgb a, Rgb b, float t) {
	Rgb r = { (int)(a.r + (b.r - a.r) * t), (int)(a.g + (b.g - a.g) * t), (int)(a.b + (b.b - a.b) * t) };
	return r;
}
static int tr_pixel(int x, int y, float d) {
	switch (tr.effect) {
	case TR_FADE_W: case TR_FADE_B: return d < 0.5f ? tr.start[y * 128 + x] : tr.end[y * 128 + x];
	case TR_WAVE: {
		float wd = d < 0.5f ? d / 0.5f : 1 - ((d - 0.5f) / 0.5f);
		float off = y + wd * wd * 0.2f * 128;
		float size = 2 + 14 * wd;
		int px = x + (int)floorf(sinf(off / 4) * size);
		if (px < 0) px += 128; else if (px >= 128) px -= 128;
		return (d < 0.5f ? tr.start : tr.end)[y * 128 + px];
	}
	case TR_TUNNEL: {
		if (d <= 0.4f) {
			float td = 1 - d / 0.4f; float xd = tr.scx - x, yd = tr.scy - y;
			return sqrtf(xd * xd + yd * yd) > 128 * td ? 0 : tr.start[y * 128 + x];
		} else if (d <= 0.6f) return 0;
		float td = (d - 0.6f) / 0.4f; float xd = tr.ecx - x, yd = tr.ecy - y;
		return sqrtf(xd * xd + yd * yd) > 128 * td ? 0 : tr.end[y * 128 + x];
	}
	case TR_SLIDE_U: { int sy = y - (int)floorf(128 * d); return sy >= 0 ? tr.start[sy * 128 + x] : tr.end[(sy + 128) * 128 + x]; }
	case TR_SLIDE_D: { int sy = y + (int)floorf(128 * d); return sy < 128 ? tr.start[sy * 128 + x] : tr.end[(sy - 128) * 128 + x]; }
	case TR_SLIDE_L: { int sx = x - (int)floorf(128 * d); return sx >= 0 ? tr.start[y * 128 + sx] : tr.end[y * 128 + sx + 128]; }
	case TR_SLIDE_R: { int sx = x + (int)floorf(128 * d); return sx < 128 ? tr.start[y * 128 + sx] : tr.end[y * 128 + sx - 128]; }
	}
	return 0;
}
static void tr_palette(float d) {
	Rgb c[MAXCOL]; int n;
	Rgb white = { 255, 255, 255 }, black = { 0, 0, 0 };
	switch (tr.effect) {
	case TR_FADE_W: case TR_FADE_B: {
		Rgb t = tr.effect == TR_FADE_W ? white : black;
		if (d < 0.5f) { n = tr.sn; for (int i = 0; i < n; i++) c[i] = lerp(tr.spal[i], t, d / 0.5f); }
		else { n = tr.en; for (int i = 0; i < n; i++) c[i] = lerp(t, tr.epal[i], (d - 0.5f) / 0.5f); }
		break;
	}
	case TR_WAVE: case TR_TUNNEL:
		if (d < 0.5f) { n = tr.sn; memcpy(c, tr.spal, sizeof(Rgb) * n); } else { n = tr.en; memcpy(c, tr.epal, sizeof(Rgb) * n); }
		break;
	default: {
		n = tr.sn > tr.en ? tr.sn : tr.en;
		for (int i = 0; i < n; i++) {
			Rgb a = i < tr.sn ? tr.spal[i] : tr.spal[tr.sn - 1], b = i < tr.en ? tr.epal[i] : tr.epal[tr.en - 1];
			c[i] = lerp(a, b, d);
		}
	}
	}
	set_colors(c, n);
}

// ---------------------------------------------------------------------------------------------
// game state
static int is_narrating, is_ending, game_over;
static int anim_counter;
static int cur_dir = -1, hold_timer;
static unsigned ignored_keys;
static int ignoring_input, any_held_prev;
static int hold_delay = 500, hold_repeat = 150;
void bitsy_set_hold_timing(int delay_ms, int repeat_ms) { if (delay_ms >= 0) hold_delay = delay_ms; if (repeat_ms > 0) hold_repeat = repeat_ms; }

// what happens when the current dialog closes (8.x callbacks)
enum { CB_NONE, CB_ITEM, CB_EXIT, CB_END };
static struct { int type; int room, x, y, item; Exit* exit; EndPlace* end; int tune; } pending_cb;
static int is_true(Value v) { return v.t == V_BOOL && v.n != 0; } // property.locked === true

static void init_room(int room);
static void go_through_exit(int destRoom, int dx, int dy, const char* fx);

static void start_dialog_node(Node* root) {
	if (v8) tune_paused = 1;
	db_reset();
	effect_time = 0;
	centered = is_narrating;
	eval(root);
	if (!db_has_visible()) {
		// no text: everything runs at once and the dialog closes (8.x: script runs synchronously)
		page_i = npages - 1;
		for (int p = 0; p < npages; p++) { page_i = p; fire_rest_of_page(); }
		dialog_active = 0;
	} else {
		fire_upto_cursor();
		DChar* d = cur_char();
		if (d && d->kind == CK_PAGEBREAK) ready_to_continue = 1;
	}
}
static void on_exit_dialog(void);
static void start_text(const char* text) {
	if (!text || !text[0]) { on_exit_dialog(); return; }
	start_dialog_node(compile(text));
	if (!dialog_active) on_exit_dialog();
}
static void start_narrating(const char* text, int end) {
	is_narrating = 1;
	is_ending = end;
	if (end && v8) stop_tune();
	start_text(text);
}
static int start_dialog_id(const char* id) {
	int d = id ? find_dialog(id) : -1;
	if (d < 0) return 0;
	if (!dialogs[d].text[0]) { on_exit_dialog(); return 1; }
	if (!dialogs[d].compiled) dialogs[d].compiled = compile(dialogs[d].text);
	start_dialog_node(dialogs[d].compiled);
	if (!dialog_active) on_exit_dialog();
	return 1;
}

static void on_exit_dialog(void) {
	if (is_narrating) is_narrating = 0;
	int t = pending_cb.type;
	pending_cb.type = CB_NONE;
	if (t == CB_ITEM) {
		Room* r = &rooms[pending_cb.room];
		for (int k = 0; k < r->nitems; k++)
			if (r->items[k].x == pending_cb.x && r->items[k].y == pending_cb.y && r->items[k].item == pending_cb.item) {
				memmove(&r->items[k], &r->items[k + 1], sizeof(ItemPlace) * (r->nitems - k - 1));
				r->nitems--;
				break;
			}
		if (player_idx >= 0) sprites[player_idx].inv[pending_cb.item]++;
	} else if (t == CB_EXIT) {
		Exit* e = pending_cb.exit;
		if (!is_true(e->locked)) go_through_exit(e->destRoom, e->dx, e->dy, e->fx);
	} else if (t == CB_END) {
		// a locked ending is cancelled: back to the room, the tune starts over if it stopped
		if (is_true(pending_cb.end->locked)) {
			is_ending = 0;
			if (pending_cb.tune >= 0 && !cur_tune) play_tune(pending_cb.tune);
		}
	}
	if (v8) tune_paused = 0;
}

static void run_action(int ai) {
	Action* a = &actions[ai];
	switch (a->type) {
	case A_EXIT:
		if (a->target >= 0 && a->x >= 0) go_through_exit(a->target, a->x, a->y, a->fx);
		break;
	case A_END: is_ending = 1; is_narrating = 1; centered = 1; break;
	case A_PAL: set_palette_idx(a->target); break;
	case A_AVA: ava_idx = a->target; break;
	case A_TUNE: set_tune(a->target); break;
	case A_BLIP: if (a->target >= 0) play_blip(&blips[a->target], 1, NULL, 0); break;
	}
}

static const char* gamedata_src;
static int load_world(void) {
	arena_used = 0;
	npals = nrooms = ntiles = nitems = nsprites = ndialogs = nendings = nvardefs = nstarts = nvars = 0;
	ntunes = nblips = 0; tunes = NULL;
	memset(room_item_ids, 0, sizeof room_item_ids);
	memset(tune_blip_ids, 0, sizeof tune_blip_ids);
	memset(rooms, 0, sizeof rooms);
	memset(sprites, 0, sizeof sprites);
	memset(tiles, 0, sizeof tiles);
	memset(items, 0, sizeof items);
	memset(dialogs, 0, sizeof dialogs);
	memset(endings, 0, sizeof endings);
	memset(blips, 0, sizeof blips);
	if (parse_world(gamedata_src) < 0) { snprintf(err_msg, sizeof err_msg, "no rooms/palettes in game data"); return -1; }
	if (!arena || arena_used >= arena_size) { snprintf(err_msg, sizeof err_msg, "out of memory"); return -1; }
	for (int i = 0; i < nvardefs; i++) {
		const char* v = vardefs[i].value;
		double d;
		if (!strcmp(v, "true")) set_var(vardefs[i].id, vbool(1));
		else if (!strcmp(v, "false")) set_var(vardefs[i].id, vbool(0));
		else if (parse_number(v, &d)) set_var(vardefs[i].id, vnum(d));
		else set_var(vardefs[i].id, vstr(v));
	}
	is_narrating = is_ending = game_over = 0;
	cur_dir = -1; hold_timer = 0; ignoring_input = 0;
	anim_tick = 0; anim_counter = 0;
	tr.active = 0;
	pending_cb.type = CB_NONE;
	stop_tune(); cur_tune_id = -1; tune_paused = 0; sfx.active = 0; music_paused_for_blip = 0;
	for (int c = 0; c < 2; c++) { chans[c].volume = 0; chans[c].duration = 0; }
	ava_idx = -1;
	db_reset();
	if (cur_room >= 0) init_room(cur_room);
	start_narrating(title, 0);
	return 0;
}

int bitsy_load(const char* gamedata, const char* fontdata) {
	if (!arena) arena = malloc(arena_size);
	if (!arena) { snprintf(err_msg, sizeof err_msg, "out of memory"); return -1; }
	char name[64];
	bitsy_font_name(gamedata, name, sizeof name);
	char* own = embedded_font(gamedata, name);
	load_font(own ? own : fontdata);
	free(own);
	gamedata_src = gamedata;
	return load_world();
}

static Sprite* player(void) { return player_idx >= 0 ? &sprites[player_idx] : NULL; }

static void init_room(int room) {
	cur_room = room;
	for (int k = 0; k < rooms[room].nexits; k++) rooms[room].exits[k].locked = vbool(0);
	for (int k = 0; k < rooms[room].nends; k++) rooms[room].ends[k].locked = vbool(0);
	set_palette_idx(rooms[room].palIdx);
	if (v8) {
		ava_idx = rooms[room].ava ? find_sprite(rooms[room].ava) : -1;
		const char* t = rooms[room].tune;
		int ti = (t && strcmp(t, "0")) ? find_tune(t) : -1;
		set_tune(ti);
	}
}

static void go_through_exit(int destRoom, int dx, int dy, const char* fx) {
	Sprite* p = player();
	if (!p || destRoom < 0) return;
	int eff = v8 ? transition_effect(fx) : TR_NONE;
	if (eff != TR_NONE) {
		begin_transition(eff, destRoom, dx, dy); // moves the player; the room is entered when it ends
		return;
	}
	p->room = destRoom; p->x = dx; p->y = dy;
	init_room(destRoom);
}

static int sprite_at(int x, int y) {
	for (int i = 0; i < nsprites; i++)
		if (sprites[i].room == cur_room && sprites[i].x == x && sprites[i].y == y) return i;
	return -1;
}
static int is_wall(int x, int y) {
	Room* r = &rooms[cur_room];
	int t = r->tiles[y][x];
	if (t < 0) return 0;
	if (tiles[t].wall >= 0) return tiles[t].wall;
	for (int k = 0; k < r->nwalls; k++) if (!strcmp(r->walls[k], tiles[t].id)) return 1;
	return 0;
}

static void move_player(int dir) {
	Sprite* p = player();
	if (!p || p->room < 0) return;
	int dx = dir == 2 ? -1 : dir == 3 ? 1 : 0, dy = dir == 0 ? -1 : dir == 1 ? 1 : 0;
	int nx = p->x + dx, ny = p->y + dy;
	int spr = -1;
	if (nx >= 0 && nx < 16 && ny >= 0 && ny < 16) {
		spr = sprite_at(nx, ny);
		if (spr < 0 && !is_wall(nx, ny)) { p->x = nx; p->y = ny; }
	}
	Room* r = &rooms[p->room];
	Exit* ext = NULL; EndPlace* end = NULL;
	for (int k = 0; k < r->nexits; k++) if (r->exits[k].x == p->x && r->exits[k].y == p->y) { ext = &r->exits[k]; break; }
	for (int k = 0; k < r->nends; k++) if (r->ends[k].x == p->x && r->ends[k].y == p->y) { end = &r->ends[k]; break; }
	int blip = -1;
	for (int k = 0; k < r->nitems; k++) {
		if (r->items[k].x == p->x && r->items[k].y == p->y) {
			int it = r->items[k].item;
			if (v8) {
				if (items[it].blip) blip = find_blip(items[it].blip);
				pending_cb.type = CB_ITEM; pending_cb.room = p->room; pending_cb.x = p->x; pending_cb.y = p->y; pending_cb.item = it;
				if (!items[it].dlg || !start_dialog_id(items[it].dlg)) on_exit_dialog();
			} else {
				memmove(&r->items[k], &r->items[k + 1], sizeof(ItemPlace) * (r->nitems - k - 1));
				r->nitems--;
				p->inv[it]++;
				if (items[it].dlg) start_dialog_id(items[it].dlg);
			}
			break;
		}
	}
	if (end) {
		if (v8) {
			is_narrating = 1; is_ending = 1;
			pending_cb.type = CB_END; pending_cb.end = end;
			pending_cb.tune = cur_tune ? (int)(cur_tune - tunes) : -1;
			stop_tune();
			cur_obj_locked = &end->locked;
			const char* text = NULL;
			int e = dlg_compat ? find_ending(end->id) : -1;
			if (e >= 0) text = endings[e].text;
			else { int d = find_dialog(end->id); if (d >= 0) { if (!dialogs[d].compiled) dialogs[d].compiled = compile(dialogs[d].text); start_dialog_node(dialogs[d].compiled); if (!dialog_active) on_exit_dialog(); } }
			if (text) start_text(text);
			cur_obj_locked = NULL;
		} else {
			int e = find_ending(end->id);
			start_narrating(e >= 0 ? endings[e].text : "", 1);
		}
	} else if (ext) {
		if (v8 && ext->dlg && find_dialog(ext->dlg) >= 0) {
			pending_cb.type = CB_EXIT; pending_cb.exit = ext;
			cur_obj_locked = &ext->locked;
			start_dialog_id(ext->dlg);
			cur_obj_locked = NULL;
		} else go_through_exit(ext->destRoom, ext->dx, ext->dy, ext->fx);
	} else if (spr >= 0) {
		Sprite* s = &sprites[spr];
		if (v8 && s->d.blip) blip = find_blip(s->d.blip);
		const char* dlg = s->d.dlg;
		if (!dlg && dlg_compat) dlg = s->d.id;
		if (dlg) start_dialog_id(dlg);
	}
	if (v8 && blip >= 0) play_blip(&blips[blip], 1, NULL, 0);
}

// ---------------------------------------------------------------------------------------------
// rendering
static uint32_t fb[BITSY_FB_W * BITSY_FB_H] __attribute__((aligned(64)));
uint32_t* bitsy_fb(void) { return fb; }

static uint32_t rgba(int r, int g, int b) {
	if (r < 0) r = 0; if (r > 255) r = 255;
	if (g < 0) g = 0; if (g > 255) g = 255;
	if (b < 0) b = 0; if (b > 255) b = 255;
	return 0xFF000000u | (b << 16) | (g << 8) | r;
}
static uint32_t col32(int idx) { Rgb c = color_at(idx); return rgba(c.r, c.g, c.b); }

static void fill(uint32_t c) { for (int i = 0; i < BITSY_FB_W * BITSY_FB_H; i++) fb[i] = c; }

static void draw_drawing(const Drawing* d, int tx, int ty) {
	int f = d->nframes > 1 ? anim_tick % d->nframes : 0;
	uint32_t cf = col32(d->col);
	int transparent = d->bgc < 0;
	uint32_t cb = transparent ? 0 : col32(d->bgc);
	for (int y = 0; y < 8; y++) {
		uint8_t row = d->frames[f].rows[y];
		uint32_t* line = fb + (ty * 16 + y * 2) * BITSY_FB_W + tx * 16;
		for (int x = 0; x < 8; x++) {
			int on = row & (0x80 >> x);
			if (!on && transparent) continue;
			uint32_t c = on ? cf : cb;
			line[x * 2] = line[x * 2 + 1] = c;
			line[BITSY_FB_W + x * 2] = line[BITSY_FB_W + x * 2 + 1] = c;
		}
	}
}

static void draw_room(void) {
	Room* r = &rooms[cur_room];
	fill(col32(0));
	for (int y = 0; y < 16; y++)
		for (int x = 0; x < 16; x++)
			if (r->tiles[y][x] >= 0) draw_drawing(&tiles[r->tiles[y][x]], x, y);
	for (int k = 0; k < r->nitems; k++) draw_drawing(&items[r->items[k].item], r->items[k].x, r->items[k].y);
	for (int i = 0; i < nsprites; i++) {
		Sprite* s = &sprites[i];
		if (v8 && i == player_idx) continue;
		if (s->room == cur_room && s->x >= 0 && s->x < 16 && s->y >= 0 && s->y < 16) draw_drawing(&s->d, s->x, s->y);
	}
	if (v8 && player_idx >= 0) {
		Sprite* p = &sprites[player_idx];
		if (p->room == cur_room && p->x >= 0 && p->x < 16 && p->y >= 0 && p->y < 16)
			draw_drawing(ava_idx >= 0 ? &sprites[ava_idx].d : &p->d, p->x, p->y);
	}
}

static void draw_transition(void) {
	float d = (float)tr.step / tr.steps;
	if (tr.step == 0) { // before the first step: the start image
		set_colors(tr.spal, tr.sn);
		for (int y = 0; y < 128; y++)
			for (int x = 0; x < 128; x++) {
				uint32_t c = col32(tr.start[y * 128 + x]);
				uint32_t* p = fb + (y * 2) * BITSY_FB_W + x * 2;
				p[0] = p[1] = p[BITSY_FB_W] = p[BITSY_FB_W + 1] = c;
			}
		return;
	}
	tr_palette(d);
	uint32_t cache[MAXCOL];
	for (int i = 0; i < MAXCOL; i++) cache[i] = col32(i);
	for (int y = 0; y < 128; y++)
		for (int x = 0; x < 128; x++) {
			int idx = tr_pixel(x, y, d);
			uint32_t c = idx < MAXCOL ? cache[idx] : cache[0];
			uint32_t* p = fb + (y * 2) * BITSY_FB_W + x * 2;
			p[0] = p[1] = p[BITSY_FB_W] = p[BITSY_FB_W + 1] = c;
		}
}

static void hsl_to_rgb(float h, float s, float l, int* r, int* g, int* b) {
	float rr, gg, bb;
	if (s == 0) rr = gg = bb = l;
	else {
		float q = l < 0.5f ? l * (1 + s) : l + s - l * s, p = 2 * l - q;
		float t[3] = { h + 1.0f / 3, h, h - 1.0f / 3 }, o[3];
		for (int i = 0; i < 3; i++) {
			float x = t[i];
			if (x < 0) x += 1; if (x > 1) x -= 1;
			if (x < 1.0f / 6) o[i] = p + (q - p) * 6 * x;
			else if (x < 0.5f) o[i] = q;
			else if (x < 2.0f / 3) o[i] = p + (q - p) * (2.0f / 3 - x) * 6;
			else o[i] = p;
		}
		rr = o[0]; gg = o[1]; bb = o[2];
	}
	*r = (int)(rr * 255); *g = (int)(gg * 255); *b = (int)(bb * 255);
}
static const Rgb RAINBOW8[10] = { { 255, 0, 0 }, { 255, 217, 0 }, { 78, 255, 0 }, { 0, 255, 125 }, { 0, 192, 255 },
	{ 0, 18, 255 }, { 136, 0, 255 }, { 255, 0, 242 }, { 255, 0, 138 }, { 255, 0, 61 } };

static void draw_textbox(void) {
	// 8.x: the textbox image is 104 x h video px at text scale ts (HIREZ 2, LOREZ 1); one textbox
	// pixel = m x m framebuffer pixels (fb = 2x video). 6.x: font pixels are 1 fb px (canvas 512 / 2).
	const int ts = (v8 && txt_lorez) ? 1 : 2, m = 2 / ts;
	const int relH = (font_h + ts - 1) / ts;
	const int boxHv = 2 * 3 + relH * 2 + 5; // video px
	const int boxW = 104 * 2, boxH = boxHv * 2;
	int left = 12 * 2, top;
	Sprite* p = player();
	if (centered) top = (int)((64 - boxHv / 2.0f) * 2);
	else if (p && p->y < 8) top = (128 - 12) * 2 - boxH;
	else top = 12 * 2;
	uint32_t bg = 0xFF000000u; // textBackgroundIndex: always black (8.x updatePaletteWithTileColors)
	for (int y = 0; y < boxH; y++)
		for (int x = 0; x < boxW; x++) fb[(top + y) * BITSY_FB_W + left + x] = bg;
	Page* pg = &pages[page_i];
	for (int r = 0; r <= row_i && r < pg->rows; r++) {
		int count = (r == row_i) ? char_i + 1 : pg->len[r];
		if (count > pg->len[r]) count = pg->len[r];
		int leftPos = text_rtl ? 24 * 8 : 0, col = 0; // dialog.js ForEachActiveChar (RTL: from the right edge)
		for (int c = 0; c < count; c++, col++) {
			DChar* d = &pg->c[r][c];
			int sp = dchar_spacing(d);
			if (text_rtl) leftPos -= sp;
			if (d->kind != CK_GLYPH && d->kind != CK_DRAWING) { if (!text_rtl) leftPos += sp; continue; }
			// bitmap: a font glyph, or frame 0 of a tile / sprite / item drawing (8x8, no offset)
			const Glyph* g = d->kind == CK_GLYPH ? glyph(d->cp) : NULL;
			const Drawing* dr = d->kind == CK_DRAWING ? drawing_at(d->dsrc, d->cp) : NULL;
			int gw = g ? g->w : 8, gh = g ? g->h : 8, gox = g ? g->ox : 0, goy = g ? g->oy : 0;
			float ox = 0, oy = 0;
			uint32_t color = 0xFFFFFFFFu;
			if (d->color == COL_RBW) {
				if (v8) {
					float md = fmodf(effect_time / 100.0f - col * 0.5f, 10.0f); if (md < 0) md += 10;
					Rgb rc = RAINBOW8[(int)floorf(md) % 10];
					color = rgba(rc.r, rc.g, rc.b);
				} else {
					int cr, cg, cb;
					hsl_to_rgb(fabsf(sinf((effect_time / 600.0f) - (col / 8.0f))), 1, 0.5f, &cr, &cg, &cb);
					color = rgba(cr, cg, cb);
				}
			} else if (d->color >= 0) color = col32(d->color);
			int ctop, cleft, cm, bl, bt, bw, bh; // char origin (fb px), fb px per bitmap px, clip box
			if (v8) {
				if (d->fx & FX_WVY) oy += sinf((effect_time / 250.0f) - (col / 2.0f)) * 2;
				if (d->fx & FX_SHK) {
					float t = effect_time;
					oy += 1.5f * sinf(t * 0.1f - col * 0.5f) * cosf(t * 0.3f - col * 0.2f) * sinf(t * 2.0f - r * 1.0f);
					ox += 1.5f * cosf(t * 0.1f - r * 1.0f) * sinf(t * 3.0f - col * 0.7f) * cosf(t * 0.2f - col * 0.3f);
				}
				// textbox px: top = 4*ts + row*2*ts + row*fontH + floor(offset.y), left = 4*ts + leftPos + floor(offset.x)
				ctop = top + (4 * ts + r * 2 * ts + r * font_h + (int)floorf(oy + goy)) * m;
				cleft = left + (4 * ts + leftPos + (int)floorf(ox + gox)) * m;
				cm = m;
			} else {
				ox = gox; oy = goy; // canvas px
				if (d->fx & FX_WVY) oy += sinf((effect_time / 250.0f) - (col / 2.0f)) * 4;
				if (d->fx & FX_SHK) {
					float t = effect_time;
					oy += 3 * sinf(t * 0.1f - col * 0.5f) * cosf(t * 0.3f - col * 0.2f) * sinf(t * 2.0f - r * 1.0f);
					ox += 3 * cosf(t * 0.1f - r * 1.0f) * sinf(t * 3.0f - col * 0.7f) * cosf(t * 0.2f - col * 0.3f);
				}
				// bitsy 6: top = 4*scale + row*2*scale + row*fontH*2 + floor(oy) in canvas px (scale 4)
				ctop = top + (16 + r * 8 + r * font_h * 2 + (int)floorf(oy)) / 2;
				cleft = left + (16 + leftPos * 2 + (int)floorf(ox)) / 2;
				cm = 1;
			}
			bl = left; bt = top; bw = boxW; bh = boxH;
			for (int y = 0; y < gh; y++)
				for (int x = 0; x < gw; x++) {
					int on = g ? (g->data && g->data[y * gw + x]) : (dr->frames && (dr->frames[0].rows[y] & (0x80 >> x)));
					if (!on) continue;
					for (int sy = 0; sy < cm; sy++)
						for (int sx = 0; sx < cm; sx++) {
							int px = cleft + x * cm + sx, py = ctop + y * cm + sy;
							if (px < bl || px >= bl + bw || py < bt || py >= bt + bh) continue;
							fb[py * BITSY_FB_W + px] = color;
						}
				}
			if (!text_rtl) leftPos += sp;
		}
	}
	if (ready_to_continue) {
		static const uint8_t arrow[3][5] = { { 1, 1, 1, 1, 1 }, { 0, 1, 1, 1, 0 }, { 0, 0, 1, 0, 0 } };
		// DrawNextArrow: (h - 5, w - 9) video px, RTL hack: 4 video px from the left
		int at = top + boxH - 5 * 2, al = text_rtl ? left + 4 * 2 : left + boxW - 9 * 2;
		for (int y = 0; y < 3; y++)
			for (int x = 0; x < 5; x++)
				if (arrow[y][x])
					for (int sy = 0; sy < 2; sy++)
						for (int sx = 0; sx < 2; sx++) fb[(at + y * 2 + sy) * BITSY_FB_W + al + x * 2 + sx] = 0xFFFFFFFFu;
	}
}

// ---------------------------------------------------------------------------------------------
// frame
static int key_dir6(unsigned held) {
	held &= ~ignored_keys;
	if (held & BTN_LEFT) return 2;
	if (held & BTN_RIGHT) return 3;
	if (held & BTN_UP) return 0;
	if (held & BTN_DOWN) return 1;
	return -1;
}
static int key_dir8(unsigned held) {
	if (held & BTN_UP) return 0;
	if (held & BTN_DOWN) return 1;
	if (held & BTN_LEFT) return 2;
	if (held & BTN_RIGHT) return 3;
	return -1;
}

static void update6(int dt, unsigned held, unsigned pressed) {
	ignored_keys &= held; // released keys are no longer ignored
	if (dialog_active) {
		if (pressed & BTN_A) {
			if (ready_to_continue) {
				if (!db_continue()) {
					ignored_keys = held;
					on_exit_dialog();
					cur_dir = -1;
				}
			} else db_skip();
		}
	} else if (is_ending) {
		if (pressed & BTN_A) { load_world(); return; }
	} else {
		int prev = cur_dir;
		cur_dir = key_dir6(held);
		if (cur_dir != -1 && cur_dir != prev) { move_player(cur_dir); hold_timer = hold_delay; }
	}
	if (!is_narrating && !is_ending) {
		anim_counter += dt;
		if (anim_counter >= 400) { anim_tick++; anim_counter = 0; }
	}
	if (!is_narrating && !is_ending && cur_room >= 0) draw_room();
	else fill(col32(0));
	if (dialog_active) {
		effect_time += dt;
		draw_textbox();
		db_update(dt);
	}
	if (!dialog_active && !is_ending && cur_dir != -1) {
		hold_timer -= dt;
		if (hold_timer <= 0) { move_player(cur_dir); hold_timer = hold_repeat; }
	}
}

static void update8(int dt, unsigned held, unsigned pressed) {
	unsigned anyMask = BTN_UP | BTN_DOWN | BTN_LEFT | BTN_RIGHT | BTN_A;
	int anyDown = (held & anyMask) != 0;
	if (tr.active) {
		tr.time += dt;
		if (tr.time >= 125) { tr.step++; tr.time = 0; }
		draw_transition();
		if (tr.step >= tr.steps - 1) {
			tr.active = 0;
			init_room(tr.destRoom);
		}
	} else {
		// input
		if (dialog_active) {
			if (!music_paused_for_blip && (pressed & BTN_A)) {
				if (ready_to_continue) {
					if (!db_continue()) {
						ignoring_input = 1;
						cur_dir = -1;
						on_exit_dialog();
					}
				} else db_skip();
			}
		} else if (is_ending) {
			if (pressed & BTN_A) game_over = 1;
		} else if (!ignoring_input) {
			int prev = cur_dir;
			cur_dir = key_dir8(held);
			if (cur_dir != -1 && cur_dir != prev) { move_player(cur_dir); hold_timer = hold_delay; }
		}
		if (!anyDown) ignoring_input = 0;
		any_held_prev = anyDown;

		if (!tr.active) {
			sound_update(dt);
			if (!is_narrating && !is_ending) {
				anim_counter += dt;
				if (anim_counter >= 400) { anim_tick++; anim_counter = 0; }
				draw_room();
			} else fill(col32(0));
			if (dialog_active && !music_paused_for_blip) {
				effect_time += dt;
				draw_textbox();
				db_update(dt);
			}
			if (!dialog_active && !is_ending && cur_dir != -1) {
				hold_timer -= dt;
				if (hold_timer <= 0) { move_player(cur_dir); hold_timer = hold_repeat; }
			}
		} else draw_transition();
	}
	sys_sound_update(dt);
	if (game_over) load_world();
}

void bitsy_update(int dt, unsigned held, unsigned pressed) {
	if (dt > 100) dt = 100;
	if (pressed & BTN_START) { load_world(); return; }
	if (v8) update8(dt, held, pressed);
	else update6(dt, held, pressed);
}

uint32_t bitsy_bg(void) { return tr.active ? fb[0] : col32(0); }
const char* bitsy_cur_room(void) { return cur_room >= 0 ? rooms[cur_room].id : "-"; }
void bitsy_player_pos(int* x, int* y) { Sprite* p = player(); *x = p ? p->x : -1; *y = p ? p->y : -1; }
int bitsy_dialog_active(void) { return dialog_active; }
int bitsy_in_transition(void) { return tr.active; }
int bitsy_is_ending(void) { return is_ending; }
int bitsy_sound_active(void) { return chans[0].volume > 0 || chans[1].volume > 0; }

// 1 = wall, 2 = sprite, 4 = exit, 8 = ending, 16 = item (current room)
int bitsy_tile_info(int x, int y) {
	if (cur_room < 0 || x < 0 || y < 0 || x >= 16 || y >= 16) return 1;
	Room* r = &rooms[cur_room];
	int f = 0;
	if (is_wall(x, y)) f |= 1;
	if (sprite_at(x, y) >= 0 && sprite_at(x, y) != player_idx) f |= 2;
	for (int k = 0; k < r->nexits; k++) if (r->exits[k].x == x && r->exits[k].y == y) f |= 4;
	for (int k = 0; k < r->nends; k++) if (r->ends[k].x == x && r->ends[k].y == y) f |= 8;
	for (int k = 0; k < r->nitems; k++) if (r->items[k].x == x && r->items[k].y == y) f |= 16;
	return f;
}
// debug: position of the sprite whose dialog id is dlg in the current room (-1 if none)
int bitsy_find_sprite_dialog(const char* dlg, int* x, int* y) {
	for (int i = 0; i < nsprites; i++)
		if (sprites[i].room == cur_room && sprites[i].d.dlg && !strcmp(sprites[i].d.dlg, dlg)) { *x = sprites[i].x; *y = sprites[i].y; return i; }
	return -1;
}
