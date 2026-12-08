// The game draws a chosen story character as the player (PROP-007 / TASK-064; char_model.c).
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "platform/platform.h"

typedef struct Cpu Cpu;
typedef struct Restbl Restbl;

// romfs.c, once at start: reads <profile>/characters (tools/char_model.py) and takes the setting's character for the
// session. 1 when character files are there.
int char_model_init(void);
// 1 when character models are installed (char_model_init found them).
int char_model_on(void);
// romfs.c romfs_open: the game opens RomFS file `rel`. When it is Link's model and this session draws a character,
// *f is her file opened and *size its size: 1. Else 0 (the RomFS's own file is served).
int char_model_open(const char *rel, PlatFile **f, uint64_t *size);
// romfs.c overlay_init, before restbl_overlay: Player.pack with the retargeting AnimationParam (tools/char_model.py),
// built over the pack the game would read (in, n: compressed, with the zstd dictionaries zsdic). 1 with *out (malloc'd)
// and *out_n; the original's and the new member's sizes are kept for char_model_restbl.
int char_model_player_pack(const void *in, size_t n, const void *zsdic, size_t zsdic_n, void **out, size_t *out_n);
// romfs.c restbl_overlay: Link's model entry raised for this session's character (her own model's entry grown),
// Player.pack's and its AnimationParam member's for their growth. The number of entries raised.
int char_model_restbl(Restbl *out, const Restbl *base);
// The character this session draws as the player ("" Link): the setting at start.
const char *char_model_drawn(void);
// Link's skinning palette from the drawn character's (tools/char_model.py <id>.palm): Link's entry k = her entry e[k]
// times the 3x4 c[k]. NULL while Link is drawn. For player_read.c game_player_body (co-op: the others' figure of this
// player is posed by Link's palette).
enum { CHAR_PALM_MAX = 128 };
typedef struct { int link_n, her_n; int32_t e[CHAR_PALM_MAX]; float c[CHAR_PALM_MAX][12]; } CharPalm;
const CharPalm *char_model_palm(void);
// nvn_api_obj.c, once a frame on the presenting guest thread: hides Link's clothing on a character and says once
// when the setting changed (it applies at the next start).
void char_model_tick(Cpu *c);
