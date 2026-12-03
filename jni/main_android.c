#include <android/asset_manager.h>
#include <android/input.h>
#include <android/log.h>
#include <android/native_activity.h>
#include <android/native_window.h>
#include <jni.h>

#include "audio_music.h"
#include "firered_companion.h"

#include <mgba-util/audio-buffer.h>
#include <mgba-util/vfs.h>
#include <mgba/core/cheats.h>
#include <mgba/core/config.h>
#include <mgba/core/core.h>
#include <mgba/gba/interface.h>

#include <ctype.h>
#include <dirent.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "FireRedGBA", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "FireRedGBA", __VA_ARGS__)

#define GBA_WIDTH   240
#define GBA_HEIGHT  160
#define MAX_CHEATS  32
#define CHEATS_PER_PAGE 6

enum {
    GBA_KEY_A      = 1u << 0,
    GBA_KEY_B      = 1u << 1,
    GBA_KEY_SELECT = 1u << 2,
    GBA_KEY_START  = 1u << 3,
    GBA_KEY_RIGHT  = 1u << 4,
    GBA_KEY_LEFT   = 1u << 5,
    GBA_KEY_UP     = 1u << 6,
    GBA_KEY_DOWN   = 1u << 7,
    GBA_KEY_R      = 1u << 8,
    GBA_KEY_L      = 1u << 9
};

enum {
    BOOT_WELCOME    = 0,
    BOOT_DISCLAIMER = 1,
    BOOT_PICK_ROM   = 2,
    BOOT_READY      = 3
};

enum {
    MENU_NONE      = 0,
    MENU_SAVE      = 1,
    MENU_CHEATS    = 2,
    MENU_RAND      = 3,
    MENU_SETTINGS  = 4,
    MENU_MUSIC_DIR = 5,
    MENU_VOLUME    = 6,
    MENU_FILTER    = 7,
    MENU_DEX       = 8
};

enum {
    FILTER_NONE = 0,
    FILTER_BW,
    FILTER_VIVID,
    FILTER_SEPIA,
    FILTER_SCANLINE,
    FILTER_LCD,
    FILTER_NIGHT,
    FILTER_INVERT,
    FILTER_COUNT
};

enum {
    RAND_OFF        = 0,
    RAND_ENCOUNTERS = 1,
    RAND_EVOLUTIONS = 2,
    RAND_BOTH       = 3
};

typedef struct RandConfig {
    uint32_t magic;
    uint32_t seed;
    uint8_t  mode;
    uint8_t  locked;
    uint8_t  nuzlocke;
    uint8_t  held_item;
} RandConfig;

#define NUM_MOVABLE_BTNS 16
#define REWIND_SLOTS 20
#define THUMB_W 120
#define THUMB_H 80
#define UI_MAGIC 0x5549434Cu

typedef struct UiConfig {
    uint32_t magic;
    uint8_t  alpha;       /* 40..230 */
    uint8_t  color_idx;   /* 0..5 */
    uint8_t  game_vol;    /* 0..10 */
    uint8_t  music_vol;   /* 0..10 */
    uint8_t  filter_mode; /* 0..FILTER_COUNT-1 */
    uint8_t  autosave;    /* 0=OFF, 1=ON */
    uint8_t  haptics;     /* 0=OFF, 1=ON */
    uint8_t  btn_scale;   /* 70..140 (%) */
    char     music_dir[256];
    float    cx[NUM_MOVABLE_BTNS]; /* normalized center X (0..1) */
    float    cy[NUM_MOVABLE_BTNS]; /* normalized center Y (0..1) */
} UiConfig;

enum {
    ICON_NONE = 0,
    ICON_UP,
    ICON_DOWN,
    ICON_LEFT,
    ICON_RIGHT,
    ICON_PAUSE
};

typedef struct TouchRect {
    float x0, y0, x1, y1;
    uint32_t key_mask;
    int icon;
    const char* label;
} TouchRect;

typedef struct CheatEntry {
    char name[48];
    bool enabled;
    struct mCheatSet* set;
} CheatEntry;

typedef struct AppState {
    ANativeActivity* activity;
    pthread_t        thread;
    pthread_mutex_t  mutex;
    pthread_cond_t   cond;

    ANativeWindow*   window;
    AInputQueue*     input_queue;
    bool             resumed;
    bool             destroy_requested;

    uint32_t         hw_keys;
    uint32_t         touch_keys;
    int              win_w;
    int              win_h;

    int              speed_mult; /* 1, 2, 3, 4 */
    int              menu_mode;  /* MENU_NONE, MENU_SAVE, MENU_CHEATS */
    char             status_msg[128];

    CheatEntry       cheats[MAX_CHEATS];
    int              cheat_count;
    int              cheat_page;

    uint8_t*         clean_rom;
    uint8_t*         rom_data;
    size_t           rom_size;
    struct mCore*    core;
    struct VFile*    save_vf;
    char             internal_sav[512];
    char             export_sav[512];
    char             rom_file_path[512];
    char             autosave_path[512];
    char             autosave_thumb_path[512];
    int              boot_stage;
    bool             rom_load_pending;
    char             boot_err[64];
    char             app_music_dir[512];
    char             rand_cfg_path[512];
    char             ui_cfg_path[512];
    char             browse_dir[256];
    char             sub_dirs[32][64];
    int              sub_dir_count;
    int              browse_page;
    RandConfig       rand_cfg;
    UiConfig         ui_cfg;
    bool             layout_edit_mode;
    int              drag_btn_idx;
    int              pending_rand_mode; /* -1 if none, 0..3 awaiting confirm */
    int              lock_check_frames;
    int              nuzlocke_frames;
    int              autosave_frames;
    bool             autosave_pending;
    bool             import_reload_pending;
    uint32_t         turbo_mask;
    bool             turbo_arm_mode;
    int              turbo_frames;
    bool             controller_active;
    bool             gamepad_fast_fwd;
    int              dex_tab;       /* 0=PARTY, 1=BATTLE, 2=RADAR */
    int              dex_party_idx; /* 0..5 */
    uint8_t*         rewind_buf[REWIND_SLOTS];
    size_t           rewind_state_sz;
    int              rewind_head;
    int              rewind_count;
    int              rewind_frames;
    uint32_t         thumb_buf[THUMB_W * THUMB_H];
    bool             has_thumb;
    int64_t          thumb_ts;
    uint32_t         dead_mons[64];
    int              dead_mon_count;
    mColor           video_buf[GBA_WIDTH * GBA_HEIGHT];
} AppState;

static AppState* g_app_instance = NULL;

/* =========================================================================
 * Compact 5x7 Bitmap Font (ASCII 32..95, uppercase + digits + symbols)
 * ========================================================================= */
typedef struct Glyph5x7 {
    char ch;
    uint8_t cols[5];
} Glyph5x7;

static const Glyph5x7 g_font[] = {
    {' ', {0x00,0x00,0x00,0x00,0x00}}, {'!', {0x00,0x00,0x5F,0x00,0x00}},
    {'#', {0x14,0x7F,0x14,0x7F,0x14}},
    {'$', {0x24,0x2A,0x7F,0x2A,0x12}}, {'%', {0x23,0x13,0x08,0x64,0x62}},
    {'&', {0x36,0x49,0x55,0x22,0x50}}, {'\'', {0x00,0x05,0x03,0x00,0x00}},
    {'(', {0x00,0x1C,0x22,0x41,0x00}}, {')', {0x00,0x41,0x22,0x1C,0x00}},
    {'+', {0x08,0x08,0x3E,0x08,0x08}}, {',', {0x00,0x50,0x30,0x00,0x00}},
    {'-', {0x08,0x08,0x08,0x08,0x08}}, {'.', {0x00,0x60,0x60,0x00,0x00}},
    {'/', {0x20,0x10,0x08,0x04,0x02}}, {':', {0x00,0x36,0x36,0x00,0x00}},
    {'[', {0x00,0x7F,0x41,0x41,0x00}}, {']', {0x00,0x41,0x41,0x7F,0x00}},
    {'_', {0x40,0x40,0x40,0x40,0x40}},
    {'0', {0x3E,0x51,0x49,0x45,0x3E}}, {'1', {0x00,0x42,0x7F,0x40,0x00}},
    {'2', {0x42,0x61,0x51,0x49,0x46}}, {'3', {0x21,0x41,0x45,0x4B,0x31}},
    {'4', {0x18,0x14,0x12,0x7F,0x10}}, {'5', {0x27,0x45,0x45,0x45,0x39}},
    {'6', {0x3C,0x4A,0x49,0x49,0x30}}, {'7', {0x01,0x71,0x09,0x05,0x03}},
    {'8', {0x36,0x49,0x49,0x49,0x36}}, {'9', {0x06,0x49,0x49,0x29,0x1E}},
    {'A', {0x7E,0x11,0x11,0x11,0x7E}}, {'B', {0x7F,0x49,0x49,0x49,0x36}},
    {'C', {0x3E,0x41,0x41,0x41,0x22}}, {'D', {0x7F,0x41,0x41,0x22,0x1C}},
    {'E', {0x7F,0x49,0x49,0x49,0x41}}, {'F', {0x7F,0x09,0x09,0x09,0x01}},
    {'G', {0x3E,0x41,0x49,0x49,0x7A}}, {'H', {0x7F,0x08,0x08,0x08,0x7F}},
    {'I', {0x00,0x41,0x7F,0x41,0x00}}, {'J', {0x20,0x40,0x41,0x3F,0x01}},
    {'K', {0x7F,0x08,0x14,0x22,0x41}}, {'L', {0x7F,0x40,0x40,0x40,0x40}},
    {'M', {0x7F,0x02,0x0C,0x02,0x7F}}, {'N', {0x7F,0x04,0x08,0x10,0x7F}},
    {'O', {0x3E,0x41,0x41,0x41,0x3E}}, {'P', {0x7F,0x09,0x09,0x09,0x06}},
    {'Q', {0x3E,0x41,0x51,0x21,0x5E}}, {'R', {0x7F,0x09,0x19,0x29,0x46}},
    {'S', {0x46,0x49,0x49,0x49,0x31}}, {'T', {0x01,0x01,0x7F,0x01,0x01}},
    {'U', {0x3F,0x40,0x40,0x40,0x3F}}, {'V', {0x1F,0x20,0x40,0x20,0x1F}},
    {'W', {0x3F,0x40,0x38,0x40,0x3F}}, {'X', {0x63,0x14,0x08,0x14,0x63}},
    {'Y', {0x07,0x08,0x70,0x08,0x07}}, {'Z', {0x61,0x51,0x49,0x45,0x43}},
};

static const uint8_t* find_glyph(char c) {
    char u = (char)toupper((unsigned char)c);
    size_t n = sizeof(g_font) / sizeof(g_font[0]);
    for (size_t i = 0; i < n; ++i) {
        if (g_font[i].ch == u) {
            return g_font[i].cols;
        }
    }
    return g_font[0].cols;
}

static void draw_text_rgba(uint32_t* dst, int stride, int w, int h,
                           int x, int y, const char* text, int scale, uint32_t color) {
    if (!text) return;
    int cx = x;
    for (const char* p = text; *p; ++p) {
        const uint8_t* cols = find_glyph(*p);
        for (int col = 0; col < 5; ++col) {
            uint8_t bits = cols[col];
            for (int row = 0; row < 7; ++row) {
                if (bits & (1u << row)) {
                    for (int sy = 0; sy < scale; ++sy) {
                        int py = y + row * scale + sy;
                        if (py < 0 || py >= h) continue;
                        for (int sx = 0; sx < scale; ++sx) {
                            int px = cx + col * scale + sx;
                            if (px >= 0 && px < w) {
                                dst[py * stride + px] = color;
                            }
                        }
                    }
                }
            }
        }
        cx += 6 * scale;
    }
}

static void draw_text_centered(uint32_t* dst, int stride, int w, int h,
                               const TouchRect* r, const char* text, int scale, uint32_t color) {
    int len = (int)strlen(text);
    int tw = (len > 0) ? (len * 6 * scale - scale) : 0;
    int th = 7 * scale;
    int x = (int)((r->x0 + r->x1) * 0.5f) - tw / 2;
    int y = (int)((r->y0 + r->y1) * 0.5f) - th / 2;
    draw_text_rgba(dst, stride, w, h, x, y, text, scale, color);
}

static void draw_arrow_icon(uint32_t* dst, int stride, int w, int h,
                            const TouchRect* r, int icon, uint32_t color) {
    int cx = (int)((r->x0 + r->x1) * 0.5f);
    int cy = (int)((r->y0 + r->y1) * 0.5f);
    int sz = (int)((r->x1 - r->x0) * 0.24f);
    if (sz < 6) sz = 6;

    if (icon == ICON_PAUSE) {
        int bar_w = sz / 3; if (bar_w < 3) bar_w = 3;
        int gap = bar_w;
        for (int dy = -sz; dy <= sz; ++dy) {
            int py = cy + dy;
            if (py < 0 || py >= h) continue;
            for (int dx = -gap - bar_w; dx < -gap; ++dx) {
                int px = cx + dx;
                if (px >= 0 && px < w) dst[py * stride + px] = color;
            }
            for (int dx = gap; dx < gap + bar_w; ++dx) {
                int px = cx + dx;
                if (px >= 0 && px < w) dst[py * stride + px] = color;
            }
        }
        return;
    }

    for (int dy = -sz; dy <= sz; ++dy) {
        for (int dx = -sz; dx <= sz; ++dx) {
            bool hit = false;
            switch (icon) {
                case ICON_UP:    hit = (abs(dx) <= (dy + sz) / 2); break;
                case ICON_DOWN:  hit = (abs(dx) <= (sz - dy) / 2); break;
                case ICON_LEFT:  hit = (abs(dy) <= (dx + sz) / 2); break;
                case ICON_RIGHT: hit = (abs(dy) <= (sz - dx) / 2); break;
                default: break;
            }
            if (hit) {
                int px = cx + dx;
                int py = cy + dy;
                if (px >= 0 && px < w && py >= 0 && py < h) {
                    dst[py * stride + px] = color;
                }
            }
        }
    }
}

static void draw_gear_icon(uint32_t* dst, int stride, int w, int h,
                           const TouchRect* r, uint32_t color) {
    int cx = (int)((r->x0 + r->x1) * 0.5f);
    int cy = (int)((r->y0 + r->y1) * 0.5f);
    int rad = (int)((r->x1 - r->x0) * 0.30f);
    if (rad < 6) rad = 6;
    for (int dy = -rad - 3; dy <= rad + 3; ++dy) {
        for (int dx = -rad - 3; dx <= rad + 3; ++dx) {
            int d2 = dx * dx + dy * dy;
            bool ring = (d2 >= (rad * rad) / 4 && d2 <= rad * rad);
            bool tooth = (d2 > rad * rad && d2 <= (rad + 3) * (rad + 3)) &&
                         (abs(dx) <= 2 || abs(dy) <= 2 || abs(abs(dx) - abs(dy)) <= 2);
            if (ring || tooth) {
                int px = cx + dx, py = cy + dy;
                if (px >= 0 && px < w && py >= 0 && py < h) dst[py * stride + px] = color;
            }
        }
    }
}

static void draw_volume_icon(uint32_t* dst, int stride, int w, int h,
                             const TouchRect* r, uint32_t color) {
    int cx = (int)((r->x0 + r->x1) * 0.5f);
    int cy = (int)((r->y0 + r->y1) * 0.5f);
    int sz = (int)((r->x1 - r->x0) * 0.28f);
    if (sz < 6) sz = 6;
    for (int dy = -sz; dy <= sz; ++dy) {
        for (int dx = -sz; dx <= sz; ++dx) {
            bool body = (dx >= -sz && dx <= -sz / 3 && abs(dy) <= sz / 2);
            bool cone = (dx > -sz / 3 && dx <= sz / 3 && abs(dy) <= (sz / 2) + (dx + sz / 3));
            int d2 = dx * dx + dy * dy;
            bool wave = (dx > sz / 3 && d2 >= (sz * sz) / 2 && d2 <= sz * sz && abs(dy) <= dx);
            if (body || cone || wave) {
                int px = cx + dx, py = cy + dy;
                if (px >= 0 && px < w && py >= 0 && py < h) dst[py * stride + px] = color;
            }
        }
    }
}

static void draw_save_icon(uint32_t* dst, int stride, int w, int h,
                           const TouchRect* r, uint32_t color) {
    int cx = (int)((r->x0 + r->x1) * 0.5f);
    int cy = (int)((r->y0 + r->y1) * 0.5f);
    int sz = (int)((r->x1 - r->x0) * 0.28f);
    if (sz < 7) sz = 7;

    for (int dy = -sz; dy <= sz; ++dy) {
        int py = cy + dy;
        if (py < 0 || py >= h) continue;
        for (int dx = -sz; dx <= sz; ++dx) {
            int px = cx + dx;
            if (px < 0 || px >= w) continue;
            /* Chamfer top-right corner */
            if (dx - dy > sz + sz / 2) continue;
            bool outer_border = (dx <= -sz + 1 || dx >= sz - 1 || dy <= -sz + 1 || dy >= sz - 1 || dx - dy >= sz + sz / 2 - 1);
            /* Top metal shutter cutout */
            bool shutter_hole = (dy >= -sz + 2 && dy <= -sz / 4 && dx >= -sz / 2 && dx <= sz / 3);
            /* Bottom label cutout */
            bool label_hole = (dy >= sz / 6 && dy <= sz - 3 && dx >= -sz + 4 && dx <= sz - 4);
            if (outer_border || (!shutter_hole && !label_hole)) {
                dst[py * stride + px] = color;
            }
        }
    }
}

static void draw_squircle_rgba(uint32_t* dst, int stride, int w, int h,
                               const TouchRect* r, uint32_t fill_rgb, uint32_t border_rgba,
                               uint8_t alpha, int radius) {
    int x0 = (int)r->x0; if (x0 < 0) x0 = 0;
    int y0 = (int)r->y0; if (y0 < 0) y0 = 0;
    int x1 = (int)r->x1; if (x1 > w) x1 = w;
    int y1 = (int)r->y1; if (y1 > h) y1 = h;
    int rw = x1 - x0;
    int rh = y1 - y0;
    if (rw <= 2 || rh <= 2) return;
    if (radius * 2 > rw) radius = rw / 2;
    if (radius * 2 > rh) radius = rh / 2;

    uint8_t cr = (fill_rgb >> 0) & 0xFF;
    uint8_t cg = (fill_rgb >> 8) & 0xFF;
    uint8_t cb = (fill_rgb >> 16) & 0xFF;
    int r_sq = radius * radius;
    int inner_r = (radius > 2) ? (radius - 2) : 0;
    int inner_sq = inner_r * inner_r;

    for (int y = y0; y < y1; ++y) {
        uint32_t* row = dst + y * stride;
        int dy = 0;
        if (y < y0 + radius) dy = (y0 + radius) - y;
        else if (y >= y1 - radius) dy = y - (y1 - 1 - radius);

        for (int x = x0; x < x1; ++x) {
            int dx = 0;
            if (x < x0 + radius) dx = (x0 + radius) - x;
            else if (x >= x1 - radius) dx = x - (x1 - 1 - radius);

            int d2 = dx * dx + dy * dy;
            if (dx > 0 && dy > 0 && d2 > r_sq) {
                continue;
            }
            bool is_border = (x <= x0 + 1 || x >= x1 - 2 || y <= y0 + 1 || y >= y1 - 2 ||
                              (dx > 0 && dy > 0 && d2 >= inner_sq));
            if (is_border) {
                row[x] = border_rgba;
            } else {
                uint32_t bg = row[x];
                uint8_t br = (bg >> 0) & 0xFF;
                uint8_t bgc = (bg >> 8) & 0xFF;
                uint8_t bb = (bg >> 16) & 0xFF;
                uint8_t rr = (uint8_t)((cr * alpha + br * (255 - alpha)) / 255);
                uint8_t rg = (uint8_t)((cg * alpha + bgc * (255 - alpha)) / 255);
                uint8_t rb = (uint8_t)((cb * alpha + bb * (255 - alpha)) / 255);
                row[x] = 0xFF000000u | ((uint32_t)rb << 16) | ((uint32_t)rg << 8) | rr;
            }
        }
    }
}

/* =========================================================================
 * Layout & Touch Zones
 * ========================================================================= */
static void compute_default_layout(int w, int h, TouchRect out[NUM_MOVABLE_BTNS]) {
    float fw = (float)w, fh = (float)h;
    float pad = fh * 0.04f, btn = fh * 0.145f;

    /* 0..3: D-Pad */
    float cx = pad + btn * 1.55f, cy = fh - pad - btn * 1.55f;
    out[0] = (TouchRect){cx - btn * 0.52f, cy - btn * 1.52f, cx + btn * 0.52f, cy - btn * 0.48f, GBA_KEY_UP,    ICON_UP,    NULL};
    out[1] = (TouchRect){cx - btn * 0.52f, cy + btn * 0.48f, cx + btn * 0.52f, cy + btn * 1.52f, GBA_KEY_DOWN,  ICON_DOWN,  NULL};
    out[2] = (TouchRect){cx - btn * 1.52f, cy - btn * 0.52f, cx - btn * 0.48f, cy + btn * 0.52f, GBA_KEY_LEFT,  ICON_LEFT,  NULL};
    out[3] = (TouchRect){cx + btn * 0.48f, cy - btn * 0.52f, cx + btn * 1.52f, cy + btn * 0.52f, GBA_KEY_RIGHT, ICON_RIGHT, NULL};

    /* 4..5: B / A */
    float bx = fw - pad - btn * 2.45f, by = fh - pad - btn * 1.15f;
    float ax = fw - pad - btn * 1.15f, ay = fh - pad - btn * 1.95f;
    out[4] = (TouchRect){bx, by, bx + btn * 1.15f, by + btn * 1.15f, GBA_KEY_B, ICON_NONE, "B"};
    out[5] = (TouchRect){ax, ay, ax + btn * 1.15f, ay + btn * 1.15f, GBA_KEY_A, ICON_NONE, "A"};

    /* 6..7: SEL / STA */
    float sw = btn * 1.25f, sh = btn * 0.58f, sy = fh - pad - sh;
    out[6] = (TouchRect){fw * 0.5f - sw - pad * 0.5f, sy, fw * 0.5f - pad * 0.5f, sy + sh, GBA_KEY_SELECT, ICON_NONE, "SEL"};
    out[7] = (TouchRect){fw * 0.5f + pad * 0.5f, sy, fw * 0.5f + sw + pad * 0.5f, sy + sh, GBA_KEY_START,  ICON_NONE, "STA"};

    /* 8..9: L / R (L sits at top-left right beside the Settings gear icon) */
    out[8] = (TouchRect){pad + fh * 0.125f, pad, pad + fh * 0.125f + btn * 1.35f, pad + btn * 0.68f, GBA_KEY_L, ICON_NONE, "L"};
    out[9] = (TouchRect){fw - pad - btn * 1.45f, pad, fw - pad, pad + btn * 0.72f, GBA_KEY_R, ICON_NONE, "R"};

    /* 10..15: Toolbar (FILTER, SPEED, SAVE, CHEATS, RAND, NUZ) centered */
    float tpad = fh * 0.03f, bw = fh * 0.145f, bh = fh * 0.09f, gap = fh * 0.014f;
    float total_w = bw * 6.0f + gap * 5.0f;
    float x0 = (fw - total_w) * 0.5f;
    static const char* tb_names[6] = {"FILTER", "SPEED", "SAVE", "CHEATS", "RAND", "NUZ"};
    for (int i = 0; i < 6; ++i) {
        out[10 + i] = (TouchRect){x0 + (bw + gap) * i, tpad, x0 + bw * (i + 1) + gap * i, tpad + bh, 0, ICON_NONE, tb_names[i]};
    }
}

static void reset_ui_layout(AppState* state, int w, int h) {
    if (w <= 0) w = 1280;
    if (h <= 0) h = 720;
    TouchRect def[NUM_MOVABLE_BTNS];
    compute_default_layout(w, h, def);
    for (int i = 0; i < NUM_MOVABLE_BTNS; ++i) {
        state->ui_cfg.cx[i] = ((def[i].x0 + def[i].x1) * 0.5f) / (float)w;
        state->ui_cfg.cy[i] = ((def[i].y0 + def[i].y1) * 0.5f) / (float)h;
    }
}

static void compute_all_zones(const AppState* state, int w, int h, TouchRect out[NUM_MOVABLE_BTNS]) {
    compute_default_layout(w, h, out);
    if (state->ui_cfg.magic != UI_MAGIC) return;
    float sc = (state->ui_cfg.btn_scale >= 70 && state->ui_cfg.btn_scale <= 140)
                   ? ((float)state->ui_cfg.btn_scale / 100.0f) : 1.0f;
    for (int i = 0; i < NUM_MOVABLE_BTNS; ++i) {
        float bw = (out[i].x1 - out[i].x0) * sc;
        float bh = (out[i].y1 - out[i].y0) * sc;
        float cx = state->ui_cfg.cx[i] * (float)w;
        float cy = state->ui_cfg.cy[i] * (float)h;
        out[i].x0 = cx - bw * 0.5f;
        out[i].x1 = cx + bw * 0.5f;
        out[i].y0 = cy - bh * 0.5f;
        out[i].y1 = cy + bh * 0.5f;
    }
}

static void compute_side_pills(int w, int h, bool has_music, TouchRect* rew_r, TouchRect* dex_r, TouchRect* trb_r) {
    float fw = (float)w, fh = (float)h;
    float pad = fh * 0.03f, pw = fh * 0.135f, ph = fh * 0.072f, gap = fh * 0.012f;
    float rew_y = has_music ? (pad + fh * 0.255f) : (pad + fh * 0.125f);
    *rew_r = (TouchRect){pad, rew_y, pad + pw, rew_y + ph, 0, ICON_NONE, "REW"};
    float dex_y = pad + fh * 0.125f;
    *dex_r = (TouchRect){fw - pad - pw, dex_y, fw - pad, dex_y + ph, 0, ICON_NONE, "DEX"};
    float trb_y = dex_y + ph + gap;
    *trb_r = (TouchRect){fw - pad - pw, trb_y, fw - pad, trb_y + ph, 0, ICON_NONE, "TRB"};
}

static TouchRect compute_settings_zone(int h) {
    float fh = (float)h;
    float pad = fh * 0.03f;
    float sz = fh * 0.10f;
    return (TouchRect){pad, pad, pad + sz, pad + sz, 0, ICON_NONE, NULL};
}

static void compute_music_bar_zones(int h, TouchRect* title_r, TouchRect btns[3]) {
    float fh = (float)h;
    float pad = fh * 0.03f;
    float y0 = pad + fh * 0.115f;
    float bw = fh * 0.085f;
    float bh = fh * 0.065f;
    float gap = fh * 0.012f;
    *title_r = (TouchRect){pad, y0, pad + bw * 3.0f + gap * 2.0f, y0 + fh * 0.048f, 0, ICON_NONE, NULL};
    float by = y0 + fh * 0.052f;
    btns[0] = (TouchRect){pad, by, pad + bw, by + bh, 0, ICON_LEFT, NULL};
    btns[1] = (TouchRect){pad + bw + gap, by, pad + bw * 2.0f + gap, by + bh, 0, ICON_NONE, NULL};
    btns[2] = (TouchRect){pad + (bw + gap) * 2.0f, by, pad + bw * 3.0f + gap * 2.0f, by + bh, 0, ICON_RIGHT, NULL};
}

static TouchRect compute_volume_btn_zone(int w, int h) {
    float fw = (float)w, fh = (float)h;
    float pad = fh * 0.03f, sz = fh * 0.10f;
    return (TouchRect){fw - pad - sz, (fh - sz) * 0.5f, fw - pad, (fh + sz) * 0.5f, 0, ICON_NONE, NULL};
}

static TouchRect compute_autosave_btn_zone(int w, int h) {
    float fw = (float)w, fh = (float)h;
    float pad = fh * 0.03f, sz = fh * 0.10f, gap = fh * 0.025f;
    float y1 = (fh - sz) * 0.5f - gap;
    return (TouchRect){fw - pad - sz, y1 - sz, fw - pad, y1, 0, ICON_NONE, NULL};
}

static void scan_browse_dir(AppState* state, const char* path) {
    snprintf(state->browse_dir, sizeof(state->browse_dir), "%s", path);
    state->sub_dir_count = 0;
    state->browse_page = 0;
    DIR* d = opendir(state->browse_dir);
    if (!d) return;
    struct dirent* ent;
    while ((ent = readdir(d)) != NULL && state->sub_dir_count < 32) {
        if (ent->d_name[0] == '.') continue;
        char full[512];
        snprintf(full, sizeof(full), "%s/%s", state->browse_dir, ent->d_name);
        struct stat st;
        if (stat(full, &st) == 0 && S_ISDIR(st.st_mode)) {
            snprintf(state->sub_dirs[state->sub_dir_count], sizeof(state->sub_dirs[0]), "%s", ent->d_name);
            state->sub_dir_count++;
        }
    }
    closedir(d);
}

static bool point_in_rect(float x, float y, const TouchRect* r) {
    return x >= r->x0 && x <= r->x1 && y >= r->y0 && y <= r->y1;
}

/* =========================================================================
 * Save Import / Export & Cheats Markdown Loader
 * ========================================================================= */
static bool copy_file_raw(const char* src_path, const char* dst_path) {
    FILE* in = fopen(src_path, "rb");
    if (!in) return false;
    FILE* out = fopen(dst_path, "wb");
    if (!out) { fclose(in); return false; }
    uint8_t buf[8192];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), in)) > 0) {
        fwrite(buf, 1, n, out);
    }
    fclose(out);
    fclose(in);
    return true;
}

static void handle_export_save(AppState* state) {
    if (state->save_vf) {
        state->save_vf->sync(state->save_vf, NULL, 0);
    }
    if (copy_file_raw(state->internal_sav, "/sdcard/Download/firered.sav")) {
        snprintf(state->status_msg, sizeof(state->status_msg), "EXPORTED TO /SDCARD/DOWNLOAD/FIRERED.SAV");
    } else if (state->export_sav[0] && copy_file_raw(state->internal_sav, state->export_sav)) {
        snprintf(state->status_msg, sizeof(state->status_msg), "EXPORTED TO APP FILES/FIRERED.SAV");
    } else {
        snprintf(state->status_msg, sizeof(state->status_msg), "EXPORT FAILED (NO PERMISSION/NO SAVE)");
    }
}

static void save_rand_cfg(const AppState* state);
static void reload_rom_with_randomizer(AppState* state);

static void handle_import_save(AppState* state) {
    const char* src = NULL;
    FILE* probe = fopen("/sdcard/Download/firered.sav", "rb");
    if (probe) {
        fclose(probe);
        src = "/sdcard/Download/firered.sav";
    } else if (state->export_sav[0]) {
        probe = fopen(state->export_sav, "rb");
        if (probe) {
            fclose(probe);
            src = state->export_sav;
        }
    }
    if (!src) {
        snprintf(state->status_msg, sizeof(state->status_msg), "NO FIRERED.SAV IN DOWNLOAD OR APP FILES");
        return;
    }
    if (state->core) {
        state->core->unloadROM(state->core);
        state->core->deinit(state->core);
        state->core = NULL;
    }
    state->save_vf = NULL;
    if (copy_file_raw(src, state->internal_sav)) {
        state->rand_cfg.locked = 1;
        save_rand_cfg(state);
        reload_rom_with_randomizer(state);
        snprintf(state->status_msg, sizeof(state->status_msg), "IMPORTED SAVE & RESET ROM");
    } else {
        reload_rom_with_randomizer(state);
        snprintf(state->status_msg, sizeof(state->status_msg), "IMPORT FAILED");
    }
}

static void load_cheats_from_markdown(AppState* state) {
    struct mCheatDevice* dev = state->core->cheatDevice(state->core);
    if (!dev) return;

    AAsset* asset = AAssetManager_open(state->activity->assetManager, "cheats.md", AASSET_MODE_BUFFER);
    if (!asset) return;

    off_t len = AAsset_getLength(asset);
    char* text = (char*)malloc((size_t)len + 1);
    if (!text) { AAsset_close(asset); return; }
    AAsset_read(asset, text, (size_t)len);
    text[len] = '\0';
    AAsset_close(asset);

    char* line = strtok(text, "\r\n");
    while (line && state->cheat_count < MAX_CHEATS) {
        /* Parse markdown lines: - **Name**: `CODE1` + `CODE2` */
        char* name_start = strstr(line, "**");
        if (line[0] == '-' && name_start) {
            name_start += 2;
            char* name_end = strstr(name_start, "**");
            if (name_end) {
                CheatEntry* entry = &state->cheats[state->cheat_count];
                size_t nlen = (size_t)(name_end - name_start);
                if (nlen >= sizeof(entry->name)) nlen = sizeof(entry->name) - 1;
                memcpy(entry->name, name_start, nlen);
                entry->name[nlen] = '\0';
                entry->enabled = false;
                entry->set = dev->createSet(dev, entry->name);

                char* p = name_end + 2;
                while ((p = strchr(p, '`')) != NULL) {
                    ++p;
                    char* q = strchr(p, '`');
                    if (!q) break;
                    *q = '\0';
                    entry->set->addLine(entry->set, p, 0);
                    p = q + 1;
                }
                entry->set->enabled = false;
                mCheatAddSet(dev, entry->set);
                state->cheat_count++;
            }
        }
        line = strtok(NULL, "\r\n");
    }
    free(text);
    LOGI("Loaded %d cheats from cheats.md", state->cheat_count);
}

/* =========================================================================
 * Deterministic Randomizer (FireRed BPRE v1.0 Encounters & Evolutions)
 * ========================================================================= */
#define BPRE_EVOLUTION_TABLE_OFF 0x259754u
#define BPRE_WILD_HEADERS_OFF    0x3C9CB8u
#define BPRE_STARTER_MONS_OFF    0x457104u
#define BPRE_OAK_STARTER1_OFF    0x169BB5u
#define BPRE_OAK_STARTER2_OFF    0x169BBAu
#define BPRE_OAK_STARTER3_OFF    0x169BBFu
#define RAND_MAGIC               0x52414E44u

static uint32_t rand_next(uint32_t* rng) {
    uint32_t x = *rng;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *rng = x ? x : 0x12345678u;
    return *rng;
}

static uint16_t random_valid_species(uint32_t* rng) {
    /* Valid Gen3 internal species: 1..251 (Kanto/Johto) and 277..411 (Hoenn) */
    uint32_t idx = rand_next(rng) % (251u + 135u);
    if (idx < 251u) return (uint16_t)(idx + 1u);
    return (uint16_t)(277u + (idx - 251u));
}

static void save_rand_cfg(const AppState* state) {
    if (!state->rand_cfg_path[0]) return;
    FILE* f = fopen(state->rand_cfg_path, "wb");
    if (f) {
        fwrite(&state->rand_cfg, sizeof(state->rand_cfg), 1, f);
        fclose(f);
    }
}

static bool save_file_has_data(const char* path) {
    FILE* f = fopen(path, "rb");
    if (!f) return false;
    uint8_t buf[512];
    size_t n = fread(buf, 1, sizeof(buf), f);
    fclose(f);
    if (n == 0) return false;
    for (size_t i = 0; i < n; ++i) {
        if (buf[i] != 0xFF && buf[i] != 0x00) return true;
    }
    return false;
}

static void load_rand_cfg(AppState* state) {
    memset(&state->rand_cfg, 0, sizeof(state->rand_cfg));
    state->rand_cfg.magic = RAND_MAGIC;
    state->rand_cfg.seed  = (uint32_t)time(NULL) ^ 0xA5A55A5Au;
    if (state->rand_cfg.seed == 0) state->rand_cfg.seed = 0x13579BDFu;
    state->rand_cfg.mode  = RAND_OFF;
    state->rand_cfg.locked = 0;

    if (state->rand_cfg_path[0]) {
        FILE* f = fopen(state->rand_cfg_path, "rb");
        if (f) {
            RandConfig tmp;
            if (fread(&tmp, sizeof(tmp), 1, f) == 1 && tmp.magic == RAND_MAGIC && tmp.mode <= RAND_BOTH) {
                state->rand_cfg = tmp;
            }
            fclose(f);
        }
    }
    if (state->internal_sav[0] && save_file_has_data(state->internal_sav)) {
        state->rand_cfg.locked = 1;
    }
    save_rand_cfg(state);
}

static void apply_randomizer(AppState* state) {
    if (!state->clean_rom || !state->rom_data) return;
    memcpy(state->rom_data, state->clean_rom, state->rom_size);
    if (state->rand_cfg.mode == RAND_OFF) return;

    uint32_t rng = state->rand_cfg.seed ? state->rand_cfg.seed : 0x13579BDFu;
    uint8_t* rom = state->rom_data;
    size_t sz = state->rom_size;

    if (state->rand_cfg.mode == RAND_ENCOUNTERS || state->rand_cfg.mode == RAND_BOTH) {
        /* Randomize all 3 starter Pokemon across Oak's Lab Pokeball scripts + sStarterMon */
        uint16_t starters[3] = {
            random_valid_species(&rng), /* replaces Bulbasaur  (1) */
            random_valid_species(&rng), /* replaces Charmander (4) */
            random_valid_species(&rng)  /* replaces Squirtle   (7) */
        };
        static const struct { size_t off; uint8_t idx; } starter_patches[] = {
            {0x169BB5u, 0}, {0x169BBAu, 1}, {0x169BBFu, 2}, /* Ball 1 */
            {0x169D82u, 2}, {0x169D87u, 0},                 /* Ball 2 */
            {0x169DB8u, 1}, {0x169DBDu, 2},                 /* Ball 3 */
            {0x457104u, 0}, {0x457106u, 1}, {0x457108u, 2}  /* sStarterMon */
        };
        for (size_t i = 0; i < sizeof(starter_patches) / sizeof(starter_patches[0]); ++i) {
            size_t off = starter_patches[i].off;
            uint16_t sp = starters[starter_patches[i].idx];
            if (off + 2 <= sz) {
                rom[off]     = (uint8_t)(sp & 0xFFu);
                rom[off + 1] = (uint8_t)(sp >> 8);
            }
        }

        static const int slot_counts[4] = {12, 5, 5, 10};
        for (size_t off = BPRE_WILD_HEADERS_OFF; off + 20 <= sz; off += 20) {
            if (rom[off] == 0xFF && rom[off + 1] == 0xFF) break;
            for (int k = 0; k < 4; ++k) {
                uint32_t info_ptr = *(const uint32_t*)(rom + off + 4 + k * 4);
                if ((info_ptr >> 24) != 0x08) continue;
                uint32_t info_off = info_ptr & 0xFFFFFFu;
                if (info_off + 8 > sz) continue;
                uint32_t mons_ptr = *(const uint32_t*)(rom + info_off + 4);
                if ((mons_ptr >> 24) != 0x08) continue;
                uint32_t mons_off = mons_ptr & 0xFFFFFFu;
                for (int s = 0; s < slot_counts[k]; ++s) {
                    size_t eoff = mons_off + (size_t)s * 4u;
                    if (eoff + 4 > sz) break;
                    uint16_t sp = (uint16_t)(rom[eoff + 2] | (rom[eoff + 3] << 8));
                    if (sp >= 1 && sp <= 411) {
                        uint16_t nsp = random_valid_species(&rng);
                        rom[eoff + 2] = (uint8_t)(nsp & 0xFFu);
                        rom[eoff + 3] = (uint8_t)(nsp >> 8);
                    }
                }
            }
        }
    }

    if (state->rand_cfg.mode == RAND_EVOLUTIONS || state->rand_cfg.mode == RAND_BOTH) {
        for (int sp = 1; sp <= 411; ++sp) {
            size_t base = BPRE_EVOLUTION_TABLE_OFF + (size_t)sp * 40u;
            if (base + 40 > sz) break;
            for (int slot = 0; slot < 5; ++slot) {
                size_t eoff = base + (size_t)slot * 8u;
                uint16_t method = (uint16_t)(rom[eoff] | (rom[eoff + 1] << 8));
                uint16_t target = (uint16_t)(rom[eoff + 4] | (rom[eoff + 5] << 8));
                if (method != 0 && target >= 1 && target <= 411) {
                    uint16_t nsp = random_valid_species(&rng);
                    rom[eoff + 4] = (uint8_t)(nsp & 0xFFu);
                    rom[eoff + 5] = (uint8_t)(nsp >> 8);
                }
            }
        }
    }
    LOGI("Applied randomizer mode=%u seed=0x%08x", state->rand_cfg.mode, state->rand_cfg.seed);
}

static void reload_rom_with_randomizer(AppState* state) {
    apply_randomizer(state);
    if (state->core) {
        state->core->unloadROM(state->core);
        state->core->deinit(state->core);
        state->core = NULL;
    }
    state->save_vf = NULL; /* deinit() closed realVf */
    state->cheat_count = 0;

    state->core = mCoreCreate(mPLATFORM_GBA);
    if (!state->core) return;
    state->core->init(state->core);
    mCoreInitConfig(state->core, NULL);
    state->core->setVideoBuffer(state->core, state->video_buf, GBA_WIDTH);
    state->core->setAudioBufferSize(state->core, 2048);

    struct VFile* vf = VFileFromConstMemory(state->rom_data, state->rom_size);
    state->core->loadROM(state->core, vf);
    if (state->internal_sav[0]) {
        state->save_vf = VFileOpen(state->internal_sav, O_CREAT | O_RDWR);
        if (state->save_vf) {
            state->core->loadSave(state->core, state->save_vf);
        }
    }
    state->core->reset(state->core);
    load_cheats_from_markdown(state);
}

static void start_new_game_reset(AppState* state) {
    if (state->core) {
        state->core->unloadROM(state->core);
        state->core->deinit(state->core);
        state->core = NULL;
    }
    state->save_vf = NULL;
    if (state->internal_sav[0]) {
        remove(state->internal_sav);
    }
    if (state->autosave_path[0]) {
        remove(state->autosave_path);
    }
    state->rand_cfg.seed   = (uint32_t)time(NULL) ^ (uint32_t)clock() ^ 0x9E3779B9u;
    if (state->rand_cfg.seed == 0) state->rand_cfg.seed = 0x13579BDFu;
    state->rand_cfg.locked = 0;
    state->pending_rand_mode = -1;
    state->dead_mon_count = 0;
    save_rand_cfg(state);
    reload_rom_with_randomizer(state);
}

static void save_ui_cfg(const AppState* state) {
    if (!state->ui_cfg_path[0]) return;
    FILE* f = fopen(state->ui_cfg_path, "wb");
    if (f) {
        fwrite(&state->ui_cfg, sizeof(state->ui_cfg), 1, f);
        fclose(f);
    }
}

static void load_ui_cfg(AppState* state) {
    memset(&state->ui_cfg, 0, sizeof(state->ui_cfg));
    state->ui_cfg.magic = UI_MAGIC;
    state->ui_cfg.alpha = 115;
    state->ui_cfg.color_idx = 0;
    state->ui_cfg.game_vol = 10;
    state->ui_cfg.music_vol = 7;
    state->ui_cfg.haptics = 1;
    state->ui_cfg.btn_scale = 100;
    state->ui_cfg.music_dir[0] = '\0';
    reset_ui_layout(state, 1280, 720);

    if (state->ui_cfg_path[0]) {
        FILE* f = fopen(state->ui_cfg_path, "rb");
        if (f) {
            UiConfig tmp;
            if (fread(&tmp, sizeof(tmp), 1, f) == 1 && tmp.magic == UI_MAGIC) {
                if (tmp.alpha < 40) tmp.alpha = 40;
                if (tmp.alpha > 230) tmp.alpha = 230;
                if (tmp.color_idx > 5) tmp.color_idx = 0;
                if (tmp.game_vol > 10) tmp.game_vol = 10;
                if (tmp.music_vol > 10) tmp.music_vol = 10;
                if (tmp.filter_mode >= FILTER_COUNT) tmp.filter_mode = FILTER_NONE;
                if (tmp.btn_scale < 70 || tmp.btn_scale > 140) tmp.btn_scale = 100;
                state->ui_cfg = tmp;
            }
            fclose(f);
        }
    }
    audio_set_volumes(state->ui_cfg.game_vol, state->ui_cfg.music_vol);
    if (state->ui_cfg.music_dir[0]) {
        audio_scan_music_dir(state->ui_cfg.music_dir);
    }
}

static bool is_dead_mon(const AppState* state, uint32_t personality) {
    if (personality == 0) return false;
    for (int i = 0; i < state->dead_mon_count; ++i) {
        if (state->dead_mons[i] == personality) return true;
    }
    return false;
}

static void mark_dead_mon(AppState* state, uint32_t personality) {
    if (personality == 0 || is_dead_mon(state, personality)) return;
    if (state->dead_mon_count < 64) {
        state->dead_mons[state->dead_mon_count++] = personality;
    }
}

static void enforce_nuzlocke(AppState* state) {
    if (!state->rand_cfg.nuzlocke || !state->core) return;
    struct mCore* c = state->core;
    uint8_t count = c->busRead8(c, 0x02024029u);
    if (count == 0 || count > 6) return;

    /* 1. Record any party Pokemon whose HP hit 0 (even mid-battle, before whiteout heals) */
    for (int i = 0; i < count; ++i) {
        uint32_t mon_addr = 0x02024284u + (uint32_t)i * 100u;
        uint32_t pers   = c->busRead32(c, mon_addr + 0x00u);
        uint16_t hp     = c->busRead16(c, mon_addr + 0x56u);
        uint16_t max_hp = c->busRead16(c, mon_addr + 0x58u);
        if (max_hp > 0 && hp == 0) {
            mark_dead_mon(state, pers);
        }
    }

    /* 2. Remove dead Pokemon permanently once out of battle (gMain.inBattle bit 1 == 0) */
    bool in_battle = (c->busRead8(c, 0x03003529u) & 0x02u) != 0;
    if (in_battle) return;

    int i = 0;
    while (i < count) {
        uint32_t mon_addr = 0x02024284u + (uint32_t)i * 100u;
        uint32_t pers   = c->busRead32(c, mon_addr + 0x00u);
        uint16_t hp     = c->busRead16(c, mon_addr + 0x56u);
        uint16_t max_hp = c->busRead16(c, mon_addr + 0x58u);
        if ((max_hp > 0 && hp == 0) || is_dead_mon(state, pers)) {
            for (int j = i; j < count - 1; ++j) {
                uint32_t dst = 0x02024284u + (uint32_t)j * 100u;
                uint32_t src = 0x02024284u + (uint32_t)(j + 1) * 100u;
                for (uint32_t b = 0; b < 100u; ++b) {
                    c->busWrite8(c, dst + b, c->busRead8(c, src + b));
                }
            }
            uint32_t tail = 0x02024284u + (uint32_t)(count - 1) * 100u;
            for (uint32_t b = 0; b < 100u; ++b) {
                c->busWrite8(c, tail + b, 0);
            }
            count--;
            c->busWrite8(c, 0x02024029u, count);
        } else {
            i++;
        }
    }
}

static bool g_held_seen_init = false;
static uint32_t g_held_seen_pers[512];
static uint32_t g_held_seen_otid[512];
static int g_held_seen_head = 0;

static bool is_held_seen(uint32_t pers, uint32_t otid) {
    if (!g_held_seen_init) return false;
    for (int i = 0; i < 512; ++i) {
        if (g_held_seen_pers[i] == pers && g_held_seen_otid[i] == otid && (pers != 0 || otid != 0)) {
            return true;
        }
    }
    return false;
}

static void mark_held_seen(uint32_t pers, uint32_t otid) {
    if (!g_held_seen_init) {
        memset(g_held_seen_pers, 0, sizeof(g_held_seen_pers));
        memset(g_held_seen_otid, 0, sizeof(g_held_seen_otid));
        g_held_seen_init = true;
    }
    g_held_seen_pers[g_held_seen_head] = pers;
    g_held_seen_otid[g_held_seen_head] = otid;
    g_held_seen_head = (g_held_seen_head + 1) % 512;
}

static void assign_unique_held_item(struct mCore* c, uint32_t addr, uint32_t seed) {
    static const uint16_t k_held_pool[] = {
        133, 134, 135, 136, 137, 138, 139, 140, 141, 142, 143, 144, 145, 146, 147,
        179, 180, 181, 182, 183, 184, 185, 186, 187, 188, 189, 190, 193, 194, 195,
        196, 197, 198, 199, 200, 201, 203, 204, 205, 206, 207, 208, 209, 210, 211,
        212, 213, 214, 215, 216, 217, 219, 220, 221
    };
    static const uint8_t k_sub_order[24][4] = {
        {0,1,2,3},{0,1,3,2},{0,2,1,3},{0,2,3,1},{0,3,1,2},{0,3,2,1},
        {1,0,2,3},{1,0,3,2},{1,2,0,3},{1,2,3,0},{1,3,0,2},{1,3,2,0},
        {2,0,1,3},{2,0,3,1},{2,1,0,3},{2,1,3,0},{2,3,0,1},{2,3,1,0},
        {3,0,1,2},{3,0,2,1},{3,1,0,2},{3,1,2,0},{3,2,0,1},{3,2,1,0}
    };

    uint32_t pers = c->busRead32(c, addr + 0x00u);
    uint32_t otid = c->busRead32(c, addr + 0x04u);
    if (pers == 0 && otid == 0) return;
    if (is_held_seen(pers, otid)) return;

    uint32_t key = pers ^ otid;
    uint32_t dec[12];
    uint16_t sum = 0;
    for (int i = 0; i < 12; ++i) {
        dec[i] = c->busRead32(c, addr + 0x20u + (uint32_t)i * 4u) ^ key;
        sum = (uint16_t)(sum + (uint16_t)(dec[i] & 0xFFFFu) + (uint16_t)(dec[i] >> 16));
    }
    uint16_t stored_chk = c->busRead16(c, addr + 0x1Cu);
    if (sum != stored_chk) return;

    int order = (int)(pers % 24u);
    int g_idx = -1;
    for (int s = 0; s < 4; ++s) {
        if (k_sub_order[order][s] == 0) { g_idx = s; break; }
    }
    if (g_idx < 0) return;

    uint32_t g0 = dec[g_idx * 3];
    uint16_t species = (uint16_t)(g0 & 0xFFFFu);
    if (species == 0 || species > 411) return;

    mark_held_seen(pers, otid);

    uint16_t cur_item = (uint16_t)(g0 >> 16);
    if (cur_item != 0) return;

    uint32_t h = (pers ^ otid ^ seed) * 2654435761u;
    h ^= (h >> 16);
    uint16_t new_item = k_held_pool[h % (sizeof(k_held_pool) / sizeof(k_held_pool[0]))];

    uint32_t new_g0 = (g0 & 0xFFFFu) | ((uint32_t)new_item << 16);
    uint16_t new_chk = (uint16_t)(stored_chk + new_item);
    c->busWrite16(c, addr + 0x1Cu, new_chk);
    c->busWrite32(c, addr + 0x20u + (uint32_t)(g_idx * 3) * 4u, new_g0 ^ key);
}

static void apply_held_item_randomizer(AppState* state) {
    if (!state->rand_cfg.held_item || !state->core) return;
    struct mCore* c = state->core;
    uint32_t seed = state->rand_cfg.seed ? state->rand_cfg.seed : 0x13579BDFu;

    uint8_t pcount = c->busRead8(c, 0x02024029u);
    if (pcount > 6) pcount = 6;
    for (int i = 0; i < pcount; ++i) {
        assign_unique_held_item(c, 0x02024284u + (uint32_t)i * 100u, seed);
    }

    if ((c->busRead8(c, 0x03003529u) & 0x02u) != 0) {
        uint8_t ecount = c->busRead8(c, 0x0202402Au);
        if (ecount == 0 || ecount > 6) ecount = 6;
        for (int i = 0; i < ecount; ++i) {
            assign_unique_held_item(c, 0x0202402Cu + (uint32_t)i * 100u, seed);
        }
    }
}

static void perform_autosave(AppState* state) {
    if (!state->core || !state->autosave_path[0]) return;
    size_t sz = state->core->stateSize(state->core);
    if (sz == 0) return;
    void* buf = malloc(sz);
    if (!buf) return;
    if (state->core->saveState(state->core, buf)) {
        FILE* f = fopen(state->autosave_path, "wb");
        if (f) {
            fwrite(buf, sz, 1, f);
            fclose(f);
        }
        /* Save 120x80 thumbnail + timestamp */
        for (int ty = 0; ty < THUMB_H; ++ty) {
            int sy = (ty * GBA_HEIGHT) / THUMB_H;
            for (int tx = 0; tx < THUMB_W; ++tx) {
                int sx = (tx * GBA_WIDTH) / THUMB_W;
                state->thumb_buf[ty * THUMB_W + tx] = state->video_buf[sy * GBA_WIDTH + sx] | 0xFF000000u;
            }
        }
        state->thumb_ts = (int64_t)time(NULL);
        state->has_thumb = true;
        if (state->autosave_thumb_path[0]) {
            FILE* tf = fopen(state->autosave_thumb_path, "wb");
            if (tf) {
                fwrite(&state->thumb_ts, sizeof(state->thumb_ts), 1, tf);
                fwrite(state->thumb_buf, sizeof(state->thumb_buf), 1, tf);
                fclose(tf);
            }
        }
    }
    free(buf);
    if (state->save_vf) {
        state->save_vf->sync(state->save_vf, NULL, 0);
    }
}

static void try_load_thumb(AppState* state) {
    if (!state->autosave_thumb_path[0]) return;
    FILE* tf = fopen(state->autosave_thumb_path, "rb");
    if (!tf) return;
    if (fread(&state->thumb_ts, sizeof(state->thumb_ts), 1, tf) == 1 &&
        fread(state->thumb_buf, sizeof(state->thumb_buf), 1, tf) == 1) {
        state->has_thumb = true;
    }
    fclose(tf);
}

static void capture_rewind_snapshot(AppState* state) {
    if (!state->core) return;
    size_t sz = state->core->stateSize(state->core);
    if (sz == 0) return;
    if (state->rewind_state_sz != sz) {
        for (int i = 0; i < REWIND_SLOTS; ++i) {
            free(state->rewind_buf[i]);
            state->rewind_buf[i] = (uint8_t*)malloc(sz);
        }
        state->rewind_state_sz = sz;
        state->rewind_head = 0;
        state->rewind_count = 0;
    }
    uint8_t* slot = state->rewind_buf[state->rewind_head];
    if (slot && state->core->saveState(state->core, slot)) {
        state->rewind_head = (state->rewind_head + 1) % REWIND_SLOTS;
        if (state->rewind_count < REWIND_SLOTS) state->rewind_count++;
    }
}

static void perform_rewind(AppState* state) {
    if (!state->core || state->rewind_count <= 0) return;
    state->rewind_head = (state->rewind_head - 1 + REWIND_SLOTS) % REWIND_SLOTS;
    state->rewind_count--;
    if (state->rewind_buf[state->rewind_head]) {
        state->core->loadState(state->core, state->rewind_buf[state->rewind_head]);
    }
}

static void try_load_autosave(AppState* state) {
    if (!state->ui_cfg.autosave || !state->core || !state->autosave_path[0]) return;
    FILE* f = fopen(state->autosave_path, "rb");
    if (!f) return;
    size_t sz = state->core->stateSize(state->core);
    if (sz > 0) {
        void* buf = malloc(sz);
        if (buf) {
            if (fread(buf, sz, 1, f) == 1) {
                state->core->loadState(state->core, buf);
            }
            free(buf);
        }
    }
    fclose(f);
}

/* =========================================================================
 * Input Handling (Multi-touch + Tap Actions + Hardware Keys)
 * ========================================================================= */
static uint32_t map_android_keycode(int32_t keycode) {
    switch (keycode) {
        case AKEYCODE_DPAD_UP:     case AKEYCODE_W: return GBA_KEY_UP;
        case AKEYCODE_DPAD_DOWN:   case AKEYCODE_S: return GBA_KEY_DOWN;
        case AKEYCODE_DPAD_LEFT:   case AKEYCODE_A: return GBA_KEY_LEFT;
        case AKEYCODE_DPAD_RIGHT:  case AKEYCODE_D: return GBA_KEY_RIGHT;
        case AKEYCODE_BUTTON_A:    case AKEYCODE_K: case AKEYCODE_Z: return GBA_KEY_A;
        case AKEYCODE_BUTTON_B:    case AKEYCODE_J: case AKEYCODE_X: return GBA_KEY_B;
        case AKEYCODE_BUTTON_START:case AKEYCODE_ENTER: return GBA_KEY_START;
        case AKEYCODE_BUTTON_SELECT:case AKEYCODE_SPACE: return GBA_KEY_SELECT;
        case AKEYCODE_BUTTON_L1:   case AKEYCODE_Q: return GBA_KEY_L;
        case AKEYCODE_BUTTON_R1:   case AKEYCODE_E: return GBA_KEY_R;
        default: return 0;
    }
}

static void call_activity_void_method(ANativeActivity* activity, const char* name) {
    if (!activity || !activity->vm) return;
    JNIEnv* env = NULL;
    bool attached = false;
    if ((*activity->vm)->GetEnv(activity->vm, (void**)&env, JNI_VERSION_1_6) != JNI_OK) {
        if ((*activity->vm)->AttachCurrentThread(activity->vm, &env, NULL) != JNI_OK) return;
        attached = true;
    }
    jclass cls = (*env)->GetObjectClass(env, activity->clazz);
    jmethodID mid = (*env)->GetMethodID(env, cls, name, "()V");
    if (mid) (*env)->CallVoidMethod(env, activity->clazz, mid);
    (*env)->DeleteLocalRef(env, cls);
    if (attached) (*activity->vm)->DetachCurrentThread(activity->vm);
}

static void open_native_folder_picker(ANativeActivity* activity) {
    call_activity_void_method(activity, "openMusicFolderPicker");
}

static void clear_native_music_folder(ANativeActivity* activity) {
    call_activity_void_method(activity, "clearMusicFolder");
}

static void trigger_haptic(AppState* state) {
    if (state->ui_cfg.haptics) {
        call_activity_void_method(state->activity, "triggerHaptic");
    }
}

JNIEXPORT void JNICALL
Java_project_red_portable_app_FireRedPortableActivity_nativeOnSaveImported(JNIEnv* env, jobject thiz) {
    (void)env; (void)thiz;
    if (g_app_instance) {
        g_app_instance->import_reload_pending = true;
    }
}

JNIEXPORT void JNICALL
Java_project_red_portable_app_FireRedPortableActivity_nativeOnRomSelected(JNIEnv* env, jobject thiz) {
    (void)env; (void)thiz;
    if (g_app_instance) {
        g_app_instance->rom_load_pending = true;
    }
}

JNIEXPORT void JNICALL
Java_project_red_portable_app_FireRedPortableActivity_nativeOnAudioRouteChanged(JNIEnv* env, jobject thiz) {
    (void)env;
    (void)thiz;
    audio_reinit_output();
}

JNIEXPORT void JNICALL
Java_project_red_portable_app_FireRedPortableActivity_nativeOnMusicTracks(JNIEnv* env, jobject thiz, jintArray fds, jobjectArray titles) {
    (void)thiz;
    if (!fds || !titles) return;
    jsize n = (*env)->GetArrayLength(env, fds);
    if (n <= 0) {
        audio_set_saf_tracks(NULL, NULL, 0);
        return;
    }
    if (n > 64) n = 64;
    jint* c_fds = (*env)->GetIntArrayElements(env, fds, NULL);
    const char* c_titles[64];
    jstring jstrs[64];
    for (jsize i = 0; i < n; ++i) {
        jstrs[i] = (jstring)(*env)->GetObjectArrayElement(env, titles, i);
        c_titles[i] = jstrs[i] ? (*env)->GetStringUTFChars(env, jstrs[i], NULL) : "TRACK";
    }
    audio_set_saf_tracks(c_fds, c_titles, (int)n);
    for (jsize i = 0; i < n; ++i) {
        if (jstrs[i]) {
            (*env)->ReleaseStringUTFChars(env, jstrs[i], c_titles[i]);
            (*env)->DeleteLocalRef(env, jstrs[i]);
        }
    }
    (*env)->ReleaseIntArrayElements(env, fds, c_fds, JNI_ABORT);
}

static void handle_tap(AppState* state, float x, float y) {
    int w = state->win_w;
    int h = state->win_h;
    if (w <= 0 || h <= 0) return;

    if (state->boot_stage != BOOT_READY) {
        float pw = w * 0.72f, ph = h * 0.78f;
        float px = (w - pw) * 0.5f, py = (h - ph) * 0.5f;
        if (state->boot_stage == BOOT_WELCOME) {
            TouchRect r_cont = {px + pw * 0.25f, py + ph * 0.66f, px + pw * 0.75f, py + ph * 0.84f, 0, 0, NULL};
            if (point_in_rect(x, y, &r_cont)) {
                trigger_haptic(state);
                state->boot_stage = BOOT_DISCLAIMER;
            }
        } else if (state->boot_stage == BOOT_DISCLAIMER) {
            TouchRect r_acc = {px + pw * 0.08f, py + ph * 0.74f, px + pw * 0.54f, py + ph * 0.90f, 0, 0, NULL};
            TouchRect r_dec = {px + pw * 0.58f, py + ph * 0.74f, px + pw * 0.92f, py + ph * 0.90f, 0, 0, NULL};
            if (point_in_rect(x, y, &r_acc)) {
                trigger_haptic(state);
                state->boot_stage = BOOT_PICK_ROM;
                call_activity_void_method(state->activity, "openRomPicker");
            } else if (point_in_rect(x, y, &r_dec)) {
                ANativeActivity_finish(state->activity);
            }
        } else if (state->boot_stage == BOOT_PICK_ROM) {
            TouchRect r_pick = {px + pw * 0.20f, py + ph * 0.60f, px + pw * 0.80f, py + ph * 0.80f, 0, 0, NULL};
            if (point_in_rect(x, y, &r_pick)) {
                trigger_haptic(state);
                call_activity_void_method(state->activity, "openRomPicker");
            }
        }
        return;
    }

    TouchRect gs = compute_settings_zone(h);
    if (point_in_rect(x, y, &gs)) {
        if (state->layout_edit_mode) {
            state->layout_edit_mode = false;
            state->drag_btn_idx = -1;
            save_ui_cfg(state);
        } else {
            state->menu_mode = (state->menu_mode == MENU_SETTINGS) ? MENU_NONE : MENU_SETTINGS;
        }
        return;
    }

    if (state->layout_edit_mode) {
        return;
    }

    if (state->menu_mode == MENU_NONE) {
        TouchRect auto_r = compute_autosave_btn_zone(w, h);
        if (point_in_rect(x, y, &auto_r)) {
            trigger_haptic(state);
            state->ui_cfg.autosave = !state->ui_cfg.autosave;
            save_ui_cfg(state);
            if (state->ui_cfg.autosave) {
                perform_autosave(state);
                state->autosave_frames = 0;
            }
            return;
        }
        TouchRect rew_r, dex_r, trb_r;
        compute_side_pills(w, h, audio_has_music_dir(), &rew_r, &dex_r, &trb_r);
        if (point_in_rect(x, y, &rew_r)) { trigger_haptic(state); perform_rewind(state); return; }
        if (point_in_rect(x, y, &dex_r)) { trigger_haptic(state); state->menu_mode = MENU_DEX; return; }
        if (point_in_rect(x, y, &trb_r)) {
            trigger_haptic(state);
            if (state->turbo_arm_mode) {
                state->turbo_arm_mode = false;
                state->turbo_mask = 0;
            } else if (state->turbo_mask != 0) {
                state->turbo_mask = 0;
            } else {
                state->turbo_arm_mode = true;
            }
            return;
        }
    }

    if (audio_has_music_dir() && state->menu_mode == MENU_NONE) {
        TouchRect m_title, m_btns[3];
        compute_music_bar_zones(h, &m_title, m_btns);
        if (point_in_rect(x, y, &m_btns[0])) { audio_music_prev(); return; }
        if (point_in_rect(x, y, &m_btns[1])) { audio_music_toggle_play(); return; }
        if (point_in_rect(x, y, &m_btns[2])) { audio_music_next(); return; }

        TouchRect vol_r = compute_volume_btn_zone(w, h);
        if (point_in_rect(x, y, &vol_r)) {
            state->menu_mode = MENU_VOLUME;
            return;
        }
    }

    TouchRect all_z[NUM_MOVABLE_BTNS];
    compute_all_zones(state, w, h, all_z);
    if (point_in_rect(x, y, &all_z[10])) {
        state->menu_mode = (state->menu_mode == MENU_FILTER) ? MENU_NONE : MENU_FILTER;
        return;
    }
    if (point_in_rect(x, y, &all_z[11])) {
        state->speed_mult = (state->speed_mult % 4) + 1;
        return;
    }
    if (point_in_rect(x, y, &all_z[12])) {
        state->menu_mode = (state->menu_mode == MENU_SAVE) ? MENU_NONE : MENU_SAVE;
        return;
    }
    if (point_in_rect(x, y, &all_z[13])) {
        state->menu_mode = (state->menu_mode == MENU_CHEATS) ? MENU_NONE : MENU_CHEATS;
        return;
    }
    if (point_in_rect(x, y, &all_z[14])) {
        state->menu_mode = (state->menu_mode == MENU_RAND) ? MENU_NONE : MENU_RAND;
        return;
    }
    if (point_in_rect(x, y, &all_z[15])) {
        state->rand_cfg.nuzlocke = !state->rand_cfg.nuzlocke;
        save_rand_cfg(state);
        return;
    }

    float pw = w * 0.68f, ph = h * 0.72f;
    float px = (w - pw) * 0.5f, py = h * 0.16f;

    if (state->menu_mode == MENU_SAVE) {
        TouchRect r_load = {px + pw * 0.54f, py + ph * 0.22f, px + pw * 0.92f, py + ph * 0.42f, 0, 0, NULL};
        TouchRect r_exp  = {px + pw * 0.08f, py + ph * 0.56f, px + pw * 0.46f, py + ph * 0.74f, 0, 0, "EXPORT"};
        TouchRect r_imp  = {px + pw * 0.54f, py + ph * 0.56f, px + pw * 0.92f, py + ph * 0.74f, 0, 0, "IMPORT"};
        TouchRect r_cls  = {px + pw * 0.35f, py + ph * 0.80f, px + pw * 0.65f, py + ph * 0.94f, 0, 0, "CLOSE"};
        if (point_in_rect(x, y, &r_load)) {
            uint8_t prev_as = state->ui_cfg.autosave;
            state->ui_cfg.autosave = 1;
            try_load_autosave(state);
            state->ui_cfg.autosave = prev_as;
            state->menu_mode = MENU_NONE;
        } else if (point_in_rect(x, y, &r_exp)) {
            if (state->save_vf) state->save_vf->sync(state->save_vf, NULL, 0);
            call_activity_void_method(state->activity, "openSaveExportPicker");
        } else if (point_in_rect(x, y, &r_imp)) {
            call_activity_void_method(state->activity, "openSaveImportPicker");
        } else if (point_in_rect(x, y, &r_cls)) {
            state->menu_mode = MENU_NONE;
        }
    } else if (state->menu_mode == MENU_CHEATS) {
        int start = state->cheat_page * CHEATS_PER_PAGE;
        int end = start + CHEATS_PER_PAGE;
        if (end > state->cheat_count) end = state->cheat_count;
        float row_h = (ph * 0.65f) / (float)CHEATS_PER_PAGE;
        for (int i = start; i < end; ++i) {
            int row_idx = i - start;
            TouchRect row = {px + pw * 0.06f, py + ph * 0.16f + row_idx * row_h, px + pw * 0.94f, py + ph * 0.16f + (row_idx + 1) * row_h - 4.0f, 0, 0, NULL};
            if (point_in_rect(x, y, &row)) {
                struct mCheatDevice* dev = state->core->cheatDevice(state->core);
                state->cheats[i].enabled = !state->cheats[i].enabled;
                if (state->cheats[i].set && dev) {
                    state->cheats[i].set->enabled = state->cheats[i].enabled;
                    mCheatRefresh(dev, state->cheats[i].set);
                }
                return;
            }
        }
        TouchRect r_prev = {px + pw * 0.06f, py + ph * 0.84f, px + pw * 0.30f, py + ph * 0.96f, 0, 0, "PREV"};
        TouchRect r_cls  = {px + pw * 0.38f, py + ph * 0.84f, px + pw * 0.62f, py + ph * 0.96f, 0, 0, "CLOSE"};
        TouchRect r_next = {px + pw * 0.70f, py + ph * 0.84f, px + pw * 0.94f, py + ph * 0.96f, 0, 0, "NEXT"};
        if (point_in_rect(x, y, &r_prev) && state->cheat_page > 0) state->cheat_page--;
        else if (point_in_rect(x, y, &r_next) && (state->cheat_page + 1) * CHEATS_PER_PAGE < state->cheat_count) state->cheat_page++;
        else if (point_in_rect(x, y, &r_cls)) state->menu_mode = MENU_NONE;
    } else if (state->menu_mode == MENU_RAND) {
        TouchRect r_held = {px + pw * 0.66f, py + ph * 0.04f, px + pw * 0.94f, py + ph * 0.16f, 0, 0, NULL};
        if (point_in_rect(x, y, &r_held)) {
            state->rand_cfg.held_item = !state->rand_cfg.held_item;
            save_rand_cfg(state);
            return;
        }
        if (state->pending_rand_mode >= 0) {
            TouchRect r_ok  = {px + pw * 0.08f, py + ph * 0.56f, px + pw * 0.54f, py + ph * 0.76f, 0, 0, NULL};
            TouchRect r_can = {px + pw * 0.58f, py + ph * 0.56f, px + pw * 0.92f, py + ph * 0.76f, 0, 0, NULL};
            if (point_in_rect(x, y, &r_ok)) {
                state->rand_cfg.mode = (uint8_t)state->pending_rand_mode;
                state->pending_rand_mode = -1;
                save_rand_cfg(state);
                reload_rom_with_randomizer(state);
                state->menu_mode = MENU_NONE;
                return;
            }
            if (point_in_rect(x, y, &r_can)) {
                state->pending_rand_mode = -1;
                return;
            }
            return;
        }
        if (!state->rand_cfg.locked) {
            float row_h = (ph * 0.56f) / 4.0f;
            for (int m = 0; m < 4; ++m) {
                TouchRect row = {px + pw * 0.08f, py + ph * 0.22f + m * row_h, px + pw * 0.92f, py + ph * 0.22f + (m + 1) * row_h - 6.0f, 0, 0, NULL};
                if (point_in_rect(x, y, &row)) {
                    if (state->rand_cfg.mode != (uint8_t)m) {
                        state->pending_rand_mode = m;
                    }
                    return;
                }
            }
        } else {
            TouchRect r_new = {px + pw * 0.14f, py + ph * 0.56f, px + pw * 0.86f, py + ph * 0.74f, 0, 0, NULL};
            if (point_in_rect(x, y, &r_new)) {
                start_new_game_reset(state);
                return;
            }
        }
        TouchRect r_cls = {px + pw * 0.35f, py + ph * 0.82f, px + pw * 0.65f, py + ph * 0.95f, 0, 0, NULL};
        if (point_in_rect(x, y, &r_cls)) {
            state->pending_rand_mode = -1;
            state->menu_mode = MENU_NONE;
        }
    } else if (state->menu_mode == MENU_SETTINGS) {
        TouchRect r_op_m  = {px + pw * 0.56f, py + ph * 0.14f, px + pw * 0.72f, py + ph * 0.25f, 0, 0, NULL};
        TouchRect r_op_p  = {px + pw * 0.76f, py + ph * 0.14f, px + pw * 0.92f, py + ph * 0.25f, 0, 0, NULL};
        TouchRect r_col_m = {px + pw * 0.56f, py + ph * 0.27f, px + pw * 0.72f, py + ph * 0.38f, 0, 0, NULL};
        TouchRect r_col_p = {px + pw * 0.76f, py + ph * 0.27f, px + pw * 0.92f, py + ph * 0.38f, 0, 0, NULL};
        TouchRect r_sc_m  = {px + pw * 0.56f, py + ph * 0.40f, px + pw * 0.72f, py + ph * 0.51f, 0, 0, NULL};
        TouchRect r_sc_p  = {px + pw * 0.76f, py + ph * 0.40f, px + pw * 0.92f, py + ph * 0.51f, 0, 0, NULL};
        TouchRect r_hap   = {px + pw * 0.08f, py + ph * 0.53f, px + pw * 0.34f, py + ph * 0.65f, 0, 0, NULL};
        TouchRect r_lay   = {px + pw * 0.36f, py + ph * 0.53f, px + pw * 0.64f, py + ph * 0.65f, 0, 0, NULL};
        TouchRect r_rst   = {px + pw * 0.66f, py + ph * 0.53f, px + pw * 0.92f, py + ph * 0.65f, 0, 0, NULL};
        bool has_mus = audio_has_music_dir();
        TouchRect r_mus   = {px + pw * 0.08f, py + ph * 0.68f, px + pw * (has_mus ? 0.76f : 0.92f), py + ph * 0.80f, 0, 0, NULL};
        TouchRect r_mus_x = {px + pw * 0.78f, py + ph * 0.68f, px + pw * 0.92f, py + ph * 0.80f, 0, 0, NULL};
        TouchRect r_lic   = {px + pw * 0.08f, py + ph * 0.83f, px + pw * 0.54f, py + ph * 0.96f, 0, 0, NULL};
        TouchRect r_cls   = {px + pw * 0.58f, py + ph * 0.83f, px + pw * 0.92f, py + ph * 0.96f, 0, 0, NULL};

        if (point_in_rect(x, y, &r_op_m)) {
            int a = (int)state->ui_cfg.alpha - 20;
            state->ui_cfg.alpha = (uint8_t)(a < 40 ? 40 : a);
            save_ui_cfg(state);
        } else if (point_in_rect(x, y, &r_op_p)) {
            int a = (int)state->ui_cfg.alpha + 20;
            state->ui_cfg.alpha = (uint8_t)(a > 230 ? 230 : a);
            save_ui_cfg(state);
        } else if (point_in_rect(x, y, &r_col_m)) {
            state->ui_cfg.color_idx = (uint8_t)((state->ui_cfg.color_idx + 5) % 6);
            save_ui_cfg(state);
        } else if (point_in_rect(x, y, &r_col_p)) {
            state->ui_cfg.color_idx = (uint8_t)((state->ui_cfg.color_idx + 1) % 6);
            save_ui_cfg(state);
        } else if (point_in_rect(x, y, &r_sc_m)) {
            int s = (int)state->ui_cfg.btn_scale - 10;
            state->ui_cfg.btn_scale = (uint8_t)(s < 70 ? 70 : s);
            save_ui_cfg(state);
        } else if (point_in_rect(x, y, &r_sc_p)) {
            int s = (int)state->ui_cfg.btn_scale + 10;
            state->ui_cfg.btn_scale = (uint8_t)(s > 140 ? 140 : s);
            save_ui_cfg(state);
        } else if (point_in_rect(x, y, &r_hap)) {
            state->ui_cfg.haptics = !state->ui_cfg.haptics;
            save_ui_cfg(state);
        } else if (point_in_rect(x, y, &r_lay)) {
            state->menu_mode = MENU_NONE;
            state->layout_edit_mode = true;
            state->drag_btn_idx = -1;
        } else if (point_in_rect(x, y, &r_rst)) {
            reset_ui_layout(state, w, h);
            state->ui_cfg.btn_scale = 100;
            save_ui_cfg(state);
        } else if (has_mus && point_in_rect(x, y, &r_mus_x)) {
            audio_clear_music();
            clear_native_music_folder(state->activity);
            state->ui_cfg.music_dir[0] = '\0';
            save_ui_cfg(state);
        } else if (point_in_rect(x, y, &r_mus)) {
            state->menu_mode = MENU_NONE;
            open_native_folder_picker(state->activity);
        } else if (point_in_rect(x, y, &r_lic)) {
            call_activity_void_method(state->activity, "showLicensesDialog");
        } else if (point_in_rect(x, y, &r_cls)) {
            state->menu_mode = MENU_NONE;
        }
    } else if (state->menu_mode == MENU_DEX) {
        TouchRect t0 = {px + pw * 0.06f, py + ph * 0.05f, px + pw * 0.34f, py + ph * 0.16f, 0, 0, NULL};
        TouchRect t1 = {px + pw * 0.36f, py + ph * 0.05f, px + pw * 0.64f, py + ph * 0.16f, 0, 0, NULL};
        TouchRect t2 = {px + pw * 0.66f, py + ph * 0.05f, px + pw * 0.94f, py + ph * 0.16f, 0, 0, NULL};
        TouchRect r_prev = {px + pw * 0.06f, py + ph * 0.82f, px + pw * 0.30f, py + ph * 0.95f, 0, 0, NULL};
        TouchRect r_cls  = {px + pw * 0.38f, py + ph * 0.82f, px + pw * 0.62f, py + ph * 0.95f, 0, 0, NULL};
        TouchRect r_next = {px + pw * 0.70f, py + ph * 0.82f, px + pw * 0.94f, py + ph * 0.95f, 0, 0, NULL};
        if (point_in_rect(x, y, &t0)) state->dex_tab = 0;
        else if (point_in_rect(x, y, &t1)) state->dex_tab = 1;
        else if (point_in_rect(x, y, &t2)) state->dex_tab = 2;
        else if (point_in_rect(x, y, &r_prev) && state->dex_tab == 0) state->dex_party_idx = (state->dex_party_idx + 5) % 6;
        else if (point_in_rect(x, y, &r_next) && state->dex_tab == 0) state->dex_party_idx = (state->dex_party_idx + 1) % 6;
        else if (point_in_rect(x, y, &r_cls)) state->menu_mode = MENU_NONE;
    } else if (state->menu_mode == MENU_FILTER) {
        float col_w = (pw * 0.86f) / 2.0f;
        float row_h = (ph * 0.62f) / 4.0f;
        for (int i = 0; i < FILTER_COUNT; ++i) {
            int col = i / 4, row = i % 4;
            TouchRect r = {px + pw * 0.06f + col * (col_w + pw * 0.02f),
                           py + ph * 0.16f + row * row_h,
                           px + pw * 0.06f + (col + 1) * col_w + col * pw * 0.02f - 4.0f,
                           py + ph * 0.16f + (row + 1) * row_h - 6.0f, 0, 0, NULL};
            if (point_in_rect(x, y, &r)) {
                state->ui_cfg.filter_mode = (uint8_t)i;
                save_ui_cfg(state);
                return;
            }
        }
        TouchRect r_cls = {px + pw * 0.35f, py + ph * 0.82f, px + pw * 0.65f, py + ph * 0.95f, 0, 0, NULL};
        if (point_in_rect(x, y, &r_cls)) state->menu_mode = MENU_NONE;
    } else if (state->menu_mode == MENU_MUSIC_DIR) {
        TouchRect r_up  = {px + pw * 0.06f, py + ph * 0.16f, px + pw * 0.24f, py + ph * 0.28f, 0, 0, NULL};
        TouchRect r_app = {px + pw * 0.27f, py + ph * 0.16f, px + pw * 0.56f, py + ph * 0.28f, 0, 0, NULL};
        TouchRect r_sel = {px + pw * 0.59f, py + ph * 0.16f, px + pw * 0.94f, py + ph * 0.28f, 0, 0, NULL};
        if (point_in_rect(x, y, &r_up)) {
            char parent[256];
            snprintf(parent, sizeof(parent), "%s", state->browse_dir);
            char* sl = strrchr(parent, '/');
            if (sl && sl != parent) *sl = '\0';
            else snprintf(parent, sizeof(parent), "/sdcard");
            scan_browse_dir(state, parent);
            return;
        }
        if (point_in_rect(x, y, &r_app) && state->app_music_dir[0]) {
            scan_browse_dir(state, state->app_music_dir);
            return;
        }
        if (point_in_rect(x, y, &r_sel)) {
            snprintf(state->ui_cfg.music_dir, sizeof(state->ui_cfg.music_dir), "%s", state->browse_dir);
            save_ui_cfg(state);
            audio_scan_music_dir(state->ui_cfg.music_dir);
            state->menu_mode = MENU_NONE;
            return;
        }
        int start = state->browse_page * 4;
        int end = start + 4;
        if (end > state->sub_dir_count) end = state->sub_dir_count;
        float row_h = (ph * 0.48f) / 4.0f;
        for (int i = start; i < end; ++i) {
            TouchRect row = {px + pw * 0.06f, py + ph * 0.31f + (i - start) * row_h, px + pw * 0.94f, py + ph * 0.31f + (i - start + 1) * row_h - 4.0f, 0, 0, NULL};
            if (point_in_rect(x, y, &row)) {
                char next_p[256];
                snprintf(next_p, sizeof(next_p), "%s/%s", state->browse_dir, state->sub_dirs[i]);
                scan_browse_dir(state, next_p);
                return;
            }
        }
        TouchRect r_prev = {px + pw * 0.06f, py + ph * 0.82f, px + pw * 0.30f, py + ph * 0.95f, 0, 0, NULL};
        TouchRect r_cls  = {px + pw * 0.38f, py + ph * 0.82f, px + pw * 0.62f, py + ph * 0.95f, 0, 0, NULL};
        TouchRect r_next = {px + pw * 0.70f, py + ph * 0.82f, px + pw * 0.94f, py + ph * 0.95f, 0, 0, NULL};
        if (point_in_rect(x, y, &r_prev) && state->browse_page > 0) state->browse_page--;
        else if (point_in_rect(x, y, &r_next) && (state->browse_page + 1) * 4 < state->sub_dir_count) state->browse_page++;
        else if (point_in_rect(x, y, &r_cls)) state->menu_mode = MENU_NONE;
    } else if (state->menu_mode == MENU_VOLUME) {
        TouchRect r_gm = {px + pw * 0.56f, py + ph * 0.22f, px + pw * 0.72f, py + ph * 0.38f, 0, 0, NULL};
        TouchRect r_gp = {px + pw * 0.76f, py + ph * 0.22f, px + pw * 0.92f, py + ph * 0.38f, 0, 0, NULL};
        TouchRect r_mm = {px + pw * 0.56f, py + ph * 0.48f, px + pw * 0.72f, py + ph * 0.64f, 0, 0, NULL};
        TouchRect r_mp = {px + pw * 0.76f, py + ph * 0.48f, px + pw * 0.92f, py + ph * 0.64f, 0, 0, NULL};
        TouchRect r_cls = {px + pw * 0.35f, py + ph * 0.78f, px + pw * 0.65f, py + ph * 0.94f, 0, 0, NULL};
        if (point_in_rect(x, y, &r_gm) && state->ui_cfg.game_vol > 0) { state->ui_cfg.game_vol--; audio_set_volumes(state->ui_cfg.game_vol, state->ui_cfg.music_vol); save_ui_cfg(state); }
        else if (point_in_rect(x, y, &r_gp) && state->ui_cfg.game_vol < 10) { state->ui_cfg.game_vol++; audio_set_volumes(state->ui_cfg.game_vol, state->ui_cfg.music_vol); save_ui_cfg(state); }
        else if (point_in_rect(x, y, &r_mm) && state->ui_cfg.music_vol > 0) { state->ui_cfg.music_vol--; audio_set_volumes(state->ui_cfg.game_vol, state->ui_cfg.music_vol); save_ui_cfg(state); }
        else if (point_in_rect(x, y, &r_mp) && state->ui_cfg.music_vol < 10) { state->ui_cfg.music_vol++; audio_set_volumes(state->ui_cfg.game_vol, state->ui_cfg.music_vol); save_ui_cfg(state); }
        else if (point_in_rect(x, y, &r_cls)) state->menu_mode = MENU_NONE;
    }
}

static int64_t now_us(void);

static void process_input(AppState* state) {
    pthread_mutex_lock(&state->mutex);
    AInputQueue* queue = state->input_queue;
    pthread_mutex_unlock(&state->mutex);
    if (!queue) return;

    AInputEvent* event = NULL;
    while (AInputQueue_getEvent(queue, &event) >= 0) {
        if (AInputQueue_preDispatchEvent(queue, event)) continue;
        int32_t handled = 0;
        int32_t type = AInputEvent_getType(event);
        int32_t src  = AInputEvent_getSource(event);
        if (type == AINPUT_EVENT_TYPE_MOTION && (src & AINPUT_SOURCE_CLASS_JOYSTICK)) {
            state->controller_active = true;
            float ax = AMotionEvent_getAxisValue(event, AMOTION_EVENT_AXIS_X, 0);
            float ay = AMotionEvent_getAxisValue(event, AMOTION_EVENT_AXIS_Y, 0);
            float hx = AMotionEvent_getAxisValue(event, AMOTION_EVENT_AXIS_HAT_X, 0);
            float hy = AMotionEvent_getAxisValue(event, AMOTION_EVENT_AXIS_HAT_Y, 0);
            uint32_t dpad_bits = GBA_KEY_UP | GBA_KEY_DOWN | GBA_KEY_LEFT | GBA_KEY_RIGHT;
            state->hw_keys &= ~dpad_bits;
            if (ax > 0.5f || hx > 0.5f)  state->hw_keys |= GBA_KEY_RIGHT;
            if (ax < -0.5f || hx < -0.5f) state->hw_keys |= GBA_KEY_LEFT;
            if (ay < -0.5f || hy < -0.5f) state->hw_keys |= GBA_KEY_UP;
            if (ay > 0.5f || hy > 0.5f)  state->hw_keys |= GBA_KEY_DOWN;
            handled = 1;
        } else if (type == AINPUT_EVENT_TYPE_MOTION) {
            state->controller_active = false;
            int32_t action = AMotionEvent_getAction(event);
            int32_t code   = action & AMOTION_EVENT_ACTION_MASK;
            if (code == AMOTION_EVENT_ACTION_DOWN || code == AMOTION_EVENT_ACTION_POINTER_DOWN) {
                int32_t idx = (action & AMOTION_EVENT_ACTION_POINTER_INDEX_MASK) >> AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT;
                float tx = AMotionEvent_getX(event, (size_t)idx);
                float ty = AMotionEvent_getY(event, (size_t)idx);
                if (state->layout_edit_mode) {
                    TouchRect all_z[NUM_MOVABLE_BTNS];
                    compute_all_zones(state, state->win_w, state->win_h, all_z);
                    state->drag_btn_idx = -1;
                    for (int b = 0; b < NUM_MOVABLE_BTNS; ++b) {
                        if (point_in_rect(tx, ty, &all_z[b])) {
                            state->drag_btn_idx = b;
                            break;
                        }
                    }
                    if (state->drag_btn_idx < 0) handle_tap(state, tx, ty);
                } else {
                    if (state->menu_mode == MENU_NONE && state->win_w > 0) {
                        TouchRect all_z[NUM_MOVABLE_BTNS];
                        compute_all_zones(state, state->win_w, state->win_h, all_z);
                        for (int z = 0; z < 10; ++z) {
                            if (point_in_rect(tx, ty, &all_z[z])) {
                                trigger_haptic(state);
                                if (state->turbo_arm_mode && (z < 6 || z == 8 || z == 9)) {
                                    state->turbo_mask ^= all_z[z].key_mask;
                                    state->turbo_arm_mode = false;
                                    AInputQueue_finishEvent(queue, event, 1);
                                    return;
                                }
                                break;
                            }
                        }
                    }
                    handle_tap(state, tx, ty);
                }
            } else if (code == AMOTION_EVENT_ACTION_MOVE && state->layout_edit_mode && state->drag_btn_idx >= 0 && state->win_w > 0 && state->win_h > 0) {
                float mx = AMotionEvent_getX(event, 0) / (float)state->win_w;
                float my = AMotionEvent_getY(event, 0) / (float)state->win_h;
                if (mx < 0.04f) mx = 0.04f; if (mx > 0.96f) mx = 0.96f;
                if (my < 0.04f) my = 0.04f; if (my > 0.96f) my = 0.96f;
                state->ui_cfg.cx[state->drag_btn_idx] = mx;
                state->ui_cfg.cy[state->drag_btn_idx] = my;
            } else if ((code == AMOTION_EVENT_ACTION_UP || code == AMOTION_EVENT_ACTION_CANCEL) && state->layout_edit_mode) {
                if (state->drag_btn_idx >= 0) {
                    save_ui_cfg(state);
                    state->drag_btn_idx = -1;
                }
            }
            if (!state->layout_edit_mode && state->menu_mode == MENU_NONE && state->win_w > 0 && state->win_h > 0) {
                TouchRect zones[NUM_MOVABLE_BTNS];
                compute_all_zones(state, state->win_w, state->win_h, zones);
                int32_t up_idx = (code == AMOTION_EVENT_ACTION_POINTER_UP || code == AMOTION_EVENT_ACTION_UP)
                                     ? ((action & AMOTION_EVENT_ACTION_POINTER_INDEX_MASK) >> AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT)
                                     : -1;
                if (code == AMOTION_EVENT_ACTION_CANCEL) {
                    state->touch_keys = 0;
                } else {
                    uint32_t mask = 0;
                    size_t count = AMotionEvent_getPointerCount(event);
                    for (size_t i = 0; i < count; ++i) {
                        if ((int32_t)i == up_idx) continue;
                        float x = AMotionEvent_getX(event, i);
                        float y = AMotionEvent_getY(event, i);
                        for (int z = 0; z < 10; ++z) {
                            if (point_in_rect(x, y, &zones[z])) mask |= zones[z].key_mask;
                        }
                    }
                    state->touch_keys = mask;
                }
            } else {
                state->touch_keys = 0;
            }
            handled = 1;
        } else if (type == AINPUT_EVENT_TYPE_KEY) {
            int32_t kc = AKeyEvent_getKeyCode(event);
            int32_t act = AKeyEvent_getAction(event);
            if (kc == AKEYCODE_BUTTON_R2) {
                state->controller_active = true;
                state->gamepad_fast_fwd = (act == AKEY_EVENT_ACTION_DOWN);
                handled = 1;
            } else {
                uint32_t bit = map_android_keycode(kc);
                if (bit) {
                    state->controller_active = true;
                    if (act == AKEY_EVENT_ACTION_DOWN) state->hw_keys |= bit;
                    else if (act == AKEY_EVENT_ACTION_UP) state->hw_keys &= ~bit;
                    handled = 1;
                }
            }
        }
        AInputQueue_finishEvent(queue, event, handled);
    }
}

/* =========================================================================
 * Rendering (GBA Framebuffer + Squircle Controls + Overlays)
 * ========================================================================= */
static inline uint32_t apply_video_filter(uint32_t c, int x, int y, uint8_t mode) {
    if (mode == FILTER_NONE) return c | 0xFF000000u;
    int r = (int)((c >> 0) & 0xFFu);
    int g = (int)((c >> 8) & 0xFFu);
    int b = (int)((c >> 16) & 0xFFu);

    switch (mode) {
        case FILTER_BW: {
            int l = (r * 77 + g * 150 + b * 29) >> 8;
            r = g = b = l;
            break;
        }
        case FILTER_VIVID: {
            int l = (r * 77 + g * 150 + b * 29) >> 8;
            r = l + ((r - l) * 15) / 10;
            g = l + ((g - l) * 15) / 10;
            b = l + ((b - l) * 15) / 10;
            r = (r < 0) ? 0 : (r > 255 ? 255 : r);
            g = (g < 0) ? 0 : (g > 255 ? 255 : g);
            b = (b < 0) ? 0 : (b > 255 ? 255 : b);
            break;
        }
        case FILTER_SEPIA: {
            int sr = (r * 101 + g * 197 + b * 48) >> 8;
            int sg = (r * 89  + g * 175 + b * 43) >> 8;
            int sb = (r * 70  + g * 137 + b * 33) >> 8;
            r = sr > 255 ? 255 : sr;
            g = sg > 255 ? 255 : sg;
            b = sb > 255 ? 255 : sb;
            break;
        }
        case FILTER_SCANLINE:
            if (y & 1) { r = (r * 65) / 100; g = (g * 65) / 100; b = (b * 65) / 100; }
            break;
        case FILTER_LCD:
            if ((x & 2) == 0 || (y & 2) == 0) { r = (r * 78) / 100; g = (g * 78) / 100; b = (b * 78) / 100; }
            break;
        case FILTER_NIGHT:
            r = (r * 105 > 25500) ? 255 : (r * 105) / 100;
            g = (g * 88) / 100;
            b = (b * 62) / 100;
            break;
        case FILTER_INVERT:
            r = 255 - r; g = 255 - g; b = 255 - b;
            break;
        default: break;
    }
    return 0xFF000000u | ((uint32_t)b << 16) | ((uint32_t)g << 8) | (uint32_t)r;
}

static void render_frame(AppState* state) {
    pthread_mutex_lock(&state->mutex);
    ANativeWindow* win = state->window;
    if (win) ANativeWindow_acquire(win);
    pthread_mutex_unlock(&state->mutex);
    if (!win) return;

    ANativeWindow_Buffer buf;
    if (ANativeWindow_lock(win, &buf, NULL) != 0) {
        ANativeWindow_release(win);
        return;
    }

    state->win_w = buf.width;
    state->win_h = buf.height;

    float scale_x = (float)buf.width / (float)GBA_WIDTH;
    float scale_y = (float)buf.height / (float)GBA_HEIGHT;
    float scale   = (scale_x < scale_y) ? scale_x : scale_y;
    int dst_w = (int)(GBA_WIDTH * scale);
    int dst_h = (int)(GBA_HEIGHT * scale);
    int off_x = (buf.width - dst_w) / 2;
    int off_y = (buf.height - dst_h) / 2;

    if (buf.format == WINDOW_FORMAT_RGBA_8888 || buf.format == WINDOW_FORMAT_RGBX_8888) {
        uint32_t* pixels = (uint32_t*)buf.bits;
        for (int y = 0; y < buf.height; ++y) {
            memset(pixels + y * buf.stride, 0, (size_t)buf.width * 4);
        }
        uint8_t fm = state->ui_cfg.filter_mode;
        for (int y = 0; y < dst_h; ++y) {
            int sy = (y * GBA_HEIGHT) / dst_h;
            const mColor* src_row = state->video_buf + sy * GBA_WIDTH;
            uint32_t* dst_row = pixels + (off_y + y) * buf.stride + off_x;
            for (int x = 0; x < dst_w; ++x) {
                int sx = (x * GBA_WIDTH) / dst_w;
                dst_row[x] = apply_video_filter(src_row[sx], x, y, fm);
            }
        }

        int font_sc = (buf.height / 240);
        if (font_sc < 2) font_sc = 2;
        int radius = (int)(buf.height * 0.032f);

        if (state->boot_stage != BOOT_READY) {
            for (int y = 0; y < buf.height; ++y) {
                memset(pixels + y * buf.stride, 0, (size_t)buf.width * 4);
            }
            int s_sc = (font_sc > 2 ? font_sc - 1 : 1);
            float pw = buf.width * 0.72f, ph = buf.height * 0.78f;
            float px = (buf.width - pw) * 0.5f, py = (buf.height - ph) * 0.5f;
            TouchRect panel = {px, py, px + pw, py + ph, 0, 0, NULL};
            draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &panel, 0x00141820u, 0xFFFFFFFFu, 235, radius);

            if (state->boot_stage == BOOT_WELCOME) {
                TouchRect h1 = {px, py + ph * 0.14f, px + pw, py + ph * 0.30f, 0, 0, NULL};
                TouchRect h2 = {px, py + ph * 0.34f, px + pw, py + ph * 0.52f, 0, 0, NULL};
                TouchRect r_cont = {px + pw * 0.25f, py + ph * 0.66f, px + pw * 0.75f, py + ph * 0.84f, 0, 0, NULL};
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &h1, "EMBER RED PORTABLE", font_sc, 0xFF88DDFFu);
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &h2, "INDEPENDENT GBA ENGINE (NO ROM INCLUDED)", s_sc, 0xFFFFFFFFu);
                draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &r_cont, 0x00226633u, 0xFFFFFFFFu, 220, radius / 2);
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &r_cont, "CONTINUE", font_sc, 0xFFFFFFFFu);
            } else if (state->boot_stage == BOOT_DISCLAIMER) {
                TouchRect hdr = {px, py + ph * 0.04f, px + pw, py + ph * 0.14f, 0, 0, NULL};
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &hdr, "LEGAL & COPYRIGHT NOTICE", font_sc, 0xFFFFAA55u);
                static const char* disc[7] = {
                    "UNOFFICIAL APP: NOT AFFILIATED WITH OR",
                    "ENDORSED BY NINTENDO, GAME FREAK, OR CREATURES.",
                    "NO ROM, BIOS, OR GAME ASSETS ARE INCLUDED.",
                    "ALL GAME TRADEMARKS BELONG TO THEIR OWNERS.",
                    "USE ONLY YOUR OWN LEGALLY OWNED .GBA BACKUP.",
                    "CORE: MGBA (MPL-2.0) & INIH (NEW BSD).",
                    "BY CONTINUING, YOU CONFIRM LEGAL ROM OWNERSHIP."
                };
                for (int i = 0; i < 7; ++i) {
                    TouchRect lr = {px + 10, py + ph * (0.16f + i * 0.078f), px + pw - 10, py + ph * (0.23f + i * 0.078f), 0, 0, NULL};
                    draw_text_centered(pixels, buf.stride, buf.width, buf.height, &lr, disc[i], s_sc, 0xFFFFFFFFu);
                }
                TouchRect r_acc = {px + pw * 0.08f, py + ph * 0.74f, px + pw * 0.54f, py + ph * 0.90f, 0, 0, NULL};
                TouchRect r_dec = {px + pw * 0.58f, py + ph * 0.74f, px + pw * 0.92f, py + ph * 0.90f, 0, 0, NULL};
                draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &r_acc, 0x00226633u, 0xFFFFFFFFu, 220, radius / 2);
                draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &r_dec, 0x00882222u, 0xFFFFFFFFu, 220, radius / 2);
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &r_acc, "I ACCEPT", font_sc, 0xFFFFFFFFu);
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &r_dec, "DECLINE", font_sc, 0xFFFFFFFFu);
            } else {
                TouchRect h1 = {px, py + ph * 0.14f, px + pw, py + ph * 0.30f, 0, 0, NULL};
                TouchRect h2 = {px, py + ph * 0.34f, px + pw, py + ph * 0.50f, 0, 0, NULL};
                TouchRect r_pick = {px + pw * 0.20f, py + ph * 0.60f, px + pw * 0.80f, py + ph * 0.80f, 0, 0, NULL};
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &h1, "SELECT BPRE .GBA ROM", font_sc, 0xFFFFFFFFu);
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &h2,
                                   state->boot_err[0] ? state->boot_err : "VERIFIES BPRE (USA/EUR) HEADER",
                                   s_sc, state->boot_err[0] ? 0xFF6666FFu : 0xFF88FF88u);
                draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &r_pick, 0x00224488u, 0xFFFFFFFFu, 220, radius / 2);
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &r_pick, "CHOOSE .GBA FILE", font_sc, 0xFFFFFFFFu);
            }
            ANativeWindow_unlockAndPost(win);
            ANativeWindow_release(win);
            return;
        }

        static const uint32_t theme_colors[6] = {
            0x00333333u, 0x00224488u, 0x00882222u, 0x00226633u, 0x00552288u, 0x00886611u
        };
        static const char* theme_names[6] = {"SLATE", "BLUE", "RED", "GREEN", "PURPLE", "GOLD"};
        uint32_t base_fill = theme_colors[state->ui_cfg.color_idx % 6];
        uint8_t base_alpha = state->ui_cfg.alpha;

        if (state->layout_edit_mode) {
            for (int gx = 0; gx < buf.width; gx += 48) {
                for (int gy = 0; gy < buf.height; gy += 4) pixels[gy * buf.stride + gx] = 0xFF6688AAu;
            }
            for (int gy = 0; gy < buf.height; gy += 48) {
                for (int gx = 0; gx < buf.width; gx += 4) pixels[gy * buf.stride + gx] = 0xFF6688AAu;
            }
        }

        /* All 16 movable squircle buttons (0..9 gamepad, 10..15 toolbar) */
        TouchRect all_z[NUM_MOVABLE_BTNS];
        compute_all_zones(state, buf.width, buf.height, all_z);
        char spd_lbl[8];
        snprintf(spd_lbl, sizeof(spd_lbl), "%dX", state->speed_mult);
        all_z[11].label = spd_lbl;
        all_z[15].label = state->rand_cfg.nuzlocke ? "NUZ:ON" : "NUZ";

        uint32_t active = state->touch_keys | state->hw_keys;
        for (int i = 0; i < NUM_MOVABLE_BTNS; ++i) {
            if (i < 10 && state->controller_active && !state->layout_edit_mode) continue;
            bool pressed = (i < 10) && ((active & all_z[i].key_mask) != 0);
            bool tb_act = (i == 10 && (state->menu_mode == MENU_FILTER || state->ui_cfg.filter_mode != FILTER_NONE)) ||
                          (i == 11 && state->speed_mult > 1) ||
                          (i == 12 && state->menu_mode == MENU_SAVE) ||
                          (i == 13 && state->menu_mode == MENU_CHEATS) ||
                          (i == 14 && (state->menu_mode == MENU_RAND || state->rand_cfg.mode != RAND_OFF)) ||
                          (i == 15 && state->rand_cfg.nuzlocke);
            uint32_t fill = pressed ? 0x00AAAAAAu : (tb_act ? 0x002266AAu : base_fill);
            uint32_t border = (state->layout_edit_mode && state->drag_btn_idx == i) ? 0xFF55FF55u :
                              ((i < 10 && (state->turbo_mask & all_z[i].key_mask)) ? 0xFF33DDFFu :
                              (pressed ? 0xFFFFFFFFu : 0xCCDDDDDDu));
            uint8_t al = pressed ? (uint8_t)(base_alpha + 60 > 240 ? 240 : base_alpha + 60) : base_alpha;
            draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &all_z[i], fill, border, al, (i >= 10) ? radius / 2 : radius);
            if (all_z[i].icon != ICON_NONE) {
                draw_arrow_icon(pixels, buf.stride, buf.width, buf.height, &all_z[i], all_z[i].icon, 0xFFFFFFFFu);
            } else if (all_z[i].label) {
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &all_z[i], all_z[i].label, (i >= 10 && font_sc > 2) ? font_sc - 1 : font_sc, 0xFFFFFFFFu);
            }
        }

        /* Fixed top-left Settings Gear icon */
        TouchRect gs = compute_settings_zone(buf.height);
        draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &gs,
                           (state->menu_mode == MENU_SETTINGS) ? 0x002266AAu : base_fill,
                           0xEEFFFFFFu, base_alpha > 150 ? base_alpha : 150, radius / 2);
        draw_gear_icon(pixels, buf.stride, buf.width, buf.height, &gs, 0xFFFFFFFFu);

        /* Rightmost center Autosave toggle button (just above volume button) */
        TouchRect auto_r = compute_autosave_btn_zone(buf.width, buf.height);
        draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &auto_r,
                           state->ui_cfg.autosave ? 0x00226633u : base_fill,
                           state->ui_cfg.autosave ? 0xFF88FF88u : 0xEEFFFFFFu,
                           base_alpha > 150 ? base_alpha : 150, radius / 2);
        draw_save_icon(pixels, buf.stride, buf.width, buf.height, &auto_r, 0xFFFFFFFFu);

        /* Left-aligned REW & right-aligned DEX / TRB pills */
        TouchRect rew_r, dex_r, trb_r;
        compute_side_pills(buf.width, buf.height, audio_has_music_dir(), &rew_r, &dex_r, &trb_r);
        draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &rew_r,
                           (state->rewind_count > 0) ? 0x00224488u : base_fill, 0xEEFFFFFFu,
                           base_alpha > 150 ? base_alpha : 150, radius / 3);
        draw_text_centered(pixels, buf.stride, buf.width, buf.height, &rew_r, "REW", font_sc > 2 ? font_sc - 1 : 1, 0xFFFFFFFFu);

        draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &dex_r,
                           (state->menu_mode == MENU_DEX) ? 0x002266AAu : base_fill, 0xEEFFFFFFu,
                           base_alpha > 150 ? base_alpha : 150, radius / 3);
        draw_text_centered(pixels, buf.stride, buf.width, buf.height, &dex_r, "DEX", font_sc > 2 ? font_sc - 1 : 1, 0xFFFFFFFFu);

        bool trb_red = (state->turbo_arm_mode || state->turbo_mask != 0);
        draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &trb_r,
                           trb_red ? 0x00882222u : base_fill,
                           state->turbo_arm_mode ? 0xFFFFFFFFu : 0xEEFFFFFFu,
                           trb_red ? 210 : (base_alpha > 150 ? base_alpha : 150), radius / 3);
        draw_text_centered(pixels, buf.stride, buf.width, buf.height, &trb_r, "TRB", font_sc > 2 ? font_sc - 1 : 1, 0xFFFFFFFFu);

        /* Custom Music bar (top-left below gear) & rightmost-center Volume icon when folder selected */
        if (audio_has_music_dir()) {
            TouchRect m_title, m_btns[3];
            compute_music_bar_zones(buf.height, &m_title, m_btns);
            draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &m_title, base_fill, 0xCCFFFFFFu, base_alpha > 150 ? base_alpha : 150, radius / 3);
            int t_sc = (font_sc > 2 ? font_sc - 1 : 1);
            int max_chars = (int)((m_title.x1 - m_title.x0 - 8.0f) / (float)(6 * t_sc));
            if (max_chars < 4) max_chars = 4;
            if (max_chars > 31) max_chars = 31;
            char short_t[32];
            const char* raw_t = audio_music_current_title();
            size_t rlen = strlen(raw_t);
            if ((int)rlen > max_chars && max_chars > 3) {
                memcpy(short_t, raw_t, (size_t)(max_chars - 2));
                short_t[max_chars - 2] = '.';
                short_t[max_chars - 1] = '.';
                short_t[max_chars] = '\0';
            } else {
                snprintf(short_t, sizeof(short_t), "%.*s", max_chars, raw_t);
            }
            draw_text_centered(pixels, buf.stride, buf.width, buf.height, &m_title, short_t, t_sc, 0xFFFFFFFFu);

            m_btns[1].icon = audio_music_is_playing() ? ICON_PAUSE : ICON_RIGHT;
            for (int i = 0; i < 3; ++i) {
                draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &m_btns[i], base_fill, 0xEEFFFFFFu, base_alpha > 150 ? base_alpha : 150, radius / 3);
                draw_arrow_icon(pixels, buf.stride, buf.width, buf.height, &m_btns[i], m_btns[i].icon, 0xFFFFFFFFu);
            }

            TouchRect vol_r = compute_volume_btn_zone(buf.width, buf.height);
            draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &vol_r,
                               (state->menu_mode == MENU_VOLUME) ? 0x002266AAu : base_fill,
                               0xEEFFFFFFu, base_alpha > 150 ? base_alpha : 150, radius / 2);
            draw_volume_icon(pixels, buf.stride, buf.width, buf.height, &vol_r, 0xFFFFFFFFu);
        }

        /* Overlay menus */
        if (state->menu_mode != MENU_NONE) {
            float pw = buf.width * 0.68f, ph = buf.height * 0.72f;
            float px = (buf.width - pw) * 0.5f, py = buf.height * 0.16f;
            TouchRect panel = {px, py, px + pw, py + ph, 0, 0, NULL};
            draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &panel, 0x00141820u, 0xFFFFFFFFu, 225, radius);

            if (state->menu_mode == MENU_SAVE) {
                TouchRect hdr = {px, py + ph * 0.03f, px + pw, py + ph * 0.14f, 0, 0, NULL};
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &hdr, "SAVE & RECOVERY", font_sc, 0xFFFFFFFFu);

                /* Auto-Save Thumbnail Slot Preview */
                int tx0 = (int)(px + pw * 0.08f), ty0 = (int)(py + ph * 0.18f);
                int tw = (int)(pw * 0.40f), th = (int)(ph * 0.32f);
                TouchRect th_box = {(float)tx0, (float)ty0, (float)(tx0 + tw), (float)(ty0 + th), 0, 0, NULL};
                draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &th_box, 0x0010141Cu, 0xCCFFFFFFu, 230, 4);
                if (state->has_thumb) {
                    for (int y = 2; y < th - 2; ++y) {
                        int sy = (y * THUMB_H) / th;
                        for (int x = 2; x < tw - 2; ++x) {
                            int sx = (x * THUMB_W) / tw;
                            pixels[(ty0 + y) * buf.stride + (tx0 + x)] = state->thumb_buf[sy * THUMB_W + sx];
                        }
                    }
                } else {
                    draw_text_centered(pixels, buf.stride, buf.width, buf.height, &th_box, "NO SLOT", font_sc > 2 ? font_sc - 1 : 1, 0xFF888888u);
                }

                TouchRect r_load = {px + pw * 0.54f, py + ph * 0.22f, px + pw * 0.92f, py + ph * 0.42f, 0, 0, NULL};
                TouchRect r_exp  = {px + pw * 0.08f, py + ph * 0.56f, px + pw * 0.46f, py + ph * 0.74f, 0, 0, NULL};
                TouchRect r_imp  = {px + pw * 0.54f, py + ph * 0.56f, px + pw * 0.92f, py + ph * 0.74f, 0, 0, NULL};
                TouchRect r_cls  = {px + pw * 0.35f, py + ph * 0.80f, px + pw * 0.65f, py + ph * 0.94f, 0, 0, NULL};
                draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &r_load, 0x00225566u, 0xFFFFFFFFu, 200, radius / 2);
                draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &r_exp,  0x00226633u, 0xFFFFFFFFu, 200, radius / 2);
                draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &r_imp,  0x00224488u, 0xFFFFFFFFu, 200, radius / 2);
                draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &r_cls,  0x00552222u, 0xFFFFFFFFu, 200, radius / 2);
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &r_load, "LOAD AUTO", font_sc, 0xFFFFFFFFu);
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &r_exp,  "EXPORT .SAV", font_sc, 0xFFFFFFFFu);
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &r_imp,  "IMPORT .SAV", font_sc, 0xFFFFFFFFu);
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &r_cls,  "CLOSE", font_sc, 0xFFFFFFFFu);

                if (state->has_thumb) {
                    time_t t = (time_t)state->thumb_ts;
                    struct tm tm_info;
                    localtime_r(&t, &tm_info);
                    char ts_txt[32];
                    snprintf(ts_txt, sizeof(ts_txt), "%02d:%02d:%02d", tm_info.tm_hour, tm_info.tm_min, tm_info.tm_sec);
                    TouchRect r_ts = {px + pw * 0.54f, py + ph * 0.43f, px + pw * 0.92f, py + ph * 0.52f, 0, 0, NULL};
                    draw_text_centered(pixels, buf.stride, buf.width, buf.height, &r_ts, ts_txt, font_sc > 2 ? font_sc - 1 : 1, 0xFF88FF88u);
                }
            } else if (state->menu_mode == MENU_CHEATS) {
                int total_pages = (state->cheat_count + CHEATS_PER_PAGE - 1) / CHEATS_PER_PAGE;
                if (total_pages < 1) total_pages = 1;
                char hdr_txt[48];
                snprintf(hdr_txt, sizeof(hdr_txt), "CHEATS (%d/%d)", state->cheat_page + 1, total_pages);
                TouchRect hdr = {px, py + ph * 0.03f, px + pw, py + ph * 0.14f, 0, 0, NULL};
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &hdr, hdr_txt, font_sc, 0xFFFFFFFFu);

                int start = state->cheat_page * CHEATS_PER_PAGE;
                int end = start + CHEATS_PER_PAGE;
                if (end > state->cheat_count) end = state->cheat_count;
                float row_h = (ph * 0.65f) / (float)CHEATS_PER_PAGE;
                for (int i = start; i < end; ++i) {
                    int row_idx = i - start;
                    TouchRect row = {px + pw * 0.06f, py + ph * 0.16f + row_idx * row_h, px + pw * 0.94f, py + ph * 0.16f + (row_idx + 1) * row_h - 4.0f, 0, 0, NULL};
                    bool on = state->cheats[i].enabled;
                    draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &row, on ? 0x00226633u : 0x00282C34u, 0xCCFFFFFFu, 200, radius / 3);
                    char line_txt[64];
                    snprintf(line_txt, sizeof(line_txt), "[%s] %s", on ? "ON" : "OFF", state->cheats[i].name);
                    draw_text_rgba(pixels, buf.stride, buf.width, buf.height, (int)(row.x0 + 12), (int)(row.y0 + (row_h - 7 * font_sc) * 0.5f), line_txt, font_sc, 0xFFFFFFFFu);
                }
                TouchRect r_prev = {px + pw * 0.06f, py + ph * 0.84f, px + pw * 0.30f, py + ph * 0.96f, 0, 0, NULL};
                TouchRect r_cls  = {px + pw * 0.38f, py + ph * 0.84f, px + pw * 0.62f, py + ph * 0.96f, 0, 0, NULL};
                TouchRect r_next = {px + pw * 0.70f, py + ph * 0.84f, px + pw * 0.94f, py + ph * 0.96f, 0, 0, NULL};
                draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &r_prev, 0x00224488u, 0xFFFFFFFFu, 200, radius / 2);
                draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &r_cls,  0x00552222u, 0xFFFFFFFFu, 200, radius / 2);
                draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &r_next, 0x00224488u, 0xFFFFFFFFu, 200, radius / 2);
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &r_prev, "PREV", font_sc, 0xFFFFFFFFu);
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &r_cls,  "CLOSE", font_sc, 0xFFFFFFFFu);
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &r_next, "NEXT", font_sc, 0xFFFFFFFFu);
            } else if (state->menu_mode == MENU_RAND) {
                static const char* mode_names[4] = {
                    "OFF (VANILLA)",
                    "ENCOUNTERS ONLY",
                    "EVOLUTIONS ONLY",
                    "BOTH (ENC + EVO)"
                };
                TouchRect hdr = {px + pw * 0.04f, py + ph * 0.04f, px + pw * 0.64f, py + ph * 0.16f, 0, 0, NULL};
                TouchRect r_held = {px + pw * 0.66f, py + ph * 0.04f, px + pw * 0.94f, py + ph * 0.16f, 0, 0, NULL};
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &hdr,
                                   state->rand_cfg.locked ? "RANDOMIZER (LOCKED)" : "RANDOMIZER (NEW GAME)",
                                   font_sc, state->rand_cfg.locked ? 0xFF88AAFFu : 0xFF88FF88u);
                draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &r_held,
                                   state->rand_cfg.held_item ? 0x00226633u : 0x00333333u, 0xFFFFFFFFu, 210, radius / 3);
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &r_held,
                                   state->rand_cfg.held_item ? "HELD: ON" : "HELD: OFF",
                                   font_sc > 2 ? font_sc - 1 : 1, 0xFFFFFFFFu);

                if (state->pending_rand_mode >= 0) {
                    TouchRect w1 = {px, py + ph * 0.20f, px + pw, py + ph * 0.34f, 0, 0, NULL};
                    TouchRect w2 = {px, py + ph * 0.34f, px + pw, py + ph * 0.48f, 0, 0, NULL};
                    draw_text_centered(pixels, buf.stride, buf.width, buf.height, &w1, "WARNING: GAME WILL RESTART!", font_sc, 0xFF55AAFFu);
                    draw_text_centered(pixels, buf.stride, buf.width, buf.height, &w2, mode_names[state->pending_rand_mode], font_sc, 0xFFFFFFFFu);

                    TouchRect r_ok  = {px + pw * 0.08f, py + ph * 0.56f, px + pw * 0.54f, py + ph * 0.76f, 0, 0, NULL};
                    TouchRect r_can = {px + pw * 0.58f, py + ph * 0.56f, px + pw * 0.92f, py + ph * 0.76f, 0, 0, NULL};
                    draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &r_ok,  0x00226633u, 0xFFFFFFFFu, 200, radius / 2);
                    draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &r_can, 0x00552222u, 0xFFFFFFFFu, 200, radius / 2);
                    draw_text_centered(pixels, buf.stride, buf.width, buf.height, &r_ok,  "START RANDOMIZER", font_sc, 0xFFFFFFFFu);
                    draw_text_centered(pixels, buf.stride, buf.width, buf.height, &r_can, "CANCEL", font_sc, 0xFFFFFFFFu);
                } else if (!state->rand_cfg.locked) {
                    float row_h = (ph * 0.56f) / 4.0f;
                    for (int m = 0; m < 4; ++m) {
                        TouchRect row = {px + pw * 0.08f, py + ph * 0.22f + m * row_h, px + pw * 0.92f, py + ph * 0.22f + (m + 1) * row_h - 6.0f, 0, 0, NULL};
                        bool sel = (state->rand_cfg.mode == (uint8_t)m);
                        draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &row, sel ? 0x00226633u : 0x00282C34u, 0xCCFFFFFFu, 200, radius / 3);
                        char txt[48];
                        snprintf(txt, sizeof(txt), "%s %s", sel ? "[*]" : "[ ]", mode_names[m]);
                        draw_text_centered(pixels, buf.stride, buf.width, buf.height, &row, txt, font_sc, 0xFFFFFFFFu);
                    }
                } else {
                    TouchRect info = {px, py + ph * 0.24f, px + pw, py + ph * 0.44f, 0, 0, NULL};
                    char lock_txt[64];
                    snprintf(lock_txt, sizeof(lock_txt), "ACTIVE: %s", mode_names[state->rand_cfg.mode]);
                    draw_text_centered(pixels, buf.stride, buf.width, buf.height, &info, lock_txt, font_sc, 0xFFFFFFFFu);

                    TouchRect r_new = {px + pw * 0.14f, py + ph * 0.56f, px + pw * 0.86f, py + ph * 0.74f, 0, 0, NULL};
                    draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &r_new, 0x00224488u, 0xFFFFFFFFu, 200, radius / 2);
                    draw_text_centered(pixels, buf.stride, buf.width, buf.height, &r_new, "NEW GAME (RESET SAVE)", font_sc, 0xFFFFFFFFu);
                }

                TouchRect r_cls = {px + pw * 0.35f, py + ph * 0.82f, px + pw * 0.65f, py + ph * 0.95f, 0, 0, NULL};
                draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &r_cls, 0x00552222u, 0xFFFFFFFFu, 200, radius / 2);
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &r_cls, "CLOSE", font_sc, 0xFFFFFFFFu);
            } else if (state->menu_mode == MENU_SETTINGS) {
                int s_sc = (font_sc > 2 ? font_sc - 1 : 1);
                TouchRect hdr = {px, py + ph * 0.02f, px + pw, py + ph * 0.12f, 0, 0, NULL};
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &hdr, "BUTTON SETTINGS", font_sc, 0xFFFFFFFFu);

                char op_txt[32], col_txt[32], sc_txt[32];
                snprintf(op_txt, sizeof(op_txt), "OPACITY: %d%%", (state->ui_cfg.alpha * 100) / 230);
                snprintf(col_txt, sizeof(col_txt), "COLOR: %s", theme_names[state->ui_cfg.color_idx % 6]);
                snprintf(sc_txt, sizeof(sc_txt), "SCALE: %d%%", state->ui_cfg.btn_scale);
                draw_text_rgba(pixels, buf.stride, buf.width, buf.height, (int)(px + pw * 0.06f), (int)(py + ph * 0.16f), op_txt, s_sc, 0xFFFFFFFFu);
                draw_text_rgba(pixels, buf.stride, buf.width, buf.height, (int)(px + pw * 0.06f), (int)(py + ph * 0.29f), col_txt, s_sc, 0xFFFFFFFFu);
                draw_text_rgba(pixels, buf.stride, buf.width, buf.height, (int)(px + pw * 0.06f), (int)(py + ph * 0.42f), sc_txt, s_sc, 0xFFFFFFFFu);

                TouchRect r_op_m  = {px + pw * 0.56f, py + ph * 0.14f, px + pw * 0.72f, py + ph * 0.25f, 0, 0, NULL};
                TouchRect r_op_p  = {px + pw * 0.76f, py + ph * 0.14f, px + pw * 0.92f, py + ph * 0.25f, 0, 0, NULL};
                TouchRect r_col_m = {px + pw * 0.56f, py + ph * 0.27f, px + pw * 0.72f, py + ph * 0.38f, 0, 0, NULL};
                TouchRect r_col_p = {px + pw * 0.76f, py + ph * 0.27f, px + pw * 0.92f, py + ph * 0.38f, 0, 0, NULL};
                TouchRect r_sc_m  = {px + pw * 0.56f, py + ph * 0.40f, px + pw * 0.72f, py + ph * 0.51f, 0, 0, NULL};
                TouchRect r_sc_p  = {px + pw * 0.76f, py + ph * 0.40f, px + pw * 0.92f, py + ph * 0.51f, 0, 0, NULL};
                draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &r_op_m,  0x00224488u, 0xFFFFFFFFu, 200, radius / 3);
                draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &r_op_p,  0x00224488u, 0xFFFFFFFFu, 200, radius / 3);
                draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &r_col_m, base_fill,   0xFFFFFFFFu, 220, radius / 3);
                draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &r_col_p, base_fill,   0xFFFFFFFFu, 220, radius / 3);
                draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &r_sc_m,  0x00224488u, 0xFFFFFFFFu, 200, radius / 3);
                draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &r_sc_p,  0x00224488u, 0xFFFFFFFFu, 200, radius / 3);
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &r_op_m,  "-", s_sc, 0xFFFFFFFFu);
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &r_op_p,  "+", s_sc, 0xFFFFFFFFu);
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &r_col_m, "<", s_sc, 0xFFFFFFFFu);
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &r_col_p, ">", s_sc, 0xFFFFFFFFu);
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &r_sc_m,  "-", s_sc, 0xFFFFFFFFu);
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &r_sc_p,  "+", s_sc, 0xFFFFFFFFu);

                TouchRect r_hap = {px + pw * 0.08f, py + ph * 0.53f, px + pw * 0.34f, py + ph * 0.65f, 0, 0, NULL};
                TouchRect r_lay = {px + pw * 0.36f, py + ph * 0.53f, px + pw * 0.64f, py + ph * 0.65f, 0, 0, NULL};
                TouchRect r_rst = {px + pw * 0.66f, py + ph * 0.53f, px + pw * 0.92f, py + ph * 0.65f, 0, 0, NULL};
                bool has_mus = audio_has_music_dir();
                TouchRect r_mus   = {px + pw * 0.08f, py + ph * 0.68f, px + pw * (has_mus ? 0.76f : 0.92f), py + ph * 0.80f, 0, 0, NULL};
                TouchRect r_mus_x = {px + pw * 0.78f, py + ph * 0.68f, px + pw * 0.92f, py + ph * 0.80f, 0, 0, NULL};
                TouchRect r_lic = {px + pw * 0.08f, py + ph * 0.83f, px + pw * 0.54f, py + ph * 0.96f, 0, 0, NULL};
                TouchRect r_cls = {px + pw * 0.58f, py + ph * 0.83f, px + pw * 0.92f, py + ph * 0.96f, 0, 0, NULL};
                draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &r_hap, state->ui_cfg.haptics ? 0x00226633u : 0x00333333u, 0xFFFFFFFFu, 200, radius / 3);
                draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &r_lay, 0x00226633u, 0xFFFFFFFFu, 200, radius / 3);
                draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &r_rst, 0x00554422u, 0xFFFFFFFFu, 200, radius / 3);
                draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &r_mus, has_mus ? 0x00225544u : 0x00224488u, 0xFFFFFFFFu, 200, radius / 3);
                draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &r_lic, 0x00224466u, 0xFFFFFFFFu, 200, radius / 2);
                draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &r_cls, 0x00552222u, 0xFFFFFFFFu, 200, radius / 2);
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &r_hap, state->ui_cfg.haptics ? "HAPTIC:ON" : "HAPTIC:OFF", s_sc, 0xFFFFFFFFu);
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &r_lay, "LAYOUT", s_sc, 0xFFFFFFFFu);
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &r_rst, "RESET", s_sc, 0xFFFFFFFFu);
                if (has_mus) {
                    char mtab[32];
                    snprintf(mtab, sizeof(mtab), "MUSIC: %d TRACKS", audio_track_count());
                    draw_text_centered(pixels, buf.stride, buf.width, buf.height, &r_mus, mtab, s_sc, 0xFFFFFFFFu);
                    draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &r_mus_x, 0x00882222u, 0xFFFFFFFFu, 220, radius / 3);
                    draw_text_centered(pixels, buf.stride, buf.width, buf.height, &r_mus_x, "X", font_sc, 0xFFFFFFFFu);
                } else {
                    draw_text_centered(pixels, buf.stride, buf.width, buf.height, &r_mus, "CUSTOM MUSIC FOLDER", s_sc, 0xFFFFFFFFu);
                }
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &r_lic, "ABOUT / LICENSES", s_sc, 0xFFFFFFFFu);
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &r_cls, "CLOSE", font_sc, 0xFFFFFFFFu);
            } else if (state->menu_mode == MENU_DEX) {
                int s_sc = (font_sc > 2 ? font_sc - 1 : 1);
                TouchRect t0 = {px + pw * 0.06f, py + ph * 0.05f, px + pw * 0.34f, py + ph * 0.16f, 0, 0, NULL};
                TouchRect t1 = {px + pw * 0.36f, py + ph * 0.05f, px + pw * 0.64f, py + ph * 0.16f, 0, 0, NULL};
                TouchRect t2 = {px + pw * 0.66f, py + ph * 0.05f, px + pw * 0.94f, py + ph * 0.16f, 0, 0, NULL};
                draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &t0, state->dex_tab == 0 ? 0x002266AAu : 0x00282C34u, 0xFFFFFFFFu, 210, radius / 3);
                draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &t1, state->dex_tab == 1 ? 0x002266AAu : 0x00282C34u, 0xFFFFFFFFu, 210, radius / 3);
                draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &t2, state->dex_tab == 2 ? 0x002266AAu : 0x00282C34u, 0xFFFFFFFFu, 210, radius / 3);
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &t0, "PARTY", s_sc, 0xFFFFFFFFu);
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &t1, "BATTLE", s_sc, 0xFFFFFFFFu);
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &t2, "RADAR", s_sc, 0xFFFFFFFFu);

                FrPartyMon party[6];
                int pcnt = fr_read_party(state->core, state->rom_data, state->rom_size, party);
                int lx = (int)(px + pw * 0.07f);
                int ly = (int)(py + ph * 0.20f);
                int lh = (int)(ph * 0.092f);

                if (state->dex_tab == 0) {
                    if (pcnt == 0) {
                        draw_text_rgba(pixels, buf.stride, buf.width, buf.height, lx, ly, "NO PARTY MON", font_sc, 0xFFAAAAAAu);
                    } else {
                        int idx = state->dex_party_idx % pcnt;
                        const FrPartyMon* m = &party[idx];
                        char l0[80], l1[64], l2[64], l3[64], l4[64], l5[80];
                        snprintf(l0, sizeof(l0), "#%d %s LV%d (%s / %s)", idx + 1, m->name, m->level, fr_nature_name(m->nature), m->ability_name);
                        snprintf(l1, sizeof(l1), "IV:%d/%d/%d/%d/%d/%d", m->ivs[0], m->ivs[1], m->ivs[2], m->ivs[3], m->ivs[4], m->ivs[5]);
                        snprintf(l2, sizeof(l2), "EV:%d/%d/%d/%d/%d/%d", m->evs[0], m->evs[1], m->evs[2], m->evs[3], m->evs[4], m->evs[5]);
                        snprintf(l3, sizeof(l3), "HPOW:%s BP%d", fr_type_name(m->hp_type), m->hp_power);
                        snprintf(l4, sizeof(l4), "ITEM:%s", m->held_name);
                        snprintf(l5, sizeof(l5), "TM/HM:%s", m->tm_hm_moves);
                        draw_text_rgba(pixels, buf.stride, buf.width, buf.height, lx, ly + 0 * lh, l0, s_sc, 0xFF88FF88u);
                        draw_text_rgba(pixels, buf.stride, buf.width, buf.height, lx, ly + 1 * lh, l1, s_sc, 0xFFFFFFFFu);
                        draw_text_rgba(pixels, buf.stride, buf.width, buf.height, lx, ly + 2 * lh, l2, s_sc, 0xFFFFFFFFu);
                        draw_text_rgba(pixels, buf.stride, buf.width, buf.height, lx, ly + 3 * lh, l3, s_sc, 0xFF88DDFFu);
                        draw_text_rgba(pixels, buf.stride, buf.width, buf.height, lx, ly + 4 * lh, l4, s_sc, 0xFFFFDD88u);
                        draw_text_rgba(pixels, buf.stride, buf.width, buf.height, lx, ly + 5 * lh, l5, s_sc, 0xFFFFAAFFu);
                    }
                    TouchRect r_prev = {px + pw * 0.06f, py + ph * 0.82f, px + pw * 0.30f, py + ph * 0.95f, 0, 0, NULL};
                    TouchRect r_next = {px + pw * 0.70f, py + ph * 0.82f, px + pw * 0.94f, py + ph * 0.95f, 0, 0, NULL};
                    draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &r_prev, 0x00224488u, 0xFFFFFFFFu, 200, radius / 2);
                    draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &r_next, 0x00224488u, 0xFFFFFFFFu, 200, radius / 2);
                    draw_text_centered(pixels, buf.stride, buf.width, buf.height, &r_prev, "PREV", s_sc, 0xFFFFFFFFu);
                    draw_text_centered(pixels, buf.stride, buf.width, buf.height, &r_next, "NEXT", s_sc, 0xFFFFFFFFu);
                } else if (state->dex_tab == 1) {
                    FrBattleInfo bi;
                    fr_read_battle(state->core, state->rom_data, state->rom_size, pcnt > 0 ? &party[0] : NULL, &bi);
                    if (!bi.active) {
                        draw_text_rgba(pixels, buf.stride, buf.width, buf.height, lx, ly, "NOT IN BATTLE", font_sc, 0xFFAAAAAAu);
                    } else {
                        char b0[64], b1[64];
                        snprintf(b0, sizeof(b0), "FOE: %s LV%d (%d/%d)", bi.enemy.name, bi.enemy.level, bi.enemy.hp, bi.enemy.max_hp);
                        snprintf(b1, sizeof(b1), "CATCH P:%d%% G:%d%% U:%d%%", bi.catch_poke, bi.catch_great, bi.catch_ultra);
                        draw_text_rgba(pixels, buf.stride, buf.width, buf.height, lx, ly + 0 * lh, b0, s_sc, 0xFFFFAA88u);
                        draw_text_rgba(pixels, buf.stride, buf.width, buf.height, lx, ly + 1 * lh, b1, s_sc, 0xFF88FF88u);
                        for (int m = 0; m < 4; ++m) {
                            if (!bi.moves[m].move_id) continue;
                            char ml[64];
                            snprintf(ml, sizeof(ml), "%.10s %s %s", bi.moves[m].name,
                                     bi.moves[m].is_special ? "SPC" : "PHY", fr_eff_label(bi.moves[m].eff_x4));
                            draw_text_rgba(pixels, buf.stride, buf.width, buf.height, lx, ly + (2 + m) * lh, ml, s_sc, 0xFFFFFFFFu);
                        }
                    }
                } else {
                    FrRadarInfo ri;
                    fr_read_radar(state->core, state->rom_data, state->rom_size, &ri);
                    char rh[48];
                    snprintf(rh, sizeof(rh), "MAP %d:%d (%d WILD)", ri.map_group, ri.map_num, ri.count);
                    draw_text_rgba(pixels, buf.stride, buf.width, buf.height, lx, ly, rh, s_sc, 0xFF88DDFFu);
                    int shown = ri.count < 5 ? ri.count : 5;
                    for (int i = 0; i < shown; ++i) {
                        char rl[48];
                        snprintf(rl, sizeof(rl), "%s %s", ri.mons[i].caught ? "[OK]" : "[NEW]", ri.mons[i].name);
                        draw_text_rgba(pixels, buf.stride, buf.width, buf.height, lx, ly + (1 + i) * lh, rl, s_sc,
                                       ri.mons[i].caught ? 0xFF88FF88u : 0xFFFFDD88u);
                    }
                }

                TouchRect r_cls = {px + pw * 0.38f, py + ph * 0.82f, px + pw * 0.62f, py + ph * 0.95f, 0, 0, NULL};
                draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &r_cls, 0x00552222u, 0xFFFFFFFFu, 200, radius / 2);
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &r_cls, "CLOSE", s_sc, 0xFFFFFFFFu);
            } else if (state->menu_mode == MENU_FILTER) {
                static const char* filter_names[FILTER_COUNT] = {
                    "ORIGINAL", "B&W", "VIVID", "SEPIA",
                    "SCANLINE", "LCD GRID", "NIGHT", "INVERT"
                };
                TouchRect hdr = {px, py + ph * 0.03f, px + pw, py + ph * 0.14f, 0, 0, NULL};
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &hdr, "SCREEN FILTERS", font_sc, 0xFFFFFFFFu);

                float col_w = (pw * 0.86f) / 2.0f;
                float row_h = (ph * 0.62f) / 4.0f;
                for (int i = 0; i < FILTER_COUNT; ++i) {
                    int col = i / 4, row = i % 4;
                    TouchRect r = {px + pw * 0.06f + col * (col_w + pw * 0.02f),
                                   py + ph * 0.16f + row * row_h,
                                   px + pw * 0.06f + (col + 1) * col_w + col * pw * 0.02f - 4.0f,
                                   py + ph * 0.16f + (row + 1) * row_h - 6.0f, 0, 0, NULL};
                    bool sel = (state->ui_cfg.filter_mode == (uint8_t)i);
                    draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &r, sel ? 0x00226633u : 0x00282C34u, 0xCCFFFFFFu, 200, radius / 3);
                    draw_text_centered(pixels, buf.stride, buf.width, buf.height, &r, filter_names[i], font_sc, 0xFFFFFFFFu);
                }
                TouchRect r_cls = {px + pw * 0.35f, py + ph * 0.82f, px + pw * 0.65f, py + ph * 0.95f, 0, 0, NULL};
                draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &r_cls, 0x00552222u, 0xFFFFFFFFu, 200, radius / 2);
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &r_cls, "CLOSE", font_sc, 0xFFFFFFFFu);
            } else if (state->menu_mode == MENU_MUSIC_DIR) {
                TouchRect hdr = {px, py + ph * 0.02f, px + pw, py + ph * 0.14f, 0, 0, NULL};
                char hdr_t[64];
                snprintf(hdr_t, sizeof(hdr_t), "FOLDER: %.34s", state->browse_dir);
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &hdr, hdr_t, font_sc > 2 ? font_sc - 1 : 1, 0xFFFFFFFFu);

                TouchRect r_up  = {px + pw * 0.06f, py + ph * 0.16f, px + pw * 0.24f, py + ph * 0.28f, 0, 0, NULL};
                TouchRect r_app = {px + pw * 0.27f, py + ph * 0.16f, px + pw * 0.56f, py + ph * 0.28f, 0, 0, NULL};
                TouchRect r_sel = {px + pw * 0.59f, py + ph * 0.16f, px + pw * 0.94f, py + ph * 0.28f, 0, 0, NULL};
                draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &r_up,  0x00333344u, 0xFFFFFFFFu, 200, radius / 3);
                draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &r_app, 0x00224488u, 0xFFFFFFFFu, 200, radius / 3);
                draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &r_sel, 0x00226633u, 0xFFFFFFFFu, 200, radius / 3);
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &r_up,  "UP", font_sc, 0xFFFFFFFFu);
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &r_app, "APP MUSIC", font_sc, 0xFFFFFFFFu);
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &r_sel, "SELECT THIS", font_sc, 0xFFFFFFFFu);

                int start = state->browse_page * 4;
                int end = start + 4;
                if (end > state->sub_dir_count) end = state->sub_dir_count;
                float row_h = (ph * 0.48f) / 4.0f;
                for (int i = start; i < end; ++i) {
                    TouchRect row = {px + pw * 0.06f, py + ph * 0.31f + (i - start) * row_h, px + pw * 0.94f, py + ph * 0.31f + (i - start + 1) * row_h - 4.0f, 0, 0, NULL};
                    draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &row, 0x00282C34u, 0xCCFFFFFFu, 200, radius / 3);
                    draw_text_rgba(pixels, buf.stride, buf.width, buf.height, (int)(row.x0 + 12), (int)(row.y0 + (row_h - 7 * font_sc) * 0.5f), state->sub_dirs[i], font_sc, 0xFFFFFFFFu);
                }

                TouchRect r_prev = {px + pw * 0.06f, py + ph * 0.82f, px + pw * 0.30f, py + ph * 0.95f, 0, 0, NULL};
                TouchRect r_cls  = {px + pw * 0.38f, py + ph * 0.82f, px + pw * 0.62f, py + ph * 0.95f, 0, 0, NULL};
                TouchRect r_next = {px + pw * 0.70f, py + ph * 0.82f, px + pw * 0.94f, py + ph * 0.95f, 0, 0, NULL};
                draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &r_prev, 0x00224488u, 0xFFFFFFFFu, 200, radius / 2);
                draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &r_cls,  0x00552222u, 0xFFFFFFFFu, 200, radius / 2);
                draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &r_next, 0x00224488u, 0xFFFFFFFFu, 200, radius / 2);
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &r_prev, "PREV", font_sc, 0xFFFFFFFFu);
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &r_cls,  "CLOSE", font_sc, 0xFFFFFFFFu);
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &r_next, "NEXT", font_sc, 0xFFFFFFFFu);
            } else if (state->menu_mode == MENU_VOLUME) {
                TouchRect hdr = {px, py + ph * 0.04f, px + pw, py + ph * 0.16f, 0, 0, NULL};
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &hdr, "VOLUME MIXER (0-10)", font_sc, 0xFFFFFFFFu);

                char gtxt[32], mtxt[32];
                snprintf(gtxt, sizeof(gtxt), "GAME SOUND: %d/10", state->ui_cfg.game_vol);
                snprintf(mtxt, sizeof(mtxt), "CUSTOM MUSIC: %d/10", state->ui_cfg.music_vol);
                draw_text_rgba(pixels, buf.stride, buf.width, buf.height, (int)(px + pw * 0.06f), (int)(py + ph * 0.26f), gtxt, font_sc, 0xFFFFFFFFu);
                draw_text_rgba(pixels, buf.stride, buf.width, buf.height, (int)(px + pw * 0.06f), (int)(py + ph * 0.52f), mtxt, font_sc, 0xFFFFFFFFu);

                TouchRect r_gm = {px + pw * 0.56f, py + ph * 0.22f, px + pw * 0.72f, py + ph * 0.38f, 0, 0, NULL};
                TouchRect r_gp = {px + pw * 0.76f, py + ph * 0.22f, px + pw * 0.92f, py + ph * 0.38f, 0, 0, NULL};
                TouchRect r_mm = {px + pw * 0.56f, py + ph * 0.48f, px + pw * 0.72f, py + ph * 0.64f, 0, 0, NULL};
                TouchRect r_mp = {px + pw * 0.76f, py + ph * 0.48f, px + pw * 0.92f, py + ph * 0.64f, 0, 0, NULL};
                TouchRect r_cls = {px + pw * 0.35f, py + ph * 0.78f, px + pw * 0.65f, py + ph * 0.94f, 0, 0, NULL};
                draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &r_gm, 0x00224488u, 0xFFFFFFFFu, 200, radius / 2);
                draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &r_gp, 0x00226633u, 0xFFFFFFFFu, 200, radius / 2);
                draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &r_mm, 0x00224488u, 0xFFFFFFFFu, 200, radius / 2);
                draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &r_mp, 0x00226633u, 0xFFFFFFFFu, 200, radius / 2);
                draw_squircle_rgba(pixels, buf.stride, buf.width, buf.height, &r_cls, 0x00552222u, 0xFFFFFFFFu, 200, radius / 2);
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &r_gm, "-", font_sc, 0xFFFFFFFFu);
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &r_gp, "+", font_sc, 0xFFFFFFFFu);
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &r_mm, "-", font_sc, 0xFFFFFFFFu);
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &r_mp, "+", font_sc, 0xFFFFFFFFu);
                draw_text_centered(pixels, buf.stride, buf.width, buf.height, &r_cls, "CLOSE", font_sc, 0xFFFFFFFFu);
            }
        }
    }

    ANativeWindow_unlockAndPost(win);
    ANativeWindow_release(win);
}

/* =========================================================================
 * ROM Loading & Emulation Thread
 * ========================================================================= */
static void init_paths_and_cfg(AppState* state) {
    if (state->activity->internalDataPath) {
        snprintf(state->internal_sav, sizeof(state->internal_sav), "%s/firered.sav", state->activity->internalDataPath);
        snprintf(state->rom_file_path, sizeof(state->rom_file_path), "%s/rom.gba", state->activity->internalDataPath);
        snprintf(state->autosave_path, sizeof(state->autosave_path), "%s/autosave.ss0", state->activity->internalDataPath);
        snprintf(state->autosave_thumb_path, sizeof(state->autosave_thumb_path), "%s/autosave.thm", state->activity->internalDataPath);
        snprintf(state->rand_cfg_path, sizeof(state->rand_cfg_path), "%s/rand.cfg", state->activity->internalDataPath);
        snprintf(state->ui_cfg_path, sizeof(state->ui_cfg_path), "%s/ui.cfg", state->activity->internalDataPath);
    }
    if (state->activity->externalDataPath) {
        snprintf(state->export_sav, sizeof(state->export_sav), "%s/firered.sav", state->activity->externalDataPath);
        snprintf(state->app_music_dir, sizeof(state->app_music_dir), "%s/Music", state->activity->externalDataPath);
        mkdir(state->app_music_dir, 0755);
    }
    load_ui_cfg(state);
    load_rand_cfg(state);
}

static bool verify_and_load_rom_file(AppState* state) {
    if (!state->rom_file_path[0]) return false;
    FILE* f = fopen(state->rom_file_path, "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (len < 0x1000000L || len > 0x2000000L) {
        fclose(f);
        remove(state->rom_file_path);
        snprintf(state->boot_err, sizeof(state->boot_err), "INVALID SIZE (NEED 16MB GBA ROM)");
        return false;
    }

    uint8_t* tmp_clean = (uint8_t*)malloc((size_t)len);
    uint8_t* tmp_rom   = (uint8_t*)malloc((size_t)len);
    if (!tmp_clean || !tmp_rom) {
        free(tmp_clean); free(tmp_rom); fclose(f);
        return false;
    }
    if (fread(tmp_clean, 1, (size_t)len, f) != (size_t)len) {
        free(tmp_clean); free(tmp_rom); fclose(f);
        return false;
    }
    fclose(f);

    /* Verify GBA header checksum (0xA0..0xBC) and FireRed game code BPRE */
    uint8_t chk = 0;
    for (int i = 0xA0; i <= 0xBC; ++i) chk = (uint8_t)(chk - tmp_clean[i]);
    chk = (uint8_t)(chk - 0x19u);
    if (chk != tmp_clean[0xBD] || memcmp(tmp_clean + 0xAC, "BPRE", 4) != 0) {
        free(tmp_clean); free(tmp_rom);
        remove(state->rom_file_path);
        snprintf(state->boot_err, sizeof(state->boot_err), "INVALID ROM: NEED BPRE REVISION");
        return false;
    }

    free(state->clean_rom);
    free(state->rom_data);
    state->clean_rom = tmp_clean;
    state->rom_data  = tmp_rom;
    state->rom_size  = (size_t)len;
    state->boot_err[0] = '\0';

    apply_randomizer(state);
    if (state->core) {
        state->core->unloadROM(state->core);
        state->core->deinit(state->core);
        state->core = NULL;
    }
    state->save_vf = NULL;
    state->cheat_count = 0;

    state->core = mCoreCreate(mPLATFORM_GBA);
    if (!state->core) return false;
    state->core->init(state->core);
    mCoreInitConfig(state->core, NULL);
    state->core->setVideoBuffer(state->core, state->video_buf, GBA_WIDTH);
    state->core->setAudioBufferSize(state->core, 2048);

    struct VFile* vf = VFileFromConstMemory(state->rom_data, state->rom_size);
    if (!state->core->loadROM(state->core, vf)) return false;
    if (state->internal_sav[0]) {
        state->save_vf = VFileOpen(state->internal_sav, O_CREAT | O_RDWR);
        if (state->save_vf) state->core->loadSave(state->core, state->save_vf);
    }
    state->core->reset(state->core);
    try_load_thumb(state);
    try_load_autosave(state);
    load_cheats_from_markdown(state);
    state->boot_stage = BOOT_READY;
    LOGI("Verified and loaded FireRed ROM (%zu bytes)", state->rom_size);
    return true;
}

static int64_t now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000LL + ts.tv_nsec / 1000LL;
}

static void* emu_thread_main(void* arg) {
    AppState* state = (AppState*)arg;
    audio_init();
    init_paths_and_cfg(state);
    if (verify_and_load_rom_file(state)) {
        state->boot_stage = BOOT_READY;
    } else {
        state->boot_stage = BOOT_WELCOME;
        state->boot_err[0] = '\0';
    }

    while (true) {
        pthread_mutex_lock(&state->mutex);
        while (!state->destroy_requested && (!state->resumed || !state->window)) {
            pthread_cond_wait(&state->cond, &state->mutex);
        }
        bool quit = state->destroy_requested;
        pthread_mutex_unlock(&state->mutex);
        if (quit) break;

        int64_t t0 = now_us();
        audio_watchdog_tick();
        if (state->rom_load_pending) {
            state->rom_load_pending = false;
            verify_and_load_rom_file(state);
        }
        if (state->boot_stage == BOOT_READY && state->import_reload_pending) {
            state->import_reload_pending = false;
            state->rand_cfg.locked = 1;
            save_rand_cfg(state);
            reload_rom_with_randomizer(state);
            state->menu_mode = MENU_NONE;
        }
        process_input(state);
        if (state->boot_stage == BOOT_READY && !state->layout_edit_mode && state->menu_mode == MENU_NONE) {
            uint32_t keys = state->touch_keys | state->hw_keys;
            if (state->turbo_mask && ((++state->turbo_frames & 3) < 2)) {
                keys |= state->turbo_mask;
            }
            state->core->setKeys(state->core, keys);
            int frames = state->gamepad_fast_fwd ? 4 : state->speed_mult;
            for (int f = 0; f < frames; ++f) {
                state->core->runFrame(state->core);
                struct mAudioBuffer* ab = state->core->getAudioBuffer(state->core);
                if (ab) {
                    size_t avail = mAudioBufferAvailable(ab);
                    while (avail > 0) {
                        int16_t pcm[2048 * 2];
                        size_t chunk = avail > 2048 ? 2048 : avail;
                        size_t got = mAudioBufferRead(ab, pcm, chunk);
                        if (got == 0) break;
                        /* Only push first speed frame to keep pitch normal at 2x-4x, or push all? Push when f == 0 for clean audio */
                        if (f == 0) {
                            audio_push_gba_pcm(pcm, got, state->core->audioSampleRate(state->core));
                        }
                        avail -= got;
                    }
                }
            }
            if (++state->rewind_frames >= 90) {
                state->rewind_frames = 0;
                capture_rewind_snapshot(state);
            }
            if (++state->nuzlocke_frames >= 15) {
                state->nuzlocke_frames = 0;
                enforce_nuzlocke(state);
                apply_held_item_randomizer(state);
            }
            if (!state->rand_cfg.locked && (++state->lock_check_frames >= 120)) {
                state->lock_check_frames = 0;
                if (state->internal_sav[0] && save_file_has_data(state->internal_sav)) {
                    state->rand_cfg.locked = 1;
                    save_rand_cfg(state);
                }
            }
            if (state->ui_cfg.autosave && (++state->autosave_frames >= 600 || state->autosave_pending)) {
                state->autosave_frames = 0;
                state->autosave_pending = false;
                perform_autosave(state);
            }
        }
        if (state->autosave_pending && state->ui_cfg.autosave) {
            state->autosave_pending = false;
            perform_autosave(state);
        }
        render_frame(state);

        int64_t elapsed = now_us() - t0;
        if (elapsed < 16666) {
            usleep((useconds_t)(16666 - elapsed));
        }
    }

    if (state->ui_cfg.autosave) {
        perform_autosave(state);
    }
    for (int i = 0; i < REWIND_SLOTS; ++i) {
        free(state->rewind_buf[i]);
        state->rewind_buf[i] = NULL;
    }
    audio_shutdown();
    if (state->core) {
        state->core->unloadROM(state->core);
        state->core->deinit(state->core);
        state->core = NULL;
    }
    free(state->clean_rom);
    state->clean_rom = NULL;
    free(state->rom_data);
    state->rom_data = NULL;
    return NULL;
}

/* =========================================================================
 * ANativeActivity Lifecycle Callbacks
 * ========================================================================= */
static void on_destroy(ANativeActivity* activity) {
    AppState* state = (AppState*)activity->instance;
    pthread_mutex_lock(&state->mutex);
    state->destroy_requested = true;
    pthread_cond_broadcast(&state->cond);
    pthread_mutex_unlock(&state->mutex);
    pthread_join(state->thread, NULL);
    pthread_cond_destroy(&state->cond);
    pthread_mutex_destroy(&state->mutex);
    free(state);
}

static void on_resume(ANativeActivity* activity) {
    AppState* state = (AppState*)activity->instance;
    audio_set_paused(false);
    pthread_mutex_lock(&state->mutex);
    state->resumed = true;
    pthread_cond_broadcast(&state->cond);
    pthread_mutex_unlock(&state->mutex);
}

static void on_pause(ANativeActivity* activity) {
    AppState* state = (AppState*)activity->instance;
    audio_set_paused(true);
    pthread_mutex_lock(&state->mutex);
    if (state->ui_cfg.autosave) {
        state->autosave_pending = true;
    }
    state->resumed = false;
    pthread_cond_broadcast(&state->cond);
    pthread_mutex_unlock(&state->mutex);
}

static void on_stop(ANativeActivity* activity) {
    AppState* state = (AppState*)activity->instance;
    pthread_mutex_lock(&state->mutex);
    state->autosave_pending = true;
    pthread_cond_broadcast(&state->cond);
    pthread_mutex_unlock(&state->mutex);
}

static void on_window_created(ANativeActivity* activity, ANativeWindow* window) {
    AppState* state = (AppState*)activity->instance;
    ANativeWindow_setBuffersGeometry(window, 0, 0, WINDOW_FORMAT_RGBA_8888);
    pthread_mutex_lock(&state->mutex);
    state->window = window;
    pthread_cond_broadcast(&state->cond);
    pthread_mutex_unlock(&state->mutex);
}

static void on_window_destroyed(ANativeActivity* activity, ANativeWindow* window) {
    (void)window;
    AppState* state = (AppState*)activity->instance;
    pthread_mutex_lock(&state->mutex);
    state->window = NULL;
    pthread_cond_broadcast(&state->cond);
    pthread_mutex_unlock(&state->mutex);
}

static void on_input_queue_created(ANativeActivity* activity, AInputQueue* queue) {
    AppState* state = (AppState*)activity->instance;
    pthread_mutex_lock(&state->mutex);
    state->input_queue = queue;
    pthread_cond_broadcast(&state->cond);
    pthread_mutex_unlock(&state->mutex);
}

static void on_input_queue_destroyed(ANativeActivity* activity, AInputQueue* queue) {
    (void)queue;
    AppState* state = (AppState*)activity->instance;
    pthread_mutex_lock(&state->mutex);
    state->input_queue = NULL;
    pthread_cond_broadcast(&state->cond);
    pthread_mutex_unlock(&state->mutex);
}

static bool verify_apk_signature(ANativeActivity* activity) {
    static const uint8_t k_expected_sha256[32] = {
        0x81,0xE4,0x10,0xD5,0x2D,0x43,0x15,0x3F,0x0D,0xB9,0x73,0x30,0x3C,0xAB,0xEE,0x53,
        0xBB,0x20,0xA2,0xDA,0x78,0x91,0x68,0x97,0xA7,0xE2,0xCC,0x88,0x37,0xFF,0x1F,0x3C
    };
    if (!activity || !activity->vm || !activity->clazz) return false;

    JNIEnv* env = NULL;
    bool attached = false;
    jint res = (*activity->vm)->GetEnv(activity->vm, (void**)&env, JNI_VERSION_1_6);
    if (res == JNI_EDETACHED) {
        if ((*activity->vm)->AttachCurrentThread(activity->vm, &env, NULL) != 0) return false;
        attached = true;
    } else if (res != JNI_OK) {
        return false;
    }

    bool ok = false;
    if ((*env)->PushLocalFrame(env, 24) == 0) {
        jclass act_cls = (*env)->GetObjectClass(env, activity->clazz);
        jmethodID m_pkg = (*env)->GetMethodID(env, act_cls, "getPackageName", "()Ljava/lang/String;");
        jmethodID m_pm  = (*env)->GetMethodID(env, act_cls, "getPackageManager", "()Landroid/content/pm/PackageManager;");
        jstring pkg = (jstring)(*env)->CallObjectMethod(env, activity->clazz, m_pkg);
        jobject pm  = (*env)->CallObjectMethod(env, activity->clazz, m_pm);

        jclass pm_cls = (*env)->GetObjectClass(env, pm);
        jmethodID m_pinfo = (*env)->GetMethodID(env, pm_cls, "getPackageInfo", "(Ljava/lang/String;I)Landroid/content/pm/PackageInfo;");

        jobjectArray sigs = NULL;
        /* Try API 28+ GET_SIGNING_CERTIFICATES (0x08000000) first */
        jobject pinfo = (*env)->CallObjectMethod(env, pm, m_pinfo, pkg, (jint)0x08000000);
        if (!(*env)->ExceptionCheck(env) && pinfo) {
            jclass pi_cls = (*env)->GetObjectClass(env, pinfo);
            jfieldID f_si = (*env)->GetFieldID(env, pi_cls, "signingInfo", "Landroid/content/pm/SigningInfo;");
            if (!(*env)->ExceptionCheck(env) && f_si) {
                jobject si = (*env)->GetObjectField(env, pinfo, f_si);
                if (si) {
                    jclass si_cls = (*env)->GetObjectClass(env, si);
                    jmethodID m_apk_sigs = (*env)->GetMethodID(env, si_cls, "getApkContentsSigners", "()[Landroid/content/pm/Signature;");
                    sigs = (jobjectArray)(*env)->CallObjectMethod(env, si, m_apk_sigs);
                }
            } else {
                (*env)->ExceptionClear(env);
            }
        } else {
            (*env)->ExceptionClear(env);
        }

        /* Fallback to legacy GET_SIGNATURES (0x00000040) */
        if (!sigs) {
            pinfo = (*env)->CallObjectMethod(env, pm, m_pinfo, pkg, (jint)0x00000040);
            if (!(*env)->ExceptionCheck(env) && pinfo) {
                jclass pi_cls = (*env)->GetObjectClass(env, pinfo);
                jfieldID f_sigs = (*env)->GetFieldID(env, pi_cls, "signatures", "[Landroid/content/pm/Signature;");
                if (f_sigs) sigs = (jobjectArray)(*env)->GetObjectField(env, pinfo, f_sigs);
            } else {
                (*env)->ExceptionClear(env);
            }
        }

        if (sigs && (*env)->GetArrayLength(env, sigs) > 0) {
            jobject sig0 = (*env)->GetObjectArrayElement(env, sigs, 0);
            jclass sig_cls = (*env)->GetObjectClass(env, sig0);
            jmethodID m_bytes = (*env)->GetMethodID(env, sig_cls, "toByteArray", "()[B");
            jbyteArray cert_bytes = (jbyteArray)(*env)->CallObjectMethod(env, sig0, m_bytes);

            jclass md_cls = (*env)->FindClass(env, "java/security/MessageDigest");
            jmethodID m_inst = (*env)->GetStaticMethodID(env, md_cls, "getInstance", "(Ljava/lang/String;)Ljava/security/MessageDigest;");
            jmethodID m_dig  = (*env)->GetMethodID(env, md_cls, "digest", "([B)[B");
            jstring alg = (*env)->NewStringUTF(env, "SHA-256");
            jobject md = (*env)->CallStaticObjectMethod(env, md_cls, m_inst, alg);
            jbyteArray digest = (jbyteArray)(*env)->CallObjectMethod(env, md, m_dig, cert_bytes);

            if (!(*env)->ExceptionCheck(env) && digest && (*env)->GetArrayLength(env, digest) == 32) {
                jbyte buf[32];
                (*env)->GetByteArrayRegion(env, digest, 0, 32, buf);
                ok = (memcmp(buf, k_expected_sha256, 32) == 0);
            } else {
                (*env)->ExceptionClear(env);
            }
        }
        (*env)->PopLocalFrame(env, NULL);
    }

    if (attached) (*activity->vm)->DetachCurrentThread(activity->vm);
    return ok;
}

__attribute__((visibility("default")))
void ANativeActivity_onCreate(ANativeActivity* activity, void* savedState, size_t savedStateSize) {
    (void)savedState;
    (void)savedStateSize;

    if (!verify_apk_signature(activity)) {
        LOGE("Signature tamper check failed; exiting.");
        ANativeActivity_finish(activity);
        return;
    }

    AppState* state = (AppState*)calloc(1, sizeof(AppState));
    state->activity   = activity;
    state->speed_mult = 1;
    state->menu_mode  = MENU_NONE;
    state->pending_rand_mode = -1;
    state->drag_btn_idx = -1;
    pthread_mutex_init(&state->mutex, NULL);
    pthread_cond_init(&state->cond, NULL);

    g_app_instance = state;
    activity->instance = state;
    activity->callbacks->onDestroy               = on_destroy;
    activity->callbacks->onResume                = on_resume;
    activity->callbacks->onPause                 = on_pause;
    activity->callbacks->onStop                  = on_stop;
    activity->callbacks->onNativeWindowCreated   = on_window_created;
    activity->callbacks->onNativeWindowDestroyed = on_window_destroyed;
    activity->callbacks->onInputQueueCreated     = on_input_queue_created;
    activity->callbacks->onInputQueueDestroyed   = on_input_queue_destroyed;

    pthread_create(&state->thread, NULL, emu_thread_main, state);
}
