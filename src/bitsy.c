// Minimal Bitsy 6.x player core. Behaviour follows the Bitsy 6.1 engine (bitsy.js / script.js /
// dialog.js): world parser, avatar movement + hold-to-repeat, items, exits, endings, sprite
// dialogue, the script language subset (dialog blocks, {br}, text effects, variables, if/else,
// sequence/cycle/shuffle, expressions, {item}) and the dialog box layout with paging.
// Not implemented: exit transitions (FX), sprite walking paths, drawing chars in text ({printSprite}),
// right-to-left text, sound.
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
	int wall;      // -1 = not set (room WAL list), 0/1
	char* dlg;     // dialog id (NULL = default)
} Drawing;

typedef struct { int r, g, b; } Rgb;
typedef struct { char* id; Rgb c[8]; int n; } Palette;

typedef struct { int item; int x, y; } ItemPlace;
typedef struct { int x, y; char* dest; int destRoom; int dx, dy; } Exit;
typedef struct { char* id; int x, y; } EndPlace;

typedef struct {
	char* id;
	int16_t tiles[16][16]; // tile index, -1 = empty ("0")
	char* tileIds[16][16];
	char** walls; int nwalls;
	ItemPlace* items; int nitems, capitems;
	Exit* exits; int nexits;
	EndPlace* ends; int nends;
	char* pal;
	int palIdx;
} Room;

typedef struct {
	Drawing d;
	int room, x, y;
	int* inv; // count per item index
} Sprite;

typedef struct { char* id; char* text; struct Node* compiled; } Script;
typedef struct { char* id; char* value; } VarDef;

#define MAXN 1024
static Palette pals[64]; static int npals;
static Room rooms[256]; static int nrooms;
static Drawing tiles[MAXN]; static int ntiles;
static Drawing items[MAXN]; static int nitems;
static Sprite sprites[MAXN]; static int nsprites;
static Script dialogs[MAXN]; static int ndialogs;
static Script endings[256]; static int nendings;
static VarDef vardefs[256]; static int nvardefs;
static char* title;
static int room_format;
static int player_idx = -1;
static int cur_room = -1;

static int find_id(const char* id, int n, size_t stride, const void* base, size_t off) {
	for (int i = 0; i < n; i++) {
		const char* s = *(char* const*)((const char*)base + i * stride + off);
		if (s && !strcmp(s, id)) return i;
	}
	return -1;
}
#define FIND(arr, n, id) find_id(id, n, sizeof(arr[0]), arr, 0)
static int find_tile(const char* id) { return FIND(tiles, ntiles, id); }
static int find_item(const char* id) { return FIND(items, nitems, id); }
static int find_room(const char* id) { return FIND(rooms, nrooms, id); }
static int find_pal(const char* id) { return FIND(pals, npals, id); }
static int find_dialog(const char* id) { return FIND(dialogs, ndialogs, id); }
static int find_ending(const char* id) { return FIND(endings, nendings, id); }
static int find_sprite(const char* id) {
	for (int i = 0; i < nsprites; i++) if (!strcmp(sprites[i].d.id, id)) return i;
	return -1;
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
		int l2 = len;
		if (l2 > 0 && s[l2 - 1] == '\r') l2--;
		lines[nlines++] = astrndup(s, l2);
		if (!e) break;
		s = e + 1;
	}
}
static const char* L(int i) { return (i >= 0 && i < nlines) ? lines[i] : NULL; }
static int line_empty(int i) { return i >= nlines || lines[i][0] == 0; }

// "TYPE id ..." helpers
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
	return i; // like bitsy: the single text line is skipped by the main loop
}

static int parse_palette(int i) {
	Palette* p = &pals[npals++];
	p->id = get_id(L(i));
	i++;
	while (!line_empty(i)) {
		if (!is_type(L(i), "NAME") && p->n < 8) {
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
			// item id resolved after all items are parsed: keep the id string in .item via a side table
			r->items[r->nitems].item = -1; // resolved after all items are parsed
			r->items[r->nitems].x = x; r->items[r->nitems].y = y;
			if (!room_item_ids[nrooms - 1]) room_item_ids[nrooms - 1] = aalloc(sizeof(char*) * 4096);
			if (r->nitems < 4096) room_item_ids[nrooms - 1][r->nitems] = iid;
			r->nitems++;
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
			}
		} else if (is_type(l, "END")) {
			if (!r->ends) r->ends = aalloc(sizeof(EndPlace) * 64);
			if (r->nends < 64) {
				EndPlace* e = &r->ends[r->nends++];
				e->id = get_id(l);
				parse_coord(get_arg(l, 2), &e->x, &e->y);
			}
		} else if (is_type(l, "PAL")) {
			r->pal = get_id(l);
		}
		i++;
	}
	return i;
}
static int parse_drawing_props(int i, Drawing* d, int is_sprite) {
	while (!line_empty(i)) {
		const char* l = L(i);
		if (is_type(l, "COL")) d->col = atoi(get_arg(l, 1));
		else if (is_type(l, "WAL")) {
			char* a = get_arg(l, 1);
			if (!strcmp(a, "true")) d->wall = 1;
			else if (!strcmp(a, "false")) d->wall = 0;
		} else if (is_type(l, "DLG")) d->dlg = get_id(l);
		else if (is_type(l, "POS") && is_sprite) {
			char* rm = get_arg(l, 1);
			char* co = get_arg(l, 2);
			if (co[0]) { int x, y; parse_coord(co, &x, &y); set_start(d->id, rm, x, y); }
		}
		i++;
	}
	return i;
}

static int parse_drawing_obj(int i, Drawing* d, int col, int is_sprite) {
	d->id = get_id(L(i));
	d->col = col;
	d->wall = -1;
	i++;
	i = parse_drawing_core(i, d);
	return parse_drawing_props(i, d, is_sprite);
}

static int parse_world(const char* text) {
	split_lines(text);
	room_format = 0;
	int i = 0;
	while (i < nlines) {
		const char* l = lines[i];
		if (i == 0) { title = astrdup(l); i++; }
		else if (!l[0] || l[0] == '#') i++;
		else if (is_type(l, "PAL") && npals < 64) i = parse_palette(i);
		else if ((is_type(l, "ROOM") || is_type(l, "SET")) && nrooms < 256) i = parse_room(i);
		else if (is_type(l, "TIL") && ntiles < MAXN) i = parse_drawing_obj(i, &tiles[ntiles++], 1, 0);
		else if (is_type(l, "SPR") && nsprites < MAXN) { Sprite* s = &sprites[nsprites++]; i = parse_drawing_obj(i, &s->d, 2, 1); }
		else if (is_type(l, "ITM") && nitems < MAXN) i = parse_drawing_obj(i, &items[nitems++], 2, 0);
		else if (is_type(l, "DLG") && ndialogs < MAXN) {
			Script* s = &dialogs[ndialogs++];
			s->id = get_id(l);
			i = read_dialog_script(i + 1, &s->text);
		} else if (is_type(l, "END") && nendings < 256) {
			Script* s = &endings[nendings++];
			s->id = get_id(l);
			i = read_dialog_script(i + 1, &s->text);
		} else if (is_type(l, "VAR") && nvardefs < 256) {
			vardefs[nvardefs].id = get_id(l);
			vardefs[nvardefs].value = astrdup(L(i + 1) ? L(i + 1) : "");
			nvardefs++;
			i += 2;
		} else if (l[0] == '!' ) {
			if (strstr(l, "ROOM_FORMAT")) room_format = atoi(get_arg(l, 2));
			i++;
		} else i++;
	}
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
		// palette: explicit, else palette named like the room, else "0"
		int p = rm->pal ? find_pal(rm->pal) : -1;
		if (p < 0) p = find_pal(rm->id);
		if (p < 0) p = find_pal("0");
		if (p < 0) p = 0;
		rm->palIdx = p;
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
	return (nrooms > 0 && npals > 0) ? 0 : -1;
}

// ---------------------------------------------------------------------------------------------
// font
typedef struct { int w, h, ox, oy, spacing; uint8_t* data; } Glyph;
static Glyph* glyphs; static int nglyphs; // index = codepoint (0..nglyphs-1)
static int font_w = 6, font_h = 8;
static Glyph invalid_glyph;

static void load_font(const char* text) {
	// parse once into malloc'd memory (survives restarts)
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
					g->data = calloc(font_w * font_h > 0 ? 64 * 64 : 1, 1);
				}
			}
		} else {
			Glyph* g = &glyphs[cur];
			if (props && !strncmp(line, "CHAR_", 5)) {
				if (!strncmp(line, "CHAR_SIZE ", 10)) { sscanf(line + 10, "%d %d", &g->w, &g->h); g->spacing = g->w; }
				else if (!strncmp(line, "CHAR_OFFSET ", 12)) sscanf(line + 12, "%d %d", &g->ox, &g->oy);
				else if (!strncmp(line, "CHAR_SPACING ", 13)) sscanf(line + 13, "%d", &g->spacing);
			} else {
				props = 0;
				for (int x = 0; x < g->w && x < 64; x++) if (row < 64) g->data[row * g->w + x] = line[x] == '1';
				row++;
				if (row >= font_h) cur = -1;
			}
		}
		if (!e) break;
		p = e + 1;
	}
	invalid_glyph.w = font_w; invalid_glyph.h = font_h; invalid_glyph.spacing = font_w;
}
static const Glyph* glyph(int cp) {
	if (cp >= 0 && cp < nglyphs && glyphs[cp].data) return &glyphs[cp];
	return &invalid_glyph;
}

// ---------------------------------------------------------------------------------------------
// variables
typedef enum { V_NULL, V_NUM, V_BOOL, V_STR } VType;
typedef struct { VType t; double n; const char* s; } Value;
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
	int code;            // block mode: 1 = code, 0 = dialog
	char* name;          // func / var name, operator
	Value lit;
	struct Node *first, *last, *next; // children: block children, func args, if/seq options
	struct Node *left, *right;        // exp operands; if: left = conditions list head (via next2)
	struct Node** conds; struct Node** results; int n; // if
	int idx;             // sequence state
	int* order; int norder; // shuffle
} Node;

static Node* new_node(int type) { Node* n = aalloc(sizeof(Node)); if (n) n->type = type; return n; }
static void add_child(Node* p, Node* c) {
	if (!p || !c) return;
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
static char* ps_consume_block(PState* s, const char* open, const char* close) {
	int start = s->i, count = 0;
	int ol = strlen(open), cl = strlen(close);
	if (ps_match(s, open)) { count++; s->i += ol; }
	while (count > 0 && !ps_done(s)) {
		if (ps_match(s, close)) { count--; s->i += cl; }
		else if (ps_match(s, open)) { count++; s->i += ol; }
		else s->i++;
	}
	int a = start + ol, b = s->i - cl;
	if (b < a) b = a;
	return astrndup(s->src + a, b - a);
}

static const char* FUNCS[] = { "print", "say", "br", "item", "rbw", "clr1", "clr2", "clr3", "wvy", "shk",
	"printSprite", "printTile", "printItem", "debugOnlyPrintFont", NULL };
static int has_function(const char* n) {
	for (int i = 0; FUNCS[i]; i++) if (!strcmp(FUNCS[i], n)) return 1;
	return 0;
}

static void parse_dialog(PState* st);
static void parse_code(PState* st);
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
	parse_dialog(&st);
	return root;
}

static int is_multiline_list_block(Node* b) {
	return b && b->type == N_BLOCK && b->first &&
		(b->first->type == N_SEQ || b->first->type == N_CYCLE || b->first->type == N_SHUFFLE || b->first->type == N_IF);
}

static void parse_code_block(PState* st) {
	char* code = ps_consume_block(st, "{", "}");
	Node* blk = new_node(N_BLOCK);
	blk->code = 1;
	PState cs = ps_new(blk, code);
	parse_code(&cs);
	add_child(st->root, blk);
}

static void parse_dialog(PState* st) {
	int hasBlock = 0, hasDialog = 0, isFirstLine = 1;
	char* text = aalloc(st->len + 1);
	int tl = 0;
#define ADD_TEXT() do { if (tl > 0) { text[tl] = 0; add_child(st->root, func_node("print", lit_str(text))); tl = 0; hasDialog = 1; } } while (0)
	while (!ps_done(st)) {
		if (ps_match(st, "{")) {
			ADD_TEXT();
			parse_code_block(st);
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

static char* trim_dup(const char* s) {
	while (*s && isspace((unsigned char)*s)) s++;
	int n = strlen(s);
	while (n > 0 && isspace((unsigned char)s[n - 1])) n--;
	return astrndup(s, n);
}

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
	Node* n = new_node(!strcmp(type, "sequence") ? N_SEQ : !strcmp(type, "cycle") ? N_CYCLE : N_SHUFFLE);
	n->n = cur + 1;
	n->results = aalloc(sizeof(Node*) * (n->n + 1));
	for (int k = 0; k <= cur; k++) { items_[k][il[k]] = 0; n->results[k] = parse_dialog_str(items_[k]); }
	add_child(st->root, n);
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
		char* code = ps_consume_block(&t, "{", "}");
		Node* blk = new_node(N_BLOCK); blk->code = 1;
		PState cs = ps_new(blk, code);
		parse_code(&cs);
		return blk;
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
			char* code = ps_consume_block(st, "{", "}");
			Node* blk = new_node(N_BLOCK); blk->code = 1;
			PState cs = ps_new(blk, code);
			parse_code(&cs);
			add_child(f, blk);
			sl = 0;
			continue; // ConsumeBlock already stepped past (bitsy also steps once more; harmless)
		} else if (ps_match(st, "\"")) {
			char* str = ps_consume_block(st, "\"", "\"");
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

static Node* create_expression(const char* in) {
	char* s = trim_dup(in);
	int n = strlen(s);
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
	static const char* ops[] = { "==", ">", "<", ">=", "<=", "-", "+", "/", "*", NULL };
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
	(void)n;
	return string_to_value(s);
}

static int is_expression(const char* s) {
	PState t = ps_new(NULL, s);
	int cnt = 0;
	while (!ps_done(&t)) {
		char c = ps_char(&t);
		if (c == ' ' || c == '\t' || c == '\n') t.i++;
		else if (c == '{') ps_consume_block(&t, "{", "}");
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
	} else if (is_expression(st->src)) {
		add_child(st->root, create_expression(st->src));
		st->i = st->len;
	} else {
		while (!ps_done(st)) {
			if (ps_match(st, "{")) parse_code_block(st);
			else st->i++;
		}
	}
	st->i = st->len;
}

static Node* compile(const char* script) {
	Node* root = new_node(N_BLOCK);
	PState st = ps_new(root, script);
	if (ps_match(&st, "\"\"\"")) {
		char* inner = ps_consume_block(&st, "\"\"\"", "\"\"\"");
		PState s2 = ps_new(root, inner);
		parse_dialog(&s2);
	} else parse_dialog(&st);
	return root;
}

// ---------------------------------------------------------------------------------------------
// dialog buffer
enum { FX_RBW = 1, FX_CLR1 = 2, FX_CLR2 = 4, FX_CLR3 = 8, FX_WVY = 16, FX_SHK = 32 };
#define MAXPAGES 256
#define MAXROWCH 96
typedef struct { uint16_t cp; uint8_t fx; } DChar;
typedef struct { DChar c[2][MAXROWCH]; int len[2]; int rows; } Page;
static Page* pages; static int npages;
static int page_i, row_i, char_i;
static int next_char_timer, ready_to_continue, dialog_active;
static int active_fx;
static float effect_time;
static int centered;
static const int PIXELS_PER_ROW = 192;

static void db_reset(void) {
	if (!pages) pages = malloc(sizeof(Page) * MAXPAGES);
	npages = 1;
	memset(&pages[0], 0, sizeof(Page));
	pages[0].rows = 1;
	page_i = row_i = char_i = 0;
	ready_to_continue = 0;
	active_fx = 0;
	dialog_active = 0;
	next_char_timer = 0;
}
static int row_width(int p, int r) {
	int w = 0;
	for (int k = 0; k < pages[p].len[r]; k++) w += glyph(pages[p].c[r][k].cp)->spacing;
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
static int str_width(const char* s, int n) {
	int w = 0; const char* e = s + n;
	while (s < e) w += glyph(utf8_next(&s))->spacing;
	return w;
}
static void add_word(int p, int r, const char* s, int n) {
	const char* e = s + n;
	while (s < e) {
		int cp = utf8_next(&s);
		if (pages[p].len[r] < MAXROWCH) {
			DChar* d = &pages[p].c[r][pages[p].len[r]++];
			d->cp = cp; d->fx = active_fx;
		}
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
	for (;;) {
		const char* sp = strchr(s, ' ');
		int wl = sp ? (int)(sp - s) : (int)strlen(s);
		int spw = first ? 0 : glyph(' ')->spacing;
		int wordLength = spw + str_width(s, wl);
		int rowLength = row_width(p, r);
		if (rowLength + wordLength <= PIXELS_PER_ROW || rowLength <= 0) {
			if (!first) add_word(p, r, " ", 1);
			add_word(p, r, s, wl);
		} else if (r == 0) {
			pages[p].rows = 2; r = 1;
			add_word(p, r, s, wl);
		} else {
			p = new_page(); r = 0;
			add_word(p, r, s, wl);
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
static void db_add_linebreak(void) {
	Page* lp = &pages[npages - 1];
	if (lp->rows <= 1) { lp->rows = 2; lp->len[1] = 0; }
	else new_page();
	dialog_active = 1;
}
static int cur_char_count(void) { return pages[page_i].len[row_i]; }
static void db_next_char(void) {
	next_char_timer = 0;
	if (char_i + 1 < cur_char_count()) char_i++;
	else if (row_i + 1 < pages[page_i].rows) { row_i++; char_i = 0; }
	else ready_to_continue = 1;
}
static void db_update(int dt) {
	if (ready_to_continue) return;
	next_char_timer += dt;
	if (next_char_timer > 50) db_next_char();
}
static void db_skip(void) {
	row_i = pages[page_i].rows - 1;
	char_i = cur_char_count() - 1;
	if (char_i < 0) char_i = 0;
	ready_to_continue = 1;
}
// returns 1 if more dialog
static int db_continue(void) {
	if (page_i + 1 < npages) {
		ready_to_continue = 0;
		page_i++; row_i = 0; char_i = 0;
		return 1;
	}
	dialog_active = 0;
	return 0;
}

// ---------------------------------------------------------------------------------------------
// evaluation
static int truthy(Value v) { return (v.t == V_BOOL || v.t == V_NUM) && v.n == 1; } // JS: val == true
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

static Value eval(Node* n);
static Value eval_func(Node* n) {
	Value args[8]; int na = 0;
	for (Node* a = n->first; a && na < 8; a = a->next) args[na++] = eval(a);
	const char* f = n->name;
	if (!strcmp(f, "print") || !strcmp(f, "say")) { if (na > 0 && args[0].t != V_NULL) db_add_text(to_str(args[0])); }
	else if (!strcmp(f, "br")) db_add_linebreak();
	else if (!strcmp(f, "rbw")) active_fx ^= FX_RBW;
	else if (!strcmp(f, "clr1")) active_fx ^= FX_CLR1;
	else if (!strcmp(f, "clr2")) active_fx ^= FX_CLR2;
	else if (!strcmp(f, "clr3")) active_fx ^= FX_CLR3;
	else if (!strcmp(f, "wvy")) active_fx ^= FX_WVY;
	else if (!strcmp(f, "shk")) active_fx ^= FX_SHK;
	else if (!strcmp(f, "item")) {
		int it = na > 0 ? find_item(to_str(args[0])) : -1;
		if (it < 0 && na > 0) { // by name: not tracked, fall back to id only
		}
		return vnum(it >= 0 && player_idx >= 0 ? sprites[player_idx].inv[it] : 0);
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
// game state
static int is_narrating, is_ending;
static int anim_counter, anim_tick;
static int cur_dir = -1, hold_timer;
static unsigned ignored_keys;

static void start_dialog_node(Node* root) {
	db_reset();
	effect_time = 0;
	centered = is_narrating;
	eval(root);
	if (!dialog_active) is_narrating = 0; // empty dialog ends at once
}
static void start_narrating(const char* text, int end) {
	is_narrating = 1;
	is_ending = end;
	if (!text || !text[0]) { is_narrating = 0; return; }
	start_dialog_node(compile(text));
}
static void start_dialog_id(const char* id) {
	int d = id ? find_dialog(id) : -1;
	if (d < 0 || !dialogs[d].text[0]) return;
	if (!dialogs[d].compiled) dialogs[d].compiled = compile(dialogs[d].text);
	start_dialog_node(dialogs[d].compiled);
}

static const char* gamedata_src;
static int load_world(void) {
	arena_used = 0;
	npals = nrooms = ntiles = nitems = nsprites = ndialogs = nendings = nvardefs = nstarts = nvars = 0;
	memset(room_item_ids, 0, sizeof room_item_ids);
	memset(rooms, 0, sizeof rooms);
	memset(sprites, 0, sizeof sprites);
	memset(tiles, 0, sizeof tiles);
	memset(items, 0, sizeof items);
	memset(dialogs, 0, sizeof dialogs);
	memset(endings, 0, sizeof endings);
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
	is_narrating = is_ending = 0;
	cur_dir = -1; hold_timer = 0;
	anim_tick = 0;
	db_reset();
	start_narrating(title, 0);
	return 0;
}

int bitsy_load(const char* gamedata, const char* fontdata) {
	if (!arena) arena = malloc(arena_size);
	if (!arena) { snprintf(err_msg, sizeof err_msg, "out of memory"); return -1; }
	load_font(fontdata);
	gamedata_src = gamedata;
	return load_world();
}

static Sprite* player(void) { return player_idx >= 0 ? &sprites[player_idx] : NULL; }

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
	for (int k = 0; k < r->nitems; k++) {
		if (r->items[k].x == p->x && r->items[k].y == p->y) {
			int it = r->items[k].item;
			memmove(&r->items[k], &r->items[k + 1], sizeof(ItemPlace) * (r->nitems - k - 1));
			r->nitems--;
			p->inv[it]++;
			if (items[it].dlg) start_dialog_id(items[it].dlg);
			break;
		}
	}
	if (end) {
		int e = find_ending(end->id);
		start_narrating(e >= 0 ? endings[e].text : "", 1);
	} else if (ext) {
		if (ext->destRoom >= 0) {
			p->room = ext->destRoom; p->x = ext->dx; p->y = ext->dy;
			cur_room = ext->destRoom;
		}
	} else if (spr >= 0) {
		Sprite* s = &sprites[spr];
		char id[64];
		const char* dlg = s->d.dlg;
		if (!dlg) { snprintf(id, sizeof id, "%s", s->d.id); dlg = id; }
		start_dialog_id(dlg);
	}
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
static Rgb pal_color(int pal, int idx) {
	Rgb black = { 0, 0, 0 };
	if (pal < 0 || pal >= npals) return black;
	if (idx < 0 || idx >= pals[pal].n) return idx == 0 ? black : (Rgb){ 255, 255, 255 };
	return pals[pal].c[idx];
}
static int cur_pal(void) { return cur_room >= 0 ? rooms[cur_room].palIdx : 0; }

static void fill(uint32_t c) { for (int i = 0; i < BITSY_FB_W * BITSY_FB_H; i++) fb[i] = c; }

static void draw_drawing(const Drawing* d, int pal, int tx, int ty) {
	int f = d->nframes > 1 ? anim_tick % d->nframes : 0;
	Rgb bg = pal_color(pal, 0), fg = pal_color(pal, d->col);
	uint32_t cb = rgba(bg.r, bg.g, bg.b), cf = rgba(fg.r, fg.g, fg.b);
	for (int y = 0; y < 8; y++) {
		uint8_t row = d->frames[f].rows[y];
		uint32_t* line = fb + (ty * 16 + y * 2) * BITSY_FB_W + tx * 16;
		for (int x = 0; x < 8; x++) {
			uint32_t c = (row & (0x80 >> x)) ? cf : cb;
			line[x * 2] = line[x * 2 + 1] = c;
			line[BITSY_FB_W + x * 2] = line[BITSY_FB_W + x * 2 + 1] = c;
		}
	}
}

static void draw_room(void) {
	Room* r = &rooms[cur_room];
	int pal = r->palIdx;
	Rgb bg = pal_color(pal, 0);
	fill(rgba(bg.r, bg.g, bg.b));
	for (int y = 0; y < 16; y++)
		for (int x = 0; x < 16; x++)
			if (r->tiles[y][x] >= 0) draw_drawing(&tiles[r->tiles[y][x]], pal, x, y);
	for (int k = 0; k < r->nitems; k++) draw_drawing(&items[r->items[k].item], pal, r->items[k].x, r->items[k].y);
	for (int i = 0; i < nsprites; i++)
		if (sprites[i].room == cur_room && sprites[i].x >= 0 && sprites[i].x < 16 && sprites[i].y >= 0 && sprites[i].y < 16)
			draw_drawing(&sprites[i].d, pal, sprites[i].x, sprites[i].y);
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

static void draw_textbox(void) {
	// layout in Bitsy canvas pixels / 2 (canvas is 512 = 4x; our buffer is 2x)
	const int boxW = 104 * 2;
	const int boxH = (2 * 3 + ((font_h + 1) / 2) * 2 + 5) * 2;
	int left = 12 * 2, top;
	Sprite* p = player();
	if (centered) top = (int)((64 - (boxH / 2) / 2.0f) * 2);
	else if (p && p->y < 8) top = (128 - 12) * 2 - boxH;
	else top = 12 * 2;
	for (int y = 0; y < boxH; y++)
		for (int x = 0; x < boxW; x++) fb[(top + y) * BITSY_FB_W + left + x] = 0xFF000000u;
	// characters
	Page* pg = &pages[page_i];
	for (int r = 0; r <= row_i && r < pg->rows; r++) {
		int count = (r == row_i) ? char_i + 1 : pg->len[r];
		if (count > pg->len[r]) count = pg->len[r];
		int leftPos = 0;
		for (int c = 0; c < count; c++) {
			DChar* d = &pg->c[r][c];
			const Glyph* g = glyph(d->cp);
			float ox = g->ox, oy = g->oy; // canvas px
			int cr = 255, cg = 255, cbl = 255;
			if (d->fx & FX_RBW) {
				float h = fabsf(sinf((effect_time / 600.0f) - (c / 8.0f)));
				hsl_to_rgb(h, 1, 0.5f, &cr, &cg, &cbl);
			}
			if (d->fx & (FX_CLR1 | FX_CLR2 | FX_CLR3)) {
				int idx = (d->fx & FX_CLR1) ? 0 : (d->fx & FX_CLR2) ? 1 : 2;
				Rgb col = pal_color(cur_pal(), idx);
				cr = col.r; cg = col.g; cbl = col.b;
			}
			if (d->fx & FX_WVY) oy += sinf((effect_time / 250.0f) - (c / 2.0f)) * 4;
			if (d->fx & FX_SHK) {
				float t = effect_time;
				oy += 3 * sinf(t * 0.1f - c * 0.5f) * cosf(t * 0.3f - c * 0.2f) * sinf(t * 2.0f - r * 1.0f);
				ox += 3 * cosf(t * 0.1f - r * 1.0f) * sinf(t * 3.0f - c * 0.7f) * cosf(t * 0.2f - c * 0.3f);
			}
			uint32_t col = rgba(cr, cg, cbl);
			// bitsy: top = 4*scale + row*2*scale + row*fontH*2 + floor(oy) in canvas px (scale 4)
			int ctop = top + (16 + r * 8 + r * font_h * 2 + (int)floorf(oy)) / 2;
			int cleft = left + (16 + leftPos * 2 + (int)floorf(ox)) / 2;
			if (g->data)
				for (int y = 0; y < g->h; y++)
					for (int x = 0; x < g->w; x++) {
						if (!g->data[y * g->w + x]) continue;
						int px = cleft + x, py = ctop + y;
						if (px < left || px >= left + boxW || py < top || py >= top + boxH) continue;
						fb[py * BITSY_FB_W + px] = col;
					}
			leftPos += g->spacing;
		}
	}
	// next-page arrow
	if (ready_to_continue) {
		static const uint8_t arrow[3][5] = { { 1, 1, 1, 1, 1 }, { 0, 1, 1, 1, 0 }, { 0, 0, 1, 0, 0 } };
		int at = top + boxH - 5 * 2, al = left + boxW - 9 * 2;
		for (int y = 0; y < 3; y++)
			for (int x = 0; x < 5; x++)
				if (arrow[y][x])
					for (int sy = 0; sy < 2; sy++)
						for (int sx = 0; sx < 2; sx++) fb[(at + y * 2 + sy) * BITSY_FB_W + al + x * 2 + sx] = 0xFFFFFFFFu;
	}
}

// ---------------------------------------------------------------------------------------------
// frame
static int key_dir(unsigned held) {
	held &= ~ignored_keys;
	if (held & BTN_LEFT) return 2;
	if (held & BTN_RIGHT) return 3;
	if (held & BTN_UP) return 0;
	if (held & BTN_DOWN) return 1;
	return -1;
}

void bitsy_update(int dt, unsigned held, unsigned pressed) {
	if (dt > 100) dt = 100;
	ignored_keys &= held; // released keys are no longer ignored
	if (pressed & BTN_START) { load_world(); return; }

	// input
	if (dialog_active) {
		if (pressed & BTN_A) {
			if (ready_to_continue) {
				if (!db_continue()) {
					ignored_keys = held;
					is_narrating = 0; // onExitDialog
					cur_dir = -1;
				}
			} else db_skip();
		}
	} else if (is_ending) {
		if (pressed & BTN_A) { load_world(); return; }
	} else {
		int prev = cur_dir;
		cur_dir = key_dir(held);
		if (cur_dir != -1 && cur_dir != prev) { move_player(cur_dir); hold_timer = 500; }
	}

	// animation (only while the world is shown)
	if (!is_narrating && !is_ending) {
		anim_counter += dt;
		if (anim_counter >= 400) { anim_tick++; anim_counter = 0; }
	}

	// draw
	if (!is_narrating && !is_ending && cur_room >= 0) draw_room();
	else { Rgb bg = pal_color(cur_pal(), 0); fill(rgba(bg.r, bg.g, bg.b)); }
	if (dialog_active) {
		effect_time += dt;
		draw_textbox();
		db_update(dt);
	}

	// hold to move
	if (!dialog_active && !is_ending && cur_dir != -1) {
		hold_timer -= dt;
		if (hold_timer <= 0) { move_player(cur_dir); hold_timer = 150; }
	}
}

const char* bitsy_cur_room(void) { return cur_room >= 0 ? rooms[cur_room].id : "-"; }
void bitsy_player_pos(int* x, int* y) { Sprite* p = player(); *x = p ? p->x : -1; *y = p ? p->y : -1; }
int bitsy_dialog_active(void) { return dialog_active; }
int bitsy_is_ending(void) { return is_ending; }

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

uint32_t bitsy_bg(void) { Rgb c = pal_color(cur_pal(), 0); return rgba(c.r, c.g, c.b); }
