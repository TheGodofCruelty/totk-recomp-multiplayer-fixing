// TASK-152: the calls the core makes into the optional lines (VR, co-op, Saito QoL) from the renderer and frame code
// (vk_*.c, gfx_present.c, nvn_api_*.c, resolution.c, frame_rate.c). Each line implements its hooks in its own files; a
// build without the line links the stand-ins at the end of vr_off.c (RT_NO_VR) or coop_off.c (RT_NO_COOP), which answer
// what the line's code answers when it is off (VR: vk_xr_active() == 0, no stereo pairs, no HUD replay; co-op: no
// session). Every hook says who implements it, what it returns and what "off" means.
// The first part needs no Vulkan types (nvn_api_*.c, frame_rate.c, resolution.c include this file directly); vk.h
// includes it with VK_LINE_HOOKS_VK defined, which adds the renderer's part.
#ifndef VK_LINE_HOOKS_H
#define VK_LINE_HOOKS_H
#include <stdint.h>

#include "nvn_obj.h"   // cmd_t

typedef struct Cpu Cpu;

// ---- VR, frame pacing (vr_pace.c; vr_pair_frame_step, vr_pair_presented: vr_camera.c)
// frame_rate.c frame_step_cap_ns, with the real-time step on: 1 and *ns = the frame limit while the game paces to the
// headset's frame clock. Off: 0 (the window's limit).
int vr_step_cap(uint64_t *ns);
// nvn_api_obj.c nvnQueuePresentTexture: 1 = the present goes at *slot on the headset's frame clock (*pace, the window's
// pacer, moves to it; the image is free at its slot). Off: 0 (the game's own pacer).
int vr_present_slot(uint64_t *pace, uint64_t now, uint64_t period, uint64_t *slot);
// frame_rate.c frame_step_present: the step this frame takes (stereo pairs: a left frame the pair's time, a right one
// the shortest step). Off: step.
double vr_pair_frame_step(double step, double min);
// frame_rate.c frame_step_present, only when vr_pair_frame_step changed the step: the hair/cloth clock in seconds.
// Off: never called (the stand-in answers step).
float vr_pair_cloth_step(double step, double vs, double min);
// nvn_api_obj.c nvnQueuePresentTexture: the frame's eye (stereo pairs) ends with its present. Off: nothing.
void vr_pair_presented(void);

// ---- VR, render stage markers (vr_marks.c)
// nvn_api_cmd.c rec: begin markers nvn_view_mark keeps for this thread's next command (the count is the core's), put
// in front of a command by vr_marks_put. Off: never pending, vr_marks_put never called.
extern __thread int nvn_marks_pending;
void vr_marks_put(cmd_t *o);
// The recorder's own steps vr_marks.c uses (core, nvn_api_cmd.c): rec (a zeroed payload of one record of op in o), the
// command buffer this thread last recorded into, hw_fix (the real NVN usage of the last record).
void *nvn_cmd_rec(cmd_t *o, uint32_t op, size_t payload);
cmd_t *nvn_cmd_last(void);
void nvn_cmd_hw_fix(cmd_t *o, size_t bytes);

// ---- co-op (coop_heap.c, coop_view.c, char_model.c; coop_tick: host.h)
// resolution.c tex_heap_extra_kib: TextureHeap room (KiB) for the other players' live areas, on top of own_kib (this
// game's own growth; shipped_kib: the shipped heap). Off: 0.
uint64_t coop_tex_heap_kib(uint64_t own_kib, uint64_t shipped_kib);
// resolution.c res_actor_heap_extra_kib: room (KiB) in "Actor" and its child "ActorInstanceHeap" for the other players'
// live areas' actors (shipped_kib: the shipped ActorInstanceHeap). Off: 0.
uint64_t coop_actor_heap_kib(uint64_t shipped_kib);
// gfx_present.c present_image: the game image (w x h), the part shown (cx, cy, cw, ch) and where it landed in the sw x sh
// swapchain image, for gfx_world_to_screen. Off: nothing.
void coop_view_shown(int w, int h, int cx, int cy, int cw, int ch, const int to[4], int sw, int sh);
// nvn_api_obj.c nvnQueuePresentTexture: the drawn character's clothing (char_model.h). Off: nothing.
void char_model_tick(Cpu *c);
#endif

#if defined(VK_LINE_HOOKS_VK) && !defined(VK_LINE_HOOKS_VK_DONE)
#define VK_LINE_HOOKS_VK_DONE
typedef struct VkExec VkExec;

// ---- VR: vk_xr.c, VR through OpenXR (SteamVR), with --vr / TOTK_VR=1. Off: vr_off.c (nothing wanted, no headset).
int vk_xr_wanted(void);
void vk_xr_instance_exts(const char **ext, uint32_t *n, uint32_t cap);
VkPhysicalDevice vk_xr_physical(VkInstance instance);
void vk_xr_device_exts(const char **ext, uint32_t *n, uint32_t cap);
void vk_xr_start(void);
void vk_xr_shutdown(void);   // before the process ends
int vk_xr_active(void);
int vk_xr_eye_view(int eye, float pos[3], float rot[9], float *dx);
void vk_xr_note_game(int eye, float yaw, const float cam[3], float scale);
void vk_xr_capture(VkCommandBuffer cb, VkImage src, VkFormat fmt, const int crop[4]);   // at the present: menus, HUD, the pair to the headset
int vk_xr_replay_stereo(void);
void vk_xr_hud_drawn(VkImage hud, uint32_t w, uint32_t h);   // the HUD layer (RGBA16F, premultiplied) has this frame's HUD
int vk_xr_frame_clock(uint64_t *wake, uint64_t *period, int *every);   // headset frame clock for the pacer (0: not pacing to it)
// vk_device.c create_device: 1 = enable VK_KHR_fragment_shading_rate attachments (VR foveation, TOTK_VR_FOVEATION at
// start). Off: 0.
int vk_xr_fsr_wanted(void);

#ifndef RT_NO_VR
// ---- VR: the replay's hooks (vk_xr_exec.c: the frame's scene image, stereo pairs, the HUD layers' replay)
// vk_exec.c resolve_target, a target of the replay (not the scan): the image to draw into (the HUD replay: its layer).
// Off: img.
const VkTexImage *vk_xr_walk2_target(const VkTexImage *img);
// vk_exec.c resolve_target: 1 = img is the layer the HUD replay draws into now (RGBA16F). Off: 0.
int vk_xr_is_layer(const VkTexImage *img);
// vk_exec.c walk, OP_SET_RT, before set_rt: the scene's and the HUD's segments end and begin here. Off: nothing.
void vk_xr_walk_set_rt(VkExec *ex, const op_hdr *h, const void *a);
// vk_exec.c walk, OP_VIEW_MARK (a p_view_mark): render stage markers. Off: nothing.
void vk_xr_walk_view_mark(VkExec *ex, const op_hdr *h, const void *a);
// vk_exec.c walk, the draw, dispatch, uniform update and bind ops: 1 = done here (left out by the HUD replay, or drawn
// dry in stereo pairs), 0 = vk_exec_op_draw follows, then vk_xr_walk_drawn. Off: 0, and vk_xr_walk_drawn nothing.
int vk_xr_walk_draw(VkExec *ex, const op_hdr *h, const void *a);
void vk_xr_walk_drawn(VkExec *ex, const op_hdr *h);
// vk_exec.c walk, the copies and texture clears: 1 = left out (the HUD replay's second walk). Off: 0.
int vk_xr_walk_skips(uint32_t op);
// vk_exec.c walk, events, counters, render enable and conditions, buffer clears: 1 = done or left out here (render
// conditions kept for the HUD replay). Off: 0.
int vk_xr_walk_xfer(VkExec *ex, const op_hdr *h, const void *a);
// vk_exec.c vk_exec_record, the sequential replay: before its walks, and around the walk of each command list. Off: nothing.
void vk_xr_record_begin(void);
void vk_xr_list_open(VkExec *ex, const op_hdr *first);
void vk_xr_list_close(VkExec *ex);
// vk_exec.c vk_exec_record, after the walks: a stereo pair picture whose HUD was drawn goes to its eye. Off: nothing.
void vk_xr_record_end(VkExec *ex);
// The HUD replay's state, read by vk_exec*.c and vk_contact.c. Off: all 0 (vk_exec_walk2_clear_target: img).
int vk_exec_walk2(void);          // a second walk of ops the frame already ran: leave out what must happen once
int vk_exec_vr_scene_on(void);    // the frame scopes are on (descriptor slots are looked up again)
// vk_exec.c vk_exec_scissor, per draw / clear: r = {x0, y0, x1, y1} in the pass's pixels, may be narrowed to the part of
// a stereo pair's eye picture the headset shows (vk_xr_exec.c). Off: unchanged.
void vk_xr_scissor_clip(const VkExec *ex, int64_t r[4]);
// vk_exec.c vk_exec_pass_begin, outside a pass, with VkCtx.has_fsr: the shading rate image (R8_UINT, VkCtx.fsr_tw x
// fsr_th pixels per texel, GENERAL layout, its upload recorded into ex->cb) to attach to this pass, or VK_NULL_HANDLE.
// Off: VK_NULL_HANDLE.
VkImageView vk_xr_fsr_view(VkExec *ex);
#else
// Without VR (RT_NO_VR) these run for every op of every frame: answered here, inline, so a build without VR pays no call
// (they were stand-ins in vr_off.c, out of the compiler's reach). Answers as above ("Off").
static inline const VkTexImage *vk_xr_walk2_target(const VkTexImage *img) { return img; }
static inline int vk_xr_is_layer(const VkTexImage *img) { (void)img; return 0; }
static inline void vk_xr_walk_set_rt(VkExec *ex, const op_hdr *h, const void *a) { (void)ex, (void)h, (void)a; }
static inline void vk_xr_walk_view_mark(VkExec *ex, const op_hdr *h, const void *a) { (void)ex, (void)h, (void)a; }
static inline int vk_xr_walk_draw(VkExec *ex, const op_hdr *h, const void *a) { (void)ex, (void)h, (void)a; return 0; }
static inline void vk_xr_walk_drawn(VkExec *ex, const op_hdr *h) { (void)ex, (void)h; }
static inline int vk_xr_walk_skips(uint32_t op) { (void)op; return 0; }
static inline int vk_xr_walk_xfer(VkExec *ex, const op_hdr *h, const void *a) { (void)ex, (void)h, (void)a; return 0; }
static inline void vk_xr_record_begin(void) {}
static inline void vk_xr_list_open(VkExec *ex, const op_hdr *first) { (void)ex, (void)first; }
static inline void vk_xr_list_close(VkExec *ex) { (void)ex; }
static inline void vk_xr_record_end(VkExec *ex) { (void)ex; }
static inline int vk_exec_walk2(void) { return 0; }
static inline int vk_exec_vr_scene_on(void) { return 0; }
static inline void vk_xr_scissor_clip(const VkExec *ex, int64_t r[4]) { (void)ex, (void)r; }
static inline VkImageView vk_xr_fsr_view(VkExec *ex) { (void)ex; return VK_NULL_HANDLE; }
#endif
int vk_exec_hud_replay(void);     // the HUD layer replay runs
int vk_exec_hud_shift(const VkExec *ex, float *dx, float *dy);   // the stamina wheel's move on the HUD panel (vk_exec.c STM)
const VkTexImage *vk_exec_walk2_clear_target(const VkTexImage *img);   // vk_exec_xfer.c clear_tex in the second walk: the
                                                                       // image to clear, NULL or img = left out

// ---- VR: the draw side's hooks (vk_xr_draw.c)
// vk_exec_draw.c op_draw / op_draw_idx / op_draw_idx_ind: 1 = a dry draw records no draw command. Off: 0.
int vk_xr_dry_skip(void);
// vk_exec_draw.c prepare_draw: 1 = the draw is left out (the rain band, HUD drop shadows, the HUD replay's draws of the
// game's picture or storage writes). Off: 0.
int vk_xr_skip_draw(VkExec *ex, const GfxShader *vs, const GfxShader *fs);
// vk_exec_draw.c vk_exec_bind: the blend / channel mask state, changed for the HUD layer during its replay. Off: nothing.
void vk_xr_bind_blend(blend_st *bs);
void vk_xr_bind_chmask(chmask_st *m);

// ---- VR: the aim tracker (vk_xr_contact.c)
// vk_contact.c vk_contact_pass_begin: a pass about to begin (its targets resolved). Off: nothing.
void vk_xr_contact_pass(VkExec *ex);

// ---- co-op (vk_occl.c, coop_view.c)
// vk_occl.c: the G-buffer pass arms a depth test of the overlay's world points (coop_view.c cam_take); the next pass
// on another depth target copies the sampled depths out first (vk_exec_pass_begin). Off: nothing.
void vk_occl_arm(const VkExec *ex, const float cam[84]);
void vk_occl_before_pass(VkExec *ex);
// vk_exec_draw.c prepare_draw, the pass begun: the game's camera of the frame (the G-buffer pass's). Off: nothing.
void coop_view_take(VkExec *ex);
#endif
