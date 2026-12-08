// Reads of the player's Link from the running game: place, rotation, animation, pose, worn armor, life. Taken from the
// arnaldolima1 fork's frame_rate.c (MIT; 1.4.3 offsets measured there with anim_probe.c), kept apart from our
// frame_rate.c so upstream merges stay simple. Guest reads that cannot fault; any thread. Used by coop_player.c,
// game_gear.c, vk_occl.c and game_flags.c.
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "char_model.h"
#include "host.h"
#include "coop_game.h"
#include "cfg.h"
#include "platform/platform.h"

#define MOD_MAIN_BASE 0x7000000000ull   // main's load address (coop.c kMain)

static int read_guest(uint64_t a, void *out, size_t n) { return a && plat_mem_read(a, out, n); }
static uint64_t read_ptr(uint64_t a) {
    uint64_t p = 0;
    return read_guest(a, &p, 8) ? p : 0;
}
// 1.2.1: [main+0x4728538] (1.1.0: [main+0x4630a68], 1.4.3: [main+0x3add238]) +0x1e8 scene, its component 13 lists the
// resident actors; the one named "Player" has its position at +0x2b4 (MacNativeGames world_survey.c, game_version.h
// TOTK_GAME_V121/V143). The 1.1.0 slot was measured from its own dereference chain: 181 scene accesses in that build
// read it, and one of them reproduces this walk (the 14-component check, component 13, the 0x70 stride and the name
// compare) instruction for instruction.
// The names of the resident actors (the list player_actor walks), up to max, each cut to 48 bytes; how many.
int game_resident_actors(char out[][48], int max) {
    uint64_t module = read_ptr(MOD_MAIN_BASE + (RT_V143 ? 0x3add238 : RT_V110 ? 0x4630a68 : 0x4728538)),
             scene = module ? read_ptr(module + 0x1e8) : 0;
    int32_t count = 0;
    if (!scene || !read_guest(scene + 0x50, &count, 4) || count < 14 || count > 256) return 0;
    uint64_t comps = read_ptr(scene + 0x58), resident = comps ? read_ptr(comps + 13 * 8) : 0;
    if (!resident || !read_guest(resident + 0x20, &count, 4) || count < 1 || count > 64) return 0;
    uint64_t links = read_ptr(resident + 0x28);
    int n = 0;
    for (int i = 0; links && i < count && n < max; i++) {
        uint64_t data = read_ptr(links + (uint64_t)i * 0x70 + 8), actor = data ? read_ptr(data + 0x40) : 0;
        uint64_t name = actor ? read_ptr(actor + 0x218) : 0;
        if (name && read_guest(name, out[n], 48)) out[n][47] = 0, n++;
    }
    return n;
}

static uint64_t player_actor(void) {
    uint64_t module = read_ptr(MOD_MAIN_BASE + (RT_V143 ? 0x3add238 : RT_V110 ? 0x4630a68 : 0x4728538)),
             scene = module ? read_ptr(module + 0x1e8) : 0;
    int32_t count = 0;
    if (!scene || !read_guest(scene + 0x50, &count, 4) || count < 14 || count > 256) return 0;
    uint64_t comps = read_ptr(scene + 0x58), resident = comps ? read_ptr(comps + 13 * 8) : 0;
    if (!resident || !read_guest(resident + 0x20, &count, 4) || count < 1 || count > 64) return 0;
    uint64_t links = read_ptr(resident + 0x28);
    for (int i = 0; links && i < count; i++) {
        uint64_t data = read_ptr(links + (uint64_t)i * 0x70 + 8), actor = data ? read_ptr(data + 0x40) : 0;
        uint64_t name = actor ? read_ptr(actor + 0x218) : 0;
        char text[7];
        if (name && read_guest(name, text, 7) && !memcmp(text, "Player", 7)) return actor;
    }
    return 0;
}

// While a save loads the Player actor is already listed but still at the origin (0, 0, 0); a player standing within a
// metre of the map's exact centre is rare enough to count as no position yet too.
static int player_pos(float xyz[3]) {
    uint64_t actor = player_actor();
    return actor && read_guest(actor + 0x2b4, xyz, 12) && isfinite(xyz[0]) && isfinite(xyz[2]) &&
           fabsf(xyz[0]) + fabsf(xyz[2]) > 1.0f;
}

int game_player_pos(float xyz[3]) { return player_pos(xyz); }
uint64_t game_player_actor(void) { return player_actor(); }

// The actor's rotation, a row-major 3x3 at +0x2c0 next to the position (MacNativeGames world_survey.c reads it the
// same way): Link faces his local +z, so the third column is his forward in the world, and the yaw is its angle from
// +z towards +x.
int game_player_pose(float xyz[3], float *yaw) {
    uint64_t actor = player_actor();
    float rot[9];
    if (!actor || !read_guest(actor + 0x2b4, xyz, 12) || !isfinite(xyz[0]) || !isfinite(xyz[2]) ||
        fabsf(xyz[0]) + fabsf(xyz[2]) <= 1.0f)
        return 0;
    *yaw = NAN;
    if (read_guest(actor + 0x2c0, rot, sizeof rot) && isfinite(rot[2]) && isfinite(rot[8]) &&
        rot[2] * rot[2] + rot[8] * rot[8] > 0.01f)
        *yaw = atan2f(rot[2], rot[8]);
    return 1;
}

// Link's whole rotation as a unit quaternion (x, y, z, w): the actor's row-major 3x3 at +0x2c0, whose columns are his
// right, up and forward in the world. A back flip or a side jump turns the whole actor over, not only the animation,
// and goes upside down on the way: a quaternion carries that through, where angles about each axis flip over at 90
// degrees.
int game_player_quat(float q[4]) {
    uint64_t actor = player_actor();
    float m[9];
    if (!actor || !read_guest(actor + 0x2c0, m, sizeof m)) return 0;
    for (int i = 0; i < 9; i++)
        if (!isfinite(m[i]) || fabsf(m[i]) > 2) return 0;
    float tr = m[0] + m[4] + m[8], s;
    if (tr > 0) {
        s = sqrtf(tr + 1) * 2;
        q[3] = 0.25f * s, q[0] = (m[7] - m[5]) / s, q[1] = (m[2] - m[6]) / s, q[2] = (m[3] - m[1]) / s;
    } else if (m[0] > m[4] && m[0] > m[8]) {
        s = sqrtf(1 + m[0] - m[4] - m[8]) * 2;
        q[3] = (m[7] - m[5]) / s, q[0] = 0.25f * s, q[1] = (m[1] + m[3]) / s, q[2] = (m[2] + m[6]) / s;
    } else if (m[4] > m[8]) {
        s = sqrtf(1 + m[4] - m[0] - m[8]) * 2;
        q[3] = (m[2] - m[6]) / s, q[0] = (m[1] + m[3]) / s, q[1] = 0.25f * s, q[2] = (m[5] + m[7]) / s;
    } else {
        s = sqrtf(1 + m[8] - m[0] - m[4]) * 2;
        q[3] = (m[3] - m[1]) / s, q[0] = (m[2] + m[6]) / s, q[1] = (m[5] + m[7]) / s, q[2] = 0.25f * s;
    }
    float l = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (!(l > 0.5f && l < 1.5f)) return 0;
    for (int i = 0; i < 4; i++) q[i] /= l;
    return 1;
}

// What Link wears now, from the inventory (GameData, game_flags.c): Pouch.Armor.EquipIndexes.Head / .Upper / .Bottom (int
// arrays; element 0 the pouch slot, -1 none) point into Pouch.Armor.Content.Name (from the fork's achievements.c
// read_look). The fork read the actor's [+0x168]+0x2e0 list instead; in our runs (2026-11-22) that list also held other
// actors and missed pieces, so it is not used. out[0..2]: head, upper, lower actor names (Armor_1044_Lower), "" for none;
// 1 when all three slots were read.
int game_player_armor(char out[3][48]) {
    static const char *const slot[3] = {"Pouch.Armor.EquipIndexes.Head", "Pouch.Armor.EquipIndexes.Upper", "Pouch.Armor.EquipIndexes.Bottom"};
    int got = 0;
    for (int k = 0; k < 3; k++) {
        int32_t idx;
        char t[64];
        memset(out[k], 0, 48);   // whole: callers compare bytes
        if (!game_int_array_get(game_flag_hash(slot[k]), 0, &idx)) continue;
        got++;
        if (idx >= 0 && game_str_array_get(game_flag_hash("Pouch.Armor.Content.Name"), idx, t) && !strncmp(t, "Armor_", 6))
            snprintf(out[k], 48, "%s", t);
    }
    return got == 3;
}

// The sounds Link starts (1.4.3, measured with anim_probe.c): his sound link handles sit in small blocks reached from
// the actor's +0x608 ([+0x1b0]+0x30, [+0x1b0]+0x28, [[+0x1a8]+0xa0]+0x30 and +0x38), four a block at +0x20 + 0x110 k;
// each holds a pointer to the asset call it plays, in the game's sound link file (SLink2), whose first field points at
// the call's key name. Only the names of Link's voice are given (PV000_02, or PV103 when the game picks the variant
// later): Player_Voice holds a clip of each. out gets up to max names; slot[] (16, kept by the caller) remembers
// each slot's handle, so a name is given once per time it starts.
int game_player_voices(char out[][16], int max, uint64_t slot[16]) {
    uint64_t actor = RT_V143 ? player_actor() : 0, s = actor ? read_ptr(actor + 0x608) : 0;
    if (!s) return 0;
    uint64_t b1 = read_ptr(s + 0x1b0), b2 = read_ptr(s + 0x1a8), b2a = b2 ? read_ptr(b2 + 0xa0) : 0;
    uint64_t blocks[4] = {b1 ? read_ptr(b1 + 0x30) : 0, b1 ? read_ptr(b1 + 0x28) : 0, b2a ? read_ptr(b2a + 0x30) : 0,
                          b2a ? read_ptr(b2a + 0x38) : 0};
    int n = 0;
    for (int b = 0; b < 4; b++)
        for (int k = 0; k < 4; k++) {
            uint64_t call = blocks[b] ? read_ptr(blocks[b] + 0x20 + 0x110 * k) : 0, *seen = &slot[b * 4 + k];
            if (call == *seen) continue;
            *seen = call;
            uint64_t key = call ? read_ptr(call) : 0;
            char t[16];
            if (!key || !read_guest(key, t, sizeof t)) continue;
            t[15] = 0;
            int len = (int)strnlen(t, 15), digits = 0;
            for (int i = 2; i < len; i++) digits += t[i] >= '0' && t[i] <= '9';
            bool voice = t[0] == 'P' && t[1] == 'V' && (len == 5 || (len == 8 && t[5] == '_')) && digits == len - 2 - (len == 8);
            if (voice && n < max) memcpy(out[n++], t, 16);
        }
    return n;
}

// The animation Link plays, 1.4.3 only (measured with anim_probe.c): the actor's model unit [actor+0x238], its
// [+0xc8], that one's animation player [+0x118]; the player's first slot, at +0x80, points at the header of the
// skeletal animation it plays (a BFRES FSKA of Player_Animation, "FSKA" first) whose name pointer at +8 leads to the
// string pool entry: a u16 length, then the name. That slot follows every action (Climb_Wall_Move_U, Sword_*, Fall,
// Swim_*); the slots after it at a 0xb0 stride hold blended layers (the upper body's pose, the face, the voice). The
// frame that slot plays is the float at the player's +0x58: the game starts some animations past their first frame
// (a back flip at 5.3), plays them at its own rate (a run at 1.5 times) and leaves some before their last (the flip
// at 19.5 of 30, when the landing takes over). *frame gets it, NAN when unread.
// The FSKA name a slot of the anim player points at (u16 length then text, or the text), 0 none.
static int fska_name(uint64_t fska, char *out, size_t cap) {
    char magic[4], text[66];
    uint64_t name = 0;
    out[0] = 0;
    if (!fska || !read_guest(fska, magic, 4) || memcmp(magic, "FSKA", 4) || !(name = read_ptr(fska + 8)) || !read_guest(name, text, 64))
        return 0;
    text[64] = text[65] = 0;
    for (int skip = 2; skip >= 0; skip -= 2) {
        const char *t = text + skip;
        size_t len = 0;
        while (len < 62 && (t[len] == '_' || (t[len] >= '0' && t[len] <= '9') || (t[len] >= 'A' && t[len] <= 'Z') ||
                            (t[len] >= 'a' && t[len] <= 'z')))
            len++;
        if (len < 3 || t[len] || len >= cap || (skip && (uint8_t)text[0] + ((uint8_t)text[1] << 8) != len)) continue;
        memcpy(out, t, len), out[len] = 0;
        return 1;
    }
    return 0;
}

// The animations of all of Link's layers (the anim player's slots every 0xb0 from +0x80: the main one, then the
// upper body's pose, the face, the voice...), as game_player_anim reads the first; the count read into out.
int game_player_anim_layers(char out[][64], int max) {
    uint64_t actor = RT_V143 ? player_actor() : 0, m = actor ? read_ptr(actor + 0x238) : 0;
    uint64_t c = m ? read_ptr(m + 0xc8) : 0, player = c ? read_ptr(c + 0x118) : 0;
    int n = 0;
    for (int k = 0; player && k < 8 && n < max; k++)
        if (fska_name(read_ptr(player + 0x80 + 0xb0 * (uint64_t)k), out[n], 64)) n++;
    return n;
}

int game_player_anim(char *out, size_t cap, float *frame) {
    out[0] = 0;
    *frame = NAN;
    uint64_t actor = RT_V143 ? player_actor() : 0, m = actor ? read_ptr(actor + 0x238) : 0;
    uint64_t c = m ? read_ptr(m + 0xc8) : 0, player = c ? read_ptr(c + 0x118) : 0, fska = player ? read_ptr(player + 0x80) : 0;
    char magic[4], text[66];
    uint64_t name = 0;
    if (!fska || !read_guest(fska, magic, 4) || memcmp(magic, "FSKA", 4) || !(name = read_ptr(fska + 8))) return 0;
    float f;
    if (read_guest(player + 0x58, &f, 4) && isfinite(f) && f >= 0 && f < 100000) *frame = f;
    if (!read_guest(name, text, 64)) return 0;
    text[64] = text[65] = 0;
    // the length first (the BFRES string pool); a pointer straight at the text is taken too
    for (int skip = 2; skip >= 0; skip -= 2) {
        const char *t = text + skip;
        size_t len = 0;
        while (len < 62 && (t[len] == '_' || (t[len] >= '0' && t[len] <= '9') || (t[len] >= 'A' && t[len] <= 'Z') ||
                            (t[len] >= 'a' && t[len] <= 'z')))
            len++;
        if (len < 3 || t[len] || len >= cap || (skip && (uint8_t)text[0] + ((uint8_t)text[1] << 8) != len)) continue;
        memcpy(out, t, len), out[len] = 0;
        return 1;
    }
    return 0;
}

// Link's body as the game draws it, 1.4.3 only (measured with anim_probe.c, TOTK_ANIM_PROBE=bonedump and models):
// the model unit [actor+0x238] holds his body's model (Link_RaulSkin) at +0x3e0, whose [+0x458]+0x8 is that model's
// skinning palette for this frame: per matrix_to_bone entry a row-major 3x4, the bone's pose times its inverse bind
// (smooth entries) or the pose itself (rigid ones, after the smooth). It is the final pose: the animation's layers
// blended (the shield held up while walking, the bow drawn), the rag doll of a knock-down, the feet set on the ground.
// The palette is in world axes about a render origin on a 10 m grid (each axis a multiple of 10 m near Link); the
// origin is the cell whose corner puts the body's first entry nearest his place. *out gets each entry in his actor
// space (his place the origin, his right, up and forward the axes), for a friend's figure (link_figure_pose_body).

// Link's life, 1.4.3 only (found with anim_probe.c, TOTK_ANIM_PROBE=life, an enemy made to hit him): a 32-bit count of
// quarter hearts at [actor+0x600]+0x248, +0x298 (the same word several paths lead to). The GameData flag
// PlayerStatus.Life only mirrors it: the game copies the life there as it changes, never back, so writing the flag
// leaves the hearts as they are. The word is taken only while it agrees with the mirror (a sign the path still holds).
static uint64_t life_word(void) {
    uint64_t actor = RT_V143 ? player_actor() : 0, o = actor ? read_ptr(actor + 0x600) : 0, l = o ? read_ptr(o + 0x248) : 0;
    int32_t q, mirror;
    if (!l || !read_guest(l + 0x298, &q, 4) || !game_int_get(game_flag_hash("PlayerStatus.Life"), &mirror) || q != mirror)
        return 0;
    return l + 0x298;
}

uint64_t game_player_life_addr(void) { return life_word(); }

int game_player_life(int *quarters, int *max_quarters) {
    uint64_t a = life_word();
    int32_t q = 0, m = 0;
    if (!a || !read_guest(a, &q, 4)) return 0;
    *quarters = q;
    if (max_quarters) *max_quarters = game_int_get(game_flag_hash("PlayerStatus.MaxLife"), &m) ? m : 0;
    return 1;
}

// TASK-140: Link's life word without the mirror check, for his death only. At the Game Over request the mirror is still
// the life before the last drop (log: "set to 6 (was 4)" with the word at 0), so life_word refuses it and the respawn's
// hearts never reached the word. The path is the same; the word must hold a plausible life (0..400 quarters).
static uint64_t life_word_loose(void) {
    uint64_t actor = RT_V143 ? player_actor() : 0, o = actor ? read_ptr(actor + 0x600) : 0, l = o ? read_ptr(o + 0x248) : 0;
    int32_t q;
    if (!l || !read_guest(l + 0x298, &q, 4) || q < 0 || q > 400) return 0;
    return l + 0x298;
}
int game_player_life_force(int quarters) {
    uint64_t a = life_word_loose();
    if (!a || !plat_mem_readable(a, 4) || quarters < 0) return 0;
    *(volatile int32_t *)(uintptr_t)a = quarters;
    return 1;
}
int game_player_life_loose(int *quarters) {
    uint64_t a = life_word_loose();
    int32_t q = 0;
    if (!a || !read_guest(a, &q, 4)) return 0;
    *quarters = q;
    return 1;
}

int game_player_life_set(int quarters) {
    uint64_t a = life_word();
    if (!a || !plat_mem_readable(a, 4) || quarters < 0) return 0;
    *(volatile int32_t *)(uintptr_t)a = quarters;   // the game's pages are the host's
    return 1;
}

// ---- PROP-010: Link's skeleton for the others' actor copies of him (coop_player.c sends it, coop_peer.inc poses with it)
// Body model M = [[Link+0x238]+0x3e0]; blender B = [M+0x40]; model unit A = [B+0xe8]; skeleton = [A+0x110]: resource
// [skel+0] (u16 bone count at +0x38, bone table [res+0x10], 0x58 a bone, name pointer at +0), locals [skel+0x18], 0x60 a
// bone (u32 flags; scale +0x10; X, Y, Z axis columns +0x20, +0x30, +0x40; translation +0x50). Found 2026-11-29 (Fable's static
// read + gdb watches, PROP-010 notes). The bones go out in Link_RaulSkin's order (below), looked up by name, so a player drawn
// as a character (char_model.c: her bones first, Link's appended) sends Link's skeleton the same way.
const char *const kLinkBones[127] = {
    "Root", "Skl_Root", "Spine_1", "Spine_2", "Clavicle_L", "Arm_1_L", "Arm_1_Assist_L", "Arm_2_L",
    "Elbow_L", "Wrist_Assist_L", "Wrist_L", "Finger_A_1_L", "Finger_A_2_L", "Finger_A_3_L", "Finger_B_1_L", "Finger_B_2_L",
    "Finger_B_3_L", "Finger_C_1_L", "Finger_C_2_L", "Finger_C_3_L", "Finger_D_1_L", "Finger_D_2_L", "Finger_D_3_L", "Finger_E_1_L",
    "Finger_E_2_L", "Finger_E_3_L", "Hand_1_Assist_L", "Hand_2_Assist_L", "Hand_3_Assist_L", "Weapon_L", "Clavicle_Assist_L", "Clavicle_R",
    "Arm_1_R", "Arm_1_Assist_R", "Arm_2_R", "Elbow_R", "Wrist_Assist_R", "Wrist_R", "Finger_A_1_R", "Finger_A_2_R",
    "Finger_A_3_R", "Finger_B_1_R", "Finger_B_2_R", "Finger_B_3_R", "Finger_C_1_R", "Finger_C_2_R", "Finger_C_3_R", "Finger_D_1_R",
    "Finger_D_2_R", "Finger_D_3_R", "Finger_E_1_R", "Finger_E_2_R", "Finger_E_3_R", "Hand_1_Assist_R", "Hand_2_Assist_R", "Hand_3_Assist_R",
    "Weapon_R", "Clavicle_Assist_R", "Neck", "Head", "Ear_L", "Ear_R", "Face_Root", "Cheek_D_L",
    "Cheek_D_R", "Cheek_U_L", "Cheek_U_R", "Chin", "Chin_Point", "Lip_D", "Lip_D_L_1", "Lip_D_R_1",
    "Teeth_D", "Eye_In_L", "Eye_In_R", "Eye_Out_L", "Eye_Out_R", "Eyeball_L", "Eyeball_R", "Eyebrow_In_L",
    "Eyebrow_In_R", "Eyebrow_Mid_L", "Eyebrow_Mid_R", "Eyebrow_Out_L", "Eyebrow_Out_R", "Eyelid_D_L", "Eyelid_D_R", "Eyelid_U_L",
    "Eyelid_U_R", "Lip_U", "Lip_U_L_1", "Lip_U_L_2", "Lip_U_R_1", "Lip_U_R_2", "Nose", "Teeth_U",
    "Hair_Root", "Ponytail_A_1", "Pod_A", "Waist", "Belt_A_1", "Belt_A_2", "Belt_A_3", "Belt_C_1",
    "Belt_C_2", "Belt_C_3", "Belt_C_4", "Belt_C_5", "Belt_C_6", "Belt_C_7", "Pod_B", "Belt_C_8",
    "Leg_1_L", "Knee_L", "Leg_2_L", "Ankle_Assist_L", "Ankle_L", "Toe_L", "Leg_1_R", "Knee_R",
    "Leg_2_R", "Ankle_Assist_R", "Ankle_R", "Toe_R", "Poach_A", "Pod_C", "Weapon_Root"
};
static int bone_name(uint64_t bone, char out[32]) {
    uint64_t p = read_ptr(bone);
    char b[34] = {0};
    if (!p || !read_guest(p, b, 33)) return 0;
    const char *s = b;
    if (!(b[0] >= 'A' && b[0] <= 'z')) s = b + 2;   // a length-prefixed string (u16 length, then the characters)
    size_t n = 0;
    while (n < 31 && s[n] > ' ' && s[n] < 127) n++;
    memcpy(out, s, n), out[n] = 0;
    return n > 0;
}
// Link's skeleton locals, as kLinkBones: out[i] = its 0x60-byte entry; returns the bone count (127) or 0.
static uint64_t map_res;   // the skeleton resource kLinkBones were found in (all 127), and where (game_player_skeleton)
static int16_t map[127];
int game_player_skeleton(uint8_t out[127][0x60]) {
    static int why;
    uint64_t actor = RT_V143 ? player_actor() : 0, unit = actor ? read_ptr(actor + 0x238) : 0, m = unit ? read_ptr(unit + 0x3e0) : 0,
             b = m ? read_ptr(m + 0x40) : 0, a = b ? read_ptr(b + 0xe8) : 0, sk = a ? read_ptr(a + 0x110) : 0,
             res = sk ? read_ptr(sk) : 0, loc = sk ? read_ptr(sk + 0x18) : 0, table = res ? read_ptr(res + 0x10) : 0;
    uint16_t n = 0;
    if (!loc || !table || !read_guest(res + 0x38, &n, 2) || n < 127 || n > 512) {
        if (actor && !why++) rt_log("player: no skeleton (model 0x%llx, unit 0x%llx, bones %u)", (unsigned long long)m, (unsigned long long)a, n);
        return 0;
    }
    if (res != map_res) {   // a new skeleton (a load, a character): Link's bones by name
        int found = 0;
        for (int i = 0; i < 127; i++) map[i] = -1;
        for (int j = 0; j < n; j++) {
            char nm[32];
            if (!bone_name(table + (uint64_t)j * 0x58, nm)) continue;
            for (int i = 0; i < 127; i++)
                if (map[i] < 0 && !strcmp(nm, kLinkBones[i])) { map[i] = (int16_t)j, found++; break; }
        }
        char first[32] = "";
        bone_name(table, first);
        rt_log("player: skeleton 0x%llx: %u bones, %d of Link's 127 found by name (its first: '%s')", (unsigned long long)res, n, found, first);
        map_res = found == 127 ? res : 0;
        if (found != 127) return 0;
    }
    static _Thread_local uint8_t all[512 * 0x60];
    if (!read_guest(loc, all, (size_t)n * 0x60)) return 0;
    for (int i = 0; i < 127; i++) memcpy(out[i], all + (size_t)map[i] * 0x60, 0x60);
    return 127;
}

// PROP-010: Link's gear state for the others' actor copy (Fable's static read 2026-11-29, eu update 0x27f500): his
// EquipmentUser eu = [[Link+0x228]+0x230]; per dynamic slot (0 weapon, 3 bow, 4 shield) u32 state at eu+0x3ec4+4*slot
// (0 none, 1 drawn, 2 sheathed, 3 thrown, 4 = sheathed); bow charge float eu+0x3f00 (0 not charging); s32 eu+0x3efc >= 0:
// an arrow on the string (likely). Returns 1 when read.
// zon[0], zon[1]: a Zonai device fused to the weapon / shield switched on (Fable: u8 [comp+0x516] of the piece's equipment
// component comp = [[piece+0x228]+0x208]; the piece = the dynamic slot's holder (eu+0x20+0x18*slot: +8 holder, +0x10 id; the
// holder's actor at +0x40 when its id at +0x48 matches)).
static int piece_zonai_on(uint64_t eu, int dyn) {
    uint64_t holder = read_ptr(eu + 0x20 + 0x18 * (uint64_t)dyn + 8), piece = 0, comps = 0, comp = 0;
    uint32_t id = 0, hid = 1;
    uint8_t on = 0;
    if (!holder || !read_guest(eu + 0x20 + 0x18 * (uint64_t)dyn + 0x10, &id, 4) || !read_guest(holder + 0x48, &hid, 4) || id != hid) return 0;
    piece = read_ptr(holder + 0x40), comps = piece ? read_ptr(piece + 0x228) : 0, comp = comps ? read_ptr(comps + 0x208) : 0;
    return comp && read_guest(comp + 0x516, &on, 1) && on;
}
int game_player_zonai(int zon[2]) {
    uint64_t actor = RT_V143 ? player_actor() : 0, comps = actor ? read_ptr(actor + 0x228) : 0, eu = comps ? read_ptr(comps + 0x230) : 0;
    if (!eu) return 0;
    zon[0] = piece_zonai_on(eu, 0), zon[1] = piece_zonai_on(eu, 4);
    return 1;
}
int game_player_gear_state(int st[3], float *charge, int *nocked) {
    uint64_t actor = RT_V143 ? player_actor() : 0, comps = actor ? read_ptr(actor + 0x228) : 0, eu = comps ? read_ptr(comps + 0x230) : 0;
    uint32_t s[5];
    int32_t arrow = -1;
    if (!eu || !read_guest(eu + 0x3ec4, s, sizeof s) || !read_guest(eu + 0x3f00, charge, 4) || !read_guest(eu + 0x3efc, &arrow, 4)) return 0;
    st[0] = (int)s[0], st[1] = (int)s[3], st[2] = (int)s[4];
    for (int i = 0; i < 3; i++) if (st[i] == 4) st[i] = 2;
    if (!isfinite(*charge)) *charge = 0;
    *nocked = arrow >= 0;
    return 1;
}

// PROP-010 characters: a skeleton resource's bone index for each of Link's bones (kLinkBones order), by name; -1 missing.
// The resource: [skel+0]; u16 bone count at +0x38, bone table [res+0x10], 0x58 a bone, name pointer at +0. Returns found count.
int game_skeleton_map(uint64_t skel, int16_t map[127]) {
    uint64_t res = skel ? read_ptr(skel) : 0, table = res ? read_ptr(res + 0x10) : 0;
    uint16_t n = 0;
    int found = 0;
    for (int i = 0; i < 127; i++) map[i] = -1;
    if (!table || !read_guest(res + 0x38, &n, 2) || n < 1 || n > 512) return 0;
    for (int j = 0; j < n; j++) {
        char nm[32];
        if (!bone_name(table + (uint64_t)j * 0x58, nm)) continue;
        for (int i = 0; i < 127; i++)
            if (map[i] < 0 && !strcmp(nm, kLinkBones[i])) { map[i] = (int16_t)j, found++; break; }
    }
    return found;
}

// ---- TASK-179 (players' report: "While talking to NPCs players see each other twitching and aggressively nodding"): Link's
// pose as the game finishes it. His locals are written twice a frame (the animation job, then the bone controllers 0x289620:
// look IK on Head/Neck/Spine, foot and hand IK; PROP-010's gdb watches) and the send thread read them at any moment, so a sample
// taken between the two had no IK: in a talk the head flips between turned to the NPC (the Event look) and not (Fable
// fable-twitch/report.md). Now the world-calc hooks (coop_hooks.c, main+0x245964 / 0x43642c), where the locals are final and on
// the thread that wrote them, copy Link's 127 bones into a snapshot; the send thread uses it (game_player_skeleton when none came
// within POSE_STALE_MS).
#define POSE_STALE_MS 250
static volatile uint64_t g_pose_model, g_pose_loc, g_pose_res;   // Link's body model and its locals / skeleton resource (game thread)
static PlatMutex g_pose_lock = PLAT_MUTEX_INIT;
static uint8_t g_pose[127][0x60];
static uint64_t g_pose_at;   // plat_now_ms of the last capture (under g_pose_lock)
static volatile uint32_t g_pose_caps;
// The game thread, each tick: where Link's model and locals are (the path of game_player_skeleton), and his bone map.
void game_player_pose_note(void) {
    uint64_t actor = RT_V143 ? player_actor() : 0, unit = actor ? read_ptr(actor + 0x238) : 0, m = unit ? read_ptr(unit + 0x3e0) : 0,
             b = m ? read_ptr(m + 0x40) : 0, a = b ? read_ptr(b + 0xe8) : 0, sk = a ? read_ptr(a + 0x110) : 0,
             res = sk ? read_ptr(sk) : 0, loc = sk ? read_ptr(sk + 0x18) : 0;
    if (res && res != map_res) {   // the bone map is built by game_player_skeleton (by name); once per skeleton
        static uint8_t tmp[127][0x60];
        game_player_skeleton(tmp);
    }
    __atomic_store_n(&g_pose_loc, res == map_res ? loc : 0, __ATOMIC_RELAXED);
    __atomic_store_n(&g_pose_res, res, __ATOMIC_RELAXED);
    __atomic_store_n(&g_pose_model, res == map_res && loc ? m : 0, __ATOMIC_RELEASE);
}
// The world-calc hooks (job threads), for every model: Link's, just before its world matrices are made.
void game_player_pose_capture(uint64_t model) {
    if (!model || model != __atomic_load_n(&g_pose_model, __ATOMIC_ACQUIRE)) return;
    uint64_t loc = __atomic_load_n(&g_pose_loc, __ATOMIC_RELAXED);
    if (!loc || __atomic_load_n(&g_pose_res, __ATOMIC_RELAXED) != map_res) return;
    static uint8_t tmp[127][0x60];   // one writer: the hook for Link's model runs once a frame
    for (int i = 0; i < 127; i++) if (!read_guest(loc + (uint64_t)map[i] * 0x60, tmp[i], 0x60)) return;
    plat_mutex_lock(&g_pose_lock);
    memcpy(g_pose, tmp, sizeof g_pose), g_pose_at = plat_now_ms();
    plat_mutex_unlock(&g_pose_lock);
    __atomic_add_fetch(&g_pose_caps, 1, __ATOMIC_RELAXED);
}
// The send thread: Link's last finished pose (127), else 0 (none within POSE_STALE_MS: the caller reads directly).
int game_player_pose_snapshot(uint8_t out[127][0x60]) {
    int ok;
    plat_mutex_lock(&g_pose_lock);
    ok = g_pose_at && plat_now_ms() - g_pose_at <= POSE_STALE_MS;
    if (ok) memcpy(out, g_pose, sizeof g_pose);
    plat_mutex_unlock(&g_pose_lock);
    return ok ? 127 : 0;
}
uint32_t game_player_pose_captures(void) { return __atomic_load_n(&g_pose_caps, __ATOMIC_RELAXED); }
