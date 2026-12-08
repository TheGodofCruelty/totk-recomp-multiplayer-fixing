// TASK-152: the co-op line's declarations, moved out of host.h: what only the co-op files call (the game-data reads of
// player_read.c, game_flags.c, game_gear.c; hit_hook.c's strikes; coop_pause.c's menus; shared progress; vk_occl.c's
// depth tests). What the core calls into co-op is in line_hooks.h.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "host.h"

// ---- co-op menus (coop_pause.c): with TOTK_COOP set, menus don't pause the world
int coop_pause_wanted(void);                               // TOTK_COOP set and TOTK_COOP_MENU_PAUSE not 1
int coop_pause_build(const void *in, size_t n, const void *zsdic, size_t zsdic_n, void **out, size_t *out_n);
                                                           // Pack/Bootup.Nin_NX_NVN.pack.zs with the menu pause cells
                                                           // cleared, malloc'd; 0 = not wanted or cannot (logged)
void coop_pause_set_served(void);                          // romfs.c serves that pack
int coop_pause_served(void);                               // 1 once it does
void coop_pause_player_hold(Cpu *c);                     // main+0xf24028: Link keeps his held buttons while a menu pauses his controller (TASK-126)
void coop_pause_can_throw_material(Cpu *c);             // main+0x1d025e0's 3 calls: not while a menu pauses Link's controller (TASK-146)
void coop_pause_throwbox_tidy(Cpu *c);                  // main+0x4c8d2c: Link's ThrowBox tidy request, not while a menu pauses his controller (TASK-146)
void coop_pause_strip_signals(Cpu *c);                   // main+0x446040: the strip's signals reach Link after the menu pause (TASK-146)
int coop_strip_wanted(void);                              // TASK-126: a session, TOTK_COOP_STRIP_LIVE not 0
int coop_strip_build(const char *rel, const void *in, size_t n, void **out, size_t *out_n);   // the strips' sequence with the scene layer kept
void coop_strip_set_served(void);                          // romfs.c serves them
void coop_menu_set_served(void);                           // TASK-145: romfs.c serves the full-screen menus' sequences
void coop_strip_frame(void);                               // each frame: ShortCutBG_00 open -> its capture refreshed
int game_player_pos(float xyz[3]);                         // the player's position (x east, y up, z south, metres) while
                                                           // a world is loaded, 1 when read; guest reads that cannot
                                                           // fault, any thread (frame_rate.c player_pos)
int game_player_pose(float xyz[3], float *yaw);            // the same with the way Link faces (radians from +z towards +x;
                                                           // NAN when unreadable)
uint64_t game_player_actor(void);                          // the Player actor's guest address, 0 when none (anim_probe.c)
int game_player_anim(char *out, size_t cap, float *frame);   // the animation Link plays and its frame (1.4.3), 1 when read
int game_player_anim_layers(char out[][64], int max);       // frame_rate.c: every layer's animation (1.4.3)
int game_player_gear_state(int st[3], float *charge, int *nocked);
int game_player_zonai(int zon[2]);   // player_read.c (PROP-010): Zonai device fused to weapon / shield switched on
int game_player_skeleton(uint8_t out[127][0x60]);
// TASK-179 (player_read.c): Link's pose taken where the game finishes it (the world-calc hooks), for the send thread.
void game_player_pose_note(void);                   // the game thread, each tick
void game_player_pose_capture(uint64_t model);      // the world-calc hooks (job threads), every model
int game_player_pose_snapshot(uint8_t out[127][0x60]);   // the send thread: 127, or 0 when none is recent
uint32_t game_player_pose_captures(void);   // player_read.c (PROP-010): Link's skeleton locals in Link_RaulSkin's bone order
extern const char *const kLinkBones[127];
int game_skeleton_map(uint64_t skel, int16_t map[127]);   // player_read.c: Link's bones in a skeleton, by name
// The game's bool flags while it runs (game_flags.c, 1.4.3): a flag by its hash (-1 unknown, else 0 or 1); the changes
// after *cursor (hash, entry number, old and new value byte; all zero: a reload, a burst of changes left out), the
// cursor moved on; the actor whose "IsGet.<actor>" flag a hash is (an item got for the first time), NULL none. The
// watcher starts with game_flags_start; TOTK_FLAG_LOG also logs every change to <profile>/flag-log.tsv.
typedef struct { uint32_t hash, entry; uint8_t old, now; } GameFlagChange;
int game_flag_get(uint32_t hash);
int game_flags_since(uint64_t *cursor, GameFlagChange *out, int max);
const char *game_flag_item(uint32_t hash);
uint32_t game_flag_hash(const char *name);                  // a flag's or an enum value's name hashed as the game does
int game_enum_get(uint32_t hash, uint32_t *value);
int game_int_array_get(uint32_t hash, int i, int32_t *value);   // element i of an int array flag
int game_str_array_get(uint32_t hash, int i, char out[64]);       // element i of a String64 array flag
int game_flag_set(uint32_t hash, int value);
int game_int_get(uint32_t hash, int32_t *value);           // an int flag (PlayerStatus.Life: quarter hearts), 1 when read
int game_float_get(uint32_t hash, float *value);           // TASK-173: a float flag (PlayerStatus.MaxStamina), 1 when read
int game_int_set(uint32_t hash, int32_t value);            // written (TOTK_INT_SET tests it), 1 when done               // a bool flag written (TOTK_FLAG_SET tests it), 1 when done         // an enum flag's value (the hash of its name), 1 when read
void game_flags_start(void);
// Link's life in quarter hearts (1.4.3; max from PlayerStatus.MaxLife), 1 when read; and written (1 when done).
int game_player_life(int *quarters, int *max_quarters);
int game_player_life_set(int quarters);
int game_player_life_force(int quarters);   // TASK-140: the same word without the mirror check (Link's death only)
int game_player_life_loose(int *quarters);  // TASK-140: read it that way
int game_int_array_set(uint32_t hash, int i, int32_t value);   // research writes (TOTK_COOP_GIVE_FAIRY)
int game_str_array_set(uint32_t hash, int i, const char *text);
int game_vec3_set(uint32_t hash, const float v[3]);       // a Vector3f flag's value (co-op respawn)
int game_enum_set(uint32_t hash, uint32_t value);          // an enum flag's value (the hash of the value's name)
int game_str64_get(uint32_t hash, char out[64]);           // a String64 flag (Sequence_CurrentBanc)
int game_str64_set(uint32_t hash, const char *text);
int game_vec3_get(uint32_t hash, float out[3]);           // a Vector3f flag (PlayerStatus.SavePos); 0 not found
typedef struct { int type, intensity, knock; float impulse, speed; } HitKind;   // hit_hook.c: how hard a strike lands (intensity 0 = the duel's)
int hit_hook_strike_as(const float from[3], int quarters, const HitKind *kind);
// TASK-134: a hit record another player's game made on this player's figure (its arrow), taken by Link through the game's damage
// step with the record's own damage fields (record offsets: coop/re/task134-hits/report.md)
typedef struct { float from[3], vel[3], factor, impulse; int type, intensity, knock, power; uint64_t attr; uint32_t elem; } HitRec;
int hit_hook_record(const HitRec *h);
int hit_hook_strike(const float from[3], int quarters);    // a strike on Link from there through the game's damage step
void coop_duel_tick(int my_id);                            // coop_duel.c: other players' strikes on this Link (TOTK_COOP_DUEL=1)
uint64_t game_flag_value_at(uint32_t hash, char type);   // game_flags.c: a flag value's address (coop_progress.c)
int game_flag_tables(uint64_t base[3], uint64_t size[3]);
int game_array_elems(uint32_t hash, uint64_t *live, uint64_t *saved, uint32_t *count, int *size);   // game_flags.c   // game_flags.c: the bool/enum/int tables' entries
int game_flag_write_at(uint64_t at, char type, int32_t v);   // game_flags.c: that value and its saved copy
uint64_t game_flag_copy_at(uint32_t hash, char type);    // game_flags.c: type 'A' (an int array's element 0): its saved copy's (TASK-172)
void coop_progress_start(int role);                        // coop_progress.c: shared progress, live (TOTK_COOP_PROGRESS=1)
void coop_progress_connected(void);
void coop_progress_ref(int is_ref);                        // TASK-119: this joined game is the world reference (it settles pin slots, as the host)
size_t coop_progress_lines(char *out, size_t cap);
void coop_progress_line(const char *line);
void coop_rewards_world(uint32_t id);   // TASK-128: a server's world id (coop_rewards.c)
void coop_progress_copy_defeated(const char *kind);        // guest: a copy of the host's enemy died (its counters: the host's)
void coop_progress_tick(Cpu *c);                          // coop_progress.c: rewards, on the game's thread
void game_flags_test_sets(void);                         // research: TOTK_FLAG_SET / TOTK_INT_SET / TOTK_ENUM_SET
void game_flags_probe(const char *names);                 // research: log the entries of those flags (TOTK_ARRAY_PROBE)
uint64_t game_player_life_addr(void);                     // where that life word is, 0 not found
int game_resident_actors(char out[][48], int max);         // names of the resident actors (anim_probe.c)
int game_player_equip(char out[5][64]);                    // game_gear.c (PROP-010): weapon, shield, bow, their fused objects, by actor name
int game_player_armor(char out[3][48]);                   // what Link wears now: head, upper, lower (1.4.3)
int game_player_quat(float q[4]);                         // Link's whole rotation, a unit quaternion (x, y, z, w)
int gfx_occlusion(const float (*pts)[3], int n, float *visible);   // the overlay's world points for the next depth
                                                           // test; visible gets the last results by index: 1 seen, 0
                                                           // behind the scene, -1 unknown (vk_occl.c)
void gfx_depth_want(const float ndc_rect[4]);             // a rectangle of the scene depth to copy next frame (NDC
                                                           // x0, y0, x1, y1, y up) for gfx_depth_at (vk_occl.c)
int gfx_depth_begin(void);                                 // holds the last copied rectangle (1 when one is fresh);
float gfx_depth_at(float ndc_x, float ndc_y);              // the scene's distance along the view axis there, -1 outside;
void gfx_depth_end(void);                                  // always pair gfx_depth_begin with gfx_depth_end
