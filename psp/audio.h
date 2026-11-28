#ifndef PSP_AUDIO_H
#define PSP_AUDIO_H
typedef struct {
	unsigned blocks, underruns, loops, decoded_frames;
	unsigned max_read_us, max_decode_us;
} PspAudioStats;
extern PspAudioStats psp_audio_stats;
void psp_audio_start(const char* music_path, int music_volume_percent); // music_path may be NULL
void psp_audio_stop(void);
const char* psp_audio_status(void);
#endif
