#ifndef AUDIO_MUSIC_H
#define AUDIO_MUSIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void audio_init(void);
void audio_shutdown(void);
void audio_set_paused(bool paused);
void audio_reinit_output(void);
void audio_watchdog_tick(void);

/* Push GBA stereo int16 samples at src_rate (e.g., 32768 Hz) */
void audio_push_gba_pcm(const int16_t* stereo_samples, size_t frame_count, uint32_t src_rate);

/* 10-step volumes (0..10) */
void audio_set_volumes(int game_vol_0_10, int music_vol_0_10);

/* Custom music folder & playback */
int  audio_scan_music_dir(const char* dir_path);
void audio_set_saf_tracks(const int* fds, const char** titles, int count);
void audio_clear_music(void);
bool audio_has_music_dir(void);
int  audio_track_count(void);
void audio_music_toggle_play(void);
void audio_music_next(void);
void audio_music_prev(void);
bool audio_music_is_playing(void);
const char* audio_music_current_title(void);

#ifdef __cplusplus
}
#endif

#endif /* AUDIO_MUSIC_H */
