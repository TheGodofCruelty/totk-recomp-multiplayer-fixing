// TASK-152: the hooks upstream's files call into the mod lines (VR, co-op, Saito QoL), and the accessors the core
// exports for the lines' moved code. Every hook has a stand-in for a build without its line, in that line's off file
// (runtime/vr_off.c with RT_NO_VR, runtime/coop_off.c with RT_NO_COOP, runtime/qol_off.c with RT_NO_QOL; sections
// "TASK-152 runtime hooks"), which answers what the moved code did with the line off. The core keeps only the call;
// "off" below is what the stand-in answers. C and C++ (ui/menu.cpp, ui/coop_menu.cpp).
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "platform/platform.h"
#include "restbl.h"
#include "ui_text.h"

#ifdef __cplusplus
extern "C" {
#endif

struct SDL_Gamepad;

// ---- VR line (vk_xr.c, vr_*.c)
int vk_xr_world(void);                       // vk_xr.c: VR is on (TOTK_VR / --vr and OpenXR started). Off: 0
void vk_xr_shutdown(void);                   // vk_xr.c: end the OpenXR session before the process ends (cheats.c's
                                             // rebuild exit). Off: nothing
void vr_main_args(int *argc, char **argv);   // vr_cfg.c, main.c before mem_init: takes --vr out of argv and sets TOTK_VR.
                                             // Off: the same (--vr is still taken out; vr_cfg_defaults turns it off)
void vr_cfg_defaults(void);                  // vr_cfg.c, cfg_init after load_ini: VR's display settings. Off: TOTK_VR,
                                             // when asked for, set back to 0 with the log line OpenXR's failure gives
int vr_shape_size(double r, unsigned out[2]);   // vr_cfg.c, cfg_shape_size: the UI folder of a headset's shape (aspect
                                             // r) in out, 1; 0 none (the flat rules go on). Off: 0
int vr_probe_cfg(void);                      // vr_cfg.c, --probe-cfg: VR's shape checks, the number failed. Off: 0
int vr_pad_skip(const char *name);           // vr_input.c, input.c scan_pads: 1 leaves the gamepad of that name (the
                                             // Steam Frame's SDL mirror) unopened. Off: 0
int vr_pad_merge(uint8_t pd[], int have, struct SDL_Gamepad *pad, int32_t xa[6]);
                                             // vr_input.c, input.c pad_read (under input.c's lock): the VR controllers
                                             // OR'd into pd (PAD_COUNT entries) when fresh, their axes in xa; have: the SDL
                                             // pad was read (pad, its stick axes count as activity). 1 when the VR
                                             // controllers were read. Off: 0, pd and xa untouched
void vr_pad_sticks(const int32_t xa[6], int32_t sl[2], int32_t sr[2]);
                                             // vr_input.c, after vr_pad_merge returned 1: each VR stick replaces the pad's
                                             // when pushed further. Off: nothing (never called)
int vr_pad_rumble(uint16_t low, uint16_t high, uint32_t ms, int pad_ok);
                                             // vr_input.c, input.c rumble_write (under the lock): rumble on the VR
                                             // controllers when they were used last or the pad cannot (pad_ok 0); 1 when
                                             // they were used last (the pad gets none). Off: 0
int vr_motion_feed(int have);                // vr_input.c, input.c motion thread: the right VR controller's motion fed
                                             // in place of the pad's (have: the pad's sensors were read), 1 when fed.
                                             // Off: 0
void vr_fov_step(void);                      // vk_xr.c: the foveation combo (L3 + Minus, input.c) steps off / fixed / eye. Off: nothing
void vr_menu_rows(void);                     // vr_menu.c, ui/menu.cpp tab_vr: the VR tab's rows. Off: nothing (the tab
                                             // never shows: vk_xr_world 0)
const char *vr_ui_text(const char *lang, UiTextId id);   // vr_text.c, ui_text.c: the VR texts in a catalog language
                                             // (ui_text.c's codes), NULL none. Off: NULL

// ---- co-op line (coop*.c, char_model.c, hit_hook.c, ...)
void hit_hook_init(void);                    // hit_hook.c, boot.c before hostfn_seal, after rt_patches_init (duels). Off:
                                             // nothing
int coop_quicksave_want(int want);           // coop_quicksave.c, quicksave_on: want (the quick save setting) as co-op
                                             // allows it, 0 in co-op. Off: want
int coop_char_overlay(void);                 // coop_romfs.c, romfs.c overlay_init before layout_overlay: Player.pack for
                                             // the character models served; char_model_init's answer (1: models, the
                                             // resource table raises Link's model's entry). Off: 0
void coop_romfs_overlay(void);               // coop_romfs.c, romfs.c overlay_init after camera_overlay: the Bootup pack
                                             // and the menus' sequences of a co-op session. Off: nothing
int char_model_restbl(Restbl *out, const Restbl *base);   // char_model.c, romfs.c restbl_overlay (with models): the
                                             // character entries raised, how many. Off: 0
int char_model_open(const char *rel, PlatFile **f, uint64_t *size);   // char_model.c, romfs.c romfs_open: 1 when rel is
                                             // served as this session's character (*f open, *size). Off: 0
void coop_menu_rows(void);                   // ui/coop_menu.cpp, ui/menu.cpp tab_gamemods: the character row. Off: nothing
int coop_menu_overlay_begin(void);           // ui/coop_menu.cpp, menu_overlay_frame each frame: reads the name tags and
                                             // the respawn fade; 1 when there is one to draw. Off: 0
void coop_menu_overlay_draw(uint32_t width, uint32_t height, float scale, const char **shot);
                                             // ui/coop_menu.cpp, menu_overlay_frame (ImGui frame open): draws them; *shot
                                             // set by TOTK_COOP_SHOT. Off: nothing
const char *coop_ui_text(const char *lang, UiTextId id);   // coop_text.c, ui_text.c: as vr_ui_text. Off: NULL

// ---- gyro line (gyro.c; Saito's solo build): the mouse as the controller's gyro, a Steam Frame controller's motion over the LAN
int gyro_mouse_motion(float xrel, float yrel);   // gyro.c, input_sdl.c mouse motion: 1 = taken as gyro (no camera, no
                                                 // pointer). Off: 0
void gyro_drain(void);                       // gyro.c, input.c motion thread: mouse counts dropped (VR motion won). Off: nothing
int gyro_motion_feed(void);                  // gyro.c, input.c motion thread: 1 = a frame-gyro or mouse-gyro sample went to
                                             // the fusion (or is held back with motion off). Off: 0

// ---- Saito QoL line (qol*.c)
void qol_menu_rows(void);                    // qol_menu.c, ui/menu.cpp tab_gamemods: the QoL drop rows. Off: nothing
const char *qol_ui_text(const char *lang, UiTextId id);   // qol_text.c, ui_text.c: as vr_ui_text. Off: NULL

// ---- accessors the core exports for the lines' moved code
float input_stick_dead(int s);               // input.c: the dead zone of stick 0 (left) or 1 (right), live (under its lock)
uint64_t mouse_player_actor(void);           // mouse_direct.c: the Player actor's process object, every pointer checked,
                                             // 0 not found (game thread)
int mouse_game_object(uint64_t p, uint64_t n);   // mouse_direct.c: p readable for n bytes, its vtable in main's image
void *romfs_read_served(const char *rel, void **base, size_t *n, const char *keeps);   // romfs.c read_served: rel's
                                             // bytes as served (malloc'd, *n), *base the overlay it came from (NULL the
                                             // original); NULL missing or unreadable (logged with keeps)
int romfs_serve_generated(const char *rel, void *base, void *out, size_t out_n, const char *sub, const char *what,
                          const char *keeps);   // romfs.c serve_generated: out (malloc'd, freed) served in place of
                                             // rel and of base, from <profile>/<sub>; 1 when served
int menu_opt_toggle(const char *key, UiTextId label, UiTextId desc);   // ui/menu.cpp: opt_toggle / opt_slider
int menu_opt_slider(const char *key, UiTextId label, float lo, float hi, UiTextId desc, float step, const char *fmt);
                                             // (ui/option_rows.h) for rows written in C; 1 when changed this frame

#ifdef __cplusplus
}
#endif
