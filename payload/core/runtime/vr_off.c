// A build without the VR line (TASK-152: a build list without vr, e.g. the multiplayer add-on's setup without the VR add-on;
// tools/build_game.py, seeing no vr_camera.c, compiles with RT_NO_VR). Each function the rest of the runtime
// calls answers as vk_xr.c / vr_camera.c do with VR off (TOTK_VR unset, or OpenXR not started): nothing to add, no
// headset, no stereo pairs, the game's own step. cfg.c vr_defaults sees vk_xr_probe() == 0 and keeps TOTK_VR at 0; the
// menu's VR tab stays hidden (vk_xr_world() == 0). In a tree with VR this file compiles to nothing.
#ifdef RT_NO_VR
#include <stddef.h>
#include <stdint.h>

#include "input.h"
#include "vk.h"

// vk_xr.c
int vk_xr_wanted(void) { return 0; }
int vk_xr_world(void) { return 0; }
int vk_xr_probe(void) { return 0; }
int vk_xr_active(void) { return 0; }
int vk_xr_output_size(unsigned out[2], unsigned win[2]) { (void)out, (void)win; return 0; }
void vk_xr_instance_exts(const char **ext, uint32_t *n, uint32_t cap) { (void)ext, (void)n, (void)cap; }
VkPhysicalDevice vk_xr_physical(VkInstance instance) { (void)instance; return VK_NULL_HANDLE; }
void vk_xr_device_exts(const char **ext, uint32_t *n, uint32_t cap) { (void)ext, (void)n, (void)cap; }
void vk_xr_start(void) {}
void vk_xr_shutdown(void) {}
int vk_xr_eye_view(int eye, float pos[3], float rot[9], float *dx) { (void)eye, (void)pos, (void)rot, (void)dx; return 0; }
void vk_xr_note_game(int eye, float yaw, const float cam[3], float scale) { (void)eye, (void)yaw, (void)cam, (void)scale; }
void vk_xr_capture(VkCommandBuffer cb, VkImage src, VkFormat fmt, const int crop[4]) { (void)cb, (void)src, (void)fmt, (void)crop; }
int vk_xr_replay_stereo(void) { return 0; }
void vk_xr_hud_drawn(VkImage hud, uint32_t w, uint32_t h) { (void)hud, (void)w, (void)h; }
void vk_xr_reticle_drawn(VkImage img, uint32_t w, uint32_t h) { (void)img, (void)w, (void)h; }
void vk_xr_worldhud_drawn(VkImage img, uint32_t w, uint32_t h) { (void)img, (void)w, (void)h; }
void vk_xr_strip_drawn(void) {}
void vk_xr_menu_layout(void) {}
int vk_xr_frame_clock(uint64_t *wake, uint64_t *period, int *every) { (void)wake, (void)period, (void)every; return 0; }
int vk_xr_pair_rate(void) { return 0; }
void vk_xr_pair_scene(VkCommandBuffer cb, VkImage img, uint32_t w, uint32_t h, VkFormat fmt, int eye) {
    (void)cb, (void)img, (void)w, (void)h, (void)fmt, (void)eye;
}
int vk_xr_serial_eye(unsigned serial) { (void)serial; return 0; }
void vk_xr_replay_label(unsigned serial, float yaw, const float cam[3]) { (void)serial, (void)yaw, (void)cam; }
int vk_xr_fsr_wanted(void) { return 0; }
void vk_xr_game_box(int eye, float b[4]) { (void)eye, b[0] = b[1] = b[2] = b[3] = 0; }
void vk_xr_set_reticle_dist(float d) { (void)d; }
int vk_xr_pad(uint8_t pd[], int32_t ax[6]) { (void)pd, (void)ax; return 0; }
int vk_xr_motion(double acc[3], double gyro[3]) { (void)acc, (void)gyro; return 0; }
void vk_xr_rumble(uint16_t low, uint16_t high, uint32_t ms) { (void)low, (void)high, (void)ms; }

// vr_camera.c
int vr_pairs(void) { return 0; }
int vr_camera_replay(void) { return 0; }
double vr_pair_frame_step(double step, double min) { (void)min; return step; }
void vr_pair_presented(void) {}
unsigned vr_head_for(const float G[12], float H[12], int pose) { (void)G, (void)H, (void)pose; return 0; }
void vr_game_yaw_cam(const float G[12], float *yaw, float cam[3]) { (void)G, (void)yaw, (void)cam; }
void vr_vo_set_scope(uint64_t serial) { (void)serial; }
float vr_far_plane(void) { return 25000; }   // vr_camera.c's start value (the main view's far plane)
int vr_orbit_target(float t[3]) { (void)t; return 0; }
int vr_aim_ray(float o[3], float f[3]) { (void)o, (void)f; return 0; }

// TASK-152 renderer hooks (vk_line_hooks.h): the replay, draw side, aim tracker, markers and pacing of the VR line
// (vk_xr_exec.c, vk_xr_draw.c, vk_xr_contact.c, vr_marks.c, vr_pace.c) with VR off: no frame scopes, no HUD replay, no
// dry draws, nothing left out, the game's own pacing. (The per-op walk hooks are inline in vk_line_hooks.h with RT_NO_VR.)
#include "vk_exec.h"
int vk_exec_hud_replay(void) { return 0; }
int vk_exec_hud_shift(const VkExec *ex, float *dx, float *dy) { (void)ex, (void)dx, (void)dy; return 0; }
const VkTexImage *vk_exec_walk2_clear_target(const VkTexImage *img) { return img; }
int vk_xr_dry_skip(void) { return 0; }
int vk_xr_skip_draw(VkExec *ex, const GfxShader *vs, const GfxShader *fs) { (void)ex, (void)vs, (void)fs; return 0; }
void vk_xr_bind_blend(blend_st *bs) { (void)bs; }
void vk_xr_bind_chmask(chmask_st *m) { (void)m; }
void vk_xr_contact_pass(VkExec *ex) { (void)ex; }
void vr_marks_put(cmd_t *o) { (void)o; }
int vr_step_cap(uint64_t *ns) { (void)ns; return 0; }
int vr_present_slot(uint64_t *pace, uint64_t now, uint64_t period, uint64_t *slot) { (void)pace, (void)now, (void)period, (void)slot; return 0; }
float vr_pair_cloth_step(double step, double vs, double min) { (void)vs, (void)min; return (float)step; }
#endif

// TASK-152 runtime hooks (line_hooks.h): the VR code moved out of upstream's files, answered as it ran with VR off
#ifdef RT_NO_VR
#include <stdlib.h>
#include <string.h>

#include "cfg.h"
#include "host.h"
#include "line_hooks.h"
#include "platform/platform.h"

// main.c: --vr still leaves argv and asks for VR (as before the move), which vr_cfg_defaults turns off again
void vr_main_args(int *argc, char **argv) {
    for (int i = 1; i < *argc; i++)
        if (!strcmp(argv[i], "--vr")) {
            memmove(&argv[i], &argv[i + 1], (size_t)(*argc - i) * sizeof *argv);   // with the NULL after the last
            (*argc)--, i--;
            if (!getenv("TOTK_VR")) plat_setenv("TOTK_VR", "1");
        }
}
// cfg.c: OpenXR cannot start without the VR line, so VR asked for is turned off with vr_defaults' log line
void vr_cfg_defaults(void) {
    if (!cfg_bool("TOTK_VR")) return;
    plat_setenv("TOTK_VR", "0");
    rt_log("vr: VR was asked for but OpenXR could not start (see the vr: lines above); playing without VR");
}
int vr_shape_size(double r, unsigned out[2]) { (void)r, (void)out; return 0; }
int vr_probe_cfg(void) { return 0; }
// input.c: no VR controllers
int vr_pad_skip(const char *name) { (void)name; return 0; }
int vr_pad_merge(uint8_t pd[], int have, struct SDL_Gamepad *pad, int32_t xa[6]) { (void)pd, (void)have, (void)pad, (void)xa; return 0; }
void vr_pad_sticks(const int32_t xa[6], int32_t sl[2], int32_t sr[2]) { (void)xa, (void)sl, (void)sr; }
int vr_pad_rumble(uint16_t low, uint16_t high, uint32_t ms, int pad_ok) { (void)low, (void)high, (void)ms, (void)pad_ok; return 0; }
int vr_motion_feed(int have) { (void)have; return 0; }
// ui/menu.cpp, ui_text.c: no VR rows (the VR tab stays hidden), no VR texts
void vr_fov_step(void) {}
void vr_menu_rows(void) {}
const char *vr_ui_text(const char *lang, UiTextId id) { (void)lang, (void)id; return NULL; }
int vk_xr_own_queue_wanted(void) { return 0; }
#endif
