// Minimal Bitsy 6.x player core (platform independent).
// Renders into a 256x256 32-bit buffer (0xAABBGGRR, i.e. PSP GU_PSM_8888 / little-endian RGBA bytes):
// one Bitsy tile pixel = 2x2, one font pixel = 1x1 (the same proportions as Bitsy's 512px canvas).
#ifndef BITSY_H
#define BITSY_H
#include <stdint.h>

#define BITSY_FB_W 256
#define BITSY_FB_H 256

enum {
	BTN_UP = 1, BTN_DOWN = 2, BTN_LEFT = 4, BTN_RIGHT = 8,
	BTN_A = 16,     // advance dialog / restart after an ending
	BTN_START = 32  // restart the game
};

// Loads the game (Bitsy game data text) and the font (Bitsy FONT format text). Both strings must
// stay valid while the game runs. Returns 0 on success, otherwise an error message is in bitsy_error().
// A FONT block in the game data named by DEFAULT_FONT wins over fontdata (which may then be NULL).
int bitsy_load(const char* gamedata, const char* fontdata);
// DEFAULT_FONT of the game data ("ascii_small" when absent): front ends look for fonts/<name>.txt.
// Returns 1 when the game data carries that font itself (a FONT block).
int bitsy_font_name(const char* gamedata, char* out, int n);
const char* bitsy_error(void);
// dt in milliseconds; held = buttons held now; pressed = buttons newly pressed this frame
void bitsy_update(int dt_ms, unsigned held, unsigned pressed);
uint32_t* bitsy_fb(void);
uint32_t bitsy_bg(void); // background colour of the current palette (for the screen border)
// debug helpers for the host test harness
const char* bitsy_cur_room(void);
void bitsy_player_pos(int* x, int* y);
int bitsy_dialog_active(void);
int bitsy_is_ending(void);
int bitsy_in_transition(void);
int bitsy_tile_info(int x, int y);
int bitsy_find_sprite_dialog(const char* dlg, int* x, int* y);
int bitsy_sound_active(void);
// hold-to-walk timing (Bitsy: 500 ms before repeating, then every 150 ms)
void bitsy_set_hold_timing(int delay_ms, int repeat_ms);
// audio thread: adds Bitsy's two pulse channels to an interleaved stereo s16 buffer
void bitsy_audio_mix(int16_t* out, int frames, int rate);
void bitsy_set_synth_volume(int percent);

#endif
