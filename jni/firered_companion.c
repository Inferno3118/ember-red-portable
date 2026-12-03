#include "firered_companion.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define BPRE_SPECIES_NAMES_OFF 0x245EE0u
#define BPRE_MOVE_NAMES_OFF    0x247094u
#define BPRE_ABILITY_NAMES_OFF 0x24FC40u
#define BPRE_BATTLE_MOVES_OFF  0x250C04u
#define BPRE_BASE_STATS_OFF    0x254784u
#define BPRE_ITEMS_OFF         0x3DB028u
#define BPRE_WILD_HEADERS_OFF  0x3C9CB8u
#define BPRE_TMHM_MOVES_OFF    0x45A5A4u

static const char* const g_natures[25] = {
    "HARDY","LONELY","BRAVE","ADAMANT","NAUGHTY",
    "BOLD","DOCILE","RELAXED","IMPISH","LAX",
    "TIMID","HASTY","SERIOUS","JOLLY","NAIVE",
    "MODEST","MILD","QUIET","BASHFUL","RASH",
    "CALM","GENTLE","SASSY","CAREFUL","QUIRKY"
};

/* Gen 3 types: 0..8 Physical, 9=???, 10..17 Special */
static const char* const g_types[18] = {
    "NORMAL","FIGHT","FLYING","POISON","GROUND","ROCK","BUG","GHOST","STEEL",
    "???","FIRE","WATER","GRASS","ELECTR","PSYCHC","ICE","DRAGON","DARK"
};

static const uint8_t g_hp_types[16] = {
    1, 2, 3, 4, 5, 6, 7, 8, 10, 11, 12, 13, 14, 15, 16, 17
};

/* Substruct order table for personality % 24: slot s -> G(0), A(1), E(2), M(3) */
static const uint8_t g_sub_order[24][4] = {
    {0,1,2,3},{0,1,3,2},{0,2,1,3},{0,2,3,1},{0,3,1,2},{0,3,2,1},
    {1,0,2,3},{1,0,3,2},{1,2,0,3},{1,2,3,0},{1,3,0,2},{1,3,2,0},
    {2,0,1,3},{2,0,3,1},{2,1,0,3},{2,1,3,0},{2,3,0,1},{2,3,1,0},
    {3,0,1,2},{3,0,2,1},{3,1,0,2},{3,1,2,0},{3,2,0,1},{3,2,1,0}
};

/* Compact Gen 3 type chart: 2=0.5x, 4=1x, 8=2x, 0=0x (indexed [atk][def] for 18 types) */
static uint8_t type_mult_x4(uint8_t atk, uint8_t def) {
    if (atk >= 18 || def >= 18 || atk == 9 || def == 9) return 4;
    static const uint8_t chart[18][18] = {
        /* NOR */ {4,4,4,4,4,2,4,0,2,4,4,4,4,4,4,4,4,4},
        /* FGT */ {8,4,2,2,4,8,2,0,8,4,4,4,4,4,2,8,4,8},
        /* FLY */ {4,8,4,4,4,2,8,4,2,4,4,4,8,2,4,4,4,4},
        /* PSN */ {4,4,4,2,2,2,4,2,0,4,4,4,8,4,4,4,4,4},
        /* GND */ {4,4,0,8,4,8,2,4,8,4,8,4,2,8,4,4,4,4},
        /* RCK */ {4,2,8,4,2,4,8,4,2,4,8,4,4,4,4,8,4,4},
        /* BUG */ {4,2,2,2,4,4,4,2,2,4,2,4,8,4,8,4,4,8},
        /* GHO */ {0,4,4,4,4,4,4,8,2,4,4,4,4,4,8,4,4,2},
        /* STL */ {4,4,4,4,4,8,4,4,2,4,2,2,4,2,4,8,4,4},
        /* ??? */ {4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4},
        /* FIR */ {4,4,4,4,4,2,8,4,8,4,2,2,8,4,4,8,2,4},
        /* WAT */ {4,4,4,4,8,8,4,4,4,4,8,2,2,4,4,4,2,4},
        /* GRS */ {4,4,2,2,8,8,2,4,2,4,2,8,2,4,4,4,2,4},
        /* ELC */ {4,4,8,4,0,4,4,4,4,4,4,8,2,2,4,4,2,4},
        /* PSY */ {4,8,4,8,4,4,4,4,2,4,4,4,4,4,2,4,4,0},
        /* ICE */ {4,4,8,4,8,4,4,4,2,4,2,2,8,4,4,2,8,4},
        /* DRG */ {4,4,4,4,4,4,4,4,2,4,4,4,4,4,4,4,8,4},
        /* DRK */ {4,2,4,4,4,4,4,8,2,4,4,4,4,4,8,4,4,2}
    };
    return chart[atk][def];
}

static char decode_g3_char(uint8_t b) {
    if (b == 0x00) return ' ';
    if (b >= 0xA1 && b <= 0xAA) return (char)('0' + (b - 0xA1));
    if (b >= 0xBB && b <= 0xD4) return (char)('A' + (b - 0xBB));
    if (b >= 0xD5 && b <= 0xEE) return (char)('a' + (b - 0xD5));
    if (b == 0xAE) return '-';
    if (b == 0xAD) return '.';
    return ' ';
}

static void decode_rom_str(const uint8_t* rom, size_t rom_size, size_t off, size_t max_len, char* dst, size_t dst_sz) {
    size_t j = 0;
    for (size_t i = 0; i < max_len && off + i < rom_size && j + 1 < dst_sz; ++i) {
        uint8_t b = rom[off + i];
        if (b == 0xFF) break;
        dst[j++] = decode_g3_char(b);
    }
    dst[j] = '\0';
}

static void decrypt_mon(struct mCore* c, const uint8_t* rom, size_t rom_size, uint32_t addr, FrPartyMon* out) {
    memset(out, 0, sizeof(*out));
    uint32_t pers = c->busRead32(c, addr + 0x00u);
    uint32_t otid = c->busRead32(c, addr + 0x04u);
    if (pers == 0 && otid == 0) return;

    uint32_t key = pers ^ otid;
    uint32_t dec[12];
    for (int i = 0; i < 12; ++i) {
        dec[i] = c->busRead32(c, addr + 0x20u + (uint32_t)i * 4u) ^ key;
    }

    int order = (int)(pers % 24u);
    int g_idx = -1, a_idx = -1, e_idx = -1, m_idx = -1;
    for (int s = 0; s < 4; ++s) {
        if (g_sub_order[order][s] == 0) g_idx = s;
        if (g_sub_order[order][s] == 1) a_idx = s;
        if (g_sub_order[order][s] == 2) e_idx = s;
        if (g_sub_order[order][s] == 3) m_idx = s;
    }

    const uint32_t* g = &dec[g_idx * 3];
    const uint32_t* a = &dec[a_idx * 3];
    const uint32_t* e = &dec[e_idx * 3];
    const uint32_t* m = &dec[m_idx * 3];

    out->species = (uint16_t)(g[0] & 0xFFFFu);
    if (out->species == 0 || out->species > 411) return;

    out->valid     = true;
    out->held_item = (uint16_t)(g[0] >> 16);
    out->nature    = (uint8_t)(pers % 25u);
    out->level     = c->busRead8(c, addr + 0x54u);
    out->hp        = c->busRead16(c, addr + 0x56u);
    out->max_hp    = c->busRead16(c, addr + 0x58u);

    decode_rom_str(rom, rom_size, BPRE_SPECIES_NAMES_OFF + (size_t)out->species * 11u, 11, out->name, sizeof(out->name));
    if (out->held_item > 0 && out->held_item < 375) {
        decode_rom_str(rom, rom_size, BPRE_ITEMS_OFF + (size_t)out->held_item * 44u, 14, out->held_name, sizeof(out->held_name));
    } else {
        snprintf(out->held_name, sizeof(out->held_name), "NONE");
    }

    out->moves[0] = (uint16_t)(a[0] & 0xFFFFu);
    out->moves[1] = (uint16_t)(a[0] >> 16);
    out->moves[2] = (uint16_t)(a[1] & 0xFFFFu);
    out->moves[3] = (uint16_t)(a[1] >> 16);

    out->tm_hm_moves[0] = '\0';
    for (int k = 0; k < 4; ++k) {
        uint16_t mid = out->moves[k];
        if (mid == 0) continue;
        for (int t = 0; t < 58; ++t) {
            size_t toff = BPRE_TMHM_MOVES_OFF + (size_t)t * 2u;
            if (toff + 2 > rom_size) break;
            uint16_t tm_id = (uint16_t)(rom[toff] | ((uint16_t)rom[toff + 1] << 8));
            if (tm_id == mid) {
                char tag[12];
                if (t < 50) snprintf(tag, sizeof(tag), "TM%02d", t + 1);
                else        snprintf(tag, sizeof(tag), "HM%02d", t - 49);
                if (out->tm_hm_moves[0]) {
                    strncat(out->tm_hm_moves, ",", sizeof(out->tm_hm_moves) - strlen(out->tm_hm_moves) - 1);
                }
                strncat(out->tm_hm_moves, tag, sizeof(out->tm_hm_moves) - strlen(out->tm_hm_moves) - 1);
                break;
            }
        }
    }
    if (!out->tm_hm_moves[0]) snprintf(out->tm_hm_moves, sizeof(out->tm_hm_moves), "NONE");

    uint32_t ev0 = e[0], ev1 = e[1];
    out->evs[0] = (uint8_t)(ev0 & 0xFFu);
    out->evs[1] = (uint8_t)((ev0 >> 8) & 0xFFu);
    out->evs[2] = (uint8_t)((ev0 >> 16) & 0xFFu);
    out->evs[3] = (uint8_t)((ev0 >> 24) & 0xFFu);
    out->evs[4] = (uint8_t)(ev1 & 0xFFu);
    out->evs[5] = (uint8_t)((ev1 >> 8) & 0xFFu);

    uint32_t ivw = m[1];
    for (int k = 0; k < 6; ++k) {
        out->ivs[k] = (uint8_t)((ivw >> (k * 5)) & 31u);
    }

    size_t b_off = BPRE_BASE_STATS_OFF + (size_t)out->species * 28u;
    uint8_t ab_id = 0;
    if (b_off + 24 <= rom_size) {
        uint8_t ab0 = rom[b_off + 22];
        uint8_t ab1 = rom[b_off + 23];
        uint32_t ab_bit = (ivw >> 31) & 1u;
        ab_id = (ab_bit && ab1 != 0) ? ab1 : ab0;
    }
    if (ab_id > 0 && ab_id < 78) {
        decode_rom_str(rom, rom_size, BPRE_ABILITY_NAMES_OFF + (size_t)ab_id * 13u, 13, out->ability_name, sizeof(out->ability_name));
    } else {
        snprintf(out->ability_name, sizeof(out->ability_name), "NONE");
    }

    int tbits = 0, pbits = 0;
    for (int k = 0; k < 6; ++k) {
        tbits |= (out->ivs[k] & 1) << k;
        pbits |= ((out->ivs[k] >> 1) & 1) << k;
    }
    out->hp_type  = g_hp_types[(tbits * 15) / 63];
    out->hp_power = (uint8_t)(30 + (pbits * 40) / 63);
}

int fr_read_party(struct mCore* core, const uint8_t* rom, size_t rom_size, FrPartyMon out[6]) {
    for (int i = 0; i < 6; ++i) out[i].valid = false;
    if (!core || !rom) return 0;
    uint8_t count = core->busRead8(core, 0x02024029u);
    if (count > 6) count = 6;
    int valid_cnt = 0;
    for (int i = 0; i < count; ++i) {
        FrPartyMon mon;
        decrypt_mon(core, rom, rom_size, 0x02024284u + (uint32_t)i * 100u, &mon);
        if (mon.valid) {
            out[valid_cnt++] = mon;
        }
    }
    return valid_cnt;
}

static int calc_catch_pct(uint16_t hp, uint16_t max_hp, uint8_t catch_rate, uint32_t status, float ball_mult) {
    if (max_hp == 0) return 0;
    float s_bonus = 1.0f;
    if ((status & 0x7u) != 0 || (status & 0x20u) != 0) s_bonus = 2.0f; /* sleep/freeze */
    else if ((status & 0xD8u) != 0) s_bonus = 1.5f;                     /* psn/burn/par */

    float a = ((3.0f * max_hp - 2.0f * hp) * catch_rate * ball_mult / (3.0f * max_hp)) * s_bonus;
    if (a >= 255.0f) return 100;
    if (a <= 0.0f) return 0;
    float pct = powf(a / 255.0f, 0.75f) * 100.0f;
    int ip = (int)(pct + 0.5f);
    return ip > 100 ? 100 : (ip < 1 ? 1 : ip);
}

void fr_read_battle(struct mCore* core, const uint8_t* rom, size_t rom_size, const FrPartyMon* lead, FrBattleInfo* out) {
    memset(out, 0, sizeof(*out));
    if (!core || !rom) return;
    out->active = (core->busRead8(core, 0x03003529u) & 0x02u) != 0;
    if (!out->active) return;

    decrypt_mon(core, rom, rom_size, 0x0202402Cu, &out->enemy);
    if (!out->enemy.valid) { out->active = false; return; }

    uint32_t status = core->busRead32(core, 0x0202402Cu + 0x50u);
    size_t b_off = BPRE_BASE_STATS_OFF + (size_t)out->enemy.species * 28u;
    uint8_t et1 = (b_off + 8 < rom_size) ? rom[b_off + 6] : 0;
    uint8_t et2 = (b_off + 8 < rom_size) ? rom[b_off + 7] : 0;
    uint8_t crate = (b_off + 9 < rom_size) ? rom[b_off + 8] : 45;

    out->catch_poke  = calc_catch_pct(out->enemy.hp, out->enemy.max_hp, crate, status, 1.0f);
    out->catch_great = calc_catch_pct(out->enemy.hp, out->enemy.max_hp, crate, status, 1.5f);
    out->catch_ultra = calc_catch_pct(out->enemy.hp, out->enemy.max_hp, crate, status, 2.0f);

    if (lead && lead->valid) {
        for (int i = 0; i < 4; ++i) {
            uint16_t mid = lead->moves[i];
            if (mid == 0 || mid > 354) continue;
            out->moves[i].move_id = mid;
            decode_rom_str(rom, rom_size, BPRE_MOVE_NAMES_OFF + (size_t)mid * 13u, 13, out->moves[i].name, sizeof(out->moves[i].name));
            size_t m_off = BPRE_BATTLE_MOVES_OFF + (size_t)mid * 12u;
            if (m_off + 4 < rom_size) {
                out->moves[i].power = rom[m_off + 1];
                out->moves[i].type  = rom[m_off + 2];
                out->moves[i].is_special = (out->moves[i].type >= 10);
                uint8_t m1 = type_mult_x4(out->moves[i].type, et1);
                uint8_t m2 = (et2 != et1) ? type_mult_x4(out->moves[i].type, et2) : 4;
                out->moves[i].eff_x4 = (uint8_t)((m1 * m2) / 4u);
            }
        }
    }
}

void fr_read_radar(struct mCore* core, const uint8_t* rom, size_t rom_size, FrRadarInfo* out) {
    memset(out, 0, sizeof(*out));
    if (!core || !rom) return;
    uint32_t sb1 = core->busRead32(core, 0x03005008u);
    uint32_t sb2 = core->busRead32(core, 0x0300500Cu);
    if (sb1 < 0x02000000u || sb1 > 0x0203F000u) return;

    out->map_group = core->busRead8(core, sb1 + 0x04u);
    out->map_num   = core->busRead8(core, sb1 + 0x05u);

    static const int slot_counts[4] = {12, 5, 5, 10};
    for (size_t off = BPRE_WILD_HEADERS_OFF; off + 20 <= rom_size; off += 20) {
        if (rom[off] == 0xFF && rom[off + 1] == 0xFF) break;
        if (rom[off] == out->map_group && rom[off + 1] == out->map_num) {
            for (int k = 0; k < 4; ++k) {
                uint32_t info_ptr = *(const uint32_t*)(rom + off + 4 + k * 4);
                if ((info_ptr >> 24) != 0x08) continue;
                uint32_t info_off = info_ptr & 0xFFFFFFu;
                if (info_off + 8 > rom_size) continue;
                uint32_t mons_ptr = *(const uint32_t*)(rom + info_off + 4);
                if ((mons_ptr >> 24) != 0x08) continue;
                uint32_t mons_off = mons_ptr & 0xFFFFFFu;
                for (int s = 0; s < slot_counts[k]; ++s) {
                    size_t eoff = mons_off + (size_t)s * 4u;
                    if (eoff + 4 > rom_size) break;
                    uint16_t sp = (uint16_t)(rom[eoff + 2] | (rom[eoff + 3] << 8));
                    if (sp < 1 || sp > 411) continue;
                    bool dup = false;
                    for (int d = 0; d < out->count; ++d) {
                        if (out->mons[d].species == sp) { dup = true; break; }
                    }
                    if (!dup && out->count < 16) {
                        out->mons[out->count].species = sp;
                        decode_rom_str(rom, rom_size, BPRE_SPECIES_NAMES_OFF + (size_t)sp * 11u, 11,
                                       out->mons[out->count].name, sizeof(out->mons[out->count].name));
                        if (sb2 >= 0x02000000u && sb2 < 0x0203F000u) {
                            uint16_t dex_idx = (uint16_t)(sp - 1u);
                            uint8_t cbyte = core->busRead8(core, sb2 + 0x28u + (dex_idx >> 3));
                            out->mons[out->count].caught = (cbyte & (1u << (dex_idx & 7))) != 0;
                        }
                        out->count++;
                    }
                }
            }
            break;
        }
    }
}

const char* fr_nature_name(uint8_t n) { return (n < 25) ? g_natures[n] : "???"; }
const char* fr_type_name(uint8_t t)   { return (t < 18) ? g_types[t] : "???"; }
const char* fr_eff_label(uint8_t e) {
    switch (e) {
        case 0: return "0X";
        case 1: return "0.25X";
        case 2: return "0.5X";
        case 4: return "1X";
        case 8: return "2X";
        case 16: return "4X";
        default: return "1X";
    }
}
