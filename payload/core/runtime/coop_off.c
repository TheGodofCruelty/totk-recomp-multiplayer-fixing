// Stand-ins for the co-op module's functions in a runtime built without it (TASK-151: the add-on installs VR, co-op, or
// both over the player's TotK Recomp; tools/build_game.py compiles with RT_NO_COOP when runtime/coop.c is absent, as
// vr_off.c does for VR with RT_NO_VR). The core's calls into co-op stay where they are and get "no co-op" answers here:
// no session, no character, no other players, nothing overlaid. The list is every name the core and the install-side
// sources take from the module's files (coop*.c, char_model.c, hit_hook.c, vk_occl.c, game_*.c, player_read.c), found
// by building the core without them (TASK-151 worker notes). The module's headers stay in the core: core files include them.
#ifdef RT_NO_COOP
#include <stddef.h>
#include <stdint.h>
#include "host.h"
#include "char_model.h"
#include "coop_player.h"
#include "vk_exec.h"

// char_model.c: the game draws Link (no character files, no packs)
int char_model_init(void) { return 0; }
int char_model_open(const char *rel, PlatFile **f, uint64_t *size) { (void)rel, (void)f, (void)size; return 0; }
int char_model_player_pack(const void *in, size_t n, const void *zsdic, size_t zsdic_n, void **out, size_t *out_n) {
    (void)in, (void)n, (void)zsdic, (void)zsdic_n, (void)out, (void)out_n;
    return 0;
}
int char_model_restbl(Restbl *out, const Restbl *base) { (void)out, (void)base; return 0; }
void char_model_tick(Cpu *c) { (void)c; }

// coop.c / coop_pause.c: no session, so menus pause and the picture stops as in the game; nothing overlaid
void coop_tick(Cpu *c) { (void)c; }
float coop_fade(void) { return 0; }
int coop_player_tags(CoopTag *out, int max) { (void)out, (void)max; return 0; }
int coop_pause_wanted(void) { return 0; }
int coop_pause_build(const void *in, size_t n, const void *zsdic, size_t zsdic_n, void **out, size_t *out_n) {
    (void)in, (void)n, (void)zsdic, (void)zsdic_n, (void)out, (void)out_n;
    return 0;
}
void coop_pause_set_served(void) {}
int coop_strip_wanted(void) { return 0; }
int coop_strip_build(const char *rel, const void *in, size_t n, void **out, size_t *out_n) {
    (void)rel, (void)in, (void)n, (void)out, (void)out_n;
    return 0;
}
void coop_strip_set_served(void) {}
void coop_menu_set_served(void) {}

// hit_hook.c: no duels
void hit_hook_init(void) {}

// vk_occl.c: no friends' name tags to test against the scene's depth; every point counts as visible
int gfx_occlusion(const float (*pts)[3], int n, float *visible) {
    (void)pts;
    for (int i = 0; i < n; i++) visible[i] = 1;
    return 0;
}
void vk_occl_arm(const VkExec *ex, const float cam[84]) { (void)ex, (void)cam; }
void vk_occl_before_pass(VkExec *ex) { (void)ex; }

// TASK-152 renderer hooks (vk_line_hooks.h, host.h): co-op's camera and screen mapping (coop_view.c) and heap room
// (coop_heap.c) without co-op: no camera kept, nothing on the window, no room for other players.
void coop_view_take(VkExec *ex) { (void)ex; }
void coop_view_shown(int w, int h, int cx, int cy, int cw, int ch, const int to[4], int sw, int sh) {
    (void)w, (void)h, (void)cx, (void)cy, (void)cw, (void)ch, (void)to, (void)sw, (void)sh;
}
int gfx_world_to_screen(const float world[3], float out[2], float *dist) { (void)world, (void)out, (void)dist; return 0; }
int gfx_view(float view_proj[16], float eye[3], float map[4]) { (void)view_proj, (void)eye, (void)map; return 0; }
int gfx_camera_ground_axes(float right[2], float fwd[2]) { (void)right, (void)fwd; return 0; }
int gfx_hud_to_screen(float from_right, float from_bottom, float out[2], float *height) {
    (void)from_right, (void)from_bottom, (void)out, (void)height;
    return 0;
}
uint64_t coop_tex_heap_kib(uint64_t own_kib, uint64_t shipped_kib) { (void)own_kib, (void)shipped_kib; return 0; }
uint64_t coop_actor_heap_kib(uint64_t shipped_kib) { (void)shipped_kib; return 0; }
uint64_t res_coop_pool_extra_bytes(void) { return 0; }
#endif

// TASK-152 runtime hooks (line_hooks.h): the co-op code moved out of upstream's files, answered as it ran without co-op
#ifdef RT_NO_COOP
#include "line_hooks.h"

int coop_quicksave_want(int want) { return want; }   // quicksave.c: no co-op session refuses quick save
int coop_char_overlay(void) { return 0; }            // romfs.c: no character models (char_model_init 0)
void coop_romfs_overlay(void) {}                     // romfs.c: menus pause and the picture stops as in the game
void coop_menu_rows(void) {}                         // ui/menu.cpp: no character row
int coop_menu_overlay_begin(void) { return 0; }      // no name tags, no respawn fade
void coop_menu_overlay_draw(uint32_t width, uint32_t height, float scale, const char **shot) {
    (void)width, (void)height, (void)scale, (void)shot;
}
const char *coop_ui_text(const char *lang, UiTextId id) { (void)lang, (void)id; return NULL; }   // ui_text.c
#endif
