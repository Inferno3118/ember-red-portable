#ifndef FIRERED_COMPANION_H
#define FIRERED_COMPANION_H

#include <mgba/core/core.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FrPartyMon {
    bool     valid;
    uint16_t species;
    char     name[16];
    char     ability_name[16];
    uint8_t  level;
    uint16_t hp;
    uint16_t max_hp;
    uint16_t held_item;
    char     held_name[16];
    uint8_t  nature;
    uint8_t  ivs[6]; /* HP, Atk, Def, Spd, SpA, SpD */
    uint8_t  evs[6];
    uint8_t  hp_type;
    uint8_t  hp_power;
    uint16_t moves[4];
    char     tm_hm_moves[64];
} FrPartyMon;

typedef struct FrMoveEval {
    uint16_t move_id;
    char     name[16];
    uint8_t  type;
    uint8_t  power;
    bool     is_special; /* pre-Gen4 type-based split */
    uint8_t  eff_x4;     /* 0=0x, 1=0.25x, 2=0.5x, 4=1x, 8=2x, 16=4x */
} FrMoveEval;

typedef struct FrBattleInfo {
    bool       active;
    FrPartyMon enemy;
    int        catch_poke;  /* 0..100 % */
    int        catch_great; /* 0..100 % */
    int        catch_ultra; /* 0..100 % */
    FrMoveEval moves[4];
} FrBattleInfo;

typedef struct FrRadarMon {
    uint16_t species;
    char     name[16];
    bool     caught;
} FrRadarMon;

typedef struct FrRadarInfo {
    uint8_t    map_group;
    uint8_t    map_num;
    FrRadarMon mons[16];
    int        count;
} FrRadarInfo;

int  fr_read_party(struct mCore* core, const uint8_t* rom, size_t rom_size, FrPartyMon out[6]);
void fr_read_battle(struct mCore* core, const uint8_t* rom, size_t rom_size, const FrPartyMon* lead, FrBattleInfo* out);
void fr_read_radar(struct mCore* core, const uint8_t* rom, size_t rom_size, FrRadarInfo* out);

const char* fr_nature_name(uint8_t nature);
const char* fr_type_name(uint8_t type);
const char* fr_eff_label(uint8_t eff_x4);

#ifdef __cplusplus
}
#endif

#endif /* FIRERED_COMPANION_H */
