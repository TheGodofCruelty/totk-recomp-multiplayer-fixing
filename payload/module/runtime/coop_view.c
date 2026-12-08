// Co-op line (TASK-152: moved out of vk_exec_draw.c and gfx_present.c as it was): the game's camera of the latest
// frame and where the presented picture went, for drawing at world positions over the picture (the other players' name
// tags in ui/menu.cpp, the name tags' depth test in vk_occl.c). vk_exec_draw.c prepare_draw calls coop_view_take and
// gfx_present.c present_image coop_view_shown (vk_line_hooks.h); coop_off.c stands in for them without co-op.
#include <math.h>
#include <string.h>

#include "host.h"
#include "nvn_api.h"
#include "platform/platform.h"
#include "vk.h"
#include "vk_exec.h"
#include "vk_exec_int.h"

// The draw side's own steps (vk_exec_int.h): upd_read of vk_exec_draw.c.
static int upd_read(const VkExec *ex, uint64_t a, void *out, size_t n) { return vk_exec_upd_read(ex, a, out, n); }
// The game's camera block of the latest frame (cam_take below, which lists its fields); 0 when no G-buffer pass ran in
// the last half second. Any thread.
int vk_camera_get(float block[84]);

// ---- the game's camera (vk_camera_get), for drawing at world positions over the picture (the friends' markers in
// ui/menu.cpp). The G-buffer pass is the first pass of a frame with a D32F depth the size of its first colour target, at
// least 640 wide, and three or more colour targets; its first draw has the 2368-byte camera block at vertex uniform 1:
// view (floats 0..11), view-projection (12..27, row-major), projection, inverse view (44..55: the position is 47, 51,
// 55), near and far (56, 57), aspect (62), vertical field of view in radians (70). Layout from MacNativeGames
// nvn_mtl.m mfx_take_camera and totk_mfx.m mfx_note_camera (MIT, Copyright (c) 2026 MacNativeGames contributors).
static PlatMutex cam_lock = PLAT_MUTEX_INIT;
static float cam_block[84];
static uint64_t cam_at_ms, cam_frame = UINT64_MAX;
static uint32_t cam_pass;

static void cam_take(VkExec *ex) {
    if (ex->pass_serial == cam_pass) return;   // the first draw of each pass only
    cam_pass = ex->pass_serial;
    uint64_t frame = __atomic_load_n(&gfx_counters.frames, __ATOMIC_RELAXED);
    if (frame == cam_frame) return;            // one camera a frame: the G-buffer pass comes first
    const VkExecTarget *d = &ex->depth, *c = &ex->color[0];
    if (!d->image || !c->image || (d->format != VK_FORMAT_D32_SFLOAT && d->format != VK_FORMAT_D32_SFLOAT_S8_UINT) ||
        c->width != d->width || c->height != d->height || c->width < 640)
        return;
    int nc = 0;
    for (uint32_t i = 0; i < ex->pass_ncolor && i < 8; i++) nc += ex->color[i].image != VK_NULL_HANDLE;
    const p_bind_buf *u = &ex->ubo[NVN_STAGE_VS][1];
    if (nc < 3 || !u->addr || u->size != 2368) return;
    float cam[84];
    VkMemSpan sp;
    if (!upd_read(ex, u->addr, cam, sizeof cam)) {   // the bytes this draw sees: pending inline updates, else memory
        if (!vk_mem_resolve(u->addr, sizeof cam, &sp)) return;
        memcpy(cam, (const void *)(uintptr_t)u->addr, sizeof cam);
    }
    if (!(cam[56] > 0 && cam[57] > cam[56] && cam[62] > 0 && cam[70] > 0)) return;   // near, far, aspect, field of view
    cam_frame = frame;
    vk_occl_arm(ex, cam);
    plat_mutex_lock(&cam_lock);
    memcpy(cam_block, cam, sizeof cam);
    cam_at_ms = plat_now_ms();
    plat_mutex_unlock(&cam_lock);
}

int vk_camera_get(float block[84]) {
    plat_mutex_lock(&cam_lock);
    int ok = cam_at_ms && plat_now_ms() - cam_at_ms < 500;   // no G-buffer pass lately: menus, loading screens
    if (ok) memcpy(block, cam_block, sizeof cam_block);
    plat_mutex_unlock(&cam_lock);
    return ok;
}

// vk_exec_draw.c prepare_draw (vk_line_hooks.h): a draw's pass has begun
void coop_view_take(VkExec *ex) { cam_take(ex); }

// Where the last presented picture went: the game image (w x h), the part of it shown (crop) and where that landed in
// the swapchain image (to, of sw x sh).
typedef struct { int w, h, crop[4], to[4], sw, sh; } ShownRect;
static PlatMutex g_shown_lock = PLAT_MUTEX_INIT;
static ShownRect g_shown_rect;

int gfx_world_to_screen(const float world[3], float out[2], float *dist) {
    float cam[84];
    if (!vk_camera_get(cam)) return 0;
    const float *vp = cam + 12, eye[3] = {cam[47], cam[51], cam[55]};
    float clip[4];
    for (int r = 0; r < 4; r++) clip[r] = vp[r * 4] * world[0] + vp[r * 4 + 1] * world[1] + vp[r * 4 + 2] * world[2] + vp[r * 4 + 3];
    if (clip[3] <= 0.01f) return 0;   // behind the camera
    plat_mutex_lock(&g_shown_lock);
    ShownRect s = g_shown_rect;
    plat_mutex_unlock(&g_shown_lock);
    if (s.w <= 0 || s.crop[2] <= 0 || s.sw <= 0) return 0;
    // the camera's picture covers the whole game image: x right, y up in clip space
    float gx = (clip[0] / clip[3] * 0.5f + 0.5f) * (float)s.w, gy = (0.5f - clip[1] / clip[3] * 0.5f) * (float)s.h;
    out[0] = ((float)s.to[0] + (gx - (float)s.crop[0]) / (float)s.crop[2] * (float)s.to[2]) / (float)s.sw;
    out[1] = ((float)s.to[1] + (gy - (float)s.crop[1]) / (float)s.crop[3] * (float)s.to[3]) / (float)s.sh;
    if (dist) *dist = sqrtf((world[0] - eye[0]) * (world[0] - eye[0]) + (world[1] - eye[1]) * (world[1] - eye[1]) +
                            (world[2] - eye[2]) * (world[2] - eye[2]));
    return 1;
}

int gfx_view(float view_proj[16], float eye[3], float map[4]) {
    float cam[84];
    if (!vk_camera_get(cam)) return 0;
    plat_mutex_lock(&g_shown_lock);
    ShownRect s = g_shown_rect;
    plat_mutex_unlock(&g_shown_lock);
    if (s.w <= 0 || s.crop[2] <= 0 || s.crop[3] <= 0 || s.sw <= 0 || s.sh <= 0) return 0;
    memcpy(view_proj, cam + 12, 16 * sizeof(float));
    eye[0] = cam[47], eye[1] = cam[51], eye[2] = cam[55];
    // gfx_world_to_screen's mapping, linear in NDC: x = map[0] + map[1] * ndc_x, y = map[2] + map[3] * ndc_y
    float kx = (float)s.w / (float)s.crop[2] * (float)s.to[2] / (float)s.sw;
    float ky = (float)s.h / (float)s.crop[3] * (float)s.to[3] / (float)s.sh;
    map[0] = ((float)s.to[0] + (0.5f * (float)s.w - (float)s.crop[0]) / (float)s.crop[2] * (float)s.to[2]) / (float)s.sw;
    map[1] = 0.5f * kx;
    map[2] = ((float)s.to[1] + (0.5f * (float)s.h - (float)s.crop[1]) / (float)s.crop[3] * (float)s.to[3]) / (float)s.sh;
    map[3] = -0.5f * ky;
    return 1;
}

int gfx_camera_ground_axes(float right[2], float fwd[2]) {
    float cam[84];
    if (!vk_camera_get(cam)) return 0;
    // the view's first row is the camera's right in the world, its third the camera's back: both laid on the ground
    float rl = hypotf(cam[0], cam[2]), fl = hypotf(cam[8], cam[10]);
    if (rl < 1e-4f || fl < 1e-4f) return 0;   // looking straight up or down
    right[0] = cam[0] / rl, right[1] = cam[2] / rl;
    fwd[0] = -cam[8] / fl, fwd[1] = -cam[10] / fl;
    return 1;
}

int gfx_hud_to_screen(float from_right, float from_bottom, float out[2], float *height) {
    plat_mutex_lock(&g_shown_lock);
    ShownRect s = g_shown_rect;
    plat_mutex_unlock(&g_shown_lock);
    if (s.w <= 0 || s.h <= 0 || s.crop[2] <= 0 || s.crop[3] <= 0 || s.sw <= 0 || s.sh <= 0) return 0;
    float gx = (float)s.w - from_right * (float)s.h, gy = (float)s.h - from_bottom * (float)s.h;
    out[0] = ((float)s.to[0] + (gx - (float)s.crop[0]) / (float)s.crop[2] * (float)s.to[2]) / (float)s.sw;
    out[1] = ((float)s.to[1] + (gy - (float)s.crop[1]) / (float)s.crop[3] * (float)s.to[3]) / (float)s.sh;
    if (height) *height = (float)s.h / (float)s.crop[3] * (float)s.to[3];
    return 1;
}

// gfx_present.c present_image (vk_line_hooks.h): the picture went to `to` of the sw x sh swapchain image
void coop_view_shown(int w, int h, int cx, int cy, int cw, int ch, const int to[4], int sw, int sh) {
    plat_mutex_lock(&g_shown_lock);   // for gfx_world_to_screen
    g_shown_rect = (ShownRect){w, h, {cx, cy, cw, ch}, {to[0], to[1], to[2], to[3]}, sw, sh};
    plat_mutex_unlock(&g_shown_lock);
}
