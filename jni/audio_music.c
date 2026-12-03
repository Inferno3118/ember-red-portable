#include "audio_music.h"

#include <SLES/OpenSLES.h>
#include <SLES/OpenSLES_Android.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaExtractor.h>
#include <media/NdkMediaFormat.h>

#include <android/log.h>
#include <dirent.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "FireRedAudio", __VA_ARGS__)
#define OUT_RATE       44100u
#define OUT_FRAMES     1024u
#define GBA_RING_CAP   16384u
#define MUSIC_RING_CAP 32768u
#define MAX_TRACKS     64

typedef struct PcmRing {
    int16_t*        buf;
    size_t          cap; /* in stereo frames */
    size_t          r;
    size_t          w;
    size_t          count;
    pthread_mutex_t mtx;
} PcmRing;

static void ring_init(PcmRing* ring, size_t cap_frames) {
    ring->buf = (int16_t*)calloc(cap_frames * 2u, sizeof(int16_t));
    ring->cap = cap_frames;
    ring->r = ring->w = ring->count = 0;
    pthread_mutex_init(&ring->mtx, NULL);
}

static void ring_free(PcmRing* ring) {
    free(ring->buf);
    ring->buf = NULL;
    pthread_mutex_destroy(&ring->mtx);
}

static void ring_clear(PcmRing* ring) {
    pthread_mutex_lock(&ring->mtx);
    ring->r = ring->w = ring->count = 0;
    pthread_mutex_unlock(&ring->mtx);
}

static void ring_push_resampled(PcmRing* ring, const int16_t* src, size_t src_frames,
                                int channels, uint32_t src_rate, double* phase_acc) {
    if (!src || src_frames == 0 || src_rate == 0 || !ring->buf) return;
    double step = (double)src_rate / (double)OUT_RATE;

    pthread_mutex_lock(&ring->mtx);
    while (*phase_acc < (double)src_frames) {
        size_t idx = (size_t)(*phase_acc);
        int16_t l = (channels >= 2) ? src[idx * channels] : src[idx];
        int16_t r = (channels >= 2) ? src[idx * channels + 1] : l;
        if (ring->count < ring->cap) {
            ring->buf[ring->w * 2]     = l;
            ring->buf[ring->w * 2 + 1] = r;
            ring->w = (ring->w + 1) % ring->cap;
            ring->count++;
        }
        *phase_acc += step;
    }
    *phase_acc -= (double)src_frames;
    pthread_mutex_unlock(&ring->mtx);
}

static size_t ring_pop(PcmRing* ring, int16_t* dst, size_t frames) {
    pthread_mutex_lock(&ring->mtx);
    size_t n = (frames < ring->count) ? frames : ring->count;
    for (size_t i = 0; i < n; ++i) {
        dst[i * 2]     = ring->buf[ring->r * 2];
        dst[i * 2 + 1] = ring->buf[ring->r * 2 + 1];
        ring->r = (ring->r + 1) % ring->cap;
    }
    ring->count -= n;
    pthread_mutex_unlock(&ring->mtx);
    return n;
}

static size_t ring_count(PcmRing* ring) {
    pthread_mutex_lock(&ring->mtx);
    size_t c = ring->count;
    pthread_mutex_unlock(&ring->mtx);
    return c;
}

/* =========================================================================
 * Global Audio & Music State
 * ========================================================================= */
static PcmRing g_gba_ring;
static PcmRing g_music_ring;
static double  g_gba_phase = 0.0;

static volatile int  g_game_vol  = 10; /* 0..10 */
static volatile int  g_music_vol = 7;  /* 0..10 */

static SLObjectItf                   g_sl_engine = NULL;
static SLEngineItf                   g_sl_engine_if = NULL;
static SLObjectItf                   g_sl_mix = NULL;
static SLObjectItf                   g_sl_player = NULL;
static SLPlayItf                     g_sl_play_if = NULL;
static SLAndroidSimpleBufferQueueItf g_sl_bq_if = NULL;
static int16_t                       g_out_bufs[2][OUT_FRAMES * 2];
static int                           g_out_idx = 0;
static bool                          g_audio_ready = false;
static pthread_mutex_t               g_sl_mtx = PTHREAD_MUTEX_INITIALIZER;
static volatile int64_t              g_last_cb_ms = 0;
static volatile bool                 g_reinit_requested = false;

static int64_t now_ms_mono(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL;
}

static pthread_t       g_music_thread;
static pthread_mutex_t g_music_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_music_cond = PTHREAD_COND_INITIALIZER;
static bool            g_music_quit = false;
static bool            g_has_dir = false;
static bool            g_music_playing = false;
static bool            g_app_paused = false;
static bool            g_track_changed = false;
static char            g_tracks[MAX_TRACKS][512];
static int             g_track_fds[MAX_TRACKS];
static char            g_titles[MAX_TRACKS][64];
static int             g_track_count = 0;
static int             g_track_idx = 0;

static void opensl_callback(SLAndroidSimpleBufferQueueItf bq, void* ctx) {
    (void)ctx;
    g_last_cb_ms = now_ms_mono();
    int16_t* out = g_out_bufs[g_out_idx];
    g_out_idx ^= 1;

    int16_t gba_tmp[OUT_FRAMES * 2];
    int16_t mus_tmp[OUT_FRAMES * 2];
    size_t gn = ring_pop(&g_gba_ring, gba_tmp, OUT_FRAMES);
    size_t mn = g_music_playing ? ring_pop(&g_music_ring, mus_tmp, OUT_FRAMES) : 0;

    int gv = g_game_vol;
    int mv = g_music_vol;

    for (size_t i = 0; i < OUT_FRAMES * 2; ++i) {
        int32_t s = 0;
        if (i < gn * 2) s += ((int32_t)gba_tmp[i] * gv) / 10;
        if (i < mn * 2) s += ((int32_t)mus_tmp[i] * mv) / 10;
        if (s > 32767) s = 32767;
        if (s < -32768) s = -32768;
        out[i] = (int16_t)s;
    }
    (*bq)->Enqueue(bq, out, OUT_FRAMES * 2 * sizeof(int16_t));
}

static bool has_audio_ext(const char* name) {
    const char* dot = strrchr(name, '.');
    if (!dot) return false;
    return strcasecmp(dot, ".mp3") == 0 || strcasecmp(dot, ".m4a") == 0 ||
           strcasecmp(dot, ".aac") == 0 || strcasecmp(dot, ".ogg") == 0 ||
           strcasecmp(dot, ".wav") == 0 || strcasecmp(dot, ".flac") == 0;
}

static void decode_current_track(const char* path, int saf_fd) {
    int fd = (saf_fd >= 0) ? dup(saf_fd) : open(path, O_RDONLY);
    if (fd < 0) return;
    lseek(fd, 0, SEEK_SET);
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size <= 0) { close(fd); return; }

    AMediaExtractor* ex = AMediaExtractor_new();
    if (AMediaExtractor_setDataSourceFd(ex, fd, 0, st.st_size) != AMEDIA_OK) {
        AMediaExtractor_delete(ex);
        close(fd);
        return;
    }

    int track_idx = -1;
    AMediaFormat* fmt = NULL;
    const char* mime = NULL;
    size_t num_tracks = AMediaExtractor_getTrackCount(ex);
    for (size_t i = 0; i < num_tracks; ++i) {
        AMediaFormat* f = AMediaExtractor_getTrackFormat(ex, i);
        const char* m = NULL;
        if (AMediaFormat_getString(f, "mime", &m) && m && strncmp(m, "audio/", 6) == 0) {
            track_idx = (int)i;
            fmt = f;
            mime = m;
            break;
        }
        AMediaFormat_delete(f);
    }
    if (track_idx < 0 || !fmt || !mime) {
        AMediaExtractor_delete(ex);
        close(fd);
        return;
    }

    AMediaExtractor_selectTrack(ex, (size_t)track_idx);
    AMediaCodec* codec = AMediaCodec_createDecoderByType(mime);
    if (!codec || AMediaCodec_configure(codec, fmt, NULL, NULL, 0) != AMEDIA_OK ||
        AMediaCodec_start(codec) != AMEDIA_OK) {
        if (codec) AMediaCodec_delete(codec);
        AMediaFormat_delete(fmt);
        AMediaExtractor_delete(ex);
        close(fd);
        return;
    }

    int32_t sr = 44100, ch = 2;
    AMediaFormat_getInt32(fmt, "sample-rate", &sr);
    AMediaFormat_getInt32(fmt, "channel-count", &ch);
    double phase = 0.0;
    bool saw_eof = false, out_eof = false;

    while (!out_eof) {
        pthread_mutex_lock(&g_music_mtx);
        bool stop = g_music_quit || g_track_changed || !g_music_playing;
        bool paused = g_app_paused;
        pthread_mutex_unlock(&g_music_mtx);
        if (stop) break;
        if (paused) { usleep(20000); continue; }

        while (ring_count(&g_music_ring) > MUSIC_RING_CAP - 4096) {
            pthread_mutex_lock(&g_music_mtx);
            bool s2 = g_music_quit || g_track_changed || !g_music_playing;
            bool p2 = g_app_paused;
            pthread_mutex_unlock(&g_music_mtx);
            if (s2) break;
            if (p2) { usleep(20000); continue; }
            usleep(10000);
        }

        if (!saw_eof) {
            ssize_t in_idx = AMediaCodec_dequeueInputBuffer(codec, 5000);
            if (in_idx >= 0) {
                size_t in_sz = 0;
                uint8_t* in_buf = AMediaCodec_getInputBuffer(codec, (size_t)in_idx, &in_sz);
                ssize_t sample_sz = AMediaExtractor_readSampleData(ex, in_buf, in_sz);
                if (sample_sz < 0) {
                    AMediaCodec_queueInputBuffer(codec, (size_t)in_idx, 0, 0, 0, AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM);
                    saw_eof = true;
                } else {
                    int64_t pts = AMediaExtractor_getSampleTime(ex);
                    AMediaCodec_queueInputBuffer(codec, (size_t)in_idx, 0, (size_t)sample_sz, (uint64_t)pts, 0);
                    AMediaExtractor_advance(ex);
                }
            }
        }

        AMediaCodecBufferInfo info;
        ssize_t out_idx = AMediaCodec_dequeueOutputBuffer(codec, &info, 5000);
        if (out_idx >= 0) {
            size_t out_sz = 0;
            uint8_t* obuf = AMediaCodec_getOutputBuffer(codec, (size_t)out_idx, &out_sz);
            if (obuf && info.size > 0 && ch > 0) {
                size_t frames = (size_t)info.size / (sizeof(int16_t) * (size_t)ch);
                ring_push_resampled(&g_music_ring, (const int16_t*)(obuf + info.offset), frames, ch, (uint32_t)sr, &phase);
            }
            if (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) out_eof = true;
            AMediaCodec_releaseOutputBuffer(codec, (size_t)out_idx, false);
        } else if (out_idx == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
            AMediaFormat* nf = AMediaCodec_getOutputFormat(codec);
            AMediaFormat_getInt32(nf, "sample-rate", &sr);
            AMediaFormat_getInt32(nf, "channel-count", &ch);
            AMediaFormat_delete(nf);
        }
    }

    AMediaCodec_stop(codec);
    AMediaCodec_delete(codec);
    AMediaFormat_delete(fmt);
    AMediaExtractor_delete(ex);
    close(fd);

    if (out_eof) {
        pthread_mutex_lock(&g_music_mtx);
        if (!g_track_changed && g_track_count > 0) {
            g_track_idx = (g_track_idx + 1) % g_track_count;
        }
        pthread_mutex_unlock(&g_music_mtx);
    }
}

static void* music_thread_main(void* arg) {
    (void)arg;
    while (true) {
        pthread_mutex_lock(&g_music_mtx);
        while (!g_music_quit && (!g_music_playing || g_track_count <= 0)) {
            pthread_cond_wait(&g_music_cond, &g_music_mtx);
        }
        if (g_music_quit) { pthread_mutex_unlock(&g_music_mtx); break; }
        g_track_changed = false;
        char path[512];
        int sfd = g_track_fds[g_track_idx];
        snprintf(path, sizeof(path), "%s", g_tracks[g_track_idx]);
        pthread_mutex_unlock(&g_music_mtx);

        decode_current_track(path, sfd);
    }
    return NULL;
}

static void create_opensl_output_locked(void) {
    if (slCreateEngine(&g_sl_engine, 0, NULL, 0, NULL, NULL) != SL_RESULT_SUCCESS) return;
    (*g_sl_engine)->Realize(g_sl_engine, SL_BOOLEAN_FALSE);
    (*g_sl_engine)->GetInterface(g_sl_engine, SL_IID_ENGINE, &g_sl_engine_if);
    (*g_sl_engine_if)->CreateOutputMix(g_sl_engine_if, &g_sl_mix, 0, NULL, NULL);
    (*g_sl_mix)->Realize(g_sl_mix, SL_BOOLEAN_FALSE);

    SLDataLocator_AndroidSimpleBufferQueue loc_bq = {SL_DATALOCATOR_ANDROIDSIMPLEBUFFERQUEUE, 2};
    SLDataFormat_PCM fmt_pcm = {
        SL_DATAFORMAT_PCM, 2, SL_SAMPLINGRATE_44_1,
        SL_PCMSAMPLEFORMAT_FIXED_16, SL_PCMSAMPLEFORMAT_FIXED_16,
        SL_SPEAKER_FRONT_LEFT | SL_SPEAKER_FRONT_RIGHT, SL_BYTEORDER_LITTLEENDIAN
    };
    SLDataSource src = {&loc_bq, &fmt_pcm};
    SLDataLocator_OutputMix loc_mix = {SL_DATALOCATOR_OUTPUTMIX, g_sl_mix};
    SLDataSink sink = {&loc_mix, NULL};
    const SLInterfaceID ids[1] = {SL_IID_BUFFERQUEUE};
    const SLboolean req[1] = {SL_BOOLEAN_TRUE};

    if ((*g_sl_engine_if)->CreateAudioPlayer(g_sl_engine_if, &g_sl_player, &src, &sink, 1, ids, req) != SL_RESULT_SUCCESS) return;
    (*g_sl_player)->Realize(g_sl_player, SL_BOOLEAN_FALSE);
    (*g_sl_player)->GetInterface(g_sl_player, SL_IID_PLAY, &g_sl_play_if);
    (*g_sl_player)->GetInterface(g_sl_player, SL_IID_BUFFERQUEUE, &g_sl_bq_if);
    (*g_sl_bq_if)->RegisterCallback(g_sl_bq_if, opensl_callback, NULL);

    g_out_idx = 0;
    g_last_cb_ms = now_ms_mono();
    memset(g_out_bufs, 0, sizeof(g_out_bufs));
    (*g_sl_play_if)->SetPlayState(g_sl_play_if, SL_PLAYSTATE_PLAYING);
    (*g_sl_bq_if)->Enqueue(g_sl_bq_if, g_out_bufs[0], OUT_FRAMES * 2 * sizeof(int16_t));
    (*g_sl_bq_if)->Enqueue(g_sl_bq_if, g_out_bufs[1], OUT_FRAMES * 2 * sizeof(int16_t));
}

static void destroy_opensl_output_locked(void) {
    if (g_sl_player) {
        if (g_sl_play_if) (*g_sl_play_if)->SetPlayState(g_sl_play_if, SL_PLAYSTATE_STOPPED);
        (*g_sl_player)->Destroy(g_sl_player);
        g_sl_player = NULL;
        g_sl_play_if = NULL;
        g_sl_bq_if = NULL;
    }
    if (g_sl_mix)    { (*g_sl_mix)->Destroy(g_sl_mix); g_sl_mix = NULL; }
    if (g_sl_engine) { (*g_sl_engine)->Destroy(g_sl_engine); g_sl_engine = NULL; g_sl_engine_if = NULL; }
}

void audio_init(void) {
    if (g_audio_ready) return;
    for (int i = 0; i < MAX_TRACKS; ++i) g_track_fds[i] = -1;
    ring_init(&g_gba_ring, GBA_RING_CAP);
    ring_init(&g_music_ring, MUSIC_RING_CAP);

    pthread_mutex_lock(&g_sl_mtx);
    create_opensl_output_locked();
    pthread_mutex_unlock(&g_sl_mtx);

    g_music_quit = false;
    pthread_create(&g_music_thread, NULL, music_thread_main, NULL);
    g_audio_ready = true;
    LOGI("OpenSL ES audio initialized @ 44100 Hz");
}

void audio_set_paused(bool paused) {
    pthread_mutex_lock(&g_music_mtx);
    g_app_paused = paused;
    pthread_cond_broadcast(&g_music_cond);
    pthread_mutex_unlock(&g_music_mtx);

    pthread_mutex_lock(&g_sl_mtx);
    if (g_sl_play_if) {
        (*g_sl_play_if)->SetPlayState(g_sl_play_if, paused ? SL_PLAYSTATE_PAUSED : SL_PLAYSTATE_PLAYING);
        if (!paused) g_last_cb_ms = now_ms_mono();
    }
    pthread_mutex_unlock(&g_sl_mtx);
}

void audio_reinit_output(void) {
    g_reinit_requested = true;
}

void audio_watchdog_tick(void) {
    if (!g_audio_ready || g_app_paused) return;
    int64_t now = now_ms_mono();
    if (g_reinit_requested || (g_last_cb_ms > 0 && now - g_last_cb_ms > 1000)) {
        g_reinit_requested = false;
        pthread_mutex_lock(&g_sl_mtx);
        if (g_sl_play_if && g_sl_bq_if) {
            g_out_idx = 0;
            g_last_cb_ms = now;
            memset(g_out_bufs, 0, sizeof(g_out_bufs));
            (*g_sl_bq_if)->Clear(g_sl_bq_if);
            (*g_sl_play_if)->SetPlayState(g_sl_play_if, SL_PLAYSTATE_PLAYING);
            (*g_sl_bq_if)->Enqueue(g_sl_bq_if, g_out_bufs[0], OUT_FRAMES * 2 * sizeof(int16_t));
            (*g_sl_bq_if)->Enqueue(g_sl_bq_if, g_out_bufs[1], OUT_FRAMES * 2 * sizeof(int16_t));
        }
        pthread_mutex_unlock(&g_sl_mtx);
    }
}

void audio_shutdown(void) {
    if (!g_audio_ready) return;
    pthread_mutex_lock(&g_music_mtx);
    g_music_quit = true;
    pthread_cond_broadcast(&g_music_cond);
    pthread_mutex_unlock(&g_music_mtx);
    pthread_join(g_music_thread, NULL);

    pthread_mutex_lock(&g_sl_mtx);
    destroy_opensl_output_locked();
    pthread_mutex_unlock(&g_sl_mtx);
    ring_free(&g_gba_ring);
    ring_free(&g_music_ring);
    g_audio_ready = false;
}

void audio_push_gba_pcm(const int16_t* stereo_samples, size_t frame_count, uint32_t src_rate) {
    if (!g_audio_ready) return;
    ring_push_resampled(&g_gba_ring, stereo_samples, frame_count, 2, src_rate, &g_gba_phase);
}

void audio_set_volumes(int game_vol_0_10, int music_vol_0_10) {
    g_game_vol  = game_vol_0_10 < 0 ? 0 : (game_vol_0_10 > 10 ? 10 : game_vol_0_10);
    g_music_vol = music_vol_0_10 < 0 ? 0 : (music_vol_0_10 > 10 ? 10 : music_vol_0_10);
}

int audio_scan_music_dir(const char* dir_path) {
    if (!dir_path || !dir_path[0]) return 0;
    DIR* d = opendir(dir_path);
    if (!d) return 0;

    pthread_mutex_lock(&g_music_mtx);
    for (int i = 0; i < g_track_count; ++i) {
        if (g_track_fds[i] >= 0) { close(g_track_fds[i]); g_track_fds[i] = -1; }
    }
    g_has_dir = true;
    g_track_count = 0;
    g_track_idx = 0;
    g_track_changed = true;

    struct dirent* ent;
    while ((ent = readdir(d)) != NULL && g_track_count < MAX_TRACKS) {
        if (ent->d_name[0] == '.') continue;
        if (has_audio_ext(ent->d_name)) {
            g_track_fds[g_track_count] = -1;
            snprintf(g_tracks[g_track_count], sizeof(g_tracks[0]), "%s/%s", dir_path, ent->d_name);
            snprintf(g_titles[g_track_count], sizeof(g_titles[0]), "%s", ent->d_name);
            g_track_count++;
        }
    }
    closedir(d);
    ring_clear(&g_music_ring);
    pthread_cond_broadcast(&g_music_cond);
    int cnt = g_track_count;
    pthread_mutex_unlock(&g_music_mtx);
    return cnt;
}

void audio_set_saf_tracks(const int* fds, const char** titles, int count) {
    pthread_mutex_lock(&g_music_mtx);
    for (int i = 0; i < g_track_count; ++i) {
        if (g_track_fds[i] >= 0) { close(g_track_fds[i]); g_track_fds[i] = -1; }
    }
    g_has_dir = true;
    g_track_count = 0;
    g_track_idx = 0;
    g_track_changed = true;
    for (int i = 0; i < count && g_track_count < MAX_TRACKS; ++i) {
        g_track_fds[g_track_count] = fds[i];
        g_tracks[g_track_count][0] = '\0';
        snprintf(g_titles[g_track_count], sizeof(g_titles[0]), "%s", titles[i] ? titles[i] : "TRACK");
        g_track_count++;
    }
    ring_clear(&g_music_ring);
    pthread_cond_broadcast(&g_music_cond);
    pthread_mutex_unlock(&g_music_mtx);
}

void audio_clear_music(void) {
    pthread_mutex_lock(&g_music_mtx);
    g_music_playing = false;
    g_has_dir = false;
    g_track_changed = true;
    for (int i = 0; i < g_track_count; ++i) {
        if (g_track_fds[i] >= 0) { close(g_track_fds[i]); g_track_fds[i] = -1; }
    }
    g_track_count = 0;
    g_track_idx = 0;
    ring_clear(&g_music_ring);
    pthread_cond_broadcast(&g_music_cond);
    pthread_mutex_unlock(&g_music_mtx);
}

bool audio_has_music_dir(void) { return g_has_dir; }
int  audio_track_count(void) { return g_track_count; }
bool audio_music_is_playing(void) { return g_music_playing; }

void audio_music_toggle_play(void) {
    pthread_mutex_lock(&g_music_mtx);
    if (g_track_count > 0) {
        g_music_playing = !g_music_playing;
        pthread_cond_broadcast(&g_music_cond);
    }
    pthread_mutex_unlock(&g_music_mtx);
}

void audio_music_next(void) {
    pthread_mutex_lock(&g_music_mtx);
    if (g_track_count > 0) {
        g_track_idx = (g_track_idx + 1) % g_track_count;
        g_track_changed = true;
        ring_clear(&g_music_ring);
        pthread_cond_broadcast(&g_music_cond);
    }
    pthread_mutex_unlock(&g_music_mtx);
}

void audio_music_prev(void) {
    pthread_mutex_lock(&g_music_mtx);
    if (g_track_count > 0) {
        g_track_idx = (g_track_idx + g_track_count - 1) % g_track_count;
        g_track_changed = true;
        ring_clear(&g_music_ring);
        pthread_cond_broadcast(&g_music_cond);
    }
    pthread_mutex_unlock(&g_music_mtx);
}

const char* audio_music_current_title(void) {
    if (g_track_count <= 0) return "NO SONGS";
    return g_titles[g_track_idx];
}
