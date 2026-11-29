#ifndef PSP_AUDIO_H
#define PSP_AUDIO_H
typedef struct {
	unsigned blocks, underruns, loops, decoded_frames;
	unsigned max_read_us, max_decode_us;
	unsigned reopens, out_errors;   // music stream reopened (resume / read or decode errors), SRC output errors
} PspAudioStats;
// Sleep/resume (power callback in main.c): set while the PSP goes to sleep, cleared on resume with
// psp_resume_gen bumped. The audio threads do no file I/O or decoding while psp_suspending is set and
// reopen the music stream (file + sceMp3 handle) when psp_resume_gen changes.
extern volatile int psp_suspending;
extern volatile unsigned psp_resume_gen;
extern PspAudioStats psp_audio_stats;
void psp_audio_start(const char* music_path, int music_volume_percent); // music_path may be NULL
void psp_audio_stop(void);
const char* psp_audio_status(void);
#ifdef BITSY_SUSPEND_TEST
void psp_audio_test_drop_file(void); // debug build only: closes the music file like a lost ms0: handle
#endif
#endif
