#ifndef PSP_AUDIO_H
#define PSP_AUDIO_H
void psp_audio_start(const char* music_path, int music_volume_percent); // music_path may be NULL
void psp_audio_stop(void);
const char* psp_audio_status(void);
#endif
