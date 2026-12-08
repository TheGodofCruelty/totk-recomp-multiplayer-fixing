// TASK-152: the renderer's internals the line files use (core; mod-agnostic accessors of vk_exec.c, vk_exec_draw.c and
// vk_texture.c; nvn_api_cmd.c's are in vk_line_hooks.h). Nothing here decides anything for a line: each is a step the
// renderer itself takes.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "vk.h"
#include "vk_exec.h"

// vk_exec.c: the replay's own steps
void vk_exec_copy_state(VkExec *dst, const VkExec *src);   // copy_state: the replay state (VK_EXEC_STATE_BEGIN..END)
int vk_exec_draw_op(uint32_t op);                         // draw_op: OP_DRAW, OP_DRAW_IDX, OP_DRAW_IDX_IND
// walk: replay the ops from h on (calls included) up to stop (1 when stop was met) or the list's end (0)
int vk_exec_walk(VkExec *ex, const op_hdr *h, int depth, const op_hdr *stop);
void vk_exec_resolve_rt(VkExec *ex);                       // resolve_rt: the render targets set, resolved now
VkImageView vk_exec_attach_view(VkExec *ex, const VkExecTarget *t);   // a render target's attachment view
// The next draw is prepared but draws nothing (an empty scissor; vk_xr_dry_skip: no draw command either). Per thread.
extern __thread int vk_exec_dry_draw;

// vk_exec_draw.c: the draw side's own steps
#define NVN_STAGE_VS 0   // the NVN shader stages, as vk_exec_draw.c numbers them (ex->ubo, ex->tex, shader_for)
#define NVN_STAGE_FS 1
const GfxShader *vk_exec_shader_for(VkExec *ex, int st, int *present, int *pending, int await);   // shader_for
int vk_exec_upd_read(const VkExec *ex, uint64_t a, void *out, size_t n);   // upd_read: the bytes the next draw sees
void vk_exec_pipe_put(VkExec *ex, void *dst, const void *src, size_t n);   // pipe_put: a write of ex->pipe state
// Host-visible memory of the current command buffer, freed with it (vk_exec_draw.c scratch); usable as a vertex,
// index, uniform or storage buffer and as a transfer source.
uint8_t *vk_exec_scratch(VkExec *ex, uint64_t size, VkBuffer *buf, VkDeviceSize *off);
void vk_exec_state_lost(VkExec *ex);   // after commands of our own: the next draw binds everything again
void vk_exec_draw_forget(VkExec *ex);  // the sets bound and the last draw's memos are forgotten

// vk_texture.c: companion images of a texture entry, made on first use (with cb) in GENERAL at the entry's size with
// format fmt, one level and layer, and dropped with the entry; *made = 1 when this call made it. NULL: none (yet).
#define VK_TEX_COMPANIONS 4
const VkTexImage *vk_texture_companion(const VkTexImage *img, VkCommandBuffer cb, int slot, VkFormat fmt, int *made);
