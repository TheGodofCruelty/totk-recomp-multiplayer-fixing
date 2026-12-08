// Shared-world co-op (TotK Recomp Multiplayer, branch coop), 1.4.3, Linux and Windows. First step of milestone 1: the host's
// clock and nearby enemies reach the guest's game. Off unless TOTK_COOP is set:
//   TOTK_COOP=host:<port>          this game hosts; one guest may connect
//   TOTK_COOP=join:<addr>:<port>   this game joins a host
// In a session neither player's menus pause the world (coop_pause.c); TOTK_COOP_MENU_PAUSE=1 keeps the game's pause.
// Dying (Josh, DECISIONS.md 2026-11-24): no Game Over; the player who died comes back at the last save point with the
// hearts he had there, by the game's own map reload behind the loading screen (TOTK_COOP_DEATH, death_by_game_over);
// the world goes on for the other player. TOTK_COOP_GAME_OVER=1 keeps the game's own death.
// TOTK_COOP_DELETE=@<seconds> deletes that test enemy so long after its spawn (actor_delete); <actor>@<world seconds>
// deletes the actor of that name nearest Link then.
// Test switches (host): TOTK_COOP_SPAWN=<actor>@<seconds>[~<metres>] asks for that actor in front of Link (@g<seconds>:
// that long after the guest connects);
// TOTK_COOP_BLOOD=@<world seconds> makes it 23:40 before a Blood Moon.
// Test switch (either side): TOTK_COOP_KILL_SELF=@<world s>[,<world s>...] kills this game's Link then by the game's own
// damage (kill_self_tick, TASK-034), so death tests (the reload, copies let go) can choose the moment.
// TOTK_COOP_WEATHER=<0-8>@<world seconds> sets this climate's weather (coop_weather.c); =s@<s> sets this game's sun-shower
// flag instead (TASK-133: a clear block of a plain climate shows rain in sunshine, 8, until the game's own lottery clears it).
// TOTK_COOP_SHIFT=<seconds>@<world seconds> moves the host's clock on (to see the guest follow).
// Test switch (either side): TOTK_COOP_TP=<x>,<y>,<z>@<world seconds>[~<hold s>] puts Link there (his physics body slots, below,
// written for 1 s).
// Test switch (either side): TOTK_COOP_MAP_SEND_ALL=1 sends this game's objects (and, on the host, passes on the others') to
// players in other maps too, as a build without TASK-019 does, so the receiver's drop of other-map lines can be tested.
// Test switch (host, alone): TOTK_COOP_GHOST=<metres>@<world seconds>[^<metres up>] pretends another player stands that far ahead of Link
// and logs the spawned enemy every second (coop_target.c); with a real guest the same is logged.
// Both sides log Link's position every 5 s ("coop: Link at").
// Each game also sends its own Link 20 times a second, drawn in the other as a figure (coop_player.c).
// Enemy life is the host's: it rides on the E lines, and damage the guest deals to its copy goes back as H lines.
//
// Engine facts (docs/notes/engine-hooks.md of the project's docs, runs 1-5 of 2026-11-21, confirmed there):
//   actors   [[main+0x3ad7450]+0xf0]+0x170 heads an intrusive list of every live actor, node at actor+0x188 (next at
//            +0); name [actor+0x218], position actor+0x2b4 (3 floats), rotation actor+0x2c0 (3x3 row-major)
//   spawn    engine::actor::ActorMgr::requestCreateActorAsync main+0x599670, called on a guest thread between frames
//            (adapted from the arnaldolima1 fork's actor_spawn.c, MIT, itself after MacNativeGames' NativeTOTK)
//   clock    a float of seconds since midnight in the environment object; the int 24 bytes on counts 3-hour
//            (weather) blocks and the float 28 bytes on is the seconds into the block. No fixed path to it is known,
//            so it is found by value once the GameData hour (Int 0x10bceeac) turns (clock_find below)
//   gamedata [main+0x3ad66b0]+8 is the bool table; the int table is 2 tables (0x60 each) on: 40-byte entries, value
//            at +28, an open-addressed (hash, entry) map (from the fork's game_flags.c, MIT)
#define _GNU_SOURCE 1
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>

#include "coop_net.h"   // TASK-150: the join socket on Linux and Windows

#include "cfg.h"
#include "coop_player.h"
#include "coop_relay.h"
#include "coop_break_reset.h"   // TASK-171: which staying breaks come back
#include "coop_target.h"
#include "coop_weather.h"
#include "host.h"
#include "coop_game.h"
#include "platform/platform.h"

static const uint64_t kMain = 0x7000000000ull;
enum {
    kActorMgr = 0x3ad7450,       // ActorMgr::sInstance (NativeTOTK via actor_spawn.c)
    kRequestCreate = 0x599670,   // ActorMgr::requestCreateActorAsync
    kRequestDelete = 0x63baa8,   // an actor's delete request (2026-11-23, engine-hooks.md "Deleting an actor")
    LONE_RANGE_M = 50,           // guest: its own enemies this close to the host's Link must match one of the host's
    kFlagsGlobal = 0x3ad66b0,    // GameData manager's bool table - 8 (game_flags.c)
    LIST_NODE = 0x188, NAME_AT = 0x218, POS_AT = 0x2b4, ROT_AT = 0x2c0,
    HOUR_HASH = 0x10bceeac,      // GameData Int: hour of day (run 1)
    BLOCK_AT = 24, BLOCKTIME_AT = 28,   // from the clock float (run 5)
    ENEMY_RANGE_M = 60,          // the host sends enemies this close to its Link
    MAX_MIRROR = 64,
    // guest: a host enemy is bound or spawned only while the guest's own Link is this close to it. Test 18 spawned
    // mirrors 4,700 m away, far outside the guest's loaded area. 100 m = ENEMY_RANGE_M plus room to walk into a fight.
    MIRROR_NEAR_M = 100,
    MIRROR_FAR_M = 150,          // a mirror the guest spawned itself is deleted when its Link is this far (hysteresis)
    CLOCK_SLACK_S = 30,          // in-game seconds the guest's clock may stray from the host's before it is set
};
#define CLOCK_RATE 60.0          // in-game seconds per real second (one in-game hour a real minute, run 1)
static const uint32_t kSpawnEntry[7] = {0xa9ba7bfd, 0xa9016ffc, 0x910003fd, 0xa90267fa, 0xa9035ff8, 0xa90457f6, 0xa9054ff4};
// stp x29,x30,[sp,#-80]!; str x25,[sp,#16]; stp x24,x23,[sp,#32]; stp x22,x21,[sp,#48]; stp x20,x19,[sp,#64]; mov x29,sp;
// ldr w8,[x0,#0x24] (the lifted f_700063baa8)
static const uint32_t kDeleteEntry[7] = {0xa9bb7bfd, 0xf9000bf9, 0xa9025ff8, 0xa90357f6, 0xa9044ff4, 0x910003fd, 0xb9402408};

static int rd(uint64_t a, void *out, size_t n) { return a && plat_mem_read(a, out, n); }
static int rd64(uint64_t a, uint64_t *v) { return rd(a, v, 8); }
static int plausible(uint64_t p) { return p >= 0x10000000ull && p < (1ull << 39) && !(p & 7); }
static double now_s(void) { return (double)frame_step_world_us() / 1e6; }

static void wr(uint64_t a, const void *v, size_t n) {
    mem_thaw(a, n);   // the runtime write-protects quiet regions (host.h)
    memcpy((void *)(uintptr_t)a, v, n);
}

// ---- actors

static int actor_name(uint64_t actor, char out[48]) {
    uint64_t s = 0;
    if (!plausible(actor) || !rd64(actor + NAME_AT, &s) || !s || s >= (1ull << 39) || !rd(s, out, 47)) return 0;
    out[47] = 0;
    int n = 0;
    while (out[n] >= 0x20 && out[n] < 0x7f) n++;
    return !out[n] && n >= 3;
}

// Each live actor, newest first, until fn returns nonzero. Returns the actor fn stopped at, or 0.
static int g_walk_nodes_max;   // TASK-132: the most actors a full walk went through since the last stutter line
static uint64_t each_actor(int (*fn)(uint64_t actor, const char *name, void *ctx), void *ctx) {
    uint64_t mgr = 0, holder = 0, node = 0;
    if (!rd64(kMain + kActorMgr, &mgr) || !rd64(mgr + 0xf0, &holder) || !rd64(holder + 0x170, &node)) return 0;
    uint64_t first = node;
    char nm[48];
    int n = 0;
    uint64_t hit = 0;
    for (; n < 20000 && plausible(node); n++) {
        uint64_t a = node - LIST_NODE;
        if (actor_name(a, nm) && fn(a, nm, ctx)) { hit = a; break; }
        uint64_t next = 0;
        if (!rd64(node, &next) || next == first) break;
        node = next;
    }
    if (!hit && n > g_walk_nodes_max) g_walk_nodes_max = n;   // TASK-132: the longest full walk (stutter report)
    return hit;
}

static int is_player(uint64_t a, const char *name, void *ctx) {
    (void)a, (void)ctx;
    return !strcmp(name, "Player");
}
static int is_actor(uint64_t a, const char *name, void *ctx) {
    (void)name;
    return a == *(const uint64_t *)ctx;
}
static int is_named(uint64_t a, const char *name, void *ctx) {
    (void)a;
    return !strcmp(name, (const char *)ctx);
}
static uint64_t g_player;
uint64_t coop_link_actor(void);   // coop_hooks.c (the character-model cutscene retarget)
static uint64_t player_actor(void) {
    char nm[48];
    if (g_player && actor_name(g_player, nm) && !strcmp(nm, "Player")) return g_player;
    return g_player = each_actor(is_player, NULL);
}
uint64_t coop_link_actor(void) { return player_actor(); }

// Moves an actor: its own position, and the physics copies found by the paths probe (2026-11-21, Link and a Moblin
// alike): [[actor+0x70]+0x138] and [[actor+0x70]+0x148] each hold a Matrix34 at +0x150 (translation floats at +0x15c,
// +0x16c, +0x17c). A copy is written only while it still equals the actor's position, so a wrong pointer is left alone.
enum { PHYS_AT = 0x70, MTX_X = 0x15c };
static const int kBodyAt[2] = {0x138, 0x148};
static int place(uint64_t actor, const float to[3]) {
    float me[3];
    uint64_t phys = 0;
    int n = 0;
    if (!rd(actor + POS_AT, me, 12)) return 0;
    if (rd64(actor + PHYS_AT, &phys) && plausible(phys))
        for (int i = 0; i < 2; i++) {
            uint64_t body = 0;
            float m[9], col[3];
            if (!rd64(phys + kBodyAt[i], &body) || !plausible(body) || !rd(body + MTX_X, m, 36)) continue;
            col[0] = m[0], col[1] = m[4], col[2] = m[8];
            float dx = col[0] - me[0], dy = col[1] - me[1], dz = col[2] - me[2];
            if (!(dx * dx + dy * dy + dz * dz < 1.0f)) continue;   // within a metre: the body may be a frame ahead
            for (int k = 0; k < 3; k++) wr(body + MTX_X + 16 * k, &to[k], 4);
            n++;
        }
    wr(actor + POS_AT, to, 12);
    return n;
}

// Physics bodies: the real state (2026-11-22, engine-hooks.md "Physics body slots", confirmed for Link and a Moblin).
// The physics world keeps its bodies in an array of 0x80-byte slots at [[[main+0x3a27be0]+0x148]+0x150] (found by a
// reverse pointer search; the same array is reached from 8 other statics). In a slot, the orientation is a quaternion
// (x, y, z, w floats) at +0 and the position three doubles at +0x10. The physics step (f_7002a3d9f8; the writer is
// f_70012d64c0) moves them, and the actor's position and matrices are made from them each frame, so writing a slot
// moves the actor for good. A slot is found by position: doubles within 0.1 m of the actor's x and z and 0-2 m above
// it (Link's capsule centre is 0.9 m up and he has two such bodies; a Moblin's is level with it).
enum { kBodyRoot = 0x3a27be0, BODY_P1 = 0x148, BODY_P2 = 0x150, BODY_SLOT = 0x80, BODY_POS = 0x10,
       BODY_SLOTS = 0x1800,   // the array's capacity (0x1800 in the word before its pointer)
       MAX_BODY = 2 };
typedef struct {
    uint64_t actor;           // what the slots were found for
    int n, slot[MAX_BODY];
    double off[MAX_BODY][3];  // slot position - actor position
    int qmode;                // 0 don't write the quaternion; 1 from the matrix as stored; 2 from its transpose
    // objects (body_find_near): the body turns with the actor around the actor's place (coop-tests 119)
    int near, t;              // t: the actor's matrix taken transposed (the convention whose quaternion fits the body's)
    double loc[3];            // the body's centre in the actor's own frame
    int turn;                 // write the body's rotation too (a lone object, or a part of a build sent as a whole)
    float rel[4];             // the body's rotation relative to the actor's: conj(q(actor)) * q(body)
    double wrote[3];          // where body_place last put the body's centre (wrote_ok): a fast mover's slot is judged by
    int wrote_ok;             // that, not by the actor's place (Saito's J-031 rk1/rk2: a flying rocket's copy lost its slot)
} Body;

static uint64_t body_array(void) {
    uint64_t a = 0, b = 0, arr = 0;
    if (!rd64(kMain + kBodyRoot, &a) || !plausible(a) || !rd64(a + BODY_P1, &b) || !plausible(b) ||
        !rd64(b + BODY_P2, &arr) || !plausible(arr))
        return 0;
    return arr;
}

// quaternion (x, y, z, w) from a row-major 3x3 rotation; transposed if t
static void mat_quat(const float r[9], int t, float q[4]) {
    float m[9];
    for (int i = 0; i < 9; i++) m[i] = t ? r[(i % 3) * 3 + i / 3] : r[i];
    float tr = m[0] + m[4] + m[8];
    if (tr > 0) {
        float s = sqrtf(tr + 1) * 2;
        q[3] = s / 4, q[0] = (m[7] - m[5]) / s, q[1] = (m[2] - m[6]) / s, q[2] = (m[3] - m[1]) / s;
    } else if (m[0] > m[4] && m[0] > m[8]) {
        float s = sqrtf(1 + m[0] - m[4] - m[8]) * 2;
        q[3] = (m[7] - m[5]) / s, q[0] = s / 4, q[1] = (m[1] + m[3]) / s, q[2] = (m[2] + m[6]) / s;
    } else if (m[4] > m[8]) {
        float s = sqrtf(1 + m[4] - m[0] - m[8]) * 2;
        q[3] = (m[2] - m[6]) / s, q[0] = (m[1] + m[3]) / s, q[1] = s / 4, q[2] = (m[5] + m[7]) / s;
    } else {
        float s = sqrtf(1 + m[8] - m[0] - m[4]) * 2;
        q[3] = (m[3] - m[1]) / s, q[0] = (m[2] + m[6]) / s, q[1] = (m[5] + m[7]) / s, q[2] = s / 4;
    }
}
static float quat_diff(const float a[4], const float b[4]) {   // 0 when the same rotation (q and -q are)
    float d = 0, s = 0;
    for (int i = 0; i < 4; i++) d += fabsf(a[i] - b[i]), s += fabsf(a[i] + b[i]);
    return d < s ? d : s;
}

static void quat_mul(const float a[4], const float b[4], float o[4]) {   // a * b, (x, y, z, w)
    float x = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
    float y = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
    float z = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
    float w = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
    o[0] = x, o[1] = y, o[2] = z, o[3] = w;
}

static void mat_apply(const float r[9], int t, const double v[3], double o[3], int inverse) {   // M v or M^T v
    for (int i = 0; i < 3; i++) {
        double acc = 0;
        for (int j = 0; j < 3; j++) {
            int row = inverse ? j : i, col = inverse ? i : j;
            acc += (t ? r[col * 3 + row] : r[row * 3 + col]) * v[j];
        }
        o[i] = acc;
    }
}

static uint8_t g_body_buf[BODY_SLOTS * BODY_SLOT];
// A body not found: logged at most once per thing every BODY_MISS_LOG_S, with how many misses the line stands for
// (TASK-035: 24k "no slot" lines in one play-test session; the guest's Flux Construct copy repeats one too). A small table
// of the last things, the oldest entry reused. 1 when this miss is to be logged, *n the misses it stands for.
#define BODY_MISS_LOG_S 5
#define COOP_PHYS_MS 16   // PROP-005: the send loops and the object tick, ~60 a second (Saito: "it was a bit stuttery"; was COOP_SEND_MS 50)
static int body_miss_log(uint64_t actor, unsigned *n) {
    enum { NMISS = 16 };
    static struct { uint64_t a; uint64_t at_ms; unsigned n; } miss[NMISS];   // the callers hold g_lock or run alone
    uint64_t now = plat_now_ms();
    int k = 0, old = 0;
    while (k < NMISS && miss[k].a != actor) k++;
    if (k == NMISS) {
        for (int i = 1; i < NMISS; i++)
            if (miss[i].at_ms < miss[old].at_ms) old = i;
        k = old, miss[k].a = actor, miss[k].at_ms = 0, miss[k].n = 0;
    }
    miss[k].n++;
    if (now - miss[k].at_ms < BODY_MISS_LOG_S * 1000) return 0;
    *n = miss[k].n, miss[k].at_ms = now, miss[k].n = 0;
    return 1;
}

// Enemies made of many physics bodies (coop-tests 163: a Soldier Construct 32-34 slots, a Golem 52; a Bokoblin or a Chuchu
// 1-2). Their parts float above the feet, so the plain search below can take a part (1.3 m up, its rotation not the
// actor's) instead of the capsule and leave the capsule behind (TASK-039; the play test's guest: 82 "no slot found", 50 such
// picks). For these only the capsule counts: a slot exactly at the actor's place whose rotation is the actor's.
static const char *const kMultiBody[] = {"Enemy_Zonau_Robot_", "Enemy_Zonau_Golem_"};
static int multi_body(const char *name) {
    for (size_t i = 0; i < sizeof kMultiBody / sizeof *kMultiBody; i++)
        if (!strncmp(name, kMultiBody[i], strlen(kMultiBody[i]))) return 1;
    return 0;
}
#define CAPSULE_EXACT_M 0.05   // the capsule's centre is the actor's place (0.00 m in every coop-tests 163 body log)
// Finds the actor's body slots. Returns how many (0 = none; then nothing is written). `what` is the actor's name for an
// enemy (a multi-body kind takes its capsule only), else a label for the log.
static int body_find(uint64_t actor, Body *b, const char *what) {
    memset(b, 0, sizeof *b);
    uint64_t arr = body_array();
    float p[3], r[9];
    if (!arr || !rd(actor + POS_AT, p, 12) || !rd(actor + ROT_AT, r, 36) || !rd(arr, g_body_buf, sizeof g_body_buf))
        return 0;
    int multi = multi_body(what);
    float rq[2][4];
    mat_quat(r, 0, rq[0]), mat_quat(r, 1, rq[1]);
    for (int i = 0; i < BODY_SLOTS && b->n < MAX_BODY; i++) {
        double s[3];
        memcpy(s, g_body_buf + (size_t)i * BODY_SLOT + BODY_POS, 24);
        double dx = s[0] - p[0], dy = s[1] - p[1], dz = s[2] - p[2];
        if (!(fabs(dx) < 0.1 && fabs(dz) < 0.1 && dy > -0.1 && dy < 2.0)) continue;
        if (multi) {   // the capsule only: at the actor's place, turned as the actor
            float q[4];
            memcpy(q, g_body_buf + (size_t)i * BODY_SLOT, 16);
            if (!(fabs(dx) < CAPSULE_EXACT_M && fabs(dy) < CAPSULE_EXACT_M && fabs(dz) < CAPSULE_EXACT_M) ||
                !(quat_diff(q, rq[0]) < 0.05f || quat_diff(q, rq[1]) < 0.05f))
                continue;
        }
        b->slot[b->n] = i, b->off[b->n][0] = dx, b->off[b->n][1] = dy, b->off[b->n][2] = dz, b->n++;
    }
    if (b->n) {
        b->actor = actor;
        // write the quaternion only if the slot's matches the actor's own rotation one way or the other
        float have[4], q0[4], q1[4];
        memcpy(have, g_body_buf + (size_t)b->slot[0] * BODY_SLOT, 16);
        mat_quat(r, 0, q0), mat_quat(r, 1, q1);
        float d0 = quat_diff(have, q0), d1 = quat_diff(have, q1);
        b->qmode = d0 < 0.05f ? 1 : d1 < 0.05f ? 2 : 0;
        rt_log("coop: body: %s %#llx: %d slot(s), first %d %.2f m up; quaternion %.3f %.3f %.3f %.3f (%s)%s", what,
               (unsigned long long)actor, b->n, b->slot[0], b->off[0][1], have[0], have[1], have[2], have[3],
               b->qmode == 1 ? "matches the rotation" : b->qmode == 2 ? "matches the rotation transposed" : "no match: not written",
               multi ? " (the capsule: a multi-body kind)" : "");
    } else {
        unsigned n;
        if (body_miss_log(actor, &n))
            rt_log("coop: body: %s %#llx: no %s found near %.1f %.1f %.1f (%u time(s) since the last line)", what,
                   (unsigned long long)actor, multi ? "capsule" : "slot", p[0], p[1], p[2], n);
    }
    return b->n;
}

// An object's body (coop-tests 118): its centre need not sit over the actor's place as a capsule's does (a rocket's
// didn't), so the nearest slot within `radius` metres either way; no quaternion written (qmode 0). `pre` (a copy we
// spawned: the slots' centres just before the spawn) leaves out every slot that was already there, unmoved: the
// nearest slot can be a neighbour's (Saito's J-031 pair run: a fan's copy took the cart board's body 0.9 m away).
// The slot of an actor's main rigid body, by the game's own ids (TASK-044; Fable static read 2026-11-27, scratchpad fable-slot/):
// rb = main+0x2b49040(actor) ([[[actor+0x228]+0x50]+0x20]+0x150); body handle [rb+0x70], id u64 [h+8] (-1 none, index = id &
// 0xffffff); world W = [[[[main+0x3ad27c8]+0xc8] + 0xc0 + 8*bit5([rb+0x68])] + 0xe0] (found live 2026-11-27, worldfind.py:
// [W+0x150] is body_array(), and every trunk's record points back to its rb; the static read had it one load deeper and
// +0xe0 as an offset); body record [W+0x38] + index*0xC0
// ([body+0xB8] = rb back); motion id u32 [body+0x80]; slot = [W+0x150] + mid*0x80 (the 0x80-byte slots are Havok motions: their
// position is the centre of mass, which for a 6 m log is far from the actor's origin, so the position search below missed it:
// s44logsf "no slot within 1.5 m"). -1: not found this way (no body, motion 0 = static, another world than body_array()).
static int body_slot_of(uint64_t actor, uint64_t arr) {
    uint64_t comps = 0, pc = 0, body = 0, rb = 0, h = 0, id = 0, g = 0, w1 = 0, W = 0, bodies = 0, motions = 0, back = 0;
    uint32_t fl = 0, mid = 0;
    if (!rd(actor + 0x228, &comps, 8) || !comps || !rd(comps + 0x50, &pc, 8) || !pc || !rd(pc + 0x20, &body, 8) || !body ||
        !rd(body + 0x150, &rb, 8) || !rb || !rd(rb + 0x70, &h, 8) || !h || !rd(h + 8, &id, 8) || id == ~0ull || !rd(rb + 0x68, &fl, 4) ||
        !rd(0x7003ad27c8ull, &g, 8) || !g || !rd(g + 0xc8, &w1, 8) || !w1 ||
        !rd(w1 + 0xc0 + 8 * ((fl >> 5) & 1), &W, 8) || !W || !rd(W + 0xe0, &W, 8) || !W)
        return -1;
    uint64_t rec;
    if (!rd(W + 0x38, &bodies, 8) || !bodies || !rd(W + 0x150, &motions, 8) || motions != arr) return -1;
    rec = bodies + (id & 0xffffff) * 0xC0;
    if (!rd(rec + 0xB8, &back, 8) || back != rb || !rd(rec + 0x80, &mid, 4) || !mid || mid >= BODY_SLOTS) return -1;
    return (int)mid;
}
static int body_find_near(uint64_t actor, Body *b, const char *what, double radius, const double *pre) {
    memset(b, 0, sizeof *b);
    uint64_t arr = body_array();
    float p[3];
    if (!arr || !rd(actor + POS_AT, p, 12) || !rd(arr, g_body_buf, sizeof g_body_buf)) return 0;
    double best = radius * radius;
    int bi = body_slot_of(actor, arr);   // the game's own link first; the position search for actors it doesn't cover
    if (bi >= 0) {
        double s0[3];
        memcpy(s0, g_body_buf + (size_t)bi * BODY_SLOT + BODY_POS, 24);
        best = (s0[0] - p[0]) * (s0[0] - p[0]) + (s0[1] - p[1]) * (s0[1] - p[1]) + (s0[2] - p[2]) * (s0[2] - p[2]);
        static int said;
        if (said++ < 20) rt_log("coop: body: %s %#llx: slot %d from its rigid body (centre %.2f m from the actor)", what, (unsigned long long)actor, bi, sqrt(best));
    }
    int by_id = bi >= 0;
    for (int i = 0; i < BODY_SLOTS && !by_id; i++) {   // the nearest slot (only when the id path found none)
        double s[3];
        memcpy(s, g_body_buf + (size_t)i * BODY_SLOT + BODY_POS, 24);
        double d = (s[0] - p[0]) * (s[0] - p[0]) + (s[1] - p[1]) * (s[1] - p[1]) + (s[2] - p[2]) * (s[2] - p[2]);
        if (pre) {
            const double *q = pre + (size_t)i * 3;
            if ((s[0] - q[0]) * (s[0] - q[0]) + (s[1] - q[1]) * (s[1] - q[1]) + (s[2] - q[2]) * (s[2] - q[2]) < 0.02 * 0.02) continue;
        }
        if (d < best) best = d, bi = i;
    }
    if (bi < 0) {
        unsigned n;
        if (body_miss_log(actor, &n))
            rt_log("coop: body: %s %#llx: no slot within %.1f m of %.1f %.1f %.1f (%u time(s) since the last line)", what,
                   (unsigned long long)actor, radius, p[0], p[1], p[2], n);
        return 0;
    }
    double s[3];
    memcpy(s, g_body_buf + (size_t)bi * BODY_SLOT + BODY_POS, 24);
    b->actor = actor, b->n = 1, b->slot[0] = bi, b->off[0][0] = s[0] - p[0], b->off[0][1] = s[1] - p[1], b->off[0][2] = s[2] - p[2];
    float r[9], qb[4], qa[2][4];
    if (rd(actor + ROT_AT, r, 36)) {   // the convention closest to the body's own rotation; the offset in the actor's frame
        memcpy(qb, g_body_buf + (size_t)bi * BODY_SLOT, 16);
        mat_quat(r, 0, qa[0]), mat_quat(r, 1, qa[1]);
        b->t = quat_diff(qa[1], qb) < quat_diff(qa[0], qb);
        float inv[4] = {-qa[b->t][0], -qa[b->t][1], -qa[b->t][2], qa[b->t][3]};
        quat_mul(inv, qb, b->rel);
        mat_apply(r, b->t, b->off[0], b->loc, 1);
        b->near = 1;
    }
    rt_log("coop: body: %s %#llx: slot %d, %.2f m off (%.2f %.2f %.2f)", what, (unsigned long long)actor, bi, sqrt(best), b->off[0][0],
           b->off[0][1], b->off[0][2]);
    return 1;
}

// Puts the actor's bodies at `to` (and turns them to `rot` if given). Returns 0 if its slots look wrong now (freed or
// reused: more than 10 m from where the actor is): find them again.
static int body_place(Body *b, const float to[3], const float rot[9]) {
    uint64_t arr = body_array();
    float p[3];
    if (!arr || !b->n || !rd(b->actor + POS_AT, p, 12)) return 0;
    if (b->near && rot) {   // an object: the body's centre and rotation turned with the actor's new rotation
        uint64_t s = arr + (uint64_t)b->slot[0] * BODY_SLOT;
        double cur[3], d[3];
        if (!rd(s + BODY_POS, cur, 24)) return 0;
        double dx = cur[0] - p[0], dy = cur[1] - p[1], dz = cur[2] - p[2], lim = 100;
        if (b->wrote_ok)   // ours if it's near where we put it last (it may have drifted on its own since): 50 m
            dx = cur[0] - b->wrote[0], dy = cur[1] - b->wrote[1], dz = cur[2] - b->wrote[2], lim = 2500;
        if (!(dx * dx + dy * dy + dz * dz < lim)) return 0;   // freed or reused: found again (the frame kept, below)
        mat_apply(rot, b->t, b->loc, d, 0);
        double v[3] = {to[0] + d[0], to[1] + d[1], to[2] + d[2]};
        float qa[4], q[4];
        mat_quat(rot, b->t, qa);
        quat_mul(qa, b->rel, q);
        wr(s + BODY_POS, v, 24);
        memcpy(b->wrote, v, sizeof b->wrote), b->wrote_ok = 1;
        // its velocities (slot +0x30..+0x47, Saito's J-026 settle rerun) zeroed: a placed copy carries no motion of its
        // own, so it neither drifts between placements nor settles differently once the last pose has come
        // Its velocities zeroed (TOTK_COOP_ZERO_VEL=0 leaves them): a falling plank's slot (coop-tests 138) has the linear
        // velocity at +0x60 (x y z floats), the angular at +0x70, and the same six again at +0x28..+0x3f; +0x40/+0x44
        // are constants (zeroing them made a resting copy slide away: the first try, +0x30..+0x47)
        static int zero_vel = -1;
        if (zero_vel < 0) zero_vel = !(cfg_get("TOTK_COOP_ZERO_VEL") && !strcmp(cfg_get("TOTK_COOP_ZERO_VEL"), "0"));
        static const uint8_t zero[0x18];
        if (zero_vel) wr(s + 0x28, zero, 0x18), wr(s + 0x60, zero, 0xc), wr(s + 0x70, zero, 0xc);
        // The body's rotation: only for a lone object or a part of a build whose parts all come (b->turn). Forcing one
        // part of a glued build tears it apart (Saito's J-027; coop-tests 119: a rocket glued to its platform vanished).
        if (b->turn) wr(s, q, 16);
        return 1;
    }
    float q[4];
    if (rot && b->qmode) mat_quat(rot, b->qmode == 2, q);
    for (int k = 0; k < b->n; k++) {
        uint64_t s = arr + (uint64_t)b->slot[k] * BODY_SLOT;
        double cur[3];
        if (!rd(s + BODY_POS, cur, 24)) return 0;
        double dx = cur[0] - p[0] - b->off[k][0], dz = cur[2] - p[2] - b->off[k][2], lim = 100;
        if (k == 0 && b->wrote_ok)   // ours if near where we put it last (as objects, J-031): the copy's own AI may carry it
            dx = cur[0] - b->wrote[0], dz = cur[2] - b->wrote[2], lim = 2500;   // far between writes (ai46k: a Construct core lost its slot, then drifted 18 m)
        if (!(dx * dx + dz * dz < lim)) {
            static double said;   // TASK-039: why a held slot is let go (once a second)
            if (now_s() - said > 1)
                said = now_s(), rt_log("coop: body: %#llx slot %d let go: slot %.1f %.1f %.1f, actor %.1f %.1f %.1f, to %.1f %.1f %.1f",
                                       (unsigned long long)b->actor, b->slot[k], cur[0], cur[1], cur[2], p[0], p[1], p[2], to[0], to[1], to[2]);
            return 0;
        }
        double v[3] = {to[0] + b->off[k][0], to[1] + b->off[k][1], to[2] + b->off[k][2]};
        wr(s + BODY_POS, v, 24);
        if (k == 0) memcpy(b->wrote, v, sizeof b->wrote), b->wrote_ok = 1;
        if (rot && b->qmode) wr(s, q, 16);
    }
    return 1;
}

// Enemy life (2026-11-22, engine-hooks.md "Enemy life", confirmed with a blue Moblin): an int at
// [[actor+0x600]+0x250]+0x88, 144 -> 112 -> 80 -> 48 -> 16 -> 0 under 32-damage hits. The health bar's percentage
// [[actor+0x410]+0x3d8]+0x3a0 follows it (72 written -> 50 %), and writing 0 kills the enemy (it dissolves and drops
// its loot). Returns the int's address, or 0.
enum { LIFE_P1 = 0x600, LIFE_P2 = 0x250, LIFE_AT = 0x88, LIFE_MAX = 1000000 };
// The game's own route (Fable static read, TASK-046 / coop-tests 184): the Life component L = [[actor+0x228]+0x2f8] (getter
// main+0x4f8d78) holds pointers to small counters {vtable, int at +8}: [L+0x1830] life, [L+0x1838] max (the QueryActorLife node
// main+0x25c0da4 reads it this way). The old path above held for the Moblin by chance and fails for a Flux Construct ("host
// life -1"), whose life is on its core actor (MaxLife 360; its CoreBlock is invincible and forwards hits). Tried first.
enum { LIFE_COMP = 0x2f8, LIFE_CTR = 0x1830, LIFE_CTR_VAL = 8 };
static uint64_t life_addr_game(uint64_t actor) {
    uint64_t comps = 0, l = 0, ctr = 0;
    int32_t v;
    if (!rd64(actor + 0x228, &comps) || !plausible(comps) || !rd64(comps + LIFE_COMP, &l) || !plausible(l) ||
        !rd64(l + LIFE_CTR, &ctr) || !plausible(ctr) || !rd(ctr + LIFE_CTR_VAL, &v, 4) || v < 0 || v > LIFE_MAX)
        return 0;
    return ctr + LIFE_CTR_VAL;
}
static uint64_t life_addr(uint64_t actor) {
    uint64_t g = life_addr_game(actor);
    if (g) return g;
    uint64_t a = 0, b = 0;
    int32_t v;
    if (!rd64(actor + LIFE_P1, &a) || !plausible(a) || !rd64(a + LIFE_P2, &b) || !plausible(b) ||
        !rd(b + LIFE_AT, &v, 4) || v < 0 || v > LIFE_MAX)
        return 0;
    return b + LIFE_AT;
}
static int life_get(uint64_t actor) {
    uint64_t a = life_addr(actor);
    int32_t v;
    return a && rd(a, &v, 4) ? v : -1;
}

// ---- GameData ints (game_flags.c's layout, read without a cache)

static int gd_int(uint32_t hash, int32_t *value) {
    uint64_t p = 0, w[5];
    if (!rd64(kMain + kFlagsGlobal, &p) || !p || !rd(p + 8 + 2 * 0x60, w, sizeof w)) return 0;
    uint32_t count = (uint32_t)w[1], cap = (uint32_t)(w[4] >> 32);
    if (!count || !cap || cap > 1000000) return 0;
    for (uint32_t i = 0, s = hash % cap; i < cap; i++, s = s + 1 == cap ? 0 : s + 1) {
        uint32_t pair[2];
        if (!rd(w[3] + 8ull * s, pair, 8) || !pair[1]) return 0;
        if (pair[0] == hash) return pair[1] < count && rd(w[2] + 40ull * pair[1] + 28, value, 4);
    }
    return 0;
}

// ---- the clock: found by value (engine-hooks.md runs 2-5). At the moment the GameData hour turns to h >= 1, floats
// within 3 s of h:00 + the time since are kept; after 20 s and 40 s only those that advanced 60 per second stay. The
// master is the survivor whose +28 (seconds into the 3-hour block) is below 10800 and advanced the same way.

typedef struct { uint64_t lo, hi; } Region;
static Region g_regions[4096];
static int g_nregions;
enum { CHUNK = 1 << 20, MAX_CAND = 8 << 20 };
static char g_chunk[CHUNK];
static volatile uint64_t g_clock;   // the master clock float's address, 0 until found

static void read_regions(void) {
#ifdef _WIN32   // TASK-150: the same filter over the committed read-write regions VirtualQuery lists
    g_nregions = 0;
    MEMORY_BASIC_INFORMATION mb;
    for (uint64_t at = 0x10000000ull; at < (1ull << 39) && g_nregions < 4096; at += mb.RegionSize) {
        if (!VirtualQuery((void *)(uintptr_t)at, &mb, sizeof mb) || !mb.RegionSize) break;
        uint64_t lo = (uint64_t)(uintptr_t)mb.BaseAddress, hi = lo + mb.RegionSize;
        at = lo;
        if (mb.State != MEM_COMMIT || (mb.Protect & (PAGE_GUARD | PAGE_NOACCESS)) ||
            !(mb.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE | PAGE_WRITECOPY)))
            continue;
        if (hi > (1ull << 39) || hi - lo > (8ull << 30)) continue;
        g_regions[g_nregions++] = (Region){lo, hi};
    }
    return;
#endif
    FILE *f = fopen("/proc/self/maps", "r");
    char line[512];
    g_nregions = 0;
    if (!f) return;
    while (fgets(line, sizeof line, f) && g_nregions < 4096) {
        unsigned long long lo, hi;
        char perm[8];
        if (sscanf(line, "%llx-%llx %7s", &lo, &hi, perm) != 3 || perm[0] != 'r' || perm[1] != 'w') continue;
        if (lo < 0x10000000ull || hi > (1ull << 39) || hi - lo > (8ull << 30)) continue;
        g_regions[g_nregions++] = (Region){lo, hi};
    }
    fclose(f);
}

static int clock_find_once(void) {
    int32_t h0 = -1, h = -1;
    while (!gd_int(HOUR_HASH, &h0)) plat_sleep_ms(500);
    for (;;) {
        plat_sleep_ms(50);
        if (gd_int(HOUR_HASH, &h) && h != h0) {
            if (h >= 1) break;
            h0 = h;
        }
    }
    int64_t edge = frame_step_world_us();
    while (frame_step_world_us() < edge + 2000000) plat_sleep_ms(20);
    uint64_t *cand = malloc((size_t)MAX_CAND * 8);
    float *last = malloc((size_t)MAX_CAND * 4), *block_last = malloc((size_t)MAX_CAND * 4);
    if (!cand || !last || !block_last) { rt_log("coop: clock: out of memory"); return 1; }
    read_regions();
    double t0 = (double)(frame_step_world_us() - edge) / 1e6;
    int n = 0;
    for (int r = 0; r < g_nregions && n < MAX_CAND; r++)
        for (uint64_t at = g_regions[r].lo; at < g_regions[r].hi && n < MAX_CAND; at += CHUNK) {
            uint64_t len = g_regions[r].hi - at < CHUNK ? g_regions[r].hi - at : CHUNK;
            if (!plat_mem_read(at, g_chunk, len)) continue;
            double want = h * 3600.0 + t0 * 60.0;
            for (uint64_t o = 0; o + 4 <= len && n < MAX_CAND; o += 4) {
                float f;
                memcpy(&f, g_chunk + o, 4);
                if (f > want - 180 && f < want + 180) cand[n] = at + o, last[n++] = f;
            }
        }
    rt_log("coop: clock: hour %d; %d candidates", h, n);
    double tp = t0;
    for (int pass = 1; pass <= 2; pass++) {
        while (frame_step_world_us() < edge + (int64_t)(2 + 20 * pass) * 1000000) plat_sleep_ms(50);
        double tn = (double)(frame_step_world_us() - edge) / 1e6, want = (tn - tp) * 60.0;
        int k = 0;
        for (int i = 0; i < n; i++) {
            float f, b;
            if (!rd(cand[i], &f, 4) || fabs((f - last[i]) - want) > want * 0.1) continue;
            if (!rd(cand[i] + BLOCKTIME_AT, &b, 4)) b = -1;
            if (pass == 2 && !(b >= 0 && b < 10800 && fabs((b - block_last[i]) - want) <= want * 0.1)) continue;
            cand[k] = cand[i], last[k] = f, block_last[k++] = b;
        }
        n = k, tp = tn;
        rt_log("coop: clock: pass %d: %d left", pass, n);
    }
    if (n >= 1) {
        g_clock = cand[0];
        rt_log("coop: clock: master at %#llx%s", (unsigned long long)g_clock, n > 1 ? " (first of several)" : "");
    } else
        rt_log("coop: clock: not found; again at the next hour");
    free(cand), free(last), free(block_last);
    return n >= 1;
}

// The fixed path (2026-11-21, engine-hooks.md "A fixed path to the clock"): the clock's updater f_700068a970 is handed
// [[main+0x395dc20]]; its +0x98 points at the clock's object, the clock float at +0x28. Checked before use: the float
// must be a time of day agreeing with the GameData hour, and +28 a time into a 3-hour block.
enum { kEnvRoot = 0x395dc20, ENV_CLOCK_OBJ = 0x98, CLOCK_IN_OBJ = 0x28 };
static uint64_t clock_fixed(void) {
    uint64_t r = 0, root = 0, obj = 0;
    float secs, bt;
    int32_t h;
    if (!rd64(kMain + kEnvRoot, &r) || !plausible(r) || !rd64(r, &root) || !plausible(root) ||
        !rd64(root + ENV_CLOCK_OBJ, &obj) || !plausible(obj))
        return 0;
    uint64_t a = obj + CLOCK_IN_OBJ;
    if (!rd(a, &secs, 4) || !rd(a + BLOCKTIME_AT, &bt, 4) || !gd_int(HOUR_HASH, &h)) return 0;
    if (!(secs >= 0 && secs < 86400 && bt >= 0 && bt < 10800)) return 0;
    int dh = (int)(secs / 3600) - h;
    if (dh < 0) dh = -dh;
    return dh <= 1 || dh == 23 ? a : 0;
}

static void clock_find(void) {
    for (int i = 0; i < 20; i++, plat_sleep_ms(500)) {   // the GameData hour may not be up yet just after the load
        uint64_t a = clock_fixed();
        if (a) {
            g_clock = a;
            rt_log("coop: clock: master at %#llx (fixed path)", (unsigned long long)a);
            return;
        }
    }
    rt_log("coop: clock: the fixed path does not check out; searching by value");
    while (!clock_find_once()) {}
}

// The clock object's flags, 32 bytes before the clock float (engine-hooks.md "Blood Moon", confirmed 2026-11-23): 0x800 a Blood
// Moon comes at the next midnight, 0x200 it is happening (the cutscene; the clock stands at 0). TASK-111 (main.bin, static, the
// game's midnight function f_70021c84c0, run when the clock seconds pass 86400): with 0x800 on, the game starts the Blood Moon
// (0x200) if it may now, else sets 0x400 (put off); then it sets 0x800 for the next midnight when its own day count
// (clock object +0x7c, kept by its own timer, not by the clock seconds) is 6 or more. engine-hooks.md "Blood Moon: when".
enum { FLAGS_BEFORE = 32, F_BLOOD_DAY = 0x800, F_BLOOD_NOW = 0x200, F_BLOOD_LATER = 0x400 };
typedef struct { float secs, block_time; int32_t block; uint32_t flags; } Clock;
static int clock_read(Clock *c) {
    uint64_t a = g_clock;
    return a && rd(a - FLAGS_BEFORE, &c->flags, 4) && rd(a, &c->secs, 4) && rd(a + BLOCK_AT, &c->block, 4) && rd(a + BLOCKTIME_AT, &c->block_time, 4);
}

// ---- spawning (adapted from the fork's actor_spawn.c)

typedef struct {
    float position[3], rotation[9], scale[3];
    uint32_t pad_3c;
    const char *name;
    uint8_t b48[8], b50[4];
    uint32_t pad_54;
    void *blackboard, *blackboard_60, *parent, *dependent, *creator, *creator_rtti, *instance_heap;
    uint8_t transform_flags;   // 1 position, 2 rotation, 4 scale
    uint8_t pad_91[7];
} CreateArg;
_Static_assert(sizeof(CreateArg) == 0x98, "CreateArg is 0x98 bytes");
typedef struct { int32_t size; uint32_t pad; void *params; int32_t count; uint32_t pad2; uint8_t buffer[32][0xc8]; } BlackboardInit;
_Static_assert(sizeof(BlackboardInit) == 0x1918, "bb::InitInfo<32> is 0x1918 bytes");

static int spawn_w(Cpu *c, const char *name, const float pos[3], uint64_t *watch);
static int spawn(Cpu *c, const char *name, const float pos[3]) { return spawn_w(c, name, pos, NULL); }
// PROP-010 (Saito 2026-11-29: "bind by identity from the spawn itself"; Fable's static read of 0x599670): x3 is a CreateWatcher**
// slot (8 bytes, 0 on entry) that the call fills with a watcher; the watcher (+0 u32 state low 16 bits: 1/2 requested, 3 created,
// 4 failed with the code in the high 16; +8 the actor) gives exactly the actor this request built. watch_poll takes it.
static float g_spawn_scale = 1;   // PROP-010: the next spawn_w's scale (a fused part's), back to 1 after it
// PROP-010 (Fable 2026-11-29, the pouch drop 0x20a5108 / 0x20af624 and 0xaf100c): a weapon spawned with the blackboard string
// Equipment_Attachment = <material actor> builds and attaches its own fused part in its init (0xaab35c -> 0xaae1f8, link at
// comp+0xb0), at the game's own scale. The next spawn_w's material ("" none), back to "" after it.
static char g_spawn_attach[64];
// TASK-139: more blackboard values for the next spawn_w only (a horse copy's look: EquipmentUser_Accessory1/2/3 strings,
// OverwriteColorType/FootType/NatureType s32; Fable's read of the owned-horse spawn 0x1fbdb90). Entry types as the game's add
// helpers write them: 1 string (0x1fc2abc: value pointer at +0x98), 2 s32 (0xaf2b90: value at +0x98). Emptied after the spawn.
enum { SPAWN_BB_MAX = 8 };
typedef struct { int type; char key[40]; char str[64]; int32_t i; } SpawnBB;
static SpawnBB g_spawn_bb[SPAWN_BB_MAX];
static int g_spawn_nbb;
static void spawn_bb_str(const char *key, const char *val) {
    if (g_spawn_nbb >= SPAWN_BB_MAX || !val || !*val) return;
    SpawnBB *e = &g_spawn_bb[g_spawn_nbb++];
    e->type = 1, snprintf(e->key, sizeof e->key, "%s", key), snprintf(e->str, sizeof e->str, "%s", val);
}
static void spawn_bb_s32(const char *key, int32_t v) {
    if (g_spawn_nbb >= SPAWN_BB_MAX) return;
    SpawnBB *e = &g_spawn_bb[g_spawn_nbb++];
    e->type = 2, snprintf(e->key, sizeof e->key, "%s", key), e->i = v;
}
static int spawn_w(Cpu *c, const char *name, const float pos[3], uint64_t *watch) {
    uint32_t entry[7];
    uint64_t mgr = 0;
    if (!rd(kMain + kRequestCreate, entry, sizeof entry) || memcmp(entry, kSpawnEntry, sizeof entry)) {
        rt_log("coop: requestCreateActorAsync is not where 1.4.3 has it");
        g_spawn_nbb = 0;
        return -1;
    }
    if (!rd64(kMain + kActorMgr, &mgr) || !mgr) return g_spawn_nbb = 0, 0;
    static CreateArg arg;
    static BlackboardInit bb;
    static const char *name_ref;
    static char name_buf[64];
    memset(&arg, 0, sizeof arg), memset(&bb, 0, sizeof bb);
    memcpy(arg.position, pos, 12);
    arg.rotation[0] = arg.rotation[4] = arg.rotation[8] = 1;
    arg.scale[0] = arg.scale[1] = arg.scale[2] = g_spawn_scale > 0.01f ? g_spawn_scale : 1;
    g_spawn_scale = 1;
    arg.name = "";
    bb.size = 32, bb.params = bb.buffer;
    static char attach_val[64];
    if (g_spawn_attach[0]) {   // bb::InitInfo entry (0xc8): +0 type 1 string, +8 key -> +0x14 buffer, +0x10 key cap 0x80, +0x98 value
        uint8_t *e = bb.buffer[0];
        int32_t type = 1, cap = 0x80;
        char *key = (char *)e + 0x14;
        snprintf(attach_val, sizeof attach_val, "%s", g_spawn_attach);
        const char *val = attach_val;
        memcpy(e, &type, 4), memcpy(e + 8, &key, 8), memcpy(e + 0x10, &cap, 4), snprintf(key, 0x80, "Equipment_Attachment"), memcpy(e + 0x98, &val, 8);
        bb.count = 1;
        g_spawn_attach[0] = 0;
    }
    static SpawnBB held[SPAWN_BB_MAX];   // the values the entries point at (the request copies them; kept until the next spawn)
    memcpy(held, g_spawn_bb, sizeof held);
    for (int i = 0; i < g_spawn_nbb && bb.count < 32; i++) {   // TASK-139: the extra entries (same layout as above)
        uint8_t *e = bb.buffer[bb.count];
        int32_t type = held[i].type, cap = 0x80;
        char *key = (char *)e + 0x14;
        memcpy(e, &type, 4), memcpy(e + 8, &key, 8), memcpy(e + 0x10, &cap, 4), snprintf(key, 0x80, "%s", held[i].key);
        if (type == 1) { const char *val = held[i].str; memcpy(e + 0x98, &val, 8); }
        else memcpy(e + 0x98, &held[i].i, 4);
        bb.count++;
    }
    g_spawn_nbb = 0;
    arg.blackboard = &bb;
    arg.transform_flags = 1 | 2 | 4;
    snprintf(name_buf, sizeof name_buf, "%s", name);
    name_ref = name_buf;
    static uint32_t result;
    static uint64_t pre_actor;
    result = 0, pre_actor = 0;
    uint64_t sp = c->sp, base = (sp - 64) & ~15ull;   // the last three arguments on the guest's stack
    uint64_t stack_args[3] = {0, (uint64_t)(uintptr_t)&result, (uint64_t)(uintptr_t)&pre_actor};
    memcpy((void *)(uintptr_t)base, stack_args, sizeof stack_args);
    c->sp = base;
    if (watch) *watch = 0;
    uint64_t ok = rt_call(c, kMain + kRequestCreate, 8, mgr, (uint64_t)(uintptr_t)&name_ref, (uint64_t)(uintptr_t)&arg,
                          (uint64_t)(uintptr_t)watch, (uint64_t)1, (uint64_t)0, (uint64_t)0, (uint64_t)0);
    c->sp = sp;
    if (watch && (!(ok & 1) || result != 0)) {   // refused: no watcher to follow (result codes: Fable's list in PROP-010 notes)
        rt_log("coop: spawn %s refused (result %u)", name, result);
        if (*watch) rt_call(c, 0x7002ae4d2cull, 1, (uint64_t)(uintptr_t)watch);
        *watch = 0;
        return -1;
    }
    rt_log("coop: spawn %s at %.1f %.1f %.1f: %s", name, pos[0], pos[1], pos[2], (ok & 1) ? "requested" : "refused");
    return (ok & 1) ? 1 : -1;
}

// Deleting an actor (engine-hooks.md "Deleting an actor", found 2026-11-23 with gdb on a dying Moblin): the game's own
// request, f_700063baa8(actor, reason), sets bit 0x20000 of the request word at actor+0x28, queues the actor with the
// actor manager (under its lock) and tells the actor; the manager then takes it off the live list (state actor+0x24:
// 4 live -> 7 leaving) and destroys it some seconds later (-> 0xb). A death asks with reason 0, so that is used here.
// Nothing is dropped: loot comes from the death, not from the delete. Returns 1 if asked.
enum { STATE_AT = 0x24, REQUEST_AT = 0x28, REQ_DELETE = 0x20000 };
static int actor_delete(Cpu *c, uint64_t a) {
    uint32_t entry[7], state = 0, req = 0;
    if (!rd(kMain + kRequestDelete, entry, sizeof entry) || memcmp(entry, kDeleteEntry, sizeof entry)) {
        static int said;
        if (!said++) rt_log("coop: the delete request is not where 1.4.3 has it (%08x %08x)", entry[0], entry[1]);
        return 0;
    }
    if (!rd(a + STATE_AT, &state, 4) || !rd(a + REQUEST_AT, &req, 4) || state - 7 < 5 || (req & REQ_DELETE)) return 0;
    rt_call(c, kMain + kRequestDelete, 2, a, (uint64_t)0);
    return 1;
}

// An actor's drawn scale (hp11: a fused boulder's copy came at full size): its body model M = [[actor+0x238]+0x3e0], scale vec3 at
// M+0x228 (the world calc 0x24cc30 multiplies by it; game_gear.c reads a fused model's ExScale there). 1 when unreadable.
// A watched spawn (spawn_w): the watcher slot, polled each frame on the game thread. Returns the actor once created (taken with
// 0x50d6bc(watcher, wake 1, 0): it wakes it and the game frees the watcher), -1 failed (released, logged), 0 still pending. The
// slot is zeroed whenever it is done. On timeout the caller cancels it with watch_cancel.
static uint64_t watch_poll(Cpu *c, uint64_t *slot, const char *what) {
    uint64_t w = *slot;
    uint32_t st = 0;
    if (!w || !rd(w, &st, 4)) return 0;
    if ((st & 0xffff) == 3) {
        uint64_t a = rt_call(c, 0x700050d6bcull, 3, w, (uint64_t)1, (uint64_t)0);
        *slot = 0;
        if (!a) { rt_log("coop: spawn of %s: created but gone before it was taken", what); return (uint64_t)-1; }
        return a;
    }
    if ((st & 0xffff) == 4) {
        rt_log("coop: spawn of %s failed (watcher code %u)", what, st >> 16);
        rt_call(c, 0x7002ae4d2cull, 1, (uint64_t)(uintptr_t)slot);
        *slot = 0;
        return (uint64_t)-1;
    }
    if ((st & 0xffff) != 1 && (st & 0xffff) != 2) { *slot = 0; return (uint64_t)-1; }   // cancelled
    return 0;
}
// The game's cancel is 0x97df04(slot, 0): an empty slot returns 1, else it branches into its body at 0x97df14. Called at 0x97df04:
// 0x97df14 has no caller of its own, so the recompiled game has no entry there (rt_call into it: FATAL "no function at guest pc
// 0x700097df14", host crash 2026-12-01 t114 m3 while a remote player's actor was replaced; likely also the guest crash of
// 2026-11-30 put down to unglue in coop_glue.inc).
static void watch_cancel(Cpu *c, uint64_t *slot) {
    if (*slot && (rt_call(c, 0x700097df04ull, 2, (uint64_t)(uintptr_t)slot, (uint64_t)0) & 1)) *slot = 0;
    *slot = 0;
}
// The engine's own link check for an actor we bound (Fable: inlined at 0x660a00..): id [actor+0x10] and its link data
// [actor+0x1a8] taken at bind time; still the same live actor while data+0x48 == id, data+0x40 == actor and its state is not 7..11.
typedef struct { uint64_t actor, data; uint32_t id; } ActorRef;
static void actor_ref_set(ActorRef *r, uint64_t a) {
    memset(r, 0, sizeof *r);
    if (a && rd(a + 0x10, &r->id, 4) && rd64(a + 0x1a8, &r->data)) r->actor = a;
}
static int actor_ref_valid(const ActorRef *r) {
    uint32_t id = 0, st = 0;
    uint64_t a = 0;
    return r->actor && r->id != 0xffffffffu && r->data && rd(r->data + 0x48, &id, 4) && id == r->id && rd64(r->data + 0x40, &a) &&
           a == r->actor && rd(a + STATE_AT, &st, 4) && st - 7 >= 5;
}

// ---- shared state between the network thread and the frame tick

enum { MIRROR_RING = 8 };
#define MIRROR_DELAY_S 0.12      // the guest shows the host's enemies this far behind, between two of the host's samples
#define MIRROR_JUMP_M 5.0f       // a step longer than this is not walked: jump
typedef struct { double t; float pos[3], rot[9]; } MirrorSample;   // t: the guest's clock, from the host's
typedef struct {
    uint64_t host_id;     // the actor's address in its owner's game: its id on the wire
    int from;             // TASK-047: the owner's player id (the game that sent it; 0 the host)
    uint64_t phash;       // TASK-047: its placement hash (0: none), so this game binds its own twin exactly
    uint64_t ekey;        // TASK-164 (d): unplaced, made by a placed maker (a Gibdo nest): its maker key (g_ekey), 0 none
    char name[48];
    float pos[3], rot[9];   // the host's latest
    MirrorSample ring[MIRROR_RING];
    int nring, head;
    float last[3];        // where it was put last, and in how many of the last report's frames that changed
    int frames, moving;
    double seen;          // world seconds of the last update
    uint64_t local;       // the guest's actor mirroring it, 0 until bound
    double spawned_at;    // when the guest asked for it, 0 not yet
    Body body;            // its physics body slots (body.actor != local: not found yet)
    int host_life;        // the host's life for it (-1 unknown)
    int life_set;         // the guest's copy's life as last written or accepted (-1 none yet)
    int defeat_noted;     // its death was told to coop_progress (the host's defeat, not counted here)
    double hit_at;        // when the guest last sent a hit on it
    double body_tried;    // when body_find last failed
    int ours;             // local was spawned by the guest (not its own world's copy): delete it when the guest is far
    double near_since;    // when the guest's Link came within MIRROR_NEAR_M of it (0: not near)
    int far_said;         // "too far" logged for it
    double bound_at;      // when local was bound (an enemy walk older than this can't judge it gone)
    int ai_have;          // TASK-046: the host's AI state for it came (E line tail "a <brain> <5 slot verbs>")
    int ai_brain, ai_verb[5];   // the host's brain verb and slot verbs
    int ai_done[5];       // the slot verbs this copy was last asked for (-2: none yet)
    int ai_held;          // this copy's own brain set to 0 (it chooses nothing itself)
    uint8_t ai_req[5][0x60];   // the host's last request per slot (Y lines), pointers replaced on replay
    const char *ai_str[5];     // its variation string (interned: the game keeps the pointer)
    int ai_req_have[5];
    const char *ai_form_set;   // the form last set on the copy (through the game's setter)
    int ai_brain_set;          // the brain verb last set on the copy (brain mode), -1 none yet
    const char *ai_form;       // the host's form key (Giant/UFO/Cube...: a Construct's commands are "<form>_<verb>"), interned
    int ai_tr[3], ai_tr_have;  // the host's PrevTransformType, NextTransformType, RequestTransformType (blackboard ints)
} Mirror;
static PlatMutex g_lock = PLAT_MUTEX_INIT;
// TASK-164 (d) (Fable t164/fable-B-lone-spawner.md 2.3): an enemy a placed actor made here (a Gibdo nest: the create job's creator at
// init+0x70 is the nest, whose placement hash is the same in every game) gets a key the other games derive the same way: the maker's
// placement + the enemy's name (coop_spawn.inc sp_base) + the lowest number not used by that maker's live ones here. Mirrors bind
// an unplaced enemy's twin by this key before the name-and-distance guess. Ownership stays the maker game's (enemy_owner_ph):
// the key only pairs, so a nest that made fewer in one game never leaves an enemy nobody simulates. Under g_lock.
#define EKEY_MAX 64
static struct { uint64_t a, rec, base, key; int ord; } g_ekey[EKEY_MAX];
static int g_nekey;
static uint64_t ekey_of(uint64_t a) {
    for (int i = 0; i < g_nekey; i++) if (g_ekey[i].a == a) return g_ekey[i].key;
    return 0;
}
static int own_in_use(void);   // TASK-132: owner-table entries in use (below, with g_own)
#include "coop_stutter.inc"   // the stutter report: frame times and what this game was doing when it stuttered (2026-11-30)
static Mirror g_mirror[MAX_MIRROR];
static int g_nmirror;
static Clock g_host_clock;
// Guest: when the host's clock seconds last stopped changing between two C lines (-1: moving). The host's clock stands
// still while its menu is open (coop-tests.md test 29) or after its game over; the guest then leaves its own clock
// alone instead of setting it back every second, and takes the host's time once when it moves again.
static double g_host_still_since = -1;
#define HOST_STILL_S 1.5          // two C lines (one a second) with the same seconds
static double g_host_clock_at;   // world seconds when it came
static int g_have_host_clock;
// TASK-111: the Blood Moon is the host's world's. The host counts its own Blood Moons (F_BLOOD_NOW coming on in its clock) and
// sends the count in each C line; a guest has one Blood Moon for each new one there (g_bm_pending), and never one of its own.
// TASK-117: "the host" here is the world reference (world_ref()): the hosting game, or on a server the player the relay names;
// a new reference carries the count on from the relay's "c" line.
static volatile int g_ref_bm_count;    // the reference: Blood Moons of the session (this game's, and the earlier references')
static int g_bm_base = -1;             // guest: the host's count already followed (-1: no C line yet)
static int g_bm_pending;               // guest: a host Blood Moon this game has not had yet
#define BM_LEAD_S 6.0                  // guest: in-game seconds before midnight its clock is put at for it (0.1 s real)

// TASK-111, guest (under g_lock, every frame, with this game's clock flags; event = its own Blood Moon is playing). A guest's game
// never starts a Blood Moon from its own state: its save's day count sets 0x800 at its midnights, and a clock set back over
// midnight makes the game run its midnight again (the seconds are what it counts midnights by), so 0x800 and 0x400 are kept
// off. For each Blood Moon of the host's (g_bm_pending, from the C lines) it gets one through the game's own midnight: 0x800 on
// and the clock just before midnight, so the game starts it, or puts it off as it would alone. Returns 1 while that midnight is
// still to come (the clock is not set to the host's then: a set forward over midnight would skip it).
static int guest_blood_tick(uint32_t flags, int event) {
    static int said_off, said_set;
    if (event) {
        if (g_bm_pending) rt_log("coop: our Blood Moon, the host's, is under way"), g_bm_pending = 0;
        said_set = 0;
        return 0;
    }
    if (!g_bm_pending) {
        if (flags & (F_BLOOD_DAY | F_BLOOD_LATER)) {
            uint32_t v = flags & ~(uint32_t)(F_BLOOD_DAY | F_BLOOD_LATER);
            wr(g_clock - FLAGS_BEFORE, &v, 4);
            if (!said_off) rt_log("coop: this game's own Blood Moon (flags %#x, its save's timer) called off: the Blood Moon is the host's", flags), said_off = 1;
        }
        return 0;
    }
    said_off = 0;
    if (flags & F_BLOOD_LATER) return 0;   // our midnight came and the game put it off (as it would alone): it starts it later itself
    if (!(flags & F_BLOOD_DAY)) {
        uint32_t v = flags | F_BLOOD_DAY;
        wr(g_clock - FLAGS_BEFORE, &v, 4);
    }
    float secs;
    if (rd(g_clock, &secs, 4) && secs < 86400 - BM_LEAD_S) {   // again after a load, which puts the save's time back
        float v = (float)(86400 - BM_LEAD_S);
        wr(g_clock, &v, 4);
        if (!said_set) rt_log("coop: the host's Blood Moon: ours at our next midnight (clock %.0f s -> %.0f s)", secs, v), said_set = 1;
    }
    return 1;
}

// TASK-111, guest (under g_lock): a C line's Blood Moon state. n = the host's count (-1: an older host that sends none; then a
// new F_BLOOD_NOW in its flags counts). Joining while the host's Blood Moon plays: this game has it too; joining after: none.
static void guest_blood_line(int n, uint32_t host_flags, uint32_t was_flags, int had_line) {
    int now = !!(host_flags & F_BLOOD_NOW);
    if (g_bm_base < 0) {
        g_bm_base = n < 0 ? 0 : n;
        if (now) g_bm_pending = 1, rt_log("coop: joined while the host's Blood Moon plays: this game has it too");
        return;
    }
    int fresh = n >= 0 ? n > g_bm_base : now && had_line && !(was_flags & F_BLOOD_NOW);
    if (n >= 0) g_bm_base = n;   // also down: a host that restarted counts from 0 again
    if (fresh && !g_bm_pending) g_bm_pending = 1, rt_log("coop: the host's Blood Moon (host count %d): this game follows it", n);
}
static int g_role;   // 0 off, 1 host, 2 guest
static volatile int g_joined;          // guest: connected to the host
static volatile int g_my_id = 1;       // guest: this game's player id, as the host gives it ("I <id>")
static volatile int g_have_id;         // guest: the host said it (else player 1 after ID_WAIT_MS: an older host)
// TASK-090/091 (Saito 2026-11-29): no co-op save ids. Each player plays their own save, and shared progress brings the
// others' progress live (the join snapshot merges as PROP-009 says), so a guest is never checked against the host's save. The
// host's hello is still "I <player> -" (an older guest reads a second word), and an older guest's "~save <id>" first line
// (TASK-079/086; no other line starts with a tilde) is skipped.
#define ID_WAIT_MS 3000
// TASK-096: the co-op protocol version (COOP_PROTO, coop_relay.h; 2 = PROP-010, 3 = TASK-116 ids up to 4). Raise it whenever
// a line changes in a way an older build would misread. The guest's first line is "~proto <n>" (an older host ignores a
// tilde line it doesn't know), the host's (or server's) hello "I <id> - v<n>" (an older guest reads only the first two
// fields). The relay turns away a guest with no or another version ("X version <n>"); a guest leaves a host with no or
// another version. Both log why; every player needs the same release.
static volatile int g_proto_wrong;     // guest: the host runs another co-op version: not joined, no more tries
static char g_out[4096];               // guest: lines waiting for the network thread (under g_lock)
static size_t g_nout;
// TASK-117: the world reference (coop_relay.h): the game whose clock, weather and Blood Moons every game follows. A hosting
// game is it; a joined game is it when the relay's "c" line names its id (a server's first player, or the oldest one left).
static volatile int g_ref_id = -1;     // guest: the reference named by the last "c" line (-1: none yet / not joined)
// The rest number: how many rests (campfire, bed, inn; this game's or another player's, coop_rest_set_time) the reference has
// applied this session. The reference counts it and sends it in its C lines; the others keep the last one seen. A rest
// report carries the number its sender saw, and the reference applies it only while that is still its own: a report that
// crossed another rest on the way is dropped (the clock moved already; replaying a rest on a clock past its target would
// add a whole day, rest-time-skip.md 1.3).
static volatile int g_ref_gen;
static int g_rest_hold = -1;           // guest (g_lock): after our own rest, the number we reported with; the reference's
                                       // clock is not taken until its C lines carry another number (or the reference changes)
static int g_ref_bm_skip;              // reference (g_lock): its next Blood Moon is the last reference's, already counted
static volatile int g_weather_all;     // reference (joined): send the whole weather (a join, a leave, just became it)
static struct { float target, before; int gen, from, on; } g_rest_req;   // reference (g_lock): a player's rest to apply
static int world_ref(void) { return g_role == 1 || (g_role == 2 && g_joined && g_have_id && g_ref_id == g_my_id); }
// TASK-119: the world reference's player id (-1: none known): the hosting game is player 0; a joined game has it from the last
// "c" line (0 when it joined a hosting game, 1..4 on a server). What "the host" meant for the things no player is nearer to.
static int ref_id(void) { return g_role == 1 ? 0 : g_ref_id; }
// TASK-133 (coop_hooks.c host_weather_target): 1 = this game is the world reference (hosting, or named by the relay), 2 = it is
// joined and follows another's, 0 = not in a session.
int coop_world_role(void) { return world_ref() ? 1 : g_role == 2 && g_joined ? 2 : 0; }
// TASK-142: the connection, for the HUD label (coop_hudlabel.c). A hosting game: online while its relay listens, with the
// relay's count. A joined game: online once the host's hello carried our version ("I ... v<n>": g_have_id) and a "c" line
// carried the count; connecting while the socket is up before that; offline while it isn't (the next try runs every second)
// and for good after a version mismatch.
static volatile int g_host_up;         // host: relay_serve runs (listening)
static volatile int g_net_players;     // guest: the players in the session from the last "c" line (0: not known / not joined)
int coop_net_state(int *players) {
    *players = 0;
    if (g_role == 1) {
        if (!g_host_up) return COOP_NET_CONNECTING;   // the relay not started yet (net_thread waits for a world first)
        *players = relay_players();
        return COOP_NET_ONLINE;
    }
    if (g_role != 2) return COOP_NET_NONE;
    if (g_proto_wrong || !g_joined) return COOP_NET_OFFLINE;
    if (!g_have_id) return COOP_NET_CONNECTING;
    *players = g_net_players;
    return COOP_NET_ONLINE;
}
typedef struct { uint64_t id; int damage; } Hit;
static Hit g_hits[64];   // host: hits from the guest, applied at the next tick
static int g_nhits;
static double g_next_report;   // guest: when the mirrors are next logged

// ---- host test switches

typedef struct { char name[64]; double at, dist; int done, after_guest, by_guest; } TestSpawn;
static TestSpawn g_test_spawn, g_test_spawn2;   // TOTK_COOP_SPAWN, TOTK_COOP_SPAWN2 (a second one, same syntax)
static volatile double g_guest_at = -1;   // host: world seconds when the guest connected (-1 none)
static struct { double add, at; int done; } g_test_shift;
static struct { double at; int on; } g_test_blood;   // TOTK_COOP_BLOOD=@<s>: a Blood Moon tonight, and 23:40 now (host)
static struct { int value; double at; int on; } g_test_weather;   // TOTK_COOP_WEATHER=<value>@<s>
static struct { float pos[3]; double at, hold; int set, moved; } g_test_tp;
// TOTK_COOP_TP moves Link with the engine's own set-transform for an actor's physics (TASK-050, coop-tests 187), as the co-op death
// reload's warp to the save point does: f_70009d98dc(obj, &m, 0), obj = [[[actor+0x228]+0x50]+0x20] (the object whose +0x150 is his
// rigid-body wrapper), m a 3x4 row-major transform, translation in world metres; it sets the wrapper (f_7000a11af0) and his bodies
// together. Found with gdb across that warp (TOTK_COOP_KILL_SELF away from the save point, 187 wrp1: the wrapper's cached x set by
// f_7000a11af0 <- f_70009d98dc on the main thread; wrp2: its arguments). Why our own writes failed about half the time: Link is
// rebuilt each step (f_7000257310) from that wrapper's cached transforms, which the engine refreshes from his motions only while
// they are simulated, and writing motions (and even the wrapper) directly was undone (187 tpa-tpq, docs/notes/teleport.md).
// Called each frame of the hold (default 1 s; ~<s> longer), so a far target's ground can load under him.
static const uint64_t kActorSetTransform = 0x70009d98dcull;
enum { PHYS_COMP = 0x228, PHYS_P1 = 0x50, PHYS_P2 = 0x20, PHYS_WRAPPER = 0x150 };
// The actor's physics object (the set-transform's first argument), 0 for an actor without one (no rigid-body wrapper). Memory
// reads only: fine under g_lock.
static uint64_t actor_phys_obj(uint64_t a) {
    uint64_t comp = 0, p1 = 0, obj = 0, rb = 0;
    if (!rd64(a + PHYS_COMP, &comp) || !plausible(comp) || !rd64(comp + PHYS_P1, &p1) || !plausible(p1) ||
        !rd64(p1 + PHYS_P2, &obj) || !plausible(obj) || !rd64(obj + PHYS_WRAPPER, &rb) || !plausible(rb))
        return 0;
    return obj;
}
// Puts an actor (its physics: the wrapper and all its bodies) at pos turned as rot (row-major 3x3, as ROT_AT) the engine's way
// (TASK-053, PROP-006; the call from TASK-050). On the game thread with no lock held (a game call under g_lock could meet a hook
// that takes it): placements found under the lock go through the queue below. 0: the actor has no physics object.
static int actor_set_transform(Cpu *c, uint64_t a, const float pos[3], const float rot[9]) {
    uint64_t obj = actor_phys_obj(a);
    if (!obj) return 0;
    static float m[12] __attribute__((aligned(16)));
    for (int row = 0; row < 3; row++) {
        for (int col = 0; col < 3; col++) m[4 * row + col] = rot[3 * row + col];
        m[4 * row + 3] = pos[row];
    }
    rt_call(c, kActorSetTransform, 3, obj, (uint64_t)(uintptr_t)m, (uint64_t)0);
    return 1;
}
static int tp_set_transform(Cpu *c, uint64_t pl, const float to[3]) {   // the teleport: his rotation kept
    float r[9];
    return rd(pl + ROT_AT, r, 36) && actor_set_transform(c, pl, to, r);
}
// Object copies to put in place (followed and resting), queued under g_lock, run by place_q_run with it let go. Enemy copies are
// not (their AI keeps their bodies awake: body_place holds them; coop-tests 190). PLACE_Q: OBJ_MAX followed things, with room.
enum { PLACE_Q = 512 };
#define PLACE_LOG_S 60.0
static struct { uint64_t a; float p[3], r[9]; } g_place_q[PLACE_Q];   // under g_lock
static int g_nplace_q;
static int place_q_push(uint64_t a, const float p[3], const float r[9]) {   // under g_lock; 0: queue full or no physics
    if (g_nplace_q >= PLACE_Q) {
        static int said;
        if (said++ < 5) rt_log("coop: placement queue full (%d): this copy placed by its body slot this frame", PLACE_Q);
        return 0;
    }
    if (!actor_phys_obj(a)) return 0;
    g_place_q[g_nplace_q].a = a, memcpy(g_place_q[g_nplace_q].p, p, 12), memcpy(g_place_q[g_nplace_q].r, r, 36);
    g_nplace_q++;
    return 1;
}
static void place_q_run(Cpu *c) {   // the game thread, g_lock not held
    static typeof(g_place_q[0]) q[PLACE_Q];
    plat_mutex_lock(&g_lock);
    int n = g_nplace_q;
    memcpy(q, g_place_q, sizeof q[0] * (size_t)n), g_nplace_q = 0;
    plat_mutex_unlock(&g_lock);
    uint64_t t0 = n ? plat_now_ns() : 0;
    for (int i = 0; i < n; i++) actor_set_transform(c, q[i].a, q[i].p, q[i].r);
    // its cost on the game thread (TASK-053's criterion: the setter's cost), logged every PLACE_LOG_S with the busiest frame
    static uint64_t calls, ns, frames, most, since;
    uint64_t now = plat_now_ns(), dt = n ? now - t0 : 0;
    calls += (uint64_t)n, ns += dt, frames += n > 0, most = dt > most ? dt : most;
    if (!since) since = now;
    if (now - since >= (uint64_t)(PLACE_LOG_S * 1e9)) {
        if (calls)
            rt_log("coop: objects: set-transform: %llu calls in %llu frames over %.0f s, %.1f us each, busiest frame %.2f ms (%d at most queued)",
                   (unsigned long long)calls, (unsigned long long)frames, PLACE_LOG_S, ns / 1e3 / (double)calls, most / 1e6, PLACE_Q);
        calls = ns = frames = most = 0, since = now;
    }
}
static struct { char prefix[64], name[48]; double at, hold; int set; uint64_t a; Body body; struct { int have, t; double loc[3]; float rel[4]; } frame; } g_test_obj;   // TOTK_COOP_OBJ_TEST
static struct { char file[256]; double at, ahead; int set; } g_test_build;   // TOTK_COOP_BUILD_SPAWN
static struct { char prefix[64]; double at; int set; } g_test_drop;   // TOTK_COOP_OBJ_DROP
static struct { char prefix[64]; double at, speed; int set; } g_test_kick;   // TOTK_COOP_OBJ_KICK (TASK-043)
static struct { char prefix[64]; double at, dist; int set, cause; } g_test_break;   // TOTK_COOP_BREAK (TASK-025)
static uint64_t g_break_watch[8];                                            // TOTK_COOP_BREAK_WATCH (TASK-025)
static int g_nbreak_watch;
static struct { char prefix[64]; double t1, t2; int stage; } g_test_diff;   // TOTK_COOP_DIFF_PROBE
static struct { char prefix[64]; double at; int set; unsigned comp, o1, o2, val; } g_test_poke;   // TOTK_COOP_POKE
static struct { char prefix[64]; double at; int set, off; uint32_t type; } g_test_devmsgs[4], g_test_devmsg;   // TOTK_COOP_DEVICE_MSG
static struct { char prefix[64]; double t1, t2, next; } g_test_watch;   // TOTK_COOP_OBJ_WATCH
static struct { char prefix[64], key[96]; double at; int set; } g_test_bbfind;   // TOTK_COOP_BB_FIND
static struct { char prefix[64], key[96]; double at; int set, val; } g_test_bbset;   // TOTK_COOP_BB_SET
static struct { char name[64], name2[64]; double at, gap, t1; int stage, node_frames, local_frames; float pa[3], pb[3]; uint64_t a, b; } g_test_bond;   // TOTK_COOP_BOND_TEST
static struct { double at; int on; char name[64]; } g_test_delete;   // TOTK_COOP_DELETE=[<actor>]@<s>

static struct { double at, dist, up, next_log; int on, done; float pos[3]; } g_test_ghost;   // TOTK_COOP_GHOST

static double g_next_link_log;
static volatile uint64_t g_paths_enemy;   // probe: the test-spawned enemy (1 if not found)

typedef struct { const char *name; float from[3], best; uint64_t a; } Nearest;
static int nearest_named(uint64_t a, const char *name, void *ctx) {
    Nearest *n = ctx;
    float p[3];
    if (strcmp(name, n->name) || !rd(a + POS_AT, p, 12)) return 0;
    float d = (p[0] - n->from[0]) * (p[0] - n->from[0]) + (p[1] - n->from[1]) * (p[1] - n->from[1]) + (p[2] - n->from[2]) * (p[2] - n->from[2]);
    if (d < n->best) n->best = d, n->a = a;
    return 0;
}

// For coop_progress.c (TASK-033, Sage's Will chests): the placement hash of the nearest actor whose name starts with
// prefix within max_m of this game's Link (0: none). The game's thread.
typedef struct { const char *prefix; size_t n; float from[3], best; uint64_t a; } ChestNear;
static int nearest_chest_cb(uint64_t a, const char *name, void *ctx) {
    ChestNear *n = ctx;
    float p[3];
    if (strncmp(name, n->prefix, n->n) || !rd(a + POS_AT, p, 12)) return 0;
    float d = (p[0] - n->from[0]) * (p[0] - n->from[0]) + (p[1] - n->from[1]) * (p[1] - n->from[1]) + (p[2] - n->from[2]) * (p[2] - n->from[2]);
    if (d < n->best) n->best = d, n->a = a;
    return 0;
}
static uint64_t placement_hash(uint64_t a);
static void kb_clear_locked(const char *why);   // TASK-097, the breaks section (the caller holds g_lock)
uint64_t coop_nearest_placement(const char *prefix, float max_m) {
    ChestNear np = {.prefix = prefix, .n = strlen(prefix), .best = max_m * max_m};
    uint64_t pl = player_actor();
    if (!pl || !rd(pl + POS_AT, np.from, 12)) return 0;
    each_actor(nearest_chest_cb, &np);
    return np.a ? placement_hash(np.a) : 0;
}
// TASK-174: for coop_progress.c: deletes this game's nearest actor of exactly that name within max_m of Link (a Bubbul gem lying
// on the ground here while another player's game already took that frog's gem: the gift replaces it). 1 when one was deleted.
int coop_delete_nearest(Cpu *c, const char *name, float max_m) {
    Nearest n = {.name = name, .best = max_m * max_m};
    uint64_t pl = player_actor();
    if (!pl || !rd(pl + POS_AT, n.from, 12)) return 0;
    each_actor(nearest_named, &n);
    return n.a && actor_delete(c, n.a);
}

// Test switch (either side; Saito's J-019, story cutscenes for everyone): TOTK_COOP_EVENT=<event name>@<world seconds>
// requests that event in place, as the warp requests its carrier: the descriptor {name, 0, 0} (as DmF_SY_ScopeEnd's at
// main+0x38f8f38) through main+0x2b231cc with Link's event component [[actor+0x228]+0x90] (what his own Game Over
// request at main+0x4c7b04..0x4c7b14 passes); every 0.5 s until accepted, 60 tries at most.
static struct { char name[96]; uint64_t desc[3]; double at; int set, tries; } g_test_event;

static void test_event_tick(Cpu *c, double t) {
    if (!g_test_event.set || t < g_test_event.at) return;
    uint64_t link = player_actor(), comps = 0, comp = 0;
    if (!link || !rd(link + 0x228, &comps, 8) || !comps || !rd(comps + 0x90, &comp, 8) || !comp) return;
    g_test_event.desc[0] = (uint64_t)(uintptr_t)g_test_event.name, g_test_event.desc[1] = g_test_event.desc[2] = 0;
    uint64_t r = rt_call(c, 0x7002b231ccull, 2, comp, (uint64_t)(uintptr_t)g_test_event.desc);
    rt_log("coop: test event %s requested: %s (try %d)", g_test_event.name, (r & 1) ? "accepted" : "refused",
           g_test_event.tries + 1);
    if ((r & 1) || ++g_test_event.tries >= 60) g_test_event.set = 0;
    else g_test_event.at = t + 0.5;
}

static void parse_tests(void) {
    const char *bbs = cfg_get("TOTK_COOP_BB_SET");   // <name prefix>@<s>:<blackboard key>=<0|1>
    if (bbs && *bbs) {
        const char *at = strchr(bbs, '@'), *k = at ? strchr(at, ':') : NULL, *eq = k ? strchr(k, '=') : NULL;
        size_t n = at ? (size_t)(at - bbs) : 0, kn = eq ? (size_t)(eq - k - 1) : 0;
        if (at && k && eq && n < sizeof g_test_bbset.prefix && kn < sizeof g_test_bbset.key) {
            memcpy(g_test_bbset.prefix, bbs, n), g_test_bbset.prefix[n] = 0;
            memcpy(g_test_bbset.key, k + 1, kn), g_test_bbset.key[kn] = 0;
            g_test_bbset.at = atof(at + 1), g_test_bbset.val = atoi(eq + 1), g_test_bbset.set = 1;
        }
    }
    const char *bf = cfg_get("TOTK_COOP_BB_FIND");   // <name prefix>@<s>:<blackboard key>
    if (bf && *bf) {
        const char *at = strchr(bf, '@'), *k = at ? strchr(at, ':') : NULL;
        size_t n = at ? (size_t)(at - bf) : 0;
        if (at && k && n < sizeof g_test_bbfind.prefix && strlen(k + 1) < sizeof g_test_bbfind.key) {
            memcpy(g_test_bbfind.prefix, bf, n), g_test_bbfind.prefix[n] = 0;
            snprintf(g_test_bbfind.key, sizeof g_test_bbfind.key, "%s", k + 1);
            g_test_bbfind.at = atof(at + 1), g_test_bbfind.set = 1;
        }
    }
    const char *ow = cfg_get("TOTK_COOP_OBJ_WATCH");   // <name prefix>@<s1>,<s2>
    if (ow && *ow) {
        const char *at = strchr(ow, '@');
        size_t n = at ? (size_t)(at - ow) : 0;
        if (at && n < sizeof g_test_watch.prefix && sscanf(at + 1, "%lf,%lf", &g_test_watch.t1, &g_test_watch.t2) == 2)
            memcpy(g_test_watch.prefix, ow, n), g_test_watch.prefix[n] = 0;
    }
    const char *dm = cfg_get("TOTK_COOP_DEVICE_MSG");   // <name prefix>@<s>[:on|off][,...] (up to 4)
    if (dm && *dm) {
        char buf[256];
        snprintf(buf, sizeof buf, "%s", dm);
        int k = 0;
        for (char *it = strtok(buf, ","); it && k < 4; it = strtok(NULL, ",")) {
            char *at = strchr(it, '@');
            size_t n = at ? (size_t)(at - it) : 0;
            if (!at || n >= sizeof g_test_devmsgs[k].prefix) continue;
            memcpy(g_test_devmsgs[k].prefix, it, n), g_test_devmsgs[k].prefix[n] = 0;
            g_test_devmsgs[k].at = atof(at + 1), g_test_devmsgs[k].set = 1;
            const char *o = strchr(at, ':');
            g_test_devmsgs[k].type = o && !strncmp(o + 1, "0x", 2) ? (uint32_t)strtoul(o + 1, NULL, 16) : 0;   // any message type
            g_test_devmsgs[k++].off = o && !strcmp(o + 1, "off");
        }
    }
    const char *pk = cfg_get("TOTK_COOP_POKE");   // <name prefix>@<s>:<comp>,<o1>,<o2>=<byte>: [[[a+0x228]+comp]+o1]+o2
    if (pk && *pk) {
        const char *at = strchr(pk, '@');
        size_t n = at ? (size_t)(at - pk) : 0;
        if (at && n < sizeof g_test_poke.prefix &&
            sscanf(at + 1, "%lf:%x,%x,%x=%u", &g_test_poke.at, &g_test_poke.comp, &g_test_poke.o1, &g_test_poke.o2, &g_test_poke.val) == 5)
            memcpy(g_test_poke.prefix, pk, n), g_test_poke.prefix[n] = 0, g_test_poke.set = 1;
    }
    const char *dp = cfg_get("TOTK_COOP_DIFF_PROBE");   // <name prefix>@<s1>,<s2>
    if (dp && *dp) {
        const char *at = strchr(dp, '@');
        size_t n = at ? (size_t)(at - dp) : strlen(dp);
        if (at && n < sizeof g_test_diff.prefix && sscanf(at + 1, "%lf,%lf", &g_test_diff.t1, &g_test_diff.t2) == 2)
            memcpy(g_test_diff.prefix, dp, n), g_test_diff.prefix[n] = 0, g_test_diff.stage = 1;
    }
    const char *bt = cfg_get("TOTK_COOP_BOND_TEST");
    if (bt && *bt) {
        const char *at = strchr(bt, '@'), *g = strchr(bt, '~');
        size_t n = at ? (size_t)(at - bt) : strlen(bt);
        if (n < sizeof g_test_bond.name) {   // <name>[+<second name>]@<s>~<gap>: A is glued to B (B defaults to A's name)
            memcpy(g_test_bond.name, bt, n), g_test_bond.name[n] = 0;
            char *plus = strchr(g_test_bond.name, '+');
            if (plus) *plus = 0, snprintf(g_test_bond.name2, sizeof g_test_bond.name2, "%s", plus + 1);
            else snprintf(g_test_bond.name2, sizeof g_test_bond.name2, "%s", g_test_bond.name);
            g_test_bond.at = at ? atof(at + 1) : 30, g_test_bond.gap = g ? atof(g + 1) : 1.0, g_test_bond.stage = 1;
            const char *fr = cfg_get("TOTK_COOP_BOND_FRAMES");
            g_test_bond.node_frames = fr && !strcmp(fr, "node");
            g_test_bond.local_frames = fr && !strcmp(fr, "local");
        }
    }
    const char *dr = cfg_get("TOTK_COOP_OBJ_DROP");
    if (dr && *dr) {
        const char *at = strchr(dr, '@');
        size_t n = at ? (size_t)(at - dr) : strlen(dr);
        if (n < sizeof g_test_drop.prefix) memcpy(g_test_drop.prefix, dr, n), g_test_drop.prefix[n] = 0, g_test_drop.at = at ? atof(at + 1) : 30, g_test_drop.set = 1;
    }
    const char *kk = cfg_get("TOTK_COOP_OBJ_KICK");   // TASK-043: <name prefix>@<world s>[~<m/s>]
    if (kk && *kk) {
        const char *at = strchr(kk, '@'), *m = strchr(kk, '~');
        size_t n = at ? (size_t)(at - kk) : strlen(kk);
        if (n < sizeof g_test_kick.prefix)
            memcpy(g_test_kick.prefix, kk, n), g_test_kick.prefix[n] = 0, g_test_kick.at = at ? atof(at + 1) : 30,
                g_test_kick.speed = m ? atof(m + 1) : 6, g_test_kick.set = 1;
    }
    // TASK-025 test switches (research): TOTK_COOP_BREAK=<name prefix>@<world s>[~<m>][#<cause>]: the nearest actor of that name
    // within <m> (default 30) gets the game's own death request, main+0x1b4b738(life component [comps+0x1c8], cause, 0, 0) (TASK-056),
    // cause default 8 = Exploded (the death-cause names at main+0x366f8b0: 7 PickedUp, 8 Exploded, 9 Burned, 16 LifeDepleted, ...):
    // writing life 0, as TOTK_COOP_KILL does for enemies, left a WallCrack standing at life 0 (164 b164b);
    // TOTK_COOP_BREAK_WATCH=<placement hash>[,...]: every 5 s, whether that placement is in this game's actor list
    const char *br = cfg_get("TOTK_COOP_BREAK");
    if (br && *br) {
        const char *at = strchr(br, '@'), *m = strchr(br, '~');
        size_t n = at ? (size_t)(at - br) : strlen(br);
        if (n < sizeof g_test_break.prefix)
            memcpy(g_test_break.prefix, br, n), g_test_break.prefix[n] = 0, g_test_break.at = at ? atof(at + 1) : 40,
                g_test_break.dist = m ? atof(m + 1) : 30, g_test_break.set = 1;
        const char *hc = strchr(br, '#');
        g_test_break.cause = hc ? atoi(hc + 1) : 8;
    }
    const char *bw = cfg_get("TOTK_COOP_BREAK_WATCH");
    for (const char *q = bw; q && *q && g_nbreak_watch < 8;) {
        g_break_watch[g_nbreak_watch++] = strtoull(q, NULL, 16);
        q = strchr(q, ',');
        if (q) q++;
    }
    const char *bs = cfg_get("TOTK_COOP_BUILD_SPAWN");
    if (bs && *bs) {
        const char *at = strchr(bs, '@'), *m = strchr(bs, '~');
        size_t n = at ? (size_t)(at - bs) : m ? (size_t)(m - bs) : strlen(bs);
        if (n < sizeof g_test_build.file) {
            memcpy(g_test_build.file, bs, n), g_test_build.file[n] = 0;
            g_test_build.at = at ? atof(at + 1) : 30, g_test_build.ahead = m ? atof(m + 1) : 4, g_test_build.set = 1;
        }
    }
    const char *ob = cfg_get("TOTK_COOP_OBJ_TEST");
    if (ob && *ob) {
        const char *at = strchr(ob, '@');
        size_t n = at ? (size_t)(at - ob) : strlen(ob);
        const char *hold = strchr(ob, '~');   // ~<s>: carried that long, then let go (it falls: coop-tests 124)
        if (hold && at && hold < at) n = (size_t)(hold - ob);
        if (n < sizeof g_test_obj.prefix)
            memcpy(g_test_obj.prefix, ob, n), g_test_obj.prefix[n] = 0, g_test_obj.at = at ? atof(at + 1) : 30, g_test_obj.set = 1,
                g_test_obj.hold = hold ? atof(hold + 1) : 0;
    }
    const char *ev = cfg_get("TOTK_COOP_EVENT");
    if (ev && *ev) {
        const char *at = strchr(ev, '@');
        size_t n = at ? (size_t)(at - ev) : strlen(ev);
        if (n < sizeof g_test_event.name) {
            memcpy(g_test_event.name, ev, n), g_test_event.name[n] = 0;
            g_test_event.at = at ? atof(at + 1) : 20, g_test_event.set = 1;
        }
    }
    const char *s = cfg_get("TOTK_COOP_TP");
    if (s && *s) {
        const char *at = strchr(s, '@');
        g_test_tp.set = sscanf(s, "%f,%f,%f", &g_test_tp.pos[0], &g_test_tp.pos[1], &g_test_tp.pos[2]) == 3;
        g_test_tp.at = at ? atof(at + 1) : 10;
        const char *h = strchr(s, '~');   // ~<seconds>: hold him there that long (default 1), so a far area can load
        g_test_tp.hold = h ? atof(h + 1) : 1;  // first (else the game finds no ground and returns him: fell-out rescue)
    }
    // TASK-117: the world's test switches act in the world reference's game (world_ref_tick), which a joined game may become
    s = cfg_get("TOTK_COOP_BLOOD");
    if (s && *s == '@') g_test_blood.on = 1, g_test_blood.at = atof(s + 1);
    s = cfg_get("TOTK_COOP_WEATHER");
    if (s && *s) {
        const char *at = strchr(s, '@');
        g_test_weather.on = 1, g_test_weather.value = *s == 's' ? -1 : atoi(s), g_test_weather.at = at ? atof(at + 1) : 30;
    }
    s = cfg_get("TOTK_COOP_SHIFT");
    if (s && *s) {
        const char *at = strchr(s, '@');
        g_test_shift.add = atof(s), g_test_shift.at = at ? atof(at + 1) : 200;
    }
    if (g_role != 1) return;
    for (int k = 0; k < 2; k++) {
        TestSpawn *ts = k ? &g_test_spawn2 : &g_test_spawn;
        s = cfg_get(k ? "TOTK_COOP_SPAWN2" : "TOTK_COOP_SPAWN");
        if (!s || !*s) continue;
        const char *at = strchr(s, '@'), *tl = strchr(s, '~');
        size_t len = at ? (size_t)(at - s) : strlen(s);
        snprintf(ts->name, sizeof ts->name, "%.*s", (int)len, s);
        ts->after_guest = at && at[1] == 'g';   // "@g<s>": that long after the guest connects
        ts->at = at ? atof(at + 1 + ts->after_guest) : 40, ts->by_guest = tl && tl[1] == 'p';   // ~p<m>: that far east of the other player
        ts->dist = tl ? atof(tl + 1 + ts->by_guest) : 3;
    }
    s = cfg_get("TOTK_COOP_GHOST");
    if (s && *s) {
        const char *at = strchr(s, '@');
        g_test_ghost.on = 1, g_test_ghost.dist = atof(s), g_test_ghost.at = at ? atof(at + 1) : 25;
        const char *up = strchr(s, '^');
        g_test_ghost.up = up ? atof(up + 1) : 0;
    }
    s = cfg_get("TOTK_COOP_DELETE");
    if (s && strchr(s, '@')) {
        const char *at = strchr(s, '@');
        g_test_delete.on = 1, g_test_delete.at = atof(at + 1);
        snprintf(g_test_delete.name, sizeof g_test_delete.name, "%.*s", (int)(at - s), s);
    }
}

// radius 0: the first one of that name within 10 m (a copy just spawned there). radius > 0: the nearest within it,
// kept in best/best_d2 (each_actor goes on): the guest's own enemy of that kind, which may have walked off its spot in
// a fight before the host came near (coop-tests 98: 13-15 m), so the host's copy takes it over instead of a spawn and a
// delete (a visible swap).
#define BIND_OWN_M 25
// TASK-039: a multi-body kind (multi_body) is taken over only this close to the host's. On its spot it matches the host's
// on the same spot at 0.0 m (coop-tests 163); one that moved in either game (8-20 m in the play test) keeps its ~30 other
// bodies where its own game has them, and a take-over moves only the drawn actor and its capsule: a copy is spawned at
// the host's place instead (the own one goes by the lone delete). 3 m leaves room for a standing one's sway.
#define BIND_OWN_MULTI_M 3
static float bind_radius(const char *name) { return multi_body(name) ? BIND_OWN_MULTI_M : BIND_OWN_M; }
// TASK-030: the enemies listed when this game's death reload began are about to be unloaded: nothing binds them again
// (they stay listed through the fade). An address leaves this list once a walk no longer has it (it may come back as a
// new actor after the reload). Under g_lock.
static uint64_t g_reload_old[256];
static int g_nreload_old;
static int reload_old_has(uint64_t a) {
    for (int i = 0; i < g_nreload_old; i++)
        if (g_reload_old[i] == a) return 1;
    return 0;
}
typedef struct { const char *name; float pos[3]; uint64_t avoid[MAX_MIRROR]; int navoid; float radius, best_d2; uint64_t best, ekey; } Bind;
static int bind_match(uint64_t a, const char *name, void *ctx) {
    Bind *b = ctx;
    if (strcmp(name, b->name) || reload_old_has(a)) return 0;
    if (placement_hash(a)) return 0;   // TASK-164: only for unplaced enemies; a placed one is bound by its placement (its twin) only
    uint64_t ek = ekey_of(a);
    if (ek && ek != b->ekey) return 0;   // TASK-164 (d): a maker-keyed one pairs by its key only
    for (int i = 0; i < b->navoid; i++)
        if (b->avoid[i] == a) return 0;
    float p[3];
    if (!rd(a + POS_AT, p, 12)) return 0;
    float dx = p[0] - b->pos[0], dz = p[2] - b->pos[2], d2 = dx * dx + dz * dz;
    if (b->radius <= 0) {   // a copy just spawned there; a multi-body kind's own one can stand closer than 10 m (coop-tests 177 c5)
        float r = multi_body(name) ? BIND_OWN_MULTI_M : 10;
        return d2 < r * r;
    }
    if (d2 < b->radius * b->radius && (!b->best || d2 < b->best_d2)) b->best = a, b->best_d2 = d2;
    return 0;
}

// ---- objects moved with Ultrahand (milestone 3; Saito's J-022 proposal 1, J-024). An actor's SpecialPowerReceiver
// [[actor+0x228]+0x480] has bit 16 of its word +0x20 set while Ultrahand holds it (the game's own query main+0x1c09284).
// The game holding a placed object (its placement hash [[actor+0x370]+0x88] not 0 or ~0: the same in every game loaded
// from the same save) sends "O <placement hash> <x> <y> <z> <rotation 3x3>" 20 times a second, and for OBJ_REST_S
// after letting go (where it comes to rest); the others find their twin by that hash and place its physics body each
// frame, as enemies are mirrored, unless they hold it themselves. Dropped or spawned things (no placement) and builds
// glued together are not done yet (J-025).
#define OBJ_MAX 256   // TASK-044: the others' things followed at once (was 32; a line with no free entry is counted: "no room")
#define OBJ_REST_S 2.0
static uint64_t g_force_send[8];   // things to send once as if moving (a device's copy must exist before its on/off): g_lock
static int g_nforce;
#define OBJ_SETTLE_MAX_S 20.0   // a let-go object is sent while it settles, at most this long after release
#define OBJ_FOLLOW_S 0.5   // a remote object not heard of for this long is left to this game's physics
typedef struct { int have, t; double loc[3]; float rel[4]; } BodyFrame;
typedef struct {
    uint64_t phash;           // the twin's placement hash; 0 for a thing with no placement (uid: the sender's actor)
    uint64_t uid;
    char name[48];            // the actor's name (a thing with no placement: our copy is spawned by it)
    double spawned_at;
    float pos[3], rot[9];
    double seen;
    uint64_t local;
    Body body;
    double body_tried;
    int logged;
    BodyFrame frame;
    int in_set;
    uint64_t src_build;       // the sender's build this part belongs to (0 none): its copies here are glued together too
    int glued;
    double *pre;              // our copy: every body slot's centre just before it was spawned (its body is a new one)
    int gone;                 // the sender's thing was deleted (an R line): our copy is deleted too
    // the sender's claim (TASK-035): its player id while its player holds the thing (-1 it moves without a hold, -2 an
    // older build that sends no claim), how long it had held it then, and when that line came (this game's clock)
    int r_owner;
    double r_held_s, r_rx;
    int lost;                 // this game's player holds it too, but grabbed it later: the sender's pose wins here
    double imp_at;            // when this game last sent an impulse for it (TASK-043)
    float prev_pos[3];        // the line before (TASK-043 review 3: its velocity, if this game takes it over moving)
    double prev_rx;
    int vel_zeroed;           // this game placed its body (velocities zeroed) since the body was found: only then is the
                              // body's velocity this game's push (r43m: the first tick sent the guest's own kick again)
    int taken;                // this game's rule made it this game's (an unheld hand-over): not followed, sent from here
    float vlast[3];           // a copy with no placement, not followed: its velocity when last seen moving (TASK-044)
    double vlast_t;
    double follow_at;         // the follow tick that last placed it (a gap: vel_zeroed starts again, w44b)
    double hold_at;           // when the resting hold last looked at it
} RemoteObj;
static void keep_frame(Body *b, BodyFrame *f);
static RemoteObj g_robj[OBJ_MAX];   // under g_lock
static char g_obj_out[8192];        // "O" lines this game sends (under g_lock)
static size_t g_nobj_out;
// The object line budget (TASK-044): lines and bytes this game queued and received per kind (O U J R B ...) and the
// lines lost because the queue was full; obj_budget_tick logs them per second every OBJ_BUDGET_S. Before TASK-044 a full
// queue dropped a line without a word, and a send buffer too small for the whole queue dropped all of it.
#define OBJ_BUDGET_S 60.0
static uint64_t g_obj_sent[26], g_obj_sent_b, g_obj_drop, g_obj_drop_b;   // g_lock
static uint64_t g_obj_rx[26], g_obj_rx_b, g_obj_rx_full;                    // atomics (network threads)
static int g_push_vel, g_push_pend, g_push_both;   // follow-tick push signals seen (velocity test / pending request / both), g_lock
static int g_push_unsent;   // not-followed things that moved here with no gameplay request (own physics settling, a body bump), g_lock
static int g_hold_fixes;    // others' resting things put back to their owner's pose (the follow tick's hold), g_lock
#define HOLD_M 0.05f        // a copy this far from its owner's rest pose is put back (rest jitter is under 1 cm)
#define HOLD_EVERY_S 0.1
static void obj_out_put(const char *line, int n) {   // under g_lock
    if (n <= 0) return;
    if (g_nobj_out + (size_t)n >= sizeof g_obj_out) { g_obj_drop++, g_obj_drop_b += (uint64_t)n; return; }
    memcpy(g_obj_out + g_nobj_out, line, (size_t)n), g_nobj_out += (size_t)n;
    if (line[0] >= 'A' && line[0] <= 'Z') g_obj_sent[line[0] - 'A']++;
    g_obj_sent_b += (uint64_t)n;
}

static uint64_t placement_hash(uint64_t a) {
    uint64_t pl = 0, h = 0;
    return rd(a + 0x370, &pl, 8) && pl && rd(pl + 0x88, &h, 8) && h && h != ~0ull ? h : 0;
}

static int held_by_ultrahand(uint64_t a) {
    uint64_t comps = 0, rc = 0, flags = 0;
    return rd(a + 0x228, &comps, 8) && comps && rd(comps + 0x480, &rc, 8) && rc && rd(rc + 0x20, &flags, 8) && (flags >> 16 & 1);
}
// Autobuild pulling a part into its schematic (Fable autobuild-re 2026-11-30: the preview 0x1d43208's per-frame request becomes
// receiver state bits 41/45, which the receiver update 0x46fe60 acts on - unglue, then steering by velocity), not a ghost (bit 51).
static int held_by_autobuild(uint64_t a) {
    uint64_t comps = 0, rc = 0, f = 0;
    if (!rd(a + 0x228, &comps, 8) || !comps || !rd(comps + 0x480, &rc, 8) || !rc || !rd(rc + 0x20, &f, 8)) return 0;
    return ((f >> 41 | f >> 45) & 1) && !(f >> 51 & 1);
}

// The build (glued set) an actor belongs to: [receiver+0x28], 0 none; held when bit 0 of [build+0x878] (Saito's J-024).
static uint64_t actor_build(uint64_t a) {
    uint64_t comps = 0, rc = 0, b = 0;
    return rd(a + 0x228, &comps, 8) && comps && rd(comps + 0x480, &rc, 8) && rc && rd(rc + 0x28, &b, 8) ? b : 0;
}
static int build_held(uint64_t b) {
    uint8_t f = 0;
    return b && rd(b + 0x878, &f, 1) && (f & 1);
}

// ---- one owner per object (TASK-035; DECISIONS 2026-11-26 "Ultrahand: one owner, the earlier grab wins"). A game
// whose player holds a thing sends a claim with each line: its player id and how long it has held it. Another game whose
// player holds the same thing compares the two grabs on its own clock (the line's arrival less that time; the line's
// travel time is the only error): the earlier grab owns it, a tie within HOLD_TIE_S goes to the lower player id. The
// later grabber's game follows the owner's lines while its own player still holds it (the hold isn't released: its pose
// is overridden every tick, logged) and sends nothing for it. A held claim beats a thing only moving (no claim); an
// older build sends no claim and is handled as before (this game's own hold has its say). A glued build is claimed as
// one: its parts share the hold's start.
#define HOLD_TIE_S 0.05
#define HELD_MAX 24   // a build has at most 21 parts
static struct { uint64_t key; double since; } g_hold[HELD_MAX];   // this game's holds now (g_lock)
static int g_nhold;
static uint64_t hold_key(uint64_t a) {   // a build is held as one
    uint64_t b = actor_build(a);
    return b ? b : a;
}
// Held by this game's player: in the Ultrahand, part of a held build, or carried by the test switch (TOTK_COOP_OBJ_TEST,
// the scripts' stand-in for a hold).
static int held_here(uint64_t a) {
    return a && (held_by_ultrahand(a) || build_held(actor_build(a)) || (g_test_obj.set && a == g_test_obj.a));   // .a stays after the let-go
}
// When this game's player took hold of it (this game's clock), or -1 when not held. Under g_lock.
static double hold_since(uint64_t a) {
    uint64_t key = hold_key(a);
    for (int i = 0; i < g_nhold; i++)
        if (g_hold[i].key == key) return g_hold[i].since;
    return -1;
}
// The send tick's list of held things (h) updates the table: new holds start now, the ones let go are dropped.
static void holds_update(const uint64_t *held, int n, double t) {
    plat_mutex_lock(&g_lock);
    double since[HELD_MAX];
    uint64_t keys[HELD_MAX];
    int nk = 0;
    for (int i = 0; i < n; i++) {
        if (!held_here(held[i])) continue;   // moving or settling only: no hold
        uint64_t key = hold_key(held[i]);
        int dup = 0;
        for (int j = 0; j < nk && !dup; j++) dup = keys[j] == key;
        if (dup || nk == HELD_MAX) continue;
        double s = t;
        for (int j = 0; j < g_nhold; j++)
            if (g_hold[j].key == key) s = g_hold[j].since;
        keys[nk] = key, since[nk++] = s;
    }
    for (int i = 0; i < nk; i++) g_hold[i].key = keys[i], g_hold[i].since = since[i];
    g_nhold = nk;
    plat_mutex_unlock(&g_lock);
}
// ---- one owner for a thing nobody holds (TASK-043; PROP-005 stage 1, its "Rules for any synced physics"). Only the owner's
// physics moves a shared thing; every other game shows the owner's pose (objects_follow_tick) and sends nothing for it.
// Held: TASK-035's claims (the earlier grab). Not held (pushed, rolling, falling): the player whose Link is nearest when it
// starts to move owns it, and keeps it while they stay within OWN_RELEASE_M of it: only when they are farther and another
// player is nearer, for OWN_HOLD_S, does it pass to the nearest (Saito, 2026-11-26: "15m is still too close, probably needs
// to latch for much longer, over 50m"; a nearer-by-a-margin rule swapped back and forth between two players standing
// near the same thing). An owner that leaves the game hands it on at once. Every game applies the same rule to the same
// player positions, so they agree; two games both sending one (their pictures of the positions differed for a moment)
// settle on the lower player id (own_heard). MOVE_NEAR_M covers OWN_RELEASE_M so an owner keeps seeing what it owns.
// A thing with no placement is its author's (copies are never sent); a glued build is the holder's (TASK-035).
static int my_id(void);   // below
#define OWN_RELEASE_M 60.0
#define OWN_HOLD_S 5.0
// Test-only overrides (TASK-043 review 3: the hand-over can't be reached at 60 m in the test saves): TOTK_COOP_OWN_RELEASE=<m>,
// TOTK_COOP_OWN_HOLD=<s>; unset in play.
static double own_release_m(void) {
    static double v = -1;
    if (v < 0) { const char *e = cfg_get("TOTK_COOP_OWN_RELEASE"); v = e && atof(e) > 0 ? atof(e) : OWN_RELEASE_M; }
    return v;
}
static double own_hold_s(void) {
    static double v = -1;
    if (v < 0) { const char *e = cfg_get("TOTK_COOP_OWN_HOLD"); v = e && atof(e) > 0 ? atof(e) : OWN_HOLD_S; }
    return v;
}
enum { OWN_MAX = 256 };
// from: the owner it had before this game's rule last handed it on (-1 none): that player's lines still claiming it are
// lines sent before its own game made the same decision, not a dispute (own_heard). vlast/vlast_t: the thing's velocity in
// this game when last seen moving (impulse_from_here sends a change in velocity, not the velocity itself).
// pos/have_pos: where the thing was when the rule last ran on it (own_sweep reruns the rule there while it rests).
static struct { uint64_t key; int owner, cand, from, have_pos; double cand_since, seen, imp_at, vlast_t; float vlast[3], pos[3]; } g_own[OWN_MAX];   // g_lock
static int own_in_use(void) {   // racy read from the stutter line (no g_lock): only a count
    int n = 0;
    for (int k = 0; k < OWN_MAX; k++) n += g_own[k].key != 0;
    return n;
}
static int own_find(uint64_t key, double t) {   // the entry (made when new). Under g_lock.
    int k = 0, old = 0;
    for (; k < OWN_MAX && g_own[k].key != key; k++)
        if (g_own[k].seen < g_own[old].seen) old = k;
    if (k < OWN_MAX) return k;
    k = old, memset(&g_own[k], 0, sizeof g_own[k]), g_own[k].key = key, g_own[k].owner = -1, g_own[k].cand = -1, g_own[k].from = -1, g_own[k].seen = t;
    return k;
}
// ---- one owner per unit (TASK-044; PROP-005 rule 2). A placed thing that belongs to a build (actor_build: glued parts, and
// the game's own builds: a rope bridge's 13 placed boards share one build object, probe br2) is owned as that build, under
// the unit key = the smallest placement hash among the build's placed parts. Every game has the same parts in the same build,
// so every game finds the same key and so the same owner (s44bridge: each board had its own owner; the boards next to the
// kicked one swung in the other game's own physics and went back as 20 pushes). The table of watched build parts (placement
// -> key) is rebuilt each send tick from the watch (moved_objects); a part not in it is its own unit. Under g_lock.
enum { UNIT_PARTS = 512 };
static uint64_t g_unit_ph[UNIT_PARTS], g_unit_key[UNIT_PARTS];
static int g_nunit;
static uint64_t unit_key_ph(uint64_t ph) {
    for (int i = 0; i < g_nunit; i++)
        if (g_unit_ph[i] == ph) return g_unit_key[i];
    return ph;
}
// The owner of placed thing `key` at p now, as this game sees the players. Under g_lock. touch: a real sight of the thing
// (it moved, was sent or heard of): its place is noted and it counts as recently seen; own_sweep's reruns don't.
static int unheld_owner_at(uint64_t key, const float p[3], double t, int touch);
static int unheld_owner(uint64_t key, const float p[3], double t) { return unheld_owner_at(key, p, t, 1); }
static int player_in_my_map_locked(int id, double t);   // below (with someone_in_my_map_locked)
// TASK-132: the players as the owner rule sees them, read once per OWNER_PLAYERS_MS (not per thing: the enemy walk ran this for every
// enemy, each time re-reading Link and every shown player through the actor list, 763 of 3000 reads on the frame's thread). A few
// milliseconds old at most, well under the others' own delay. Under g_lock.
#define OWNER_PLAYERS_MS 20
static struct { uint64_t at_ms; int n, have_me; CoopTag tag[COOP_PLAYERS]; float me[3]; } g_owner_players;
static void owner_players(void) {
    uint64_t now = plat_now_ms();
    if (g_owner_players.at_ms && now - g_owner_players.at_ms < OWNER_PLAYERS_MS) return;
    g_owner_players.at_ms = now;
    g_owner_players.n = coop_player_tags(g_owner_players.tag, COOP_PLAYERS);
    uint64_t link = player_actor();
    g_owner_players.have_me = link && rd(link + POS_AT, g_owner_players.me, 12);
}
static int unheld_owner_at(uint64_t key, const float p[3], double t, int touch) {
    owner_players();
    const CoopTag *tag = g_owner_players.tag;
    int n = g_owner_players.n, id[COOP_PLAYERS + 1], np = 0;
    float d[COOP_PLAYERS + 1];
    const float *me = g_owner_players.me;
    if (g_owner_players.have_me)
        id[np] = my_id(), d[np++] = sqrtf((me[0] - p[0]) * (me[0] - p[0]) + (me[1] - p[1]) * (me[1] - p[1]) + (me[2] - p[2]) * (me[2] - p[2]));
    for (int i = 0; i < n && np < COOP_PLAYERS + 1; i++)
        if (tag[i].id != my_id()) {
            const float *f = tag[i].feet;
            id[np] = tag[i].id, d[np++] = sqrtf((f[0] - p[0]) * (f[0] - p[0]) + (f[1] - p[1]) * (f[1] - p[1]) + (f[2] - p[2]) * (f[2] - p[2]));
        }
    if (!np) return my_id();
    // TASK-044 (s44br2: the host took the bridge as "player 0's (nearest, 40 m)", the guest as "player 1's (nearest, 44 m)"):
    // the tags list only players whose figure is shown now, so a player who is here but not drawn yet was left out and each
    // game took the thing for itself. Players present in this map (as someone_in_my_map_locked counts them) whose position
    // isn't known: no decision at first sight (no owner: nobody sends it) and no hand-over meanwhile; an owner who is present
    // but not shown keeps it (not "gone": only a player who left the map or the game is gone).
    int unknown = -1;
    for (int pid = 0; pid < COOP_PLAYERS && unknown < 0; pid++) {
        if (pid == my_id() || !player_in_my_map_locked(pid, t)) continue;
        int seen = 0;
        for (int i = 0; i < np && !seen; i++) seen = id[i] == pid;
        if (!seen) unknown = pid;
    }
    int near = 0;
    for (int i = 1; i < np; i++)
        if (d[i] < d[near] - 0.01f || (fabsf(d[i] - d[near]) <= 0.01f && id[i] < id[near])) near = i;
    int k = own_find(key, t), cur = -1;
    if (touch) g_own[k].seen = t, memcpy(g_own[k].pos, p, 12), g_own[k].have_pos = 1;
    for (int i = 0; i < np; i++)
        if (id[i] == g_own[k].owner) cur = i;
    if (cur < 0 && g_own[k].owner >= 0 && g_own[k].owner != my_id() && player_in_my_map_locked(g_own[k].owner, t)) {
        g_own[k].cand = -1;   // the owner is here, only not shown: still theirs
        return g_own[k].owner;
    }
    if (unknown >= 0) {   // someone here whose position isn't known: no first-sight decision, no hand-over
        static double said;
        if (g_own[k].owner < 0 && t - said > 10)
            said = t, rt_log("coop: objects: placement %016llx: no owner yet (player %d is here but not shown: position not known)", (unsigned long long)key, unknown);
        g_own[k].cand = -1;
        return g_own[k].owner;
    }
    if (cur < 0) {   // new, or its owner isn't in the game any more
        if (g_own[k].owner >= 0)
            rt_log("coop: objects: placement %016llx: owner %d gone: player %d's (nearest, %.0f m)", (unsigned long long)key, g_own[k].owner,
                   id[near], d[near]);
        else
            rt_log("coop: objects: placement %016llx: player %d's (nearest, %.0f m)", (unsigned long long)key, id[near], d[near]);
        g_own[k].owner = id[near], g_own[k].cand = -1, g_own[k].from = -1;
        return g_own[k].owner;
    }
    if (near == cur || d[cur] <= own_release_m()) { g_own[k].cand = -1; return g_own[k].owner; }
    if (g_own[k].cand != id[near]) g_own[k].cand = id[near], g_own[k].cand_since = t;
    if (t - g_own[k].cand_since >= own_hold_s()) {
        rt_log("coop: objects: placement %016llx: player %d's now (owner %d %.0f m away for %.1f s, player %d at %.0f m)",
               (unsigned long long)key, id[near], g_own[k].owner, d[cur], own_hold_s(), id[near], d[near]);
        g_own[k].from = g_own[k].owner, g_own[k].owner = id[near], g_own[k].cand = -1;
    }
    return g_own[k].owner;
}
// The rule rerun every OWN_SWEEP_S for every thing with an owner, at the place it was last seen (TASK-043 review 3: the
// rule only ran while a thing moved, so a resting thing stayed with an owner who had walked away, even out of its loaded
// area, where a nearby player's push sent to it is lost; and the games could only agree on a hand-over while the thing
// moved). Every game runs it on the same place and the same players, so they hand it over at the same point. Under g_lock.
#define OWN_SWEEP_S 0.25
static void own_sweep(double t) {
    static double next;
    if (t < next) return;
    next = t + OWN_SWEEP_S;
    for (int k = 0; k < OWN_MAX; k++)
        if (g_own[k].key && g_own[k].owner >= 0 && g_own[k].have_pos) unheld_owner_at(g_own[k].key, g_own[k].pos, t, 0);
}
// Another game sent placed thing `key` as its unheld owner: when this game thinks it owns it too, the lower id keeps it;
// an unknown thing takes the sender as its owner. Under g_lock.
static void own_heard(uint64_t key, int sender, double t) {
    int k = own_find(key, t);
    g_own[k].seen = t;
    if (sender == my_id() || sender == g_own[k].owner) return;
    if (g_own[k].owner < 0) { g_own[k].owner = sender; return; }
    // TASK-043 review 3: a hand-over is decided by every game on its own (unheld_owner, in the owner's send tick and in each
    // follower's follow tick), a few frames apart. A line from the player this game is already counting down to hand it to:
    // their game decided first, so it's theirs now. A line from the player this game's rule took it from: sent before
    // their game made the same decision (in flight, or their timer a few frames behind): not a claim.
    if (g_own[k].cand == sender) {
        rt_log("coop: objects: placement %016llx: player %d took it first (this game was about to hand it over): theirs", (unsigned long long)key, sender);
        g_own[k].from = g_own[k].owner, g_own[k].owner = sender, g_own[k].cand = -1;
        return;
    }
    if (g_own[k].from == sender) return;
    if (g_own[k].owner == my_id() && sender < my_id()) {   // both took it at first sight (their pictures of the players differed)
        rt_log("coop: objects: placement %016llx: player %d sends it too: theirs (the lower id)", (unsigned long long)key, sender);
        g_own[k].from = g_own[k].owner, g_own[k].owner = sender, g_own[k].cand = -1;
    }
}

// This game's player lost a thing to an earlier grab (an O line followed in spite of the hold): not sent. Under g_lock.
static int lost_here(uint64_t a, double t) {
    for (int k = 0; k < OBJ_MAX; k++)
        if (g_robj[k].local == a && g_robj[k].lost && t - g_robj[k].seen <= OBJ_FOLLOW_S) return 1;
    return 0;
}

static int is_copy(uint64_t a);   // below: another game's thing copied here
typedef struct { uint64_t a[HELD_MAX]; int n; } HeldScan;
static int held_scan(uint64_t a, const char *name, void *ctx) {
    HeldScan *h = ctx;
    (void)name;
    // held itself, or a part of a held build (every part is sent, so the other games move the set as one: J-027)
    if (h->n < HELD_MAX && (held_by_ultrahand(a) || build_held(actor_build(a))) && !is_copy(a)) h->a[h->n++] = a;   // placed or not
    return 0;
}

typedef struct { uint64_t phash; } ByHash;
static int by_hash(uint64_t a, const char *name, void *ctx) {
    (void)name;
    return placement_hash(a) == ((ByHash *)ctx)->phash;
}

// Test switch TOTK_COOP_OBJ_TEST=<actor name prefix>@<world s> (coop-tests 118): from then on the nearest placed actor
// of that name within 40 m is carried around Link in a 3 m circle 2.5 m up (its body placed here) and sent as if held.
typedef struct { const char *prefix; float me[3]; uint64_t best; float best_d; } NearPrefix;
static int near_prefix(uint64_t a, const char *name, void *ctx) {
    NearPrefix *np = ctx;
    float p[3];
    if (strncmp(name, np->prefix, strlen(np->prefix)) || !rd(a + POS_AT, p, 12)) return 0;   // placed or not
    float d = sqrtf((p[0] - np->me[0]) * (p[0] - np->me[0]) + (p[2] - np->me[2]) * (p[2] - np->me[2]));
    if (d < 40 && (!np->best || d < np->best_d)) np->best = a, np->best_d = d;
    return 0;
}

typedef struct { float me[3]; int n; } NearList;
static int near_list(uint64_t a, const char *name, void *ctx) {   // test aid: placed actors within 30 m, by name
    NearList *nl = ctx;
    float p[3];
    if (nl->n >= 60 || !placement_hash(a) || !rd(a + POS_AT, p, 12)) return 0;
    float d = sqrtf((p[0] - nl->me[0]) * (p[0] - nl->me[0]) + (p[2] - nl->me[2]) * (p[2] - nl->me[2]));
    if (d < 30) rt_log("coop: objects: test: near: %s %.0f m, receiver %s", name, d, held_by_ultrahand(a) ? "held" : "-"), nl->n++;
    return 0;
}

static int prefix_any(uint64_t a, const char *name, void *ctx) {
    (void)a;
    return !strncmp(name, (const char *)ctx, strlen((const char *)ctx));
}

static int obj_live(uint64_t a, const char *name);   // below: a is in the actor list under that name
static uint64_t test_obj_tick(double t) {
    if (!g_test_obj.set || t < g_test_obj.at) return 0;
    // The carried actor must still be in the actor list (TASK-034): a deleted actor's memory still reads its name (as for
    // copies, TASK-032), so the name check below kept carrying it, writing its freed memory and offering it as held, and
    // object sync logged "gone here" for it twice a second. Checked every frame, before anything is written to it.
    if (g_test_obj.a && !obj_live(g_test_obj.a, g_test_obj.name)) {
        rt_log("coop: objects: test: %s %#llx is no longer in the actor list: the carry test stops", g_test_obj.name,
               (unsigned long long)g_test_obj.a);
        g_test_obj.set = 0, g_test_obj.a = 0, g_test_obj.body.actor = 0, g_test_obj.frame.have = 0;
        return 0;
    }
    if (g_test_obj.hold > 0 && t > g_test_obj.at + g_test_obj.hold) {   // let go: from now on it moves on its own
        g_test_obj.set = 0;
        rt_log("coop: objects: test: let go");
        return 0;
    }
    uint64_t link = player_actor();
    float me[3];
    if (!link || !rd(link + POS_AT, me, 12)) return 0;
    char tn[48];
    if (!g_test_obj.a || !actor_name(g_test_obj.a, tn) || strncmp(tn, g_test_obj.prefix, strlen(g_test_obj.prefix))) {
        NearPrefix np = {g_test_obj.prefix, {me[0], me[1], me[2]}, 0, 0};
        each_actor(near_prefix, &np);
        if (!np.best) {
            static double said2;
            if (t - said2 > 10) {
                said2 = t;
                uint64_t a = 0;
                a = each_actor(prefix_any, (void *)g_test_obj.prefix);
                uint64_t pl = 0, h = 0;
                if (a) rd(a + 0x370, &pl, 8), pl ? rd(pl + 0x88, &h, 8) : 0;
                rt_log("coop: objects: test: none with a placement near; first of that name %#llx, placement obj %#llx hash %#llx",
                       (unsigned long long)a, (unsigned long long)pl, (unsigned long long)h);
                NearList nl = {{me[0], me[1], me[2]}, 0};
                each_actor(near_list, &nl);
            }
            return 0;
        }
        g_test_obj.a = np.best, g_test_obj.body.actor = 0, g_test_obj.frame.have = 0;
        if (!actor_name(np.best, g_test_obj.name)) g_test_obj.name[0] = 0;   // its full name, for the actor list check
        rt_log("coop: objects: test: carrying %s %#llx (%.0f m away; %s)", g_test_obj.prefix, (unsigned long long)np.best, np.best_d,
               actor_build(np.best) ? "a part of a build" : "on its own");
    }
    if (g_test_obj.body.actor != g_test_obj.a && body_find_near(g_test_obj.a, &g_test_obj.body, g_test_obj.prefix, 1.5, NULL))
        keep_frame(&g_test_obj.body, (BodyFrame *)&g_test_obj.frame);
    double w = (t - g_test_obj.at) * 0.8;
    float cw = (float)cos(2 * w), sw = (float)sin(2 * w);   // and turned about the up axis as it goes (coop-tests 119)
    float to[3] = {me[0] + 3.0f * (float)cos(w), me[1] + 2.5f, me[2] + 3.0f * (float)sin(w)}, rot[9] = {cw, 0, sw, 0, 1, 0, -sw, 0, cw};
    g_test_obj.body.turn = !actor_build(g_test_obj.a);
    if (g_test_obj.body.actor == g_test_obj.a) body_place(&g_test_obj.body, to, rot);
    place(g_test_obj.a, to);
    wr(g_test_obj.a + ROT_AT, rot, 36);
    static double said;
    float at[3], ar[9];
    if (t - said > 2 && rd(g_test_obj.a + POS_AT, at, 12) && rd(g_test_obj.a + ROT_AT, ar, 36))
    {
        double bp[3] = {0};
        float bq[4] = {0};
        uint64_t arr = body_array();
        if (arr && g_test_obj.body.actor == g_test_obj.a) rd(arr + (uint64_t)g_test_obj.body.slot[0] * BODY_SLOT + BODY_POS, bp, 24), rd(arr + (uint64_t)g_test_obj.body.slot[0] * BODY_SLOT, bq, 16);
        said = t, rt_log("coop: objects: test: carried to %.1f %.1f %.1f, it is at %.1f %.1f %.1f, heading %.0f deg (body %s, slot %d at %.1f %.1f %.1f q %.2f %.2f %.2f %.2f, t %d)", to[0],
                         to[1], to[2], at[0], at[1], at[2], atan2(ar[2], ar[0]) * 180 / M_PI,
                         g_test_obj.body.actor == g_test_obj.a ? "placed" : "not found", g_test_obj.body.slot[0], bp[0], bp[1], bp[2], bq[0], bq[1], bq[2], bq[3], g_test_obj.body.t);
    }
    return g_test_obj.a;
}

// Test switch (Saito's J-025): TOTK_COOP_BUILD_SPAWN=<CmbAct file>@<world s>[~<m>]: the 6,688-byte build record is
// copied into the Autobuild builder ([[[main+0x395f700]]+0x51f0], its record at +0xc50) and the builder's spawn
// main+0x1d3c0d4(builder, &place, 1) is called with a Matrix34 (rows of rotation and position) turned like Link,
// <m> (default 4) m in front of him and 1 m up. The return value and the actors before/after are logged.
static int count_cb(uint64_t a, const char *name, void *ctx) {
    (void)a, (void)name;
    (*(int *)ctx)++;
    return 0;
}

static void test_build_tick(Cpu *c, double t) {
    if (!g_test_build.set || t < g_test_build.at) return;
    g_test_build.set = 0;
    static uint8_t rec[6688];
    FILE *f = fopen(g_test_build.file, "rb");
    size_t got = f ? fread(rec, 1, sizeof rec, f) : 0;
    if (f) fclose(f);
    uint64_t m1 = 0, mgr = 0, builder = 0;
    float me[3], yaw = 0;
    if (got != sizeof rec || !rd(0x700395f700ull, &m1, 8) || !m1 || !rd(m1, &mgr, 8) || !mgr || !rd(mgr + 0x51f0, &builder, 8) ||
        !builder || !game_player_pose(me, &yaw) || !plat_mem_readable(builder + 0xc50, sizeof rec)) {
        rt_log("coop: build spawn test: not done (file %zu bytes of %zu, builder %#llx)", got, sizeof rec, (unsigned long long)builder);
        return;
    }
    memcpy((void *)(uintptr_t)(builder + 0xc50), rec, sizeof rec);
    float cy = cosf(yaw), sy = sinf(yaw), d = (float)g_test_build.ahead;
    static float place[12];
    float m[12] = {cy, 0, sy, me[0] + d * sy, 0, 1, 0, me[1] + 1, -sy, 0, cy, me[2] + d * cy};
    memcpy(place, m, sizeof m);
    int before = 0, after = 0;
    each_actor(count_cb, &before);
    uint64_t r = rt_call(c, 0x7001d3c0d4ull, 3, builder, (uint64_t)(uintptr_t)place, (uint64_t)1);
    each_actor(count_cb, &after);
    rt_log("coop: build spawn test: %s at %.1f %.1f %.1f: returned %#llx; actors %d -> %d", g_test_build.file, place[3], place[7],
           place[11], (unsigned long long)r, before, after);
}

// Objects that move without being held (pushed, kicked, falling, blown up): the game in which one moves sends it, as a
// held one, until it comes to rest. Each game watches the Ultrahand-able actors (a SpecialPowerReceiver) within
// MOVE_NEAR_M of its Link, minus loot (items, weapons, armour: each player's own) and characters; one that moved more
// than MOVE_STEP_M in a tick (20 a second: 0.6 m/s) and isn't the twin of another game's object (followed now, or in
// the last 3 s, as it settles) is sent (coop-tests 124).
#define MOVE_NEAR_M 80.0f   // TASK-043: beyond OWN_RELEASE_M, so an owner still watches what it owns (was 40)
#define MOVE_STEP_M 0.03f
#define MOVE_MAX 256   // the watch over 80 m (TASK-043; 160 before)
static struct { uint64_t a; float p[3]; } g_watch[MOVE_MAX];
static int g_nwatch;

// Copies this game spawned of other games' things (no placement): never sent from here, whatever they do (only the
// game they came from owns them; sent back, they'd be copied again and again: coop-tests 126).
#define COPIES_MAX 512
static uint64_t g_copies[COPIES_MAX];
static int g_ncopies;
static void copy_remember(uint64_t a) {
    for (int i = 0; i < g_ncopies; i++)
        if (g_copies[i] == a) return;
    g_copies[g_ncopies < COPIES_MAX ? g_ncopies++ : (int)(a >> 4) % COPIES_MAX] = a;
}
static int is_copy(uint64_t a) {
    for (int i = 0; i < g_ncopies; i++)
        if (g_copies[i] == a) return 1;
    return 0;
}

static int followed_lately(uint64_t a, double t) {   // under g_lock or not: reads only
    if (is_copy(a)) return 1;
    for (int k = 0; k < OBJ_MAX; k++)
        if (g_robj[k].local == a && t - g_robj[k].seen < 3.0) return 1;
    return 0;
}

// Over MOVE_MAX within MOVE_NEAR_M (TASK-043 review 5): the nearest MOVE_MAX are watched (the farthest one is replaced by a
// nearer one), not the first in the actor list, so what drops out is what lies farthest from Link. A thing already being
// sent (sending[] in objects_send_tick) is sent until it rests whether watched or not; a resting thing beyond the nearest
// MOVE_MAX that starts to move (only something other than this game's Link can move it there) isn't sent until it is
// among them again.
typedef struct { float me[3]; uint64_t a[MOVE_MAX]; float d2[MOVE_MAX]; int n, far, over; } MoveScan;
static int move_scan(uint64_t a, const char *name, void *ctx) {
    MoveScan *m = ctx;
    if (!strncmp(name, "Item_", 5) || !strncmp(name, "Weapon_", 7) || !strncmp(name, "Armor_", 6) ||
        !strncmp(name, "Enemy_", 6) || !strncmp(name, "Npc_", 4) || !strncmp(name, "Animal_", 7) || !strcmp(name, "Player") ||
        strstr(name, "Zonau_BlockMaster"))   // a Flux Construct's own blocks and core: each game's enemy builds its own
        return 0;                            // (TASK-035; coop-tests 162: the host got 66 loose blocks)
    // TASK-044 (PROP-005 rule 6): any thing with a rigid body that is placed (it exists in every world: barrels, crates,
    // rocks, logs Ultrahand can't take), and of the unplaced only the Ultrahand-able ones (what players make and carry:
    // devices, planks, a cut tree's logs). An unplaced body in general is as likely a companion's avatar, an enemy's held
    // thing or an effect (prototype pf1: a companion copied, the other game's camera underground); the ones belonging to
    // an enemy, NPC or animal are also kept out by their links (owned_kids_update).
    uint64_t comps = 0, rc = 0, pc = 0, body = 0;
    float p[3];
    if (!rd(a + 0x228, &comps, 8) || !comps || !rd(a + POS_AT, p, 12)) return 0;
    int grab = rd(comps + 0x480, &rc, 8) && rc;
    if (!grab && !(rd(comps + 0x50, &pc, 8) && pc && rd(pc + 0x20, &body, 8) && body && placement_hash(a))) return 0;
    float dx = p[0] - m->me[0], dz = p[2] - m->me[2], d2 = dx * dx + dz * dz;
    if (!(d2 < MOVE_NEAR_M * MOVE_NEAR_M)) return 0;
    if (m->n < MOVE_MAX) {
        m->a[m->n] = a, m->d2[m->n] = d2;
        if (d2 > m->d2[m->far]) m->far = m->n;
        m->n++;
        return 0;
    }
    m->over++;
    if (d2 >= m->d2[m->far]) return 0;
    m->a[m->far] = a, m->d2[m->far] = d2;
    for (int i = 0; i < m->n; i++)
        if (m->d2[i] > m->d2[m->far]) m->far = i;
    return 0;
}

// PROP-005: what an enemy made or holds is the enemy's (Saito: "the main core and anything linked to it"): a child in the
// game's link table of a Flux Construct near Link (its blocks, the rocks it flings: prototype run pf3, the guest's
// Construct's Rock_Weapons were sent, the host made copies and its own Construct reached for them: green beams to them) is
// never sent as an object. Refreshed every send tick; non-block children logged once each kind.
static int flux_children(uint64_t core, uint64_t *out, int max);   // below
enum { ENEMY_KIDS = 256 };
static uint64_t g_enemy_kids[ENEMY_KIDS];
static int g_nenemy_kids;
typedef struct { float me[3]; uint64_t core[8]; int n; } CoreScan;
static int core_scan(uint64_t a, const char *name, void *ctx) {
    CoreScan *c = ctx;
    float p[3];
    if (c->n < 8 && !strncmp(name, "Enemy_Zonau_BlockMaster", 23) && rd(a + POS_AT, p, 12)) {
        float dx = p[0] - c->me[0], dz = p[2] - c->me[2];
        if (dx * dx + dz * dz < MOVE_NEAR_M * MOVE_NEAR_M) c->core[c->n++] = a;
    }
    return 0;
}
static void enemy_kids_update(const float me[3]) {
    CoreScan cs = {{me[0], me[1], me[2]}, {0}, 0};
    each_actor(core_scan, &cs);
    g_nenemy_kids = 0;
    static char said[16][48];
    static int nsaid;
    for (int i = 0; i < cs.n; i++) {
        int n = flux_children(cs.core[i], g_enemy_kids + g_nenemy_kids, ENEMY_KIDS - g_nenemy_kids);
        for (int k = 0; k < n; k++) {
            char nm[48];
            if (!actor_name(g_enemy_kids[g_nenemy_kids + k], nm) || !strncmp(nm, "Zonau_BlockMaster", 17)) continue;
            int known = 0;
            for (int j = 0; j < nsaid && !known; j++) known = !strcmp(said[j], nm);
            if (!known && nsaid < 16) snprintf(said[nsaid++], 48, "%s", nm), rt_log("coop: flux: the Construct %#llx also holds %s (its own: not sent)", (unsigned long long)cs.core[i], nm);
        }
        g_nenemy_kids += n;
    }
}
static int enemy_kid(uint64_t a);   // below: also every thing linked to an enemy, NPC or animal (TASK-044)

// ---- things that belong to an actor synced another way (TASK-044; PROP-005 rules 2, 4, 5). The game keeps a table of
// {parent, child} actor links: [[a+0x168]+0x2c8], 16-byte entries, capacity u32 [c1+0x2c0] (750 here), one table shared by
// many actors (c1 is a manager: 135 actors on one, 2 managers seen; probes 2026-11-26 linkhdr.py / wagonlinks.py). A roaming
// vendor's caravan is one group in it: Npc_HorseBuyer_01 <-> GameRomHorseForStreetVender <-> GameRomHorseSaddle_07_WithWagon
// <-> Obj_CaravanWagon_A_01 <-> 4 x AsbObj_WoodWheel_A_03, none placed; each game runs its own vendor, so each game has the
// whole caravan, and sending its wagon and wheels as loose things made a second caravan in the other world that collided with
// that game's own (coop-tests 181: 24-180 wheel copies a run, the frame rate down a fifth). So: starting from every enemy, NPC
// and animal within MOVE_NEAR_M of Link, everything reached through these links (both directions) that has no placement is
// that actor's (owned_kid): never sent as a loose thing, never pushed. The walk goes on only through unplaced things and never
// through Link, so a placed thing an NPC is linked to (a shop's stand) stays a shared object, and Link's own things stay his.
#define KIDS_MAX 512
#define LINK_MGRS 4
#define LINK_CAP_MAX 4096
#define KIDS_ROOT_M (MOVE_NEAR_M + 20.0f)   // parents a little beyond the watch: their things are known before they come into it
#define KIDS_EVERY_S 0.25                   // links change when things are made or let go: 4 walks a second
static uint64_t g_owned_kids[KIDS_MAX];
static int g_nowned_kids;
// Sticky (soak44: a Bokoblin's Rock_Weapon is linked to it while held and loses the link when thrown, then looked like a loose
// thing and was sent: 26 copies of thrown rocks): a thing once found as an actor's stays that actor's for its lifetime (by
// address and name, so a reused address under another name doesn't inherit it). "Projectiles by their shooter".
#define KIDMEM 1024
static struct { uint64_t a; char name[40]; } g_kidmem[KIDMEM];
static int g_kidmem_next;
static int kidmem_has(uint64_t a) {
    char nm[48];
    for (int i = 0; i < KIDMEM; i++)
        if (g_kidmem[i].a == a) return actor_name(a, nm) && !strncmp(nm, g_kidmem[i].name, sizeof g_kidmem[i].name - 1);
    return 0;
}
static double g_kids_s, g_kids_max_s;   // time in the walk since the last budget line, and its longest walk
static int g_kids_walks, g_kids_set, g_kids_roots, g_kids_passes;
typedef struct { float me[3]; uint64_t root[64]; int nroot; uint64_t mgr[LINK_MGRS]; int nmgr; uint64_t link; } RootScan;
static int root_scan(uint64_t a, const char *name, void *ctx) {
    RootScan *r = ctx;
    uint64_t c1 = 0;
    if (rd(a + 0x168, &c1, 8) && c1 > 0x100000000ull) {
        int k = 0;
        while (k < r->nmgr && r->mgr[k] != c1) k++;
        if (k == r->nmgr && r->nmgr < LINK_MGRS) r->mgr[r->nmgr++] = c1;
    }
    if (r->nroot >= 64 || !(!strncmp(name, "Enemy_", 6) || !strncmp(name, "Npc_", 4) || !strncmp(name, "Animal_", 7))) return 0;
    float p[3];
    if (!rd(a + POS_AT, p, 12)) return 0;
    float dx = p[0] - r->me[0], dz = p[2] - r->me[2];
    if (dx * dx + dz * dz < KIDS_ROOT_M * KIDS_ROOT_M) r->root[r->nroot++] = a;
    return 0;
}
static int in_set(const uint64_t *v, int n, uint64_t a) {
    for (int i = 0; i < n; i++)
        if (v[i] == a) return 1;
    return 0;
}
static void owned_kids_update(const float me[3], int force) {
    static int on = -1;   // test switch TOTK_COOP_LINK_KIDS=0: no walk (A/B runs)
    if (on < 0) on = !(cfg_get("TOTK_COOP_LINK_KIDS") && !strcmp(cfg_get("TOTK_COOP_LINK_KIDS"), "0"));
    if (!on) { g_nowned_kids = 0; return; }
    static double next;
    double now = now_s();
    if (now < next && !force) return;
    next = now + KIDS_EVERY_S;
    uint64_t t_ns = plat_now_ns();   // wall clock (now_s is the world clock: it doesn't move inside a frame)
    int passes = 0;
    static RootScan r;
    memset(&r, 0, sizeof r), memcpy(r.me, me, 12), r.link = player_actor();
    each_actor(root_scan, &r);
    static uint64_t S[KIDS_MAX + 64];
    int ns = 0, nk0 = 0;
    for (int i = 0; i < r.nroot; i++) S[ns++] = r.root[i];
    // TASK-044 (TASK-052's cause, josh 2026-11-27: the guest's fused flamethrower, no placement, was sent as a moving thing,
    // made in the host's world and switched on by device sync: real fire killed the host). This game's Link is a root too:
    // his equipment and what is fused to it hang off him in the same table (probe lg1: Player -> Weapon_Sword_101 ->
    // Item_Enemy_151 the fused horn; Player -> shield, bow, quiver, armour, battery), so they are his, never sent or switched
    // on as copies (the figure draws them, TASK-013). A thing his player holds by Ultrahand is never taken (TASK-035 sends it).
    if (r.link && ns < KIDS_MAX + 64) S[ns++] = r.link;
    nk0 = ns;
    static uint64_t tab[LINK_CAP_MAX * 2];
    static struct { uint64_t mgr; int cap; } said[LINK_MGRS];
    for (int m = 0; m < r.nmgr; m++) {
        uint32_t cap = 0;
        uint64_t T = 0;
        if (!rd(r.mgr[m] + 0x2c0, &cap, 4) || !cap || cap > LINK_CAP_MAX || !rd(r.mgr[m] + 0x2c8, &T, 8) || !T ||
            !rd(T, tab, (size_t)cap * 16))
            continue;
        int known = 0;
        for (int k = 0; k < LINK_MGRS && !known; k++) known = said[k].mgr == r.mgr[m];
        for (int k = 0; k < LINK_MGRS && !known; k++)
            if (!said[k].mgr) { said[k].mgr = r.mgr[m], said[k].cap = (int)cap, known = 1, rt_log("coop: objects: link table %#llx: %u entries (manager %#llx)", (unsigned long long)T, cap, (unsigned long long)r.mgr[m]); }
        for (int pass = 0, grew = 1; pass < 8 && grew; pass++) {   // the caravan is 4 links deep
            grew = 0, passes++;
            for (uint32_t i = 0; i < cap && ns < KIDS_MAX + 64; i++) {
                uint64_t a = tab[i * 2], b = tab[i * 2 + 1];
                if (a < 0x100000000ull || b < 0x100000000ull || a >= 0x800000000000ull || b >= 0x800000000000ull) continue;
                int ia = in_set(S, ns, a), ib = in_set(S, ns, b);
                uint64_t add = ia && !ib ? b : ib && !ia ? a : 0;
                if (!add || add == r.link || placement_hash(add) || held_here(add)) continue;
                char nm[48];
                if (!actor_name(add, nm) || !strcmp(nm, "Player")) continue;
                S[ns++] = add, grew = 1;
            }
        }
    }
    double took = (double)(plat_now_ns() - t_ns) / 1e9;
    g_kids_s += took, g_kids_walks++, g_kids_set = ns, g_kids_roots = r.nroot, g_kids_passes = passes;
    if (took > g_kids_max_s) g_kids_max_s = took;
    g_nowned_kids = 0;
    for (int i = nk0; i < ns && g_nowned_kids < KIDS_MAX; i++)
        if (!in_set(r.root, r.nroot, S[i]) && S[i] != r.link) {
            g_owned_kids[g_nowned_kids++] = S[i];
            char nm[48];
            if (!kidmem_has(S[i]) && actor_name(S[i], nm))
                g_kidmem[g_kidmem_next].a = S[i], snprintf(g_kidmem[g_kidmem_next].name, sizeof g_kidmem[0].name, "%s", nm),
                g_kidmem_next = (g_kidmem_next + 1) % KIDMEM;
        }
    static char said_kind[32][48];
    static int nsaid_kind;
    for (int i = 0; i < g_nowned_kids; i++) {   // once per kind: what belongs to an actor synced another way
        char nm[48];
        if (!actor_name(g_owned_kids[i], nm)) continue;
        int known = 0;
        for (int j = 0; j < nsaid_kind && !known; j++) known = !strcmp(said_kind[j], nm);
        if (!known && nsaid_kind < 32) snprintf(said_kind[nsaid_kind++], 48, "%s", nm), rt_log("coop: objects: %s belongs to an enemy, NPC, animal or this game's Link through the game's links: each game's own, not sent", nm);
    }
}
static int enemy_kid(uint64_t a) {
    for (int i = 0; i < g_nenemy_kids; i++)
        if (g_enemy_kids[i] == a) return 1;
    for (int i = 0; i < g_nowned_kids; i++)
        if (g_owned_kids[i] == a) return 1;
    return kidmem_has(a);
}

// Copies (another game's things with no placement) that moved this tick: copy_push_from_here decides whether this game pushed it.
static uint64_t g_copy_moved[8];
static int g_ncopy_moved;
// Actors that moved since the last tick (into out, at most max).
static int moved_objects(double t, uint64_t *out, int max) {
    g_ncopy_moved = 0;
    static MoveScan m;
    uint64_t link = player_actor();
    if (!link || !rd(link + POS_AT, m.me, 12)) return 0;
    m.n = 0, m.far = 0, m.over = 0;
    each_actor(move_scan, &m);
    static double said_over;
    if (m.over && t - said_over > 30)
        said_over = t, rt_log("coop: objects: %d more things within %.0f m than the watch holds (%d): the farthest left out", m.over, MOVE_NEAR_M, MOVE_MAX);
    enemy_kids_update(m.me);
    owned_kids_update(m.me, 0);
    {   // the unit table (one owner per build): every watched placed part of a build -> the smallest placement in its build
        static uint64_t bld[MOVE_MAX], ph[MOVE_MAX], key[MOVE_MAX];
        int np = 0;
        for (int i = 0; i < m.n; i++) {
            uint64_t b = actor_build(m.a[i]), h = b ? placement_hash(m.a[i]) : 0;
            if (h) bld[np] = b, ph[np] = h, key[np] = h, np++;
        }
        for (int i = 0; i < np; i++)
            for (int j = 0; j < np; j++)
                if (bld[j] == bld[i] && ph[j] < key[i]) key[i] = ph[j];
        plat_mutex_lock(&g_lock);
        g_nunit = 0;
        for (int i = 0; i < np && g_nunit < UNIT_PARTS; i++)
            g_unit_ph[g_nunit] = ph[i], g_unit_key[g_nunit++] = key[i];
        plat_mutex_unlock(&g_lock);
        static int said;
        if (np && !said++) rt_log("coop: objects: %d placed parts of builds in the watch: each build owned as one unit", np);
    }
    int n = 0;
    static struct { uint64_t a; float p[3]; } now_w[MOVE_MAX];
    for (int i = 0; i < m.n; i++) {
        float p[3];
        if (!rd(m.a[i] + POS_AT, p, 12)) continue;
        now_w[i].a = m.a[i], memcpy(now_w[i].p, p, 12);
        for (int j = 0; j < g_nwatch; j++)
            if (g_watch[j].a == m.a[i]) {
                // TASK-044 review (the raft): measured from the anchor (where it was when it last counted as moving), not the
                // last tick: at ~60 ticks a second MOVE_STEP_M per tick meant 1.8 m/s, so a thing the world moves slowly (a raft
                // settling on the water after the load drifts up to 0.66 m/s, 1.1 cm a tick: probe raft1) was never sent and
                // each game's water moved its own. Any 3 cm since the anchor counts, however slowly it built up.
                float dx = p[0] - g_watch[j].p[0], dy = p[1] - g_watch[j].p[1], dz = p[2] - g_watch[j].p[2];
                if (!(dx * dx + dy * dy + dz * dz > MOVE_STEP_M * MOVE_STEP_M)) memcpy(now_w[i].p, g_watch[j].p, 12);   // keep the anchor
                if (dx * dx + dy * dy + dz * dz > MOVE_STEP_M * MOVE_STEP_M && is_copy(m.a[i]) && g_ncopy_moved < 8)
                    g_copy_moved[g_ncopy_moved++] = m.a[i];   // TASK-044: a copy moved here (copy_push_from_here)
                if (dx * dx + dy * dy + dz * dz > MOVE_STEP_M * MOVE_STEP_M && n < max && !followed_lately(m.a[i], t)) {
                    // a thing with no placement that starts to move: the link walk runs now (once a tick), so a thrown or
                    // fired thing is known as its shooter's before it could be sent (soak44: sent one line before the walk)
                    static uint64_t checked[256];
                    static int nchecked;
                    if (!placement_hash(m.a[i]) && !in_set(checked, nchecked < 256 ? nchecked : 256, m.a[i])) {
                        static double forced_at = -1;
                        if (forced_at != t) owned_kids_update(m.me, 1), forced_at = t;
                        checked[nchecked++ % 256] = m.a[i];
                    }
                    if (!enemy_kid(m.a[i])) out[n++] = m.a[i];
                }
                break;
            }
    }
    memcpy(g_watch, now_w, sizeof now_w[0] * (size_t)m.n), g_nwatch = m.n;
    return n;
}

// Test switch TOTK_COOP_OBJ_DROP=<name prefix>@<world s> (coop-tests 124): the nearest actor of that name is lifted 4 m
// once (its body and place) and let fall, without being sent: only the moving-object watch can send it.
// A push through the game's own physics (TASK-043; found by a static read of the code, Fable, 2026-11-26): an actor's main
// rigid body is main+0x2b49040(actor) (= [[[actor+0x228]+0x50]+0x20]+0x150), and main+0x567750(rb, &v m/s, 0) sets its linear
// velocity as the AI node OneShotPhysicsRigidBodySetVelocityMps does (~400 callers): a request the physics applies at its
// next step, which also wakes a resting body. Writing the body array's velocity directly does nothing to a resting body
// (r43a/b, r43d/e: a kicked rock never moved). A push rock is an ordinary dynamic body (9000 kg).
#define ACTOR_RIGID_BODY 0x7002b49040ull
#define RB_SET_VELOCITY 0x7000567750ull
static int actor_push(Cpu *c, uint64_t actor, const float v[3]) {
    uint64_t rb = rt_call(c, ACTOR_RIGID_BODY, 1, actor);
    if (!rb) return 0;
    static float vel[3];   // the game may clamp it in place (the motion's maximum speed)
    memcpy(vel, v, 12);
    rt_call(c, RB_SET_VELOCITY, 3, rb, (uint64_t)(uintptr_t)vel, (uint64_t)0);
    return 1;
}

// A gameplay push on a body this tick (TASK-044; Fable static read 2026-11-27, scratchpad fable-push/): every gameplay
// velocity change (weapon/arrow/explosion hits through the hit-record impulse applier main+0x312718, the point/linear impulse
// calls 0x29ae114 / 0x44be18, AI and device pushes, our own actor_push) ends in main+0x567750 / 0x25a1f0, which only queue a
// request on the rigid body: a pending-change record [rb+0x60], flags u32 +0xd4 (bit 0x80 linear velocity at +0x44, bit 0x100
// angular at +0x50), taken by the next physics step. The solver's own corrections (a copy placed into the ground thrown out,
// g123l: -61.7 m/s) never go through it. So a pending linear request on a copy = this game's gameplay pushed it, and the
// request minus the body's current velocity (rb+0xf8) is the push. Not covered: Link's body bumping into it (the solver's
// contact response; no gameplay call), lost and counted.
static int body_pending_push(uint64_t a, float dv[3]) {
    uint64_t comps = 0, pc = 0, body = 0, rb = 0, pend = 0;
    uint32_t fl = 0;
    float req[3], cur[3];
    if (!rd(a + 0x228, &comps, 8) || !comps || !rd(comps + 0x50, &pc, 8) || !pc || !rd(pc + 0x20, &body, 8) || !body ||
        !rd(body + 0x150, &rb, 8) || !rb || !rd(rb + 0x60, &pend, 8) || !pend || !rd(pend + 0xd4, &fl, 4) || !(fl & 0x80) ||
        !rd(pend + 0x44, req, 12) || !rd(rb + 0xf8, cur, 12) || !isfinite(req[0] + req[1] + req[2] + cur[0] + cur[1] + cur[2]))
        return 0;
    for (int i = 0; i < 3; i++) dv[i] = req[i] - cur[i];
    return 1;
}
static int push_by_pending(void) {   // TOTK_COOP_PUSH_SIGNAL=velocity: the old test (velocity after the step), for A/B runs
    static int v = -1;
    if (v < 0) v = !(cfg_get("TOTK_COOP_PUSH_SIGNAL") && !strcmp(cfg_get("TOTK_COOP_PUSH_SIGNAL"), "velocity"));
    return v;
}

// Test switch TOTK_COOP_OBJ_KICK=<name prefix>@<world s>[~<m/s>] (TASK-043): the nearest actor of that name gets a push in
// this game only, as a hit would give it: its body's linear velocity set to <m/s> (default 6) along Link's facing plus 2 m/s
// up. In the owner's game it moves and is sent; in another game it is an impulse for the owner (J lines).
static void test_break_tick(Cpu *c, double t) {   // TASK-025 (see the switches' parse)
    if (g_test_break.set && t >= g_test_break.at) {
        g_test_break.set = 0;
        uint64_t link = player_actor();
        NearPrefix np = {g_test_break.prefix, {0, 0, 0}, 0, 0};
        if (link && rd(link + POS_AT, np.me, 12)) each_actor(near_prefix, &np);
        uint64_t comps = 0, lc = 0;
        int ok = np.best && np.best_d <= g_test_break.dist && rd(np.best + 0x228, &comps, 8) && comps && rd(comps + 0x1c8, &lc, 8) && lc;
        if (!ok) rt_log("coop: break test: %s (with a Life component) not found within %.0f m (nearest %.0f m)", g_test_break.prefix,
                        g_test_break.dist, np.best_d);
        else {
            rt_call(c, 0x7001b4b738ull, 4, lc, (uint64_t)g_test_break.cause, (uint64_t)0, (uint64_t)0);
            rt_log("coop: break test: %s %#llx placement %016llx, %.0f m away: the game's death request, cause %d", g_test_break.prefix,
                   (unsigned long long)np.best, (unsigned long long)placement_hash(np.best), np.best_d, g_test_break.cause);
        }
    }
    static double next;
    if (!g_nbreak_watch || t < next) return;
    next = t + 5;
    for (int i = 0; i < g_nbreak_watch; i++) {
        ByHash bh = {g_break_watch[i]};
        uint64_t a = each_actor(by_hash, &bh);
        char nm[48] = "";
        if (a) actor_name(a, nm);
        rt_log("coop: break watch: placement %016llx %s%s%s (life %d)", (unsigned long long)g_break_watch[i], a ? "present: " : "absent",
               nm, "", a ? life_get(a) : 0);
    }
}
static void test_kick_tick(Cpu *c, double t) {
    if (!g_test_kick.set || t < g_test_kick.at) return;
    g_test_kick.set = 0;
    uint64_t link = player_actor();
    NearPrefix np = {g_test_kick.prefix, {0, 0, 0}, 0, 0};
    float yaw, me[3];
    if (!link || !game_player_pose(me, &yaw)) return;
    memcpy(np.me, me, 12);
    each_actor(near_prefix, &np);
    if (!np.best) {
        rt_log("coop: objects: kick test: %s not found", g_test_kick.prefix);
        return;
    }
    float v[3] = {(float)g_test_kick.speed * sinf(yaw), 2.0f, (float)g_test_kick.speed * cosf(yaw)};
    if (!actor_push(c, np.best, v)) { rt_log("coop: objects: kick test: %s has no rigid body", g_test_kick.prefix); return; }
    rt_log("coop: objects: kick test: %s %#llx pushed (%.1f %.1f %.1f m/s, %.0f m away)", g_test_kick.prefix, (unsigned long long)np.best,
           v[0], v[1], v[2], np.best_d);
}

static void test_drop_tick(double t) {
    if (!g_test_drop.set || t < g_test_drop.at) return;
    g_test_drop.set = 0;
    uint64_t link = player_actor();
    NearPrefix np = {g_test_drop.prefix, {0, 0, 0}, 0, 0};
    if (!link || !rd(link + POS_AT, np.me, 12)) return;
    each_actor(near_prefix, &np);
    Body b;
    float p[3];
    if (!np.best || !rd(np.best + POS_AT, p, 12) || !body_find_near(np.best, &b, g_test_drop.prefix, 1.5, NULL)) {
        rt_log("coop: objects: drop test: nothing found");
        return;
    }
    p[1] += 4;
    b.near = 0;   // keep its rotation: the plain position write
    body_place(&b, p, NULL);
    place(np.best, p);
    rt_log("coop: objects: drop test: %s %#llx lifted 4 m to fall", g_test_drop.prefix, (unsigned long long)np.best);
}

// Test switch (Saito's J-028): TOTK_COOP_BOND_TEST=<actor>@<world s>[~<gap m>]: two of <actor> spawned 3 m in front of
// Link (0.5 m up), side by side <gap> m apart; once both have their physics, glued with the game's immediate glue
// main+0x1c05a98(receiverA, 0, rigidBodyB = main+0x456d70(physB, 0), &frameA, &frameB), the frames the identity at the
// midpoint (TOTK_COOP_BOND_FRAMES=node: frameA the identity, frameB at the midpoint, as the AI node passes them); the
// pointers and the build links [receiver+0x28] logged before, after and 1 s after.
static uint64_t comp_at(uint64_t a, uint32_t off) {
    uint64_t comps = 0, c = 0;
    return rd(a + 0x228, &comps, 8) && comps && rd(comps + off, &c, 8) ? c : 0;
}
static uint64_t build_of(uint64_t a) {
    uint64_t rc = comp_at(a, 0x480), b = 0;
    return rc && rd(rc + 0x28, &b, 8) ? b : 0;
}

static void test_bond_tick(Cpu *c, double t) {
    if (!g_test_bond.stage || t < g_test_bond.at) return;
    if (g_test_bond.stage == 1) {
        float me[3], yaw;
        if (!game_player_pose(me, &yaw)) return;
        float fx = sinf(yaw), fz = cosf(yaw), rx = cosf(yaw), rz = -sinf(yaw), g = (float)g_test_bond.gap;
        float a[3] = {me[0] + 3 * fx, me[1] + 0.5f, me[2] + 3 * fz};
        float b[3] = {a[0] + g * rx, a[1], a[2] + g * rz};
        memcpy(g_test_bond.pa, a, 12), memcpy(g_test_bond.pb, b, 12);
        spawn(c, g_test_bond.name, a);
        spawn(c, g_test_bond.name2, b);
        g_test_bond.stage = 2, g_test_bond.t1 = t;
        rt_log("coop: bond test: %s and %s spawned %.1f m apart", g_test_bond.name, g_test_bond.name2, g);
        return;
    }
    if (g_test_bond.stage == 2) {
        if (t - g_test_bond.t1 > 8) { rt_log("coop: bond test: gave up (no physics in 8 s)"); g_test_bond.stage = 0; return; }
        Bind ba = {.name = g_test_bond.name}, bb = {.name = g_test_bond.name2};
        memcpy(ba.pos, g_test_bond.pa, 12), memcpy(bb.pos, g_test_bond.pb, 12);
        ba.radius = bb.radius = 0.6f;
        each_actor(bind_match, &ba);
        bb.avoid[bb.navoid++] = ba.best;
        each_actor(bind_match, &bb);
        g_test_bond.a = ba.best, g_test_bond.b = bb.best;
        uint64_t a = g_test_bond.a, b = g_test_bond.b, ra = a ? comp_at(a, 0x480) : 0, pa = a ? comp_at(a, 0x50) : 0,
                 pb = b ? comp_at(b, 0x50) : 0, ja = a ? comp_at(a, 0x288) : 0, physA = 0, physB = 0, d8 = 0;
        if (pa) rd(pa + 0x20, &physA, 8);
        if (pb) rd(pb + 0x20, &physB, 8);
        if (physA) rd(physA + 0xd8, &d8, 8);
        if (!a || !b || !ra || !physA || !physB || !ja || !d8) return;   // not ready yet
        rt_log("coop: bond test: A %#llx B %#llx receiverA %#llx physA %#llx physB %#llx joints %#llx", (unsigned long long)a,
               (unsigned long long)b, (unsigned long long)ra, (unsigned long long)physA, (unsigned long long)physB, (unsigned long long)ja);
        uint64_t rbB = rt_call(c, 0x7000456d70ull, 2, physB, (uint64_t)0);
        float p1[3], p2[3];
        rd(a + POS_AT, p1, 12), rd(b + POS_AT, p2, 12);
        static float fA[12], fB[12];
        float mid[12] = {1, 0, 0, (p1[0] + p2[0]) / 2, 0, 1, 0, (p1[1] + p2[1]) / 2, 0, 0, 1, (p1[2] + p2[2]) / 2};
        float ident[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
        memcpy(fA, g_test_bond.node_frames ? ident : mid, sizeof fA), memcpy(fB, mid, sizeof fB);
        if (g_test_bond.local_frames) {   // each part's own offset to the midpoint (the parts spawn unturned)
            float la[12] = {1, 0, 0, mid[3] - p1[0], 0, 1, 0, mid[7] - p1[1], 0, 0, 1, mid[11] - p1[2]};
            float lb[12] = {1, 0, 0, mid[3] - p2[0], 0, 1, 0, mid[7] - p2[1], 0, 0, 1, mid[11] - p2[2]};
            memcpy(fA, la, sizeof fA), memcpy(fB, lb, sizeof fB);
        }
        uint64_t before_a = build_of(a), before_b = build_of(b);
        rt_call(c, 0x7001c05a98ull, 5, ra, (uint64_t)0, rbB, (uint64_t)(uintptr_t)fA, (uint64_t)(uintptr_t)fB);
        rt_log("coop: bond test: glued (%s frames): rbB %#llx; build A %#llx B %#llx before -> %#llx %#llx after",
               g_test_bond.node_frames ? "node" : g_test_bond.local_frames ? "local" : "midpoint", (unsigned long long)rbB, (unsigned long long)before_a,
               (unsigned long long)before_b, (unsigned long long)build_of(a), (unsigned long long)build_of(b));
        g_test_bond.stage = 3, g_test_bond.t1 = t;
        return;
    }
    if (g_test_bond.stage == 3 && t - g_test_bond.t1 >= 1) {
        float p1[3] = {0}, p2[3] = {0};
        rd(g_test_bond.a + POS_AT, p1, 12), rd(g_test_bond.b + POS_AT, p2, 12);
        rt_log("coop: bond test: 1 s later: build A %#llx B %#llx; A at %.2f %.2f %.2f, B at %.2f %.2f %.2f (%.2f m apart)",
               (unsigned long long)build_of(g_test_bond.a), (unsigned long long)build_of(g_test_bond.b), p1[0], p1[1], p1[2], p2[0],
               p2[1], p2[2], sqrtf((p1[0] - p2[0]) * (p1[0] - p2[0]) + (p1[1] - p2[1]) * (p1[1] - p2[1]) + (p1[2] - p2[2]) * (p1[2] - p2[2])));
        g_test_bond.stage = 0;
    }
}

// An actor's AI blackboard (TASK-014; engine-hooks.md "AI blackboard"): bb = [[[actor+0x228]+0]+0x10]. Its **bool**
// section, as the game's own lookup reads it (main+0xca24e0..0xca2804, the time bomb's AI resolving
// "TimerBarrelBomb_IsDamaged" by name): names = [bb+0x190] (an array of char *), their count u32 [bb+0x188]; values =
// [bb+0x1a0] (one byte per bool), their count u32 [bb+0x198]; a key's index = its position in the names. (The
// {murmur3, index} tables at bb+0xa0.. are a hash index; the arrays after them are not the bools' values: coop-tests 155.)
// Returns the key's value byte, 0 if not found.
static uint64_t bb_bool_at(uint64_t actor, const char *key, uint64_t *second) {
    uint64_t comps = 0, c0 = 0, bb = 0, names = 0, vals = 0;
    uint32_t nn = 0, nv = 0;
    if (second) *second = 0;
    if (!rd(actor + 0x228, &comps, 8) || !comps || !rd(comps, &c0, 8) || !c0 || !rd(c0 + 0x10, &bb, 8) || !bb) return 0;
    if (!rd(bb + 0x188, &nn, 4) || !rd(bb + 0x190, &names, 8) || !rd(bb + 0x198, &nv, 4) || !rd(bb + 0x1a0, &vals, 8)) return 0;
    if (!nn || nn > 512 || !plausible(names) || !plausible(vals)) return 0;
    size_t kl = strlen(key);
    for (uint32_t i = 0; i < nn && i < nv; i++) {
        uint64_t sp = 0;
        char nm[96];
        if (!rd(names + (uint64_t)i * 8, &sp, 8) || !plausible(sp) || !rd(sp, nm, kl + 1 < sizeof nm ? kl + 1 : sizeof nm)) continue;
        if (!memcmp(nm, key, kl) && nm[kl] == 0) return vals + i;
    }
    return 0;
}

// Research switch (TASK-014): TOTK_COOP_BB_SET=<name prefix>@<s>:<key>=<0|1> sets that blackboard bool of the nearest such
// actor once, and logs the value before, after, and 0.5 s later (TimerBarrelBomb_IsDamaged arms a time bomb's fuse).
static void bbset_tick(double t) {
    static uint64_t at_b;
    static double check_at;
    if (check_at && t >= check_at) {
        uint8_t v = 0xff;
        rd(at_b, &v, 1);
        rt_log("coop: bb set: %s 0.5 s later: %d", g_test_bbset.key, v);
        check_at = 0;
    }
    if (!g_test_bbset.set || t < g_test_bbset.at) return;
    g_test_bbset.set = 0;
    uint64_t link = player_actor(), second = 0;
    NearPrefix np = {g_test_bbset.prefix, {0, 0, 0}, 0, 0};
    if (!link || !rd(link + POS_AT, np.me, 12)) return;
    each_actor(near_prefix, &np);
    uint64_t a = np.best ? bb_bool_at(np.best, g_test_bbset.key, &second) : 0;
    if (!a) { rt_log("coop: bb set: %s on %s: not found", g_test_bbset.key, g_test_bbset.prefix); return; }
    uint8_t was = 0, now = 0, v = (uint8_t)(g_test_bbset.val != 0);
    rd(a, &was, 1), wr(a, &v, 1), rd(a, &now, 1);
    rt_log("coop: bb set: %s %#llx %s at %#llx: %d -> %d (read back %d)", g_test_bbset.prefix,
           (unsigned long long)np.best, g_test_bbset.key, (unsigned long long)a, was, v, now);
    at_b = a, check_at = t + 0.5;
}

// Research switch (TASK-014): TOTK_COOP_BB_FIND=<name prefix>@<s>:<key> searches the nearest such actor's component
// objects ([actor+0x228] table; 0x800 bytes each), the objects they point to (0x800) and those objects' pointees (0x400)
// for the u32 murmur3 hash of <key> (a blackboard key, e.g. TimerBarrelBomb_IsDamaged) and logs each place found with
// the 16 bytes after it (up to 24 places).
static void bbfind_tick(double t) {
    if (!g_test_bbfind.set || t < g_test_bbfind.at) return;
    g_test_bbfind.set = 0;
    uint32_t h = game_flag_hash(g_test_bbfind.key);
    uint64_t link = player_actor(), comps = 0;
    NearPrefix np = {g_test_bbfind.prefix, {0, 0, 0}, 0, 0};
    if (!link || !rd(link + POS_AT, np.me, 12)) return;
    each_actor(near_prefix, &np);
    if (!np.best || !rd(np.best + 0x228, &comps, 8) || !comps) { rt_log("coop: bb find: no %s", g_test_bbfind.prefix); return; }
    rt_log("coop: bb find: %s %#llx, key %s = %08x", g_test_bbfind.prefix, (unsigned long long)np.best, g_test_bbfind.key, h);
    static uint64_t tbl[0xc0];
    static uint8_t b1[0x800], b2[0x800], b3[0x400];
    rd(comps, tbl, sizeof tbl);
    int found = 0, n2 = 0;
    for (int k = 0; k < 0xc0 && found < 24; k++) {
        if (!plausible(tbl[k]) || !rd(tbl[k], b1, sizeof b1)) continue;
        for (int o = 0; o + 4 <= (int)sizeof b1 && found < 24; o += 4)
            if (!memcmp(b1 + o, &h, 4)) {
                uint32_t w[4]; memcpy(w, b1 + o + 4, (size_t)(o + 20 <= (int)sizeof b1 ? 16 : 0));
                rt_log("coop: bb find: [[a+0x228]+%#x]+%#x: then %08x %08x %08x %08x", k * 8, o, w[0], w[1], w[2], w[3]), found++;
            }
        for (int o1 = 0; o1 < (int)sizeof b1 && found < 24 && n2 < 4000; o1 += 8) {
            uint64_t p; memcpy(&p, b1 + o1, 8);
            if (!plausible(p) || !rd(p, b2, sizeof b2)) continue;
            n2++;
            for (int o = 0; o + 20 <= (int)sizeof b2 && found < 24; o += 4)
                if (!memcmp(b2 + o, &h, 4)) {
                    uint32_t w[4]; memcpy(w, b2 + o + 4, 16);
                    rt_log("coop: bb find: [[[a+0x228]+%#x]+%#x]+%#x: then %08x %08x %08x %08x", k * 8, o1, o, w[0], w[1], w[2], w[3]), found++;
                }
            for (int o2 = 0; o2 < (int)sizeof b2 && found < 24; o2 += 8) {
                uint64_t q; memcpy(&q, b2 + o2, 8);
                if (!plausible(q) || !rd(q, b3, sizeof b3)) continue;
                for (int o = 0; o + 20 <= (int)sizeof b3 && found < 24; o += 4)
                    if (!memcmp(b3 + o, &h, 4)) {
                        uint32_t w[4]; memcpy(w, b3 + o + 4, 16);
                        rt_log("coop: bb find: [[[[a+0x228]+%#x]+%#x]+%#x]+%#x: then %08x %08x %08x %08x", k * 8, o1, o2, o, w[0], w[1], w[2], w[3]), found++;
                    }
            }
        }
    }
    rt_log("coop: bb find: %d place(s)", found);
    uint64_t c0 = 0, bb = 0, q[64];   // the object the key tables hang off: [[[a+0x228]+0]+0x10], as qwords
    if (rd(comps, &c0, 8) && c0 && rd(c0 + 0x10, &bb, 8) && bb && rd(bb, q, sizeof q))
        for (int i = 0; i < 64; i += 4)
            rt_log("coop: bb find: bb %#llx +%#05x: %016llx %016llx %016llx %016llx", (unsigned long long)bb, i * 8,
                   (unsigned long long)q[i], (unsigned long long)q[i + 1], (unsigned long long)q[i + 2], (unsigned long long)q[i + 3]);
}

// Test switch TOTK_COOP_OBJ_WATCH=<name prefix>@<s1>,<s2>: once a second between those times, the nearest actor of that
// name (this game's own or another player's copy) and its place and heading are logged; for comparing where a thing
// rests in each game.
static void watch_tick(double t) {
    if (!g_test_watch.prefix[0] || t < g_test_watch.t1 || t > g_test_watch.t2 || t < g_test_watch.next) return;
    g_test_watch.next = t + (cfg_get("TOTK_COOP_OBJ_WATCH_SLOT") ? 0.25 : 1.0);
    uint64_t link = player_actor();
    NearPrefix np = {g_test_watch.prefix, {0, 0, 0}, 0, 0};
    if (!link || !rd(link + POS_AT, np.me, 12)) return;
    each_actor(near_prefix, &np);
    float p[3], r[9];
    if (!np.best || !rd(np.best + POS_AT, p, 12) || !rd(np.best + ROT_AT, r, 36)) { rt_log("coop: watch: no %s", g_test_watch.prefix); return; }
    uint64_t c0 = 0, o = 0;   // a device's "on" byte as far as known (coop-devices.md): [[[a+0x228]+0]+0x340]+0x104
    uint8_t on = 0xff;
    if (rd(np.best + 0x228, &c0, 8) && c0 && rd(c0, &c0, 8) && c0 && rd(c0 + 0x340, &o, 8) && o) rd(o + 0x104, &on, 1);
    rt_log("coop: watch: t %.0f %s %#llx%s at %.3f %.3f %.3f heading %.1f, on-byte %d", t, g_test_watch.prefix, (unsigned long long)np.best,
           is_copy(np.best) ? " (a copy)" : "", p[0], p[1], p[2], atan2f(r[2], r[8]) * 57.29578f, on == 0xff ? -1 : on);
    static int dump = -1;   // TOTK_COOP_OBJ_WATCH_SLOT=1: its body slot's 0x80 bytes as 32 floats too (finding the velocities)
    if (dump < 0) dump = cfg_get("TOTK_COOP_OBJ_WATCH_SLOT") != NULL;
    static Body wb;
    if (dump && (wb.actor == np.best || body_find_near(np.best, &wb, g_test_watch.prefix, 1.5, NULL))) {
        float f[32];
        uint64_t arr = body_array();
        if (arr && rd(arr + (uint64_t)wb.slot[0] * BODY_SLOT, f, sizeof f)) {
            char buf[600];
            int n = 0;
            for (int i = 0; i < 32 && n < (int)sizeof buf - 16; i++) n += snprintf(buf + n, sizeof buf - (size_t)n, " %x:%.3g", i * 4, f[i]);
            rt_log("coop: watch: slot %d:%s", wb.slot[0], buf);
        }
    }
}

// Zonai devices running (J-031, J-033; Saito's saito-physics.md "Device on-state"): a device's on-state is the u8 at
// [[[actor+0x228]+0]+0x6a0]+0x38 (0 off, non-zero on); it is switched by the steering stick's message,
// main+0x2b76c34(Link+0x378, &{u32 dest = [actor+0x380], u32 0x6b510000 on / 0x6b510001 off, u8 0}, 0).
static int dev_state(uint64_t a) {
    uint64_t c = 0, c0 = 0, o = 0;
    uint8_t v = 0;
    if (!rd(a + 0x228, &c, 8) || !c || !rd(c, &c0, 8) || !c0 || !rd(c0 + 0x6a0, &o, 8) || !o || !rd(o + 0x38, &v, 1)) return -1;
    return v;
}
static long long dev_message(Cpu *c, uint64_t a, uint32_t type);
static long long dev_switch(Cpu *c, uint64_t a, int on) { return dev_message(c, a, on ? 0x6b510000u : 0x6b510001u); }
// Posts a message of `type` from Link's transceiver to the actor (main+0x2b76c34; the steering stick's on/off are 0x6b510000/1)
static long long dev_message(Cpu *c, uint64_t a, uint32_t type) {
    uint64_t link = player_actor();
    uint32_t dest = 0;
    if (!link || !rd(a + 0x380, &dest, 4)) return -1;
    static struct { uint32_t dest, type; uint8_t flag, pad[7]; } msg;
    memset(&msg, 0, sizeof msg);
    msg.dest = dest, msg.type = type;
    return (long long)(int32_t)rt_call(c, 0x7002b76c34ull, 3, link + 0x378, (uint64_t)(uintptr_t)&msg, (uint64_t)0);
}
// The devices whose on/off is sent (Saito's J-033 list: they don't move themselves; a fan only while it stands still).
static int dev_sent_kind(const char *name) {
    static const char *const kinds[] = {"SpObj_FlameThrower_", "SpObj_SnowMachine_", "SpObj_FlashLight_", "SpObj_Beamos_",
                                        "SpObj_Cannon_", "SpObj_WaterPump_", "SpObj_CookSetOnFire_", "SpObj_SpringPiston_",
                                        "SpObj_WindGenerator_"};
    for (size_t i = 0; i < sizeof kinds / sizeof kinds[0]; i++)
        if (!strncmp(name, kinds[i], strlen(kinds[i]))) return 1;
    return 0;
}

// This game's devices near Link (not copies): a change of on-state goes to the others as "V <placement hash> <actor id>
// <state>" (placement 0 for a thing with no placement: the actor id is what its U lines carry), and an "on" is repeated
// every DEV_RESEND_S (a copy made later, a guest who joined later). Devices being sent as moving are left out: their
// motion is mirrored, their copies are never switched (Saito's J-031 pair test: a switched copy fights the mirroring).
#define DEV_MAX 24
#define DEV_RESEND_S 3.0
typedef struct { const float *me; uint64_t a[DEV_MAX]; int n; } DevScan;
static int dev_scan(uint64_t a, const char *name, void *ctx) {
    DevScan *d = ctx;
    float p[3];
    // a part of a build is left out: the build's motion is mirrored, and a copy switched on pushes its build away from the
    // mirrored place (Saito's J-034: a fan glued to a cart; only lone devices get on/off)
    // TASK-044 (TASK-052): nor a device that belongs to an enemy, NPC, animal or this game's Link (a flamethrower fused to his
    // shield): on/off for it would switch on a copy in the others' worlds
    if (d->n >= DEV_MAX || !dev_sent_kind(name) || is_copy(a) || actor_build(a) || enemy_kid(a) || !rd(a + POS_AT, p, 12)) return 0;
    float dx = p[0] - d->me[0], dy = p[1] - d->me[1], dz = p[2] - d->me[2];
    if (dx * dx + dy * dy + dz * dz < 60.0f * 60.0f) d->a[d->n++] = a;
    return 0;
}
static void devices_send_tick(double t) {
    static struct { uint64_t a; int st, shared; double sent; float pos[3]; } known[DEV_MAX];
    static double next;
    if (t < next) return;
    next = t + 0.25;
    uint64_t link = player_actor();
    float me[3];
    if (!link || !rd(link + POS_AT, me, 12)) return;
    DevScan d = {me, {0}, 0};
    each_actor(dev_scan, &d);
    for (int i = 0; i < d.n; i++) {
        uint64_t a = d.a[i];
        int st = dev_state(a);
        if (st < 0) continue;
        int k = 0;
        while (k < DEV_MAX && known[k].a != a) k++;
        if (k == DEV_MAX) {   // new: remembered as it is (a device found off is not news)
            k = 0;
            while (k < DEV_MAX && known[k].a) {
                int alive = 0;
                for (int j = 0; j < d.n && !alive; j++) alive = d.a[j] == known[k].a;
                if (!alive) break;
                k++;
            }
            if (k == DEV_MAX) continue;
            known[k].a = a, known[k].st = 0, known[k].sent = 0, known[k].shared = 0, rd(a + POS_AT, known[k].pos, 12);
        }
        float p[3];
        int moving = 0;
        if (rd(a + POS_AT, p, 12)) {
            float dx = p[0] - known[k].pos[0], dy = p[1] - known[k].pos[1], dz = p[2] - known[k].pos[2];
            moving = dx * dx + dy * dy + dz * dz > 0.1f * 0.1f;   // over 0.4 m/s: its motion is mirrored instead
            memcpy(known[k].pos, p, 12);
        }
        int changed = (st != 0) != (known[k].st != 0);
        if (!changed && !(st && t - known[k].sent >= DEV_RESEND_S)) continue;
        if (moving) { known[k].st = st; continue; }
        if (!placement_hash(a) && !known[k].shared) {   // the others need a copy to switch: sent once as a thing
            plat_mutex_lock(&g_lock);
            if (g_nforce < 8) g_force_send[g_nforce++] = a;
            plat_mutex_unlock(&g_lock);
            known[k].shared = 1;
        }
        char line[96];
        int n = snprintf(line, sizeof line, "V %llx %llx %d\n", (unsigned long long)placement_hash(a), (unsigned long long)a, st);
        plat_mutex_lock(&g_lock);
        obj_out_put(line, n);
        plat_mutex_unlock(&g_lock);
        if (changed) {
            char nm[48] = "";
            actor_name(a, nm);
            rt_log("coop: devices: %s %#llx switched %s here: sent to the others", nm, (unsigned long long)a, st ? "on" : "off");
        }
        known[k].st = st, known[k].sent = t;
    }
}

// Another game's device state (a V line, the network thread): applied on the game thread (devices_follow_tick).
static struct { uint64_t phash, uid; int st, set; } g_dev_in[DEV_MAX];   // under g_lock
static void devices_line(const char *line) {
    unsigned long long ph = 0, uid = 0;
    int st = 0;
    if (sscanf(line, "V %llx %llx %d", &ph, &uid, &st) != 3) return;
    plat_mutex_lock(&g_lock);
    int k = 0, free_k = -1;
    for (; k < DEV_MAX && !(g_dev_in[k].set && g_dev_in[k].phash == ph && g_dev_in[k].uid == uid); k++)
        if (free_k < 0 && !g_dev_in[k].set) free_k = k;
    if (k == DEV_MAX) k = free_k;
    if (k >= 0) g_dev_in[k].phash = ph, g_dev_in[k].uid = uid, g_dev_in[k].st = st, g_dev_in[k].set = 1;
    plat_mutex_unlock(&g_lock);
}
static void devices_follow_tick(Cpu *c) {
    plat_mutex_lock(&g_lock);
    for (int k = 0; k < DEV_MAX; k++) {
        if (!g_dev_in[k].set) continue;
        uint64_t a = 0;
        if (g_dev_in[k].phash) {
            ByHash bh = {g_dev_in[k].phash};
            a = each_actor(by_hash, &bh);
        } else
            for (int j = 0; j < OBJ_MAX && !a; j++)
                if (!g_robj[j].phash && g_robj[j].uid == g_dev_in[k].uid && g_robj[j].local && g_robj[j].frame.have) a = g_robj[j].local;
        if (!a) continue;   // no copy (yet): the next resend comes in DEV_RESEND_S
        int want = g_dev_in[k].st != 0, st = dev_state(a);
        g_dev_in[k].set = 0;
        if (actor_build(a)) continue;   // a part of a build here: mirrored, never switched (J-034)
        if (st < 0 || (st != 0) == want) continue;
        char nm[48] = "";
        actor_name(a, nm);
        long long seq = dev_switch(c, a, want);
        rt_log("coop: devices: %s %#llx switched %s here (the other player's), message %lld", nm, (unsigned long long)a, want ? "on" : "off", seq);
    }
    plat_mutex_unlock(&g_lock);
}

// Research switch (J-031, Saito's saito-physics.md "Devices running"): TOTK_COOP_DEVICE_MSG=<name prefix>@<s>[:on|off]
// posts the steering stick's message to the nearest actor of that name, once, on the game thread:
// main+0x2b76c34(Link+0x378 (his transceiver), &{u32 dest = [actor+0x380], u32 type 0x6b510000 (off 0x6b510001), u8 0}, 0),
// which returns the message's sequence number.
static void devmsg_tick(Cpu *c, double t) {
    int k = 0;
    while (k < 4 && !(g_test_devmsgs[k].set && t >= g_test_devmsgs[k].at)) k++;
    if (k == 4) return;
    g_test_devmsg = g_test_devmsgs[k];
    g_test_devmsgs[k].set = 0;
    uint64_t link = player_actor();
    NearPrefix np = {g_test_devmsg.prefix, {0, 0, 0}, 0, 0};
    if (!link || !rd(link + POS_AT, np.me, 12)) return;
    each_actor(near_prefix, &np);
    uint32_t dest = 0, me = 0;
    if (!np.best || !rd(np.best + 0x380, &dest, 4)) { rt_log("coop: device msg: no %s near", g_test_devmsg.prefix); return; }
    rd(link + 0x380, &me, 4);
    uint32_t type = g_test_devmsg.type ? g_test_devmsg.type : g_test_devmsg.off ? 0x6b510001u : 0x6b510000u;
    long long seq = dev_message(c, np.best, type);
    rt_log("coop: device msg: %s %#llx id %#x <- Link id %#x: type %#x posted, sequence %lld", g_test_devmsg.prefix,
           (unsigned long long)np.best, dest, me, type, seq);
}

// Research switch (J-031): TOTK_COOP_POKE=<name prefix>@<s>:<comp>,<o1>,<o2>=<byte> writes that byte at
// [[[actor+0x228]+comp]+o1]+o2 of the nearest actor of that name, once (hex offsets).
static void poke_tick(double t) {
    if (!g_test_poke.set || t < g_test_poke.at) return;
    g_test_poke.set = 0;
    uint64_t link = player_actor(), comps = 0, c1 = 0, c2 = 0;
    NearPrefix np = {g_test_poke.prefix, {0, 0, 0}, 0, 0};
    if (!link || !rd(link + POS_AT, np.me, 12)) return;
    each_actor(near_prefix, &np);
    if (!np.best || !rd(np.best + 0x228, &comps, 8) || !rd(comps + g_test_poke.comp, &c1, 8) || !c1 || !rd(c1 + g_test_poke.o1, &c2, 8) || !c2) {
        rt_log("coop: poke: path not found");
        return;
    }
    uint8_t was = 0, v = (uint8_t)g_test_poke.val;
    rd(c2 + g_test_poke.o2, &was, 1);
    wr(c2 + g_test_poke.o2, &v, 1);
    rt_log("coop: poke: %s %#llx [[[a+0x228]+%#x]+%#x]+%#x: %u -> %u", g_test_poke.prefix, (unsigned long long)np.best, g_test_poke.comp,
           g_test_poke.o1, g_test_poke.o2, was, v);
}

// Research switch (J-031: where a Zonai device keeps "on"): TOTK_COOP_DIFF_PROBE=<name prefix>@<s1>,<s2>: at s1 the
// nearest actor of that name: its component objects ([actor+0x228] table, 0x400 bytes each) and the objects those point
// to (0x200 bytes each) are copied; at s2 the bytes that went 0 -> 1 (and 1 -> 0) are logged as component+offset paths.
#define DIFF_REG 3000
static struct { uint64_t addr; uint16_t comp, o1; uint8_t lvl; uint8_t *buf; } g_diff[DIFF_REG];
static int g_ndiff;
static void diff_tick(double t) {
    if (!g_test_diff.stage) return;
    if (g_test_diff.stage == 1 && t >= g_test_diff.t1) {
        uint64_t link = player_actor();
        NearPrefix np = {g_test_diff.prefix, {0, 0, 0}, 0, 0};
        if (!link || !rd(link + POS_AT, np.me, 12)) return;
        each_actor(near_prefix, &np);
        uint64_t comps = 0;
        if (!np.best || !rd(np.best + 0x228, &comps, 8) || !comps) return;
        static uint64_t tbl[0xc0];
        rd(comps, tbl, sizeof tbl);
        for (int k = 0; k < 0xc0 && g_ndiff < DIFF_REG; k++) {
            if (!plausible(tbl[k])) continue;
            uint8_t *b = malloc(0x400);
            if (!b || !rd(tbl[k], b, 0x400)) { free(b); continue; }
            g_diff[g_ndiff].addr = tbl[k], g_diff[g_ndiff].comp = (uint16_t)(k * 8), g_diff[g_ndiff].o1 = 0, g_diff[g_ndiff].lvl = 1;
            g_diff[g_ndiff++].buf = b;
            for (int o = 0; o < 0x400 && g_ndiff < DIFF_REG; o += 8) {
                uint64_t q;
                memcpy(&q, b + o, 8);
                if (!plausible(q)) continue;
                uint8_t *b2 = malloc(0x200);
                if (!b2 || !rd(q, b2, 0x200)) { free(b2); continue; }
                g_diff[g_ndiff].addr = q, g_diff[g_ndiff].comp = (uint16_t)(k * 8), g_diff[g_ndiff].o1 = (uint16_t)o, g_diff[g_ndiff].lvl = 2;
                g_diff[g_ndiff++].buf = b2;
            }
        }
        rt_log("coop: diff probe: %s %#llx: %d regions copied", g_test_diff.prefix, (unsigned long long)np.best, g_ndiff);
        g_test_diff.stage = 2;
        return;
    }
    if (g_test_diff.stage == 2 && t >= g_test_diff.t2) {
        int n = 0;
        for (int i = 0; i < g_ndiff && n < 120; i++) {
            int size = g_diff[i].lvl == 1 ? 0x400 : 0x200;
            uint8_t now[0x400];
            if (!rd(g_diff[i].addr, now, (size_t)size)) continue;
            for (int o = 0; o < size && n < 120; o++) {
                uint8_t a = g_diff[i].buf[o], b = now[o];
                if (!((a == 0 && b == 1) || (a == 1 && b == 0))) continue;
                if (g_diff[i].lvl == 1)
                    rt_log("coop: diff probe: [[a+0x228]+%#x]+%#x: %d -> %d", g_diff[i].comp, o, a, b);
                else
                    rt_log("coop: diff probe: [[[a+0x228]+%#x]+%#x]+%#x: %d -> %d", g_diff[i].comp, g_diff[i].o1, o, a, b);
                n++;
            }
        }
        rt_log("coop: diff probe: %d byte flips logged", n);
        g_test_diff.stage = 0;
    }
}

// This game's held objects (the game's thread, 20 times a second).
// ---- which map each game is in (TASK-019). Shrines, caves and other "bancs" are separate maps with their own
// coordinates near the origin: a thing sent from a shrine and copied into another game's MainField lands at a meaningless
// place outside its loaded area, and the copy crashed the receiver (the 2026-11-25 play test: Josh's push rock in
// Dungeon062, main+0x63de50). So every object line carries the sender's map ("@<banc>" at the end: older builds stop
// reading before it), each game says its map in a "B <player> <banc>" line about once a second (the host passes it on), a
// game sends nothing while no other player is in its map, the host passes object lines only to guests in that map, and a
// receiver drops a line from another map. Players whose map isn't known (an older build) get everything, as before.
#define MAP_SAY_S 1.0     // how often a game says its map
#define MAP_KNOWN_S 10.0  // a player's map is taken as known this long after it last said it
#define OBJ_SPAWN_REACH_M 250.0   // a copy is never made farther than this from this game's Link (the loaded area, as RESPAWN_REACH_M)
static char g_map[64];                                       // this game's map (Sequence_CurrentBanc), under g_lock
static struct { char map[64]; double at; } g_peer_map[COOP_PLAYERS];   // the others' maps, by player id, under g_lock

static void map_tick(void) {   // the game thread
    char banc[64] = "";
    if (!game_str64_get(game_flag_hash("Sequence_CurrentBanc"), banc) || !banc[0]) return;
    plat_mutex_lock(&g_lock);
    int changed = strcmp(banc, g_map) != 0;
    if (changed) memcpy(g_map, banc, sizeof g_map);
    plat_mutex_unlock(&g_lock);
    if (changed) rt_log("coop: objects: this game is in map '%s' now", banc);
}
// A "B" line: player <id> is in map <banc> (the network threads).
static void map_line(const char *line) {
    int id = -1;
    char banc[64] = "";
    if (sscanf(line, "B %d %63s", &id, banc) != 2 || id < 0 || id >= COOP_PLAYERS) return;
    plat_mutex_lock(&g_lock);
    int changed = strcmp(banc, g_peer_map[id].map) != 0;
    memcpy(g_peer_map[id].map, banc, sizeof banc), g_peer_map[id].at = now_s();
    plat_mutex_unlock(&g_lock);
    if (changed) rt_log("coop: objects: player %d is in map '%s'", id, banc);
}
static void map_forget(int id) {   // the host: a guest left
    if (id < 0 || id >= COOP_PLAYERS) return;
    plat_mutex_lock(&g_lock);
    g_peer_map[id].map[0] = 0, g_peer_map[id].at = 0;
    plat_mutex_unlock(&g_lock);
}
// Player <id>'s map as last said ("" when not known): under g_lock.
static const char *peer_map_locked(int id, double t) {
    return id >= 0 && id < COOP_PLAYERS && g_peer_map[id].map[0] && t - g_peer_map[id].at < MAP_KNOWN_S ? g_peer_map[id].map : "";
}
static int my_id(void) { return g_role == 1 ? 0 : g_my_id; }
// The ground around the others (coop_ground.inc): each game says which ground its own map collision is on, about once a second,
// in an "f <player> <field>" line (0 = not the overworld: a shrine, a cave map, a loading screen; 1 = the surface and sky; 2 = the
// Depths), read from its ground manager (StaticCompoundBodyMgr: scene name +0x940, field set +0xb61). Older builds ignore it.
static int g_my_field = -1;                                                   // this game's (-1 not read yet)
static struct { int field; double at; } g_peer_field[COOP_PLAYERS];          // the others', by player id, under g_lock
static void field_line(const char *line) {   // the network threads
    int id = -1, f = -1;
    if (sscanf(line, "f %d %d", &id, &f) != 2 || id < 0 || id >= COOP_PLAYERS || f < 0 || f > 2) return;
    plat_mutex_lock(&g_lock);
    int changed = g_peer_field[id].field != f || !g_peer_field[id].at;
    g_peer_field[id].field = f, g_peer_field[id].at = now_s();
    plat_mutex_unlock(&g_lock);
    if (changed) rt_log("ground: player %d is on %s", id, f == 2 ? "the Depths" : f == 1 ? "the surface" : "another map");
}
#include "coop_solo.inc"   // TASK-169: single-player areas (from the server) and carry Koroks: kept local in every game
// Is any other player possibly in this game's map (in it, or its map not known)? Under g_lock. With no map of our own
// yet: yes. The host counts its connected guests; a guest counts the host and the other guests it has heard a map from
// (another guest on an older build says none, so a guest alone in a shrine with one doesn't send it objects: the host
// still passes on what others send).
static int map_send_all(void) {
    static int v = -1;
    if (v < 0) { const char *e = cfg_get("TOTK_COOP_MAP_SEND_ALL"); v = e && atoi(e) > 0; }
    return v;
}
static int someone_in_my_map_locked(double t) {
    if (!g_map[0] || map_send_all()) return 1;
    for (int id = 0; id < COOP_PLAYERS; id++) {
        if (id == my_id()) continue;
        const char *m = peer_map_locked(id, t);
        // TASK-119: player 0 is here only when we joined a hosting game (a server has none; it was counted present for good,
        // so every owner decision waited for a player 0 who never comes: unheld_owner_at's "position not known")
        int present = g_role == 1 ? relay_live(id) : (id == 0 && ref_id() == 0) || m[0];
        if (present && (!m[0] || !strcmp(m, g_map))) return 1;
    }
    return 0;
}
// Is player id in this game's map (or possibly: its map not known), as someone_in_my_map_locked counts players? Under g_lock.
static int player_in_my_map_locked(int id, double t) {
    if (id == my_id()) return 1;
    const char *m = peer_map_locked(id, t);
    int present = g_role == 1 ? relay_live(id) : (id == 0 && ref_id() == 0) || m[0];   // TASK-119: as above
    return present && (!g_map[0] || !m[0] || !strcmp(m, g_map));
}
// The map an object line was sent from ("" for an older sender: no "@" field).
static void line_map(const char *line, size_t len, char out[64]) {
    out[0] = 0;
    const char *at = memchr(line, '@', len);
    if (!at) return;
    size_t n = 0;
    for (at++; at < line + len && *at != '\n' && *at != ' ' && n < 63; at++) out[n++] = *at;
    out[n] = 0;
}

// ---- a push by a game that doesn't own the thing (TASK-043): its own physics would move it, but it shows the owner's pose
// (objects_follow_tick zeroes the body's velocities at every placement). So the velocity the game gave it since the last
// placement (body slot +0x60, linear, m/s: coop-tests 138) is this game's push: over IMPULSE_MIN_MS it goes to the others as
// "J <placement> <uid> dvx dvy dvz @map" (at most every IMPULSE_EVERY_S per thing). J is a CHANGE in velocity (TASK-043
// review 1): the owner adds it to what its own body is doing (rigid body +0xf8) and sets the sum through the game's physics
// (actor_push), so a second player's kick on a rolling rock adds to the roll instead of replacing it.
#define IMPULSE_MIN_MS 1.5      // gravity alone adds ~0.2 m/s between two placements: well below
#define IMPULSE_EVERY_S 0.1
enum { IMP_MAX = 16 };
// received, to apply on the game thread (g_lock); set: not a push but the velocity a thing this game just took over had in
// its owner's game (follow tick, at a hand-over), set as it is
static struct { uint64_t ph, uid; float v[3]; int set; char name[48]; } g_imp[IMP_MAX];
static int g_nimp;
// A placed thing moved in this game while no line of its owner's made it a followed thing (this game's Link or an
// explosion pushed it, or it is this game's own): its velocity from the rigid body's own cache (rb+0xf8, rb = the actor's
// main rigid body [[[actor+0x228]+0x50]+0x20]+0x150, read without a game call) is noted for every such thing (so a thing
// that has just passed from this game to another doesn't count its roll as a push), and for another player's thing the
// CHANGE since it was last seen moving (none within VLAST_S: it was resting, so the change is the velocity) goes to the
// owner as a J line, at most every IMPULSE_EVERY_S per thing (r43g: the guest's kick of the host's rock was lost, as it
// wasn't followed yet; TASK-043 review 1: r43m sent the kick's absolute velocity, then again from the follow tick).
#define VLAST_S 0.1   // the send tick is ~60 a second: a thing seen moving 6 ticks ago and not since was resting
static void impulse_from_here(uint64_t a, uint64_t ph, double t, int mine) {
    uint64_t comps = 0, pc = 0, body = 0, rb = 0;
    float v[3], dv[3];
    if (!rd(a + 0x228, &comps, 8) || !comps || !rd(comps + 0x50, &pc, 8) || !pc || !rd(pc + 0x20, &body, 8) || !body ||
        !rd(body + 0x150, &rb, 8) || !rb || !rd(rb + 0xf8, v, 12) || !isfinite(v[0] + v[1] + v[2]))
        return;
    plat_mutex_lock(&g_lock);
    int k = own_find(ph, t);
    int fresh = t - g_own[k].vlast_t <= VLAST_S;
    for (int i = 0; i < 3; i++) dv[i] = v[i] - (fresh ? g_own[k].vlast[i] : 0);
    memcpy(g_own[k].vlast, v, 12), g_own[k].vlast_t = t;
    // TASK-044 (s44br4: the guest's own rope physics settling a bridge the owner had stopped sending came back as 14 pushes):
    // only this game's gameplay request counts (the pending-request signal, as on the follow path); motion with none (its own
    // physics settling it, or Link's body bumping it: no gameplay call) is counted, not sent
    if (!mine && push_by_pending()) {
        float pv[3];
        int big = dv[0] * dv[0] + dv[1] * dv[1] + dv[2] * dv[2] > IMPULSE_MIN_MS * IMPULSE_MIN_MS;
        (void)pv;   // it has moved, so the request is gone (taken by the step that moved it): pending_push_tick sends it
        g_push_unsent += big, dv[0] = dv[1] = dv[2] = 0;
    }
    if (!mine && dv[0] * dv[0] + dv[1] * dv[1] + dv[2] * dv[2] > IMPULSE_MIN_MS * IMPULSE_MIN_MS && t - g_own[k].imp_at >= IMPULSE_EVERY_S) {
        memcpy(v, dv, 12);
        g_own[k].imp_at = t;
        char line[160], tag[70] = "";
        if (g_map[0]) snprintf(tag, sizeof tag, " @%s", g_map);
        int n = snprintf(line, sizeof line, "J %llx 0 %.3f %.3f %.3f%s\n", (unsigned long long)ph, v[0], v[1], v[2], tag);
        obj_out_put(line, n);
        static int said;
        if (said++ < 40) rt_log("coop: objects: placement %016llx (player %d's) moved here (%.1f %.1f %.1f m/s more than %s): the push sent to its owner",
                                (unsigned long long)ph, g_own[k].owner, v[0], v[1], v[2], fresh ? "a tick ago" : "at rest");
    }
    plat_mutex_unlock(&g_lock);
}

// A copy of another game's thing with no placement moved here while no line of its author's is being followed (w44a: the
// author sends a thing only while it moves, so the guest's kick of the host's resting plank hit an unfollowed copy and
// went nowhere): the change in its velocity (as impulse_from_here: rb+0xf8 minus the velocity when last seen moving) goes to
// its author as a J addressed to it. Under g_lock.
static void copy_push_from_here(uint64_t a, double t) {
    int k = 0;
    while (k < OBJ_MAX && !(g_robj[k].local == a && !g_robj[k].phash && g_robj[k].uid)) k++;
    if (k == OBJ_MAX) return;
    RemoteObj *o = &g_robj[k];
    if (t - o->seen <= OBJ_FOLLOW_S || o->r_owner < 0) return;   // followed now: the follow tick measures it
    if (o->in_set || o->src_build) return;   // a part of a build: its net push isn't read yet (g126l: parts at -90 m/s, see the follow tick)
    uint64_t comps = 0, pc = 0, body = 0, rb = 0;
    float v[3], dv[3];
    if (!rd(a + 0x228, &comps, 8) || !comps || !rd(comps + 0x50, &pc, 8) || !pc || !rd(pc + 0x20, &body, 8) || !body ||
        !rd(body + 0x150, &rb, 8) || !rb || !rd(rb + 0xf8, v, 12) || !isfinite(v[0] + v[1] + v[2]))
        return;
    int fresh = t - o->vlast_t <= VLAST_S;
    for (int i = 0; i < 3; i++) dv[i] = v[i] - (fresh ? o->vlast[i] : 0);
    memcpy(o->vlast, v, 12), o->vlast_t = t;
    if (push_by_pending()) {   // as impulse_from_here: only this game's gameplay request
        float pv[3];
        int big = dv[0] * dv[0] + dv[1] * dv[1] + dv[2] * dv[2] > IMPULSE_MIN_MS * IMPULSE_MIN_MS;
        (void)pv;   // as impulse_from_here: pending_push_tick sends it
        g_push_unsent += big, dv[0] = dv[1] = dv[2] = 0;
    }
    if (!(dv[0] * dv[0] + dv[1] * dv[1] + dv[2] * dv[2] > IMPULSE_MIN_MS * IMPULSE_MIN_MS) || t - o->imp_at < IMPULSE_EVERY_S) return;
    o->imp_at = t;
    char line[200], tag[70] = "";
    if (g_map[0]) snprintf(tag, sizeof tag, " @%s", g_map);
    int n = snprintf(line, sizeof line, "J 0 %llx %.3f %.3f %.3f %d %s%s\n", (unsigned long long)o->uid, dv[0], dv[1], dv[2], o->r_owner,
                     o->name[0] ? o->name : "-", tag);
    obj_out_put(line, n);
    static int said;
    if (said++ < 40) rt_log("coop: objects: %s (player %d's copy here) moved here (%.1f %.1f %.1f m/s more than %s): the push sent to its author",
                            o->name, o->r_owner, dv[0], dv[1], dv[2], fresh ? "a tick ago" : "at rest");
}

// A gameplay push in this game on a watched thing another player owns that isn't followed now (resting there, so its owner
// sends nothing: w44e, r44a), looked for on every watched thing, moving or not: the send-tick paths only look at things that
// have already moved, and a kicked thing moves only at the next physics step, which also takes the request (both kicks were
// missed there). Placed things go to their unit's owner, copies with no placement to their author (J addressed to it).
// Under g_lock, the game thread, in the frame of the push (coop_tick: kick test, send tick, follow tick).
static void pending_push_tick(double t) {
    if (!push_by_pending()) return;
    for (int w = 0; w < g_nwatch; w++) {
        uint64_t a = g_watch[w].a;
        float dv[3];
        if (!body_pending_push(a, dv) || !(dv[0] * dv[0] + dv[1] * dv[1] + dv[2] * dv[2] > IMPULSE_MIN_MS * IMPULSE_MIN_MS)) continue;
        int k = 0;
        while (k < OBJ_MAX && g_robj[k].local != a) k++;
        if (k < OBJ_MAX && t - g_robj[k].seen <= OBJ_FOLLOW_S) continue;   // followed now: the follow tick sends it
        char line[200], tag[70] = "", nm[48] = "";
        if (g_map[0]) snprintf(tag, sizeof tag, " @%s", g_map);
        uint64_t ph = placement_hash(a);
        int n = 0;
        if (ph) {
            float p[3];
            if (!rd(a + POS_AT, p, 12) || held_here(a)) continue;
            // the owner rule here too: a thing nobody has claimed yet (it never moved: r44b, the guest's kick on the host's resting
            // rock was skipped as "no owner") gets its owner now; this game's own: its send path takes it as it moves
            int owner = unheld_owner(unit_key_ph(ph), p, t), ko = own_find(unit_key_ph(ph), t);
            if (owner < 0 || owner == my_id() || t - g_own[ko].imp_at < IMPULSE_EVERY_S) continue;
            g_own[ko].imp_at = t;
            n = snprintf(line, sizeof line, "J %llx 0 %.3f %.3f %.3f%s\n", (unsigned long long)ph, dv[0], dv[1], dv[2], tag);
        } else if (k < OBJ_MAX && g_robj[k].uid && g_robj[k].r_owner >= 0 && !g_robj[k].in_set && !g_robj[k].src_build && is_copy(a)) {
            RemoteObj *o = &g_robj[k];
            if (t - o->imp_at < IMPULSE_EVERY_S) continue;
            o->imp_at = t;
            n = snprintf(line, sizeof line, "J 0 %llx %.3f %.3f %.3f %d %s%s\n", (unsigned long long)o->uid, dv[0], dv[1], dv[2], o->r_owner,
                         o->name[0] ? o->name : "-", tag);
        } else
            continue;
        obj_out_put(line, n);
        actor_name(a, nm);
        static int said;
        if (said++ < 40) rt_log("coop: objects: %s (another player's, resting here) pushed by this game (%.1f %.1f %.1f m/s): sent to its owner", nm, dv[0], dv[1], dv[2]);
    }
}

static void impulses_apply(Cpu *c) {   // the game thread, no lock held
    typeof(g_imp[0]) imp[IMP_MAX];
    plat_mutex_lock(&g_lock);
    int n = g_nimp;
    memcpy(imp, g_imp, sizeof imp[0] * (size_t)n), g_nimp = 0;
    plat_mutex_unlock(&g_lock);
    for (int i = 0; i < n; i++)   // several pushes on one thing in one batch: one change (the body's velocity below is
        for (int j = i + 1; j < n; j++)   // the one before all of them: set-velocity requests land at the next physics step)
            if (imp[j].ph == imp[i].ph && imp[j].uid == imp[i].uid && !imp[j].set && !imp[i].set) {
                for (int q = 0; q < 3; q++) imp[i].v[q] += imp[j].v[q];
                imp[j--] = imp[--n];
            }
    for (int i = 0; i < n; i++) {
        uint64_t a = 0;
        char nm[48] = "";
        if (imp[i].ph) {
            ByHash bh = {imp[i].ph};
            a = each_actor(by_hash, &bh);
        } else if (imp[i].uid && !is_copy(imp[i].uid) && obj_live(imp[i].uid, imp[i].name))
            a = imp[i].uid;   // this game's own thing with no placement (it sent it: the others' copies are pushed)
        float p[3];
        if (!a || !actor_name(a, nm) || !rd(a + POS_AT, p, 12) || held_here(a)) continue;   // held: the holder's say
        if (imp[i].ph) {
            plat_mutex_lock(&g_lock);
            int owner = unheld_owner(unit_key_ph(imp[i].ph), p, now_s());
            plat_mutex_unlock(&g_lock);
            if (owner != my_id()) continue;   // not this game's to move
        }
        uint64_t rb = rt_call(c, ACTOR_RIGID_BODY, 1, a);
        float cur[3] = {0, 0, 0}, v[3];
        if (!rb) continue;
        if (!imp[i].set && (!rd(rb + 0xf8, cur, 12) || !isfinite(cur[0] + cur[1] + cur[2]))) memset(cur, 0, sizeof cur);
        for (int q = 0; q < 3; q++) v[q] = cur[q] + imp[i].v[q];
        if (!actor_push(c, a, v)) continue;
        static int said;
        if (imp[i].set)
            rt_log("coop: objects: %s %#llx: taken over moving (%.1f %.1f %.1f m/s, as in its owner's game)", nm, (unsigned long long)a, v[0], v[1], v[2]);
        else if (said++ < 40)
            rt_log("coop: objects: %s %#llx: another player's push (%.1f %.1f %.1f m/s) applied here: %.1f %.1f %.1f -> %.1f %.1f %.1f m/s", nm,
                   (unsigned long long)a, imp[i].v[0], imp[i].v[1], imp[i].v[2], cur[0], cur[1], cur[2], v[0], v[1], v[2]);
    }
}

static void objects_send_tick(double t) {
    // until: OBJ_REST_S after it was last held or last moved (a set still settling after it's let go keeps being sent, so
    // the last pose sent is the one it rests in: Saito's J-026 rerun saw a 5 deg / 0.3 m settle after the last send),
    // but no later than OBJ_SETTLE_MAX_S after it was last held
    static struct { uint64_t a, phash; double until, held_at; float last[3], last_r[9]; } sending[HELD_MAX];
    static double next;
    if (t < next) return;
    next = t + COOP_PHYS_MS / 1000.0;   // PROP-005: physics at ~60 a second (was COOP_SEND_MS, 20)
    map_tick();
    plat_mutex_lock(&g_lock);
    own_sweep(t);
    {   // the line budget (TASK-044), per second over the last OBJ_BUDGET_S
        static double since = -1;
        if (since < 0) since = t;
        if (t - since >= OBJ_BUDGET_S) {
            double dt = t - since;
            char k[200] = "", r[200] = "";
            size_t kn = 0, rn = 0;
            for (int i = 0; i < 26; i++) {
                uint64_t rx = __atomic_exchange_n(&g_obj_rx[i], 0, __ATOMIC_RELAXED);
                if (g_obj_sent[i] && kn < sizeof k - 16) kn += (size_t)snprintf(k + kn, sizeof k - kn, " %c %.1f", 'A' + i, g_obj_sent[i] / dt);
                if (rx && rn < sizeof r - 16) rn += (size_t)snprintf(r + rn, sizeof r - rn, " %c %.1f", 'A' + i, rx / dt);
                g_obj_sent[i] = 0;
            }
            uint64_t rxb = __atomic_exchange_n(&g_obj_rx_b, 0, __ATOMIC_RELAXED), full = __atomic_exchange_n(&g_obj_rx_full, 0, __ATOMIC_RELAXED);
            int nfollow = 0;
            for (int q = 0; q < OBJ_MAX; q++) nfollow += (g_robj[q].phash || g_robj[q].uid) && t - g_robj[q].seen <= OBJ_FOLLOW_S;
            rt_log("coop: objects: budget over %.0f s: sent %.0f B/s (lines/s:%s), received %.0f B/s (lines/s:%s), dropped %llu lines (%llu B), "
                   "queue %zu B; others' lines with no room %llu, followed now %d of %d",
                   dt, g_obj_sent_b / dt, kn ? k : " none", rxb / dt, rn ? r : " none", (unsigned long long)g_obj_drop,
                   (unsigned long long)g_obj_drop_b, g_nobj_out, (unsigned long long)full, nfollow, OBJ_MAX);
            rt_log("coop: objects: push signals on followed copies: velocity test %d, pending request %d, both %d (deciding: %s); "
                   "not-followed others' things moved here with no gameplay request (not sent) %d; resting copies put back %d", g_push_vel,
                   g_push_pend, g_push_both, push_by_pending() ? "pending request" : "velocity test", g_push_unsent, g_hold_fixes);
            g_push_vel = g_push_pend = g_push_both = g_push_unsent = g_hold_fixes = 0;
            rt_log("coop: objects: link walk: %d walks, %.1f ms a second, longest %.1f ms; last: %d roots, set %d, %d passes",
                   g_kids_walks, g_kids_s * 1000 / dt, g_kids_max_s * 1000, g_kids_roots, g_kids_set, g_kids_passes);
            g_kids_s = 0, g_kids_max_s = 0, g_kids_walks = 0;
            g_obj_sent_b = 0, g_obj_drop = 0, g_obj_drop_b = 0, since = t;
        }
    }
    plat_mutex_unlock(&g_lock);
    char mymap[64], tag[70] = "";
    static int was_alone;
    plat_mutex_lock(&g_lock);
    memcpy(mymap, g_map, sizeof mymap);
    int alone = !someone_in_my_map_locked(t);
    plat_mutex_unlock(&g_lock);
    if (mymap[0]) snprintf(tag, sizeof tag, " @%s", mymap);
    if (alone != was_alone)
        rt_log(alone ? "coop: objects: nobody else is in map '%s': this game's objects aren't sent" : "coop: objects: another player is in map '%s' (or not known): objects are sent",
               mymap), was_alone = alone;
    HeldScan h = {{0}, 0};
    each_actor(held_scan, &h);
    uint64_t test = test_obj_tick(t);
    if (test && h.n < HELD_MAX) h.a[h.n++] = test;
    test_drop_tick(t);
    {   // the horse this game's Link rides (his animation on a horse): sent as a moving thing, so the others see a horse
        // under his figure, not a rider floating in the air
        char lay[8][64];
        int nl = game_player_anim_layers(lay, 8), riding = 0;
        for (int i = 0; i < nl && i < 3; i++) riding |= strstr(lay[i], "Horse") != NULL;
        static uint64_t horse;
        static double said, dbg_at;
        static int dbg = -1;
        if (dbg < 0) dbg = cfg_get("TOTK_COOP_HORSE_DEBUG") != NULL;
        if (dbg && t - dbg_at > 3) {
            dbg_at = t;
            rt_log("coop: horse debug: riding %d, layers %d: '%s' '%s' '%s'", riding, nl, nl > 0 ? lay[0] : "", nl > 1 ? lay[1] : "",
                   nl > 2 ? lay[2] : "");
        }
        if (riding) {
            uint64_t link = player_actor();
            NearPrefix np = {"GameRomHorse", {0, 0, 0}, 0, 0};
            if (link && rd(link + POS_AT, np.me, 12)) each_actor(near_prefix, &np);
            if (np.best && np.best_d < 3 && h.n < HELD_MAX && !is_copy(np.best)) {
                h.a[h.n++] = np.best;
                if (np.best != horse || t - said > 30) rt_log("coop: objects: riding %#llx: sent to the others", (unsigned long long)np.best), said = t;
                horse = np.best;
            }
        }
    }
    plat_mutex_lock(&g_lock);
    for (int i = 0; i < g_nforce && h.n < HELD_MAX; i++) h.a[h.n++] = g_force_send[i];
    g_nforce = 0;
    plat_mutex_unlock(&g_lock);
    uint64_t moving[8];
    int nm = moved_objects(t, moving, 8);
    plat_mutex_lock(&g_lock);
    for (int i = 0; i < g_ncopy_moved; i++) copy_push_from_here(g_copy_moved[i], t);
    plat_mutex_unlock(&g_lock);
    for (int i = 0; i < nm && h.n < HELD_MAX; i++) {
        int dup = 0;
        for (int j = 0; j < h.n && !dup; j++) dup = h.a[j] == moving[i];
        if (dup) continue;
        uint64_t ph = placement_hash(moving[i]);
        float mp[3];
        if (ph && !held_here(moving[i]) && rd(moving[i] + POS_AT, mp, 12)) {   // unheld and shared: only its owner sends it
            plat_mutex_lock(&g_lock);
            int owner = unheld_owner(unit_key_ph(ph), mp, t);
            plat_mutex_unlock(&g_lock);
            uint64_t b = actor_build(moving[i]);
            int unit_followed = 0;   // a part of a unit this game follows: its motion is the followed parts' (rope, glue), not a push
            if (b && owner != my_id())
                for (int w = 0; w < g_nwatch && !unit_followed; w++)
                    if (g_watch[w].a != moving[i] && actor_build(g_watch[w].a) == b && followed_lately(g_watch[w].a, t)) unit_followed = 1;
            if (!unit_followed) impulse_from_here(moving[i], ph, t, owner == my_id());   // its velocity noted; another player's: its push to the owner
            if (owner != my_id()) continue;   // another player's: only its owner sends it
            if (b)   // TASK-044 (PROP-005 rule 2; s44br3): a unit moves together: every watched part of its build is sent with it
                for (int w = 0; w < g_nwatch && h.n < HELD_MAX; w++) {
                    if (g_watch[w].a == moving[i] || actor_build(g_watch[w].a) != b || held_here(g_watch[w].a)) continue;
                    int dup2 = 0;
                    for (int j = 0; j < h.n && !dup2; j++) dup2 = h.a[j] == g_watch[w].a;
                    if (!dup2) h.a[h.n++] = g_watch[w].a;
                }
        }
        h.a[h.n++] = moving[i];
    }
    holds_update(h.a, h.n, t);   // this game's holds and when each began (the claims below)
    for (int i = 0; i < h.n; i++) {   // held now: keep sending it until OBJ_REST_S after it is let go
        int k = 0;
        while (k < HELD_MAX && sending[k].a != h.a[i]) k++;
        if (k == HELD_MAX) {
            k = 0;
            while (k < HELD_MAX && sending[k].a && t < sending[k].until) k++;
            if (k == HELD_MAX) continue;
            sending[k].a = h.a[i], sending[k].phash = placement_hash(h.a[i]);
            char nm[48] = "";
            actor_name(h.a[i], nm);
            rt_log("coop: objects: %s (%s %016llx) moving here: sent to the others", nm, sending[k].phash ? "placement" : "no placement; actor",
                   (unsigned long long)(sending[k].phash ? sending[k].phash : h.a[i]));
            memset(sending[k].last, 0, sizeof sending[k].last), memset(sending[k].last_r, 0, sizeof sending[k].last_r);
        }
        sending[k].until = t + OBJ_REST_S, sending[k].held_at = t;
    }
    for (int k = 0; k < HELD_MAX; k++) {
        if (!sending[k].a) continue;
        uint32_t st = 0;
        char gn[48] = "";
        if (!sending[k].phash && (!actor_name(sending[k].a, gn) || (rd(sending[k].a + STATE_AT, &st, 4) && st - 7 < 5))) {
            // a thing with no placement deleted here (a rocket burnt out, a device taken apart): the others delete their copy
            char line[64];
            int n = snprintf(line, sizeof line, "R %llx%s\n", (unsigned long long)sending[k].a, tag);
            plat_mutex_lock(&g_lock);
            if (!alone) obj_out_put(line, n);
            plat_mutex_unlock(&g_lock);
            rt_log("coop: objects: actor %016llx gone here: the others delete their copy", (unsigned long long)sending[k].a);
            sending[k].a = 0;
            continue;
        }
        if (t >= sending[k].until || placement_hash(sending[k].a) != sending[k].phash) { sending[k].a = 0; continue; }
        float p[3], r[9];
        char nm[48] = "";
        if (!rd(sending[k].a + POS_AT, p, 12) || !rd(sending[k].a + ROT_AT, r, 36) || !actor_name(sending[k].a, nm)) continue;
        // the claim: this game's player id and how long it has held the thing; -1 0 while it only moves (TASK-035)
        plat_mutex_lock(&g_lock);
        int lost = lost_here(sending[k].a, t);
        double since = held_here(sending[k].a) ? hold_since(sending[k].a) : -1;
        plat_mutex_unlock(&g_lock);
        if (lost) continue;   // another player grabbed it first: theirs is the pose, this game sends nothing for it
        if (since < 0 && sending[k].phash) {   // unheld and placed: while it settles, only as long as it is this game's
            plat_mutex_lock(&g_lock);
            int owner = unheld_owner(unit_key_ph(sending[k].phash), p, t);
            plat_mutex_unlock(&g_lock);
            if (owner != my_id()) { sending[k].a = 0; continue; }
        }
        // the claim: this game's player id and how long it has held the thing; -1 for the time: it moves unheld and this
        // game owns it (TASK-043; TASK-035 sent "-1 0" then, which an older receiver still reads as no hold)
        char claim[32];
        snprintf(claim, sizeof claim, " %d %.3f", my_id(), since >= 0 ? t - since : -1.0);
        float dx = p[0] - sending[k].last[0], dy = p[1] - sending[k].last[1], dz = p[2] - sending[k].last[2], dr = 0;
        for (int i = 0; i < 9; i++) dr = fmaxf(dr, fabsf(r[i] - sending[k].last_r[i]));
        // still settling (moved over 1 cm, or turned: a wheel that only tilts, Saito's settle2): the rest pose must be
        // the last one sent. Measured from the last pose that counted, not the last tick (the raft: a slow creep of under
        // 1 cm a tick read as resting while it still moved)
        if ((dx * dx + dy * dy + dz * dz > 0.01f * 0.01f || dr > 0.003f) && t + OBJ_REST_S <= sending[k].held_at + OBJ_SETTLE_MAX_S) {
            sending[k].until = t + OBJ_REST_S;
            memcpy(sending[k].last, p, 12), memcpy(sending[k].last_r, r, 36);
        }
        char line[320];
        int n = sending[k].phash
                    ? snprintf(line, sizeof line, "O %llx %.3f %.3f %.3f %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f %llx%s%s\n",
                               (unsigned long long)sending[k].phash, p[0], p[1], p[2], r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7],
                               r[8], (unsigned long long)actor_build(sending[k].a), claim, tag)   // the build it belongs to (0 none): the whole set comes
                    // a thing with no placement (a device from a capsule, something dropped): the others spawn a copy by name
                    : snprintf(line, sizeof line, "U %llx %s %.3f %.3f %.3f %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f %llx%s%s\n",
                               (unsigned long long)sending[k].a, nm, p[0], p[1], p[2], r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7],
                               r[8], (unsigned long long)actor_build(sending[k].a), claim, tag);
        plat_mutex_lock(&g_lock);
        if (!alone) obj_out_put(line, n);
        plat_mutex_unlock(&g_lock);
    }
}

// The lines waiting to go (the network threads).
// First, about once a second, this game's map ("B <player> <banc>"); a guest only once the host gave it its id (before
// that it would say player 1 for whichever guest it is).
static size_t objects_take_lines(char *out, size_t cap) {
    static __thread double said;
    size_t b = 0;
    double t = now_s();
    plat_mutex_lock(&g_lock);
    if (g_map[0] && (g_role == 1 || g_have_id) && (t - said >= MAP_SAY_S || t < said)) {
        int k = snprintf(out, cap, "B %d %s\n", my_id(), g_map);
        if (k > 0 && (size_t)k < cap) b = (size_t)k, said = t;
    }
    static __thread double fsaid;   // the ground line (coop_ground.inc), once a second
    int mf = __atomic_load_n(&g_my_field, __ATOMIC_RELAXED);
    if (mf >= 0 && (g_role == 1 || g_have_id) && (t - fsaid >= MAP_SAY_S || t < fsaid)) {
        int k = snprintf(out + b, cap - b, "f %d %d\n", my_id(), mf);
        if (k > 0 && (size_t)k < cap - b) b += (size_t)k, fsaid = t;
    }
    // whole lines that fit; the rest waits for the next send (TASK-044: a queue bigger than the room left was all dropped)
    size_t n = g_nobj_out;
    if (b + n >= cap) {
        n = 0;
        for (size_t i = 0; i < g_nobj_out && b + i + 1 < cap; i++)
            if (g_obj_out[i] == '\n') n = i + 1;
    }
    if (n) memcpy(out + b, g_obj_out, n), memmove(g_obj_out, g_obj_out + n, g_nobj_out - n);
    g_nobj_out -= n;
    plat_mutex_unlock(&g_lock);
    return b + n;
}

// An "O" line from another game (the network thread).
static void objects_line(const char *line) {
    unsigned long long ph = 0, uid = 0, build = 0;
    if (line[0] >= 'A' && line[0] <= 'Z') __atomic_fetch_add(&g_obj_rx[line[0] - 'A'], 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&g_obj_rx_b, (uint64_t)strlen(line) + 1, __ATOMIC_RELAXED);
    {   // sent from another map than this game's (TASK-019): dropped, one log line per thing and map
        char lm[64], mine[64];
        line_map(line, strlen(line), lm);
        plat_mutex_lock(&g_lock);
        memcpy(mine, g_map, sizeof mine);
        plat_mutex_unlock(&g_lock);
        if (lm[0] && mine[0] && strcmp(lm, mine)) {
            static struct { unsigned long long key; char map[64]; } said[16];   // g_lock (every network thread)
            static int next_said;
            unsigned long long key = 0;
            char what[64] = "";
            if (line[0] == 'O') sscanf(line, "O %llx", &key), snprintf(what, sizeof what, "placement %016llx", key);
            else if (line[0] == 'U') sscanf(line, "U %llx %47s", &key, what);
            else sscanf(line, "R %llx", &key), snprintf(what, sizeof what, "the removal of %016llx", key);
            int k = 0;
            plat_mutex_lock(&g_lock);
            while (k < 16 && !(said[k].key == key && !strcmp(said[k].map, lm))) k++;
            if (k == 16) said[next_said].key = key, snprintf(said[next_said].map, sizeof said[next_said].map, "%s", lm), next_said = (next_said + 1) % 16;
            plat_mutex_unlock(&g_lock);
            if (k == 16) rt_log("coop: objects: %s from map '%s' dropped: this game is in '%s'", what, lm, mine);
            return;
        }
    }
    if (line[0] == 'J') {   // TASK-043: another game pushed one of ours (applied on the game thread if this game owns it)
        float v[3];
        int to = -1;
        char nm[48] = "";
        int got = sscanf(line, "J %llx %llx %f %f %f %d %47s", &ph, &uid, &v[0], &v[1], &v[2], &to, nm);
        if (got < 5) return;
        if (!ph && (got < 7 || !uid || to != my_id())) return;   // a thing with no placement: only its author applies it
        plat_mutex_lock(&g_lock);
        if (g_nimp < IMP_MAX) g_imp[g_nimp].ph = ph, g_imp[g_nimp].uid = ph ? 0 : uid, memcpy(g_imp[g_nimp].v, v, 12), g_imp[g_nimp].set = 0,
                              snprintf(g_imp[g_nimp].name, sizeof g_imp[g_nimp].name, "%s", nm), g_nimp++;
        plat_mutex_unlock(&g_lock);
        return;
    }
    if (line[0] == 'R') {   // the sender's thing is gone: its copy here goes too (the game thread deletes it)
        if (sscanf(line, "R %llx", &uid) != 1 || !uid) return;
        plat_mutex_lock(&g_lock);
        for (int k = 0; k < OBJ_MAX; k++)
            if (!g_robj[k].phash && g_robj[k].uid == uid) g_robj[k].gone = 1;
        plat_mutex_unlock(&g_lock);
        return;
    }
    char name[48] = "";
    float p[3], r[9];
    int owner = -2, got;   // the claim (TASK-035): -2 none (an older build)
    double held_s = 0;
    if (line[0] == 'U') {
        got = sscanf(line, "U %llx %47s %f %f %f %f %f %f %f %f %f %f %f %f %llx %d %lf", &uid, name, &p[0], &p[1], &p[2], &r[0], &r[1],
                     &r[2], &r[3], &r[4], &r[5], &r[6], &r[7], &r[8], &build, &owner, &held_s);
        if (got < 14 || !uid) return;
        if (got < 17) owner = -2;
    } else {
        got = sscanf(line, "O %llx %f %f %f %f %f %f %f %f %f %f %f %f %llx %d %lf", &ph, &p[0], &p[1], &p[2], &r[0], &r[1], &r[2], &r[3],
                     &r[4], &r[5], &r[6], &r[7], &r[8], &build, &owner, &held_s);
        if (got < 13 || !ph) return;
        if (got < 16) owner = -2;
    }
    int in_set = build != 0;
    double t = now_s();
    plat_mutex_lock(&g_lock);
    int k = 0, free_k = -1;
    for (; k < OBJ_MAX && !(g_robj[k].phash == ph && g_robj[k].uid == uid && (g_robj[k].phash || g_robj[k].uid)); k++)
        if (free_k < 0 && ((!g_robj[k].phash && !g_robj[k].uid) || t - g_robj[k].seen > 10)) free_k = k;
    if (k == OBJ_MAX && free_k < 0) __atomic_fetch_add(&g_obj_rx_full, 1, __ATOMIC_RELAXED);   // no room: not followed
    if (k == OBJ_MAX && free_k >= 0) {
        free(g_robj[free_k].pre);   // the reused entry's (TASK-044: this freed g_robj[OBJ_MAX], one past the array)
        k = free_k, memset(&g_robj[k], 0, sizeof g_robj[k]), g_robj[k].phash = ph, g_robj[k].uid = uid;
        snprintf(g_robj[k].name, sizeof g_robj[k].name, "%s", name);
    }
    if (k < OBJ_MAX) memcpy(g_robj[k].prev_pos, g_robj[k].pos, 12), g_robj[k].prev_rx = g_robj[k].r_rx,
                     memcpy(g_robj[k].pos, p, 12), memcpy(g_robj[k].rot, r, 36), g_robj[k].seen = t, g_robj[k].in_set = in_set,
                     g_robj[k].src_build = build, g_robj[k].r_owner = owner, g_robj[k].r_held_s = held_s, g_robj[k].r_rx = t;
    if (ph && owner >= 0 && held_s < 0) {   // TASK-043: the sender owns it unheld; its place for own_sweep
        own_heard(unit_key_ph(ph), owner, t);
        int ko = own_find(unit_key_ph(ph), t);
        memcpy(g_own[ko].pos, p, 12), g_own[ko].have_pos = 1;
    }
    plat_mutex_unlock(&g_lock);
}

// An object's body frame (offset and rotation relative to the actor) is taken once, while the object still stands
// where the game put it; a body found again later (the game re-creates bodies) gets that first frame, not one taken
// from an actor we have already moved and turned (coop-tests 119: the twin was lost that way).
static void keep_frame(Body *b, BodyFrame *f) {
    if (!b->near) return;
    if (!f->have) f->have = 1, f->t = b->t, memcpy(f->loc, b->loc, sizeof f->loc), memcpy(f->rel, b->rel, sizeof f->rel);
    else b->t = f->t, memcpy(b->loc, f->loc, sizeof b->loc), memcpy(b->rel, f->rel, sizeof b->rel);
}

// A body's transform from its physics slot: rotation (row-major, local -> world) and centre.
static int body_xform(const Body *b, float R[9], double p[3]) {
    uint64_t arr = body_array();
    float q[4];
    if (!arr || !b->n || !rd(arr + (uint64_t)b->slot[0] * BODY_SLOT, q, 16) || !rd(arr + (uint64_t)b->slot[0] * BODY_SLOT + BODY_POS, p, 24))
        return 0;
    float x = q[0], y = q[1], z = q[2], w = q[3];
    float m[9] = {1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w),   2 * (x * y + z * w), 1 - 2 * (x * x + z * z),
                  2 * (y * z - x * w),     2 * (x * z - y * w), 2 * (y * z + x * w),   1 - 2 * (x * x + y * y)};
    memcpy(R, m, sizeof m);
    return 1;
}

// The copies of one build of another game are glued here too (each to the first, with the game's immediate glue
// main+0x1c05a98 and each part's own frame of the contact point: coop-tests 125), so the set stays one after it's let
// go. Once per set; the game's thread.
static void glue_sets(Cpu *c) {
    for (int k = 0; k < OBJ_MAX; k++) {
        RemoteObj *a = &g_robj[k];
        if (!a->src_build || !a->local || a->body.actor != a->local || a->glued) continue;
        RemoteObj *b = NULL;   // the set's first part here
        for (int j = 0; j < k && !b; j++)
            if (g_robj[j].src_build == a->src_build && g_robj[j].local && g_robj[j].body.actor == g_robj[j].local) b = &g_robj[j];
        if (!b) continue;
        uint64_t ba = actor_build(a->local), bb = actor_build(b->local);
        if (ba && ba == bb) { a->glued = 1; continue; }   // already one build here
        uint64_t ra = comp_at(a->local, 0x480), pb = comp_at(b->local, 0x50), physB = 0;
        if (pb) rd(pb + 0x20, &physB, 8);
        float RA[9], RB[9];
        double pa[3], pbp[3];
        if (!ra || !physB || !body_xform(&a->body, RA, pa) || !body_xform(&b->body, RB, pbp)) continue;
        // the contact frame: at b's centre, unturned; in each body's own frame: [R^T | R^T (c - p)]
        static float fA[12], fB[12];
        double ca[3] = {pbp[0] - pa[0], pbp[1] - pa[1], pbp[2] - pa[2]};
        for (int i = 0; i < 3; i++) {
            for (int j = 0; j < 3; j++) fA[i * 4 + j] = RA[j * 3 + i], fB[i * 4 + j] = RB[j * 3 + i];
            fA[i * 4 + 3] = (float)(RA[0 * 3 + i] * ca[0] + RA[1 * 3 + i] * ca[1] + RA[2 * 3 + i] * ca[2]);
            fB[i * 4 + 3] = 0;
        }
        uint64_t rbB = rt_call(c, 0x7000456d70ull, 2, physB, (uint64_t)0);
        if (!rbB) continue;
        rt_call(c, 0x7001c05a98ull, 5, ra, (uint64_t)0, rbB, (uint64_t)(uintptr_t)fA, (uint64_t)(uintptr_t)fB);
        a->glued = 1;
        char na[48] = "", nb[48] = "";
        actor_name(a->local, na), actor_name(b->local, nb);
        rt_log("coop: objects: glued %s to %s here (another player's build %llx)", na, nb, (unsigned long long)a->src_build);
    }
}

// ---- object copies across reloads (TASK-032). A reload (this game's death warp, a save loaded) unloads the world: the
// copies of the others' things go with it, and their memory still reads their name (coop-tests 168 `f2n`: the host's copy
// of the guest's spike ball, made between its death and the reload, was deleted after the reload: crash in the game's
// delete request). So: at this game's death reload every copy is let go (not deleted: it goes with the world), no copy is
// made or bound again until Link's actor has changed and OBJ_RELOAD_SETTLE_S have passed (at most OBJ_RELOAD_MAX_S), a
// copy counts as here only while it is in the actor list (checked every OBJ_WALK_S, as TASK-030's enemy walk), and a
// copy is deleted only if it is in that list under its own name. The copy registry (things never sent from here) keeps
// a copy until it leaves the actor list, so a copy that is still loaded during the reload is not sent back as our own.
#define OBJ_WALK_S 0.25
#define OBJ_RELOAD_SETTLE_S 3.0
#define OBJ_RELOAD_MAX_S 30.0
static volatile int32_t g_obj_reload_flag;   // set at this game's death reload reservation (coop_retry, TASK-141)
static double g_obj_reload_at = -1;          // world seconds it was taken (-1: none pending)
static double g_obj_quiet_until;             // no copy made or bound before this
typedef struct { const char *name; uint64_t a; } LiveAs;
static int live_as(uint64_t a, const char *name, void *ctx) {
    const LiveAs *l = ctx;
    return a == l->a && (!l->name[0] || !strcmp(name, l->name));   // a placed twin may have no name here
}
static int obj_live(uint64_t a, const char *name) {   // a is in the actor list as name
    LiveAs l = {name, a};
    return a && each_actor(live_as, &l) == a;
}
static void obj_let_go(RemoteObj *o) {
    o->local = 0, o->body.actor = 0, o->frame.have = 0, o->spawned_at = 0, o->body_tried = 0, o->glued = 0;
    free(o->pre), o->pre = NULL;
}
typedef struct { uint8_t seen[OBJ_MAX]; uint8_t cseen[COPIES_MAX]; uint64_t sorted[COPIES_MAX]; } ObjWalk;
static ObjWalk g_objwalk;   // under g_lock (the game's thread)
static int cmp_u64(const void *x, const void *y) {
    uint64_t a = *(const uint64_t *)x, b = *(const uint64_t *)y;
    return a < b ? -1 : a > b;
}
static int obj_walk_one(uint64_t a, const char *name, void *ctx) {
    ObjWalk *w = ctx;
    for (int k = 0; k < OBJ_MAX; k++)
        if (g_robj[k].local == a && !strcmp(g_robj[k].name[0] ? g_robj[k].name : name, name)) w->seen[k] = 1;
    int lo = 0, hi = g_ncopies - 1;   // the copy registry (sorted copy of its addresses)
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (w->sorted[mid] == a) { w->cseen[mid] = 1; break; }
        if (w->sorted[mid] < a) lo = mid + 1; else hi = mid - 1;
    }
    return 0;
}
// Under g_lock, the game's thread. Returns 1 while copies must be left alone (a reload under way).
static int objects_reload_tick(double t) {
    static uint64_t link_was;
    static double walk_at = -1;
    uint64_t pl = player_actor();
    int let_go = 0;
    const char *why = NULL;
    if (__atomic_exchange_n(&g_obj_reload_flag, 0, __ATOMIC_ACQ_REL)) let_go = 1, why = "this game's death reload", g_obj_reload_at = t;
    if (pl != link_was) {
        if (link_was) let_go = 1, why = pl ? "Link's actor changed (a reload)" : "no Link (a reload)";
        if (pl) g_obj_reload_at = -1, g_obj_quiet_until = t + OBJ_RELOAD_SETTLE_S;   // the world is back: settle, then copies again
        link_was = pl;
    }
    if (g_obj_reload_at >= 0 && t - g_obj_reload_at > OBJ_RELOAD_MAX_S) g_obj_reload_at = -1;   // Link never changed
    if (let_go) {
        int n = 0;
        for (int k = 0; k < OBJ_MAX; k++)
            if (g_robj[k].local) obj_let_go(&g_robj[k]), n++;
        rt_log("coop: objects: %s: %d copies of the others' things let go (made again once the world is back)", why, n);
    }
    if (!pl || g_obj_reload_at >= 0 || t < g_obj_quiet_until) return 1;
    if (walk_at < 0 || t - walk_at >= OBJ_WALK_S || t < walk_at) {
        ObjWalk *w = &g_objwalk;
        memset(w->seen, 0, sizeof w->seen), memset(w->cseen, 0, sizeof w->cseen);
        memcpy(w->sorted, g_copies, sizeof g_copies[0] * (size_t)g_ncopies);
        qsort(w->sorted, (size_t)g_ncopies, sizeof w->sorted[0], cmp_u64);
        each_actor(obj_walk_one, w);
        walk_at = t;
        int nc = 0;   // the copy registry keeps only copies still in the actor list (gone ones: their address may be reused
        for (int i = 0; i < g_ncopies; i++)   // by a thing of this game's own, which must be sent)
            if (w->cseen[i]) g_copies[nc++] = w->sorted[i];
        g_ncopies = nc;
        uint8_t *seen = w->seen;
        for (int k = 0; k < OBJ_MAX; k++)
            if (g_robj[k].local && !seen[k]) {
                rt_log("coop: objects: %s %#llx (a copy here) is no longer in the actor list: let go", g_robj[k].name,
                       (unsigned long long)g_robj[k].local);
                obj_let_go(&g_robj[k]);
            }
    }
    return 0;
}

// The twins of the others' held objects follow (the game's thread, each frame).
static void objects_follow_tick(Cpu *c, double t) {
    plat_mutex_lock(&g_lock);
    pending_push_tick(t);   // TASK-044: gameplay pushes on others' resting things (the request is still there now)
    int quiet = objects_reload_tick(t);
    for (int k = 0; k < OBJ_MAX; k++) {
        RemoteObj *o = &g_robj[k];
        if (o->gone) {
            if (o->local && !quiet && obj_live(o->local, o->name))
                rt_log("coop: objects: %s %#llx: the other player's is gone: our copy deleted (%s)", o->name,
                       (unsigned long long)o->local, actor_delete(c, o->local) ? "requested" : "already going");
            else if (o->local)
                rt_log("coop: objects: %s %#llx: the other player's is gone: our copy is not in the actor list (nothing to delete)",
                       o->name, (unsigned long long)o->local);
            free(o->pre);
            memset(o, 0, sizeof *o);
            continue;
        }
        if ((!o->phash && !o->uid) || quiet) continue;
        if (t - o->seen > OBJ_FOLLOW_S) {   // its owner sends nothing now: it rests there
            // TASK-044 review (the raft rested at another angle in each game): left to this world's own physics, a copy at
            // rest drifts away from the owner's rest pose (water, a slope, wind) and nobody corrects it, since the owner's
            // own thing doesn't move. The owner's simulation is the only one that moves it (PROP-005 rule 1): a copy this
            // game's world moved more than HOLD_M away (or turned) with no gameplay push is put back to the last pose its
            // owner sent, a few times a second. Not while this game's player holds it, nor once it is this game's own.
            if (!o->local || o->taken || t - o->hold_at < HOLD_EVERY_S || held_here(o->local) || o->body.actor != o->local) continue;
            o->hold_at = t;
            if (o->phash && unheld_owner(unit_key_ph(o->phash), o->pos, t) == my_id()) continue;   // ours now: our physics
            float at[3], ar[9];
            if (!rd(o->local + POS_AT, at, 12) || !rd(o->local + ROT_AT, ar, 36)) continue;
            float ddx = at[0] - o->pos[0], ddy = at[1] - o->pos[1], ddz = at[2] - o->pos[2], drr = 0;
            for (int q = 0; q < 9; q++) drr = fmaxf(drr, fabsf(ar[q] - o->rot[q]));
            if (!(ddx * ddx + ddy * ddy + ddz * ddz > HOLD_M * HOLD_M || drr > 0.02f)) continue;
            // through the engine's own set-transform (as TOTK_COOP_TP, TASK-050): a resting body is asleep and ignores slot writes
            // (f44f: the guest's rock, released, rolled 3.79 m and slept; writing its slot every 0.1 s never moved it). Queued:
            // called after g_lock is let go (a game call under it could meet a hook that takes it).
            place_q_push(o->local, o->pos, o->rot);
            g_hold_fixes++;
            static int said;
            if (said++ < 20) rt_log("coop: objects: %s %#llx (another player's, resting): moved %.2f m here by this world, put back to its owner's pose",
                                    o->name[0] ? o->name : "placed thing", (unsigned long long)o->local, sqrtf(ddx * ddx + ddy * ddy + ddz * ddz));
            continue;
        }
        if (!o->phash) {   // a thing with no placement: our own copy, spawned by name, then bound (as enemy copies)
            char nm[48] = "";
            if (o->local && (!actor_name(o->local, nm) || strcmp(nm, o->name))) o->local = 0, o->body.actor = 0, o->frame.have = 0;
            if (!o->local) {
                if (!o->spawned_at || t - o->spawned_at > 5) {
                    // never a copy far outside this game's loaded area (TASK-019: one made there crashed the game)
                    uint64_t link = player_actor();
                    float me[3];
                    if (link && rd(link + POS_AT, me, 12)) {
                        double dx = o->pos[0] - me[0], dy = o->pos[1] - me[1], dz = o->pos[2] - me[2], d = sqrt(dx * dx + dy * dy + dz * dz);
                        if (!(d <= OBJ_SPAWN_REACH_M)) {
                            if (!o->logged++) rt_log("coop: objects: %s (another player's) at %.1f %.1f %.1f is %.0f m away, beyond the loaded area: no copy made",
                                                     o->name, o->pos[0], o->pos[1], o->pos[2], d);
                            continue;
                        }
                    }
                    uint64_t arr = body_array();   // the slots as they are before our copy exists
                    if (!o->pre) o->pre = malloc((size_t)BODY_SLOTS * 3 * sizeof(double));
                    if (o->pre && arr && rd(arr, g_body_buf, sizeof g_body_buf))
                        for (int i = 0; i < BODY_SLOTS; i++) memcpy(o->pre + (size_t)i * 3, g_body_buf + (size_t)i * BODY_SLOT + BODY_POS, 24);
                    else free(o->pre), o->pre = NULL;
                    spawn(c, o->name, o->pos);
                    o->spawned_at = t;
                    rt_log("coop: objects: %s (another player's, no placement) spawned here", o->name);
                    continue;
                }
                Bind bd = {.name = o->name};
                memcpy(bd.pos, o->pos, 12);
                for (int j = 0; j < OBJ_MAX; j++)
                    if (g_robj[j].local && bd.navoid < MAX_MIRROR) bd.avoid[bd.navoid++] = g_robj[j].local;
                o->local = each_actor(bind_match, &bd);
                if (!o->local) continue;
                copy_remember(o->local);
                rt_log("coop: objects: %s (another player's) is our copy %#llx, %.1f s after the spawn", o->name,
                       (unsigned long long)o->local, t - o->spawned_at);
            }
        } else if (!o->local || placement_hash(o->local) != o->phash) {
            ByHash bh = {o->phash};
            o->local = each_actor(by_hash, &bh);
            o->body.actor = 0, o->frame.have = 0;
            if (!o->local) {
                if (!o->logged++) rt_log("coop: objects: placement %016llx (another player's) not loaded here", (unsigned long long)o->phash);
                continue;
            }
            char nm[48] = "";
            actor_name(o->local, nm);
            rt_log("coop: objects: placement %016llx is %s %#llx here: following the other player", (unsigned long long)o->phash, nm,
                   (unsigned long long)o->local);
        }
        if (held_here(o->local)) {   // this game's player holds it too: who grabbed it first (TASK-035)
            double mine = hold_since(o->local);
            int theirs_wins = 0;
            double theirs = 0;
            if (o->r_owner >= 0 && o->r_held_s >= 0 && mine >= 0) {   // the sender holds it as well; unheld or no claim: this game's say
                theirs = o->r_rx - o->r_held_s;   // their grab on this game's clock
                theirs_wins = theirs < mine - HOLD_TIE_S || (fabs(theirs - mine) <= HOLD_TIE_S && o->r_owner < my_id());
            }
            if (!theirs_wins) {
                if (o->lost) {
                    o->lost = 0;
                    rt_log("coop: objects: %s %#llx: this game's player holds it again first (or alone): this game's say", o->name[0] ? o->name : "placed thing",
                           (unsigned long long)o->local);
                }
                continue;
            }
            if (!o->lost) {
                o->lost = 1;
                rt_log("coop: objects: %s %#llx (placement %016llx): both players hold it; player %d grabbed it %.2f s earlier: "
                       "theirs, this game's hold is overridden and nothing is sent for it", o->name[0] ? o->name : "placed thing",
                       (unsigned long long)o->local, (unsigned long long)o->phash, o->r_owner, mine - theirs);
            }
        } else if (o->lost) {
            o->lost = 0;
            rt_log("coop: objects: %s %#llx: let go here: the other player's again", o->name[0] ? o->name : "placed thing",
                   (unsigned long long)o->local);
        }
        // TASK-043 review 3: a placed thing its sender moves unheld (claim: an id, no hold time) gets the same owner rule here
        // as in the sender's game, on the pose it sent, so a hand-over happens in every game, not only in the owner's (which
        // stopped sending while this game still took the sender for its owner). Taken here: not placed from the lines any
        // more (lines still in flight from the old owner), its motion carried on (the last two lines), sent from here.
        if (o->phash && o->r_owner >= 0 && o->r_held_s < 0 && !held_here(o->local)) {
            int owner = unheld_owner(unit_key_ph(o->phash), o->pos, t);
            if (owner == my_id()) {
                if (!o->taken) {
                    o->taken = 1;
                    float v[3] = {0, 0, 0};
                    double dt = o->r_rx - o->prev_rx;
                    if (dt > 0.005 && dt < 0.5)
                        for (int q = 0; q < 3; q++) v[q] = (float)((o->pos[q] - o->prev_pos[q]) / dt);
                    if (g_nimp < IMP_MAX) g_imp[g_nimp].ph = o->phash, g_imp[g_nimp].uid = 0, memcpy(g_imp[g_nimp].v, v, 12), g_imp[g_nimp].set = 1, g_nimp++;
                    if (g_nforce < 8) g_force_send[g_nforce++] = o->local;
                    rt_log("coop: objects: %s %#llx (placement %016llx): this game's now: no longer followed, sent from here", o->name[0] ? o->name : "placed thing",
                           (unsigned long long)o->local, (unsigned long long)o->phash);
                }
                continue;
            }
            if (o->taken) o->taken = 0;   // handed on again: followed
        }
        if (o->taken) continue;   // ours: the lines here are an old owner's, sent before it saw the hand-over
        // following again after a gap (its owner stopped sending while it rested, then sent again): the velocity it gained
        // on its own meanwhile is not this game's push (w44b: a copy that fell freely 0.17 s sent -1.7 m/s): placed afresh first
        if (t - o->follow_at > 0.1) o->vel_zeroed = 0;
        o->follow_at = t;
        if (o->body.actor != o->local && (t - o->body_tried > 2 || (!o->phash && !o->frame.have))) {
            char nm[48] = "";
            actor_name(o->local, nm);
            o->vel_zeroed = 0;
            if (!body_find_near(o->local, &o->body, nm, 1.5, o->phash ? NULL : o->pre)) o->body_tried = t;
            else keep_frame(&o->body, &o->frame), free(o->pre), o->pre = NULL;
        }
        // our spawned copy: its body appears where it was spawned; it isn't moved until that body is found there
        // (moved first, the search near the moved actor never finds it: coop-tests 123)
        if (!o->phash && !o->frame.have) continue;
        o->body.turn = o->in_set || !actor_build(o->local);
        // TASK-043: this game pushed what it doesn't own. TASK-044: a thing with no placement too, owned by its author (the
        // game that sends it: the claim's id, r_owner); the push goes to that player only ("J 0 <author's actor> dv <author>
        // <name>"): the actor id is a pointer in the author's game and may be a live actor in any other. (TASK-043's qfps3 loop,
        // a vendor caravan's wheel copies pushed by that game's own wheels, is gone at its cause: the caravan isn't sent, its
        // parts belong to the vendor, owned_kids_update.)
        // Not while its sender holds it (the holder's say, PROP-005 rule 3; g123k: a carried plank's copy sent gravity as 40
        // pushes) and not for a part of a glued build (g125j: two parts of one build "pushed" exactly opposite ways = the glue
        // pulling the copies together, a force inside one unit; a real push on a build is the mass-weighted net of its
        // parts, not read yet: such a push is lost here, logged once).
        if (o->in_set || o->src_build) {
            static int said;
            if (!said++) rt_log("coop: objects: following a part of another player's build: pushes on build parts are not sent from here (known gap: the build's net push is not read yet)");
        }
        if ((o->phash || o->r_owner >= 0) && !(o->r_owner >= 0 && o->r_held_s >= 0) && !o->in_set && !o->src_build &&
            o->body.actor == o->local && o->vel_zeroed && t - o->imp_at >= IMPULSE_EVERY_S) {
            uint64_t arr = body_array();
            float v[3], pv[3];
            int vel = arr && rd(arr + (uint64_t)o->body.slot[0] * BODY_SLOT + 0x60, v, 12) &&
                      v[0] * v[0] + v[1] * v[1] + v[2] * v[2] > IMPULSE_MIN_MS * IMPULSE_MIN_MS && isfinite(v[0] + v[1] + v[2]);
            int pend = body_pending_push(o->local, pv) && pv[0] * pv[0] + pv[1] * pv[1] + pv[2] * pv[2] > IMPULSE_MIN_MS * IMPULSE_MIN_MS;
            g_push_vel += vel, g_push_pend += pend, g_push_both += vel && pend;
            if (push_by_pending()) vel = pend, memcpy(v, pv, 12);   // the game's own request, not the solver's answer to our placement
            if (vel) {
                char line[160], tag[70] = "";
                if (g_map[0]) snprintf(tag, sizeof tag, " @%s", g_map);
                int n = snprintf(line, sizeof line, "J %llx %llx %.3f %.3f %.3f %d %s%s\n", (unsigned long long)o->phash,
                                 (unsigned long long)o->uid, v[0], v[1], v[2], o->phash ? -1 : o->r_owner, o->name[0] ? o->name : "-", tag);
                obj_out_put(line, n);
                o->imp_at = t;
                static int said;
                if (said++ < 40) rt_log("coop: objects: %016llx/%llx pushed here (%.1f %.1f %.1f m/s): sent to its owner", (unsigned long long)o->phash,
                                        (unsigned long long)o->uid, v[0], v[1], v[2]);
            }
        }
        // TASK-053 (PROP-006): the copy is put in place with the engine's set-transform (its wrapper and every body, awake or
        // asleep), not by writing its body slot: a slot write is undone for a body at rest (TASK-050, coop-tests 187). Its body
        // slot (o->body) is still found, for reading its velocity. An actor without a physics object: as before.
        if (o->body.actor == o->local && place_q_push(o->local, o->pos, o->rot)) o->vel_zeroed = 1;
        else {
            if (o->body.actor == o->local) {
                if (!body_place(&o->body, o->pos, o->rot)) o->body.actor = 0, o->vel_zeroed = 0;
                else o->vel_zeroed = 1;
            }
            place(o->local, o->pos);
            wr(o->local + ROT_AT, o->rot, 36);
        }
        static double said;
        float at[3], ar[9];
        if (t - said > 2 && rd(o->local + POS_AT, at, 12) && rd(o->local + ROT_AT, ar, 36))
        {
            double bp[3] = {0};
            float bq[4] = {0};
            uint64_t arr = body_array();
            if (arr && o->body.actor == o->local) rd(arr + (uint64_t)o->body.slot[0] * BODY_SLOT + BODY_POS, bp, 24), rd(arr + (uint64_t)o->body.slot[0] * BODY_SLOT, bq, 16);
            said = t, rt_log("coop: objects: following %016llx: sent %.1f %.1f %.1f heading %.0f, here %.1f %.1f %.1f heading %.0f (body %s, slot %d at %.1f %.1f %.1f q %.2f %.2f %.2f %.2f, t %d)",
                             (unsigned long long)o->phash, o->pos[0], o->pos[1], o->pos[2], atan2(o->rot[2], o->rot[0]) * 180 / M_PI,
                             at[0], at[1], at[2], atan2(ar[2], ar[0]) * 180 / M_PI, o->body.actor == o->local ? "placed" : "not found",
                             o->body.slot[0], bp[0], bp[1], bp[2], bq[0], bq[1], bq[2], bq[3], o->body.t);
        }
    }
    glue_sets(c);
    plat_mutex_unlock(&g_lock);
    place_q_run(c);   // the copies placed above and the resting holds: the engine's set-transform, no lock held
}

// ---- the frame tick (nvn_api_obj.c, at every present, on the presenting guest thread)

// Guest: where a mirror is MIRROR_DELAY_S ago, between the host's samples (the latest if there is nothing after it).
static int enemy_owner_ph(uint64_t ph, const float p[3], double t);   // below (TASK-047)
static void enemy_line(const char *line);   // below (TASK-047)
static Mirror *mirror_of(uint64_t a);   // below
// TASK-047: does this game own enemy `a` (and so simulate and send it, its blocks, parts and hits)? The owner rule by its
// placement (unplaced: its maker, TASK-164), and it is no copy of another game's enemy here. While the owner isn't decided yet (a player
// here whose position isn't known), nobody: e47c, the guest sent its Construct's blocks before it knew, both games pinned each other's.
static int enemy_mine(uint64_t a) {
    float p[3];
    if (!a || mirror_of(a) || !rd(a + POS_AT, p, 12)) return 0;
    plat_mutex_lock(&g_lock);
    int mine = enemy_owner_ph(placement_hash(a), p, now_s()) == my_id();
    plat_mutex_unlock(&g_lock);
    return mine;
}
static void mirror_at(const Mirror *m, double t, float pos[3], float rot[9]) {
    memcpy(pos, m->pos, 12), memcpy(rot, m->rot, 36);
    t -= MIRROR_DELAY_S;
    for (int i = 0; i + 1 < m->nring; i++) {   // newest pair first
        const MirrorSample *b = &m->ring[(m->head + 2 * MIRROR_RING - 1 - i) % MIRROR_RING];
        const MirrorSample *a = &m->ring[(m->head + 2 * MIRROR_RING - 2 - i) % MIRROR_RING];
        if (t < a->t && i + 2 < m->nring) continue;
        if (t >= b->t) return;   // after the newest
        float dx = b->pos[0] - a->pos[0], dy = b->pos[1] - a->pos[1], dz = b->pos[2] - a->pos[2];
        float f = b->t > a->t ? (float)((t - a->t) / (b->t - a->t)) : 1;
        if (f < 0) f = 0;
        if (dx * dx + dy * dy + dz * dz > MIRROR_JUMP_M * MIRROR_JUMP_M) f = 1;
        for (int k = 0; k < 3; k++) pos[k] = a->pos[k] + f * (b->pos[k] - a->pos[k]);
        // the rotation: blend, then make its rows square again (Gram-Schmidt); a half turn blends to nothing: take b
        float r[9];
        for (int k = 0; k < 9; k++) r[k] = a->rot[k] + f * (b->rot[k] - a->rot[k]);
        float l0 = sqrtf(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]);
        if (!(l0 > 0.1f)) { memcpy(rot, b->rot, 36); return; }
        for (int k = 0; k < 3; k++) r[k] /= l0;
        float d = r[0] * r[3] + r[1] * r[4] + r[2] * r[5];
        for (int k = 0; k < 3; k++) r[3 + k] -= d * r[k];
        float l1 = sqrtf(r[3] * r[3] + r[4] * r[4] + r[5] * r[5]);
        if (!(l1 > 0.1f)) { memcpy(rot, b->rot, 36); return; }
        for (int k = 0; k < 3; k++) r[3 + k] /= l1;
        r[6] = r[1] * r[5] - r[2] * r[4], r[7] = r[2] * r[3] - r[0] * r[5], r[8] = r[0] * r[4] - r[1] * r[3];
        memcpy(rot, r, 36);
        return;
    }
}

// Guest: the host owns each enemy's life. Damage the guest's copy took since the last sync goes to the host as a hit
// ("H <host id> <damage>"); the host's life is then written into the copy (a lower one at once, a higher one only 1 s
// after our last hit, so a hit on its way doesn't flicker back).
static void mirror_life(Mirror *m, double t) {
    uint64_t la = life_addr(m->local);
    int32_t mine;
    if (!la || !rd(la, &mine, 4)) return;
    if (m->life_set >= 0 && mine < m->life_set && (g_joined || g_role == 1)) {
        // TASK-047: to the enemy's owner ("H <its id there> <damage> <owner>"): a guest sends it to the host, which applies it
        // (its own enemy) or passes it on to the owning guest; the host sends it straight to that guest
        char line[96];
        size_t n = (size_t)snprintf(line, sizeof line, "H %llx %d %d\n", (unsigned long long)m->host_id, m->life_set - mine, m->from);
        if (g_role == 1) relay_to(m->from, line, n);
        else if (g_nout + n <= sizeof g_out) memcpy(g_out + g_nout, line, n), g_nout += n;   // sent within COOP_SEND_MS
        rt_log("coop: hit %s (player %d's) for %d (life here %d)", m->name, m->from, m->life_set - mine, mine);
        m->life_set = mine, m->hit_at = t;
    }
    if (m->host_life >= 0 && m->host_life != mine && (m->host_life < mine || t - m->hit_at > 1.0)) {
        int32_t v = m->host_life;
        wr(la, &v, 4);
        m->life_set = v, mine = v;
    } else if (m->life_set < 0 && m->host_life >= 0)
        m->life_set = mine;
    if (mine <= 0 && m->life_set >= 0 && !m->defeat_noted) {   // our copy dies: the host counts that defeat (J-038)
        m->defeat_noted = 1;
        coop_progress_copy_defeated(m->name);
    }
}

static void enemy_scan(double t);
static double flat_angle(const float *from, const float *fwd, const float *to, double *dist) {   // degrees off fwd
    double dx = to[0] - from[0], dz = to[2] - from[2], a = atan2(dx, dz) - atan2(fwd[2], fwd[8]);
    while (a > M_PI) a -= 2 * M_PI;
    while (a < -M_PI) a += 2 * M_PI;
    *dist = sqrt(dx * dx + dz * dz);
    return fabs(a) * 180 / M_PI;
}
static void test_ghost(uint64_t link, double t) {
    float p[3], r[9], ep[3], er[9];
    if (!rd(link + POS_AT, p, 12) || !rd(link + ROT_AT, r, 36)) return;
    if (!g_test_ghost.on) {   // a real guest: where it is
        CoopTag tag[COOP_PLAYERS];
        if (!coop_player_tags(tag, COOP_PLAYERS)) return;
        memcpy(g_test_ghost.pos, tag[0].feet, 12);
    } else if (!g_test_ghost.done) {
        float l = sqrtf(r[2] * r[2] + r[8] * r[8]);
        if (!(l > 1e-3f)) r[2] = 0, r[8] = l = 1;
        g_test_ghost.pos[0] = p[0] + (float)g_test_ghost.dist * r[2] / l, g_test_ghost.pos[1] = p[1] + (float)g_test_ghost.up;
        g_test_ghost.pos[2] = p[2] + (float)g_test_ghost.dist * r[8] / l;
        g_test_ghost.done = 1;
        coop_target_test(g_test_ghost.pos);
        rt_log("coop: test player at %.1f %.1f %.1f", g_test_ghost.pos[0], g_test_ghost.pos[1], g_test_ghost.pos[2]);
    }
    static double next;
    if (g_test_ghost.on && t >= next) next = t + 0.25, enemy_scan(t);   // with no guest the network thread makes no passes
    if (t < g_test_ghost.next_log || g_paths_enemy < 2) return;
    g_test_ghost.next_log = t + 1;
    char st[160], nm[48];
    uint64_t e = g_paths_enemy;
    int life = -1;
    game_player_life(&life, NULL);
    if (!actor_name(e, nm) || !rd(e + POS_AT, ep, 12) || !rd(e + ROT_AT, er, 36)) return;
    double dg, dl, ag = flat_angle(ep, er, g_test_ghost.pos, &dg), al = flat_angle(ep, er, p, &dl);
    coop_target_stats(e, st, sizeof st);
    rt_log("coop: ghosttest t %.0f %s: to the other player %.1f m %.0f deg, to Link %.1f m %.0f deg, Link's life %d; %s", t, nm, dg, ag,
           dl, al, life, st);
}

// ---- the enemy walk (TASK-030). Four times a second each game lists every Enemy_ actor in its world (name, place, life,
// placement hash) into g_walk, under g_lock. Everything that must know whether an actor still exists uses this list, not a
// name read of an old address: an unloaded actor's memory still reads its name (coop-tests 161, K2b), so a mirror bound
// to it went on writing place, rotation and life into freed memory. The same walk serves the guest's lone delete (which
// now binds before it deletes) and the kills shared both ways below.
#define WALK_S 0.25
// This game's own death reload (coop_retry, a game thread): the guest lets every copy go before the world unloads, and
// spawns no copy for RELOAD_SPAWN_WAIT_S after it, so the enemies its own world loads again are found and taken over
// instead of a copy spawned now and the own one deleted when it loads (coop-tests 168 `f2n`: 10-20 s after the death).
#define RELOAD_SPAWN_WAIT_S 25.0
static volatile int32_t g_reload_flag;   // set at the reservation, taken by the guest tick
static double g_reload_t = -1;           // world seconds of the last death reload here (-1: none)
enum { WALK_MAX = 256 };
typedef struct { uint64_t a, phash; char name[48]; float pos[3]; int life; } WalkEnemy;
static int roaming_dragon(const char *name);   // coop_travelers.inc (TASK-180)
static WalkEnemy g_walk[WALK_MAX], g_walk_prev[WALK_MAX];
static int g_nwalk, g_nwalk_prev;
static double g_walk_at = -1;   // world seconds of the last walk (-1: none yet)
static int walk_one(uint64_t a, const char *name, void *ctx) {
    (void)ctx;
    if (strncmp(name, "Enemy_", 6) || roaming_dragon(name) || g_nwalk >= WALK_MAX) return 0;   // TASK-180: not the dragons
    WalkEnemy *w = &g_walk[g_nwalk];
    if (!rd(a + POS_AT, w->pos, 12)) return 0;
    w->a = a, w->phash = placement_hash(a), w->life = life_get(a);
    snprintf(w->name, sizeof w->name, "%s", name);
    g_nwalk++;
    return 0;
}
static const WalkEnemy *walk_find(const WalkEnemy *list, int n, uint64_t a) {
    for (int i = 0; i < n; i++)
        if (list[i].a == a) return &list[i];
    return NULL;
}
static Mirror *mirror_of(uint64_t a) {   // the mirror whose copy a is, or NULL
    for (int j = 0; j < g_nmirror; j++)
        if (g_mirror[j].local == a) return &g_mirror[j];
    return NULL;
}

// Guest: an enemy here near its owner's Link (within LONE_RANGE_M, less than the ENEMY_RANGE_M the owner sends) that the owner
// does not send. Four times a second (each walk), under g_lock. Since TASK-164 a placed one is asked about, never deleted on
// silence, and unplaced ones are their maker's (lone_tick below). (TASK-030's take-over of an own enemy by a host enemy of the
// same name, bind_lone, went with it: unplaced enemies are bound in mirrors_tick only, placed ones by their placement.)
#define LONE_WAIT_S 3.0
enum { MAX_LONE = 64 };
static struct { uint64_t a; double since, seen; } g_lone[MAX_LONE];
static int g_nlone;

// A mirror loses its copy (gone, deleted, far, or the host stopped sending it): every field that belonged to that copy
// goes back to "none", so the next copy starts clean (TASK-030: life_set and defeat_noted used to carry over, so a second
// copy's death was counted as this game's own and the host counted it twice).
static void mirror_unbind(Mirror *m) {
    for (int k = 0; k < g_nlone; k++)
        if (g_lone[k].a == m->local) g_lone[k] = g_lone[--g_nlone];
    m->local = 0, m->ours = 0, m->spawned_at = 0, m->near_since = 0, m->far_said = 0, m->bound_at = 0;
    memset(&m->body, 0, sizeof m->body), m->body_tried = 0;
    m->life_set = -1, m->defeat_noted = 0, m->hit_at = 0, m->frames = m->moving = 0;
}
static void mirrors_unbind_all(const char *why) {
    int n = 0;
    for (int j = 0; j < g_nmirror; j++)
        if (g_mirror[j].local) mirror_unbind(&g_mirror[j]), n++;
    g_nlone = 0;
    if (n) rt_log("coop: %s: %d copies of the host's enemies let go (found again from the actor list)", why, n);
}
static void mirror_bind(Mirror *m, uint64_t a, int ours, double t) {
    mirror_unbind(m);
    m->local = a, m->ours = ours, m->bound_at = t;
}

// TASK-119: relative to the enemy's owner, not to player 0 (a server has none). TASK-164 (Saito's choice, 2026-12-04: the full
// per-class rule, Fable t164/fable-B-lone-spawner.md): this used to delete, after 3 s of silence, any enemy here that another
// shown player "owned" and did not send. Every unplaced enemy belonged to the world reference, so a non-reference game's own
// spawner output (AutoPlacement: Keese, Chuchus, Stal, Octoroks...; Gibdo nests; summons) was deleted and its spawner made it
// again: endless churn and a spawner fighting co-op. Silence is no proof, so now:
//   - unplaced enemies belong to the game that made them (enemy_owner_ph) and are never "lone": the maker sends them, the
//     others show copies (or take an own one over as the copy, the lower player id's way: mirrors_tick);
//   - a placed enemy here that its owner (near, shown) does not send is ASKED about: "D? <placement> <x y z> <me>"; the owner
//     answers with the usual "D <placement>" only when its own game records it beaten (co-op's list or the game's own save
//     key, dead_asks_tick), and the D path then records and deletes it in every game (it stays beaten here after a reload,
//     which the old delete never did). A twin only late to load or asleep there is never deleted;
//   - co-op's own copy (a mirror's spawned one) whose sender stopped sending near it is deleted as before (it is ours).
static int dead_has(uint64_t h);   // below (TASK-030)
static struct { uint64_t ph; float p[3]; } g_lone_ask[16];   // placed enemies to ask their owner about (game thread, under g_lock)
static int g_nlone_ask;
static void lone_tick(Cpu *c, double t) {
    CoopTag tag[COOP_PLAYERS];
    int n = coop_player_tags(tag, COOP_PLAYERS);
    if (!g_joined || !n) { g_nlone = 0; return; }
    uint64_t found[MAX_LONE];
    int nf = 0;
    for (int i = 0; i < g_nwalk && nf < MAX_LONE; i++) {
        const WalkEnemy *w = &g_walk[i];
        if (w->life == 0) continue;   // dying: its death plays out (and drops its loot, as the host's did)
        Mirror *was = mirror_of(w->a);
        int owner;
        if (!w->phash) {   // unplaced: only co-op's own copy of another game's enemy can be lone here
            if (!was || !was->ours) continue;
            owner = was->from;
        } else owner = enemy_owner_ph(w->phash, w->pos, t);
        if (owner == my_id()) continue;   // TASK-047: ours: this game sends it
        const float *hp = NULL;
        for (int k = 0; k < n && !hp; k++)
            if (tag[k].id == owner) hp = tag[k].feet;
        if (!hp) continue;   // its owner isn't shown here: nobody sends it to us yet
        float dx = w->pos[0] - hp[0], dy = w->pos[1] - hp[1], dz = w->pos[2] - hp[2];
        if (dx * dx + dy * dy + dz * dz >= LONE_RANGE_M * LONE_RANGE_M) continue;
        if (was && t - was->seen <= LONE_WAIT_S) continue;   // a copy of an enemy its owner still sends
        if (w->phash && dead_has(w->phash)) continue;   // beaten elsewhere already: dead_tick deletes it
        found[nf++] = w->a;
    }
    int keep = 0;
    for (int i = 0; i < nf; i++) {
        uint64_t a = found[i];
        int k = 0;
        while (k < g_nlone && g_lone[k].a != a) k++;
        if (k == g_nlone) {
            if (g_nlone == MAX_LONE) continue;
            g_lone[g_nlone++] = (typeof(g_lone[0])){a, t, t};
            continue;
        }
        g_lone[k].seen = t;
        if (t - g_lone[k].since < LONE_WAIT_S) continue;
        const WalkEnemy *w = walk_find(g_walk, g_nwalk, a);
        g_lone[k].since = t + 60;   // once; again in a minute if it is still here and still not sent
        if (!w->phash) {   // co-op's own copy, its sender stopped: ours to remove
            Mirror *m = mirror_of(a);
            rt_log("coop: %s %#llx at %.1f %.1f %.1f: our copy of player %d's enemy, no longer sent: %s", w->name, (unsigned long long)a,
                   w->pos[0], w->pos[1], w->pos[2], m ? m->from : -1, actor_delete(c, a) ? "deleted" : "not deleted");
            if (m) mirror_unbind(m);
            continue;
        }
        if (g_nlone_ask < 16) g_lone_ask[g_nlone_ask].ph = w->phash, memcpy(g_lone_ask[g_nlone_ask].p, w->pos, 12), g_nlone_ask++;
        rt_log("coop: %s %#llx at %.1f %.1f %.1f (placed %016llx): its owner does not send it: asked whether it is beaten there",
               w->name, (unsigned long long)a, w->pos[0], w->pos[1], w->pos[2], (unsigned long long)w->phash);
    }
    for (int k = 0; k < g_nlone; k++)   // forget the ones not seen now (bound, gone, or away from the host)
        if (t - g_lone[k].seen < 0.1) g_lone[keep++] = g_lone[k];
    g_nlone = keep;
}

// ---- enemy kills shared both ways (TASK-030; DECISIONS 2026-11-25 "Enemy kills shared both ways", Josh). A game that sees
// one of its own *placed* enemies die (life > 0 in the last walk, 0 now; placement hash [[actor+0x370]+0x88] known; no
// mirror's copy here) sends "D <placement hash hex>" (guest -> host, who passes it on to the other guests; host -> every
// guest). Every game keeps the beaten placement hashes of this session in g_dead and deletes (not kills: no second drop)
// its own twin of one whenever it is loaded and alive, so a camp one player cleared stays cleared when another comes, and
// a deleted twin that loads again with its area goes again (coop-tests 26). A twin that is a copy of a host enemy here (a
// mirror's local) is left alone: that death arrives through its life already. A Blood Moon (the game's own respawn,
// F_BLOOD_NOW coming on in this game's clock, or Sequence_ControlInEvent leaving BloodyMoon) empties the list. Not kept across sessions (a restart brings them back).
enum { DEAD_MAX = 1024, DEAD_RETRY_S = 2 };
// GameData enum Sequence_ControlInEvent and its Blood Moon values (murmur3 of the names; gd_names.py's table)
#define SEQ_CONTROL_IN_EVENT 0x8c1bbe2fu
#define SEQ_BLOODY_MOON 0xc48d003eu
#define SEQ_MEMORY_BLOODY_MOON 0x25d4866bu
static uint64_t g_dead[DEAD_MAX];   // under g_lock
static int g_ndead;
// TASK-087: what the game itself keeps for a beaten placed enemy, and what its camp reads. A camp's chest
// (TBox_Field_Enemy*) is unlocked by the camp's logic graph (Banc AiGroups, Logic/SetEnemySpot_*_AllDeath: every member's
// actor-logic node output "Dead", ANDed, -> BreakeBase -> the chest's Unlock). The game refreshes that output in each
// logic update (main+0x38f70, inlined in main+0x1948d80) as: bit 0 of the placement's state word ([actor+0x370]+0x98) OR
// the GameData Bool64bitKey of the placement hash ([actor+0x370]+0x88; the manager's sorted table, 16-byte entries
// {key, reset type, value at +0xc}, count at +0xc58, entries at +0xc60, built from GameDataList by main+0x796110, so
// every placed enemy with a save flag is in it). A death here sets both through main+0x195321c(actor, save) (the state
// bit, the logic's notice main+0x38e30, and the key by main+0x2ab6dcc unless GameData bool 0x2e23f646 is on). A twin
// beaten elsewhere was only deleted here, so neither was ever set: this game's camp never saw its members dead and the
// chest stayed locked (and the enemy came back with its area, to be deleted again). So the same record is made here
// for every enemy another game beat: main+0x195321c on the loaded twin before it is deleted, and the key itself for
// one that is not loaded (the game then leaves it out at load and its camp counts it, as on a return to a camp cleared
// alone). The game's own Blood Moon resets the keys by their reset type, in every game, and the list is emptied then.
// Each game's chest keeps its own "opened" key: everyone gets the contents.
enum { B64_COUNT_AT = 0xc58, B64_ENTRIES_AT = 0xc60, B64_QCAP_AT = 0xc68, B64_QUEUED_AT = 0xc78, B64_ENTRY = 16, B64_VALUE_AT = 0xc,
       B64_SETS_PER_WALK = 16 };
#define GD_NO_PLACEMENT_SAVE 0x2e23f646u   // the bool main+0x195321c checks before it writes a placement's key (name not resolved)
static const uint64_t kGameDataPP = 0x395dff0, kB64Set = 0x2ab6dcc, kMarkDead = 0x195321c;
static const uint32_t kB64SetEntry[4] = {0xb40003c2, 0xaa0003e8, 0x91316000, 0xb940000a};
static const uint32_t kMarkDeadEntry[4] = {0xd10103ff, 0xa9017bfd, 0xf90013f5, 0xa9034ff4};
// Beside g_dead (under g_lock): other = beaten in another game or session (an own kill's record is the game's own, at
// the end of its death); idx = the key's place in the game's table (-1 not looked up yet, -2 not in it: no save flag);
// asked = when the key was last set here (again after DEAD_RETRY_S if it still reads 0: a loaded older save).
static struct { int32_t idx; uint8_t other, said; double asked; } g_dead_x[DEAD_MAX];
static int g_dead_replay = -1;   // guest: the next g_dead entry to send after a (re)join (-1: none); under g_lock
static struct { uint64_t a; double at; } g_dead_asked[32];   // twins asked to go lately (not asked again for DEAD_RETRY_S)
// TASK-174: placed enemies another game killed just now (a live D, not a join's replay "D <h> r"). A twin of one of them alive here
// within DEAD_KILL_M of this game's Link dies (its life set to 0, as a mirror's copy dies) and so drops its own loot, as every
// mirror does; before, it was deleted ("vanished, no drops": a fight both games ran as their own). Farther or later: deleted.
enum { DEAD_LIVE_MAX = 32 };
#define DEAD_LIVE_S 10.0
#define DEAD_KILL_M 100.0f
static struct { uint64_t ph; double at; } g_dead_live[DEAD_LIVE_MAX];   // under g_lock
static int dead_live(uint64_t ph, double t) {
    for (int k = 0; k < DEAD_LIVE_MAX; k++)
        if (g_dead_live[k].ph == ph && t - g_dead_live[k].at < DEAD_LIVE_S) return 1;
    return 0;
}
static int dead_has(uint64_t h) {
    for (int i = 0; i < g_ndead; i++)
        if (g_dead[i] == h) return 1;
    return 0;
}
// TASK-047 (Josh, 2026-11-26): the beaten list is kept in the co-op save. <profile>/coop-beaten.txt (one placement hash in hex
// per line) is read at start (the launcher, coop_session.py, puts the world's list there at start/join), each new entry is
// appended, and a Blood Moon empties it (guests' kills reach the host as D lines). It stays in the profile: since TASK-109
// nothing copies a shared list in or out (a --new-game starts it empty); '#' lines (an older launcher's) are skipped.
static void beaten_file(char *path, size_t n) { snprintf(path, n, "%s/coop-beaten.txt", rt_config()->profile); }
// TASK-157 (Saito, 2026-12-03): an enemy placed in a shrine is never shared as beaten. A shrine is a map of its own that the
// game makes again on each visit; with its enemies kept beaten (here, in every game, on the server) a shrine beaten once
// came back without them and could not be finished, even alone: a co-op Retry reloaded the shrine and this game's own kills
// were deleted as "beaten in another game" (Saito's log, Dungeon083). Known by the placement hash (kShrineEnemies, from the
// game's shrine bancs: no map read, so an incoming D and an old list are judged the same way as an own kill). Not stored,
// not sent, a D for one ignored, dropped from the lists at start; the game's own kill behaves as in single player.
#include "coop_shrine_enemies.h"
// Keys to clear (g_unset): the game keys of entries co-op forgets that the game will not reset itself. Co-op set the key of
// every enemy in its list (TASK-087), so (1) a shrine entry dropped from a list has its key cleared once (Saito: "clear per
// dropped entry"), and (2) at a Blood Moon every entry of the list being emptied has its key cleared: the game resets the
// keys by their reset type, and Zonai constructs (type 208 = 16|64|128) have no Blood Moon bit, so a construct another
// game beat stayed away here past the Blood Moon that emptied the list (Saito 2026-12-03: "the full beaten list reset on
// Blood Moon"; one-time story bosses are behind quest flags). A key already 0 (the game reset it) needs nothing. Kept in
// <profile>/coop-key-repair.txt until the game has saved with every one of them clear (a save loaded before that brings
// the keys back: they are cleared again). Under g_lock.
#define BROKEN_MAX 512   // TASK-058's staying breaks (g_broken below); here for g_unset's room (TASK-171)
static uint64_t g_unset[DEAD_MAX + sizeof kShrineEnemies / sizeof kShrineEnemies[0] + BROKEN_MAX];
static uint8_t g_unset_break[sizeof g_unset / sizeof g_unset[0]];   // TASK-171: 1 a staying break's key (for the log line only)
static int g_nunset;
static void unset_file(char *path, size_t n) { snprintf(path, n, "%s/coop-key-repair.txt", rt_config()->profile); }
static void unset_add(uint64_t h) {
    for (int i = 0; i < g_nunset; i++)
        if (g_unset[i] == h) return;
    if (g_nunset < (int)(sizeof g_unset / sizeof g_unset[0])) g_unset_break[g_nunset] = 0, g_unset[g_nunset++] = h;
}
static void unset_save(void) {   // the file follows the list (removed when empty)
    char path[1024];
    unset_file(path, sizeof path);
    if (!g_nunset) {
        remove(path);
        return;
    }
    FILE *f = fopen(path, "w");
    if (!f) return;
    for (int i = 0; i < g_nunset; i++) fprintf(f, "%016llx\n", (unsigned long long)g_unset[i]);
    fclose(f);
}
static void beaten_file_restart(const char *path) {   // empty (a Blood Moon)
    FILE *f = fopen(path, "w");
    if (f) fclose(f);
}
static void beaten_file_add(uint64_t h) {
    char path[1024];
    beaten_file(path, sizeof path);
    FILE *f = fopen(path, "a");
    if (f) fprintf(f, "%016llx\n", (unsigned long long)h), fclose(f);
}
static int dead_add(uint64_t h, int other) {   // 1 if new; other: beaten in another game (TASK-087)
    if (!h || shrine_enemy(h) || dead_has(h)) return 0;   // TASK-157: never a shrine's
    if (g_ndead == DEAD_MAX) {   // forget the oldest
        memmove(g_dead, g_dead + 1, (DEAD_MAX - 1) * sizeof g_dead[0]);
        memmove(g_dead_x, g_dead_x + 1, (DEAD_MAX - 1) * sizeof g_dead_x[0]), g_ndead--;
    }
    g_dead_x[g_ndead] = (typeof(g_dead_x[0])){-1, (uint8_t)(other != 0), 0, -1e9};
    g_dead[g_ndead++] = h;
    beaten_file_add(h);
    return 1;
}
// TASK-109 (Saito, 2026-11-30): no shared co-op save. Each profile's coop-beaten.txt is that save's own list, read here
// as it is; what another game beats arrives live ("D" lines, and the host's list at a join). A guest's join replay sends
// only its own kills (below): its file's older entries may be another session's or another group's, never the host's world.
static void beaten_file_read(void) {   // at start: the co-op world's list (under g_lock)
    char path[1024], line[64];
    beaten_file(path, sizeof path);
    char fix[1024];   // TASK-157: an earlier start's keys to clear, not finished yet (the game had not saved since)
    unset_file(fix, sizeof fix);
    FILE *f = fopen(fix, "r");
    while (f && fgets(line, sizeof line, f)) {
        uint64_t h = strtoull(line, NULL, 16);
        if (h) unset_add(h);
    }
    if (f) fclose(f);
    int was_fix = g_nunset, n = 0, shrine = 0;
    if ((f = fopen(path, "r"))) {
        while (fgets(line, sizeof line, f)) {
            if (line[0] == '#') continue;
            uint64_t h = strtoull(line, NULL, 16);
            if (h && shrine_enemy(h)) shrine++, unset_add(h);   // TASK-157: dropped, its key cleared (unset_tick)
            else if (h && !dead_has(h) && g_ndead < DEAD_MAX)
                g_dead_x[g_ndead] = (typeof(g_dead_x[0])){-1, 1, 0, -1e9}, g_dead[g_ndead++] = h, n++;   // an earlier session's: this save may not have it
        }
        fclose(f);
    }
    if (shrine) {   // the list without them (written before the repair file: a crash in between leaves both, read again next start)
        unset_save();
        char tmp[1100];
        snprintf(tmp, sizeof tmp, "%s.tmp", path);
        FILE *w = fopen(tmp, "w");
        for (int i = 0; w && i < g_ndead; i++) fprintf(w, "%016llx\n", (unsigned long long)g_dead[i]);
        if (w && !fclose(w)) rename(tmp, path);
        rt_log("coop: %d shrine enemies dropped from this save's beaten list (%s): shrines are never shared as beaten (TASK-157); "
               "their keys are cleared once (%d to clear)", shrine, path, g_nunset);
    } else if (was_fix) rt_log("coop: %d enemy keys still to clear from an earlier start (%s)", was_fix, fix);
    if (n) rt_log("coop: %d beaten placed enemies in this save's list (%s): they stay beaten until a Blood Moon", n, path);
}
// "D <hash>" from another game (network threads; the host has already passed a guest's on to the other guests)
static struct { uint64_t ph; float p[3]; int asker; } g_dead_q[16];   // TASK-164: "D?" asks from other games (g_lock)
static int g_ndead_q;
static void dead_line(const char *line) {
    unsigned long long h;
    if (line[1] == '?') {   // TASK-164: "D? <placement> <x y z> <asker>": is this placed enemy beaten in your game (if yours)?
        float p[3];
        int asker = -1;
        if (sscanf(line, "D? %llx %f %f %f %d", &h, &p[0], &p[1], &p[2], &asker) != 5 || !h || asker == my_id()) return;
        plat_mutex_lock(&g_lock);
        if (g_ndead_q < 16) g_dead_q[g_ndead_q].ph = h, memcpy(g_dead_q[g_ndead_q].p, p, 12), g_dead_q[g_ndead_q++].asker = asker;
        plat_mutex_unlock(&g_lock);
        return;
    }
    if (sscanf(line, "D %llx", &h) != 1 || !h) return;
    if (shrine_enemy(h)) {   // TASK-157: an older game's or server's
        rt_log("coop: placed enemy %016llx beaten in another game is a shrine's: ignored (shrines are never shared as beaten)", h);
        return;
    }
    plat_mutex_lock(&g_lock);
    int fresh = dead_add(h, 1);
    if (fresh && !strstr(line, " r")) {   // TASK-174: a kill just now (not a join's replay): a twin in view here dies with its loot
        int k = 0;
        for (int j = 1; j < DEAD_LIVE_MAX; j++)
            if (g_dead_live[j].at < g_dead_live[k].at) k = j;
        g_dead_live[k].ph = h, g_dead_live[k].at = now_s();
    }
    plat_mutex_unlock(&g_lock);
    if (fresh) rt_log("coop: placed enemy %016llx beaten in another game: its twin here goes when loaded", h);
}

// TASK-087: the game's own record of a beaten placed enemy (see g_dead_x above). The game's thread, under g_lock.
static uint64_t b64_mgr(void) {   // the GameData manager once its placement-key table is there (0: not yet)
    uint64_t pp = 0, mgr = 0;
    uint32_t n = 0;
    return rd64(kMain + kGameDataPP, &pp) && rd64(pp, &mgr) && mgr && rd(mgr + B64_COUNT_AT, &n, 4) && n ? mgr : 0;
}
static int32_t b64_index(uint64_t mgr, uint64_t key) {   // the key's place in the table (sorted by key), -2 if not in it
    uint64_t ents = 0, k = 0;
    uint32_t n = 0;
    if (!rd(mgr + B64_COUNT_AT, &n, 4) || !rd64(mgr + B64_ENTRIES_AT, &ents) || !ents) return -1;
    int32_t lo = 0, hi = (int32_t)n - 1;
    while (lo <= hi) {
        int32_t mid = lo + (hi - lo) / 2;
        if (!rd64(ents + (uint64_t)B64_ENTRY * (uint32_t)mid, &k)) return -1;
        if (k == key) return mid;
        if (k < key) lo = mid + 1;
        else hi = mid - 1;
    }
    return -2;
}
static int b64_value(uint64_t mgr, int32_t idx, uint64_t key) {   // 1/0 the key's value, -1 if idx is not this key's place
    uint64_t ents = 0, k = 0;
    uint32_t n = 0;
    uint8_t v = 0;
    if (idx < 0 || !rd(mgr + B64_COUNT_AT, &n, 4) || (uint32_t)idx >= n || !rd64(mgr + B64_ENTRIES_AT, &ents) || !ents ||
        !rd64(ents + (uint64_t)B64_ENTRY * (uint32_t)idx, &k) || k != key || !rd(ents + (uint64_t)B64_ENTRY * (uint32_t)idx + B64_VALUE_AT, &v, 1))
        return -1;
    return v != 0;
}
static int game_fn_is(uint64_t at, const uint32_t *want, const char *what) {   // 1.4.3's function is there
    uint32_t got[4];
    static int said;
    if (rd(kMain + at, got, sizeof got) && !memcmp(got, want, sizeof got)) return 1;
    if (!(said++ & 0xff)) rt_log("coop: %s is not where 1.4.3 has it (main+%#llx): camp chests may stay locked for an away player", what, (unsigned long long)at);
    return 0;
}
// The twin of an enemy beaten elsewhere is loaded and about to be deleted: the game's own record of a death first
// (state bit, the camp logic's notice, the saved key), without the death itself (no second drop).
static int dead_mark_actor(Cpu *c, uint64_t a) {
    if (!game_fn_is(kMarkDead, kMarkDeadEntry, "the placed actor's death record")) return 0;
    rt_call(c, kMain + kMarkDead, 2, a, (uint64_t)1);
    return 1;
}
// Each walk: the keys of the enemies beaten elsewhere whose twin is not loaded here. Not while a Blood Moon runs (the
// game is resetting them; the list is emptied when it ends), and not past half of the game's own queue of key writes.
static void dead_keys_tick(Cpu *c, double t, int blood_moon) {
    uint64_t mgr = blood_moon || !g_ndead ? 0 : b64_mgr();
    static uint64_t no_save_at;
    uint32_t qcap = 0, queued = 0;
    uint8_t no_save = 0;
    if (!mgr || !rd(mgr + B64_QCAP_AT, &qcap, 4) || !rd(mgr + B64_QUEUED_AT, &queued, 4)) return;
    if (!no_save_at) no_save_at = game_flag_value_at(GD_NO_PLACEMENT_SAVE, 'B');
    if (no_save_at && rd(no_save_at, &no_save, 1) && no_save) return;   // as the game's own record does
    queued &= 0xfffff;
    int sets = 0;
    for (int i = 0; i < g_ndead && sets < B64_SETS_PER_WALK && (queued + (uint32_t)sets) * 2 < qcap; i++) {
        if (!g_dead_x[i].other || g_dead_x[i].idx == -2) continue;
        int v = b64_value(mgr, g_dead_x[i].idx, g_dead[i]);
        if (v < 0) {
            g_dead_x[i].idx = b64_index(mgr, g_dead[i]);
            if (g_dead_x[i].idx == -2)
                rt_log("coop: placed enemy %016llx beaten in another game has no key in this game's table (no save flag): its loaded twin's record only",
                       (unsigned long long)g_dead[i]);
            if ((v = b64_value(mgr, g_dead_x[i].idx, g_dead[i])) < 0) continue;
        }
        if (v || t - g_dead_x[i].asked < DEAD_RETRY_S) continue;
        int loaded = 0;   // its twin (or the owner's copy) is here: recorded when it goes (dead_tick), or by its own death
        for (int k = 0; k < g_nwalk && !loaded; k++) loaded = g_walk[k].phash == g_dead[i];
        if (loaded || !game_fn_is(kB64Set, kB64SetEntry, "the placement key write")) continue;
        rt_call(c, kMain + kB64Set, 3, mgr, (uint64_t)1, g_dead[i]);
        g_dead_x[i].asked = t, sets++;
        if (!g_dead_x[i].said)
            g_dead_x[i].said = 1,
            rt_log("coop: placed enemy %016llx beaten in another game: its key set in this game (not loaded here: it stays away and its camp counts it beaten)",
                   (unsigned long long)g_dead[i]);
    }
}

// TASK-157: each walk (under g_lock): every key in g_unset that reads 1 is cleared (the same queued key write as
// dead_keys_tick, value 0); once a save is loaded and the game has saved while every one of them read 0, they are done
// and the file goes. A key the game does not have (no save flag) needs nothing. Not while a Blood Moon runs.
static void unset_tick(Cpu *c, int busy) {
    static uint32_t clear_at = UINT32_MAX;   // the save commits when every key last read 0 (UINT32_MAX: not all clear)
    static int said;
    uint64_t mgr = !g_nunset || busy || !fs_save_load_count() ? 0 : b64_mgr();
    uint32_t qcap = 0, queued = 0;
    if (!mgr || !rd(mgr + B64_QCAP_AT, &qcap, 4) || !rd(mgr + B64_QUEUED_AT, &queued, 4)) return;
    queued &= 0xfffff;
    int all_clear = 1, sets = 0;
    for (int i = 0; i < g_nunset; i++) {
        uint64_t h = g_unset[i];
        int32_t idx = b64_index(mgr, h);
        if (idx == -2) {   // no key: nothing to undo
            g_unset_break[i] = g_unset_break[g_nunset - 1], g_unset[i--] = g_unset[--g_nunset];
            continue;
        }
        int v = b64_value(mgr, idx, h);
        if (v == 0) continue;
        all_clear = 0;
        if (v < 0 || sets >= B64_SETS_PER_WALK || (queued + (uint32_t)sets) * 2 >= qcap || !game_fn_is(kB64Set, kB64SetEntry, "the placement key write"))
            continue;
        rt_call(c, kMain + kB64Set, 3, mgr, (uint64_t)0, h);
        sets++;
        if (said < 64) said++, rt_log("coop: placement %016llx: its key cleared (%s)", (unsigned long long)h,
                                      g_unset_break[i]     ? "a staying break that comes back, forgotten by co-op; TASK-171"
                                      : shrine_enemy(h) ? "a shrine enemy, co-op had kept it beaten; TASK-157"
                                                        : "a placed enemy, the beaten list was emptied by a Blood Moon; TASK-157");
    }
    uint32_t commits = fs_save_commit_count();
    if (!all_clear) clear_at = UINT32_MAX;
    else if (clear_at == UINT32_MAX) clear_at = commits;
    else if (commits != clear_at || !g_nunset) {
        rt_log("coop: enemy keys co-op had set are clear and saved (TASK-157)");
        g_nunset = 0, clear_at = UINT32_MAX;
    } else return;
    if (!g_nunset) unset_save();
}

// Each walk (both roles, under g_lock): report this game's own deaths, delete twins beaten elsewhere, forget at a Blood Moon.
// Returns the bytes of D lines put in out (the host broadcasts them after unlocking).
static void broken_blood_moon_locked(const char *why);   // TASK-171 (the breaks section)
static size_t dead_tick(Cpu *c, double t, char *out, size_t cap) {
    size_t len = 0;
    static int blood_was, seq_was;
    uint32_t fl = 0;
    int blood = g_clock && rd(g_clock - FLAGS_BEFORE, &fl, 4) && (fl & F_BLOOD_NOW);
    // The game's own state (Saito 2026-11-29): GameData Sequence_ControlInEvent (runtime only) is BloodyMoon while the
    // Blood Moon's respawn runs, and MemoryShortageBloodyMoon for the one the game does on its own when memory runs short;
    // back to Idle when it is over. The clock flag above needs the clock found, which often fails in play (play-test
    // logs: "clock: not found; again at the next hour"), and then the list was never emptied.
    static uint64_t seq_at;
    if (!seq_at) seq_at = game_flag_value_at(SEQ_CONTROL_IN_EVENT, 'E');
    uint32_t sv = 0;
    int seq = seq_at && rd(seq_at, &sv, 4) && (sv == SEQ_BLOODY_MOON || sv == SEQ_MEMORY_BLOODY_MOON);
    int ended = seq_was && !seq;   // the respawn is over: the enemies are back
    if (seq != seq_was) rt_log("coop: Blood Moon %s (Sequence_ControlInEvent %s)", seq ? "under way" : "over", seq ? (sv == SEQ_BLOODY_MOON ? "BloodyMoon" : "MemoryShortageBloodyMoon") : "back from it");
    seq_was = seq;
    if ((blood && !blood_was) || ended) kb_clear_locked(ended ? "Blood Moon over" : "Blood Moon (the clock)");   // TASK-097 (dead_tick runs under g_lock)
    if ((blood && !blood_was) || ended) broken_blood_moon_locked(ended ? "Blood Moon over" : "Blood Moon (the clock)");   // TASK-171
    if (((blood && !blood_was) || ended) && g_ndead) {
        for (int i = 0; i < g_ndead; i++) unset_add(g_dead[i]);   // TASK-157: their keys too (constructs: no Blood Moon bit)
        unset_save();
        rt_log("coop: Blood Moon%s: %d beaten placed enemies may come back (their keys cleared where the game keeps them)", ended ? " over" : " (the clock)", g_ndead), g_ndead = 0;
        char path[1024];   // TASK-047: the co-op save's list too
        beaten_file(path, sizeof path);
        beaten_file_restart(path);
    }
    blood_was = blood;
    // TASK-164: the lone asks this walk made, out; the asks of others, answered when the enemy is ours and our game has it beaten
    // (co-op's list, or the game's own save key: beaten before this session). A "D" answer goes through every game's D path.
    for (int i = 0; i < g_nlone_ask; i++) {
        char line[96];
        int n = snprintf(line, sizeof line, "D? %llx %.2f %.2f %.2f %d\n", (unsigned long long)g_lone_ask[i].ph, g_lone_ask[i].p[0],
                         g_lone_ask[i].p[1], g_lone_ask[i].p[2], my_id());
        if (g_role == 1 && len + (size_t)n < cap) memcpy(out + len, line, (size_t)n), len += (size_t)n;
        else if (g_role == 2 && g_nout + (size_t)n <= sizeof g_out) memcpy(g_out + g_nout, line, (size_t)n), g_nout += (size_t)n;
    }
    g_nlone_ask = 0;
    uint64_t amgr = g_ndead_q ? b64_mgr() : 0;
    for (int i = 0; i < g_ndead_q; i++) {
        uint64_t h = g_dead_q[i].ph;
        if (shrine_enemy(h) || enemy_owner_ph(h, g_dead_q[i].p, t) != my_id()) continue;   // not ours to answer
        int listed = dead_has(h), key = amgr ? b64_value(amgr, b64_index(amgr, h), h) : -1;
        if (!listed && key != 1) {
            rt_log("coop: player %d asked about placed enemy %016llx: not beaten here (no answer: it stays)", g_dead_q[i].asker, (unsigned long long)h);
            continue;
        }
        if (!listed) dead_add(h, 1);   // beaten here before this session: shared now like any kill
        rt_log("coop: player %d asked about placed enemy %016llx: beaten here (%s): told the others", g_dead_q[i].asker, (unsigned long long)h,
               listed ? "co-op's list" : "this save's key");
        char line[40];
        int n = snprintf(line, sizeof line, "D %llx\n", (unsigned long long)h);
        if (g_role == 1 && len + (size_t)n < cap) memcpy(out + len, line, (size_t)n), len += (size_t)n;
        else if (g_role == 2 && g_nout + (size_t)n <= sizeof g_out) memcpy(g_out + g_nout, line, (size_t)n), g_nout += (size_t)n;
    }
    g_ndead_q = 0;
    for (int i = 0; i < g_nwalk; i++) {
        const WalkEnemy *w = &g_walk[i];
        if (!w->phash || mirror_of(w->a)) continue;   // spawned (no placement), or a copy of a host enemy here
        if (w->life == 0) {
            const WalkEnemy *was = walk_find(g_walk_prev, g_nwalk_prev, w->a);
            if (!was || was->phash != w->phash || was->life <= 0) continue;
            if (shrine_enemy(w->phash)) {   // TASK-157
                rt_log("coop: %s %#llx (placed %016llx) beaten here in a shrine: not shared (it comes back as the game decides)", w->name,
                       (unsigned long long)w->a, (unsigned long long)w->phash);
                continue;
            }
            if (solo_pos(w->pos) >= 0) {   // TASK-169
                rt_log("coop: %s %#llx (placed %016llx) beaten here in single-player area '%s': not shared", w->name, (unsigned long long)w->a,
                       (unsigned long long)w->phash, g_solo[solo_pos(w->pos)].name);
                continue;
            }
            if (!dead_add(w->phash, 0)) continue;
            rt_log("coop: %s %#llx (placed %016llx) beaten here: told the others", w->name, (unsigned long long)w->a,
                   (unsigned long long)w->phash);
            if (g_role == 1 || g_joined) {
                char line[40];
                int n = snprintf(line, sizeof line, "D %llx\n", (unsigned long long)w->phash);
                if (g_role == 1 && len + (size_t)n < cap) memcpy(out + len, line, (size_t)n), len += (size_t)n;
                else if (g_role == 2 && g_nout + (size_t)n <= sizeof g_out) memcpy(g_out + g_nout, line, (size_t)n), g_nout += (size_t)n;
            }
        } else if (w->life > 0 && dead_has(w->phash)) {
            int k = 0, free_k = -1;
            for (; k < (int)(sizeof g_dead_asked / sizeof g_dead_asked[0]); k++) {
                if (g_dead_asked[k].a == w->a && t - g_dead_asked[k].at < DEAD_RETRY_S) break;
                if (free_k < 0 && t - g_dead_asked[k].at >= DEAD_RETRY_S) free_k = k;
            }
            if (k < (int)(sizeof g_dead_asked / sizeof g_dead_asked[0])) continue;   // asked lately
            if (free_k >= 0) g_dead_asked[free_k].a = w->a, g_dead_asked[free_k].at = t;
            float me[3];
            uint64_t link = player_actor(), la = life_addr(w->a);
            if (dead_live(w->phash, t) && la && link && rd(link + POS_AT, me, 12) &&
                (me[0] - w->pos[0]) * (me[0] - w->pos[0]) + (me[1] - w->pos[1]) * (me[1] - w->pos[1]) + (me[2] - w->pos[2]) * (me[2] - w->pos[2]) <=
                    DEAD_KILL_M * DEAD_KILL_M) {   // TASK-174: in view, killed just now: it dies here too, with its loot
                int32_t zero = 0;
                wr(la, &zero, 4);
                rt_log("coop: %s %#llx (placed %016llx) was beaten in another game just now, in view here: dies here too (its own loot)", w->name,
                       (unsigned long long)w->a, (unsigned long long)w->phash);
                continue;
            }
            int marked = dead_mark_actor(c, w->a);   // TASK-087: the game's own record first, so its camp counts it
            rt_log("coop: %s %#llx at %.1f %.1f %.1f (placed %016llx) was beaten in another game: %s, %s", w->name,
                   (unsigned long long)w->a, w->pos[0], w->pos[1], w->pos[2], (unsigned long long)w->phash,
                   marked ? "recorded beaten here (state, camp logic, key)" : "not recorded", actor_delete(c, w->a) ? "deleted" : "not deleted");
        }
    }
    dead_keys_tick(c, t, blood || seq);   // TASK-087: the ones not loaded here
    unset_tick(c, seq);   // TASK-157/171: keys co-op had set that the game will not reset itself. Not while the respawn runs; on the
                          // Blood Moon's evening (the clock's flag) yes, so a key cleared then is clear for the respawn's reload
    return len;
}

// The walk, both roles, from coop_tick: every WALK_S, then the guest's lone delete and both roles' shared kills.
// ---- TASK-024 investigation switches (logging and test only; not for play): ranged hits that go through enemies
// TOTK_COOP_LIFE_LOG=<metres>: at every enemy walk (WALK_S), each enemy within <metres> of this game's Link whose life
//   changed since the walk before ("lifelog ... a -> b"), tagged as TOTK_COOP_ENEMY_LOG tags it: counts the hits that land
//   in this game, the player's own and (host) the guest's applied ones alike. An arrow that goes through changes nothing.
// TOTK_COOP_BODY_LOG=<metres>[@<period s>]: every period (default 2 s), for each enemy within <metres> of this Link, the
//   physics body slots (the array body_find searches) whose centre is within BODY_LOG_R of the actor's place, nearest
//   first, and on a guest which of them its mirror writes ("held"). "0 slot(s)" for a copy = drawn where no body is.
// TOTK_COOP_NO_ENEMY_BODY=1 (guest): mirrors never look for their copies' bodies, as if body_find always failed.
#define BODY_LOG_R 4.0
static float g_life_log_r = -1;   // -1 not read yet, 0 off
static void life_log_walk(void) {   // under g_lock, right after a walk
    if (g_life_log_r < 0) {
        const char *s = cfg_get("TOTK_COOP_LIFE_LOG");
        g_life_log_r = s && *s ? (float)atof(s) : 0;
    }
    float me[3];
    uint64_t pl = g_life_log_r > 0 ? player_actor() : 0;
    if (!pl || !rd(pl + POS_AT, me, 12)) return;
    for (int i = 0; i < g_nwalk; i++) {
        const WalkEnemy *w = &g_walk[i], *p = walk_find(g_walk_prev, g_nwalk_prev, w->a);
        if (!p || p->life == w->life || strcmp(p->name, w->name)) continue;
        float dx = w->pos[0] - me[0], dy = w->pos[1] - me[1], dz = w->pos[2] - me[2], d = sqrtf(dx * dx + dy * dy + dz * dz);
        if (d >= g_life_log_r) continue;
        const Mirror *m = mirror_of(w->a);
        char tag[96];
        if (!m) snprintf(tag, sizeof tag, "own");
        else snprintf(tag, sizeof tag, "%s of host %#llx", m->ours ? "our copy" : "own, bound", (unsigned long long)m->host_id);
        rt_log("coop: lifelog %s %#llx life %d -> %d at %.1f %.1f %.1f, %.1f m: %s", w->name, (unsigned long long)w->a, p->life,
               w->life, w->pos[0], w->pos[1], w->pos[2], d, tag);
    }
}
typedef struct { float me[3], r2; } BodyLog;
enum { PART_ENEMIES = 32, PART_MAX = 96 };
typedef struct { uint64_t a; int n, slot[PART_MAX]; } PartSet;
static PartSet g_parts[PART_ENEMIES];
static int g_nparts;
static int body_log_one(uint64_t a, const char *name, void *ctx) {
    BodyLog *bl = ctx;
    float p[3];
    if (strncmp(name, "Enemy_", 6) || !rd(a + POS_AT, p, 12)) return 0;
    float dx = p[0] - bl->me[0], dy = p[1] - bl->me[1], dz = p[2] - bl->me[2];
    if (dx * dx + dy * dy + dz * dz >= bl->r2) return 0;
    enum { SHOW = 6 };
    int idx[SHOW], n = 0, total = 0;
    double dist[SHOW], off[SHOW][3];
    for (int i = 0; i < BODY_SLOTS; i++) {
        double s[3];
        memcpy(s, g_body_buf + (size_t)i * BODY_SLOT + BODY_POS, 24);
        double o[3] = {s[0] - p[0], s[1] - p[1], s[2] - p[2]}, d = sqrt(o[0] * o[0] + o[1] * o[1] + o[2] * o[2]);
        if (!(d < BODY_LOG_R)) continue;
        total++;
        int k;   // insert into the SHOW nearest, kept sorted
        if (n < SHOW) k = n++;
        else if (d < dist[SHOW - 1]) k = SHOW - 1;
        else continue;
        while (k > 0 && dist[k - 1] > d) idx[k] = idx[k - 1], dist[k] = dist[k - 1], memcpy(off[k], off[k - 1], 24), k--;
        idx[k] = i, dist[k] = d, memcpy(off[k], o, 24);
    }
    const Mirror *m = mirror_of(a);
    char line[720];
    int at = snprintf(line, sizeof line, "coop: bodylog %s %#llx at %.1f %.1f %.1f (%s, life %d): %d slot(s) within %.0f m", name,
                      (unsigned long long)a, p[0], p[1], p[2], !m ? "own" : m->ours ? "our copy" : "own, bound", life_get(a), total,
                      BODY_LOG_R);
    for (int k = 0; k < n && at < (int)sizeof line - 80; k++)
        at += snprintf(line + at, sizeof line - (size_t)at, "%s #%d %.2f m (%.2f %.2f %.2f)", k ? "," : ":", idx[k], dist[k], off[k][0],
                       off[k][1], off[k][2]);
    if (m && at < (int)sizeof line - 60) {
        at += snprintf(line + at, sizeof line - (size_t)at, "; held:");
        if (m->body.actor != a) at += snprintf(line + at, sizeof line - (size_t)at, " none (no slot found)");
        for (int k = 0; m->body.actor == a && k < m->body.n && at < (int)sizeof line - 20; k++)
            at += snprintf(line + at, sizeof line - (size_t)at, " #%d", m->body.slot[k]);
    }
    rt_log("%s", line);
    // its own parts: the slots within BODY_LOG_R the first time it was logged with full life, alone on its spot (a
    // construct is ~30 bodies); where they are now, as their centre and how many are still within BODY_LOG_R
    PartSet *ps = NULL;
    for (int k = 0; k < g_nparts && !ps; k++)
        if (g_parts[k].a == a) ps = &g_parts[k];
    if (!ps && g_nparts < PART_ENEMIES && total >= 3) {
        ps = &g_parts[g_nparts++];
        ps->a = a, ps->n = 0;
        for (int i = 0; i < BODY_SLOTS && ps->n < PART_MAX; i++) {
            double q[3];
            memcpy(q, g_body_buf + (size_t)i * BODY_SLOT + BODY_POS, 24);
            double o[3] = {q[0] - p[0], q[1] - p[1], q[2] - p[2]};
            if (o[0] * o[0] + o[1] * o[1] + o[2] * o[2] < BODY_LOG_R * BODY_LOG_R) ps->slot[ps->n++] = i;
        }
        rt_log("coop: bodylog %s %#llx: %d part slots remembered", name, (unsigned long long)a, ps->n);
    } else if (ps && ps->n) {
        double c[3] = {0}, q[3];
        int near = 0;
        for (int k = 0; k < ps->n; k++) {
            memcpy(q, g_body_buf + (size_t)ps->slot[k] * BODY_SLOT + BODY_POS, 24);
            c[0] += q[0], c[1] += q[1], c[2] += q[2];
            if ((q[0] - p[0]) * (q[0] - p[0]) + (q[1] - p[1]) * (q[1] - p[1]) + (q[2] - p[2]) * (q[2] - p[2]) < BODY_LOG_R * BODY_LOG_R) near++;
        }
        for (int k = 0; k < 3; k++) c[k] /= ps->n;
        rt_log("coop: bodylog %s %#llx parts: %d of %d within %.0f m; their centre %.1f %.1f %.1f, %.1f m from it (Link %.1f %.1f %.1f)",
               name, (unsigned long long)a, near, ps->n, BODY_LOG_R, c[0], c[1], c[2],
               sqrt((c[0] - p[0]) * (c[0] - p[0]) + (c[1] - p[1]) * (c[1] - p[1]) + (c[2] - p[2]) * (c[2] - p[2])), bl->me[0], bl->me[1], bl->me[2]);
    }
    return 0;
}
static void body_log_tick(double t) {
    static int init;
    static float r;
    static double period = 2, next;
    if (!init) {
        init = 1;
        const char *s = cfg_get("TOTK_COOP_BODY_LOG");
        if (s && *s) {
            r = (float)atof(s);
            const char *q = strchr(s, '@');
            if (q && atof(q + 1) > 0) period = atof(q + 1);
        }
    }
    if (r <= 0 || t < next) return;
    next = t + period;
    BodyLog bl = {.r2 = r * r};
    uint64_t arr = body_array(), pl = player_actor();
    if (!arr || !pl || !rd(pl + POS_AT, bl.me, 12) || !rd(arr, g_body_buf, sizeof g_body_buf)) return;
    plat_mutex_lock(&g_lock);
    each_actor(body_log_one, &bl);
    plat_mutex_unlock(&g_lock);
}
static int no_enemy_body(void) {
    static int v = -1;
    if (v < 0) v = cfg_get("TOTK_COOP_NO_ENEMY_BODY") && !strcmp(cfg_get("TOTK_COOP_NO_ENEMY_BODY"), "1");
    return v;
}

// ---- TASK-047 step 1 (research, no behaviour change): who would own each enemy, and how the game links enemies together (for
// "a camp as one unit"). TOTK_COOP_ENEMY_OWNER_LOG=<s>: every <s> world seconds, each enemy of this game's walk with its placement,
// the owner the objects' rule gives it (unheld_owner_at: nearest player, latched 60 m / 5 s, the same in every game) and every
// actor it is linked with in the game's link table ([[a+0x168]+0x2c8], {parent, child} 16-byte entries), both directions.
static void enemy_owner_log_tick(double t) {
    static double every = -2, next;
    if (every == -2) { const char *e = cfg_get("TOTK_COOP_ENEMY_OWNER_LOG"); every = e && *e ? atof(e) : -1; }
    if (every <= 0 || t < next || !g_nwalk) return;
    next = t + every;
    static uint64_t tab[LINK_CAP_MAX * 2];
    plat_mutex_lock(&g_lock);
    rt_log("coop: enemy owners at %.0f s: %d enemies in this world", t, g_nwalk);
    for (int i = 0; i < g_nwalk && i < 40; i++) {
        const WalkEnemy *w = &g_walk[i];
        int owner = w->phash ? unheld_owner_at(w->phash, w->pos, t, 0) : -2;
        char links[400] = "";
        size_t len = 0;
        uint64_t c1 = 0, T = 0;
        uint32_t cap = 0;
        if (rd(w->a + 0x168, &c1, 8) && c1 > 0x100000000ull && rd(c1 + 0x2c0, &cap, 4) && cap && cap <= LINK_CAP_MAX && rd(c1 + 0x2c8, &T, 8) && T &&
            rd(T, tab, (size_t)cap * 16))
            for (uint32_t j = 0; j < cap && len + 60 < sizeof links; j++) {
                uint64_t pa = tab[j * 2], ch = tab[j * 2 + 1], o = pa == w->a ? ch : ch == w->a ? pa : 0;
                char nm[48];
                if (!o || o < 0x100000000ull || o >= 0x800000000000ull || !actor_name(o, nm)) continue;
                len += (size_t)snprintf(links + len, sizeof links - len, " %s%s", pa == w->a ? ">" : "<", nm);
            }
        rt_log("coop:   %s %#llx placement %016llx at %.0f %.0f %.0f life %d: owner %d; links:%s", w->name, (unsigned long long)w->a,
               (unsigned long long)w->phash, w->pos[0], w->pos[1], w->pos[2], w->life, owner, links[0] ? links : " none");
    }
    plat_mutex_unlock(&g_lock);
}

static void enemy_walk_tick(Cpu *c, double t) {
    if (t - g_walk_at < WALK_S && g_walk_at >= 0) return;
    char out[1024];
    size_t n = 0;
    plat_mutex_lock(&g_lock);
    memcpy(g_walk_prev, g_walk, sizeof g_walk[0] * (size_t)g_nwalk), g_nwalk_prev = g_nwalk;
    g_nwalk = 0;
    each_actor(walk_one, NULL);
    g_walk_at = t;
    int keep = 0;   // the death reload's old enemies: forget each once it is no longer listed
    for (int i = 0; i < g_nreload_old; i++)
        if (walk_find(g_walk, g_nwalk, g_reload_old[i])) g_reload_old[keep++] = g_reload_old[i];
    g_nreload_old = keep;
    keep = 0;   // TASK-164 (d): maker-keyed enemies no longer here (gone, or its record reused)
    for (int i = 0; i < g_nekey; i++) {
        uint64_t rec = 0;
        if (walk_find(g_walk, g_nwalk, g_ekey[i].a) && rd(g_ekey[i].a + 0x370, &rec, 8) && rec == g_ekey[i].rec) g_ekey[keep++] = g_ekey[i];
    }
    g_nekey = keep;
    life_log_walk();   // TASK-024 switch
    if (g_role == 2) lone_tick(c, t);
    n = dead_tick(c, t, out, sizeof out);
    plat_mutex_unlock(&g_lock);
    if (n) relay_broadcast(out, n, -1);
}

// GameData bool the Sequence's BeforeGameOver sets through SeqOneShotSetFootprintIsDead (its run function
// main+0x1ff98c4 sets this hash): the footprint system's "the player is dead" (coop-tests 78).
#define FOOTPRINT_DEAD 0x0967c55cu

// ---- dying in co-op. g_died is set by the life hook on a game thread and taken by respawn_tick at a present.
// The last save point: PlayerStatus.SavePos follows Link as he moves (coop-tests 64), so it is the save point only at the
// moment the game saves; save_point_tick takes it when the save has loaded and after each save commit (fs_host.c).
static float g_save_pos[3];
static int g_save_known, g_save_life;   // g_save_life: Link's life then, in quarters (Josh: he comes back with it)
static int g_save_break;   // TASK-140: PlayerStatus.BreakLife then (gloom-broken quarters), what the game's own Game Over reloads
static int g_death_fallback;   // TASK-140: 1 after a failed respawn: Game Over requests go to the game's own until a save loads
static char g_save_banc[64];   // the map the save was made in (Sequence_CurrentBanc then: MainField, DungeonNNN...)

static void death_on_save_load(void);   // TASK-141, below

static void save_point_tick(void) {
    static uint32_t seen = UINT32_MAX;
    uint32_t n = fs_save_commit_count();
    if (n == seen) return;
    float p[3];
    int life = 0;
    const char *ls = seen == UINT32_MAX ? cfg_get("TOTK_LIFE_SET") : NULL;   // test switch: as if the save had that life
    if (ls && *ls && atoi(ls) > 0 && game_player_life_set(atoi(ls))) rt_log("coop: Link's life set to %d (TOTK_LIFE_SET)", atoi(ls));
    if (!game_vec3_get(game_flag_hash("PlayerStatus.SavePos"), p) || !isfinite(p[0]) || !isfinite(p[1]) || !isfinite(p[2]) ||
        (p[0] == 0 && p[2] == 0) || fabsf(p[0]) > 10000 || fabsf(p[2]) > 10000 || fabsf(p[1]) > 5000 ||
        !game_player_life(&life, NULL) || life <= 0)
        return;   // not readable yet: try again next present
    char banc[64] = "";
    game_str64_get(game_flag_hash("Sequence_CurrentBanc"), banc);
    int32_t brk = 0;   // TASK-140: the gloom the save holds (the game's Game Over reloads the save, gloom included)
    if (!game_int_get(game_flag_hash("PlayerStatus.BreakLife"), &brk) || brk < 0) brk = 0;
    memcpy(g_save_pos, p, sizeof p), g_save_known = 1, g_save_life = life, g_save_break = brk;
    if (banc[0]) memcpy(g_save_banc, banc, sizeof banc);
    rt_log("coop: save point %.1f %.1f %.1f in '%s', life %d, gloom %d (%s)", p[0], p[1], p[2], g_save_banc, life, brk,
           seen == UINT32_MAX ? "the loaded save" : "the game saved");
    seen = n;
    g_death_fallback = 0;   // TASK-140: a save loaded (the game's Retry) or made: co-op respawns again
    death_on_save_load();
}
static volatile int32_t g_died, g_respawning;
static uint64_t g_resp_ms;   // when the respawn began (plat_now_ms)
enum { FADE_OUT_MS = 600, HOLD_MS = 500, FADE_IN_MS = 600, RESPAWN_REACH_M = 250 };

static int death_rule_on(void) {
    static int on = -1;
    if (on < 0) {
        const char *k = cfg_get("TOTK_COOP_GAME_OVER");
        on = !(k && !strcmp(k, "1"));
    }
    return on;
}

// Which rule handles a death (TOTK_COOP_DEATH): the default (TASK-141, Saito 2026-12-02): the game's own Game Over runs
// as in solo (death animation, jingle, screen) and only its Retry is replaced (coop_retry: back at the last save point
// with the current GameData, no save load); life: a lethal hit leaves a quarter (no Game Over at all, tests 62-72).
// "gameover"/"warp" (the request skipped, TASK-140 and before) are gone; both now mean the default.
static int death_by_game_over(void) {   // 0 the life hook, 1 the Game Over hook in place, 2 (default) with the reload
    static int on = -1;
    if (on < 0) {
        const char *k = cfg_get("TOTK_COOP_DEATH");
        on = k && !strcmp(k, "life") ? 0 : k && !strcmp(k, "gameover") ? 1 : 2;   // warp: Josh, 2026-11-24
    }
    return on;
}

// ---- The co-op death (TASK-141; TASK-140 for the hearts and gloom). The game's own Game Over runs: its event
// DmF_SY_GameOver plays the death animation (Player.EventPlayerDie, static RE coop/re/fable-141-death/report.md), the
// jingle and the screen, with Link at life 0 as in solo. Only Retry is replaced (report3.md): the flow writes
// Sequence_EventResult "Retry" at main+0x2587aa8 (H1, coop_retry); in co-op "" is written instead and a map change to the
// save point is reserved, so the Sequence's EventToMain takes its "event ended with a reserved map change" branch
// (closes GameOver_00, ChangeBanc.module to Sequence_ReservedNextBanc/Position, IsReleaseGameOverPause) instead of
// Retry.module, which loads the save from disk (OnLoadGameSaveData, ClearPouch): nothing gained since the save is lost.
// That branch asks for GameOverPause a second time (the flow already did; the pause is reference counted and ChangeBanc
// releases once): H2 (main+0xeb5ac8, coop_retry_pause) drops that one request, which is also the moment the screen is
// closed and the loading fade is up: the save's hearts and gloom are written then (death_restore).
// States: idle -> dying (the Game Over request) -> retry (H1) -> reloading (H2) -> idle (done: the reserved map taken
// by the game, Link alive, GameOverPause released). "Return to Title" and the fallback keep the vanilla Retry.
enum { DEATH_IDLE, DEATH_DYING, DEATH_RETRY, DEATH_RELOADING };
enum { DEATH_GIVE_UP_MS = 25000 };   // a co-op Retry not done by then: logged, the next death takes the vanilla Retry
enum { RETRY_MIN_LIFE = 12 };        // the vanilla Retry never returns with fewer than 3 hearts (Saito: keep it in co-op)
static volatile int32_t g_death_state;   // DEATH_*
static uint64_t g_death_ms;               // when the state last changed (plat_now_ms)
static const uint32_t GAME_OVER_PAUSE = 0xb5b0a658u;   // the hash of PauseType 'GameOverPause'

// The hearts and gloom of the last save (what the vanilla Retry reloads), written to GameData (what the reload rebuilds
// Link from) and to Link's life word; at least 3 hearts, as the vanilla Retry. The life is capped to the usable hearts, so it can never be capped to 0 again.
// Returns the life written (0: nothing known to write).
static int death_restore(const char *why) {
    int32_t max = 0, brk = 0, cur = -1;
    game_int_get(game_flag_hash("PlayerStatus.MaxLife"), &max);
    game_int_get(game_flag_hash("PlayerStatus.BreakLife"), &brk);
    int to_brk = g_save_known ? g_save_break : 0;
    if (max > 0 && to_brk >= max) to_brk = 0;   // a save can't leave no heart usable; never restore to that
    int usable = max > 0 ? max - to_brk : 0;
    int to = g_save_known && g_save_life > 0 ? g_save_life : usable;
    if (to < RETRY_MIN_LIFE) to = RETRY_MIN_LIFE;   // as the vanilla Retry: at least 3 hearts
    if (usable > 0 && to > usable) to = usable;
    if (to <= 0) to = 4;   // MaxLife unreadable and no save known: one heart
    int wb = brk != to_brk && game_int_set(game_flag_hash("PlayerStatus.BreakLife"), to_brk);
    game_int_get(game_flag_hash("PlayerStatus.Life"), &cur);
    int wl = cur != to && game_int_set(game_flag_hash("PlayerStatus.Life"), to);
    int word = -1;
    game_player_life_loose(&word);
    int ww = word != to && game_player_life_force(to);
    if (why && (wb || wl || ww))
        rt_log("coop: death (%s): life %d -> %d (GameData %d, word %d), gloom %d -> %d", why, word, to, cur, word, brk, to_brk);
    return to;
}

// GameOverPause's reference count: the pause manager [main+0x3add388] holds a count of types (+0) and a sorted array (+8)
// of 0x20-byte entries, hash at +8 and the count at +0x1c (report3.md: request main+0x9a8a7c +1, release main+0x10a9184
// -1). -1 = not readable.
static int game_over_pause_count(void) {
    uint64_t mgr = 0, arr = 0;
    int32_t n = 0, cnt = -1;
    if (!rd(0x7003add388ull, &mgr, 8) || !mgr || !rd(mgr, &n, 4) || !rd(mgr + 8, &arr, 8) || !arr || n <= 0 || n > 512)
        return -1;
    for (int i = 0; i < n; i++) {
        uint32_t h = 0;
        if (rd(arr + 0x20ull * i + 8, &h, 4) && h == GAME_OVER_PAUSE) return rd(arr + 0x20ull * i + 0x1c, &cnt, 4) ? cnt : -1;
    }
    return -1;
}

static void death_state(int to, const char *why) {
    int from = __atomic_exchange_n(&g_death_state, to, __ATOMIC_ACQ_REL);
    if (from != to) {
        static const char *nm[] = {"idle", "dying", "retry", "reloading"};
        rt_log("coop: death state %s -> %s (%s, %.1f s)", nm[from & 3], nm[to & 3], why, (plat_now_ms() - g_death_ms) / 1000.0);
        g_death_ms = plat_now_ms();
    }
}

// coop_hooks.c host_event_result (H1, main+0x2587aa8, the only writer of Sequence_EventResult in the flow, game thread):
// the Game Over screen's button. Returns 1 = write "" instead of "Retry": the map change to the save point is reserved
// here (the way the game's ReserveBancChange does: Sequence_ReservedNextBanc/Position, LoadingFade) and the Sequence's
// EventToMain runs it with the current GameData. Without Sequence_ControlInEvent / IsEventBancChangePause: that branch
// reads only the reserved map and position. Sequence_ReservedNextBanc is never left empty (the empty case ends the
// event in place with the pause still on). "Title" and every case without a co-op Retry: 0, vanilla.
int coop_retry(const char *result) {
    if (__atomic_load_n(&g_death_state, __ATOMIC_ACQUIRE) != DEATH_DYING) return 0;
    if (!strcmp(result, "Title")) { death_state(DEATH_IDLE, "Return to Title: vanilla"); return 0; }
    if (strcmp(result, "Retry")) return 0;
    if (!g_role || !death_rule_on() || g_death_fallback || !g_save_known) {
        death_state(DEATH_IDLE, g_death_fallback ? "Retry after a failed co-op Retry: vanilla (save load)" :
                                !g_save_known ? "Retry with no save point known: vanilla" : "Retry: vanilla");
        return 0;
    }
    float sp[3];
    char banc[64] = "";
    memcpy(sp, g_save_pos, sizeof sp);
    // the save's own map (a shrine save while Link is outside: back into the shrine), else the current one
    if (g_save_banc[0]) memcpy(banc, g_save_banc, sizeof banc);
    else game_str64_get(game_flag_hash("Sequence_CurrentBanc"), banc);
    if (!banc[0]) { death_state(DEATH_IDLE, "Retry: no map known, vanilla"); return 0; }
    int m = game_str64_set(game_flag_hash("Sequence_ReservedNextBanc"), banc);
    int a = game_vec3_set(game_flag_hash("Sequence_ReservedNextPosition"), sp);
    int f = game_enum_set(game_flag_hash("Sequence_BancChangeFadePattern"), game_flag_hash("LoadingFade"));
    int r = game_enum_set(game_flag_hash("Sequence_LatestRetryType"), game_flag_hash("Normal"));   // as Retry.module sets
    if (!m || !a) {
        death_state(DEATH_IDLE, "Retry: the map change could not be reserved, vanilla");
        return 0;
    }
    rt_log("coop: co-op Retry: map change reserved to the save point %.1f %.1f %.1f in '%s' (fade %d, retry type %d), "
           "GameOverPause %d", sp[0], sp[1], sp[2], banc, f, r, game_over_pause_count());
    __atomic_store_n(&g_reload_flag, 1, __ATOMIC_RELEASE);   // TASK-030: the enemy copies let go before the reload
    __atomic_store_n(&g_obj_reload_flag, 1, __ATOMIC_RELEASE);   // TASK-032: and the object copies (host and guest)
    death_state(DEATH_RETRY, "Retry pressed");
    return 1;
}

// coop_hooks.c host_seq_pause (H2, main+0xeb5ac8 in SeqOneShotRequestPause, game thread): the Sequence asks for a pause
// type. 1 = drop this GameOverPause request (the co-op Retry's EventToMain branch asks again for the pause the flow
// already holds; ChangeBanc releases one). Also the moment the screen is closed and the loading fade is up: the save's
// hearts and gloom are written now (the Game Over itself ran at life 0, as in solo).
int coop_retry_pause(void) {
    if (__atomic_load_n(&g_death_state, __ATOMIC_ACQUIRE) != DEATH_RETRY) return 0;
    int before = game_over_pause_count();
    death_restore("co-op Retry");
    death_state(DEATH_RELOADING, "second GameOverPause request dropped");
    rt_log("coop: co-op Retry: GameOverPause count %d, the map change starts", before);
    return 1;
}

// coop_hooks.c host_death_gear_drop (TASK-167, main+0x22e146c / 0x22e14cc / 0x22e152c, game thread): EventPlayerDie's drop
// step 0x22e13c0 (called once from its update at 0x22e1074) asks the EquipmentUser to drop the worn weapon (slot 0),
// shield (4) and bow (3) through 0x1b738e4 (the non-pouch drop request; the piece then lets go in 0x1b694d4 and leaves the
// pouch). Solo never notices: its Retry loads the save. The co-op Retry keeps the current GameData (no save load), so the
// three pieces were lost on every co-op death (Saito 2026-12-04: Weapon_Sword_112 and Weapon_Shield_101 gone, the game
// equipped the next sword after the Retry). 1 = skip this request: Link keeps his gear in his hands and in the pouch
// through the death, as a save load would have given it back (durability, fuse and bonus untouched, no loose copy left
// to pick up twice). Only while this death is the co-op one (dying: set by the Game Over request, before the event's
// EventPlayerDie runs); a vanilla Retry after it (the fallback) reloads the save anyway, so skipping there changes nothing.
int coop_death_keeps_gear(int slot) {
    if (!g_role || __atomic_load_n(&g_death_state, __ATOMIC_ACQUIRE) != DEATH_DYING) return 0;
    rt_log("coop: death: Link keeps his %s (the death's drop skipped: the co-op Retry loads no save)",
           slot == 0 ? "weapon" : slot == 4 ? "shield" : slot == 3 ? "bow" : "gear");
    return 1;
}

// The game's reason for Link's death ([[main+0x3a82e70]+0x764], read by QueryGetPlayerSubDeathReason main+0x265f3fc;
// names at main+0x366f9b8+0x1a8: LifeDepleted_Normal, ..._Drown, ..._Lava, ...; Saito, saito-death.md (2)); -1 unreadable.
static int64_t coop_death_reason(void) {
    uint64_t p = 0;
    uint32_t r = 0;
    return rd(0x7003a82e70ull, &p, 8) && p && rd(p + 0x764, &r, 4) ? (int64_t)r : -1;
}

static uint64_t g_dead_obj;   // research (J-012): the object of the last Game Over request (its +0x1458 flags)

static volatile int32_t g_deaths;   // Game Over requests and lethal hits seen (TASK-034: kill_self_tick's check)
int coop_death_active(void) { return __atomic_load_n(&g_death_state, __ATOMIC_ACQUIRE) != DEATH_IDLE; }   // coop_player.c

// A save loaded (the vanilla Retry, or Continue after Return to Title) while dying: that death is over.
static void death_on_save_load(void) {
    if (__atomic_load_n(&g_death_state, __ATOMIC_ACQUIRE) == DEATH_DYING) death_state(DEATH_IDLE, "a save loaded");
}

// coop_hooks.c host_game_over (main+0x4c7b18, Link's update asks for the Game Over: life 0, no event running). The
// request always goes on (TASK-141: the game's own death); in co-op the death is noted (state dying), so that the
// screen's Retry becomes the co-op one (coop_retry) and the others keep seeing his figure (coop_player.c).
void coop_game_over(uint64_t player) {
    __atomic_add_fetch(&g_deaths, 1, __ATOMIC_ACQ_REL);   // any death of this Link, whichever rule handles it
    if (!g_role || !death_rule_on() || !death_by_game_over()) return;
    if (__atomic_load_n(&g_death_state, __ATOMIC_ACQUIRE) != DEATH_IDLE) return;   // asked again: the same death
    g_dead_obj = player;
    death_state(DEATH_DYING, "Game Over request");
    rt_log("coop: Link died: the game's Game Over (death reason %lld)%s", (long long)coop_death_reason(),
           g_death_fallback ? "; the last co-op Retry failed: this one is vanilla (save load)" : "");
}

// From respawn_tick (a present, also behind the loading screen). dying: nothing to do (he may stay on the screen as long
// as he likes); a short log of his animation for the first seconds (coop-tests 260). retry / reloading: the save's
// hearts held while reloading (the dying Link mirrors his 0 into PlayerStatus.Life until the reload drops him; the new
// Link is built from GameData). Done = the game took the reserved map (Sequence_ReservedNextBanc empty again), Link alive
// and GameOverPause released: all game state. Not done in DEATH_GIVE_UP_MS from the Retry: logged, the next death uses
// the vanilla Retry (g_death_fallback, cleared at the next save load or save).
static void death_hold_tick(void) {
    static uint64_t anim_next;
    int st = __atomic_load_n(&g_death_state, __ATOMIC_ACQUIRE);
    if (st == DEATH_IDLE) { anim_next = 0; return; }
    uint64_t e = plat_now_ms() - g_death_ms;
    if (st == DEATH_DYING) {
        if (e < 8000 && e >= anim_next) {
            char lay[8][64];
            int nl = game_player_anim_layers(lay, 8), w = -1;
            game_player_life_loose(&w);
            rt_log("coop: dying %.1f s: anim %s | %s | %s, life %d, GameOverPause %d", e / 1000.0, nl > 0 ? lay[0] : "-",
                   nl > 1 ? lay[1] : "-", nl > 2 ? lay[2] : "-", w, game_over_pause_count());
            anim_next = e + 500;
        }
        return;
    }
    char banc[64] = "?";
    int word = 0, alive = game_player_life_loose(&word) && word > 0;
    int taken = game_str64_get(game_flag_hash("Sequence_ReservedNextBanc"), banc) && !banc[0];
    int pause = game_over_pause_count();
    if (st == DEATH_RELOADING && taken && alive && pause <= 0) {
        rt_log("coop: co-op Retry done in %.1f s: Link alive (life %d), GameOverPause %d", e / 1000.0, word, pause);
        death_state(DEATH_IDLE, "respawned");
        return;
    }
    if (e < DEATH_GIVE_UP_MS) {
        if (st == DEATH_RELOADING) death_restore(NULL);
        return;
    }
    rt_log("coop: co-op Retry not done after %.0f s (state %d, life %d, reserved map '%s', GameOverPause %d): the next death "
           "takes the vanilla Retry", e / 1000.0, st, word, banc, pause);
    g_death_fallback = 1;
    death_state(DEATH_IDLE, "gave up");
}

// coop_hooks.c host_life: the life after a hit (old - damage), on the game thread that applies it. In a session, when the
// word is Link's own life and the hit would leave 0 or less, one quarter: his death is decided the moment the life
// reaches 0 (coop-tests 62), so it must never get there; respawn_tick does the rest.
int32_t coop_life_step(uint64_t word, int32_t old, int32_t damage) {
    int32_t v = old - damage;
    if (v <= 0 && old > 0 && g_role && word == game_player_life_addr()) {   // research (drowning): the reason at a lethal hit
        static int logged;
        uint64_t mgr = 0, ev = 0;   // the running event ([[main+0x395dff8]]+0x58, Link's own "no event" check)
        rd(0x700395dff8ull, &mgr, 8);
        if (mgr) rd(mgr, &mgr, 8);
        if (mgr) rd(mgr + 0x58, &ev, 8);
        char lay[8][64];
        int nl = game_player_anim_layers(lay, 8);
        if (logged++ < 20) rt_log("coop: lethal hit (life %d, hit %d), death reason %lld, event %#llx, anim %s | %s | %s", old,
                                  damage, (long long)coop_death_reason(), (unsigned long long)ev, nl > 0 ? lay[0] : "-",
                                  nl > 1 ? lay[1] : "-", nl > 2 ? lay[2] : "-");
    }
    // (the water/lava quarter-heart rescue is gone, TASK-141: drowning and lava end in the game's Game Over, as in solo)
    if (v <= 0 && old > 0 && g_role && word == game_player_life_addr()) __atomic_add_fetch(&g_deaths, 1, __ATOMIC_ACQ_REL);
    if (v > 0 || old <= 0 || !g_role || !death_rule_on() || death_by_game_over() || word != game_player_life_addr()) return v;
    if (!__atomic_exchange_n(&g_died, 1, __ATOMIC_ACQ_REL)) rt_log("coop: Link would have died (life %d, hit %d): respawn", old, damage);
    return 1;
}

// The black over the picture while Link is put back (ui/menu.cpp draws it), 0 none to 1 black.
float coop_fade(void) {
    if (!__atomic_load_n(&g_respawning, __ATOMIC_ACQUIRE)) return 0;
    uint64_t e = plat_now_ms() - g_resp_ms;
    if (e < FADE_OUT_MS) return (float)e / FADE_OUT_MS;
    if (e < FADE_OUT_MS + HOLD_MS) return 1;
    if (e < FADE_OUT_MS + HOLD_MS + FADE_IN_MS) return 1 - (float)(e - FADE_OUT_MS - HOLD_MS) / FADE_IN_MS;
    return 0;
}

// At a present: a death flagged by the hook starts the fade; at full black Link gets his last save's hearts (and place, see
// respawn_place), then the picture fades in. Hits during the fade land on one quarter and change nothing.
// Research (J-012): after a Game Over hook respawn, every 2 s for 40 s: the running event ([[main+0x395dff8]+0x58]),
// the dead flags and Link's state word ([[actor+0x228]+0x1c8]+0x20).
static void death_watch_tick(void) {
    static uint64_t from, next;
    static uint64_t seen;
    if (!g_dead_obj) return;
    if (seen != g_dead_obj) seen = g_dead_obj, from = plat_now_ms(), next = 0;
    uint64_t now = plat_now_ms();
    if (now - from > 40000 || now < next) return;
    next = now + 2000;
    uint64_t mgr = 0, ev = 0, actor = 0, comps = 0, st = 0;
    uint16_t f = 0;
    uint32_t w = 0;
    char name[40] = "";
    rd(0x700395dff8ull, &mgr, 8);
    if (mgr) rd(mgr, &mgr, 8);
    if (mgr) rd(mgr + 0x58, &ev, 8);
    if (ev) {
        uint64_t np = 0;
        for (int o = 0; o < 0x40 && !name[0]; o += 8)   // a pointer to a printable name near the start
            if (rd(ev + o, &np, 8) && np) {
                char t[40] = "";
                if (rd(np, t, 39) && t[0] >= 'A' && t[0] <= 'z') { memcpy(name, t, 39); name[39] = 0; }
            }
    }
    rd(g_dead_obj + 0x1458, &f, 2);
    if (rd(g_dead_obj + 0x18, &actor, 8) && actor && rd(actor + 0x228, &comps, 8) && comps && rd(comps + 0x1c8, &st, 8) && st)
        rd(st + 0x20, &w, 4);
    rt_log("coop: after death %.0f s: event %#llx '%s', flags %04x, state %08x", (now - from) / 1000.0,
           (unsigned long long)ev, name, f, w);
}

static void respawn_tick(void) {
    static int placed;
    death_watch_tick();
    death_hold_tick();   // TASK-140
    if (!__atomic_load_n(&g_respawning, __ATOMIC_ACQUIRE)) {
        if (!__atomic_load_n(&g_died, __ATOMIC_ACQUIRE)) return;
        g_resp_ms = plat_now_ms(), placed = 0;
        __atomic_store_n(&g_respawning, 1, __ATOMIC_RELEASE);
    }
    uint64_t e = plat_now_ms() - g_resp_ms;
    if (!placed && e >= FADE_OUT_MS) {
        // his life at the last save (Josh, 2026-11-24), wherever he comes back; full when no save is known yet
        int life = 0;
        game_player_life_loose(&life);
        int to = death_restore(NULL);   // TASK-140: the save's gloom too, life capped to the usable hearts
        int ok = to > 0;
        placed = 1;
        // the last save point (Josh: respawn there), kept by save_point_tick. None known falls back to where he fell. Not
        // handled yet: a save point in another map (a shrine, a cave), which a move can't reach; that should also stay.
        // A move reaches only the area the game has loaded around Link: 250 m landed, 500 m fell through and voided out
        // (coop-tests 67, as test 19 across the map), so a farther save point also leaves him where he fell.
        float sp[3], here[3] = {0, 0, 0}, dist = -1;
        uint64_t pl = player_actor();
        if (pl && rd(pl + POS_AT, here, 12) && g_save_known)
            dist = sqrtf((g_save_pos[0] - here[0]) * (g_save_pos[0] - here[0]) + (g_save_pos[2] - here[2]) * (g_save_pos[2] - here[2]));
        char cur[64] = "";   // a save made in another map (a shrine) can't be reached by a move either
        int same_map = !g_save_banc[0] || !game_str64_get(game_flag_hash("Sequence_CurrentBanc"), cur) || !strcmp(cur, g_save_banc);
        int at_save = dist >= 0 && dist <= RESPAWN_REACH_M && same_map;
        if (at_save) memcpy(sp, g_save_pos, sizeof sp);
        else if (dist > RESPAWN_REACH_M) rt_log("coop: the save point is %.0f m away, beyond the loaded area", dist);
        if (at_save) {
            memcpy(g_test_tp.pos, sp, sizeof sp);
            g_test_tp.at = now_s();
            g_test_tp.hold = 1;
            g_test_tp.set = 1;
        }
        const float *at = at_save ? sp : here;
        if (game_flag_get(FOOTPRINT_DEAD) == 1) game_flag_set(FOOTPRINT_DEAD, 0);   // the footprint's "dead" off again
        rt_log("coop: Link respawned %s %.1f %.1f %.1f, life %d -> %d (%s)", at_save ? "at the save point" : "where he fell",
               at[0], at[1], at[2], life, to, ok ? "set" : "not set");
    }
    if (e >= FADE_OUT_MS + HOLD_MS + FADE_IN_MS) {
        __atomic_store_n(&g_died, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&g_respawning, 0, __ATOMIC_RELEASE);
    }
}

// ---- TASK-022 investigation switches (logging and test only; not for play)
// TOTK_COOP_ENEMY_LOG=<metres>[@<period s>]: every period (default 5 s) list every Enemy_ actor within <metres> of this
// game's Link: name, address, place, life and, on a guest, whether it is a copy this game spawned of a host enemy
// ("our copy"), this world's own enemy bound to a host enemy ("own, bound") or this world's own only ("own"). Both roles,
// so a test can count the enemies in each game at the same moment.
// TOTK_COOP_KILL=<metres>@<world s>[,<world s>...]: at each time, life 0 (engine-hooks.md "Enemy life": writing 0 kills)
// into every enemy of this world's own (no mirror's copy) within <metres> of this Link: stands in for the guest winning
// part of its fight before the host comes near (TASK-022). Up to 4 times.
typedef struct { float me[3], r2; int kill, n, own, bound, copies; } EnemyLog;
static int enemy_log_one(uint64_t a, const char *name, void *ctx) {
    EnemyLog *el = ctx;
    float p[3];
    if (strncmp(name, "Enemy_", 6) || !rd(a + POS_AT, p, 12)) return 0;
    float dx = p[0] - el->me[0], dy = p[1] - el->me[1], dz = p[2] - el->me[2], d2 = dx * dx + dy * dy + dz * dz;
    if (d2 >= el->r2) return 0;
    const Mirror *m = NULL;
    for (int j = 0; j < g_nmirror && !m; j++)
        if (g_mirror[j].local == a) m = &g_mirror[j];
    int life = life_get(a);
    if (el->kill) {
        uint64_t la = life_addr(a);
        if (m || life <= 0 || !la) return 0;
        int32_t zero = 0;
        wr(la, &zero, 4);
        rt_log("coop: test kill %s %#llx at %.1f %.1f %.1f (life %d -> 0)", name, (unsigned long long)a, p[0], p[1], p[2], life);
        el->n++;
        return 0;
    }
    el->n++;
    char tag[96];
    if (!m) snprintf(tag, sizeof tag, "own"), el->own++;
    else {
        snprintf(tag, sizeof tag, "%s of host %#llx (host life %d)", m->ours ? "our copy" : "own, bound", (unsigned long long)m->host_id,
                 m->host_life);
        if (m->ours) el->copies++;
        else el->bound++;
    }
    rt_log("coop: enemylog  %s %#llx at %.1f %.1f %.1f, %.0f m, life %d, placed %016llx: %s", name, (unsigned long long)a, p[0],
           p[1], p[2], sqrtf(d2), life, (unsigned long long)placement_hash(a), tag);
    return 0;
}
static void enemy_test_tick(double t) {
    static int init, nkill;
    static float log_r, kill_r;
    static double period = 5, next, kill_at[4];
    if (!init) {
        init = 1;
        const char *s = cfg_get("TOTK_COOP_ENEMY_LOG");
        if (s && *s) {
            log_r = (float)atof(s);
            const char *at = strchr(s, '@');
            if (at && atof(at + 1) > 0) period = atof(at + 1);
        }
        s = cfg_get("TOTK_COOP_KILL");
        if (s && *s && strchr(s, '@')) {
            kill_r = (float)atof(s);
            for (const char *q = strchr(s, '@') + 1; q && *q && nkill < 4; q = strchr(q, ','), q = q ? q + 1 : NULL)
                kill_at[nkill++] = atof(q);
        }
    }
    if (log_r <= 0 && !nkill) return;
    uint64_t pl = player_actor();
    EnemyLog el = {.r2 = 0};
    if (!pl || !rd(pl + POS_AT, el.me, 12)) return;
    plat_mutex_lock(&g_lock);
    for (int i = 0; i < nkill; i++)
        if (kill_at[i] > 0 && t >= kill_at[i]) {
            kill_at[i] = 0;
            el.kill = 1, el.n = 0, el.r2 = kill_r * kill_r;
            each_actor(enemy_log_one, &el);
            rt_log("coop: test kill at %.0f s: %d enemies of this world's own within %.0f m of Link", t, el.n, kill_r);
        }
    if (log_r > 0 && t >= next) {
        next = t + period;
        el.kill = 0, el.n = el.own = el.bound = el.copies = 0, el.r2 = log_r * log_r;
        rt_log("coop: enemylog t %.0f: Link at %.1f %.1f %.1f", t, el.me[0], el.me[1], el.me[2]);
        each_actor(enemy_log_one, &el);
        rt_log("coop: enemylog t %.0f: %d enemies within %.0f m (own %d, own bound to a host enemy %d, our copies %d)", t, el.n,
               log_r, el.own, el.bound, el.copies);
    }
    plat_mutex_unlock(&g_lock);
}

// TOTK_COOP_KILL_SELF=@<world s>[,<world s>...] (TASK-034, test only): at each time this game's Link takes a strike through
// the game's own damage step (hit_hook.c: a record in his hit list, so the reaction, the hearts and the death sequence that
// follows are the game's, and the co-op death handling, TOTK_COOP_DEATH, runs as for any death; TOTK_LIFE_SET only writes the
// life). The strike's power is KILL_SELF_TIMES his maximum in quarters (armour lowers the damage). The game's one-hit
// protection leaves a quarter heart when a lethal hit lands at full health: while he still lives KILL_SELF_AGAIN_S later,
// another strike, at most KILL_SELF_TRIES in all. Up to KILL_SELF_MAX times. Off unless set.
enum { KILL_SELF_MAX = 8, KILL_SELF_TRIES = 3, KILL_SELF_TIMES = 4 };
#define KILL_SELF_AGAIN_S 1.5
#define KILL_SELF_FROM_M 1.5   // the strike comes from this far in front of him (as hit_hook.c's TOTK_HIT_TEST)
static void kill_self_tick(double t) {
    static int init, n, tries, deaths_at;
    static double at[KILL_SELF_MAX], again = -1;
    if (!init) {
        init = 1;
        const char *s = cfg_get("TOTK_COOP_KILL_SELF");
        for (const char *q = s && *s == '@' ? s + 1 : NULL; q && *q && n < KILL_SELF_MAX; q = strchr(q, ','), q = q ? q + 1 : NULL) {
            if (*q == '@') q++;   // "@50,@95" as well as "@50,95"
            if (atof(q) > 0) at[n++] = atof(q);
        }
        if (s && *s && !n) rt_log("coop: TOTK_COOP_KILL_SELF='%s' not understood (=@<world s>[,<world s>...])", s);
    }
    if (!n) return;
    int due = again >= 0 && t >= again;
    for (int i = 0; i < n && !due; i++)
        if (at[i] > 0 && t >= at[i]) at[i] = 0, due = 1, tries = 0;
    if (!due) return;
    int deaths = __atomic_load_n(&g_deaths, __ATOMIC_ACQUIRE);
    if (tries && deaths != deaths_at) {   // the game took it as a death (its Game Over request or a lethal hit): done; the
        rt_log("coop: kill self: Link died (%d strike%s)", tries, tries > 1 ? "s" : "");   // life itself is put back at once
        again = -1;
        return;
    }
    int life = 0, max = 0;
    float me[3], yaw;
    if (!game_player_life(&life, &max) || !game_player_pose(me, &yaw)) {
        rt_log("coop: kill self at %.1f s: Link not readable (no world?)", t);
        again = -1;
        return;
    }
    if (tries >= KILL_SELF_TRIES) {
        rt_log("coop: kill self: Link still lives after %d strikes (life %d of %d quarters)", tries, life, max);
        again = -1;
        return;
    }
    float from[3] = {me[0] + (float)KILL_SELF_FROM_M * sinf(yaw), me[1], me[2] + (float)KILL_SELF_FROM_M * cosf(yaw)};
    int q = KILL_SELF_TIMES * (max > life ? max : life);
    if (!tries) deaths_at = deaths;
    int ok = hit_hook_strike(from, q);
    tries++;
    rt_log("coop: kill self at %.1f s: strike %d of %d quarters (life %d of %d): %s", t, tries, q, life, max,
           ok ? "sent to the game's damage step" : "the hit hook is off");
    again = ok ? t + KILL_SELF_AGAIN_S : -1;
}

static void ai_follow(Cpu *c, Mirror *m);   // below (TASK-046)
static void flux_follow_tick(double t);   // below (PROP-005)
// The other players' hits on enemies this game owns ("H", queued by the network threads in g_hits; TASK-047: on every game, a
// guest too, for the enemies its player reached first).
static void hits_apply(void) {
    plat_mutex_lock(&g_lock);
    for (int i = 0; i < g_nhits; i++) {
        // the id is an address the host sent: use it only if it is still a live enemy in the actor list
        Hit h = g_hits[i];
        uint64_t a = each_actor(is_actor, &h.id);
        char nm[48];
        uint64_t la = a && actor_name(a, nm) && !strncmp(nm, "Enemy_", 6) ? life_addr(a) : 0;
        int32_t v;
        if (!la || !rd(la, &v, 4)) {
            rt_log("coop: another player's hit on %#llx for %d: not a live enemy here", (unsigned long long)h.id, h.damage);
            continue;
        }
        int32_t nv = v > h.damage ? v - h.damage : 0;
        wr(la, &nv, 4);
        rt_log("coop: another player's hit on %s %#llx for %d: life %d -> %d", nm, (unsigned long long)a, h.damage, v, nv);
    }
    g_nhits = 0;
    plat_mutex_unlock(&g_lock);
}
static void mirrors_tick(Cpu *c, double t);   // below (TASK-047)

// ---- TASK-057: shared dropped items (item-sharing.md section 3; TASK-056's calls, coop-tests 193). Josh's decision (DECISIONS
// 2026-11-25 20:10): an item one player drops is in every world, and whoever picks it up takes it from the dropper, never twice.
// One owner per item (PROP-005 rule 1): its author, the game whose Link let it go (a throw or a drop: the game's own let-go call,
// coop_item_released) is offered to the others from that moment ("i o", the pose sent while it changes), who show a display
// copy (spawned, placed with the engine's set-transform, kept at the author's pose: it flies, rolls and rests as the author's). The game's own pick-up of a display copy
// is refused at its four call sites (coop_hooks.c host_item_pickup) and sent as a claim instead ("i c"); the author grants the
// first claim only ("i g"; a later one "i t"), the picker runs the game's own pick-up on its copy (its pouch +1) and confirms
// ("i k"); the author then deletes its original, which goes from every world ("i x"). Nobody's pouch is written by us: the item
// enters a pouch only through the game's own pick-up, and only once by the one grant. Excluded by the game's own data: things with
// a placement (shared otherwise), drop-spawner things (comp+0x40 bit 0x01: enemy loot, ore, tree drops: per player, test 14),
// an enemy's/NPC's things (the link walk), key items and abilities (PouchCategory 8 KeyItem, 11 SpecialPower). Lines (lowercase:
// every capital letter is taken):
//   i o <author> <id> <name> x y z r0..r8   offer / refresh (every ITEM_OFFER_S while it rests)
//   i x <author> <id>                        gone (picked up, deleted, despawned)
//   i c <author> <id> <claimer>              claim;  i g ... grant;  i t ... taken by another;  i k ... took (the picker confirms)
// <id> = the author's actor address. TOTK_COOP_ITEMS=0 = off (each world keeps its own drops, as before).
#define ITEMS_MAX 64
#define ITEM_OFFER_S 1.0
#define ITEM_GRANT_S 5.0       // a grant with no "took" by then is dropped (the picker crashed or left)
#define ITEM_NEAR_M 60.0f
#define ITEM_FRESH_S 4.0       // a copy whose offer is older is deleted (the author went away)
#define ITEM_COMP_AT 0x3d8     // [actor+0x228]+0x3d8: the PouchContent (item) component
// TASK-131 (coop/re/fuse/report.md, Fable static read checked by Saito's Claude 2026-12-02): a thing's attachment component
// att = [actor+0x228]+0x120 (the fuse request handler 0x1b28310 reads it there); u32 [att+0x420] is its fuse state (0 free, 2 requested,
// 3 started, 4 attached, 5 dying); 4 = fused to a weapon/shield (QueryIsAttachedAttachmentActor 0x26730c4 reads exactly that), the
// weapon's link at att+0x2f0. A fuse keeps the SAME actor (still an item, still placed): co-op must treat it as gone from the world.
#define ATT_COMP_AT 0x120
#define ATT_STATE_AT 0x420
#define ATT_ATTACHED 4
#define ATT_OWNER_LINK 0x2f0
// The burst (Saito, 2026-11-27, after seeing the look-only build: "we need to actually trigger them at the same place on both sides,
// even if it damages the guest, that would be more realistic"): when the owner's thrown item dies at landing (the game's own
// death, cause 0x10: Liftable IsDeathAtLanding, 0xe41ba8 -> 0x1ba3dcc), our display copy is put at that spot and given the same
// death request, 0x1b4b738(life, 0x10, 0, 0); its own AI then bursts it the vanilla way (explosion, fire/ice/shock/water field,
// light flash, confusion, smoke), with its gameplay in this world. Before that, nothing in this world kills a display copy:
// bit 7 of the u16 at life+0x2c refuses every death request (0x1b4c308; Fable static read, coop/re/fable-burst/), lifted for
// the burst and for our own granted pick-up (which deletes it through cause 7).
#define DEATH_REQUEST 0x7001b4b738ull
#define LIFE_COMP_AT 0x1c8
#define LIFE_NO_DEATH_AT 0x2c    // u16, bit 7: every death request refused
#define GUEST_PICKUP_CHECKED 0x7001bd9f24ull   // the button route: the game's checks, then the pick-up (TASK-056)
#define GUEST_PICKUP 0x7001bd80b8ull           // the choke point (TASK-056)
typedef struct {
    uint64_t a;          // the actor in this world
    char name[40];
    float pos[3], rot[9];
    double offered, gone_at, grant_at;
    int shared, claimed_by, gone_sent, burst_sent;
    int thrown;          // PROP-010: a weapon Link threw (gone once its equipment state is drawn/sheathed again: caught, picked up)
    uint64_t parent;     // PROP-010: a part fused to a thrown weapon: gone with it
    double released;     // when it was let go (debug: its poses sent in the first seconds are logged)
    float scale;         // PROP-010: its drawn scale (a fused part is shrunk), sent with "i w"
    char attach[48];     // PROP-010: a thrown weapon's fused material (sent as " @<name>": the copy is spawned fused, one actor)
    int projectile;      // PROP-010: 1 shot by a part fused to Link's weapon (a rod's gem): its death of any kind is its burst;
                         // TASK-134: 2 an arrow Link shot from his bow (its fused material is shared beside it, parent = the arrow)
    int why;             // PROP-010: how its flight ended (coop_shot_why: 1 timer, 2 range, 3 background hit, 4 attack hit)
} OwnItem;
typedef struct {
    int author;          // player id
    uint64_t id;         // the author's actor
    char name[40];
    float pos[3], rot[9];
    double seen, spawned_at, claim_at;
    float spawn_pos[3];  // where our copy was asked for: it appears there, wherever the author's item has flown since
    uint64_t local;      // our display copy
    int state;           // 0 shown, 1 claim sent, 2 granted (pick up now), 3 done (delete)
    int route;           // which pick-up refused: 0 the checked button route, 1 the choke point, 2 a fuse (TASK-131)
    uint8_t fuse_link[0x18];   // TASK-131: route 2, the fuser's link from the refused request (redone with it on the grant)
    int gone;
    double burst_at;     // the owner's item burst: our copy bursts there too (the same death request), then forgotten
    int burst_reason;
    int drive;           // PROP-010: a thrown weapon / its fused part ("i w"): driven on its rigid body as the game's throw does
    float prev_pos[3];   // its pose before the last line, and when the last line came (the velocity between them)
    double prev_at, last_at;
    float vel[3];        // its velocity from the owner's poses (kept while lines come in a bunch)
    uint64_t wslot;      // PROP-010: the create watcher of our spawn for it (bound by identity, not by name and place)
    ActorRef ref;        // our display copy as the engine identifies it (actor_ref_valid)
    int bind_new;        // just taken from the watcher: the bind steps (no-death bit, remembered, logged) still to run
    float scale;         // (unused since the fused spawn)
    char attach[48];     // its fused material (" @<name>" at the line's end): spawned fused with it
    int proj;            // a projectile (" !p"): its attack sensor switched off here (it never damages twice; its element stays)
    int arrow;           // TASK-134: an arrow (" !a", "i s"): the figure's own arrow (figure_shoot), never spawned or driven in flight
    int shoot;           // TASK-134: "i s" came: the figure is to fire (figure_shoot)
    float sdir[3];       // TASK-134: the owner's shot direction
    char smat[48];       // TASK-134: the shot's fused material ("i s"): burst here where the owner's arrow burst (Saito 2026-12-02)
    double shot_t;       // TASK-134: when "i s" came (now_s): the figure's shot waits for its nock at most 1 s from it (h6: seen is renewed by pose lines)
    int pend_why;        // its author's projectile ended ("i p"): 1..4 as OwnItem.why, played here at pend_pos; 0 none
    float pend_pos[3];
} CopyItem;
static OwnItem g_iown[ITEMS_MAX];
static CopyItem g_icopy[ITEMS_MAX];
// TASK-134: read without g_lock by the hit hooks (physics job threads, every contact): our display copies and their bursts' time,
// and our own shared arrows still flying or stuck; written by items_tick each frame.
static uint64_t g_copy_snap[ITEMS_MAX], g_arrow_snap[ITEMS_MAX];   // our display copies; our shot arrows (hit gate / fill)
// TASK-134 (Fable task134-figure-bow "h8"): actors a display copy creates (its burst's field/blast actors) count as the copy for the hit gate:
// noted from the create hook (coop_actor_created, worker threads: lock-free ring)
#define COPY_KIDS 64
static uint64_t g_copy_kids[COPY_KIDS];
static unsigned g_copy_kids_at;
static void copy_kid_note(uint64_t actor, uint64_t creator) {
    int found = 0;
    for (int k = 0; k < ITEMS_MAX && !found; k++) found = creator && __atomic_load_n(&g_copy_snap[k], __ATOMIC_RELAXED) == creator;
    for (int k = 0; k < COPY_KIDS && !found; k++) found = creator && __atomic_load_n(&g_copy_kids[k], __ATOMIC_RELAXED) == creator;
    if (!found) return;
    unsigned i = __atomic_fetch_add(&g_copy_kids_at, 1, __ATOMIC_RELAXED) % COPY_KIDS;
    __atomic_store_n(&g_copy_kids[i], actor, __ATOMIC_RELAXED);
    static int said;
    if (said < 40) said++, rt_log("coop: hits: actor %#llx made by another player's display copy %#llx: its hits on enemies refused too",
                                  (unsigned long long)actor, (unsigned long long)creator);
}
// TASK-134 (Fable h8): our shot arrows' fused materials (the launch hook reads [sh+0x130]); the material's own death (HOST_ITEM_DIED ->
// coop_item_died) is the moment its effect fires: sent as the arrow's burst "i e" (the others make it there). g_lock.
static struct { uint64_t arrow, mat; } g_shot_mat[16];
static int items_on(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = cfg_get("TOTK_COOP_ITEMS");
        on = !(e && *e == '0');
    }
    return on;
}
static uint64_t item_comp(uint64_t a) {
    uint64_t comps = 0, ic = 0;
    return rd(a + 0x228, &comps, 8) && comps && rd(comps + ITEM_COMP_AT, &ic, 8) && plausible(ic) ? ic : 0;
}
// TASK-131: the actor is fused to a weapon/shield now (its attachment state 4). 0: free, or no attachment component.
static int fused_attached(uint64_t a) {
    uint64_t comps = 0, att = 0;
    uint32_t st = 0;
    return a && rd(a + 0x228, &comps, 8) && plausible(comps) && rd(comps + ATT_COMP_AT, &att, 8) && plausible(att) &&
           rd(att + ATT_STATE_AT, &st, 4) && st == ATT_ATTACHED;
}
static int peer_gear(uint64_t a);   // coop_peer.inc: TASK-131, a piece the other player's figure wears
static int display_copy_slot(uint64_t a) {
    for (int k = 0; k < ITEMS_MAX; k++)
        if (a && g_icopy[k].local == a) return k;
    return -1;
}
static int own_item_slot(uint64_t a) {
    for (int k = 0; k < ITEMS_MAX; k++)
        if (a && g_iown[k].a == a) return k;
    return -1;
}
// The game's let-go (TASK-057, coop_hooks.c host_item_release at the 7 calls of 0x1b599ac(dac, slot, ...): Fable static read,
// local coop/re/fable-throw/): every hold that ends in the world (an R throw from Link's ThrowBox, a drop/put-down from his
// CarryBox) passes there, before the slot is freed. Link holds items as the elements of two system actors of his own, CarryBox
// and ThrowBox (their DynamicActorContainer: owner [dac+0x18], slot actor resolved by 0x1b09a54(dac? slot?)). An item let go
// from one of them is this game's: it is shared from that moment (no rest or speed test: Saito, "timing is never a proper fix").
static uint64_t g_rel_q[16];   // items let go this frame (the hook's thread: the game thread), taken by items_tick
static uint64_t g_rel_parent[16];   // PROP-010: per queued item, the thrown weapon it is fused to (0 none)
static int g_rel_thrown[16];        // PROP-010: 1 a weapon Link threw
static char g_rel_attach[16][48];   // PROP-010: its fused material ("" none)
static int g_rel_proj[16];          // PROP-010: 1 a projectile shot by Link's fused part; TASK-134: 2 an arrow from his bow
static int g_nrel_q;
void coop_item_released(uint64_t dac, uint64_t slot, uint64_t item) {
    if (!g_role || !items_on() || !dac) return;
    uint64_t box = 0;
    char bn[48] = "", in[48] = "";
    rd(dac + 0x18, &box, 8);
    if (box) actor_name(box, bn);
    if (item) actor_name(item, in);
    static int said;
    if (said++ < 30) rt_log("coop: items: let go from %s (dac %#llx, slot %#llx): %s %#llx", bn[0] ? bn : "?", (unsigned long long)dac,
                            (unsigned long long)slot, in[0] ? in : "?", (unsigned long long)item);
    if (strcmp(bn, "CarryBox") && strcmp(bn, "ThrowBox")) return;   // an enemy's, a dispenser's, a cart's container: not a player's let-go
    uint64_t a = item_comp(item) ? item : 0;
    uint32_t kind = 0;   // PouchCategory at item comp+0x64 (TASK-056): key items and abilities never move between characters
    if (!a || (rd(item_comp(a) + 0x64, &kind, 4) && (kind == 8 || kind == 11))) return;
    plat_mutex_lock(&g_lock);
    if (g_nrel_q < 16) g_rel_parent[g_nrel_q] = 0, g_rel_thrown[g_nrel_q] = 0, g_rel_proj[g_nrel_q] = 0, g_rel_attach[g_nrel_q][0] = 0, g_rel_q[g_nrel_q++] = a;
    plat_mutex_unlock(&g_lock);
}
// TASK-130: an item this game's Link dropped from his pouch (coop_hooks.c host_item_dropped, the 3 calls of 0x2098590: materials incl.
// the quick menu's D-pad up + Y drop, weapons/bows/shields from the inventory, Zonai capsules, the fuse-separation shop's parts). The
// game makes these with its own create request, never through a container let-go, so TASK-057's hook never saw them. 0x2098590
// runs right after the game took the create watcher: a material is not yet woken there (its wake follows at 0x89ae14). So it waits
// here, bound by the engine's id (ActorRef), until the game itself makes it live (state 4); one that dies or goes first is
// forgotten. Then it joins the let-go queue and is shared like a dropped item: one owner (this game), display copies, first claim.
static uint64_t weapon_fused_part(uint64_t weapon);   // below
static ActorRef g_drop_wait[16];
void coop_item_dropped(uint64_t actor) {
    if (!g_role || !items_on() || !actor) return;
    char in[48] = "";
    actor_name(actor, in);
    static int said;
    if (said++ < 30) rt_log("coop: items: dropped from the pouch: %s %#llx", in[0] ? in : "?", (unsigned long long)actor);
    plat_mutex_lock(&g_lock);
    int k = 0;
    while (k < 16 && g_drop_wait[k].actor) k++;
    if (k < 16) actor_ref_set(&g_drop_wait[k], actor);
    plat_mutex_unlock(&g_lock);
    if (k == 16) rt_log("coop: items: %s dropped while 16 drops still wait to be made live: not shared", in[0] ? in : "?");
}
// coop_hooks.c host_gear_dropped (TASK-130): after 0x1b694d4 ran, a worn piece put on the ground is the same actor Link wore, already
// live, so it joins the let-go queue at once like a thrown weapon does (coop_weapon_thrown), with its fused part for the copy. Only
// this game's Link's (owner 0x2fb468(comp), as the throw hook), only when the call let it go ([comp+0x516] 1 after; before it was
// 0, or the piece is no longer in a hand: equipment state [comp+0x3d4] not 1/2).
void coop_gear_dropped(Cpu *c, uint64_t comp, int was_down) {
    if (!g_role || !items_on() || !comp) return;
    uint8_t down = 0;
    uint32_t est = 0;
    uint64_t piece = 0, pl = player_actor();
    if (!rd(comp + 0x516, &down, 1) || down != 1 || !rd64(comp + 0x18, &piece) || !piece || !pl) return;
    if (was_down == 1 && rd(comp + 0x3d4, &est, 4) && (est == 1 || est == 2)) return;   // not let go by this call
    uint64_t owner = rt_call(c, 0x70002fb468ull, 1, comp);
    if (owner != pl || !item_comp(piece)) return;
    char wn[48] = "";
    actor_name(piece, wn);
    rt_log("coop: items: Link put his %s on the ground (a worn piece dropped): shared", wn[0] ? wn : "?");
    uint64_t part = weapon_fused_part(piece);
    plat_mutex_lock(&g_lock);
    if (own_item_slot(piece) < 0 && g_nrel_q < 16) {
        g_rel_parent[g_nrel_q] = 0, g_rel_thrown[g_nrel_q] = 0, g_rel_proj[g_nrel_q] = 0, g_rel_attach[g_nrel_q][0] = 0;
        if (part) actor_name(part, g_rel_attach[g_nrel_q]);
        g_rel_q[g_nrel_q++] = piece;
    }
    plat_mutex_unlock(&g_lock);
}
// items_tick, under g_lock: drops the game has made live join the let-go queue (key items and abilities never move: PouchCategory 8/11)
static void drops_live(void) {
    for (int k = 0; k < 16; k++) {
        ActorRef *r = &g_drop_wait[k];
        if (!r->actor) continue;
        if (!actor_ref_valid(r)) { memset(r, 0, sizeof *r); continue; }   // deleted or dying before it went live
        uint32_t st = 0, kind = 0;
        if (!rd(r->actor + STATE_AT, &st, 4) || st != 4) continue;   // not live yet
        uint64_t a = r->actor, ic = item_comp(a);
        memset(r, 0, sizeof *r);
        if (!ic || (rd(ic + 0x64, &kind, 4) && (kind == 8 || kind == 11)) || own_item_slot(a) >= 0 || g_nrel_q >= 16) continue;
        uint64_t part = weapon_fused_part(a);   // a fused weapon dropped from the inventory: its copy is spawned fused with the same part
        g_rel_parent[g_nrel_q] = 0, g_rel_thrown[g_nrel_q] = 0, g_rel_proj[g_nrel_q] = 0, g_rel_attach[g_nrel_q][0] = 0;
        if (part) actor_name(part, g_rel_attach[g_nrel_q]);
        g_rel_q[g_nrel_q++] = a;
    }
}
// PROP-010 (Saito 2026-11-29: thrown weapons, "the thrower's game drives"): coop_hooks.c host_weapon_thrown, at the moment a
// piece is handed to physics by a throw (0x1b6a290). Only this game's Link's throws (owner 0x2fb468(comp) is the Player): the
// weapon actor [comp+0x18] joins the let-go queue like an item thrown from the ThrowBox, so it is offered to the others and flies,
// lands and rests in their worlds as a display copy at this game's pose (a boomerang's way back, a rocket-fused missile, homing:
// all driven here); its death on impact goes out as a burst (coop_item_died). Picked up again (or a boomerang caught): the
// existing pick-up path.
// An engine link {+8 link data, +0x10 u32 id} resolved the engine's way (0x1afbe4's check): the actor at [data+0x40] while
// [data+0x48] == id and it is not being deleted. 0: none.
static uint64_t link_actor(uint64_t link) {
    uint64_t data = 0, a = 0;
    uint32_t id = 0, did = 1, st = 0;
    if (!link || !rd64(link + 8, &data) || !plausible(data) || !rd(link + 0x10, &id, 4) || id == 0xffffffffu || !rd(data + 0x48, &did, 4) ||
        did != id || !rd64(data + 0x40, &a) || !plausible(a) || !rd(a + STATE_AT, &st, 4) || st - 7 < 5) return 0;
    return a;
}
// The part fused to a weapon actor: its equipment component c = [[weapon+0x228]+0x208] keeps the fused actor's link at c+0xb0
// (Fable's static read: 0xaabe70 stores it there; 0x1b640f4 reads it). 0: none.
static uint64_t weapon_fused_part(uint64_t weapon) {
    uint64_t comps = 0, ec = 0;
    if (!weapon || !rd64(weapon + 0x228, &comps) || !plausible(comps) || !rd64(comps + 0x208, &ec) || !plausible(ec)) return 0;
    return link_actor(ec + 0xb0);
}
// PROP-010 (Fable 2026-11-29): a rod projectile ends in its own AI module (ChemicalBallShootModule), which puts it back to sleep in
// the pool (0x1bf6840, never the death request); its gameplay is its flight (its "Bullet" attack sensor, its chemical element).
// coop_hooks.c: the reason (the module's 4 end log calls) and the end (the sleep request's state change): our shared projectile's
// end goes to the others ("i p <me> <id> x y z <why>"), whose copy plays its end effect there, its element erased, then removed.
static void item_line(const char *fmt, ...);   // below (under g_lock)
void coop_shot_why(uint64_t actor, int reason) {
    plat_mutex_lock(&g_lock);
    int k = items_on() ? own_item_slot(actor) : -1;
    if (k >= 0 && g_iown[k].projectile == 1) g_iown[k].why = reason;
    plat_mutex_unlock(&g_lock);
}
void coop_shot_end(uint64_t actor) {
    if (!g_role || !actor) return;
    plat_mutex_lock(&g_lock);
    int k = items_on() ? own_item_slot(actor) : -1;
    if (k >= 0 && g_iown[k].projectile == 2 && g_iown[k].gone_at <= 0) {   // TASK-134: our arrow back in the pool: its end ("i p", where
        float p[3];   // the others' arrows end too, if theirs still fly), then gone (their arrows go, "i x")
        if (!rd(actor + POS_AT, p, 12)) memcpy(p, g_iown[k].pos, 12);
        item_line("i p %d %llx %.3f %.3f %.3f 0\n", my_id(), (unsigned long long)g_iown[k].a, p[0], p[1], p[2]);
        g_iown[k].gone_at = now_s();
        static int said_arrow;
        if (said_arrow++ < 30) rt_log("coop: items: our %s ended (back in the pool): gone from the others' worlds", g_iown[k].name);
    } else if (k >= 0 && g_iown[k].projectile == 1 && g_iown[k].gone_at <= 0) {
        OwnItem *o = &g_iown[k];
        float p[3];
        if (!rd(actor + POS_AT, p, 12)) memcpy(p, o->pos, 12);
        item_line("i p %d %llx %.3f %.3f %.3f %d\n", my_id(), (unsigned long long)o->a, p[0], p[1], p[2], o->why);
        o->gone_at = now_s();   // its copies go after the end has played (the "i x" lines follow)
        static int said;
        if (said++ < 30) rt_log("coop: items: our %s ended (%s) at %.1f %.1f %.1f: to the others", o->name,
                                o->why == 4 ? "attack hit" : o->why == 3 ? "background hit" : o->why == 2 ? "range" : o->why == 1 ? "timer" : "?", p[0], p[1], p[2]);
    }
    plat_mutex_unlock(&g_lock);
}
// coop_hooks.c host_shot (PROP-010, Saito 2026-11-29: rod shots, the shooter's game drives): after a launch, the projectile (its link
// at shot+0x20) is shared like a thrown item when the shooter actor [comp+0x18] is the part fused to Link's weapon in hand (his
// EquipmentUser dynamic slot 0) or to one of his thrown weapons still flying; the others show a display copy at this game's pose,
// and its death here (hitting something) is their copy's burst at the same spot.
// TASK-134 (Saito 2026-12-01/02: shots real in every world, friendly fire; Fable: coop/re/task134-arrow, task134-hits, task134-figure-bow).
// Link's bow shot passes the Shooter launch at 0x1bfbb20 (0x23bcca4 ExecutePlayerBow -> 0x1b76274 -> 0x1b76844 0x1bfbaa4; multi-shot
// bows' extra arrows the same way from 0x1b7a244) with the shooter actor [comp+0x18] = Link; the arrow (a pooled Shootable) is the link
// at shot+0x20. The shooter's game owns the shot:
//  - "i s" at the launch (start, aim point, fused material): every other game's copy of this player (the figure) fires a real arrow
//    from its own bow there (figure_shoot); its hits on anything but players are refused there (the gate, coop_hit_refused);
//  - the arrow is shared like a thrown item (projectile 2: pose lines, " !as" once stuck = one shared item, one pick-up; its end "i p");
//  - a fused material's effect is the material actor's own death (Life comp, death procedure; the arrow code ends it with reason 16):
//    coop_item_died sends it as the arrow's "i e", and the others make that material at the spot and burst it there.
// The figure's blackboard key 0xd43f7fbf (EquipmentUser_Attachment_Arrow, read by the nock's material create 0xc48d68: bb =
// [[[actor+0x228]+0]+0x10], {u32 hash, s32 index} open-addressed table [bb+0x60], size u32 [bb+0x6c]; char * array [bb+0x18], count
// [bb+0x10]; "" = none) is kept "" (figure_plain_arrows). Link's own packs have no such key: his material is on the arrow (arrow_material).
#define BB_ARROW_MATERIAL 0xd43f7fbfu
// An arrow's Shootable sh = [[a+0x228]+0x440], its ShootableState u32 sh+0x24 (enum at main+0x3666c8x: 0 Sleep, 1 Prepare, 2 Shoot,
// 3 Stationary, 4 Reflected, 5 UsedExternally); 0x7307e8(sh, state, 0) changes it (as the sleep request 0x1bf6848 does with 0).
static uint64_t arrow_sh(uint64_t a) {
    uint64_t comps = 0, sh = 0;
    return a && rd64(a + 0x228, &comps) && plausible(comps) && rd64(comps + 0x440, &sh) && plausible(sh) ? sh : 0;
}
static int arrow_state(uint64_t a) {
    uint64_t sh = arrow_sh(a);
    uint32_t st = 0xffffffffu;
    return sh && rd(sh + 0x24, &st, 4) ? (int)st : -1;
}
static int arrow_stuck(uint64_t a) { return arrow_state(a) == 3; }
static uint64_t bb_str_slot(uint64_t actor, uint32_t hash) {
    uint64_t comps = 0, c0 = 0, bb = 0, tab = 0, arr = 0;
    uint32_t size = 0;
    int32_t count = 0;
    if (!rd64(actor + 0x228, &comps) || !plausible(comps) || !rd64(comps, &c0) || !plausible(c0) || !rd64(c0 + 0x10, &bb) || !plausible(bb) ||
        !rd64(bb + 0x60, &tab) || !plausible(tab) || !rd(bb + 0x6c, &size, 4) || !size || size > 4096 || !rd(bb + 0x10, &count, 4) ||
        !rd64(bb + 0x18, &arr) || !plausible(arr))
        return 0;
    for (uint32_t n = 0, i = hash % size; n < size; n++, i = i + 1 < size ? i + 1 : 0) {
        uint32_t e[2] = {0, 0};
        if (!rd(tab + (uint64_t)i * 8, e, 8) || !e[0]) return 0;
        if (e[0] == hash) return (int32_t)e[1] >= 0 && (int32_t)e[1] < count ? arr + (uint64_t)e[1] * 8 : 0;
    }
    return 0;
}
// TASK-134 (Fable, task134-figure-bow "h4 follow-up"): Link's fused material is made on the bow (0x1b64bb0) and taken by the arrow
// itself in its Prepare step (0x1d1f7bc -> 0x1d1ee5c): link L = [sh+0x130] of the arrow, [L+0x18] = has one. The material actor, 0 none.
static uint64_t arrow_material(uint64_t arrow) {
    uint64_t sh = arrow_sh(arrow), L = 0;
    uint8_t has = 0;
    return sh && rd64(sh + 0x130, &L) && plausible(L) && rd(L + 0x18, &has, 1) && has ? link_actor(L) : 0;
}
// A Shooter's pool slot: pools at [shooter+0x20] (0x38-byte entries, u32 key at +0, open addressing, size u32 [shooter+0x2c], as
// 0x1bfb2bc), pool = entry+8, slots [pool+8] + 0xf8*i (actor link +0x20, current state +0xde, wanted +0xdf, pending +0xe0).
static uint64_t shooter_slot(uint64_t shooter, uint32_t key, int32_t idx) {
    uint64_t tab = 0, slots = 0;
    uint32_t size = 0;
    if (!plausible(shooter) || idx < 0 || !key || !rd64(shooter + 0x20, &tab) || !plausible(tab) || !rd(shooter + 0x2c, &size, 4) || !size || size > 4096)
        return 0;
    for (uint32_t n = 0, i = key % size; n < size; n++, i = i + 1 < size ? i + 1 : 0) {
        uint32_t ek = 0;
        if (!rd(tab + (uint64_t)i * 0x38, &ek, 4) || !ek) return 0;
        if (ek != key) continue;
        uint64_t pool = tab + (uint64_t)i * 0x38 + 8;
        if (!rd64(pool + 8, &slots) || !plausible(slots)) return 0;
        return slots + (uint64_t)idx * 0xf8;
    }
    return 0;
}
// coop_peer.inc / figure_shoot, before a figure nocks: its blackboard's arrow material string = "" (none). The figure fires plain arrows
// (Saito 2026-12-02 after h7: a material made for it through the pouch actor's path made its arrow vanish; a fused shot's effect comes
// from the shooter's burst line instead). Without this the string holds the figure's own pouch choice, which the eu init fills
// (0xc482a0..0xc48504): in h1 that was a weapon part, put on the string by the nock's material create 0xc48d68.
static const char g_no_material[1] = "";
static void figure_plain_arrows(uint64_t figure) {
    uint64_t slot = bb_str_slot(figure, BB_ARROW_MATERIAL), sp = (uint64_t)(uintptr_t)g_no_material, cur = 0;
    if (slot && rd64(slot, &cur) && cur != sp) wr(slot, &sp, 8);
}
// Link's shot (h1/h2: per-shot display copies came too late to be seen in flight, so the figure fires the copy instead): "i s" with the
// start (x3), aim (x5) and material name; the arrow queued as an own item (projectile 2); its material remembered for its death.
static void arrow_shot(uint64_t shot, const float pos[3], const float dir[3]) {
    uint64_t pl = player_actor();
    uint64_t arrow = link_actor(shot + 0x20);
    if (!arrow || !pl) return;
    char an[48] = "", mat[48] = "";
    uint64_t mact = arrow_material(arrow);   // the shot arrow's own material (Fable h4 follow-up)
    actor_name(arrow, an);
    if (mact) actor_name(mact, mat);
    static int said;
    if (said++ < 40) rt_log("coop: items: Link shot %s %#llx (%s) from %.1f %.1f %.1f toward %.2f %.2f %.2f: shared", an[0] ? an : "?",
                            (unsigned long long)arrow, mat[0] ? mat : "plain", pos[0], pos[1], pos[2], dir[0], dir[1], dir[2]);
    plat_mutex_lock(&g_lock);
    item_line("i s %d %llx %.3f %.3f %.3f %.5f %.5f %.5f %s\n", my_id(), (unsigned long long)arrow, pos[0], pos[1], pos[2], dir[0], dir[1],
              dir[2], mat[0] ? mat : "-");
    if (g_nrel_q < 16) g_rel_parent[g_nrel_q] = 0, g_rel_thrown[g_nrel_q] = 0, g_rel_proj[g_nrel_q] = 2, g_rel_attach[g_nrel_q][0] = 0, g_rel_q[g_nrel_q++] = arrow;
    if (mact) {
        static int at;
        g_shot_mat[at].arrow = arrow, g_shot_mat[at].mat = mact, at = (at + 1) % 16;
    }
    plat_mutex_unlock(&g_lock);
}
// A figure's shot in progress on the game thread (figure_shoot -> 0x1b76274 -> the launch hook): its aim, and what it made.
static struct { uint64_t figure, arrow; float pos[3], dir[3]; } g_fshot_now;
void coop_shot_before(uint64_t comp, uint64_t pos, uint64_t dir) {
    uint64_t shooter = 0;
    if (!g_fshot_now.figure || !comp || !rd64(comp + 0x18, &shooter) || shooter != g_fshot_now.figure) return;
    if (pos) wr(pos, g_fshot_now.pos, 12);
    if (dir) wr(dir, g_fshot_now.dir, 12);
}
void coop_shot(uint64_t comp, uint64_t shot, const float pos[3], const float dir[3]) {
    if (!g_role || !items_on() || !comp || !shot) return;
    uint64_t shooter = 0, pl = player_actor(), comps = 0, eu = 0, held = 0, holder = 0;
    uint32_t id = 0, hid = 1;
    if (!rd64(comp + 0x18, &shooter) || !shooter || !pl) return;
    if (shooter == pl) { arrow_shot(shot, pos, dir); return; }   // TASK-134: Link's bow (the shooter is Link himself, not the bow)
    if (g_fshot_now.figure && shooter == g_fshot_now.figure) {   // TASK-134: a figure's shot (figure_shoot): what it made
        if (!g_fshot_now.arrow) g_fshot_now.arrow = link_actor(shot + 0x20);
        return;
    }
    if (rd64(pl + 0x228, &comps) && plausible(comps) && rd64(comps + 0x230, &eu) && plausible(eu) && rd64(eu + 0x20 + 8, &holder) &&
        plausible(holder) && rd(eu + 0x20 + 0x10, &id, 4) && rd(holder + 0x48, &hid, 4) && id == hid)
        rd64(holder + 0x40, &held);
    int ours = held && weapon_fused_part(held) == shooter;
    plat_mutex_lock(&g_lock);
    for (int k = 0; k < ITEMS_MAX && !ours; k++) ours = g_iown[k].a && g_iown[k].thrown && weapon_fused_part(g_iown[k].a) == shooter;
    for (int k = 0; k < ITEMS_MAX && !ours; k++) ours = g_iown[k].a == shooter && g_iown[k].projectile == 1;   // a shot of our shot (shock on water: its field)
    plat_mutex_unlock(&g_lock);
    if (!ours) return;
    uint64_t proj = link_actor(shot + 0x20);
    char sn[48] = "", pn[48] = "";
    actor_name(shooter, sn);
    if (proj) actor_name(proj, pn);
    static int said;
    if (said++ < 30) rt_log("coop: items: Link's fused %s shot %s %#llx: shared", sn, pn[0] ? pn : "?", (unsigned long long)proj);
    if (!proj) return;
    plat_mutex_lock(&g_lock);
    if (g_nrel_q < 16) g_rel_parent[g_nrel_q] = 0, g_rel_thrown[g_nrel_q] = 0, g_rel_proj[g_nrel_q] = 1, g_rel_attach[g_nrel_q][0] = 0, g_rel_q[g_nrel_q++] = proj;
    plat_mutex_unlock(&g_lock);
}
void coop_weapon_thrown(Cpu *c, uint64_t comp) {
    if (!g_role || !items_on() || !comp) return;
    uint64_t weapon = 0, owner = rt_call(c, 0x70002fb468ull, 1, comp), pl = player_actor();
    char wn[48] = "";
    rd(comp + 0x18, &weapon, 8);
    if (weapon) actor_name(weapon, wn);
    static int said;
    if (said++ < 30) rt_log("coop: items: thrown by %s: %s %#llx", owner && owner == pl ? "Link" : "another", wn[0] ? wn : "?", (unsigned long long)weapon);
    if (!pl || owner != pl || !weapon || !item_comp(weapon)) return;
    // its fused material (pouch Combined.Name): the copy is spawned fused with it, one actor (no separate part, no search)
    char eq[5][64];
    const char *mat = game_player_equip(eq) ? eq[3] : "";
    plat_mutex_lock(&g_lock);
    if (g_nrel_q < 16) g_rel_parent[g_nrel_q] = 0, g_rel_thrown[g_nrel_q] = 1, g_rel_proj[g_nrel_q] = 0, snprintf(g_rel_attach[g_nrel_q], 48, "%s", mat), g_rel_q[g_nrel_q++] = weapon;
    plat_mutex_unlock(&g_lock);
}
// The others' Bright Bloom lights to make here (items_tick: spawn, then turned to the owner's surface rotation).
static struct { char name[40]; float pos[3], rot[9]; double spawned_at; uint64_t local; int state; } g_ibud[16];   // state 1 wanted, 2 spawned
// coop_hooks.c host_item_bloom: a seed's light is about to be placed in this world.
static void item_line(const char *fmt, ...);
// coop_hooks.c host_item_died: a death accepted (every actor's, once). Our own shared item dying of a burst reason (the bomb
// flower's and the fruits' own death: 16 LifeDepleted; 8 Exploded, 9 Burned, 11 Electrified, 19 Crushed: the reasons the bomb
// flower's AI explodes on, a Fable static read of 0x222fcc0, mask 0x90b00) goes to the others with its reason ("i e"), whose copy
// gets the same death request at the same spot (items_tick): its own AI then bursts it the vanilla way. Picked up (7), eaten (6),
// fallen into the abyss (13): not a burst. A display copy's own death here is ours to make: not sent back.

// ---- TASK-058: breakables shared (TASK-025's research, coop-tests 164: a broken cracked wall is its placement's key in the save's
// 64-bit-key table, set by the game's own death handling; burnable ivy (AlwaysRespawn) sets none and grows back on a load).
// Detect: the death hook (coop_hooks.c host_item_died, once per accepted death) sees a **placed** actor with a Life component and no
// item (PouchContent) or AI (BSA) component die of anything but PickedUp: this game broke it. It goes to the others at once as a
// live break ("b <placement> <reason>"): a game that has its twin loaded gives it the same death request, so it shatters there too.
// Once its death has played out here (gone from this game's actor list), the game's own key tells whether it stays broken (the key
// is set: a wall) or comes back (none: a vine); a staying break goes out again marked so ("b <placement> <reason> p") and every game
// keeps it in g_broken: whenever that twin is loaded and alive it gets the death request (a player who was away finds it broken; a
// death reload applies it again). A new guest gets the host's list; a (re)joining guest sends its own. Not map-gated: an away
// player in another map still learns it. Loot from a breakable is each game's own (its own death drops it there). TOTK_COOP_BREAKS=0: off.
#define BREAK_WATCH 32
static struct { uint64_t ph; int reason, sent_p, kind; double at; } g_bwatch[BREAK_WATCH];   // our own breaks waiting to play out (g_lock); kind: TASK-097 (1 tree, 2 burnt)
// TASK-171: rtype = the key's reset type (coop_break_reset.h; 0 not known yet), legacy = it came in a line without one (an older
// list, the server's file before TASK-171): classified here once the game's key table is there (breaks_classify_locked).
static struct { uint64_t ph; int reason; double applied_at; uint32_t rtype; uint8_t legacy; } g_broken[BROKEN_MAX];   // staying breaks, every game (g_lock)
static int g_nbroken;
static volatile int g_breaks_replay;   // guest: send the staying breaks at the next send (a join)
static uint64_t g_brecv[64];   // placements whose death we requested from a line (not sent back), a ring
static int g_nbrecv;
static struct { uint64_t ph; int reason, has_dir; float dir[3]; } g_blive[32];   // live breaks from others to apply now (game thread)
// ---- TASK-097: keyless breaks for a player who arrives or joins later (Fable task097-re, Saito's choices 2026-11-30). A felled
// lumberjack tree and a burnt thing (ivy, brambles: death reason 9) have no key once played out: the game marks them AlwaysRespawn
// and keeps no state; they come back when their area reloads. A game whose twin wasn't loaded at the live break kept them standing
// (a "ghost tree"). Kept here by placement hash (the same in every game), with the chopper's cut direction:
//   "b k <ph> <reason> <kind> <dx> <dy> <dz>": a keyless break, kept by every game ("here" = broken in this game too);
//   "b g <ph>": it grew back in a game that had it broken (that game made the placed thing again): dropped by every game.
// A game that makes the placed thing (the create hook, coop_actor_created) while it is listed and not broken here replays it: a tree
// is felled by its own update in the chopper's direction and the trunk it makes is deleted at once (its logs reach this game through
// the TASK-088 fallback when someone moves them, Saito's choice: no second set); a burnt thing is deleted silently. If it was broken
// here, the create is its regrowth. A joiner checks each entry once against its loaded world. A Blood Moon empties the list. Never
// written to a save. TOTK_COOP_KEYLESS=0: off.
#define KB_MAX 128
static struct { uint64_t ph; int reason, kind, here, check; float dir[3]; } g_kb[KB_MAX];   // g_lock
static volatile int g_nkb;
static struct { uint64_t a, rec, ph; double at; } g_kb_load[32];   // listed things just made here (hook -> game thread, g_lock)
static int g_nkb_load;
static uint64_t g_kb_regrown[16];   // listed things this game had broken, made again (g_lock)
static int g_nkb_regrown;
static struct { uint64_t ph; float d[3]; } g_kb_dir[16];   // our felled trees' cut directions, for the "b k" line (g_lock)
static int g_kb_dir_next;
static volatile uint64_t g_kb_quiet[8];   // trees felled by a replay: the trunk they make is deleted (any thread reads)
static struct { uint64_t tree, kid; } g_kb_kids[16];   // what those trees made (hook -> game thread, g_lock)
static int g_nkb_kids;
static int kb_on(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = cfg_get("TOTK_COOP_KEYLESS");
        on = !(e && *e == '0');
        rt_log("coop: breaks: keyless breaks for late arrivals %s (TOTK_COOP_KEYLESS=0: off)", on ? "on" : "off");
    }
    return on;
}
static int kb_find(uint64_t ph) {   // under g_lock
    for (int i = 0; i < g_nkb; i++) if (g_kb[i].ph == ph) return i;
    return -1;
}
static void kb_drop(int i) {   // under g_lock
    g_kb[i] = g_kb[g_nkb - 1], g_nkb--;
}
static void kb_put(uint64_t ph, int reason, int kind, const float d[3], int here, int check) {   // under g_lock
    int i = kb_find(ph);
    if (i < 0) {
        if (g_nkb == KB_MAX) memmove(g_kb, g_kb + 1, sizeof g_kb[0] * (KB_MAX - 1)), g_nkb--;   // the oldest goes
        i = g_nkb++;
        g_kb[i].here = 0, g_kb[i].check = 0;
    }
    g_kb[i].ph = ph, g_kb[i].reason = reason, g_kb[i].kind = kind, memcpy(g_kb[i].dir, d, 12);
    g_kb[i].here |= here, g_kb[i].check |= check && !g_kb[i].here;
}
// Under g_lock (its one caller, dead_tick, runs inside enemy_walk_tick's lock; PlatMutex is not recursive: the lead's review of
// b19354a found the locking version deadlocked the game thread at every Blood Moon).
static void kb_clear_locked(const char *why) {
    int n = g_nkb;
    g_nkb = 0, g_nkb_load = 0;
    if (n) rt_log("coop: breaks: %s: %d keyless breaks forgotten (they grow back)", why, n);
}
// coop_spawn.inc coop_actor_created (a worker thread): a placed thing just made in this game.
static void kb_created(uint64_t actor, uint64_t creator) {
    int quiet = 0;
    for (int k = 0; k < 8; k++) quiet |= g_kb_quiet[k] != 0;
    if (!g_nkb && !quiet) return;   // the common case: nothing listed and no replay felling (all 8 quiet slots: the lead's note)
    if (creator) {   // a replay's tree making its trunk/stump: noted for lumber_tick
        for (int k = 0; k < 8; k++)
            if (g_kb_quiet[k] && g_kb_quiet[k] == creator) {
                plat_mutex_lock(&g_lock);
                if (g_nkb_kids < 16) g_kb_kids[g_nkb_kids].tree = creator, g_kb_kids[g_nkb_kids++].kid = actor;
                plat_mutex_unlock(&g_lock);
            }
        return;
    }
    uint64_t rec = *(volatile uint64_t *)(uintptr_t)(actor + 0x370);   // read by the create job itself just before (0x62e9f4)
    if (!plausible(rec)) return;
    uint64_t ph = *(volatile uint64_t *)(uintptr_t)(rec + 0x88);
    if (!ph || ph == ~0ull) return;
    plat_mutex_lock(&g_lock);
    int i = kb_find(ph);
    if (i >= 0) {
        if (g_kb[i].here) {   // this game had it broken: it grew back here
            if (g_nkb_regrown < 16) g_kb_regrown[g_nkb_regrown++] = ph;
        } else if (g_nkb_load < 32)
            g_kb_load[g_nkb_load].a = actor, g_kb_load[g_nkb_load].rec = rec, g_kb_load[g_nkb_load].ph = ph, g_kb_load[g_nkb_load++].at = now_s();
    }
    plat_mutex_unlock(&g_lock);
}
// TASK-088: a lumberjack tree (Fable coop/re/fable-088-tree): its Lumbered component [[actor+0x228]+0x320] (+0x18 its actor, +0x40
// flags, +0x44 state: 1 standing, +0x1980 the cut direction) makes the trunk and stump itself (0x1baf714 from its update 0xe2b5ac) and
// holds the death until it has. A death request alone (what breaks sends) never runs that: the tree stayed standing in the other games
// and made no logs. The chopper's cut direction goes with its "b" line; the other games set it and the update's forced fell (flags bit
// 3: state 1 makes the trunk and stump, state 2, then its own death request 0x10, main+0xe2bd2c / 0xe2cf18 / 0xe2cca0), so the tree
// falls there the vanilla way; its trunk and stump pair up by key (coop_spawn.inc), and the falling trunk syncs through v2.
enum { LUMBER_COMP_AT = 0x320, LUMBER_FLAGS = 0x40, LUMBER_STATE = 0x44, LUMBER_DIR = 0x1980, LUMBER_FORCE_FELL = 8 };
// Its LumberedType: [[comp+0x50]+0x150] +0x90 (valid when byte +0x9a bit 0; read so at the top of the update, 0xe2b624..0xe2b654):
// 0 StandingTree (makes a trunk and stump), 4 LowTree (no logs: the update returns at once, a plain death request breaks it).
static uint64_t lumber_comp(uint64_t a) {   // a lumberjack (StandingTree) Lumbered component, 0 none
    uint64_t comps = 0, lc = 0, own = 0, pm = 0, pr = 0;
    uint8_t ok = 0;
    uint32_t type = 99;
    return rd(a + 0x228, &comps, 8) && comps && rd(comps + LUMBER_COMP_AT, &lc, 8) && plausible(lc) && rd(lc + 0x18, &own, 8) && own == a &&
                   rd(lc + 0x50, &pm, 8) && plausible(pm) && rd(pm + 0x150, &pr, 8) && plausible(pr) && rd(pr + 0x9a, &ok, 1) && (ok & 1) &&
                   rd(pr + 0x90, &type, 4) && type == 0 ? lc : 0;
}
// The chopper's own felled trees until their state is 3 (the cut direction +0x1980 is written by 0x1baf558 from the hits after the
// death is accepted, and used at 0xe2c0a8 just before state 3: Fable coop/re/fable-088-tree2; read at the death it was still the
// constructor's (1,0,0)). Then "b <placement> <reason> c <dir>" goes out.
#define LUMBER_SEND_MAX 16
static struct { uint64_t ph, a, lc; int reason; double at; } g_lsend[LUMBER_SEND_MAX];   // g_lock
// Another player's felled trees this game fells: the tree's own Lumbered update (0xe2b5ac(comp, &dt), the vtable's slot 29) does
// not run for a tree nobody here has hit (run a3: the forced-fell flag was set and nothing happened), so it is run from here, once a
// frame and only on frames the game did not run it (its call counter +0x48 did not move), until state 3 (the trunk and stump made,
// the tree hidden) or the tree is gone. The game thread only.
#define LUMBER_UPDATE 0x7000e2b5acull
#define LUMBER_DRIVE_MAX 16
static struct { uint64_t ph, a, lc; uint32_t calls; double until; } g_ldrive[LUMBER_DRIVE_MAX];
static uint64_t lumbered_of(uint64_t a) {   // ... still standing (state 1), 0 none
    uint64_t lc = lumber_comp(a);
    uint32_t st = 0;
    return lc && rd(lc + LUMBER_STATE, &st, 4) && st == 1 ? lc : 0;
}
static int g_nblive;
static int breaks_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = cfg_get("TOTK_COOP_BREAKS"); on = !(e && *e == '0'); }
    return on;
}
static int broken_find(uint64_t ph) {
    for (int i = 0; i < g_nbroken; i++)
        if (g_broken[i].ph == ph) return i;
    return -1;
}
static void broken_add(uint64_t ph, int reason, uint32_t rtype, int legacy) {   // under g_lock
    int i = ph ? broken_find(ph) : -1;
    if (i >= 0 && rtype && !g_broken[i].rtype) g_broken[i].rtype = rtype, g_broken[i].legacy = 0;   // a typed line for an entry we had untyped
    if (!ph || i >= 0 || g_nbroken >= BROKEN_MAX) return;
    g_broken[g_nbroken].ph = ph, g_broken[g_nbroken].reason = reason, g_broken[g_nbroken].applied_at = -100,
    g_broken[g_nbroken].rtype = rtype, g_broken[g_nbroken].legacy = (uint8_t)(legacy && !rtype), g_nbroken++;
}
// TASK-171: the reset type of a placement key in the game's table (0: no table yet or no such key). Memory reads only.
static uint32_t b64_reset_type(uint64_t mgr, uint64_t ph) {
    uint64_t ents = 0;
    uint32_t rt = 0;
    int32_t idx = mgr ? b64_index(mgr, ph) : -1;
    return idx >= 0 && rd64(mgr + B64_ENTRIES_AT, &ents) && ents && rd(ents + (uint64_t)B64_ENTRY * (uint32_t)idx + 8, &rt, 4) ? rt : 0;
}
static int brecv_has(uint64_t ph) {
    for (int i = 0; i < 64; i++)
        if (g_brecv[i] == ph) return 1;
    return 0;
}
static char g_bout[2048];   // "b" lines waiting for the send loop (g_lock)
static size_t g_nbout;
static void break_line_out(uint64_t ph, int reason, int staying) {   // under g_lock
    if (g_nbout + 64 < sizeof g_bout)
        g_nbout += (size_t)snprintf(g_bout + g_nbout, sizeof g_bout - g_nbout, "b %llx %d%s\n", (unsigned long long)ph, reason, staying ? " p" : "");
}
// TASK-171: a staying break goes out with its key's reset type ("b <ph> <reason> p <type>"), so the server can tell at a Blood
// Moon which ones come back without the game's data.
static void break_stay_out(uint64_t ph, int reason, uint32_t rtype) {   // under g_lock
    if (!rtype) { break_line_out(ph, reason, 1); return; }
    if (g_nbout + 64 < sizeof g_bout)
        g_nbout += (size_t)snprintf(g_bout + g_nbout, sizeof g_bout - g_nbout, "b %llx %d p %u\n", (unsigned long long)ph, reason, rtype);
}
// TASK-171: forget staying break i (one that comes back: an ore deposit). Its key is cleared in this game (g_unset, unset_tick:
// the game does not reset a material's key at a Blood Moon, so the deposit would stay away here until the game's own material
// respawn). Under g_lock.
static void broken_drop_locked(int i) {
    unset_add(g_broken[i].ph);
    for (int k = 0; k < g_nunset; k++)
        if (g_unset[k] == g_broken[i].ph) g_unset_break[k] = 1;
    g_broken[i] = g_broken[--g_nbroken];
}
// TASK-171 (Saito 2026-12-05: "ore deposits must respawn at a Blood Moon, as in vanilla"): at a Blood Moon (dead_tick: the
// clock's flag, or the game's respawn sequence ending) every staying break whose key the game itself brings back during play is
// forgotten by this game, and its key cleared: ore deposits (reset type 336, the material respawn bit), and anything with a Blood
// Moon / day / Zonai bit. The ones only a new game resets (cracked walls, sky vines: 80) stay. The server drops the same ones from
// its catch-up (relay cache_blood_moon, by the type in the line), so a player who was away gets the emptied list at the next join.
// Unclassified entries (no type yet) stay until they are classified (breaks_classify_locked drops a respawning one then).
static void breaks_classify_locked(void);
static void broken_blood_moon_locked(const char *why) {
    breaks_classify_locked();   // an older list's entries first (they also tell the server, which can't classify them itself)
    uint64_t mgr = b64_mgr();
    int dropped = 0, kept = 0;
    for (int i = 0; i < g_nbroken; i++) {
        if (!g_broken[i].rtype && mgr) g_broken[i].rtype = b64_reset_type(mgr, g_broken[i].ph);
        if (coop_break_respawns(g_broken[i].rtype)) broken_drop_locked(i--), dropped++;
        else kept++;
    }
    if (dropped || kept) {
        unset_save();
        rt_log("coop: breaks: %s: %d staying breaks forgotten (they come back: ore deposits and the like, their keys cleared here), %d kept (they stay broken)",
               why, dropped, kept);
    }
}
static void break_line_dir_out(uint64_t ph, int reason, const float d[3]) {   // under g_lock: a felled tree's live break, with its cut direction
    if (g_nbout + 96 < sizeof g_bout)
        g_nbout += (size_t)snprintf(g_bout + g_nbout, sizeof g_bout - g_nbout, "b %llx %d c %.4f %.4f %.4f\n", (unsigned long long)ph, reason, d[0], d[1], d[2]);
}
// TASK-102: which death reasons are a break - destruction by a hit or an element, which one player causes and the other games must see -
// and which are the game removing a thing by physics, environment or its own life cycle, which every game runs for itself (sending those
// killed the others' copy: a crow flock despawned in one game vanished next to another player). The names are the game's own DeathReason
// table (main's string table, 21 names, 0 AI ... 20 ImaginaryAutoBuildedActorDeath, read for TASK-097); the evidence of what reaches here is
// coop-tests 228. An allow-list: a reason nobody has classified is never sent.
enum {
    DR_AI = 0,                        // the actor's own logic removed it                    - not a break (each game's own)
    DR_ATTACHMENT_USE_EFFECT = 1,     // a fused part used up                                - not here (PROP-010's fused-part lines)
    DR_ANCIENT_WEAPON = 2,            // hit by an ancient weapon (vaporised)                - break
    DR_CHEM_CRIT_FIRE = 3,            // a critical fire hit                                 - break
    DR_CHEM_CRIT_ICE = 4,             // a critical ice hit                                  - break
    DR_DROWNED = 5,                   // sank in water                                       - not a break (physics, every game)
    DR_EATEN = 6,                     // eaten by an animal or enemy                         - not a break (AI, every game)
    DR_PICKED_UP = 7,                 // picked up                                           - not a break (TASK-057's items)
    DR_EXPLODED = 8,                  // blown up                                            - break
    DR_BURNED = 9,                    // burnt                                               - break
    DR_FROZEN = 10,                   // frozen and shattered                                - break
    DR_ELECTRIFIED = 11,              // destroyed by a shock                                - break
    DR_UNEQUIPED = 12,                // taken off an equipment slot                         - not a break (the game's own removal)
    DR_FALL_INTO_ABYSS = 13,          // fell into the abyss                                 - not a break (it falls in every game: physics sync)
    DR_BOILED = 14,                   // fell into lava / boiling water                      - not a break (physics, every game)
    DR_PHYSICS_KINEMATIC_COLLISION = 15, // crushed by a keyframed thing (gate, platform)    - not a break (those move the same in every game)
    DR_LIFE_DEPLETED = 16,            // its life ran out from damage                        - break
    DR_LIFE_CONDITION = 17,           // a despawn by its life condition                     - not a break (each game's own)
    DR_MELT = 18,                     // melted by heat                                      - not a break (each game's heat)
    DR_CRUSHED = 19,                  // crushed by a heavy body                             - not a break (physics, every game)
    DR_AUTOBUILD_GHOST = 20,          // an Autobuild preview part removed                   - not a break (the builder's game only)
};
static int death_is_break(int reason) {
    switch (reason) {
    case DR_ANCIENT_WEAPON: case DR_CHEM_CRIT_FIRE: case DR_CHEM_CRIT_ICE: case DR_EXPLODED: case DR_BURNED: case DR_FROZEN:
    case DR_ELECTRIFIED: case DR_LIFE_DEPLETED:
        return 1;
    default:
        return 0;
    }
}
// From coop_item_died (the hook's thread: the game's), any reason.
static uint64_t p2_key(uint64_t a);   // coop_phys2.inc: the placement hash, or the spawn registry's key of a thing made during play
static int sp_known(uint64_t key);
static uint64_t sp_actor(uint64_t key);
static void break_noted(uint64_t actor, uint64_t life, int reason) {
    (void)life;
    if (!g_role || !breaks_on() || !death_is_break(reason)) return;   // TASK-102: only a break is sent (PickedUp: TASK-057's items)
    // A thing made during play (a log, a trunk, a device) by its spawn key (2026-11-30, Saito's play test: a log sliced in the guest's
    // game stayed whole in the host's; paired things were assumed to go the same way in every game). Live break only: it has no key
    // the game keeps, so no played-out check.
    uint64_t ph = placement_hash(actor), comps = 0, bsa = 0, ic = 0;
    int runtime = 0;
    if (!ph) ph = p2_key(actor), runtime = 1;
    if (!ph || !rd(actor + 0x228, &comps, 8) || !comps) return;
    if (rd(comps + 0x158, &bsa, 8) && bsa) return;          // an AI (enemy, NPC, animal): their deaths are TASK-030's
    if (rd(comps + ITEM_COMP_AT, &ic, 8) && ic) return;      // a pick-up-able item
    if (mirror_of(actor) || is_copy(actor)) return;
    if (solo_actor_why(actor, "(break)")) return;   // TASK-169: broken in an active single-player area: this game's own
    plat_mutex_lock(&g_lock);
    {   // TASK-174: a thing another game owns now (moving under its physics: Recalled, carried, pushed there) breaks only by that game's
        // word: its copy here broke on what it hit in this game (a Recalled copy driven into terrain), and the break sent back shattered
        // the real one mid-Recall. Not sent; the owner's break comes as usual.
        uint64_t uk = runtime ? ph : unit_key_ph(ph);
        double t = now_s();
        for (int k = 0; k < OWN_MAX; k++)
            if ((g_own[k].key == uk || g_own[k].key == ph) && g_own[k].owner >= 0 && g_own[k].owner != my_id() && t - g_own[k].seen < 3.0) {
                char nm[48] = "";
                actor_name(actor, nm);
                rt_log("coop: breaks: %s (%016llx) broke here while player %d owns it (reason %d): not sent, the owner's game decides", nm,
                       (unsigned long long)ph, g_own[k].owner, reason);
                plat_mutex_unlock(&g_lock);
                return;
            }
    }
    if (!brecv_has(ph)) {   // ours (not a death we requested from another game's line)
        uint64_t lc = runtime ? 0 : lumber_comp(actor);
        if (lc) {   // TASK-088: a lumberjack tree felled here: its cut direction is final only at state 3 (sent then, breaks_tick)
            int k = 0;
            while (k < LUMBER_SEND_MAX && g_lsend[k].ph) k++;
            if (k < LUMBER_SEND_MAX) g_lsend[k].ph = ph, g_lsend[k].a = actor, g_lsend[k].lc = lc, g_lsend[k].reason = reason, g_lsend[k].at = now_s();
            else break_line_out(ph, reason, 0);
        } else
            break_line_out(ph, reason, 0);
        int k = 0;
        while (!runtime && k < BREAK_WATCH && g_bwatch[k].ph) k++;
        // TASK-097: a lumberjack tree, or a burnt thing (9 Burned); not a despawn or a fall (12 Unequipped, 13 FallIntoAbyss, 17 LifeCondition)
        int kind = runtime ? 0 : lc ? 1 : reason == DR_BURNED ? 2 : 0;   // (non-break reasons never get here: death_is_break)
        if (!runtime && k < BREAK_WATCH) g_bwatch[k].ph = ph, g_bwatch[k].reason = reason, g_bwatch[k].sent_p = 0, g_bwatch[k].kind = kind, g_bwatch[k].at = now_s();
        char nm[48] = "";
        actor_name(actor, nm);
        rt_log("coop: breaks: %s (%s %016llx) broken here (reason %d): to the others", nm, runtime ? "key" : "placement", (unsigned long long)ph, reason);
    }
    plat_mutex_unlock(&g_lock);
}
// TASK-137 (Saito 2026-12-01: "mining nodes ... need to share loot too"; Saito's rules 2026-12-02): the ores a deposit or an ore boulder
// dropped here (the drop spawner hook, coop_drops.c host_drop_spawn; with QoL after its multiplier: the list the spawner just made) go to every
// player online now as "b o <placement or key> <item> <n>", one line per entry; each of them gets a copy into the pouch with the
// pick-up notice (coop_rewards.c). Live only: not kept by a host or server, so nothing is paid twice on a rejoin and a player who
// was offline gets nothing. The ground drop stays this game's: the other games remove their copy without a drop (breaks_tick).
// Only this game's own break: a death this game requested from another game's line is never sent back (brecv_has).
static int ore_out_locked(uint64_t ph, const char *item, int n) {   // under g_lock
    if (g_nbout + 96 >= sizeof g_bout) return 0;
    g_nbout += (size_t)snprintf(g_bout + g_nbout, sizeof g_bout - g_nbout, "b o %llx %s %d\n", (unsigned long long)ph, item, n);
    return 1;
}
void coop_ore_dropped(uint64_t dropper, const char *item, int n) {   // the drop spawner's call (a deposit's break)
    if (!g_role || !breaks_on() || n < 1 || !item || strncmp(item, "Item_Ore_", 9)) return;
    uint64_t ph = placement_hash(dropper);
    if (!ph) ph = p2_key(dropper);
    plat_mutex_lock(&g_lock);
    int theirs = ph && brecv_has(ph), sent = !theirs && ore_out_locked(ph, item, n);
    plat_mutex_unlock(&g_lock);
    char nm[48] = "";
    actor_name(dropper, nm);
    rt_log("coop: ores: %s x%d from %s (%016llx) %s", item, n, nm, (unsigned long long)ph,
           theirs ? "broken by another player's line: not sent" : sent ? "mined here: a copy to every other player" : "not sent: the send buffer is full");
}
// A boulder's ores (Fable FINDINGS.md 3/4): its AI reserves them hidden when it loads (in every game, each its own roll: the spawner
// call with a reserve slot) and releases them when the rock is moved off its spot; the rock stays (vanilla, Saito 2026-12-02). The
// reserve is noted here by the actor's id ([actor+0x10], what the reserve slot is keyed by: 0x1c77c80), and sent at the release
// (host_drop_release, coop_hooks.c). A game that follows another player's move of the rock has its own drop switched off
// (ore_follow_tick), so it never releases: only the mover's game gets the ground drop, the others pouch copies.
#define ORE_RES_MAX 64
#define ORE_RES_ITEMS 8
static struct { uint32_t id; uint64_t ph; int n; char item[ORE_RES_ITEMS][40]; int cnt[ORE_RES_ITEMS]; } g_ore_res[ORE_RES_MAX];   // g_lock
static int g_ore_res_next;
void coop_ore_reserved(uint64_t dropper, const char *item, int n, int first) {   // the drop spawner's call (reserve)
    uint32_t id = 0;
    if (!g_role || !breaks_on() || !rd(dropper + 0x10, &id, 4)) return;
    plat_mutex_lock(&g_lock);
    int k = -1;
    for (int i = 0; i < ORE_RES_MAX && k < 0; i++) if (g_ore_res[i].id == id) k = i;
    if (first) {
        if (k < 0) k = g_ore_res_next, g_ore_res_next = (g_ore_res_next + 1) % ORE_RES_MAX;
        g_ore_res[k].id = id, g_ore_res[k].n = 0;
        plat_mutex_unlock(&g_lock);
        uint64_t ph = placement_hash(dropper);   // outside g_lock (reads only)
        plat_mutex_lock(&g_lock);
        if (g_ore_res[k].id == id) g_ore_res[k].ph = ph;
    } else if (k >= 0 && item && n > 0 && !strncmp(item, "Item_Ore_", 9) && g_ore_res[k].n < ORE_RES_ITEMS) {
        snprintf(g_ore_res[k].item[g_ore_res[k].n], sizeof g_ore_res[k].item[0], "%s", item);
        g_ore_res[k].cnt[g_ore_res[k].n++] = n;
    }
    plat_mutex_unlock(&g_lock);
}
static int p2_following(uint64_t ph);   // coop_phys2.inc (under g_lock)
void coop_ore_released(uint32_t id) {   // host_drop_release, after the game released a reserve slot (its items are out now)
    if (!g_role || !breaks_on() || !id) return;
    uint64_t ph = 0;
    int n = 0, sent = 0, follow = 0;
    char item[ORE_RES_ITEMS][40];
    int cnt[ORE_RES_ITEMS];
    plat_mutex_lock(&g_lock);
    for (int i = 0; i < ORE_RES_MAX; i++)
        if (g_ore_res[i].id == id) {
            ph = g_ore_res[i].ph, n = g_ore_res[i].n, memcpy(item, g_ore_res[i].item, sizeof item), memcpy(cnt, g_ore_res[i].cnt, sizeof cnt);
            g_ore_res[i].id = 0, g_ore_res[i].n = 0;
            follow = ph && p2_following(ph);
            for (int j = 0; j < n && !follow; j++) sent += ore_out_locked(ph, item[j], cnt[j]);
            break;
        }
    plat_mutex_unlock(&g_lock);
    for (int j = 0; j < n; j++)
        rt_log("coop: ores: %s x%d from a boulder (%016llx) %s", item[j], cnt[j], (unsigned long long)ph,
               follow ? "moved by another player (this game follows it): not sent" : j < sent ? "moved here: a copy to every other player" : "not sent: the send buffer is full");
}
void coop_rewards_ore(const char *item, int n, unsigned long long from);   // coop_rewards.c (TASK-137)
// "b <placement> <reason> [p]" from another game (network threads; the host has passed a guest's on).
static void breaks_line(const char *line) {
    unsigned long long ph = 0;
    int reason = 0;
    char p = 0;
    float d[3] = {0, 0, 0};
    if (breaks_on() && kb_on() && line[1] == ' ' && (line[2] == 'k' || line[2] == 'g') && line[3] == ' ') {   // TASK-097
        int kind = 0;
        if (line[2] == 'k' && sscanf(line, "b k %llx %d %d %f %f %f", &ph, &reason, &kind, &d[0], &d[1], &d[2]) == 6 && ph) {
            plat_mutex_lock(&g_lock);
            kb_put(ph, reason, kind, d, brecv_has(ph), 1);   // broken here too if we applied its live break; else checked once
            plat_mutex_unlock(&g_lock);
        } else if (line[2] == 'g' && sscanf(line, "b g %llx", &ph) == 1 && ph) {
            plat_mutex_lock(&g_lock);
            int i = kb_find(ph);
            if (i >= 0) kb_drop(i);
            plat_mutex_unlock(&g_lock);
            if (i >= 0) rt_log("coop: breaks: keyless %016llx grew back in another game: forgotten", ph);
        }
        return;
    }
    if (line[1] == ' ' && line[2] == 'o' && line[3] == ' ') {   // TASK-137: another player's mined ores, a copy for this pouch
        char item[48];
        int n = 0;
        if (breaks_on() && sscanf(line, "b o %llx %47s %d", &ph, item, &n) == 3 && n > 0 && !strncmp(item, "Item_Ore_", 9))
            coop_rewards_ore(item, n > 99 ? 99 : n, ph);
        return;
    }
    if (line[1] == ' ' && line[2] == 'r' && line[3] == ' ') {   // TASK-171: a staying break that came back: forgotten by every game
        if (!breaks_on() || sscanf(line, "b r %llx", &ph) != 1 || !ph) return;
        plat_mutex_lock(&g_lock);
        int i = broken_find(ph);
        if (i >= 0) broken_drop_locked(i), unset_save();
        plat_mutex_unlock(&g_lock);
        if (i >= 0) rt_log("coop: breaks: staying break %016llx comes back (another game's word): forgotten, its key cleared here", ph);
        return;
    }
    int got = breaks_on() ? sscanf(line, "b %llx %d %c %f %f %f", &ph, &reason, &p, &d[0], &d[1], &d[2]) : 0;
    if (got < 2 || !ph) return;
    plat_mutex_lock(&g_lock);
    if (p == 'p') {   // TASK-171: "b <ph> <reason> p <type>"; without a type an older list's entry (classified here, breaks_tick)
        unsigned rtype = 0;
        int typed = sscanf(line, "b %*x %*d p %u", &rtype) == 1;
        broken_add(ph, reason, typed ? rtype : 0, !typed);
    }
    else if (g_nblive < 32)
        g_blive[g_nblive].ph = ph, g_blive[g_nblive].reason = reason, g_blive[g_nblive].has_dir = p == 'c' && got == 6,
        memcpy(g_blive[g_nblive].dir, d, 12), g_nblive++;
    plat_mutex_unlock(&g_lock);
}
static size_t breaks_take_lines(char *out, size_t cap) {   // the send loops
    plat_mutex_lock(&g_lock);
    size_t n = g_nbout < cap ? g_nbout : 0;
    if (n) memcpy(out, g_bout, n), g_nbout = 0;
    plat_mutex_unlock(&g_lock);
    return n;
}
// Every staying break as lines (a new guest from the host; a (re)joining guest to the host).
static size_t breaks_list_lines(char *out, size_t cap) {
    size_t n = 0;
    plat_mutex_lock(&g_lock);
    for (int i = 0; i < g_nbroken && n + 40 < cap; i++)
        n += g_broken[i].rtype ? (size_t)snprintf(out + n, cap - n, "b %llx %d p %u\n", (unsigned long long)g_broken[i].ph, g_broken[i].reason, g_broken[i].rtype)
                               : (size_t)snprintf(out + n, cap - n, "b %llx %d p\n", (unsigned long long)g_broken[i].ph, g_broken[i].reason);   // TASK-171
    for (int i = 0; i < g_nkb && n + 96 < cap; i++)   // TASK-097: the keyless ones too (the receiver checks each once)
        n += (size_t)snprintf(out + n, cap - n, "b k %llx %d %d %.4f %.4f %.4f\n", (unsigned long long)g_kb[i].ph, g_kb[i].reason, g_kb[i].kind,
                              g_kb[i].dir[0], g_kb[i].dir[1], g_kb[i].dir[2]);
    plat_mutex_unlock(&g_lock);
    return n;
}
// TASK-171: entries that came without a reset type (an older list: the server's catch-up from before TASK-171, Saito's 191 staying
// breaks) get it from this game's key table; one that comes back (an ore deposit) is forgotten now, as a Blood Moon would have
// (Saito: today's list must not keep old ores broken), its key cleared here, and "b r <ph>" tells the server and the others. A
// staying one goes back out typed, so the server's line gets its type. Under g_lock (the game thread).
static void breaks_classify_locked(void) {
    uint64_t mgr = 0;
    int dropped = 0, typed = 0;
    for (int i = 0; i < g_nbroken; i++) {
        if (!g_broken[i].legacy || g_broken[i].rtype) continue;
        if (!mgr && !(mgr = b64_mgr())) return;   // not yet: they wait (not replayed meanwhile)
        uint32_t rt = b64_reset_type(mgr, g_broken[i].ph);
        uint64_t ph = g_broken[i].ph;
        if (coop_break_respawns(rt)) {
            if (g_nbout + 32 >= sizeof g_bout) return;   // the send buffer is full: next time
            broken_drop_locked(i--), dropped++;
            g_nbout += (size_t)snprintf(g_bout + g_nbout, sizeof g_bout - g_nbout, "b r %llx\n", (unsigned long long)ph);
            continue;
        }
        if (rt && g_nbout + 64 >= sizeof g_bout) return;
        g_broken[i].rtype = rt ? rt : COOP_RESET_NO_KEY, g_broken[i].legacy = 0, typed++;
        if (rt) break_stay_out(ph, g_broken[i].reason, rt);
    }
    if (dropped) unset_save();
    if (dropped || typed)
        rt_log("coop: breaks: an older list's staying breaks: %d forgotten (they come back: ore deposits and the like; TASK-171 repair), %d kept", dropped, typed);
}
// The game thread: apply the others' breaks to loaded twins, and decide our own breaks' persistence once they played out.
static void lumber_tick(Cpu *c, double t) {   // TASK-088 (from breaks_tick, the game thread)
    plat_mutex_lock(&g_lock);
    for (int k = 0; k < LUMBER_SEND_MAX; k++) {   // ours: the direction once final
        if (!g_lsend[k].ph) continue;
        uint32_t st = 0;
        uint64_t own = 0;
        float d[3];
        int alive = rd(g_lsend[k].lc + 0x18, &own, 8) && own == g_lsend[k].a && rd(g_lsend[k].lc + LUMBER_STATE, &st, 4);
        if (alive && st < 3 && t - g_lsend[k].at < 20) continue;
        if (alive && rd(g_lsend[k].lc + LUMBER_DIR, d, 12) && isfinite(d[0] + d[1] + d[2])) {
            break_line_dir_out(g_lsend[k].ph, g_lsend[k].reason, d);
            g_kb_dir[g_kb_dir_next].ph = g_lsend[k].ph, memcpy(g_kb_dir[g_kb_dir_next].d, d, 12), g_kb_dir_next = (g_kb_dir_next + 1) % 16;   // TASK-097
            rt_log("coop: breaks: our felled tree %016llx: cut direction %.2f %.2f %.2f to the others", (unsigned long long)g_lsend[k].ph, d[0], d[1], d[2]);
        } else
            break_line_out(g_lsend[k].ph, g_lsend[k].reason, 0);
        g_lsend[k].ph = 0;
    }
    plat_mutex_unlock(&g_lock);
    for (int k = 0; k < LUMBER_DRIVE_MAX; k++) {   // the others': this game's tree felled by its own update
        if (!g_ldrive[k].a) continue;
        uint64_t own = 0;
        uint32_t st = 0, calls = 0, as = 0;
        if (!rd(g_ldrive[k].lc + 0x18, &own, 8) || own != g_ldrive[k].a || !rd(g_ldrive[k].a + 0x24, &as, 4) || as >= 7 ||
            !rd(g_ldrive[k].lc + LUMBER_STATE, &st, 4) || st >= 3 || t > g_ldrive[k].until) {
            rt_log("coop: breaks: tree %016llx felled here (state %u)%s", (unsigned long long)g_ldrive[k].ph, st, t > g_ldrive[k].until ? ": gave up after 15 s" : "");
            for (int q = 0; q < 8; q++)
                if (g_kb_quiet[q] && g_kb_quiet[q] == g_ldrive[k].a) {   // TASK-097: a replay: its trunk goes (the chopper's logs come by the fallback)
                    plat_mutex_lock(&g_lock);
                    for (int j = 0; j < g_nkb_kids; j++) {
                        if (g_kb_kids[j].tree != g_ldrive[k].a) continue;
                        char kn[64] = "";
                        uint64_t kid = g_kb_kids[j].kid;
                        g_kb_kids[j--] = g_kb_kids[--g_nkb_kids];
                        if (actor_name(kid, kn) && strstr(kn, "_Trunk")) {
                            plat_mutex_unlock(&g_lock);
                            int del = actor_delete(c, kid);
                            rt_log("coop: breaks: replayed tree %016llx: its trunk %s %s", (unsigned long long)g_ldrive[k].ph, kn, del ? "deleted (no second set of logs)" : "could not be deleted");
                            plat_mutex_lock(&g_lock);
                        }
                    }
                    plat_mutex_unlock(&g_lock);
                    g_kb_quiet[q] = 0;
                }
            g_ldrive[k].a = 0;
            continue;
        }
        rd(g_ldrive[k].lc + 0x48, &calls, 4);
        if (calls != g_ldrive[k].calls) { g_ldrive[k].calls = calls; continue; }   // the game ran it this frame itself
        static float dt;
        dt = 1.0f / 30;
        rt_call(c, LUMBER_UPDATE, 2, g_ldrive[k].lc, (uint64_t)(uintptr_t)&dt);
        rd(g_ldrive[k].lc + 0x48, &g_ldrive[k].calls, 4);
    }
}
// TASK-137 (Fable coop/re/task137-mineral/FINDINGS.md): which death this game requests for another player's break. The request
// main+0x1b4b738 picks its procedure row by reason (the actor's DeathReasonProcedures table, $parent followed; row lookup
// main+0x1b4c180(deathComp, reason)). Cause of the ore deposits that never vanished in the other games (U-031 play, 2026-12-01: four
// Obj_Mineral_D_01 re-requested ~30 times each): a deposit's LifeDepleted row (DeathParam Item_Ore_I) has IsWaitForSignal, and the
// signal comes only from its own AI when its own life reaches 0 (Obj_Mineral.root, ExecuteDeathSignalDeathProcedure 0x227d3dc), which
// never happens in a game that did not hit it: the death stayed parked. So:
//  - the sender's reason when its row neither waits nor (for a mining node, whose ores the miner shares as pouch copies, Saito
//    2026-12-02) drops;
//  - else Melt (18), when the actor's Melt row is a RequestDelete that neither waits, drops nor is ignored: the game's own removal
//    with the same death effect (Death_Disappear for every reason above 15) and the same "gone until it respawns" record
//    (0x195321c, IsSetRespawnFlagToFalse) as a mined deposit, without the drop. Covers every placed thing whose death waits for its
//    own AI (deposits; also light blooms / floating water, the same cause), and the AsbObj rock pieces (Default table, drops);
//  - else (no such row): not requested (-1), said in the log.
// Obj_Mineral_B_02 (one event deposit: AlwaysRespawn, its own OneHit AI) is left to its event.
#define DEATH_ROW 0x7001b4c180ull
#define CELL_PROC 0x7001b4f9dcull        // DeathProcedure (u32: 2 RequestDelete, 3 RequestFadeOutDelete)
#define CELL_DROP 0x7001b4febcull        // IsDropItem
#define CELL_IGNORE 0x7001b4f910ull      // IsIgnoreThisDeathReason
#define CELL_WAIT 0x7001b4fa4cull        // IsWaitForSignal
#define CELL_RESPAWN 0x7001b260e0ull     // IsSetRespawnFlagToFalse
#define CELL_GMD_RESPAWN 0x7001b26150ull // IsSetGmdRespawnFlagToFalse
#define SET_RESPAWN_FALSE 0x700195321cull   // (actor, gmd): the placement's "gone until it respawns" record
static int cell_flag(Cpu *c, uint64_t cell, uint64_t getter) {   // the getters return a pointer to the value (the parent's if unset)
    uint64_t p = cell ? rt_call(c, getter, 1, cell) : 0;
    uint8_t v = 0;
    return p && rd(p, &v, 1) ? v : 0;
}
int coop_mining_kind(const char *name);   // coop_drops.c: 1 an ore deposit, 2 an ore boulder, 0 neither
static int break_reason_here(Cpu *c, uint64_t a, uint64_t dc, int reason, const char **how) {
    char nm[48] = "";
    actor_name(a, nm);
    uint64_t cs = rt_call(c, DEATH_ROW, 2, dc, (uint64_t)reason);
    int wait = cell_flag(c, cs, CELL_WAIT), drop = cell_flag(c, cs, CELL_DROP), mining = coop_mining_kind(nm);
    if (cs && !wait && !(drop && mining)) return reason;
    if (!strcmp(nm, "Obj_Mineral_B_02")) { *how = "an event deposit (Obj_Mineral_B_02): left to its event"; return -1; }
    uint64_t cm = rt_call(c, DEATH_ROW, 2, dc, (uint64_t)DR_MELT), pp = cm ? rt_call(c, CELL_PROC, 1, cm) : 0;
    uint32_t proc = 0;
    if (!cm || !pp || !rd(pp, &proc, 4) || (proc & ~1u) != 2 || cell_flag(c, cm, CELL_IGNORE) || cell_flag(c, cm, CELL_WAIT) ||
        cell_flag(c, cm, CELL_DROP)) {
        *how = "its death row would wait or drop here, and it has no Melt row that removes it without either";
        return -1;
    }
    *how = wait ? "its own death waits for its AI's signal, which never comes here: removed the Melt way (no drop)"
                : "the miner keeps the ores (the others get pouch copies): removed the Melt way (no drop)";
    return DR_MELT;
}
// A copy that is loaded but not running (state != 4) is deleted by the request at once, without the respawn record (Fable 1.6):
// set the record first, as the full death would (the same call; it only sets a bit and writes the same record again).
static void break_respawn_flag(Cpu *c, uint64_t a, uint64_t dc, int reason) {
    uint32_t st = 0;
    if (!rd(a + 0x24, &st, 4) || st == 4) return;
    uint64_t cell = rt_call(c, DEATH_ROW, 2, dc, (uint64_t)reason);
    if (cell && cell_flag(c, cell, CELL_RESPAWN)) rt_call(c, SET_RESPAWN_FALSE, 2, a, (uint64_t)cell_flag(c, cell, CELL_GMD_RESPAWN));
}
// TASK-164: the staying breaks due a check, by placement (open addressing over g_broken's indexes) for one actor walk.
#define BW_SLOTS 1024   // 2 x BROKEN_MAX
typedef struct { int16_t slot[BW_SLOTS]; uint64_t a[BROKEN_MAX]; int n; } BrokenWalk;
static int broken_walk_cb(uint64_t a, const char *name, void *ctx) {
    (void)name;
    BrokenWalk *bw = ctx;
    uint64_t ph = placement_hash(a);
    if (!ph) return 0;
    for (unsigned h = (unsigned)(ph ^ ph >> 29) & (BW_SLOTS - 1); bw->slot[h] >= 0; h = (h + 1) & (BW_SLOTS - 1))
        if (g_broken[bw->slot[h]].ph == ph) {
            if (!bw->a[bw->slot[h]]) bw->a[bw->slot[h]] = a;   // newest first, as by_hash's first match
            break;
        }
    return 0;
}
static void breaks_tick(Cpu *c, double t) {
    if (!g_role || !breaks_on()) return;
    lumber_tick(c, t);
    struct { uint64_t a, life; int reason, has_dir, kind, quiet; uint64_t ph; float dir[3]; } go[48];
    int ngo = 0;
    plat_mutex_lock(&g_lock);
    for (int i = 0; i < g_nblive && ngo < 48; i++) {   // live: only if loaded now
        ByHash bh = {g_blive[i].ph};
        uint64_t a = sp_known(g_blive[i].ph) ? sp_actor(g_blive[i].ph) : each_actor(by_hash, &bh), comps = 0, life = 0;   // made during play: by key
        if (a && rd(a + 0x228, &comps, 8) && comps && rd(comps + LIFE_COMP_AT, &life, 8) && life)
            go[ngo].a = a, go[ngo].life = life, go[ngo].reason = g_blive[i].reason, go[ngo].ph = g_blive[i].ph, go[ngo].kind = 0, go[ngo].quiet = 0,
            go[ngo].has_dir = g_blive[i].has_dir, memcpy(go[ngo].dir, g_blive[i].dir, 12), ngo++;
    }
    g_nblive = 0;
    static double next;
    if (t >= next) {
        next = t + 0.5;
        // staying: whenever its twin is loaded and alive (applied at most every 3 s). TASK-164: one actor walk for the whole list
        // (it was a full walk per entry, every 0.5 s: the list only grows, to BROKEN_MAX, and a joiner gets the group's whole list;
        // 2.8 ms each time with 499 actors in the t161 log, the top co-op part of every stutter line).
        breaks_classify_locked();   // TASK-171: an older list's entries: a respawning one is forgotten, not replayed
        static BrokenWalk bw;
        bw.n = 0, memset(bw.slot, 0xff, sizeof bw.slot);
        for (int i = 0; i < g_nbroken; i++)
            if (t - g_broken[i].applied_at >= 3 && !(g_broken[i].legacy && !g_broken[i].rtype)) {
                unsigned h = (unsigned)(g_broken[i].ph ^ g_broken[i].ph >> 29) & (BW_SLOTS - 1);
                while (bw.slot[h] >= 0) h = (h + 1) & (BW_SLOTS - 1);
                bw.slot[h] = (int16_t)i, bw.a[i] = 0, bw.n++;
            }
        if (bw.n) each_actor(broken_walk_cb, &bw);
        for (int i = 0; bw.n && i < g_nbroken && ngo < 48; i++) {
            if (t - g_broken[i].applied_at < 3 || (g_broken[i].legacy && !g_broken[i].rtype)) continue;
            uint64_t a = bw.a[i], comps = 0, life = 0;
            int lv = a ? life_get(a) : 0;
            uint32_t ast = 0;   // TASK-137: a thing with no Life (a boulder) is "alive" while it is loaded and running (state 4)
            if (a && lv < 0 && rd(a + 0x24, &ast, 4) && ast == 4) lv = 1;
            if (a && lv > 0 && rd(a + 0x228, &comps, 8) && comps && rd(comps + LIFE_COMP_AT, &life, 8) && life)
                go[ngo].a = a, go[ngo].life = life, go[ngo].reason = g_broken[i].reason, go[ngo].ph = g_broken[i].ph, go[ngo].has_dir = 0, go[ngo].kind = 0, go[ngo].quiet = 0, ngo++,
                g_broken[i].applied_at = t;
        }
        for (int k = 0; k < BREAK_WATCH; k++) {   // our own breaks: played out? then the game's key says whether it stays broken
            if (!g_bwatch[k].ph) continue;
            ByHash bh = {g_bwatch[k].ph};
            if (each_actor(by_hash, &bh) && t - g_bwatch[k].at < 30) continue;   // still dying here
            go[ngo].a = 0, go[ngo].ph = g_bwatch[k].ph, go[ngo].reason = g_bwatch[k].reason, go[ngo].life = 1, go[ngo].kind = g_bwatch[k].kind, go[ngo].quiet = 0, ngo++;   // a key check
            g_bwatch[k].ph = 0;
        }
    }
    if (kb_on()) {   // TASK-097
        for (int i = 0; i < ngo; i++) {   // felled this frame by a live or staying line: broken here, not replayed on top
            int j = go[i].a ? kb_find(go[i].ph) : -1;
            if (j >= 0) g_kb[j].here = 1, g_kb[j].check = 0;
        }
        for (int i = 0; i < g_nkb_regrown; i++) {   // grew back here: forgotten by every game
            int j = kb_find(g_kb_regrown[i]);
            if (j < 0) continue;
            kb_drop(j);
            if (g_nbout + 32 < sizeof g_bout) g_nbout += (size_t)snprintf(g_bout + g_nbout, sizeof g_bout - g_nbout, "b g %llx\n", (unsigned long long)g_kb_regrown[i]);
            rt_log("coop: breaks: keyless %016llx grew back here: forgotten, to the others", (unsigned long long)g_kb_regrown[i]);
        }
        g_nkb_regrown = 0;
        for (int i = 0; i < g_nkb_load && ngo < 48; i++) {   // made here while listed: replayed once live
            uint64_t a = g_kb_load[i].a, rec = 0, comps = 0, life = 0;
            uint32_t st = 0;
            int j = kb_find(g_kb_load[i].ph);
            if (j < 0 || g_kb[j].here || t - g_kb_load[i].at > 20) { g_kb_load[i--] = g_kb_load[--g_nkb_load]; continue; }   // done, or never came live
            if (!rd(a + 0x24, &st, 4) || st != 4 || !rd(a + 0x370, &rec, 8) || rec != g_kb_load[i].rec) continue;   // not live yet
            if (rd(a + 0x228, &comps, 8) && comps) rd(comps + LIFE_COMP_AT, &life, 8);
            go[ngo].a = a, go[ngo].life = life, go[ngo].reason = g_kb[j].reason, go[ngo].ph = g_kb[j].ph, go[ngo].has_dir = 1, go[ngo].kind = g_kb[j].kind,
            go[ngo].quiet = 1, memcpy(go[ngo].dir, g_kb[j].dir, 12), ngo++;
            g_kb[j].here = 1;
            g_kb_load[i--] = g_kb_load[--g_nkb_load];
        }
        static double next_check;
        if (t >= next_check) {   // entries a joiner (or a late line) got: once against the world loaded already
            next_check = t + 0.5;
            for (int j = 0; j < g_nkb && ngo < 48; j++) {
                if (!g_kb[j].check) continue;
                g_kb[j].check = 0;
                if (g_kb[j].here || brecv_has(g_kb[j].ph)) { g_kb[j].here = 1; continue; }   // already broken here by a line
                ByHash bh = {g_kb[j].ph};
                uint64_t a = each_actor(by_hash, &bh), comps = 0, life = 0;
                uint32_t st = 0;
                if (!a || !rd(a + 0x24, &st, 4) || st != 4) continue;   // not loaded here: the create hook replays it when it is
                if (rd(a + 0x228, &comps, 8) && comps) rd(comps + LIFE_COMP_AT, &life, 8);
                go[ngo].a = a, go[ngo].life = life, go[ngo].reason = g_kb[j].reason, go[ngo].ph = g_kb[j].ph, go[ngo].has_dir = 1, go[ngo].kind = g_kb[j].kind,
                go[ngo].quiet = 1, memcpy(go[ngo].dir, g_kb[j].dir, 12), ngo++;
                g_kb[j].here = 1;
            }
        }
    }
    for (int i = 0; i < ngo; i++)   // TASK-169: a twin that is local here (in an active single-player area) is not broken from here
        if (go[i].a && solo_actor_why(go[i].a, "(another game's break)")) go[i--] = go[--ngo];
    for (int i = 0; i < ngo; i++)
        if (go[i].a) {
            g_brecv[g_nbrecv] = go[i].ph, g_nbrecv = (g_nbrecv + 1) % 64;   // ours to request: not sent back
            int j = kb_find(go[i].ph);   // TASK-097: broken here now, by any path (kb1: a live line held for the guest's connect and
            if (j >= 0) g_kb[j].here = 1, g_kb[j].check = 0;   // the join list's entry arrived together: no second fell)
        }
    plat_mutex_unlock(&g_lock);
    for (int i = 0; i < ngo; i++) {
        if (!go[i].a) {   // the key check of our own break (game call: outside g_lock)
            static uint8_t v;
            uint64_t mgr = 0, m1 = 0;
            int set = rd(0x7000000000ull + 0x395dff0, &m1, 8) && m1 && rd(m1, &mgr, 8) && mgr && (v = 0, rt_call(c, 0x7002ab6c98ull, 3, mgr, (uint64_t)(uintptr_t)&v, go[i].ph) & 1) && v;
            plat_mutex_lock(&g_lock);
            uint32_t rtype = set ? b64_reset_type(mgr, go[i].ph) : 0;   // TASK-171: sent with it (the server's Blood Moon)
            if (set) broken_add(go[i].ph, go[i].reason, rtype, 0), break_stay_out(go[i].ph, go[i].reason, rtype);
            else if (go[i].kind && kb_on()) {   // TASK-097: keyless, a tree or a burnt thing: kept for a player who arrives later
                float d[3] = {0, 0, 1};
                for (int k = 0; k < 16; k++) if (g_kb_dir[k].ph == go[i].ph) memcpy(d, g_kb_dir[k].d, 12);
                kb_put(go[i].ph, go[i].reason, go[i].kind, d, 1, 0);
                if (g_nbout + 96 < sizeof g_bout)
                    g_nbout += (size_t)snprintf(g_bout + g_nbout, sizeof g_bout - g_nbout, "b k %llx %d %d %.4f %.4f %.4f\n", (unsigned long long)go[i].ph,
                                                go[i].reason, go[i].kind, d[0], d[1], d[2]);
                rt_log("coop: breaks: keyless %s %016llx kept for players who arrive later (to the others)", go[i].kind == 1 ? "tree" : "burnt thing",
                       (unsigned long long)go[i].ph);
            }
            plat_mutex_unlock(&g_lock);
            rt_log("coop: breaks: placement %016llx played out here: %s (key reset type %u)", (unsigned long long)go[i].ph,
                   set ? "its key is set (it stays broken until a Blood Moon if the game brings it back): kept for every game" : "no key (it comes back on a load): the live break only",
                   rtype);
            continue;
        }
        static int fell_on = -1;   // test switch TOTK_COOP_TREE_FELL=0: the plain death request as before (to test the fallback with trees)
        if (fell_on < 0) { const char *e = cfg_get("TOTK_COOP_TREE_FELL"); fell_on = !(e && *e == '0'); }
        uint64_t lc = fell_on ? lumbered_of(go[i].a) : 0;
        if (lc) {   // TASK-088: a standing lumberjack tree: felled by its own update (trunk, stump, then its death), in the chopper's direction
            float d[3] = {0, 0, 1};
            if (go[i].has_dir) memcpy(d, go[i].dir, 12);
            uint32_t fl = 0;
            wr(lc + LUMBER_DIR, d, 12);
            if (rd(lc + LUMBER_FLAGS, &fl, 4)) fl |= LUMBER_FORCE_FELL, wr(lc + LUMBER_FLAGS, &fl, 4);
            int k = 0;
            while (k < LUMBER_DRIVE_MAX && g_ldrive[k].a && g_ldrive[k].a != go[i].a) k++;
            if (k < LUMBER_DRIVE_MAX) {
                g_ldrive[k].ph = go[i].ph, g_ldrive[k].a = go[i].a, g_ldrive[k].lc = lc, g_ldrive[k].until = t + 15;
                if (!rd(lc + 0x48, &g_ldrive[k].calls, 4)) g_ldrive[k].calls = 0;
            }
            if (go[i].quiet) {   // TASK-097: a replay for a late arrival: its trunk is deleted at state 3 (lumber_tick)
                int q = 0;
                while (q < 8 && g_kb_quiet[q]) q++;
                if (q < 8) g_kb_quiet[q] = go[i].a;
                rt_log("coop: breaks: keyless tree %016llx broken in another game before this game had it loaded: felled here now", (unsigned long long)go[i].ph);
            }
            rt_log("coop: breaks: placement %016llx (a lumberjack tree) felled by another player: felled here too, cut direction %.2f %.2f %.2f%s",
                   (unsigned long long)go[i].ph, d[0], d[1], d[2], go[i].has_dir ? "" : " (none sent: a staying break)");
            continue;
        }
        if (go[i].quiet && go[i].kind == 1) {   // TASK-097: a listed tree that isn't standing here (already felling): left to its own fell
            rt_log("coop: breaks: keyless tree %016llx: already falling here, left as it is", (unsigned long long)go[i].ph);
            continue;
        }
        if (go[i].quiet) {   // TASK-097: a keyless burnt thing: gone silently, no loot or effects
            int del = actor_delete(c, go[i].a);
            rt_log("coop: breaks: keyless %016llx broken in another game before this game had it loaded: %s", (unsigned long long)go[i].ph,
                   del ? "removed here now" : "could not be removed");
            continue;
        }
        const char *how = NULL;   // TASK-137: the death row this game uses for it (break_reason_here)
        int r = break_reason_here(c, go[i].a, go[i].life, go[i].reason, &how);
        if (r < 0) {
            rt_log("coop: breaks: placement %016llx broken by another player: not broken here: %s", (unsigned long long)go[i].ph, how);
            continue;
        }
        break_respawn_flag(c, go[i].a, go[i].life, r);
        uint64_t ok = rt_call(c, DEATH_REQUEST, 4, go[i].life, (uint64_t)r, (uint64_t)0, (uint64_t)0);
        if (r == go[i].reason)
            rt_log("coop: breaks: placement %016llx broken by another player: broken here too (reason %d)", (unsigned long long)go[i].ph, go[i].reason);
        else
            rt_log("coop: breaks: placement %016llx broken by another player (reason %d): %s (reason %d)%s", (unsigned long long)go[i].ph,
                   go[i].reason, how, r, ok & 1 ? "" : "; the game refused the request");
    }
}
// PROP-010 (Saito 2026-11-29): a part fused to this game's Link's weapon or shield that triggers (a bomb on a shield going off at a
// guard or a shield surf, a fruit bursting on a hit: Fable, death reason 1 AttachmentUseEffect, or 8/9/11/16/19) goes to the others
// ("i f <me> <0 weapon|1 shield> <name> <reason>"), whose copy of this player gets the same death request on its own fused part
// (peer_actors_tick), so it triggers there the vanilla way and the copy's equipment loses it.
static struct { int author, slot, reason; char name[40]; } g_fburst[8];
static int g_nfburst;
// An EquipmentUser's piece in a dynamic slot (0 weapon, 3 bow, 4 shield): eu+0x20+0x18*slot, holder +8, the holder's actor at
// +0x40 when its id at +0x48 matches the slot's +0x10. 0: none.
static uint64_t eu_dyn_piece(uint64_t eu, int slot) {
    uint64_t e = eu + 0x20 + 0x18 * (uint64_t)slot, holder = 0, a = 0;
    uint32_t id = 0, hid = 1;
    if (!eu || !rd64(e + 8, &holder) || !plausible(holder) || !rd(e + 0x10, &id, 4) || !rd(holder + 0x48, &hid, 4) || id != hid ||
        !rd64(holder + 0x40, &a) || !plausible(a)) return 0;
    return a;
}
// Any part fused to Link's weapon or shield that is used up (it triggered: a bomb flower, puff flower, dazzlefruit, fruit, jelly,
// muddle bud ...: Saito, 2026-11-29: "any fuse attached to a shield that has a trigger"): every death of that part except unfusing
// (12), being picked up (7) or the abyss (13). The part = the engine link at the piece's equipment component +0xb0 (as rod shots),
// the piece = his EquipmentUser dynamic slot 0 / 4. No names, no search.
static void fused_died(uint64_t actor, int reason) {
    if (reason == 7 || reason == 12 || reason == 13) return;
    uint64_t pl = player_actor(), comps = 0, eu = 0;
    if (!pl || !rd64(pl + 0x228, &comps) || !plausible(comps) || !rd64(comps + 0x230, &eu) || !plausible(eu)) return;
    static const int dyn[2] = {0, 4};
    for (int s = 0; s < 2; s++) {
        uint64_t piece = eu_dyn_piece(eu, dyn[s]);
        if (!piece || weapon_fused_part(piece) != actor) continue;
        char nm[48] = "";
        actor_name(actor, nm);
        plat_mutex_lock(&g_lock);
        item_line("i f %d %x %s %d\n", my_id(), s, nm[0] ? nm : "?", reason);
        plat_mutex_unlock(&g_lock);
        rt_log("coop: items: Link's fused %s on his %s triggered (death reason %d): to the others", nm, s ? "shield" : "weapon", reason);
        return;
    }
}
// TASK-164 probe (test switch, env only: TOTK_COOP_PROBE_CAUSE=1; log only, nothing changes): what the game keeps about who caused a
// death, read at the death hook for Fable's t164/fable-C-break-cause.md. Damage calculator L = [comps+0x2f8]: the attacker block at
// L+0x1b8 (+0 actor link, +0x80 valid flags, +0x9e attacker affiliation, +0xa0 last-user affiliation; 0xc none) and the "last attacker"
// one at L+0x1170; u8 [L+0x1798] bit 0 = QueryGetLastInternalDamageIsDamagedFromPlayer. Chemical C = [comps+0x180]: the inherited root
// owner id u32 [C+0x154] (+0x130 link, +0x158 byte). Per line also Link's actor and his link id for comparison.
static void cause_probe(uint64_t actor, int reason) {
    static int on = -1, n;
    if (on < 0) { const char *e = getenv("TOTK_COOP_PROBE_CAUSE"); on = e && *e == '1'; }
    if (!on || n >= 400) return;
    uint64_t comps = 0, L = 0, C = 0, bsa = 0;
    if (!rd(actor + 0x228, &comps, 8) || !plausible(comps)) return;
    rd(comps + LIFE_COMP, &L, 8), rd(comps + 0x180, &C, 8), rd(comps + 0x158, &bsa, 8);
    char nm[48] = "", an[48] = "", an2[48] = "", cn[48] = "";
    actor_name(actor, nm);
    uint64_t a1 = 0, a2 = 0, ca = 0, pl = player_actor();
    uint32_t f1 = 0, f2 = 0, cid = 0, did1 = 0, plid = 0;
    uint16_t af1 = 0, lu1 = 0, af2 = 0, lu2 = 0;
    uint8_t ext = 0, cb = 0;
    uint64_t d1 = 0;
    if (plausible(L)) {
        a1 = link_actor(L + 0x1b8), a2 = link_actor(L + 0x1170);
        rd(L + 0x1b8 + 0x80, &f1, 4), rd(L + 0x1b8 + 0x9e, &af1, 2), rd(L + 0x1b8 + 0xa0, &lu1, 2);
        rd(L + 0x1170 + 0x80, &f2, 4), rd(L + 0x1170 + 0x9e, &af2, 2), rd(L + 0x1170 + 0xa0, &lu2, 2);
        rd(L + 0x1798, &ext, 1);
        if (rd64(L + 0x1b8 + 8, &d1) && plausible(d1)) rd(d1 + 0x48, &did1, 4);
    }
    if (plausible(C)) rd(C + 0x154, &cid, 4), rd(C + 0x158, &cb, 1), ca = link_actor(C + 0x130);
    if (a1) actor_name(a1, an);
    if (a2) actor_name(a2, an2);
    if (ca) actor_name(ca, cn);
    if (pl) rd(pl + 0x18, &plid, 4);   // a guess at an id field, compared with root
    n++;
    rt_log("coop: cause probe: %s %016llx reason %d ai %d | L %#llx hit %s(%#llx id %#x) fl %#x aff %u lu %u | last %s fl %#x aff %u lu %u | "
           "fromplayer %u | C %#llx root %#x src %s byte %u | Link %#llx [+0x18] %#x",
           nm, (unsigned long long)placement_hash(actor), reason, bsa != 0, (unsigned long long)L, an, (unsigned long long)a1, did1, f1, af1, lu1,
           an2, f2, af2, lu2, ext & 1, (unsigned long long)C, cid, cn, cb, (unsigned long long)pl, plid);
}
static void sp_died(uint64_t actor);   // coop_spawn.inc: an enemy's/NPC's/animal's death accepted (its death drops are paired)
static void p2_died(uint64_t actor, int reason);   // coop_phys2.inc (TASK-164): a thing v2 owns or follows died here
void coop_item_died(uint64_t life, int reason) {
    if (!g_role || !life || reason < 0 || reason > 31) return;
    uint64_t actor = 0;
    if (!rd(life + 0x18, &actor, 8) || !actor) return;
    cause_probe(actor, reason);         // TASK-164 probe (TOTK_COOP_PROBE_CAUSE=1 only)
    sp_died(actor);
    break_noted(actor, life, reason);   // TASK-058: a placed breakable broken here
    p2_died(actor, reason);             // TASK-164: v2's owner sends the end, a follower ends (and waits for the next life)
    fused_died(actor, reason);          // PROP-010: Link's fused part triggered
    plat_mutex_lock(&g_lock);
    if (items_on()) {   // TASK-134 (Fable h8): our shot arrow's fused material fired its effect
        uint64_t arrow = 0;
        int i = 0;
        for (; i < 16 && !arrow; i++) if (g_shot_mat[i].mat == actor) arrow = g_shot_mat[i].arrow;
        uint64_t acomps = 0, att = 0, owner = 0;
        uint32_t af = 0;
        if (!arrow && rd64(actor + 0x228, &acomps) && plausible(acomps) && rd64(acomps + 0x120, &att) && plausible(att) &&
            rd(att + 0x428, &af, 4) && (af & 2) && (owner = link_actor(att + 0x2f0)) && own_item_slot(owner) >= 0 &&
            g_iown[own_item_slot(owner)].projectile == 2)
            arrow = owner;
        if (arrow) {
            float p[3] = {0, 0, 0};
            char mn[48] = "";
            rd(actor + POS_AT, p, 12), actor_name(actor, mn);
            int fire = reason != 7 && reason != 12 && reason != 13;
            if (fire) item_line("i e %d %llx %.3f %.3f %.3f %d\n", my_id(), (unsigned long long)arrow, p[0], p[1], p[2], reason);
            for (int q = 0; q < 16; q++) if (g_shot_mat[q].mat == actor) g_shot_mat[q].mat = g_shot_mat[q].arrow = 0;
            static int said;
            if (said < 40) said++, rt_log("coop: items: our arrow %#llx's %s died (reason %d) at %.1f %.1f %.1f: %s", (unsigned long long)arrow,
                                          mn, reason, p[0], p[1], p[2], fire ? "its burst to the others" : "no burst (not sent)");
            plat_mutex_unlock(&g_lock);
            return;
        }
    }
    int k = items_on() ? own_item_slot(actor) : -1;
    int burst = (0x90b00u >> reason & 1) || (k >= 0 && g_iown[k].projectile == 1 && reason != 6 && reason != 7 && reason != 13);
    if (!burst) { plat_mutex_unlock(&g_lock); return; }
    if (k >= 0 && !g_iown[k].burst_sent) {
        float p[3];
        if (rd(actor + POS_AT, p, 12)) memcpy(g_iown[k].pos, p, 12);
        item_line("i e %d %llx %.3f %.3f %.3f %d\n", my_id(), (unsigned long long)actor, g_iown[k].pos[0], g_iown[k].pos[1], g_iown[k].pos[2],
                  reason);
        g_iown[k].burst_sent = 1;
        rt_log("coop: items: our %s burst (death reason %d) at %.1f %.1f %.1f: to the others", g_iown[k].name, reason, g_iown[k].pos[0],
               g_iown[k].pos[1], g_iown[k].pos[2]);
    }
    plat_mutex_unlock(&g_lock);
}
static uint64_t g_bud_del[8];   // lights our display copies' seeds planted: deleted by items_tick (their owner's comes as a line)
static int g_nbud_del;
void coop_item_bloom(uint64_t seed, uint64_t arg, uint64_t bud) {
    if (!g_role || !items_on() || !seed) return;
    plat_mutex_lock(&g_lock);
    int k = display_copy_slot(seed);
    if (k >= 0) {
        char bn[48] = "";
        if (bud && actor_name(bud, bn) && !strncmp(bn, "LightBallBud_", 13) && g_nbud_del < 8) g_bud_del[g_nbud_del++] = bud;
        rt_log("coop: items: %s (player %d's display copy) landed and made %s %#llx here: deleted (its owner's light comes as a line)",
               g_icopy[k].name, g_icopy[k].author, bn[0] ? bn : "?", (unsigned long long)bud);
    } else if ((k = own_item_slot(seed)) >= 0) {
        float p[3], r[9];
        char bud[48];
        const char *u = strstr(g_iown[k].name, "LightBall_");
        if (u && rd(arg, p, 12) && rd(arg + 0xc, r, 36)) {
            snprintf(bud, sizeof bud, "LightBallBud_%s", u + 10);
            char *cut = strstr(bud, "_NoReaction");
            if (cut) *cut = 0;
            item_line("i b %d %llx %s %.3f %.3f %.3f %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f\n", my_id(), (unsigned long long)seed, bud,
                      p[0], p[1], p[2], r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7], r[8]);
            rt_log("coop: items: our %s planted a light (%s) at %.1f %.1f %.1f: to the others", g_iown[k].name, bud, p[0], p[1], p[2]);
        }
    }
    plat_mutex_unlock(&g_lock);
}
static void item_line(const char *fmt, ...) {   // under g_lock
    char line[320];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (n > 0 && n < (int)sizeof line) obj_out_put(line, n);
}
// The game's pick-up of a display copy (or of our own item while it is granted to another): refused, sent as a claim.
// Called from coop_hooks.c host_item_pickup at the four call sites (TASK-056): 0x1b2837c / 0x1d33c7c `bl 0x1bd9f24`
// (route 0), 0x42afb0 / 0x1bda188 `bl 0x1bd80b8` (route 1). Returns 1 to refuse.
int coop_item_pickup(Cpu *c, uint64_t comp, int route) {
    (void)c;
    if (!g_role || !comp) return 0;
    uint64_t a = 0;
    if (!rd(comp + 0x18, &a, 8) || !a) return 0;
    if (!items_on()) return peer_gear(a);   // TASK-174: the figures' gear is never loot, item sharing on or off
    int refuse = 0;
    plat_mutex_lock(&g_lock);
    int k = display_copy_slot(a);
    if (k >= 0) {
        CopyItem *ci = &g_icopy[k];
        if (ci->state == 2) refuse = 0;   // our own granted pick-up (items_tick calls the game's pick-up directly; not expected here)
        else {
            refuse = 1;
            double t = now_s();
            if (ci->state == 0 || t - ci->claim_at > 1.0) {
                ci->state = 1, ci->claim_at = t, ci->route = route;
                item_line("i c %d %llx %d\n", ci->author, (unsigned long long)ci->id, my_id());
                static int said;
                if (said++ < 40) rt_log("coop: items: %s (player %d's) picked up here: claimed from its owner", ci->name, ci->author);
            }
        }
    } else if ((k = own_item_slot(a)) >= 0 && g_iown[k].claimed_by >= 0) {
        refuse = 1;   // granted to another player: theirs now unless the grant runs out
        static int said;
        if (said++ < 20) rt_log("coop: items: %s is granted to player %d: not picked up here", g_iown[k].name, g_iown[k].claimed_by);
    }
    plat_mutex_unlock(&g_lock);
    if (!refuse && peer_gear(a)) {   // TASK-131: a piece the other player's figure wears (its weapon, shield, bow or a fused part): never loot
        refuse = 1;
        char nm[48] = "";
        actor_name(a, nm);
        static int said;
        if (said++ < 20) rt_log("coop: items: %s %#llx is another player's figure's gear: not picked up", nm[0] ? nm : "?", (unsigned long long)a);
    }
    return refuse;
}
// TASK-131: main+0x1b28320 (coop_hooks.c host_fuse_request), the target taking Link's fuse request. Returns 1 to refuse (the game's own
// refusal: the request is dropped). A display copy of another player's item goes to its owner first, as a pick-up does
// (item-sharing.md rules 2-4): claimed ("i c"), the fuse redone on the grant (items_tick, route 2), so one item is fused or picked up once.
// Our own item granted to another player, and the other player's figure's gear, are refused.
int coop_fuse_request(uint64_t att, uint64_t link) {
    if (!g_role || !att) return 0;
    uint64_t a = 0;
    if (!rd(att + 0x18, &a, 8) || !a) return 0;
    if (!items_on()) return peer_gear(a);   // TASK-174: the figures' gear, item sharing on or off
    int refuse = 0;
    plat_mutex_lock(&g_lock);
    int k = display_copy_slot(a);
    if (k >= 0) {
        CopyItem *ci = &g_icopy[k];
        if (ci->state != 2) {
            refuse = 1;
            double t = now_s();
            if (ci->state == 0 || t - ci->claim_at > 1.0) {
                ci->state = 1, ci->claim_at = t, ci->route = 2;
                if (!link || !rd(link, ci->fuse_link, sizeof ci->fuse_link)) memset(ci->fuse_link, 0, sizeof ci->fuse_link);
                item_line("i c %d %llx %d\n", ci->author, (unsigned long long)ci->id, my_id());
                static int said;
                if (said++ < 40) rt_log("coop: items: %s (player %d's) fused here: claimed from its owner first", ci->name, ci->author);
            }
        }
    } else if ((k = own_item_slot(a)) >= 0 && g_iown[k].claimed_by >= 0) {
        refuse = 1;
        static int said;
        if (said++ < 20) rt_log("coop: items: %s is granted to player %d: not fused here", g_iown[k].name, g_iown[k].claimed_by);
    }
    plat_mutex_unlock(&g_lock);
    if (!refuse && peer_gear(a)) {
        refuse = 1;
        static int said;
        if (said++ < 20) rt_log("coop: items: %#llx is another player's figure's gear: not fused", (unsigned long long)a);
    }
    return refuse;
}
// TASK-131: main+0x475c78 (coop_hooks.c host_fuse_commit), after attachTo: a thing lying in this world is now a weapon's/shield's fused
// part (the same actor). Our shared item: items_tick sees it fused (fused_attached) and sends "gone". A display copy still listed here
// (Link's fuse of a copy is refused until granted, and the grant forgets it: so only an enemy here fusing it): no longer a copy,
// forgotten (never deleted by its owner's "gone"); its owner keeps the original. A placed thing this game's Link fused:
// removed in every other world the TASK-097 way (a keyless entry, kind 3 "fused": a loaded twin is deleted silently, one loaded later
// is deleted when it is made, a Blood Moon clears the list; if this game makes it again, "b g" forgets it everywhere).
void coop_fuse_commit(Cpu *c, uint64_t att, uint64_t weapon) {
    (void)c;
    uint32_t st = 0;
    uint64_t a = 0;
    if (!g_role || !att || !rd(att + ATT_STATE_AT, &st, 4) || st != ATT_ATTACHED || !rd(att + 0x18, &a, 8) || !a) return;
    char nm[48] = "", wn[48] = "";
    actor_name(a, nm);
    if (weapon) actor_name(weapon, wn);
    uint64_t pl = player_actor(), comps = 0, eu = 0;
    int link_fused = pl && weapon && rd64(pl + 0x228, &comps) && plausible(comps) && rd64(comps + 0x230, &eu) && plausible(eu) &&
                     (eu_dyn_piece(eu, 0) == weapon || eu_dyn_piece(eu, 4) == weapon);
    uint64_t ph = placement_hash(a);
    static int said;
    if (said++ < 40) rt_log("coop: items: %s %#llx fused to %s (%s)%s", nm[0] ? nm : "?", (unsigned long long)a, wn[0] ? wn : "?",
                            link_fused ? "Link's" : "not Link's", ph ? " (a placed thing)" : "");
    plat_mutex_lock(&g_lock);
    int k = items_on() ? display_copy_slot(a) : -1;
    if (k >= 0) {
        rt_log("coop: items: %s (player %d's display copy) is a fused part here now: forgotten as a copy", g_icopy[k].name, g_icopy[k].author);
        memset(&g_icopy[k], 0, sizeof g_icopy[k]);
    }
    if (link_fused && ph && breaks_on() && kb_on()) {
        float d[3] = {0, 0, 1};
        kb_put(ph, 0, 3, d, 1, 0);
        if (g_nbout + 96 < sizeof g_bout)
            g_nbout += (size_t)snprintf(g_bout + g_nbout, sizeof g_bout - g_nbout, "b k %llx 0 3 0 0 1\n", (unsigned long long)ph);
        rt_log("coop: items: placed %s %016llx fused by Link here: removed in the other worlds", nm[0] ? nm : "?", (unsigned long long)ph);
    }
    plat_mutex_unlock(&g_lock);
}
// Lines from the network threads.
static void items_line(const char *line) {
    if (!items_on()) return;
    char op = 0, name[40] = "";
    int author = -1, who = -1;
    unsigned long long id = 0;
    float p[3], r[9];
    if (sscanf(line, "i %c %d %llx", &op, &author, &id) != 3 || author < 0 || author >= COOP_PLAYERS) return;
    double t = now_s();
    int me = my_id();
    plat_mutex_lock(&g_lock);
    int fslot = 0, freason = 0, pwhy = 0;
    if (op == 's') {   // TASK-134: a player shot an arrow: our figure of them fires it (items_tick -> figure_shoot)
        float sp[3], sd[3];
        char m[48] = "";
        if (author != me && sscanf(line, "i s %*d %*x %f %f %f %f %f %f %47s", &sp[0], &sp[1], &sp[2], &sd[0], &sd[1], &sd[2], m) >= 6) {
            int k = 0, fr = -1;
            for (; k < ITEMS_MAX && !(g_icopy[k].author == author && g_icopy[k].id == id && g_icopy[k].seen > 0); k++)
                if (fr < 0 && g_icopy[k].seen <= 0) fr = k;
            if (k == ITEMS_MAX && fr >= 0) k = fr, memset(&g_icopy[k], 0, sizeof g_icopy[k]), g_icopy[k].author = author, g_icopy[k].id = id,
                                           snprintf(g_icopy[k].name, sizeof g_icopy[k].name, "NormalArrow");
            if (k < ITEMS_MAX && !g_icopy[k].local && !g_icopy[k].shoot) {
                snprintf(g_icopy[k].smat, sizeof g_icopy[k].smat, "%s", strcmp(m, "-") ? m : "");
                g_icopy[k].arrow = 1, g_icopy[k].shoot = 1, g_icopy[k].seen = t, g_icopy[k].shot_t = now_s(), memcpy(g_icopy[k].pos, sp, 12), memcpy(g_icopy[k].sdir, sd, 12);
                for (int q = 0; q < 9; q++) g_icopy[k].rot[q] = q % 4 == 0;
            }
        }
        plat_mutex_unlock(&g_lock);
        return;
    }
    if (op == 'h') {   // TASK-134: another player's arrow hit our figure in their world: Link takes that hit (the id field = the victim)
        HitRec h;
        unsigned long long attr = 0;
        memset(&h, 0, sizeof h);
        if (author != me && (int)id == me &&
            sscanf(line, "i h %*d %*x %d %d %d %d %f %f %llx %x %f %f %f %f %f %f", &h.type, &h.intensity, &h.knock, &h.power, &h.factor,
                   &h.impulse, &attr, &h.elem, &h.from[0], &h.from[1], &h.from[2], &h.vel[0], &h.vel[1], &h.vel[2]) == 14) {
            h.attr = attr;
            int ok = hit_hook_record(&h);
            rt_log("coop: hits: player %d's arrow hit us (DamageType %d, power %d x %.2f, elements %#x): %s", author, h.type, h.power, h.factor,
                   h.elem, ok ? "to the game's damage step" : "the hit hook is off");
        }
        plat_mutex_unlock(&g_lock);
        return;
    }
    if (op == 'p' && author != me && sscanf(line, "i p %*d %*x %f %f %f %d", &p[0], &p[1], &p[2], &pwhy) == 4) {   // PROP-010: its shot ended
        for (int k = 0; k < ITEMS_MAX; k++)
            if (g_icopy[k].author == author && g_icopy[k].id == id && g_icopy[k].seen > 0)
                g_icopy[k].pend_why = pwhy > 0 ? pwhy : 9, memcpy(g_icopy[k].pend_pos, p, 12), memcpy(g_icopy[k].pos, p, 12);
    } else if (op == 'f' && author != me && sscanf(line, "i f %*d %x %39s %d", &fslot, name, &freason) == 3) {   // PROP-010: a fused part triggered
        if (g_nfburst < 8) g_fburst[g_nfburst].author = author, g_fburst[g_nfburst].slot = fslot, g_fburst[g_nfburst].reason = freason,
                           snprintf(g_fburst[g_nfburst].name, sizeof g_fburst[g_nfburst].name, "%s", name), g_nfburst++;
    } else if ((op == 'o' || op == 'w') && author != me &&
        sscanf(line + 4, "%*d %*x %39s %f %f %f %f %f %f %f %f %f %f %f %f", name, &p[0], &p[1], &p[2], &r[0], &r[1], &r[2], &r[3], &r[4],
               &r[5], &r[6], &r[7], &r[8]) == 13) {
        int k = 0, fr = -1;
        for (; k < ITEMS_MAX && !(g_icopy[k].author == author && g_icopy[k].id == id && g_icopy[k].seen > 0); k++)
            if (fr < 0 && g_icopy[k].seen <= 0) fr = k;
        if (k == ITEMS_MAX && solo_pos(p) >= 0) k = fr = -1;   // TASK-169: a new one in an active single-player area: no copy made here
        if (k == ITEMS_MAX && fr >= 0) k = fr, memset(&g_icopy[k], 0, sizeof g_icopy[k]), g_icopy[k].author = author, g_icopy[k].id = id,
                                       snprintf(g_icopy[k].name, sizeof g_icopy[k].name, "%s", name);
        if (k >= 0 && k < ITEMS_MAX && !g_icopy[k].gone) {
            double dt = t - g_icopy[k].last_at;   // lines can come in a bunch (hp8: v 0): the velocity only over a real gap
            if (dt > 0.008 && dt < 0.5)
                for (int q = 0; q < 3; q++) g_icopy[k].vel[q] = (p[q] - g_icopy[k].pos[q]) / (float)dt;
            if (dt > 0.008) g_icopy[k].last_at = t;
            memcpy(g_icopy[k].pos, p, 12), memcpy(g_icopy[k].rot, r, 36), g_icopy[k].seen = t;
            // every display copy (hp22: thrown items showed at the release point like weapons did): pin + drive; TASK-134: but the figure's
            // arrow flies by itself until its owner's is stuck (" !as")
            g_icopy[k].drive = !strstr(line, " !a") || strstr(line, " !as");
            if (strstr(line, " !p")) g_icopy[k].proj = 1;
            if (strstr(line, " !a")) g_icopy[k].arrow = 1;   // TASK-134
            const char *am = strstr(line, " @");   // " @<material>" (a hex id may start with 'a': not " a")
            if (am && !g_icopy[k].attach[0]) sscanf(am + 2, "%47s", g_icopy[k].attach);
        }
    } else if (op == 'b' && author != me &&
               sscanf(line, "i b %*d %*x %39s %f %f %f %f %f %f %f %f %f %f %f %f", name, &p[0], &p[1], &p[2], &r[0], &r[1], &r[2], &r[3],
                      &r[4], &r[5], &r[6], &r[7], &r[8]) == 13) {
        for (int k = 0; k < 16; k++)
            if (!g_ibud[k].state) {
                snprintf(g_ibud[k].name, sizeof g_ibud[k].name, "%s", name), memcpy(g_ibud[k].pos, p, 12), memcpy(g_ibud[k].rot, r, 36);
                g_ibud[k].state = 1, g_ibud[k].local = 0;
                break;
            }
    } else if (op == 'e' && author != me && sscanf(line, "i e %*d %*x %f %f %f %d", &p[0], &p[1], &p[2], &who) >= 3) {
        int reason = who > 0 && who < 32 ? who : 16;
        for (int k = 0; k < ITEMS_MAX; k++) {
            if (!(g_icopy[k].author == author && g_icopy[k].id == id && g_icopy[k].seen > 0 && !g_icopy[k].burst_at)) continue;
            if (!g_icopy[k].arrow) {
                memcpy(g_icopy[k].pos, p, 12), g_icopy[k].burst_at = -1, g_icopy[k].burst_reason = reason;   // items_tick bursts our copy there (game calls)
                continue;
            }
            // TASK-134 (Saito 2026-12-02, "burst from the shooter"): the owner's fused arrow burst. Our arrow (the figure's) goes back to
            // its pool; the shot's material is made here at that spot and burst there the game's own way, as a thrown item's display
            // copy is (spawned by the create watcher, then the death request with the owner's reason; its hits refused as a copy's).
            char sm[48];
            snprintf(sm, sizeof sm, "%s", g_icopy[k].smat);
            g_icopy[k].gone = 1;
            if (!sm[0]) continue;
            int f = 0;
            while (f < ITEMS_MAX && g_icopy[f].seen > 0) f++;
            if (f == ITEMS_MAX) { rt_log("coop: items: player %d's %s arrow burst: no free copy slot for its burst here", author, sm); continue; }
            memset(&g_icopy[f], 0, sizeof g_icopy[f]);
            g_icopy[f].author = author, g_icopy[f].id = id + 1, g_icopy[f].seen = t;   // id + 1: never a real actor (actors are aligned)
            snprintf(g_icopy[f].name, sizeof g_icopy[f].name, "%s", sm);
            memcpy(g_icopy[f].pos, p, 12);
            for (int q = 0; q < 9; q++) g_icopy[f].rot[q] = q % 4 == 0;
            g_icopy[f].burst_at = -1, g_icopy[f].burst_reason = reason;
            rt_log("coop: items: player %d's %s arrow burst at %.1f %.1f %.1f (reason %d): its %s made here to burst there", author, sm, p[0], p[1], p[2], reason, sm);
        }
    } else if (op == 'x' && author != me) {
        for (int k = 0; k < ITEMS_MAX; k++)
            if (g_icopy[k].author == author && g_icopy[k].id == id && g_icopy[k].seen > 0) g_icopy[k].gone = 1;
    } else if (sscanf(line, "i %*c %*d %*x %d", &who) == 1) {
        if (author == me && (op == 'c' || op == 'k')) {   // to the author: a claim, or the picker's "took"
            for (int k = 0; k < ITEMS_MAX; k++) {
                OwnItem *o = &g_iown[k];
                if (o->a != id || !o->shared) continue;
                if (op == 'c') {
                    int free_it = o->claimed_by < 0 || t - o->grant_at > ITEM_GRANT_S;
                    if (o->gone_at > 0) free_it = 0;   // picked up here already
                    if (free_it) o->claimed_by = who, o->grant_at = t;
                    item_line("i %c %d %llx %d\n", free_it || o->claimed_by == who ? 'g' : 't', me, id, who);
                    rt_log("coop: items: player %d claims %s: %s", who, o->name, free_it || o->claimed_by == who ? "granted" : "already taken");
                } else if (o->claimed_by == who) {
                    o->gone_at = t, o->claimed_by = -2;   // items_tick deletes the original and tells everyone
                    rt_log("coop: items: player %d took %s: our original goes", who, o->name);
                }
            }
        } else if (who == me && (op == 'g' || op == 't')) {   // the author's answer to our claim
            static int drop_grant = -1;   // test switch TOTK_COOP_ITEM_DROPGRANT=1: the first grant is ignored (the picker "crashed"
            if (drop_grant < 0) { const char *e = cfg_get("TOTK_COOP_ITEM_DROPGRANT"); drop_grant = e && *e == '1'; }   // before its pick-up: the author's grant must run out)
            if (op == 'g' && drop_grant == 1) {
                drop_grant = 2;
                rt_log("coop: items: test: the author's grant ignored (as if this game crashed before its pick-up)");
            } else
                for (int k = 0; k < ITEMS_MAX; k++)
                    if (g_icopy[k].author == author && g_icopy[k].id == id && g_icopy[k].state == 1) g_icopy[k].state = op == 'g' ? 2 : 3;
        } else if (who != me && (op == 'g' || op == 'k') && author != me) {   // granted to another player: our copy goes
            for (int k = 0; k < ITEMS_MAX; k++)
                if (g_icopy[k].author == author && g_icopy[k].id == id) g_icopy[k].gone = 1;
        }
    }
    plat_mutex_unlock(&g_lock);
}
typedef struct { const char *name; float pos[3], radius; uint64_t best; float best_d2; } ItemBind;
static int item_bind(uint64_t a, const char *name, void *ctx) {
    ItemBind *b = ctx;
    if (strcmp(name, b->name) || placement_hash(a) || is_copy(a) || display_copy_slot(a) >= 0 || own_item_slot(a) >= 0) return 0;
    float p[3];
    if (!rd(a + POS_AT, p, 12)) return 0;
    float dx = p[0] - b->pos[0], dy = p[1] - b->pos[1], dz = p[2] - b->pos[2], d2 = dx * dx + dy * dy + dz * dz;
    if (d2 < b->radius * b->radius && (!b->best || d2 < b->best_d2)) b->best = a, b->best_d2 = d2;
    return 0;
}
// The game thread, every frame (game calls: spawn, delete, the pick-up, set-transform).
static void pin_set(uint64_t actor, const float p[3], const float r[9]);   // below (TASK-046's pose pin)
// PROP-010: a thrown weapon's display copy driven the way the game's own throw moves it (Fable 2026-11-29, 0x1b6a290 / drop
// 0x1b67340): on its rigid body rb = [obj+0x150] directly, 0x25a450(rb, mtx34) set transform and 0x567750(rb, &vel, 0) linear
// velocity (the owner's, from its last two poses), each frame; kActorSetTransform zeroes the velocity, and the copy sank (hp7).
static struct { uint64_t a; float p[3], r[9], v[3]; char name[40]; int young; } wd[ITEMS_MAX];
static int nwd;
static void items_drive(Cpu *c) {   // the game thread, g_lock not held
    for (int i = 0; i < nwd; i++) {
        uint64_t obj = actor_phys_obj(wd[i].a), rb = 0;
        if (!obj || !rd64(obj + PHYS_WRAPPER, &rb) || !plausible(rb)) continue;
        static float m[12] __attribute__((aligned(16)));
        static float v[4] __attribute__((aligned(16)));
        for (int row = 0; row < 3; row++) {
            for (int col = 0; col < 3; col++) m[4 * row + col] = wd[i].r[3 * row + col];
            m[4 * row + 3] = wd[i].p[row];
        }
        memcpy(v, wd[i].v, 12), v[3] = 0;
        rt_call(c, 0x700025a450ull, 2, rb, (uint64_t)(uintptr_t)m);
        rt_call(c, 0x7000567750ull, 3, rb, (uint64_t)(uintptr_t)v, (uint64_t)0);
    }
    nwd = 0;
}
static void figure_shoot(Cpu *c, int k);   // below the peer code (TASK-134)
static void arrow_copy_end(Cpu *c, uint64_t a, const float p[3]);
static void items_tick(Cpu *c, double t) {
    if (!g_role || !items_on()) return;
    uint64_t del[ITEMS_MAX], pick[ITEMS_MAX], fx[ITEMS_MAX];
    uint8_t picklink[ITEMS_MAX][0x18];   // TASK-131: route 2 (a fuse): the fuser's link
    int ndel = 0, npick = 0, nfx = 0, route[ITEMS_MAX];
    char fxn[ITEMS_MAX][40];
    float fxp[ITEMS_MAX][3];
    int fxr[ITEMS_MAX];
    struct { char name[40]; float pos[3]; int k; } sp[4];   // k: the display copy it is for (-1: a light)
    int nsp = 0, cancel[ITEMS_MAX], ncancel = 0, nwgone = 0, natoff = 0, npend = 0;
    uint64_t atoff[ITEMS_MAX];   // projectile copies just bound: their attack sensor off (after the lock)
    int fs[4], nfs = 0;          // TASK-134: arrow shots our figures fire (after the lock)
    uint64_t asleep[ITEMS_MAX];  // TASK-134: arrows of ours (figures') whose owner's arrow is gone
    int nasleep = 0;
    struct { uint64_t a; float p[3]; int why, arrow; } pend[ITEMS_MAX];   // projectile copies whose author's shot ended
    uint64_t wgone[ITEMS_MAX];   // watchers of copies forgotten while their spawn was pending
    // author: items let go by this game's Link (the hook's queue) are ours and shared at once; their pose sent while it changes
    plat_mutex_lock(&g_lock);
    drops_live();   // TASK-130: pouch drops the game has made live
    for (int i = 0; i < g_nrel_q; i++) {
        int k = own_item_slot(g_rel_q[i]);
        if (k < 0)
            for (k = 0; k < ITEMS_MAX && g_iown[k].a; k++) {}
        if (k == ITEMS_MAX) break;
        OwnItem *o = &g_iown[k];
        memset(o, 0, sizeof *o), o->a = g_rel_q[i], o->claimed_by = -1, o->shared = 1, o->offered = -10;
        o->thrown = g_rel_thrown[i], o->parent = g_rel_parent[i], o->released = t, o->scale = 1, o->projectile = g_rel_proj[i];
        snprintf(o->attach, sizeof o->attach, "%s", g_rel_attach[i]);
        actor_name(o->a, o->name);
        rt_log("coop: items: %s %#llx let go by this game's Link: shared with the others (ours)", o->name, (unsigned long long)o->a);
    }
    g_nrel_q = 0;
    for (int k = 0; k < ITEMS_MAX; k++) {
        OwnItem *o = &g_iown[k];
        if (!o->a) continue;
        char nm[48];
        uint32_t st = 0, req = 0;
        int live = actor_name(o->a, nm) && !strncmp(nm, o->name, sizeof o->name - 1) && rd(o->a + STATE_AT, &st, 4) &&
                   rd(o->a + REQUEST_AT, &req, 4) && st == 4 && !(req & REQ_DELETE);
        if (live && o->gone_at <= 0 && o->claimed_by != -2 && !item_comp(o->a) && !o->parent && !o->projectile) live = 0;   // (a projectile is no item)
        if (live && o->gone_at <= 0 && !o->parent && fused_attached(o->a)) {   // TASK-131: fused to a weapon here (the same actor): gone from the world
            live = 0;
            rt_log("coop: items: our %s was fused to a weapon here: gone from the others' worlds", o->name);
        }
        if (live && o->gone_at <= 0) {   // PROP-010: back in Link's hands (caught, picked up): the same actor, re-equipped (TASK-130: any
            // shared piece of gear, e.g. a worn weapon he dropped and picked up again; an item with no equipment component skips this)
            uint64_t comps = 0, ec = 0;
            uint32_t est = 0;
            if (rd64(o->a + 0x228, &comps) && plausible(comps) && rd64(comps + 0x208, &ec) && plausible(ec) && rd(ec + 0x3d4, &est, 4) &&
                (est == 1 || est == 2)) {
                live = 0;
                rt_log("coop: items: our %s%s is back in Link's hands (equipment state %u): gone from the others' worlds", o->thrown ? "thrown " : "", o->name, est);
            }
        }
        if (live && o->parent && o->gone_at <= 0) {   // a fused part: gone with its weapon
            int pk = own_item_slot(o->parent);
            if (pk < 0 || g_iown[pk].gone_at > 0) live = 0;
        }
        if (!live && o->gone_at <= 0) o->gone_at = t;
        if (o->gone_at > 0) {   // gone here (picked up, burst, deleted) or taken by another player (-2): told a few times, then forgotten
            if (o->gone_sent < 3 && t - o->offered > 0.2) {
                item_line("i x %d %llx\n", my_id(), (unsigned long long)o->a), o->gone_sent++, o->offered = t;
                if (o->claimed_by == -2 && live && o->projectile == 2 && nasleep < ITEMS_MAX)   // TASK-134: a pooled arrow: back to sleep, as
                    asleep[nasleep++] = o->a, o->claimed_by = -3,                             // the game ends a picked-up one (0x1bf68b4)
                    rt_log("coop: items: our arrow %#llx put back to sleep: another player took it", (unsigned long long)o->a);
                else if (o->claimed_by == -2 && live && ndel < ITEMS_MAX) del[ndel++] = o->a, o->claimed_by = -3;
            }
            if (o->gone_sent >= 3) memset(o, 0, sizeof *o);
            continue;
        }
        if (o->claimed_by >= 0 && t - o->grant_at > ITEM_GRANT_S) {
            rt_log("coop: items: %s: player %d's grant ran out (no pick-up confirmed): offered again", o->name, o->claimed_by);
            o->claimed_by = -1;
        }
        float p[3], r[9];
        if (o->claimed_by >= 0 || !rd(o->a + POS_AT, p, 12) || !rd(o->a + ROT_AT, r, 36)) continue;
        if (solo_pos(p) >= 0) {   // TASK-169: in an active single-player area: gone from the others' worlds, this game's own from now on
            rt_log("coop: items: our %s is in single-player area '%s': no longer shared", o->name, g_solo[solo_pos(p)].name);
            o->gone_at = t;
            continue;
        }
        float d2 = 0, dr = 0;
        for (int q = 0; q < 3; q++) d2 += (p[q] - o->pos[q]) * (p[q] - o->pos[q]);
        for (int q = 0; q < 9; q++) dr = fmaxf(dr, fabsf(r[q] - o->rot[q]));
        // sent when its pose changed since the last line (a sending rate, not a state rule), else as a keep-alive
        if (d2 > 1e-4f || dr > 0.01f || t - o->offered >= ITEM_OFFER_S) {
            o->offered = t, memcpy(o->pos, p, 12), memcpy(o->rot, r, 36);
            item_line("i %c %d %llx %s %.3f %.3f %.3f %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f%s%s\n", o->thrown || o->parent || o->projectile ? 'w' : 'o', my_id(), (unsigned long long)o->a, o->name,
                      p[0], p[1], p[2], r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7], r[8], o->attach[0] ? " @" : "", o->projectile == 2 ? (arrow_stuck(o->a) ? " !as" : " !a") : o->projectile ? " !p" : o->attach);
        }
    }
    plat_mutex_unlock(&g_lock);
    // the others' items: display copies made, kept at the author's pose, picked up when granted, deleted when gone
    plat_mutex_lock(&g_lock);
    {   // test switch TOTK_COOP_ITEM_GOTO=<world s>: then this game's Link is put 0.7 m from the first display copy shown here (as
        // TOTK_COOP_TP), so a scripted A press reaches it wherever the other player's item came to rest (coop-tests 194)
        // (TOTK_COOP_ITEM_GOTO=<s>o: next to this game's own first shared item instead: the race test)
        static double go_at = -2;
        static int go_own;
        if (go_at == -2) { const char *e = cfg_get("TOTK_COOP_ITEM_GOTO"); go_at = e && *e ? atof(e) : -1; go_own = e && strchr(e, 'o'); }
        for (int k = 0; go_own && go_at >= 0 && t >= go_at && k < ITEMS_MAX; k++)
            if (g_iown[k].a && g_iown[k].shared) {
                g_test_tp.pos[0] = g_iown[k].pos[0] - 0.7f, g_test_tp.pos[1] = g_iown[k].pos[1] + 0.3f, g_test_tp.pos[2] = g_iown[k].pos[2];
                g_test_tp.at = t, g_test_tp.hold = 1, g_test_tp.set = 1, g_test_tp.moved = 0, go_at = -1;
                rt_log("coop: items: test: Link put next to our own %s at %.1f %.1f %.1f", g_iown[k].name, g_iown[k].pos[0], g_iown[k].pos[1], g_iown[k].pos[2]);
            }
        for (int k = 0; go_at >= 0 && t >= go_at && k < ITEMS_MAX; k++)
            if (g_icopy[k].local) {
                g_test_tp.pos[0] = g_icopy[k].pos[0] + 0.7f, g_test_tp.pos[1] = g_icopy[k].pos[1] + 0.3f, g_test_tp.pos[2] = g_icopy[k].pos[2];
                g_test_tp.at = t, g_test_tp.hold = 1, g_test_tp.set = 1, g_test_tp.moved = 0, go_at = -1;
                rt_log("coop: items: test: Link put next to %s at %.1f %.1f %.1f", g_icopy[k].name, g_icopy[k].pos[0], g_icopy[k].pos[1], g_icopy[k].pos[2]);
            }
    }
    for (int k = 0; k < ITEMS_MAX; k++) {
        CopyItem *ci = &g_icopy[k];
        if (ci->seen <= 0) continue;
        char nm[48];
        (void)nm;
        if (ci->local && !actor_ref_valid(&ci->ref)) ci->local = 0;   // PROP-010: the engine's id check, not the name
        if (ci->state == 1 && t - ci->claim_at > ITEM_GRANT_S) ci->state = 0;   // no answer: may be claimed again
        if (ci->burst_at == -1 && ci->local && nfx < ITEMS_MAX)
            fx[nfx] = ci->local, fxr[nfx] = ci->burst_reason, memcpy(fxp[nfx], ci->pos, 12), snprintf(fxn[nfx], sizeof fxn[0], "%s", ci->name), nfx++,
            ci->burst_at = t;
        if (ci->wslot && (ci->gone || ci->burst_at > 0 || ci->state == 3 || t - ci->seen > ITEM_FRESH_S) && nwgone < ITEMS_MAX) wgone[nwgone++] = ci->wslot, ci->wslot = 0;   // pending: cancelled
        if (ci->burst_at > 0) { memset(ci, 0, sizeof *ci); continue; }   // it bursts by itself now: the game deletes it after its burst
        if (ci->gone || ci->state == 3 || t - ci->seen > ITEM_FRESH_S) {
            if (ci->local && ci->arrow && nasleep < ITEMS_MAX) asleep[nasleep++] = ci->local;   // TASK-134: the figure's pool's arrow: back to sleep
            else if (ci->local && ndel < ITEMS_MAX) del[ndel++] = ci->local;
            if (ci->state == 3) rt_log("coop: items: %s (player %d's) was taken by another player first: our copy goes", ci->name, ci->author);
            memset(ci, 0, sizeof *ci);
            continue;
        }
        if (ci->state == 2) {   // granted: the game's own pick-up, then "took"
            if (ci->local && npick < ITEMS_MAX) {
                memcpy(picklink[npick], ci->fuse_link, sizeof picklink[0]);
                pick[npick] = ci->local, route[npick++] = ci->route;   // its no-death bit is lifted before the pick-up
                item_line("i k %d %llx %d\n", ci->author, (unsigned long long)ci->id, my_id());
                rt_log("coop: items: %s (player %d's) granted: %s here", ci->name, ci->author, ci->route == 2 ? "fused" : "picked up");
            }
            memset(ci, 0, sizeof *ci);   // forgotten: the game's pick-up deletes our actor
            continue;
        }
        if (!ci->local && ci->arrow) {   // TASK-134: an arrow is never spawned: the figure fires it (figure_shoot, below)
            if (ci->shoot == 1 && nfs < 4) fs[nfs++] = k, ci->shoot = 2;
            continue;
        }
        if (!ci->local) {   // PROP-010: asked for with a create watcher; taken by identity after the lock (items_watch)
            if (ci->wslot) {
                if (t - ci->spawned_at > 5 && ncancel < ITEMS_MAX) cancel[ncancel++] = k;   // never came: cancelled, asked again
                continue;
            }
            if ((!ci->spawned_at || t - ci->spawned_at > 5) && nsp < 4) {
                uint64_t link = player_actor();
                float me[3];
                if (link && rd(link + POS_AT, me, 12)) {
                    float dx = ci->pos[0] - me[0], dz = ci->pos[2] - me[2];
                    if (dx * dx + dz * dz > OBJ_SPAWN_REACH_M * OBJ_SPAWN_REACH_M) continue;
                }
                snprintf(sp[nsp].name, sizeof sp[0].name, "%s", ci->name), memcpy(sp[nsp].pos, ci->pos, 12), sp[nsp].k = k, nsp++;
                ci->spawned_at = t, memcpy(ci->spawn_pos, ci->pos, 12);
            }
            continue;
        }
        if (ci->pend_why && ci->local && npend < ITEMS_MAX)
            pend[npend].a = ci->local, pend[npend].arrow = ci->arrow, memcpy(pend[npend].p, ci->pend_pos, 12), pend[npend].why = ci->pend_why, npend++, ci->pend_why = 0;
        if (ci->bind_new) {
            ci->bind_new = 0;
            if (ci->proj && natoff < ITEMS_MAX) atoff[natoff++] = ci->local;
            copy_remember(ci->local);
            {   // nothing in this world kills our display copy (a fire, a hit, its own landing): only its owner's item decides
                uint64_t comps = 0, life = 0;
                uint16_t f = 0;
                if (rd(ci->local + 0x228, &comps, 8) && comps && rd(comps + LIFE_COMP_AT, &life, 8) && life && rd(life + LIFE_NO_DEATH_AT, &f, 2))
                    f |= 0x80, wr(life + LIFE_NO_DEATH_AT, &f, 2);
            }
            rt_log("coop: items: %s (player %d's) shown here as %#llx (a display copy, bound by its create watcher: picking it up asks its owner)",
                   ci->name, ci->author, (unsigned long long)ci->local);
            if (ci->attach[0]) rt_log("coop: items: %s copy spawned fused with %s (the game's own attachment)", ci->name, ci->attach);
        }
        float at[3];   // kept where the author's is (this world's physics or a push would move it)
        if (rd(ci->local + POS_AT, at, 12)) {
            float dx = at[0] - ci->pos[0], dy = at[1] - ci->pos[1], dz = at[2] - ci->pos[2];
            if (ci->drive && nwd < ITEMS_MAX) {   // PROP-010: thrown weapon copies: on the rigid body, every frame (see items_drive)
                wd[nwd].a = ci->local, memcpy(wd[nwd].p, ci->pos, 12), memcpy(wd[nwd].r, ci->rot, 36);
                memcpy(wd[nwd].v, ci->vel, 12);
                // and pinned (gdb hp9: the actor's place is written every frame by 0x257310, the pose from its rigid body, which
                // trailed ours): drawn at the owner's pose through TASK-046's override (coop_hooks.c host_pose_sync)
                pin_set(ci->local, ci->pos, ci->rot);
                // (hp13: setting a fused part's size here searched for its model every frame: 10 fps; removed. The fused weapon
                // will come as one actor, the game's own way: PROP-010 next step)
                snprintf(wd[nwd].name, sizeof wd[nwd].name, "%s", ci->name), wd[nwd].young = t - ci->spawned_at < 4, nwd++;
            } else if (dx * dx + dy * dy + dz * dz > HOLD_M * HOLD_M) place_q_push(ci->local, ci->pos, ci->rot);
        }
    }
    for (int k = 0; k < 16; k++) {   // the others' Bright Bloom lights
        if (g_ibud[k].state == 1 && nsp < 4) {
            snprintf(sp[nsp].name, sizeof sp[0].name, "%s", g_ibud[k].name), memcpy(sp[nsp].pos, g_ibud[k].pos, 12), sp[nsp].k = -1, nsp++;
            g_ibud[k].state = 2, g_ibud[k].spawned_at = t;
        } else if (g_ibud[k].state == 2) {
            ItemBind b = {.name = g_ibud[k].name, .radius = 1.5f};
            memcpy(b.pos, g_ibud[k].pos, 12);
            each_actor(item_bind, &b);
            if (b.best) {
                copy_remember(b.best);
                place_q_push(b.best, g_ibud[k].pos, g_ibud[k].rot);   // the owner's surface rotation (the spawn has none)
                rt_log("coop: items: another player's light %s is %#llx here", g_ibud[k].name, (unsigned long long)b.best);
                memset(&g_ibud[k], 0, sizeof g_ibud[k]);
            } else if (t - g_ibud[k].spawned_at > 5) memset(&g_ibud[k], 0, sizeof g_ibud[k]);
        }
    }
    plat_mutex_unlock(&g_lock);
    for (int i = 0; i < nwgone; i++) watch_cancel(c, &wgone[i]);
    for (int i = 0; i < nfs; i++) figure_shoot(c, fs[i]);
    for (int i = 0; i < nasleep; i++) { uint64_t sh = arrow_sh(asleep[i]); if (sh) rt_call(c, 0x70007307e8ull, 3, sh, (uint64_t)0, (uint64_t)0); }
    for (int i = 0; i < natoff; i++) {   // its "Bullet" attack sensor off (AtSensorType 18; the AI node OneShotSensorHitAtSensorOff's body)
        uint64_t comps = 0, at = 0;
        if (rd64(atoff[i] + 0x228, &comps) && plausible(comps) && rd64(comps + 0x428, &at) && plausible(at))
            rt_call(c, 0x70002833dcull, 2, at, (uint64_t)18);
    }
    for (int i = 0; i < npend; i++) {   // its author's shot ended: put there, its own end effect + sound, its element erased
        if (pend[i].arrow) { arrow_copy_end(c, pend[i].a, pend[i].p); continue; }   // TASK-134
        uint64_t a = pend[i].a, comps = 0, xl = 0, el = 0, sl = 0, chem = 0;
        float rot[9];
        if (rd(a + ROT_AT, rot, 36)) actor_set_transform(c, a, pend[i].p, rot);
        if (!rd64(a + 0x228, &comps) || !plausible(comps)) continue;
        static uint64_t key, handle;
        static const char *const kHit = "Explode", *const kGone = "RodBall_Disappear";
        const char *fx = pend[i].why >= 3 ? kHit : kGone;
        if (rd64(comps + 0x68, &xl) && plausible(xl)) {
            if (rd64(xl + 0x70, &el) && plausible(el))
                key = handle = 0, rt_call(c, 0x7000c96fc4ull, 3, el, (uint64_t)(uintptr_t)&key, (uint64_t)(uintptr_t)fx),
                rt_call(c, 0x70028def64ull, 3, el, (uint64_t)(uintptr_t)&key, (uint64_t)(uintptr_t)&handle);
            if (rd64(xl + 0x78, &sl) && plausible(sl))
                key = handle = 0, rt_call(c, 0x7000c96fc4ull, 3, sl, (uint64_t)(uintptr_t)&key, (uint64_t)(uintptr_t)fx),
                rt_call(c, 0x70028e0ed8ull, 3, sl, (uint64_t)(uintptr_t)&key, (uint64_t)(uintptr_t)&handle);
        }
        if (rd64(comps + 0x180, &chem) && plausible(chem))
            rt_call(c, 0x7000b2b804ull, 3, chem, (uint64_t)0, (uint64_t)0xffffffffull), rt_call(c, 0x7001b2fcfcull, 3, chem, (uint64_t)0, (uint64_t)0xffffffffull),
            rt_call(c, 0x7001b2ff18ull, 3, chem, (uint64_t)0, (uint64_t)0xffffffffull);
        rt_log("coop: items: another player's shot ended here (%s): %s played, its element erased", pend[i].why == 4 ? "attack hit" :
               pend[i].why == 3 ? "background hit" : pend[i].why == 2 ? "range" : pend[i].why == 1 ? "timer" : "?", fx);
    }
    for (int i = 0; i < ncancel; i++) {   // asked for and never created: cancelled (the game's own cancel), asked again later
        watch_cancel(c, &g_icopy[cancel[i]].wslot);
        g_icopy[cancel[i]].spawned_at = 0;
        rt_log("coop: items: %s: our display copy was not created in 5 s: cancelled, asked again", g_icopy[cancel[i]].name);
    }
    for (int i = 0; i < nsp; i++) {
        if (sp[i].k >= 0) snprintf(g_spawn_attach, sizeof g_spawn_attach, "%s", g_icopy[sp[i].k].attach), spawn_w(c, sp[i].name, sp[i].pos, &g_icopy[sp[i].k].wslot);
        else spawn(c, sp[i].name, sp[i].pos);
        rt_log("coop: items: %s (another player's) spawned here as a display copy", sp[i].name);
    }
    for (int k = 0; k < ITEMS_MAX; k++) {   // created: taken by identity from its watcher (the game thread, no lock held)
        if (!g_icopy[k].wslot) continue;
        uint64_t a = watch_poll(c, &g_icopy[k].wslot, g_icopy[k].name);
        if (!a) continue;
        plat_mutex_lock(&g_lock);
        if (a == (uint64_t)-1) g_icopy[k].spawned_at = 0;   // failed: asked again
        else if (g_icopy[k].seen > 0 && !g_icopy[k].local) g_icopy[k].local = a, actor_ref_set(&g_icopy[k].ref, a), g_icopy[k].bind_new = 1;
        else if (ndel < ITEMS_MAX) del[ndel++] = a;   // no longer wanted (gone meanwhile): deleted
        plat_mutex_unlock(&g_lock);
    }
    for (int i = 0; i < nfx; i++) {   // the owner's item burst at landing: ours bursts at the same spot, the game's own way
        uint64_t comps = 0, life = 0;
        uint16_t f = 0;
        float rot[9];
        if (!rd(fx[i] + 0x228, &comps, 8) || !comps || !rd(comps + LIFE_COMP_AT, &life, 8) || !life) continue;
        if (rd(life + LIFE_NO_DEATH_AT, &f, 2)) f &= (uint16_t)~0x80, wr(life + LIFE_NO_DEATH_AT, &f, 2);
        if (rd(fx[i] + ROT_AT, rot, 36)) actor_set_transform(c, fx[i], fxp[i], rot);
        rt_call(c, DEATH_REQUEST, 4, life, (uint64_t)fxr[i], (uint64_t)0, (uint64_t)0);
        rt_log("coop: items: another player's %s burst at %.1f %.1f %.1f: ours bursts there too (death reason %d, its own AI)", fxn[i],
               fxp[i][0], fxp[i][1], fxp[i][2], fxr[i]);
    }
    for (int i = 0; i < npick; i++) {
        {   // lift the no-death bit: the game's pick-up deletes the item through its death request (cause 7)
            uint64_t comps = 0, life = 0;
            uint16_t f = 0;
            if (rd(pick[i] + 0x228, &comps, 8) && comps && rd(comps + LIFE_COMP_AT, &life, 8) && life && rd(life + LIFE_NO_DEATH_AT, &f, 2))
                f &= (uint16_t)~0x80, wr(life + LIFE_NO_DEATH_AT, &f, 2);
        }
        if (route[i] == 2) {   // TASK-131: the fuse request refused at the claim, now taken the game's way (0x1b23ed0 with the fuser's link)
            static uint8_t lk[0x18];
            uint64_t comps = 0, att = 0;
            uint32_t st = 0;
            memcpy(lk, picklink[i], sizeof lk);
            if (rd(pick[i] + 0x228, &comps, 8) && plausible(comps) && rd(comps + ATT_COMP_AT, &att, 8) && plausible(att)) {
                rt_call(c, 0x7001b23ed0ull, 2, att, (uint64_t)(uintptr_t)lk);
                rd(att + ATT_STATE_AT, &st, 4);
            }
            rt_log("coop: items: granted fuse redone here: fuse state %u (2 = taken, attaches in two updates)", st);
            continue;
        }
        uint64_t comp = item_comp(pick[i]);
        if (comp) rt_call(c, route[i] == 0 ? GUEST_PICKUP_CHECKED : GUEST_PICKUP, 2, comp, (uint64_t)0);
    }
    for (int i = 0; i < ndel; i++) actor_delete(c, del[i]);
    plat_mutex_lock(&g_lock);
    uint64_t bd[8];
    int nbd = g_nbud_del;
    memcpy(bd, g_bud_del, sizeof bd), g_nbud_del = 0;
    plat_mutex_unlock(&g_lock);
    for (int i = 0; i < nbd; i++) actor_delete(c, bd[i]);
    plat_mutex_lock(&g_lock);
    for (int k = 0; k < ITEMS_MAX; k++) {
        __atomic_store_n(&g_copy_snap[k], g_icopy[k].local, __ATOMIC_RELAXED);
        __atomic_store_n(&g_arrow_snap[k], g_iown[k].projectile == 2 && g_iown[k].gone_at <= 0 ? g_iown[k].a : 0, __ATOMIC_RELAXED);
    }
    plat_mutex_unlock(&g_lock);
}

#include "coop_peer.inc"     // PROP-010: remote players as real game actors (TASK-089)
#include "coop_travelers.inc"   // TASK-180: road NPCs and carriages (travelers)

// ---- TASK-134: the figure fires another player's shot (Saito 2026-12-02, "figure shoots"). Link's bow shot 0x1b76274(eu) run on
// the figure's EquipmentUser: its bow ([eu+0x68]) and nocked arrow (nocked here first if the P lines haven't yet, with that player's
// material, peer_arrow_material), launched through 0x1bfbaa4 -> 0x1bfbc44, where the launch hook writes the player's start and
// direction (coop_shot_before) and notes the arrow (coop_shot). 0x1b78bb0 after it (this player's GameData) is skipped for a figure
// (coop_hooks.c host_after_shot). The arrow is then this game's copy of that shot (g_icopy, bound by identity): its hits on anything
// but players are refused at the gate, like its material's; its pick-up once stuck is the claim path.
int coop_figure_eu(uint64_t eu) {
    uint64_t owner = 0;
    if (!eu || !rd64(eu + 0x18, &owner) || !owner) return 0;
    for (int k = 0; k < PEER_N; k++)
        if (__atomic_load_n(&g_pa[k].actor, __ATOMIC_RELAXED) == owner) return 1;
    return 0;
}
static void figure_shoot(Cpu *c, int k) {
    plat_mutex_lock(&g_lock);
    CopyItem ci = g_icopy[k];
    plat_mutex_unlock(&g_lock);
    int slot = peer_slot(ci.author);
    PeerActor *p = slot >= 0 ? &g_pa[slot] : NULL;
    uint64_t comps = 0, eu = 0;
    if (!p || !p->actor || !rd64(p->actor + 0x228, &comps) || !plausible(comps) || !rd64(comps + 0x230, &eu) || !plausible(eu)) {
        rt_log("coop: items: player %d shot an arrow: no figure of theirs here to fire it", ci.author);
        return;
    }
    // The game's own field, not our P-line memory (Fable h4 4a): [eu+0x3efc] = the nocked slot, -1 none. Nock if none. h5: a slot
    // nocked in this same tick wasn't launched by 0x1b76274, so the shot waits (a tick at a time, at most 1 s from "i s") until the
    // slot's current state is Prepare ([slot+0xde] == 1, what 0x1d1d324 reads once the request is applied).
    int32_t ix = -1;
    rd(eu + 0x3efc, &ix, 4);
    if (ix < 0) {
        figure_plain_arrows(p->actor);
        rt_call(c, 0x7001b75888ull, 1, eu);   // PrepareShooter: the arrow on the string
        rd(eu + 0x3efc, &ix, 4);
    }
    uint64_t shooter = 0;
    uint32_t key = 0;
    rd64(comps + 0x448, &shooter), rd(eu + 0x3ef8, &key, 4);
    uint64_t sl = shooter_slot(shooter, key, ix);
    uint8_t slst = 0xff;
    int prepared = sl && rd(sl + 0xde, &slst, 1) && slst == 1;
    if ((ix < 0 || !prepared) && now_s() - ci.shot_t < 1.0) {
        plat_mutex_lock(&g_lock);
        if (g_icopy[k].author == ci.author && g_icopy[k].id == ci.id) g_icopy[k].shoot = 1;
        plat_mutex_unlock(&g_lock);
        return;
    }
    p->nocked = ix >= 0;
    uint64_t slot_arrow = sl ? link_actor(sl + 0x20) : 0;
    memset(&g_fshot_now, 0, sizeof g_fshot_now);
    g_fshot_now.figure = p->actor, memcpy(g_fshot_now.pos, ci.pos, 12), memcpy(g_fshot_now.dir, ci.sdir, 12);
    rt_call(c, 0x7001b76274ull, 1, eu);
    uint64_t arrow = g_fshot_now.arrow;
    int noted = arrow != 0;
    uint8_t want_st = 0, pend = 0;
    if (!arrow && sl && rd(sl + 0xdf, &want_st, 1) && rd(sl + 0xe0, &pend, 1) && pend && want_st == 2) arrow = slot_arrow;   // launched
    memset(&g_fshot_now, 0, sizeof g_fshot_now);                                     // (Shoot requested, 0xa9c250 at 0x1bfbc8c), not noted
    if (arrow) {   // only after a launch: what the skipped 0x1b78bb0 does (0x1b78be0), else the next take-off sleeps the arrow just fired
        int32_t none = -1;
        wr(eu + 0x3efc, &none, 4);
        p->nocked = 0;
    } else if (now_s() - ci.shot_t < 1.0) {   // not launched: tried again next tick (the arrow stays on the string)
        plat_mutex_lock(&g_lock);
        if (g_icopy[k].author == ci.author && g_icopy[k].id == ci.id) g_icopy[k].shoot = 1;
        plat_mutex_unlock(&g_lock);
        return;
    }
    plat_mutex_lock(&g_lock);
    CopyItem *cp = &g_icopy[k];
    int same = cp->author == ci.author && cp->id == ci.id;
    if (same && arrow) cp->local = arrow, actor_ref_set(&cp->ref, arrow), cp->bind_new = 1;
    plat_mutex_unlock(&g_lock);
    rt_log("coop: items: player %d's figure fired %s (%#llx; slot %d, %s, waited %.2f s)%s", ci.author, arrow ? "an arrow" : "NOTHING",
           (unsigned long long)arrow, ix, noted ? "noted at the launch" : arrow ? "taken from its slot" : "no launch",
           now_s() - ci.shot_t, same ? "" : " (the shot was forgotten meanwhile)");
    if (arrow && !same) { uint64_t sh = arrow_sh(arrow); if (sh) rt_call(c, 0x70007307e8ull, 3, sh, (uint64_t)0, (uint64_t)0); }
}
// The owner's arrow ended ("i p"): ours, if it still flies, ends at the same spot (put there, then back to its pool's sleep). One that
// ended by itself is left. (A fused material's effect comes from its own death: "i e", items_line.)
static void arrow_copy_end(Cpu *c, uint64_t a, const float p[3]) {
    int st = arrow_state(a);
    float rot[9];
    if (st != 2) { rt_log("coop: items: another player's arrow ended; ours had already (state %d)", st); return; }
    if (rd(a + ROT_AT, rot, 36)) actor_set_transform(c, a, p, rot);
    uint64_t sh = arrow_sh(a);
    if (sh) rt_call(c, 0x70007307e8ull, 3, sh, (uint64_t)0, (uint64_t)0);
    rt_log("coop: items: another player's arrow ended at %.1f %.1f %.1f: ours ended there", p[0], p[1], p[2]);
}

// ---- TASK-134: shots' hits (Saito 2026-12-02: the shooter's world decides; a copy's burst never hits enemies twice). The hit
// gate and record fill of the one Tg pass for non-player targets (coop_hooks.c host_hit_gate / host_hit_fill; Fable static read
// coop/re/task134-hits/report.md). Job threads: no g_lock on the gate's path, only the snapshots items_tick writes.
static int snap_has(const uint64_t *v, int n, uint64_t a) {
    for (int k = 0; a && k < n; k++)
        if (__atomic_load_n(&v[k], __ATOMIC_RELAXED) == a) return 1;
    return 0;
}
// A display copy's own attacks (its sensor, its burst when the blast's sensor is its own) touch nothing here that isn't a player:
// its owner's world made the same hit (on the owner's enemy, or on its copy, whose damage comes here as H/E lines). Hits on this
// game's Link don't pass this gate (his own pass 0x303a70): a burst still hurts him (friendly fire). Actors a copy creates (its burst's
// field/blast actors: g_copy_kids, from the create hook) count as the copy.
int coop_hit_refused(uint64_t att, uint64_t tgt, uint64_t sensor) {
    (void)sensor;
    if (!g_role || !att || !items_on()) return 0;
    if (snap_has(g_copy_snap, ITEMS_MAX, att) || snap_has(g_copy_kids, COPY_KIDS, att)) {
        static int said;
        if (said < 40) {
            char an[48] = "", tn[48] = "";
            actor_name(att, an), actor_name(tgt, tn);
            said++, rt_log("coop: hits: another player's %s (a display copy) touched %s here: refused (its owner's world counts it)", an, tn);
        }
        return 1;
    }
    return 0;
}
// After the fill: one of our shared arrows hit another player's figure here: the record goes to that player ("i h"), whose game
// puts it in Link's hit list (hit_hook_record): the arrow's damage, type, element bits, knock-back, as an enemy's arrow. Once per
// arrow and figure. The figure itself has no damage component: nothing happens to it here.
void coop_hit_filled_by(uint64_t rec, uint64_t att, uint64_t tgt) {
    if (!g_role || !rec || !att || !tgt || !items_on()) return;
    int k = 0;
    while (k < PEER_N && __atomic_load_n(&g_pa[k].actor, __ATOMIC_RELAXED) != tgt) k++;
    if (k == PEER_N || !snap_has(g_arrow_snap, ITEMS_MAX, att)) return;
    int victim = peer_id(k);
    static struct { uint64_t a; int v; } done[16];
    static int ndone;
    uint8_t r[0x1c0];
    if (!rd(rec, r, sizeof r)) return;
    HitRec h;
    memset(&h, 0, sizeof h);
    h.type = r[0x90], h.intensity = r[0x91], h.knock = r[0x93];
    h.elem = (uint32_t)r[0x96] | (uint32_t)r[0x97] << 8;
    memcpy(&h.power, r + 0xa0, 4), memcpy(&h.factor, r + 0xa4, 4), memcpy(&h.impulse, r + 0xa8, 4);
    memcpy(&h.attr, r + 0x1b0, 8), memcpy(h.vel, r + 0x4c, 12), memcpy(h.from, r + 0xb0, 12);
    char an[48] = "";
    actor_name(att, an);
    plat_mutex_lock(&g_lock);
    int dup = 0;
    for (int i = 0; i < 16 && !dup; i++) dup = done[i].a == att && done[i].v == victim;
    if (!dup) {
        done[ndone].a = att, done[ndone].v = victim, ndone = (ndone + 1) % 16;
        item_line("i h %d %x %d %d %d %d %.4f %.4f %llx %x %.3f %.3f %.3f %.3f %.3f %.3f\n", my_id(), victim, h.type, h.intensity, h.knock,
                  h.power, h.factor, h.impulse, (unsigned long long)h.attr, h.elem, h.from[0], h.from[1], h.from[2], h.vel[0], h.vel[1], h.vel[2]);
    }
    plat_mutex_unlock(&g_lock);
    if (!dup) rt_log("coop: hits: our %s hit player %d's figure (DamageType %d, power %d x %.2f, elements %#x): sent to them", an, victim,
                     h.type, h.power, h.factor, h.elem);
}
#include "coop_ground.inc"   // the ground (map collision) around every other player's live area (stutter fix 2026-11-30)
#include "coop_phys2.inc"   // PROP-008 / TASK-076: physics sync v2 (the owner simulates, the others drive their copy the Recall way)
#include "coop_spawn.inc"   // TASK-088: things made during play (devices, a felled tree's trunk and log) in every game
#include "coop_glue.inc"    // PROP-011: Ultrahand / Autobuild glue the same in every game
#include "coop_devices2.inc"   // Zonai devices on/off in every game, by v2 key
#include "coop_triggers.inc"   // TASK-175: switches, balls, wheels... that open doors: the same in every game
// TASK-137: a boulder this game follows (another player moved it: physics sync v2 drives the copy here) never drops its own ores:
// its drop is switched off the way the game's own OneShotDropSetDropValid(false) node does it (main+0x251d8d4: [dropComp+0x33d6]
// bit 0, tested by every drop entry 0x1b55a18 / 0x1b55b48 / 0x1b55bb4; dropComp = [[actor+0x228]+0x1e8]; Fable FINDINGS.md 3).
// The mover's game drops them and sends pouch copies (coop_ore_released). Twice a second, the game thread.
static void ore_follow_tick(double t) {
    static double next;
    if (t < next || !g_role || !breaks_on()) return;
    next = t + 0.5;
    uint64_t as[P2_MAX];
    int na = 0;
    plat_mutex_lock(&g_lock);
    for (int i = 0; i < g_np2f && na < P2_MAX; i++) if (g_p2f[i].a) as[na++] = g_p2f[i].a;
    plat_mutex_unlock(&g_lock);
    for (int i = 0; i < na; i++) {
        char nm[48] = "";
        uint64_t comps = 0, dc = 0;
        uint8_t v = 0;
        if (!actor_name(as[i], nm) || coop_mining_kind(nm) != 2) continue;
        if (!rd(as[i] + 0x228, &comps, 8) || !plausible(comps) || !rd(comps + 0x1e8, &dc, 8) || !plausible(dc) || !rd(dc + 0x33d6, &v, 1) || !(v & 1))
            continue;
        v &= (uint8_t)~1u;
        wr(dc + 0x33d6, &v, 1);
        rt_log("coop: ores: %s (%016llx) moved by another player: its own drop off here (the mover's game shares the ores)", nm,
               (unsigned long long)placement_hash(as[i]));
    }
}

// TASK-117: the world reference's own duties, each frame (the hosting game, or the player a server's relay named): count the
// session's Blood Moons for the C lines (TASK-111; one the last reference already counted is not counted again), and the
// world test switches (TOTK_COOP_BLOOD / _WEATHER / _SHIFT act in the reference's game, which the others follow).
static void world_ref_tick(double t, int blood_rise) {
    if (blood_rise) {
        plat_mutex_lock(&g_lock);
        int carried = g_ref_bm_skip;
        g_ref_bm_skip = 0;
        if (!carried) g_ref_bm_count++;
        plat_mutex_unlock(&g_lock);
        if (carried) rt_log("coop: Blood Moon here: the last world reference's (number %d), already counted", g_ref_bm_count);
        else rt_log("coop: Blood Moon in the world reference's game (number %d this session): the others follow it", g_ref_bm_count);
    }
    if (g_test_blood.on && t >= g_test_blood.at && g_clock) {
        float v = 85200;
        uint32_t fl;
        if (rd(g_clock - FLAGS_BEFORE, &fl, 4)) {
            fl |= F_BLOOD_DAY;
            wr(g_clock - FLAGS_BEFORE, &fl, 4), wr(g_clock, &v, 4);
            rt_log("coop: test Blood Moon");
        }
        g_test_blood.on = 0;
    }
    if (g_test_weather.on && t >= g_test_weather.at) g_test_weather.on = 0, coop_weather_test(g_test_weather.value);
    if (g_test_shift.add != 0 && !g_test_shift.done && t >= g_test_shift.at && g_clock) {
        float v;
        if (rd(g_clock, &v, 4)) {
            v = (float)fmod(v + g_test_shift.add, 86400.0);   // the seconds only: the game moves the block fields
            wr(g_clock, &v, 4);
            rt_log("coop: test shift: reference clock +%.0f s", g_test_shift.add);
        }
        g_test_shift.done = 1;
    }
}

// ---- TASK-117: a rest (campfire, bed, inn) skips the time for everyone
// The game's rest: an event flow's EventTrigger_SetTime runs setTime main+0xb6bff8(clock, advance 1, day -1, s0 = target
// seconds), hooked at main+0x21cd7a0 (coop_hooks.c host_set_time; docs/notes/rest-time-skip.md). The resting game's own call
// runs as always; then the reference's clock takes the same rest: the reference's own rest is the world's already (the others
// follow its C lines), another player's goes to the reference as an r line and the reference runs the same setTime on its
// clock-update thread (coop_rest_apply), so its midnight, Blood Moon put-off and day count go by the game's own rules
// (a Blood Moon a rest crosses is put off, never started inside it; rest-time-skip.md 1.3). Until the reference's C lines
// carry the next rest number, the resting game does not take the reference's clock (it would be set back for a moment).
#define SET_TIME_FN 0x7000b6bff8ull         // setTime(clock, advance, day, s0 seconds)
#define ENV_ROOT 0x700395dc20ull            // [[it]]+0x98 = the clock object (g_clock = its +0x28)
#define CLOCK_OBJ_AT 0x98
#define CLOCK_SECS_AT 0x28
static uint64_t g_rest_ev;                  // g_lock: the running event whose rest was taken (bed and inn flows set the time twice)

// The running event ([[main+0x395dff8]]+0x58, 0: none), as Link's own "no event" check reads it.
static uint64_t running_event(void) {
    uint64_t mgr = 0, ev = 0;
    if (rd(0x700395dff8ull, &mgr, 8) && mgr && rd(mgr, &mgr, 8) && mgr) rd(mgr + 0x58, &ev, 8);
    return ev;
}

// Which event flow runs the setTime (Fable static read checked by saito, 2026-12-01; local report
// coop/re/rest-event/report.md, docs/notes/coop-world-reference.md). The event object is a stack of entries: the top one is
// [[ev+0xeb8] + 8*u32[ev+0xf18]] (count s32 [ev+0xeb0]), as the game's getter main+0x2b3b15c reads it. A flowchart entry
// (vtable main+0x394cde8) holds the evfl FlowchartContext at +0x3d8: its nodes at [entry+0x410] (s32 count +0x418), 0x20
// bytes each (+0 the FlowchartObj, whose +0 is the ResFlowchart; +0x14 u16 the current event; +0x1a u8 state, 3 = an action
// running, 2..4 handled). ResFlowchart: +0x20 its name, +0x28 actors (0x38 each, +0x18 their action names), +0x30 events
// (0x28 each: +8 u8 type 0 = action, +0xc u16 actor, +0xe u16 action). Names are a u16 length and the characters.
// The node whose current action is EventTrigger_SetTime names the flow file: DmF_SY_Camp, DmF_SY_SleepBed, or
// DmF_SY_SleepHotel (an inn's sub-flow under the innkeeper's talk event: the entry's own name would be the NPC's).
#define EVENT_FLOWCHART_VT 0x700394cde8ull
static int evfl_str(uint64_t a, char *out, size_t cap) {
    uint16_t n = 0;
    if (!a || !rd(a, &n, 2) || !cap || n >= cap) return 0;
    if (n && !rd(a + 2, out, n)) return 0;
    out[n] = 0;
    return 1;
}
uint64_t coop_rest_event(int *rest, char *flow, size_t cap) {
    static const char *const kRestFlows[] = {"DmF_SY_Camp", "DmF_SY_SleepBed", "DmF_SY_SleepHotel"};
    *rest = 0;
    snprintf(flow, cap, "?");
    uint64_t ev = running_event(), arr = 0, entry = 0, vt = 0, nodes = 0;
    int32_t cnt = 0, n = 0;
    uint32_t idx = 0;
    if (!ev || !rd(ev + 0xeb8, &arr, 8) || !arr || !rd(ev + 0xeb0, &cnt, 4) || !rd(ev + 0xf18, &idx, 4) || cnt < 1 ||
        (uint32_t)cnt <= idx || !rd(arr + 8ull * idx, &entry, 8) || !entry || !rd(entry, &vt, 8))
        return ev;
    if (vt != EVENT_FLOWCHART_VT || !rd(entry + 0x410, &nodes, 8) || !nodes || !rd(entry + 0x418, &n, 4)) return ev;
    for (int i = 0; i < n && i < 512; i++) {
        uint64_t node = nodes + 0x20ull * (uint64_t)i, obj = 0, fc = 0, evs = 0, actors = 0, acts = 0, an = 0;
        uint8_t st = 0, type = 1;
        uint16_t ei = 0, ai = 0, ac = 0;
        char name[40];
        if (!rd(node + 0x1a, &st, 1) || st < 2 || st > 4 || !rd(node, &obj, 8) || !obj || !rd(obj, &fc, 8) || !fc ||
            !rd(node + 0x14, &ei, 2) || !rd(fc + 0x30, &evs, 8) || !evs)
            continue;
        uint64_t e = evs + 0x28ull * ei;
        if (!rd(e + 8, &type, 1) || type != 0 || !rd(e + 0xc, &ai, 2) || !rd(e + 0xe, &ac, 2) || !rd(fc + 0x28, &actors, 8) ||
            !actors || !rd(actors + 0x38ull * ai + 0x18, &acts, 8) || !acts || !rd(acts + 8ull * ac, &an, 8) ||
            !evfl_str(an, name, sizeof name) || strcmp(name, "EventTrigger_SetTime"))
            continue;
        uint64_t fn = 0;
        if (!rd(fc + 0x20, &fn, 8) || !evfl_str(fn, flow, cap)) continue;
        for (size_t k = 0; k < sizeof kRestFlows / sizeof kRestFlows[0]; k++) *rest |= !strcmp(flow, kRestFlows[k]);
        return ev;
    }
    return ev;
}

// From coop_hooks.c host_set_time, after the game's own setTime ran in this game: ev the running event, rest = it is a rest
// flow (story flows use the same action: those stay this game's own, as before), before = the clock before, target = the
// rest's time of day.
void coop_rest_set_time(uint64_t ev, int rest, const char *flow, float before, float target) {
    if (!g_role) return;
    if (!rest) {
        rt_log("coop: the time set to %.0f s by event '%s': not a rest, not shared", target, flow);
        return;
    }
    plat_mutex_lock(&g_lock);
    int again = ev && ev == g_rest_ev;   // the second setTime of the same sleep (same target): the rest is taken already
    g_rest_ev = ev;
    int ref = world_ref(), gen = g_ref_gen, sent = 0, cleared = 0;
    if (again) {}
    else if (ref) g_ref_gen = ++gen;   // our rest is the world's: the others follow our C lines (with the new number)
    else if (g_joined && g_have_id && g_ref_id >= 0) {
        // our own midnight inside setTime may have set this save's Blood Moon for tonight (its day count, 0x800); the rest
        // flow asks IsBloodyMoonDay right after and would play one here alone. The Blood Moon is the reference's (TASK-111).
        uint32_t fl;
        if (!g_bm_pending && g_clock && rd(g_clock - FLAGS_BEFORE, &fl, 4) && (fl & (F_BLOOD_DAY | F_BLOOD_LATER))) {
            uint32_t v = fl & ~(uint32_t)(F_BLOOD_DAY | F_BLOOD_LATER);
            wr(g_clock - FLAGS_BEFORE, &v, 4);
            cleared = 1;
        }
        char line[80];
        size_t n = (size_t)snprintf(line, sizeof line, "r %.3f %.3f %d %d\n", target, before, gen, g_my_id);
        if (g_nout + n <= sizeof g_out) memcpy(g_out + g_nout, line, n), g_nout += n, sent = 1, g_rest_hold = gen;
    }
    plat_mutex_unlock(&g_lock);
    if (again) rt_log("coop: rest '%s' sets the time again (%.0f s): taken already", flow, target);
    else if (ref) rt_log("coop: our rest '%s' (%.0f s -> %.0f s) is the world's: everyone follows (rest %d)", flow, before, target, gen);
    else if (sent) rt_log("coop: our rest '%s' (%.0f s -> %.0f s): to the world reference (player %d)%s", flow, before, target, g_ref_id,
                          cleared ? "; this save's own Blood Moon flag called off" : "");
    else rt_log("coop: our rest '%s' (%.0f s -> %.0f s): not shared (no world reference)", flow, before, target);
}

// From coop_hooks.c, on the clock-update thread (the WorldMgr update, before its clock update): another player's rest that
// rest_request kept, applied by the game's own setTime on our clock. Every register of the hook site is kept by the caller.
void coop_rest_apply(Cpu *c) {
    if (!g_rest_req.on) return;
    plat_mutex_lock(&g_lock);
    float target = g_rest_req.target;
    int gen = g_rest_req.gen, from = g_rest_req.from, ok = world_ref() && gen == g_ref_gen && g_clock;
    g_rest_req.on = 0;
    plat_mutex_unlock(&g_lock);
    uint64_t env = 0, clock = 0;
    if (ok && (!rd(ENV_ROOT, &env, 8) || !env || !rd(env, &env, 8) || !env || !rd(env + CLOCK_OBJ_AT, &clock, 8) ||
               clock + CLOCK_SECS_AT != g_clock))
        ok = 0, rt_log("coop: rest of player %d not applied: the clock object is not the one we follow", from);
    if (!ok) return;
    float was = 0;
    rd(g_clock, &was, 4);
    uint32_t bits;
    memcpy(&bits, &target, 4);
    c->v[0] = bits;
    rt_call(c, SET_TIME_FN, 3, clock, (uint64_t)1, (uint64_t)0xffffffffu);   // advance mode, day -1 (keep), as the rest flow
    float now = 0;
    rd(g_clock, &now, 4);
    plat_mutex_lock(&g_lock);
    g_ref_gen = ++gen;
    plat_mutex_unlock(&g_lock);
    rt_log("coop: rest of player %d applied: our clock %.0f s -> %.0f s (rest %d): everyone follows", from, was, now, gen);
}

static void coop_tick_body(Cpu *c);
// The co-op frame (the game thread, once a frame), timed for the stutter report (coop_stutter.inc).
void coop_tick(Cpu *c) {
    uint64_t t0 = plat_now_ns();
    coop_tick_body(c);
    if (g_role && RT_V143) st_frame(plat_now_ns() - t0);
}
static void coop_tick_body(Cpu *c) {
    if (!g_role || !RT_V143) return;
    double t = now_s();
    coop_player_present();
    game_player_pose_note();   // TASK-179: where Link's model is, for the world-calc hooks' pose capture
    ST_PART(STP_PEERS, peer_actors_tick(c, t));   // PROP-010: remote players as actors (both roles)
    travelers_probe(c, t);   // TASK-180 probe (TOTK_COOP_PROBE_TRAVEL / TOTK_COOP_TRAVEL_TEST only)
    coop_strip_frame();   // coop_pause.c: an open strip's background follows the live picture (TASK-126)
    if (t < 0) return;
    {   // TOTK_COOP_TP_LOG=1 (research, TASK-050): every 10 s, the slots over Link's place, each with its velocity word
        static double every;
        static int on = -1;
        if (on < 0) on = cfg_get("TOTK_COOP_TP_LOG") && *cfg_get("TOTK_COOP_TP_LOG") == '1';
        uint64_t pl = on && t - every >= 10 ? player_actor() : 0, arr = pl ? body_array() : 0;
        float lp[3];
        if (arr && rd(pl + POS_AT, lp, 12) && rd(arr, g_body_buf, sizeof g_body_buf)) {
            every = t;
            char list[700];
            size_t len = 0;
            for (int i = 0; i < BODY_SLOTS && len + 48 < sizeof list; i++) {
                double sp[3];
                float v[3];
                memcpy(sp, g_body_buf + (size_t)i * BODY_SLOT + BODY_POS, 24);
                memcpy(v, g_body_buf + (size_t)i * BODY_SLOT + 0x34, 12);
                double dx = sp[0] - lp[0], dy = sp[1] - lp[1], dz = sp[2] - lp[2];
                if (fabs(dx) < 0.3 && fabs(dz) < 0.3 && dy > -0.3 && dy < 2.0)
                    len += (size_t)snprintf(list + len, sizeof list - len, " %d(%.2f up, v %.1e)", i, dy, fabs(v[0]) + fabs(v[1]) + fabs(v[2]));
            }
            uint64_t comp = 0, p1 = 0, p2 = 0, rb = 0;   // his rigid-body wrapper (TASK-050 research; see tp_set_transform's header)
            if (!(rd64(pl + 0x228, &comp) && rd64(comp + 0x50, &p1) && rd64(p1 + 0x20, &p2) && rd64(p2 + 0x150, &rb))) rb = 0;
            rt_log("coop: tp log t %.0f: Link %#llx (wrapper %#llx) at %.2f %.2f %.2f; slots over him:%s", t, (unsigned long long)pl,
                   (unsigned long long)rb, lp[0], lp[1], lp[2], list);
        }
    }
    {   // TOTK_COOP_TP_LOG=1 (research, TASK-050): each frame for TP_LOG_S from the teleport, Link's place
        static int tl = -1;
        static double tl_from = -1;
        if (tl < 0) tl = cfg_get("TOTK_COOP_TP_LOG") && *cfg_get("TOTK_COOP_TP_LOG") == '1';
        #define TP_LOG_S 12.0
        if (tl && g_test_tp.set && t >= g_test_tp.at && tl_from < 0) tl_from = t;
        uint64_t pl = tl && tl_from >= 0 && t - tl_from < TP_LOG_S ? player_actor() : 0;
        float lp[3];
        if (pl && rd(pl + POS_AT, lp, 12))
            rt_log("coop: tp log %.3f: actor %.2f %.2f %.2f, holding %d", t - tl_from, lp[0], lp[1], lp[2], g_test_tp.set);
    }
    if (g_test_tp.set && t >= g_test_tp.at) {
        uint64_t pl = player_actor();
        if (pl) {
            if (tp_set_transform(c, pl, g_test_tp.pos)) g_test_tp.moved++;
            else {
                static int said;
                if (said++ < 3) rt_log("coop: teleport: Link's physics object not found: not moved");
            }
        }
        if (t >= g_test_tp.at + (g_test_tp.hold > 0 ? g_test_tp.hold : 1)) {
            g_test_tp.set = 0;
            rt_log("coop: teleport to %.1f %.1f %.1f done (the engine's set-transform, %d frames)", g_test_tp.pos[0], g_test_tp.pos[1],
                   g_test_tp.pos[2], g_test_tp.moved);
            g_test_tp.moved = 0;
        }
    }
    save_point_tick();   // also with the game's own death: TOTK_LIFE_SET applies there
    solo_tick(t);   // TASK-169: which single-player areas are active, which builds hold a carry Korok (before every sender below)
    static int sets_done;   // research switches (game_flags.c): TOTK_FLAG_SET_AT seconds into the game, default 20
    if (!sets_done && g_save_known) {
        static double first;
        const char *at = cfg_get("TOTK_FLAG_SET_AT");
        if (!first) first = t;
        if (t - first >= (at && *at ? atof(at) : 20.0)) sets_done = 1, game_flags_test_sets();
    }
    ST_PART(STP_PROGRESS, coop_progress_tick(c));
    test_event_tick(c, t);
    enemy_test_tick(t);   // TASK-022 switches
    kill_self_tick(t);   // TASK-034 switch
    ST_PART(STP_WALK, enemy_walk_tick(c, t));   // TASK-030: the enemy list, lone deletes (guest), kills shared both ways
    enemy_owner_log_tick(t);   // TASK-047 step 1 (research switch)
    body_log_tick(t);   // TASK-024 switch
    coop_duel_tick(g_role == 1 ? 0 : g_my_id);
    static int objects_on = -1;   // TOTK_COOP_OBJECTS=0: objects not shared from or into this game (a safety valve)
    if (objects_on < 0) {
        const char *e = cfg_get("TOTK_COOP_OBJECTS");
        objects_on = !(e && !strcmp(e, "0"));
        if (!objects_on) rt_log("coop: objects not shared (TOTK_COOP_OBJECTS=0)");
    }
    int old_moves = objects_on && !p2_enabled();   // PROP-008: with the new physics sync (default) the old object movement sync is off;
                                                   // shared items, breakables and devices below still run (TOTK_COOP_OBJECTS=0 stops all)
    if (old_moves) impulses_apply(c), test_kick_tick(c, t);
    test_break_tick(c, t);   // TASK-025 research switches
    if (objects_on) ST_PART(STP_ITEMS, (items_tick(c, t), items_drive(c)));   // TASK-057: shared dropped items; PROP-010: thrown weapon copies on their rigid bodies (no lock held)
    if (objects_on) ore_follow_tick(t);   // TASK-137
    if (objects_on) ST_PART(STP_BREAKS, breaks_tick(c, t));   // TASK-058: breakables shared   // TASK-043: the others' pushes on what this game owns; the kick test
    if (old_moves) objects_send_tick(t), objects_follow_tick(c, t);
    if (objects_on && !dev2_on()) devices_send_tick(t), devices_follow_tick(c);   // the old V lines (without v2 / TOTK_COOP_DEVICES2=0)
    if (objects_on) flux_follow_tick(t);   // TASK-045: ordinary enemies' things (Flux Constructs are bosses: fought locally, PROP-008)
    ST_PART(STP_P2, p2_tick(c));   // PROP-008 / TASK-076: physics sync v2, default on (TOTK_COOP_P2=0: the old movement sync)
    glue_tick(c);   // PROP-011: glue made by a player, the same bond in every game
    if (objects_on) ST_PART(STP_DEV2, devices2_tick(c));   // devices on/off in every game, by key
    ST_PART(STP_TRIG, triggers_tick(c));   // TASK-175: shared triggers (map logic: doors open for everyone)
    test_build_tick(c, t);
    test_bond_tick(c, t);
    diff_tick(t);
    poke_tick(t);
    devmsg_tick(c, t);
    watch_tick(t);
    bbfind_tick(t);
    bbset_tick(t);
    respawn_tick();
    if (t >= g_next_link_log) {
        uint64_t pl = player_actor();
        float p[3];
        if (pl && rd(pl + POS_AT, p, 12)) {
            int life = -1;
            game_player_life(&life, NULL);
            uint64_t comps = 0, st = 0;   // research (J-012): his state word, [[actor+0x228]+0x1c8]+0x20
            uint32_t sw = 0;
            if (rd(pl + 0x228, &comps, 8) && comps && rd(comps + 0x1c8, &st, 8) && st) rd(st + 0x20, &sw, 4);
            rt_log("coop: Link at %.1f %.1f %.1f, life %d, state %08x, footprint dead %d", p[0], p[1], p[2], life, sw,
                   game_flag_get(FOOTPRINT_DEAD));
            static int probed;
            if (!probed++) {
                game_flags_probe(cfg_get("TOTK_ARRAY_PROBE"));
                int fairies = 0, slot = -1;   // research (J-012): the fairies Link carries, which revive him on their own
                char item[64];
                uint32_t names = game_flag_hash("Pouch.Material.Content.Name"), counts = 0xde2d8500u;   // the counts (coop-tests 97)
                for (int i = 0; i < 400 && game_str_array_get(names, i, item); i++)
                    if (!strcmp(item, "Animal_Insect_F")) game_int_array_get(counts, i, &fairies), slot = i;
                const char *gf = cfg_get("TOTK_COOP_GIVE_FAIRY");   // test switch: one fairy into the first empty slot
                if (gf && !strcmp(gf, "1") && slot < 0) {
                    int i = 0;   // the first empty slot, else the last one (a test profile's material is expendable)
                    while (i < 400 && game_str_array_get(names, i, item) && item[0]) i++;
                    if (i > 0 && !game_str_array_get(names, i, item)) i--;
                    // a full pouch refuses the slot past its end (coop-tests 63): then the last material is replaced
                    for (int tries = 0; tries < 2 && slot < 0 && i >= 0 && i < 400; tries++, i--)
                        if (game_str_array_set(names, i, "Animal_Insect_F") && game_int_array_set(counts, i, 1))
                            fairies = 1, slot = i;
                    i = slot >= 0 ? slot : i + 1;
                    rt_log("coop: test fairy into pouch slot %d (was '%s'): %s", i, item, slot == i ? "written" : "failed");
                }
                rt_log("coop: Link carries %d fair%s (pouch slot %d)", fairies, fairies == 1 ? "y" : "ies", slot);
            }
        }
        g_next_link_log = t + 5;
    }
    int blood_rise;   // TASK-111/117: this game's Blood Moon started this frame (watched in every role: a guest may become the reference)
    {
        static int now_was;
        uint32_t hf;
        int now = g_clock && rd(g_clock - FLAGS_BEFORE, &hf, 4) && (hf & F_BLOOD_NOW);
        blood_rise = now && !now_was, now_was = now;
    }
    if (g_rest_ev) {   // TASK-117: the rest's event is over: the next setTime is a new rest
        uint64_t ev = running_event();
        plat_mutex_lock(&g_lock);
        if (g_rest_ev && ev != g_rest_ev) g_rest_ev = 0;
        plat_mutex_unlock(&g_lock);
    }
    if (g_role == 2 && g_joined) coop_target_tick(player_actor(), my_id());   // TASK-119: every owner's enemies go for the nearest player
    if (g_role == 1) {
        uint64_t link = player_actor();
        coop_target_tick(link, 0);
        if (link && (g_test_ghost.on ? t >= g_test_ghost.at : g_test_spawn.done)) test_ghost(link, t);
        for (int k = 0; k < 2; k++) {
            TestSpawn *ts = k ? &g_test_spawn2 : &g_test_spawn;
            if (ts->name[0] && !ts->done &&
                (ts->after_guest ? g_guest_at >= 0 && t >= g_guest_at + ts->at : t >= ts->at)) {
                uint64_t pl = player_actor();
                float p[3], rot[9];
                if (pl && rd(pl + POS_AT, p, 12) && rd(pl + ROT_AT, rot, 36)) {
                    float fx = rot[2], fz = rot[8], l = sqrtf(fx * fx + fz * fz);
                    if (!(l > 1e-3f)) fx = 0, fz = 1, l = 1;
                    float at[3] = {p[0] + (float)ts->dist * fx / l, p[1] + 0.5f, p[2] + (float)ts->dist * fz / l};
                    CoopTag tag[COOP_PLAYERS];
                    if (ts->by_guest && coop_player_tags(tag, COOP_PLAYERS))
                        at[0] = tag[0].feet[0] + (float)ts->dist, at[1] = tag[0].feet[1] + 0.5f, at[2] = tag[0].feet[2];
                    ts->done = spawn(c, ts->name, at) != 0;
                    ts->at = t;
                }
            }
        }
        if (g_test_spawn.done && !g_paths_enemy && t > g_test_spawn.at + 1) {
            g_paths_enemy = each_actor(is_named, g_test_spawn.name);   // the newest of that name: the one just made
            if (!g_paths_enemy) g_paths_enemy = 1;   // not found: stop looking
        }
        if (g_test_delete.on && g_test_delete.name[0] && t >= g_test_delete.at) {
            g_test_delete.on = 0;
            Nearest nr = {.name = g_test_delete.name, .best = 1e30f};
            uint64_t pl = player_actor();
            if (pl && rd(pl + POS_AT, nr.from, 12)) each_actor(nearest_named, &nr);
            uint64_t a = nr.a;
            rt_log("coop: test delete of %s %#llx: %s", g_test_delete.name, (unsigned long long)a, a && actor_delete(c, a) ? "asked" : "refused");
        } else if (g_test_delete.on && g_paths_enemy > 1 && t >= g_test_spawn.at + g_test_delete.at) {
            g_test_delete.on = 0;
            int ok = actor_delete(c, g_paths_enemy);
            rt_log("coop: test delete of %s %#llx: %s", g_test_spawn.name, (unsigned long long)g_paths_enemy, ok ? "asked" : "refused");
        }
        hits_apply();   // the other players' hits on this game's enemies (TASK-047: every game)
        world_ref_tick(t, blood_rise);   // TASK-117: the host is the world reference
        mirrors_tick(c, t);   // TASK-047: the enemies a guest owns, shown here
        return;
    }
    // guest: the reference's clock and weather (unless this game is the reference, TASK-117), and the enemies it sees
    int ref = world_ref();
    if (ref) world_ref_tick(t, blood_rise);
    else coop_weather_tick(t);
    plat_mutex_lock(&g_lock);
    uint32_t flags = 0;
    int have_flags = g_clock && rd(g_clock - FLAGS_BEFORE, &flags, 4);
    int event = have_flags && (flags & F_BLOOD_NOW);   // our own Blood Moon is playing: hands off
    // TASK-111: waiting for our midnight of the reference's Blood Moon. TASK-117: a new reference still has the last one's
    // Blood Moon this way if it had not had it yet (g_bm_pending); otherwise its game's own Blood Moons are the session's.
    int hold = have_flags && (!ref || g_bm_pending) && guest_blood_tick(flags, event);
    if (!ref && g_rest_hold < 0 && g_have_host_clock && g_clock && !event && !hold) {   // TASK-117: not just after our own rest
        // the host's time now: what it sent, on by one in-game minute per real second since (CLOCK_RATE). Only the
        // seconds are written: the game moves its 3-hour block count and timer itself (engine-hooks.md run 5)
        float mine;
        double host = fmod(g_host_clock.secs + (t - g_host_clock_at) * CLOCK_RATE, 86400.0);
        if (rd(g_clock, &mine, 4)) {
            double d = fabs(mine - host);
            if (d > 43200) d = 86400 - d;   // across midnight
            static int still_said;
            int still = g_host_still_since >= 0 && t - g_host_still_since >= HOST_STILL_S;
            if (still != still_said)
                rt_log("coop: the host's clock %s", still ? "stands still (menu or game over): ours is left alone" : "moves again"),
                    still_said = still;
            // ours stands still too (our own menu or game over, test 31): setting it would only be undone next second
            static float mine_last;
            static double mine_still_since = -1;
            if (mine != mine_last) mine_last = mine, mine_still_since = -1;
            else if (mine_still_since < 0) mine_still_since = t;
            static int mine_said;
            int mine_still = mine_still_since >= 0 && t - mine_still_since >= HOST_STILL_S;
            if (mine_still != mine_said)
                rt_log("coop: our clock %s", mine_still ? "stands still (our menu or game over): not set" : "moves again"),
                    mine_said = mine_still;
            if (still || mine_still) host = mine, d = 0;   // nothing to set
            if (d > CLOCK_SLACK_S && !(g_host_clock.flags & F_BLOOD_NOW)) {   // TASK-111: a set over midnight starts no Blood Moon (flags off)
                float v = (float)host;
                wr(g_clock, &v, 4);
                mine_last = v;   // our own write is no sign that our clock moves
                rt_log("coop: clock set to the host's: %.0f s, was %.0f s", host, mine);
            }
        }
    }
    plat_mutex_unlock(&g_lock);
    hits_apply();   // TASK-047: the others' hits on the enemies this guest owns
    mirrors_tick(c, t);   // TASK-047: the others' enemies shown here (every game, not only a guest)
}

// TASK-047: the other games' enemies shown in this one (until TASK-047 only a guest ran this, for the host's enemies): bind or
// spawn each mirror's copy, follow its owner's pose and life. Every game runs it: a game mirrors the enemies another game owns.
// PROP-008 (Saito, 2026-11-28, after the Flux tests fx1-fx8): bosses are fought locally, in every game, as in single player; only
// their life is shared (mirror_life: damage here goes to the owner as "H", the owner's life comes back), so a boss dies everywhere
// together (confirmed bl1). A boss copy is not placed at its owner's pose, its AI is not synced, its owner decides no hits on others
// and a Flux Construct boss sends no block lines. Default on; TOTK_COOP_BOSS_LOCAL=0 turns it off. The bosses are the actors whose
// pack has the boss life gauge (Blackboard Life_Boss) or the boss battle presentation (BattlePresentationParam/Boss*): game data,
// made by work/physics-v2/tools (bosslist.txt, 82 actors in 1.4.3).
static const char *const kBossActors[] = {
    "Enemy_Army_Manager_005",
    "Enemy_Army_Manager_005_Uncleared",
    "Enemy_Army_Manager_100",
    "Enemy_Army_Manager_101",
    "Enemy_Army_Manager_102",
    "Enemy_Army_Manager_105",
    "Enemy_Army_Manager_107",
    "Enemy_Army_Manager_108",
    "Enemy_Army_Manager_110",
    "Enemy_Army_Manager_111",
    "Enemy_Army_Manager_112",
    "Enemy_Army_Manager_113",
    "Enemy_Army_Manager_115",
    "Enemy_Army_Manager_116",
    "Enemy_Army_Manager_117",
    "Enemy_Army_Manager_118",
    "Enemy_Army_Manager_119",
    "Enemy_Army_Manager_120",
    "Enemy_Army_Manager_121",
    "Enemy_Army_Manager_122",
    "Enemy_Army_Manager_123",
    "Enemy_Assassin_Senior",
    "Enemy_Dragon_Darkness",
    "Enemy_Dragon_Darkness_SecretStone",
    "Enemy_Dragon_Darkness_WeakPoint",
    "Enemy_Drake",
    "Enemy_Drake_Electric",
    "Enemy_Drake_Fire",
    "Enemy_Drake_Ice",
    "Enemy_Drake_Mix",
    "Enemy_DungeonBoss_Gerudo",
    "Enemy_DungeonBoss_Gerudo_Uncleared",
    "Enemy_DungeonBoss_Gerudo_Underground",
    "Enemy_DungeonBoss_Goron",
    "Enemy_DungeonBoss_Goron_Uncleared",
    "Enemy_DungeonBoss_Goron_Underground",
    "Enemy_DungeonBoss_Rito",
    "Enemy_DungeonBoss_Rito_Uncleared",
    "Enemy_DungeonBoss_Rito_Underground",
    "Enemy_DungeonBoss_Zonau",
    "Enemy_DungeonBoss_Zonau_Uncleared",
    "Enemy_DungeonBoss_Zora",
    "Enemy_DungeonBoss_Zora_Uncleared",
    "Enemy_DungeonBoss_Zora_Underground",
    "Enemy_Ganondorf",
    "Enemy_Ganondorf_Miasma",
    "Enemy_Giant_Bone",
    "Enemy_Giant_Bone_AllDay",
    "Enemy_Giant_Bone_Eye",
    "Enemy_Giant_Bone_Eye_AllDay",
    "Enemy_Giant_Junior",
    "Enemy_Giant_Junior_KeyCrystal",
    "Enemy_Giant_Middle",
    "Enemy_Giant_Senior",
    "Enemy_Golem_Fire",
    "Enemy_Golem_Fire_KeyCrystal",
    "Enemy_Golem_Fort_A",
    "Enemy_Golem_Fort_A_Wander",
    "Enemy_Golem_Ice",
    "Enemy_Golem_Ice_KeyCrystal",
    "Enemy_Golem_Junior",
    "Enemy_Golem_Junior_KeyCrystal",
    "Enemy_Golem_Middle",
    "Enemy_Golem_Senior",
    "Enemy_Kohga_Golem",
    "Enemy_Kohga_GolemRider",
    "Enemy_LikeLike_Tar",
    "Enemy_MiddleBoss_Goron",
    "Enemy_Mogurudo_Junior",
    "Enemy_Mogurudo_Middle",
    "Enemy_Mogurudo_Senior",
    "Enemy_PhantomGanon",
    "Enemy_Sandworm",
    "Enemy_Zonau_BlockMaster_Junior",
    "Enemy_Zonau_BlockMaster_Junior_Beginning",
    "Enemy_Zonau_BlockMaster_Middle",
    "Enemy_Zonau_BlockMaster_Senior",
    "Ganondorf_Miasma_Parturition",
    "MiasmaSwarm",
    "MiasmaSwarm_DekuTree",
    "MiasmaSwarm_LastDungeon",
    "Npc_Goron_Yunbo_Sage_Puppet"
};
static int boss_local(const char *name) {
    static int on = -1;
    if (on < 0) {
        const char *e = cfg_get("TOTK_COOP_BOSS_LOCAL");
        on = !(e && !strcmp(e, "0"));
        rt_log("coop: bosses %s", on ? "fought locally in each game, life shared (TOTK_COOP_BOSS_LOCAL=0 turns it off)" : "synced like other enemies");
    }
    if (!on || !name) return 0;
    for (size_t i = 0; i < sizeof kBossActors / sizeof kBossActors[0]; i++)
        if (!strcmp(name, kBossActors[i])) return 1;
    return 0;
}
// fix/coop-boss-parts, second rule: an unplaced enemy named after a listed boss ("<boss>_...", e.g. Enemy_DungeonBoss_Zora_Bullet_Shark:
// the game's own naming of a boss's parts). The creator rule (coop_spawn.inc boss_kid_note) is the primary one; the log says which
// matched, so this can go once the creator rule is seen catching every part.
static int boss_part_name(const char *name) {
    if (!boss_local(name) && name) {
        for (size_t i = 0; i < sizeof kBossActors / sizeof kBossActors[0]; i++) {
            size_t n = strlen(kBossActors[i]);
            if (!strncmp(name, kBossActors[i], n) && name[n] == '_') return boss_local(kBossActors[i]);
        }
    }
    return 0;
}
static void mirrors_tick(Cpu *c, double t) {
    plat_mutex_lock(&g_lock);
    float me[3];
    uint64_t pl = player_actor();
    int have_me = pl && rd(pl + POS_AT, me, 12);
    // A reload (this game's death warp, a save loaded) unloads the world and loads it again at new addresses; Link's actor
    // goes and comes back. Let every copy go at once, before the old actors' memory is written again (TASK-030).
    if (__atomic_exchange_n(&g_reload_flag, 0, __ATOMIC_ACQ_REL)) {
        mirrors_unbind_all("this game's death reload"), g_reload_t = t;
        g_nreload_old = 0;
        for (int i = 0; i < g_nwalk && g_nreload_old < (int)(sizeof g_reload_old / sizeof g_reload_old[0]); i++)
            g_reload_old[g_nreload_old++] = g_walk[i].a;
    }
    static uint64_t link_was;
    if (pl != link_was) {
        if (link_was) mirrors_unbind_all(pl ? "Link's actor changed (a reload)" : "no Link (a reload)");
        link_was = pl;
    }
    for (int i = 0; i < g_nmirror && pl; i++) {
        Mirror *m = &g_mirror[i];
        // TASK-047: this game owns that enemy now (its player came nearest and stayed): not a mirror here any more, its own AI
        // runs and this game sends it (the hand-over: its last life and pose were written while it was a mirror)
        if (m->phash && enemy_owner_ph(m->phash, m->pos, t) == my_id()) {
            if (m->local) {
                rt_log("coop: %s (player %d's, placement %016llx) is ours now: its own AI from here", m->name, m->from,
                       (unsigned long long)m->phash);
                mirror_unbind(m);
            }
            m->seen = 0;
            continue;
        }
        // how far the guest's own Link is from where the host has it
        float d = have_me ? sqrtf((me[0] - m->pos[0]) * (me[0] - m->pos[0]) + (me[1] - m->pos[1]) * (me[1] - m->pos[1]) +
                                  (me[2] - m->pos[2]) * (me[2] - m->pos[2]))
                          : 0;
        if (m->local) {
            // gone: not in an enemy walk made after it was bound (not a name read: freed memory still reads the name)
            const WalkEnemy *w = g_walk_at > m->bound_at ? walk_find(g_walk, g_nwalk, m->local) : NULL;
            if (g_walk_at > m->bound_at && (!w || strcmp(w->name, m->name))) {
                rt_log("coop: %s (host %#llx): its copy %#llx is gone here", m->name, (unsigned long long)m->host_id,
                       (unsigned long long)m->local);
                mirror_unbind(m);
                continue;
            }
            if (m->ours && have_me && d > MIRROR_FAR_M) {
                // one we spawned for an enemy the guest has walked away from: the guest's world would not have it loaded
                rt_log("coop: %s (host %#llx) is %.0f m from this Link: our copy %#llx %s", m->name, (unsigned long long)m->host_id,
                       d, (unsigned long long)m->local, actor_delete(c, m->local) ? "deleted" : "not deleted");
                mirror_unbind(m);
                continue;
            }
            if (t - m->seen > 3) continue;   // the host no longer sends it (dead or out of its range): leave it be
            float here[3], hr[9];
            if (t >= g_next_report && rd(m->local + POS_AT, here, 12) && rd(m->local + ROT_AT, hr, 36)) {
                // heading = the forward axis (third column) on the ground plane, as the test spawn uses it
                double turn = fabs(atan2(hr[2], hr[8]) - atan2(m->rot[2], m->rot[8])) * 180 / M_PI;
                if (turn > 180) turn = 360 - turn;
                rt_log("coop: %s mirror %.2f m and %.0f deg from the host's latest (before this frame's write), %.2f s since an update, "
                       "moved in %d of %d frames", m->name,
                       sqrtf((here[0] - m->pos[0]) * (here[0] - m->pos[0]) + (here[1] - m->pos[1]) * (here[1] - m->pos[1]) +
                             (here[2] - m->pos[2]) * (here[2] - m->pos[2])), turn, t - m->seen, m->moving, m->frames);
                m->frames = m->moving = 0;
            }
            if (m->body.actor != m->local && t - m->body_tried > 2 && !no_enemy_body()) {
                if (!body_find(m->local, &m->body, m->name)) m->body_tried = t;
            }
            if (boss_local(m->name)) {   // fought locally: only the shared life
                mirror_life(m, t);
                continue;
            }
            float at[3], turn[9];
            mirror_at(m, t, at, turn);
            m->frames++;
            if (fabsf(at[0] - m->last[0]) + fabsf(at[1] - m->last[1]) + fabsf(at[2] - m->last[2]) > 1e-3f) m->moving++;
            memcpy(m->last, at, 12);
            // Enemy copies stay on body_place (TASK-053, coop-tests 190 g53cmp vs b53cmp): an enemy copy's own AI and character
            // controller drive its body every step, so it is never asleep and the slot write holds it (0.0-1.0 m from the host's
            // pose); placed through the engine's set-transform instead, its AI's velocity carried it 10-16 m off between frames.
            if (m->body.actor == m->local && !body_place(&m->body, at, turn)) {   // find again
                m->body.actor = 0;
                // a multi-body kind's capsule goes back to where its own parts are at the next physics step when they are
                // elsewhere (coop-tests 177 c2): look again after the usual wait, not every frame (each look reads the body array)
                if (multi_body(m->name)) m->body_tried = t;
            }
            place(m->local, at);
            wr(m->local + ROT_AT, turn, 36);
            mirror_life(m, t);
            ai_follow(c, m);   // TASK-046 (TOTK_COOP_AI_SYNC=1)
            continue;
        }
        if (!have_me || d > MIRROR_NEAR_M) {
            m->near_since = 0;
            if (!m->far_said && t - m->seen < 1 && have_me)
                rt_log("coop: %s (host %#llx) is %.0f m from this Link: no copy until it is within %d m", m->name,
                       (unsigned long long)m->host_id, d, MIRROR_NEAR_M), m->far_said = 1;
            continue;
        }
        if (!m->near_since) m->near_since = t;
        m->far_said = 0;
        if (m->host_life == 0) continue;   // dying at the host: nothing to bind or spawn (its copy would only die again)
        if (!m->spawned_at && t - m->seen < 1) {
            // TASK-047: a placed enemy is this world's own twin with the same placement hash (identity by placement, not by name
            // and place); taken at once when it is in this game's walk
            if (m->phash) {
                const WalkEnemy *tw = NULL;
                for (int j = 0; j < g_nwalk && !tw; j++)
                    if (g_walk[j].phash == m->phash && !mirror_of(g_walk[j].a)) tw = &g_walk[j];
                if (tw) {
                    mirror_bind(m, tw->a, 0, t);
                    rt_log("coop: %s (player %d's) is %#llx here: its twin (placement %016llx)", m->name, m->from, (unsigned long long)tw->a,
                           (unsigned long long)m->phash);
                    continue;
                }
            }
            if (m->phash) {   // TASK-047 (185 r161: the host arrived by teleport, its own twins weren't streamed in yet, copies were
                // spawned, then its twins loaded too): a placed enemy exists in every world at its placement, so its twin is waited
                // for (bound above once this game's walk lists it), never replaced by a spawned copy (one beaten here stays beaten)
                if (!m->far_said) rt_log("coop: %s (player %d's, placement %016llx): waiting for its twin here to load (no copy for a placed enemy)",
                                         m->name, m->from, (unsigned long long)m->phash), m->far_said = 1;
                continue;
            }
            // the guest's world usually has the same enemy already (same map, same placement): use the nearest of that
            // name within bind_radius() not bound yet; spawn one only if none
            if (m->ekey) {   // TASK-164 (d): made by a placed maker: its twin here by the maker's key
                uint64_t tw = 0;
                for (int j = 0; j < g_nekey && !tw; j++)
                    if (g_ekey[j].key == m->ekey && !mirror_of(g_ekey[j].a)) tw = g_ekey[j].a;
                if (tw && m->from < my_id()) {   // the higher id takes its own over (as below)
                    mirror_bind(m, tw, 0, t);
                    rt_log("coop: %s (player %d's) is %#llx here: its twin by its maker's key %016llx", m->name, m->from, (unsigned long long)tw,
                           (unsigned long long)m->ekey);
                    continue;
                }
                if (tw) continue;   // ours has the same key: that player's game takes ours over as its copy; no copy of theirs here
            }
            Bind nb = {.name = m->name, .radius = bind_radius(m->name), .ekey = m->ekey};
            memcpy(nb.pos, m->pos, 12);
            for (int j = 0; j < g_nmirror; j++)
                if (g_mirror[j].local) nb.avoid[nb.navoid++] = g_mirror[j].local;
            // TASK-164: own unplaced enemies are this game's and sent too, so only one side may take its own over as the other's
            // copy: the game with the higher player id (else both would turn theirs into copies of each other and nobody sends)
            if (m->from < my_id()) each_actor(bind_match, &nb);
            uint64_t own = nb.best;
            if (own) {
                mirror_bind(m, own, 0, t);
                rt_log("coop: %s (host %#llx) is %#llx here, already in this world (%.1f m off)", m->name,
                       (unsigned long long)m->host_id, (unsigned long long)own, sqrtf(nb.best_d2));
            } else if (t - m->near_since < 2 || (g_reload_t >= 0 && t - g_reload_t < RELOAD_SPAWN_WAIT_S)) {
                // just came near, or just reloaded: the guest's world may still be loading its own copy, so wait before
                // spawning one
            } else {
                // TASK-022: why no own one matched: the nearest unbound one of that name within 300 m, and how far (flat)
                Bind wb = nb;
                wb.radius = 300, wb.best = 0, wb.best_d2 = 0;
                each_actor(bind_match, &wb);
                if (wb.best)
                    rt_log("coop: %s (host %#llx): no own one within %.0f m; the nearest own one is %#llx, %.1f m off (life %d)",
                           m->name, (unsigned long long)m->host_id, nb.radius, (unsigned long long)wb.best, sqrtf(wb.best_d2),
                           life_get(wb.best));
                else
                    rt_log("coop: %s (host %#llx): no own one within 300 m (host life %d)", m->name, (unsigned long long)m->host_id,
                           m->host_life);
                if (spawn(c, m->name, m->pos) != 0) m->spawned_at = t;
            }
        } else if (m->spawned_at) {
            Bind b = {.name = m->name};
            memcpy(b.pos, m->pos, 12);
            for (int j = 0; j < g_nmirror; j++)
                if (g_mirror[j].local) b.avoid[b.navoid++] = g_mirror[j].local;
            uint64_t a = each_actor(bind_match, &b);
            if (a) {
                double asked = m->spawned_at;
                mirror_bind(m, a, 1, t);
                rt_log("coop: %s (host %#llx) is %#llx here, %.1f s after the spawn", m->name,
                       (unsigned long long)m->host_id, (unsigned long long)a, t - asked);
            } else if (t - m->spawned_at > 5) m->spawned_at = 0;   // ask again
        }
    }
    if (t >= g_next_report) g_next_report = t + 5;
    plat_mutex_unlock(&g_lock);
}

// ---- network: text lines over TCP. Host -> guest: "C secs block block_time flags bloodmoons" each second, "E id name x y z r0..r8 life ms" for
// each enemy near the host's Link every COOP_SEND_MS (r = rotation; life -1 if not found; ms the host's clock). Guest -> host: "H id damage"
// when the guest's copy of a host enemy took damage (mirror_life).

static int send_all(coop_sock fd, const char *s) {
    size_t n = strlen(s);
    while (n) {
        coop_ssize k = coop_send(fd, s, n);
        if (k <= 0) return 0;
        s += k, n -= (size_t)k;
    }
    return 1;
}

// The host's enemies near its Link: looked for four times a second (the whole actor list), sent with each player update.
enum { ENEMY_SCAN_MS = 250 };
static uint64_t g_near[MAX_MIRROR];
static int g_nnear;
static int scan_enemy(uint64_t a, const char *name, void *ctx) {
    const float *me = ctx;
    float p[3];
    if (strncmp(name, "Enemy_", 6) || roaming_dragon(name) || !rd(a + POS_AT, p, 12)) return 0;   // TASK-180: not the dragons
    float dx = p[0] - me[0], dy = p[1] - me[1], dz = p[2] - me[2];
    if (dx * dx + dy * dy + dz * dz >= ENEMY_RANGE_M * ENEMY_RANGE_M) return 0;
    coop_target_enemy(a, name, p);
    if (g_nnear < MAX_MIRROR) g_near[g_nnear++] = a;
    return 0;
}
static void enemy_scan(double t) {
    uint64_t pl = player_actor();
    float me[3];
    g_nnear = 0;
    if (!pl || !rd(pl + POS_AT, me, 12)) return;
    coop_target_begin(me, t);
    each_actor(scan_enemy, me);
    coop_target_end();
}
// ---- enemy AI synced to the copies (TASK-046; PROP-005 "behaviour is state too"). An enemy's AI ("BSA", found by a static
// read of the code, confirmed live on a Flux Construct: coop-tests 184) has three layers: a brain picks a BrainVerb
// (u32 bsa+0x58; bsa = [[actor+0x228]+0x158]), a scheduler runs an action sequence for it, and five action slots each run an
// ActionVerb (Link's verb list; u32 [bsa+0x1f0+slot*8]+0x4c, 0x11c = none). The host sends its enemy's brain verb and slot
// verbs with each E line; a guest copy with TOTK_COOP_AI_SYNC=1 has its own brain held at 0 (the scheduler then picks
// nothing: main+0xad9844(bsa, 0, force 1)) and is asked for each host slot verb when it changes, through the game's own
// request (main+0x50ad74(bsa, ActionVerbArgs*, force 1), as the AI nodes ExecuteBSASetActionVerb* do; args as the native
// example main+0x185d22c). Copying the AI's memory is not possible (process-local pointers, timers); requests are.
#define BSA_BRAIN_SET 0x7000ad9844ull
#define BSA_VERB_SET 0x700050ad74ull
#define FORM_SET 0x700088d524ull     // (bsa+0x1a88, const char **key, 1): the game's form change
#define FORM_APPLY 0x700088d794ull   // (bsa): the form's brain/action verb attributes
#define VERB_TRANSFORM 117   // ActionVerb Transform (Flux Constructs)
#define VERB_NONE 0x11c
static uint64_t ai_bsa(uint64_t a) {
    uint64_t comps = 0, bsa = 0;
    return rd(a + 0x228, &comps, 8) && comps && rd(comps + 0x158, &bsa, 8) ? bsa : 0;
}
static int ai_state(uint64_t a, int *brain, int verb[5]) {
    uint64_t bsa = ai_bsa(a);
    uint32_t v;
    if (!bsa || !rd(bsa + 0x58, &v, 4)) return 0;
    *brain = (int)v;
    for (int i = 0; i < 5; i++) {
        uint64_t slot = 0;
        verb[i] = rd(bsa + 0x1f0 + (uint64_t)i * 8, &slot, 8) && slot && rd(slot + 0x4c, &v, 4) ? (int)v : -1;
    }
    return 1;
}
static int ai_sync_on(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = cfg_get("TOTK_COOP_AI_SYNC");
        on = e && *e == '1';
        if (on) rt_log("coop: AI sync on (TOTK_COOP_AI_SYNC=1): enemy copies do what the host's enemies do");
    }
    return on;
}
// Guest, the game thread, per enemy copy (under g_lock).
static void ai_follow(Cpu *c, Mirror *m) {   // the replay moved into the copy's own AI step (coop_ai_step)
    (void)c, (void)m;
}

// An int of an actor's AI blackboard by name: bb = [[[actor+0x228]+0]+0x10], ints: count u32 [bb+0x98], names char*[] at
// [bb+0xa0], values i32[] at [bb+0xb0] (TASK-046, coop-tests 184; TASK-014's bool layout one section on). Address of the
// value (0 when not there), and the value into *v.
static uint64_t ai_bb_int(uint64_t a, const char *name, int *v) {
    uint64_t comps = 0, ai = 0, bb = 0, names = 0, vals = 0;
    uint32_t n = 0;
    if (!rd(a + 0x228, &comps, 8) || !comps || !rd(comps, &ai, 8) || !ai || !rd(ai + 0x10, &bb, 8) || !bb || !rd(bb + 0x98, &n, 4) ||
        n > 256 || !rd(bb + 0xa0, &names, 8) || !names || !rd(bb + 0xb0, &vals, 8) || !vals)
        return 0;
    for (uint32_t i = 0; i < n; i++) {
        uint64_t sp = 0;
        char nm[40] = "";
        if (!rd(names + 8 * i, &sp, 8) || !sp || !rd(sp, nm, sizeof nm - 1)) continue;
        nm[39] = 0;
        if (strcmp(nm, name)) continue;
        uint64_t at = vals + 4 * i;
        int32_t x;
        if (!rd(at, &x, 4)) return 0;
        if (v) *v = x;
        return at;
    }
    return 0;
}

// Host: "Y <enemy> <slot> <0x60 bytes of the slot's last request as hex> <variation string or ->" for every slot whose verb
// changed (or once a second): a bare verb isn't enough, a Flux Construct's commands carry a variation string and target
// positions (ai46a: asking a Construct copy for verb 117 with default args crashed the guest in game code).
static size_t ai_request_lines(uint64_t a, char *out, size_t cap) {
    static struct { uint64_t a; int verb[5]; double at[5]; } seen[64];
    static int next;
    uint64_t bsa = ai_bsa(a);
    if (!bsa) return 0;
    int k = 0;
    while (k < 64 && seen[k].a != a) k++;
    if (k == 64) k = next, next = (next + 1) % 64, memset(&seen[k], 0, sizeof seen[k]), seen[k].a = a, seen[k].verb[0] = seen[k].verb[1] = seen[k].verb[2] = seen[k].verb[3] = seen[k].verb[4] = -2;
    double t = now_s();
    size_t len = 0;
    for (int i = 0; i < 5 && len + 300 < cap; i++) {
        uint64_t slot = 0;
        uint8_t req[0x60];
        uint32_t v;
        if (!rd(bsa + 0x1f0 + (uint64_t)i * 8, &slot, 8) || !slot || !rd(slot + 0x4c, &v, 4) || !rd(slot, req, sizeof req)) continue;
        if ((int)v == seen[k].verb[i] && t - seen[k].at[i] < 1.0) continue;
        seen[k].verb[i] = (int)v, seen[k].at[i] = t;
        char hex[0x60 * 2 + 1], str[64] = "-";
        for (int j = 0; j < 0x60; j++) snprintf(hex + j * 2, 3, "%02x", req[j]);
        uint64_t sp = 0;
        uint8_t has = 0;
        if (rd(slot + 0x40, &has, 1) && has && rd(slot + 0x38, &sp, 8) && sp) {
            char tmp[64] = "";
            if (rd(sp, tmp, sizeof tmp - 1)) {
                tmp[63] = 0;
                int ok = tmp[0] != 0;
                for (int q = 0; tmp[q]; q++) ok &= tmp[q] > 32 && tmp[q] < 127;
                if (ok) snprintf(str, sizeof str, "%s", tmp);
            }
        }
        len += (size_t)snprintf(out + len, cap - len, "Y %llx %d %s %s\n", (unsigned long long)a, i, hex, str);
    }
    {   // the form key and the transform ints (TASK-046: a Construct copy's Transform needs them; its other commands the key)
        static const char *const tr_names[3] = {"PrevTransformType", "NextTransformType", "RequestTransformType"};
        int tr[3] = {-9, -9, -9};
        for (int q = 0; q < 3; q++) ai_bb_int(a, tr_names[q], &tr[q]);
        char key[48] = "-";
        uint64_t kp = 0;
        if (rd(bsa + 0x2628, &kp, 8) && kp) {
            char tmp[48] = "";
            if (rd(kp, tmp, sizeof tmp - 1)) {
                tmp[47] = 0;
                int ok = tmp[0] != 0;
                for (int q = 0; tmp[q]; q++) ok &= tmp[q] > 32 && tmp[q] < 127;
                if (ok) snprintf(key, sizeof key, "%s", tmp);
            }
        }
        static struct { uint64_t a; int tr[3]; char key[48]; double at; } zs[64];
        static int zn;
        int z = 0;
        while (z < 64 && zs[z].a != a) z++;
        if (z == 64) z = zn, zn = (zn + 1) % 64, memset(&zs[z], 0, sizeof zs[z]), zs[z].a = a;
        if (memcmp(zs[z].tr, tr, sizeof tr) || strcmp(zs[z].key, key) || t - zs[z].at >= 1.0) {
            memcpy(zs[z].tr, tr, sizeof tr), snprintf(zs[z].key, sizeof zs[z].key, "%s", key), zs[z].at = t;
            if (len + 120 < cap)
                len += (size_t)snprintf(out + len, cap - len, "Z %llx %s %d %d %d\n", (unsigned long long)a, key, tr[0], tr[1], tr[2]);
        }
    }
    return len;
}
static const char *ai_intern(const char *s) {   // a string the game may keep a pointer to: never freed
    static char *pool[256];
    static int n;
    for (int i = 0; i < n; i++)
        if (!strcmp(pool[i], s)) return pool[i];
    if (n == 256) return NULL;
    pool[n] = strdup(s);
    return pool[n++];
}
// Guest (the network thread): a host slot request.
static void ai_request_line(const char *line) {
    unsigned long long id = 0;
    int slot = -1;
    char hex[0x60 * 2 + 2], str[64];
    if (sscanf(line, "Y %llx %d %193s %63s", &id, &slot, hex, str) != 4 || slot < 0 || slot > 4 || strlen(hex) != 0x60 * 2) return;
    uint8_t req[0x60];
    for (int j = 0; j < 0x60; j++) {
        unsigned b;
        if (sscanf(hex + j * 2, "%2x", &b) != 1) return;
        req[j] = (uint8_t)b;
    }
    const char *is = strcmp(str, "-") ? ai_intern(str) : NULL;
    plat_mutex_lock(&g_lock);
    for (int i = 0; i < g_nmirror; i++)
        if (g_mirror[i].host_id == id) {
            memcpy(g_mirror[i].ai_req[slot], req, sizeof req), g_mirror[i].ai_str[slot] = is, g_mirror[i].ai_req_have[slot] = 1;
            break;
        }
    plat_mutex_unlock(&g_lock);
}

// Guest (the network thread): the host's form key and transform ints.
static void ai_form_line(const char *line) {
    unsigned long long id = 0;
    char key[48];
    int tr[3];
    if (sscanf(line, "Z %llx %47s %d %d %d", &id, key, &tr[0], &tr[1], &tr[2]) != 5) return;
    const char *k = strcmp(key, "-") ? ai_intern(key) : NULL;
    plat_mutex_lock(&g_lock);
    for (int i = 0; i < g_nmirror; i++)
        if (g_mirror[i].host_id == id) {
            g_mirror[i].ai_form = k, memcpy(g_mirror[i].ai_tr, tr, sizeof tr), g_mirror[i].ai_tr_have = 1;
            break;
        }
    plat_mutex_unlock(&g_lock);
}

// The copy's own AI step (coop_hooks.c host_ai_step, main+0x43c7d4, x0 = its BSA): with TOTK_COOP_AI_SYNC=1, a copy of the
// host's enemy first takes the host's form key and transform ints, has its own brain held at none, and is asked for each
// host slot request not yet replayed: here, inside its own AI step, as the game's own nodes ask (from the frame hook the
// requests raced its AI tick: the copy's Transform crashed the guest, ai46a/ai46b, a freed node).

void coop_ai_step(Cpu *c, uint64_t bsa) {
    if (!g_role || !ai_sync_on()) return;   // TASK-047: any game's copies (a mirror's local), not only a guest's
    uint64_t actor = 0;
    if (!rd(bsa + 0x18, &actor, 8) || !actor) return;
    struct { int slot, verb; uint8_t raw[0x60]; const char *str; } todo[5];
    int ntodo = 0, have_tr = 0, tr[3], held_said = 0, host_brain = 0, transforming = 0;
    const char *form = NULL, *form_set = NULL;
    int brain_set = -1;
    char name[48] = "";
    plat_mutex_lock(&g_lock);
    Mirror *m = NULL;
    for (int i = 0; i < g_nmirror && !m; i++)
        if (g_mirror[i].local == actor && g_mirror[i].ai_have) m = &g_mirror[i];
    if (m) {
        snprintf(name, sizeof name, "%s", m->name);
        form = m->ai_form, form_set = m->ai_form_set, brain_set = m->ai_brain_set, have_tr = m->ai_tr_have, memcpy(tr, m->ai_tr, sizeof tr);
        held_said = m->ai_held, m->ai_held = 1;
        host_brain = m->ai_brain, transforming = m->ai_verb[0] == VERB_TRANSFORM;
        for (int i = 0; i < 5; i++) {
            int v = m->ai_verb[i];
            uint32_t rv = 0;
            if (v <= 0 || v == VERB_NONE || v == m->ai_done[i] || !m->ai_req_have[i]) continue;
            if (v == VERB_TRANSFORM) { m->ai_done[i] = v; continue; }   // never asked for directly: see below
            memcpy(&rv, m->ai_req[i] + 0x4c, 4);
            if ((int)rv != v) continue;
            todo[ntodo].slot = i, todo[ntodo].verb = v, todo[ntodo].str = m->ai_str[i];
            memcpy(todo[ntodo].raw, m->ai_req[i], 0x60), ntodo++;
            m->ai_done[i] = v;
        }
    }
    plat_mutex_unlock(&g_lock);
    if (!m) return;
    if (form && form != form_set) {
        // The form through the game's own setter (Fable static read, TASK-046 notes): 0x88d524(bsa+0x1a88, &key, 1) sets the key
        // (+0x2628, compared by pointer with the default literal, then by content: our interned string is fine), the
        // form-changed flag and each brain verb's per-form ActionSeq container; 0x88d794(bsa) applies the form's verb
        // attributes; then [bsa+0x24] |= 0x4000, as the game's callers do (0x1860e08..). Poking +0x2628 alone (ai46a..e)
        // left the old form's containers: every real Construct command crashed the copy.
        static const char *keyslot;
        keyslot = form;
        rt_call(c, FORM_SET, 3, bsa + 0x1a88, (uint64_t)(uintptr_t)&keyslot, (uint64_t)1);
        rt_call(c, FORM_APPLY, 1, bsa);
        uint32_t f24 = 0;
        if (rd(bsa + 0x24, &f24, 4)) f24 |= 0x4000, wr(bsa + 0x24, &f24, 4);
        plat_mutex_lock(&g_lock);
        for (int i = 0; i < g_nmirror; i++)
            if (g_mirror[i].local == actor) g_mirror[i].ai_form_set = form;
        plat_mutex_unlock(&g_lock);
        rt_log("coop: AI sync: %s %#llx: form %s (the game's form change)", name, (unsigned long long)actor, form);
    }
    if (have_tr) {
        static const char *const tr_names[3] = {"PrevTransformType", "NextTransformType", "RequestTransformType"};
        for (int q = 0; q < 3; q++) {
            int cur;
            uint64_t at = ai_bb_int(actor, tr_names[q], &cur);
            if (at && cur != tr[q] && tr[q] != -9) wr(at, &tr[q], 4);
        }
    }
    uint32_t brain = 0;
    static int brain_mode = -1;   // TOTK_COOP_AI_MODE=brain: copies only run their own brain on the host's brain verb (no slot
    if (brain_mode < 0) {         // requests: asked for directly, any real Flux Construct command crashed the copy, ai46a..e)
        const char *e = getenv("TOTK_COOP_AI_MODE");   // default brain (Fable: the per-form actionseqs then ask for the
        brain_mode = !(e && !strcmp(e, "slots"));       // actions themselves); "slots" = replay the host's slot requests
        if (brain_mode) rt_log("coop: AI sync: brain mode: copies run their own brain on the host's brain verb, no slot requests");
    }
    if (brain_mode || transforming) {
        // Transform (verb 117) asked for directly crashed the copy every time (ai46a/b/d: the AINB node update on a null
        // child, x30 main+0x1ddc, also from inside its own AI step). So while the host's enemy transforms, the copy runs
        // its own brain on the host's brain verb with the host's transform ints set above: its brain asks for Transform
        // itself (ToArms/Hide run the container Zonau_BlockMaster_Transform). Held at none again once slot 0 moves on.
        if (host_brain >= 0 && host_brain != brain_set) {   // on change only (0xad9844 applies at once)
            rt_call(c, BSA_BRAIN_SET, 3, bsa, (uint64_t)(uint32_t)host_brain, (uint64_t)1);
            plat_mutex_lock(&g_lock);
            for (int i = 0; i < g_nmirror; i++)
                if (g_mirror[i].local == actor) g_mirror[i].ai_brain_set = host_brain;
            plat_mutex_unlock(&g_lock);
            static int said;
            if (said++ < 40) rt_log("coop: AI sync: %s %#llx: its own brain on the host's (verb %d)",
                                    name, (unsigned long long)actor, host_brain);
        }
        return;
    }
    if (rd(bsa + 0x58, &brain, 4) && brain != 0) {
        rt_call(c, BSA_BRAIN_SET, 3, bsa, (uint64_t)0, (uint64_t)1);
        if (!held_said) rt_log("coop: AI sync: %s %#llx: its own brain (verb %u) held at none: it follows the host's actions", name,
                               (unsigned long long)actor, brain);
    }
    for (int k = 0; k < ntodo; k++) {
        static struct { uint8_t raw[0x60]; } args;
        memcpy(args.raw, todo[k].raw, sizeof args.raw);
        uint64_t sp = (uint64_t)(uintptr_t)todo[k].str, zero = 0;
        uint8_t has = sp != 0;
        uint32_t w = (uint32_t)todo[k].slot;
        memcpy(args.raw + 0x38, &sp, 8), memcpy(args.raw + 0x40, &has, 1), memcpy(args.raw + 0x58, &zero, 8), memcpy(args.raw + 0x48, &w, 4);
        rt_call(c, BSA_VERB_SET, 3, bsa, (uint64_t)(uintptr_t)&args, (uint64_t)1);
        static int said;
        if (said++ < 60) rt_log("coop: AI sync: %s %#llx slot %d: the host's verb %d asked for in its AI step (form %s)", name,
                                (unsigned long long)actor, todo[k].slot, todo[k].verb, form ? form : "-");
    }
}

// ---- TASK-045: an ordinary enemy's things (what it holds, throws or fires) follow the owner's ("F" lines, part_lines and
// flux_follow_tick below). The Flux Construct block sync that lived here (PROP-005 step 3, TASK-045/046 beams, block attacks
// and strikes) was removed 2026-12-01: every Flux Construct is a boss, fought locally in each game with only its life shared
// (PROP-008), and the leftover sync pinned Saito's own Flux Construct I to Dani's and broke the fight. The names below keep
// their old "flux" prefix.
#define FLUX_DELAY_S MIRROR_DELAY_S   // a thing is shown as far behind as its enemy (its copy), between the owner's last two poses
enum { FLUX_BLOCKS = 96 };
typedef struct { uint64_t enemy, id; float pos[3], rot[9], prev_pos[3], prev_rot[9]; double seen, prev_seen; int have_prev; uint64_t local; Body body; double body_tried;
                 char part[40]; } FluxBlock;   // part: the enemy's thing (TASK-045)
static FluxBlock g_flux[FLUX_BLOCKS];   // the owners' things (g_lock)
// The Construct's own parts in their own order: the game keeps {parent, child} links (16 bytes each) in a table reached as
// [[core+0x168]+0x2c8]; the core's links, in table order, are its blocks (27 for a Flux Construct I, the same order in
// every game; a slot keeps its index when the Construct makes that block again). Found live 2026-11-26 (fluxlinks.py):
// stable over time, exactly the Construct's blocks. FLUX_LINKS_SPAN bytes of the table are read.
#define FLUX_LINKS_SPAN 0x4000
static int flux_children(uint64_t core, uint64_t *out, int max) {
    uint64_t c1 = 0, P = 0;
    if (!rd(core + 0x168, &c1, 8) || !c1 || !rd(c1 + 0x2c8, &P, 8) || !P) return 0;
    static __thread uint64_t buf[FLUX_LINKS_SPAN / 8];
    if (!rd(P, buf, sizeof buf)) return 0;
    int n = 0;
    for (int i = 0; i + 1 < FLUX_LINKS_SPAN / 8 && n < max; i++)
        if (buf[i] == core && buf[i + 1] > 0x100000000ull && buf[i + 1] < 0x800000000000ull) out[n++] = buf[i + 1], i++;
    return n;
}


// Host (the send thread): the F lines of the enemies it sends (their things).
static size_t part_lines(char *out, size_t cap);   // below (TASK-045)
static size_t flux_lines(char *out, size_t cap, double t) {   // TASK-045: ordinary enemies' things only; a Flux Construct sends
    (void)t;                                                       // nothing (a boss, fought locally in each game, PROP-008)
    return part_lines(out, cap);
}
// ---- TASK-045 (PROP-005 stage 3, rest): an ordinary enemy's own things, what it holds, throws or fires (a Bokoblin's rock,
// a Construct's rocket), found by the game's own links: the enemy's {parent, child} entries in the link table
// (flux_children), kept for the thing's lifetime by address + name (a thrown rock leaves the link list when it is let go:
// soak44), so each enemy has its things in the order first seen. The owner sends each thing while it is let go (out of the
// enemy's live links: in flight, lying, burning) as "F <enemy> <n> pose <name>", n = its number among the enemy's things of
// that name; the other games pin the same-numbered thing of that name of their copy of the enemy to it (flux_follow_tick),
// so the copy's own rock leaves its hand and flies where the owner's does. Never a loose copy: a game whose copy has no
// such thing shows none (counted: "no thing of its own"). Things held in the hand follow the hand (both games' enemy
// bodies already match), so they are not sent. Enemies (a Moblin's thrown Bokoblin) and placed things are not parts.
// TOTK_COOP_PARTS=0 turns it off.
#define PARTS_ENEMIES 32
#define PARTS_PER 16
static struct { uint64_t enemy; uint64_t a[PARTS_PER]; char nm[PARTS_PER][40]; int n; double seen; } g_ekids[PARTS_ENEMIES];
static int parts_on(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = cfg_get("TOTK_COOP_PARTS");
        on = !(e && *e == '0');
    }
    return on;
}
// An enemy's things, kept (sticky); returns the entry, or -1. live/nlive: its links now.
static int parts_kept(uint64_t enemy, uint64_t *live, int *nlive) {
    double t = now_s();
    int k = -1, fr = -1;
    for (int i = 0; i < PARTS_ENEMIES && k < 0; i++) {
        if (g_ekids[i].enemy == enemy) k = i;
        else if (fr < 0 && (!g_ekids[i].enemy || t - g_ekids[i].seen > 10)) fr = i;
    }
    *nlive = flux_children(enemy, live, PARTS_PER * 2);
    if (k < 0) {
        if (fr < 0 || *nlive <= 0) return -1;
        k = fr, memset(&g_ekids[k], 0, sizeof g_ekids[k]), g_ekids[k].enemy = enemy;
    }
    g_ekids[k].seen = t;
    for (int i = 0; i < g_ekids[k].n; i++) {   // a thing gone (freed, the address reused by another) leaves its number empty
        char nm[48];
        if (g_ekids[k].a[i] && !(actor_name(g_ekids[k].a[i], nm) && !strncmp(nm, g_ekids[k].nm[i], sizeof g_ekids[k].nm[i] - 1)))
            g_ekids[k].a[i] = 0;
    }
    for (int j = 0; j < *nlive; j++) {
        int dup = 0;
        for (int q = 0; q < g_ekids[k].n && !dup; q++) dup = g_ekids[k].a[q] == live[j];
        char nm[48];
        if (dup || !actor_name(live[j], nm) || !strncmp(nm, "Enemy_", 6) || !strcmp(nm, "Player") || placement_hash(live[j])) continue;
        if (g_ekids[k].n < PARTS_PER) {
            g_ekids[k].a[g_ekids[k].n] = live[j], snprintf(g_ekids[k].nm[g_ekids[k].n], sizeof g_ekids[k].nm[0], "%s", nm);
            g_ekids[k].n++;
        }
    }
    return k;
}
// The n-th (0-based) kept thing named nm of an enemy, or 0.
static uint64_t part_by_number(uint64_t enemy, const char *nm, int n) {
    uint64_t live[PARTS_PER * 2];
    int nl = 0, k = parts_kept(enemy, live, &nl);
    if (k < 0) return 0;
    for (int i = 0, c = 0; i < g_ekids[k].n; i++)
        if (!strcmp(g_ekids[k].nm[i], nm) && c++ == n) return g_ekids[k].a[i];
    return 0;
}
static size_t part_lines(char *out, size_t cap) {
    if (!parts_on()) return 0;
    size_t len = 0;
    static unsigned long nsent;
    for (int i = 0; i < g_nnear; i++) {
        uint64_t e = g_near[i], live[PARTS_PER * 2];
        char name[48];
        int nl = 0;
        if (!enemy_mine(e)) continue;   // TASK-047: only the things of enemies this game owns are sent
        if (!actor_name(e, name) || strncmp(name, "Enemy_", 6) || !strncmp(name, "Enemy_Zonau_BlockMaster", 23)) continue;
        int k = parts_kept(e, live, &nl);
        if (k < 0) continue;
        for (int j = 0; j < g_ekids[k].n && len + 240 < cap; j++) {
            uint64_t a = g_ekids[k].a[j];
            float p[3], r[9];
            if (!a || in_set(live, nl, a) || !rd(a + POS_AT, p, 12) || !rd(a + ROT_AT, r, 36)) continue;   // still held: follows the hand
            int num = 0;
            for (int q = 0; q < j; q++) num += !strcmp(g_ekids[k].nm[q], g_ekids[k].nm[j]);
            len += (size_t)snprintf(out + len, cap - len, "F %llx %d %.3f %.3f %.3f %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f %s\n",
                                    (unsigned long long)e, num, p[0], p[1], p[2], r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7], r[8],
                                    g_ekids[k].nm[j]);
            if (nsent++ % 600 == 0) rt_log("coop: parts: %s %#llx: its %s #%d let go: sent to the others", name, (unsigned long long)e,
                                          g_ekids[k].nm[j], num);
        }
    }
    return len;
}

// Guest (the network thread): a host block's pose (or an ordinary enemy's thing: a name after the pose, TASK-045).
static void flux_line(const char *line) {
    unsigned long long e = 0, id = 0;
    int idx = -1;
    float p[3], r[9];
    if (sscanf(line, "F %llx %d %f %f %f %f %f %f %f %f %f %f %f %f", &e, &idx, &p[0], &p[1], &p[2], &r[0], &r[1], &r[2], &r[3], &r[4],
               &r[5], &r[6], &r[7], &r[8]) != 14 || !e || idx < 0 || idx >= FLUX_BLOCKS)
        return;
    char part[40] = "";
    {   // the 15th field: the thing's name (TASK-045)
        const char *q = line;
        for (int f = 0; f < 15 && q; f++) q = strchr(q + 1, ' ');
        if (q && *++q) sscanf(q, "%39s", part);
        // the number is then within that name: the entry is keyed by (enemy, name, number)
    }
    if (!part[0]) return;   // an older game's Flux Construct block line: Constructs are bosses, fought locally (PROP-008)
    id = (unsigned long long)idx + 1;   // the slot in the Construct's link list (+1: 0 is an empty entry)
    double t = now_s();
    plat_mutex_lock(&g_lock);
    int k = 0, free_k = -1;
    for (; k < FLUX_BLOCKS && !(g_flux[k].enemy == e && g_flux[k].id == id && !strcmp(g_flux[k].part, part)); k++)
        if (free_k < 0 && (!g_flux[k].id || t - g_flux[k].seen > 5)) free_k = k;
    if (k == FLUX_BLOCKS && free_k >= 0)
        k = free_k, memset(&g_flux[k], 0, sizeof g_flux[k]), g_flux[k].enemy = e, g_flux[k].id = id, snprintf(g_flux[k].part, sizeof g_flux[k].part, "%s", part);
    if (k < FLUX_BLOCKS) {
        FluxBlock *b = &g_flux[k];
        if (b->seen > 0 && t > b->seen) memcpy(b->prev_pos, b->pos, 12), memcpy(b->prev_rot, b->rot, 36), b->prev_seen = b->seen, b->have_prev = 1;
        memcpy(b->pos, p, 12), memcpy(b->rot, r, 36), b->seen = t;
    }
    plat_mutex_unlock(&g_lock);
}

// Pinned actors' poses for the body -> actor sync hook (coop_hooks.c host_pose_sync, job worker threads): the game thread
// writes, the workers read; a worker only takes the lock for an actor that is listed (27-ish per Construct copy).
enum { PIN_MAX = 128 };
static struct { uint64_t actor; float m[12]; double at; } g_pin[PIN_MAX];
static volatile uint64_t g_pin_actor[PIN_MAX];
static int g_npin;   // entries ever filled (atomic): 0 = nothing pinned in this game, the hook's whole cost is this load
static PlatMutex g_pin_lock = PLAT_MUTEX_INIT;
static void pin_set(uint64_t actor, const float p[3], const float r[9]) {   // under g_lock (game thread)
    if (!actor) return;
    double t = now_s();
    plat_mutex_lock(&g_pin_lock);
    int k = -1, fr = -1;
    for (int i = 0; i < PIN_MAX && k < 0; i++) {
        if (g_pin[i].actor == actor) k = i;
        else if (fr < 0 && (!g_pin[i].actor || t - g_pin[i].at > 0.5)) fr = i;
    }
    if (k < 0) k = fr;
    if (k >= 0) {
        for (int i = 0; i < 3; i++) g_pin[k].m[i * 4] = r[i * 3], g_pin[k].m[i * 4 + 1] = r[i * 3 + 1], g_pin[k].m[i * 4 + 2] = r[i * 3 + 2],
                                     g_pin[k].m[i * 4 + 3] = p[i];
        g_pin[k].actor = actor, g_pin[k].at = t, g_pin_actor[k] = actor;
        if (k + 1 > __atomic_load_n(&g_npin, __ATOMIC_RELAXED)) __atomic_store_n(&g_npin, k + 1, __ATOMIC_RELEASE);
    }
    plat_mutex_unlock(&g_pin_lock);
}
int coop_pose_pinned(uint64_t actor) {
    int n = __atomic_load_n(&g_npin, __ATOMIC_ACQUIRE);
    if (!n || !actor) return 0;
    for (int i = 0; i < n; i++)
        if (g_pin_actor[i] == actor) return 1;
    return 0;
}
void coop_pose_override(uint64_t actor, uint64_t m34) {
    if (!g_role || !actor || !m34) return;   // TASK-047: pinned actors are copies, in any game
    int hit = -1, n = __atomic_load_n(&g_npin, __ATOMIC_ACQUIRE);
    for (int i = 0; i < n && hit < 0; i++)
        if (g_pin_actor[i] == actor) hit = i;
    if (hit < 0) return;
    float m[12];
    int ok = 0;
    plat_mutex_lock(&g_pin_lock);
    if (g_pin[hit].actor == actor && now_s() - g_pin[hit].at < 0.25) memcpy(m, g_pin[hit].m, sizeof m), ok = 1;
    plat_mutex_unlock(&g_pin_lock);
    if (ok) wr(m34, m, sizeof m);
}

// Guest (the game thread, every frame): each thing of another game's enemy seen lately (TASK-045 parts) is bound to the
// same-numbered thing of this game's copy, then pinned to the owner's pose: actor place, rotation, body.
static void flux_follow_tick(double t) {
    if (!g_role) return;   // TASK-047: another game's enemies, in any game
    plat_mutex_lock(&g_lock);
    for (int k = 0; k < FLUX_BLOCKS; k++) {
        FluxBlock *b = &g_flux[k];
        if (!b->part[0] || !b->id || t - b->seen > 0.5) continue;
        const Mirror *m = NULL;
        for (int j = 0; j < g_nmirror && !m; j++)
            if (g_mirror[j].host_id == b->enemy && g_mirror[j].local) m = &g_mirror[j];
        if (!m) continue;
        char nm[48];
        if (b->part[0]) {   // an ordinary enemy's thing (TASK-045): the same-numbered thing of that name of this game's copy
            uint64_t want = part_by_number(m->local, b->part, (int)b->id - 1);
            static int said_none, said_part;
            if (!want && said_none++ < 20)
                rt_log("coop: parts: the host's %s #%d of %#llx: no thing of its own here (shown as none)", b->part, (int)b->id - 1,
                       (unsigned long long)b->enemy);
            if (want != b->local) {
                if (want && said_part++ < 40) rt_log("coop: parts: the host's %s #%d is %#llx here", b->part, (int)b->id - 1, (unsigned long long)want);
                b->local = want, b->body.actor = 0, b->body.near = 0;
            }
            if (!b->local) continue;
        }
        if (b->body.actor != b->local && t - b->body_tried > 1) {
            actor_name(b->local, nm);
            if (!body_find_near(b->local, &b->body, nm, 1.5, NULL)) b->body_tried = t;
        }
        float sp[3], sr[9];   // between the last two poses, FLUX_DELAY_S behind (no jump interpolated over 5 m)
        memcpy(sp, b->pos, 12), memcpy(sr, b->rot, 36);
        if (b->have_prev && b->seen > b->prev_seen) {
            double f = (t - FLUX_DELAY_S - b->prev_seen) / (b->seen - b->prev_seen);
            float dx = b->pos[0] - b->prev_pos[0], dy = b->pos[1] - b->prev_pos[1], dz = b->pos[2] - b->prev_pos[2];
            if (f < 1 && dx * dx + dy * dy + dz * dz < 25) {
                if (f < 0) f = 0;
                for (int i = 0; i < 3; i++) sp[i] = b->prev_pos[i] + (float)f * (b->pos[i] - b->prev_pos[i]);
                float rr[9];
                for (int i = 0; i < 9; i++) rr[i] = b->prev_rot[i] + (float)f * (b->rot[i] - b->prev_rot[i]);
                float l0 = sqrtf(rr[0] * rr[0] + rr[1] * rr[1] + rr[2] * rr[2]);
                if (l0 > 0.1f) {   // square the rows again (Gram-Schmidt), as mirror_at
                    for (int i = 0; i < 3; i++) rr[i] /= l0;
                    float d = rr[0] * rr[3] + rr[1] * rr[4] + rr[2] * rr[5];
                    for (int i = 0; i < 3; i++) rr[3 + i] -= d * rr[i];
                    float l1 = sqrtf(rr[3] * rr[3] + rr[4] * rr[4] + rr[5] * rr[5]);
                    if (l1 > 0.1f) {
                        for (int i = 0; i < 3; i++) rr[3 + i] /= l1;
                        rr[6] = rr[1] * rr[5] - rr[2] * rr[4], rr[7] = rr[2] * rr[3] - rr[0] * rr[5], rr[8] = rr[0] * rr[4] - rr[1] * rr[3];
                        memcpy(sr, rr, 36);
                    }
                }
            }
        }
        pin_set(b->local, sp, sr);   // drawn at this pose after the physics step too (coop_pose_override)
        b->body.turn = 1;
        if (b->body.actor == b->local && !body_place(&b->body, sp, sr)) b->body.actor = 0;
        place(b->local, sp);
        wr(b->local + ROT_AT, sr, 36);
    }
    plat_mutex_unlock(&g_lock);
}

// TASK-047: the owner of placed enemy `ph` at p (unheld_owner_at's rule, the same in every game). TASK-119 gave unplaced ones to
// the world reference; TASK-164 to their maker (below).
// Under g_lock.
// TASK-164: unplaced: the game that made it (every caller also checks it is no mirror's copy here). Spawner output (AutoPlacement,
// nests, summons) is made by each game on its own player and random numbers; giving it all to the reference made the others delete
// theirs and their spawners refill (Fable t164/fable-B-lone-spawner.md).
static int enemy_owner_ph(uint64_t ph, const float p[3], double t) {
    if (solo_pos(p) >= 0) return my_id();   // TASK-169: in an active single-player area every game runs its own (no E lines, no hits sent)
    if (ph) return unheld_owner_at(ph, p, t, 1);
    return my_id();
}
static size_t enemy_lines(char *out, size_t cap) {
    size_t len = 0;
    unsigned long long ms = plat_now_ms();
    for (int i = 0; i < g_nnear && len + 256 < cap; i++) {
        uint64_t a = g_near[i];
        char name[48];
        float p[3], r[9];
        if (!actor_name(a, name) || strncmp(name, "Enemy_", 6) || !rd(a + POS_AT, p, 12) || !rd(a + ROT_AT, r, 36)) continue;
        // TASK-047: only the enemies this game owns (a placed enemy: the objects' rule, nearest player latched 60 m / 5 s, the same in
        // every game; an unplaced one: its maker's, TASK-164); another game's enemy shown here (a mirror's copy) never
        uint64_t ph = placement_hash(a);
        plat_mutex_lock(&g_lock);
        int mine = enemy_owner_ph(ph, p, now_s()) == my_id() && !mirror_of(a);
        int part = !ph && boss_kid_locked(a) ? 1 : !ph && boss_part_name(name) ? 2 : 0;   // fix/coop-boss-parts: a local boss's own part: never sent
        uint64_t ek = ph ? 0 : ekey_of(a);   // TASK-164 (d)
        plat_mutex_unlock(&g_lock);
        if (part) {
            static uint64_t said[16];
            static int sn;
            int k = 0;
            while (k < 16 && said[k] != a) k++;
            if (k == 16) said[sn++ & 15] = a, rt_log("coop: %s %#llx: a part of a boss fought here (%s): this game's own, not sent", name, (unsigned long long)a,
                                                     part == 1 ? "made by the boss" : "named after the boss");
            continue;
        }
        if (!mine || solo_pos(p) >= 0) continue;   // TASK-169: in an active single-player area: this game's own, not sent
        int brain = -1, verb[5] = {-1, -1, -1, -1, -1};
        ai_state(a, &brain, verb);   // TASK-046: what its AI is doing (a tail older guests ignore)
        len += (size_t)snprintf(out + len, cap - len,
                                "E %llx %s %.3f %.3f %.3f %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f %d %llu a %d %d %d %d %d %d o %d p %llx\n",
                                (unsigned long long)a, name, p[0], p[1], p[2], r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7], r[8],
                                life_get(a), ms, brain, verb[0], verb[1], verb[2], verb[3], verb[4], my_id(), (unsigned long long)ph);
        if (ek && len > 0 && len + 24 < cap) len--, len += (size_t)snprintf(out + len, cap - len, " k %llx\n", (unsigned long long)ek);   // TASK-164 (d)
        len += ai_request_lines(a, out + len, cap - len);   // TASK-046: each slot's whole request when it changes
    }
    return len;
}

// ---- the host and its guests (up to COOP_MAX_PLAYERS - 1; milestone 5)
// The connections, version check, ids and routing are the relay's (coop_relay.c, TASK-116: the same code runs as the
// stand-alone server). This game is player 0: one sending thread builds what every guest gets (the clock and weather once
// a second, the enemies, the host's own Link, shared progress) once per COOP_PHYS_MS and hands it to the relay, since
// those builders remember what they sent last; the relay passes every guest's lines to the others and to host_line here.
// Each guest is told its player id first ("I <id>"; ids 1..3, the host is 0).
enum { MAX_GUESTS = COOP_MAX_PLAYERS - 1 };
static volatile int g_want_all[COOP_PLAYERS];    // by player id: the whole weather, once (a new guest)
static volatile int g_want_dead[COOP_PLAYERS];   // the beaten placed enemies so far (D lines), once (a new guest; TASK-030)

static void host_joined(int id) {   // the relay's threads
    if (id > 0 && id < COOP_PLAYERS) g_want_all[id] = 1, g_want_dead[id] = 1;
    coop_player_connected();
    coop_progress_connected();
    if (g_guest_at < 0) g_guest_at = now_s();
}

static void host_left(int id, int alive) {
    map_forget(id);
    if (!alive) coop_target_off();
}

// TASK-117, the reference: another player's rest, "r <target secs> <secs before> <rest number seen> <its id>" (coop_relay.h). Kept for
// the clock-update thread (coop_rest_apply), which applies it with the game's own setTime; one at a time: a second report
// while one waits saw the same rest number, and after the first is applied that number is out of date anyway.
static void rest_request(int from, const char *line) {
    float target, before;
    int gen, id = -1;
    if (sscanf(line, "r %f %f %d %d", &target, &before, &gen, &id) < 3 || !(target >= 0 && target < 86400)) return;
    if (from < 0) from = id;   // on a server the relay passes it as it came: the sender's id is its last field
    plat_mutex_lock(&g_lock);
    int busy = g_rest_req.on, mine = g_ref_gen;
    if (!busy && gen == mine) g_rest_req.target = target, g_rest_req.before = before, g_rest_req.gen = gen, g_rest_req.from = from, g_rest_req.on = 1;
    plat_mutex_unlock(&g_lock);
    if (gen != mine) rt_log("coop: rest of player %d to %.0f s not applied: it came after another rest (its number %d, ours %d)", from, target, gen, mine);
    else if (busy) rt_log("coop: rest of player %d to %.0f s not applied: another one waits", from, target);
    else rt_log("coop: rest of player %d: %.0f s -> %.0f s, for everyone", from, before, target);
}

// TASK-117: the world reference's lines: its C line (clock, flags, Blood Moon count, rest number; once a second) and the
// weather that changed since it was sent (all: every climate). The rest number is read before the clock, so a rest applied
// between the two reads shows with the next C line, never a number without its clock.
static size_t world_lines(char *out, size_t cap, int all) {
    size_t n = 0;
    int gen = g_ref_gen, bm = g_ref_bm_count;
    Clock k;
    if (g_clock && clock_read(&k)) {
        int w = snprintf(out, cap, "C %.3f %d %.3f %x %d %d\n", k.secs, k.block, k.block_time, k.flags, bm, gen);
        if (w > 0 && (size_t)w < cap) n = (size_t)w;
    }
    if (n + 1 < cap) n += coop_weather_lines(out + n, cap - n - 1, all);
    if (n + 1 < cap) n += travelers_world_lines(out + n, cap - n - 1);   // TASK-180: road NPCs, carriages and dragons
    return n;
}

// TASK-117: the relay's "c <reference id> <Blood Moon count> <rest number>" (coop_relay.h): who the world reference is now.
// When it names this game, this game takes over: its clock, weather and Blood Moons are the session's from now on, the count
// and the rest number carry on from the last reference's (what its C lines last said), and a Blood Moon of the last reference
// this game has not had yet (g_bm_pending) still comes as that one's (not counted again, world_ref_tick). Its clock is the
// last reference's already (followed until now), so nobody's clock jumps.
static void ref_line(const char *line) {
    int ref, bm, gen, players = 0;
    if (sscanf(line, "c %d %d %d %d", &ref, &bm, &gen, &players) < 3) return;
    g_net_players = players > 0 ? players : 0;   // TASK-142 (an older relay sends no count: 0, the label shows no number)
    plat_mutex_lock(&g_lock);
    int was = g_ref_id, me = g_have_id ? g_my_id : -2;
    int became = ref == me && was != me, lost = was == me && ref != me, pending = g_bm_pending;
    if (ref != was) g_rest_hold = -1;   // a rest we reported to the last reference: the new one's clock is the world's now
    if (became) g_ref_bm_count = bm, g_ref_gen = gen, g_ref_bm_skip = pending, g_rest_req.on = 0;
    g_ref_id = ref;
    plat_mutex_unlock(&g_lock);
    if (became || lost) coop_weather_role(became), coop_progress_ref(became);   // TASK-119: pins settled by the reference
    if (ref == me) g_weather_all = 1;   // a join or a leave (or we just took over): our whole weather to everyone
    if (became)
        rt_log("coop: this game is the world reference now (player %d): the others follow its clock, weather and Blood Moons "
               "(Blood Moons so far %d, rests %d%s)", me, bm, gen, pending ? "; the last reference's Blood Moon still to come here" : "");
    else if (ref != was) rt_log("coop: player %d is the world reference: its clock and weather are followed", ref);
}

// A guest's line for this game (the relay has passed it on to the others already): what the host did with it before.
static void host_line(int id, char *line, size_t len) {
    (void)len;
    char c = line[0];
    if (c == 'r') { rest_request(id, line); return; }   // TASK-117: a guest's rest (the host is the reference)
    if (c == 'H') {   // TASK-047: a hit on one of this game's enemies (the relay checked the damage and owner 0)
        unsigned long long eid;
        int dmg;
        if (sscanf(line, "H %llx %d", &eid, &dmg) == 2) {
            plat_mutex_lock(&g_lock);
            if (g_nhits < (int)(sizeof g_hits / sizeof g_hits[0])) g_hits[g_nhits++] = (Hit){eid, dmg};
            plat_mutex_unlock(&g_lock);
        }
        return;
    }
    st_line(c);   // the stutter report's count
    if (c == 'G' || c == 'A' || c == 'M' || c == 'S' || c == 'Q' || c == 'N' || c == 'q') coop_progress_line(line);   // q: TASK-121
    else if (c == 'O' || c == 'U' || c == 'R' || c == 'J') objects_line(line);
    else if (c == 'E') enemy_line(line);   // TASK-047: a guest's own enemies, mirrored here too
    else if (c == 'F') flux_line(line);   // TASK-047: a guest's Constructs
    else if (c == 'i') items_line(line);   // TASK-057
    else if (c == 'b') breaks_line(line);   // TASK-058
    else if (c == 'y') p2_line(line);   // PROP-008 S1
    else if (c == 'z') p2_push_line(line);
    else if (c == 'w') sp_line(line);   // TASK-088
    else if (c == 'g') glue_line(line);   // PROP-011
    else if (c == 'v') dev2_line(line);   // devices on/off by key
    else if (c == 'T') trg_line(line);   // TASK-175: shared triggers (a hosting game: the relay hands them here)
    else if (c == 'V') devices_line(line);
    else if (c == 'B') map_line(line);   // only its own map (the relay drops the others)
    else if (c == 'f') field_line(line);   // only its own ground
    else if (c == 'D') dead_line(line);
    else if (c == 'a') solo_line(line);   // TASK-169: the hosting game's own area list (coop_relay.c)
    else coop_player_line(line);
}

static void host_log(const char *fmt, ...) {
    char m[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(m, sizeof m, fmt, ap);
    va_end(ap);
    rt_log("%s", m);
}

static int host_spawn(void (*fn)(void *), void *arg, const char *name) { return plat_thread_spawn(fn, arg, name, 0) != 0; }

static void host_send_thread(void *arg) {
    (void)arg;
    static char buf[65536], sky[65536];
    double next_clock = 0, next_enemies = 0;
    for (;;) {
        double t = now_s();
        if (!relay_count()) {
            plat_sleep_ms(COOP_SEND_MS);
            continue;
        }
        if (t >= next_clock && g_clock) {
            next_clock = t + 1;
            relay_broadcast(sky, world_lines(sky, sizeof sky, 0), -1);   // TASK-117: the clock, and the weather that changed, to everyone
            for (int id = 1; id < COOP_PLAYERS; id++)
                if (relay_live(id) && g_want_all[id]) {   // all of it, to a new guest
                    g_want_all[id] = 0;
                    relay_to(id, sky, coop_weather_lines(sky, sizeof sky - 1, 1));
                }
        }
        for (int id = 1; id < COOP_PLAYERS; id++)   // a new guest: every placed enemy beaten this session so far
            if (relay_live(id) && g_want_dead[id]) {
                g_want_dead[id] = 0;
                size_t n = 0;
                plat_mutex_lock(&g_lock);
                for (int k = 0; k < g_ndead && n + 24 < sizeof buf; k++)
                    n += (size_t)snprintf(buf + n, sizeof buf - n, "D %llx r\n", (unsigned long long)g_dead[k]);   // TASK-174: a replay
                int nd = g_ndead;
                plat_mutex_unlock(&g_lock);
                if (n) relay_to(id, buf, n), rt_log("coop: guest %d told of %d beaten placed enemies", id, nd);
                n = breaks_list_lines(buf, sizeof buf - 1);   // TASK-058: the staying breaks so far
                if (n) relay_to(id, buf, n), rt_log("coop: guest %d told of the broken things so far", id);
            }
        if (t >= next_enemies) {
            enemy_scan(t);
            next_enemies = t + ENEMY_SCAN_MS / 1000.0;
        }
        relay_broadcast(buf, enemy_lines(buf, sizeof buf - 1), -1);
        relay_broadcast(buf, breaks_take_lines(buf, sizeof buf - 1), -1);   // TASK-058: this game's breaks
        relay_broadcast(buf, flux_lines(buf, sizeof buf - 1, t), -1);   // TASK-045: enemies' things
        relay_broadcast(buf, coop_player_lines(buf, sizeof buf - 1, 0), -1);   // the host is player 0
        relay_broadcast(buf, coop_progress_lines(buf, sizeof buf - 1), -1);    // a snapshot after a join, then changes
        relay_broadcast_objects(buf, objects_take_lines(buf, sizeof buf - 1), -1);     // objects the host holds, and its map
        relay_broadcast(buf, p2_take_lines(buf, sizeof buf - 1), -1);   // PROP-008 S1
        double left = t + COOP_PHYS_MS / 1000.0 - now_s();   // PROP-005: every line ~60 a second (Saito: smoother, more traffic)
        if (left > 0) plat_sleep_ms((uint32_t)(left * 1000));
    }
}

static void guest_line(char *line) {
    double t = now_s();
    st_line(line[0]);   // the stutter report's count
    if (line[0] == 'P' || line[0] == 'W') {
        if (atoi(line + 2) != g_my_id) coop_player_line(line);   // never this game's own Link (lines from before its id)
    } else if (line[0] == 'G' || line[0] == 'A' || line[0] == 'M' || line[0] == 'S' || line[0] == 'Q' || line[0] == 'N' || line[0] == 'q')
        coop_progress_line(line);   // q: TASK-121's quest rewards
    else if (line[0] == 'F') flux_line(line);   // PROP-005
    else if (line[0] == 'O' || line[0] == 'U' || line[0] == 'R' || line[0] == 'J') objects_line(line);   // J: TASK-043
    else if (line[0] == 'i') items_line(line);   // TASK-057
    else if (line[0] == 'b') breaks_line(line);   // TASK-058
    else if (line[0] == 'y') p2_line(line);   // PROP-008 S1
    else if (line[0] == 'z') p2_push_line(line);
    else if (line[0] == 'w') sp_line(line);   // TASK-088
    else if (line[0] == 'g') glue_line(line);   // PROP-011
    else if (line[0] == 'v') dev2_line(line);   // devices on/off by key
    else if (line[0] == 'T') trg_line(line);   // TASK-175: shared triggers
    else if (line[0] == 'V') devices_line(line);
    else if (line[0] == 'B') map_line(line);
    else if (line[0] == 'D') dead_line(line);
    else if (line[0] == 'a') solo_line(line);   // TASK-169: the single-player areas (the server's list)
    else if (line[0] == 'I') {   // the host's player id for this game (1..3); an older host's save id after it is not used
        int id = atoi(line + 1), v = -1;
        sscanf(line, "I %*d %*s v%d", &v);
        if (v != COOP_PROTO) {   // TASK-096: an older host (no version) or another version: not joined
            if (v < 0) rt_log("coop: the host runs an older co-op build (no version; this game is version %d): not joined. "
                              "Every player needs the same release", COOP_PROTO);
            else rt_log("coop: the host runs co-op version %d, this game %d: not joined. Every player needs the same release",
                        v, COOP_PROTO);
            g_proto_wrong = 1;
            return;
        }
        if (id >= 1 && id < COOP_PLAYERS) {
            rt_log("coop: this game is player %d", id);
            g_my_id = id, g_have_id = 1;
            coop_player_connected();   // name and armor again, under this id
        }
    } else if (!strncmp(line, COOP_WORLD_LINE, sizeof COOP_WORLD_LINE - 1)) {   // TASK-128: a server's world id (before its catch-up)
        unsigned id = 0;
        if (sscanf(line + sizeof COOP_WORLD_LINE - 1, "%x", &id) == 1) rt_log("coop: the server's world is %08x", id), coop_rewards_world(id);
    } else if (line[0] == 'X' && !strncmp(line, "X version", 9)) {   // TASK-096
        rt_log("coop: the host turned this game away: it runs co-op version %d, this game %d. Every player needs the same release",
               atoi(line + 9), COOP_PROTO);
        g_proto_wrong = 1;
    } else if (line[0] == 'X' && !strncmp(line, "X save", 6)) {
        rt_log("coop: an older host turned this game away (it checks co-op save ids, TASK-079): update its install");
    } else if (line[0] == 'X') rt_log("coop: the host's game is full");
    else if (line[0] == 'K') { if (!world_ref() && !travelers_line(line)) coop_weather_line(line); }   // TASK-117: the reference's weather; TASK-180
    else if (line[0] == 'c') ref_line(line);   // TASK-117: who the world reference is
    else if (line[0] == 'r') { if (world_ref()) rest_request(-1, line); }   // TASK-117: a player's rest, for us to apply
    else if (line[0] == 'f') field_line(line);   // the ground around the others (coop_ground.inc)
    else if (line[0] == 'C' && !world_ref()) {   // TASK-117: the reference's clock (never our own: we are not the reference)
        Clock k;
        k.flags = 0;
        int bm = -1, gen = -1;   // TASK-111: the reference's Blood Moon count; TASK-117: its rest number
        if (sscanf(line, "C %f %d %f %x %d %d", &k.secs, &k.block, &k.block_time, &k.flags, &bm, &gen) >= 3) {
            plat_mutex_lock(&g_lock);
            if (gen >= 0) {
                if (g_rest_hold >= 0 && gen != g_rest_hold)
                    rt_log("coop: the world reference's rest number is %d (ours was %d): its clock again", gen, g_rest_hold), g_rest_hold = -1;
                g_ref_gen = gen;
            }
            guest_blood_line(bm, k.flags, g_host_clock.flags, g_have_host_clock);
            if (g_have_host_clock && k.secs == g_host_clock.secs) {
                if (g_host_still_since < 0) g_host_still_since = g_host_clock_at;
            } else g_host_still_since = -1;
            g_host_clock = k, g_host_clock_at = t, g_have_host_clock = 1;
            plat_mutex_unlock(&g_lock);
        }
    } else if (line[0] == 'Y') {
        ai_request_line(line);   // TASK-046
    } else if (line[0] == 'Z') {
        ai_form_line(line);   // TASK-046
    } else if (line[0] == 'E') enemy_line(line);   // TASK-047: shared with the host (guests' enemies)
    else if (line[0] == 'H') {   // TASK-047: another player's hit on an enemy this game owns
        unsigned long long id = 0;
        int dmg = 0, owner = -1;
        if (sscanf(line, "H %llx %d %d", &id, &dmg, &owner) >= 2 && dmg > 0 && dmg <= LIFE_MAX && (owner < 0 || owner == g_my_id)) {
            plat_mutex_lock(&g_lock);
            if (g_nhits < (int)(sizeof g_hits / sizeof g_hits[0])) g_hits[g_nhits++] = (Hit){id, dmg};
            plat_mutex_unlock(&g_lock);
        }
    }
}

// An enemy another game owns ("E", from its owner; TASK-047: the host passes guests' lines on): a mirror here, keyed by owner + id.
static void enemy_line(const char *line) {
    double t = now_s();
    unsigned long long id;
    char name[48];
    float p[3], r[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    int life = -1;
    unsigned long long ms = 0;
    int ai_brain = -1, ai_verb[5] = {-1, -1, -1, -1, -1};
    int got = sscanf(line, "E %llx %47s %f %f %f %f %f %f %f %f %f %f %f %f %d %llu a %d %d %d %d %d %d", &id, name, &p[0], &p[1],
                     &p[2], &r[0], &r[1], &r[2], &r[3], &r[4], &r[5], &r[6], &r[7], &r[8], &life, &ms, &ai_brain, &ai_verb[0],
                     &ai_verb[1], &ai_verb[2], &ai_verb[3], &ai_verb[4]);
    if (got < 5) return;
    // TASK-047: who sent it and its placement (" o <owner> p <placement>", after the AI tail; an older game sends neither: the host's)
    int from = 0;
    unsigned long long ph = 0;
    const char *ot = strstr(line, " o ");
    if (ot) sscanf(ot, " o %d p %llx", &from, &ph);
    unsigned long long ek = 0;   // TASK-164 (d): " k <maker key>" (an older game sends none)
    const char *kt = ot ? strstr(ot, " k ") : NULL;
    if (kt) sscanf(kt, " k %llx", &ek);
    if (from == my_id()) return;   // our own (a line passed back): never a mirror of ourselves
    if (solo_pos(p) >= 0) return;   // TASK-169: in an active single-player area here: no mirror made or driven (every game runs its own)
    if (ph) {   // TASK-174: two games owning one placed enemy (each took it at first sight): the lower id keeps it, as objects do
        plat_mutex_lock(&g_lock);
        own_heard(ph, from, t);
        plat_mutex_unlock(&g_lock);
    }
    if (!ph && boss_part_name(name)) return;   // fix/coop-boss-parts: another game's boss part (an older sender): this game's boss makes its own
    // the host's clock to ours: the fastest delivery so far, creeping back up (as coop_player.c does)
    static double off;
    static int have_off;
    double o = t - (double)ms / 1000.0;
    off = !have_off || o < off || o - off > 5 ? o : off + 0.00005;
    have_off = 1;
    plat_mutex_lock(&g_lock);
    int i = 0;
    while (i < g_nmirror && (g_mirror[i].host_id != id || g_mirror[i].from != from || strcmp(g_mirror[i].name, name))) i++;
    if (i == g_nmirror) {   // a new one: a free place, or that of one not heard of for a while
        int k = 0;
        while (k < g_nmirror && t - g_mirror[k].seen < 30) k++;
        if (k < MAX_MIRROR) {
            memset(&g_mirror[k], 0, sizeof g_mirror[0]);
            g_mirror[k].ai_brain_set = -1;
            g_mirror[k].host_id = id, g_mirror[k].from = from, g_mirror[k].phash = ph;
            g_mirror[k].host_life = g_mirror[k].life_set = -1;
            snprintf(g_mirror[k].name, sizeof g_mirror[0].name, "%s", name);
            if (k == g_nmirror) g_nmirror++;
            i = k;
        }
        rt_log("coop: player %d's %s (%#llx, placement %016llx) at %.1f %.1f %.1f", from, name, id, ph, p[0], p[1], p[2]);
    }
    if (i < g_nmirror) {
        Mirror *m = &g_mirror[i];
        memcpy(m->pos, p, 12), memcpy(m->rot, r, 36), m->seen = t, m->host_life = life, m->ekey = ek;
        if (got == 22) {   // TASK-046: the host's AI state
            if (!m->ai_have) for (int k = 0; k < 5; k++) m->ai_done[k] = -2;
            m->ai_have = 1, m->ai_brain = ai_brain, memcpy(m->ai_verb, ai_verb, sizeof ai_verb);
        }
        MirrorSample *q = &m->ring[m->head];
        q->t = ms ? off + (double)ms / 1000.0 : t;
        memcpy(q->pos, p, 12), memcpy(q->rot, r, 36);
        m->head = (m->head + 1) % MIRROR_RING;
        if (m->nring < MIRROR_RING) m->nring++;
    }
    plat_mutex_unlock(&g_lock);
}

static void net_thread(void *arg) {
    (void)arg;
    const char *e = cfg_get("TOTK_COOP");
    while (now_s() < 5) plat_sleep_ms(500);   // a world first
    if (g_role == 1) {
        int port = atoi(e + 5);
        RelayHooks h = {.log = host_log, .spawn = host_spawn, .joined = host_joined, .left = host_left, .line = host_line};
        if (!relay_init(&h, 1, MAX_GUESTS, LIFE_MAX, map_send_all(), RELAY_HOST_REF)) { rt_log("coop: no memory for the relay"); return; }
        if (!plat_thread_spawn(host_send_thread, NULL, "coop send", 0)) rt_log("coop: no sending thread");
        {   // TASK-169: the single-player areas this hosting game gives its guests (and itself)
            const char *sf = cfg_get("TOTK_COOP_SOLO_FILE");
            relay_solo_file(sf && *sf ? sf : "coop-solo-areas.txt");
        }
        rt_log("coop: hosting on port %d (up to %d guests)", port, MAX_GUESTS);
        g_host_up = 1;   // TASK-142
        relay_serve(port);   // returns only when it cannot listen
        g_host_up = 0;
        rt_log("coop: cannot listen on port %d", port);
        return;
    }
    // guest
    char addr[128];
    snprintf(addr, sizeof addr, "%s", e + 5);
    char *colon = strrchr(addr, ':');
    if (!colon) { rt_log("coop: TOTK_COOP=join:<addr>:<port>"); return; }
    *colon = 0;
    int port = atoi(colon + 1);
    if (!coop_net_init()) { rt_log("coop: no network (WSAStartup failed)"); return; }
    for (;;) {
        int bad;
        coop_sock fd = coop_connect_tcp(addr, port, &bad);
        if (bad) { rt_log("coop: bad address %s (an IPv4 address or a host name)", addr); return; }
        if (!coop_sock_ok(fd)) { plat_sleep_ms(1000); continue; }
        rt_log("coop: joined %s:%d", addr, port);
        coop_sockopt_int(fd, IPPROTO_TCP, TCP_NODELAY, 1);
        char pv[32];   // TASK-096: first, this game's co-op version
        snprintf(pv, sizeof pv, COOP_PROTO_LINE "%d\n", COOP_PROTO);
        if (!send_all(fd, pv)) { coop_sock_close(fd); plat_sleep_ms(1000); continue; }
        coop_player_connected();
        coop_progress_connected();
        plat_mutex_lock(&g_lock);
        g_nout = 0;
        g_dead_replay = 0;   // TASK-030: the host gets every placed enemy beaten here so far (before this join too)
        g_breaks_replay = 1;   // TASK-058: and every staying break made here
        plat_mutex_unlock(&g_lock);
        g_joined = 1;
        g_have_id = 0;
        uint64_t joined_ms = plat_now_ms();
        static char buf[65536], out[16384];
        size_t have = 0;
        uint64_t next_send = 0;
        for (;;) {
            uint64_t now = plat_now_ms();
            if (now >= next_send) {   // as player g_my_id (1 until the host says)
                size_t n = g_have_id || now - joined_ms >= ID_WAIT_MS ? coop_player_lines(out, sizeof out - sizeof g_out - 1, g_my_id) : 0;
                plat_mutex_lock(&g_lock);
                memcpy(out + n, g_out, g_nout), n += g_nout, g_nout = 0;
                int heard = g_have_id || now - joined_ms >= ID_WAIT_MS;   // TASK-086: after the host's hello (its save id) only
                static int replay_sent;   // TASK-109: only this game's own kills; the others' the host has (it sent them)
                if (g_dead_replay == 0) replay_sent = 0;
                for (; heard && g_dead_replay >= 0 && g_dead_replay < g_ndead && n + 64 < sizeof out / 2; g_dead_replay++)   // a share per send
                    if (!g_dead_x[g_dead_replay].other)
                        n += (size_t)snprintf(out + n, sizeof out - n, "D %llx r\n", (unsigned long long)g_dead[g_dead_replay]), replay_sent++;   // TASK-174
                if (heard && g_dead_replay >= g_ndead && g_dead_replay >= 0) {
                    if (replay_sent) rt_log("coop: told the host of %d placed enemies beaten here", replay_sent);
                    g_dead_replay = -1;
                }
                plat_mutex_unlock(&g_lock);
                if (heard && g_breaks_replay) g_breaks_replay = 0, n += breaks_list_lines(out + n, sizeof out / 2 - n);   // TASK-058: once per join
                n += coop_progress_lines(out + n, sizeof out - n - 1);
                n += objects_take_lines(out + n, sizeof out - n - 1);
                n += p2_take_lines(out + n, sizeof out - n - 1);   // PROP-008 S1
                n += breaks_take_lines(out + n, sizeof out - n - 1);   // TASK-058
                {   // TASK-047: the enemies this game owns (a guest owns the ones its player reached first)
                    static double next_enemies;
                    double tn = now_s();
                    if (tn >= next_enemies) enemy_scan(tn), next_enemies = tn + ENEMY_SCAN_MS / 1000.0;
                    n += enemy_lines(out + n, sizeof out - n - 1);
                    n += flux_lines(out + n, sizeof out - n - 1, tn);         // its enemies' things (TASK-045)
                }
                out[n] = 0;
                if (n && !send_all(fd, out)) break;
                if (world_ref()) {   // TASK-117: we are the world reference: our clock each second, our weather
                    static char wbuf[65536];   // the whole weather is ~38 KB
                    static uint64_t next_world;
                    int all = g_weather_all;
                    if (now >= next_world || all) {
                        g_weather_all = 0, next_world = now + 1000;
                        size_t wn = world_lines(wbuf, sizeof wbuf, all);
                        wbuf[wn] = 0;
                        if (wn && !send_all(fd, wbuf)) break;
                    }
                }
                next_send = now + COOP_PHYS_MS;   // PROP-005 (was COOP_SEND_MS)
                continue;
            }
            if (coop_poll1(fd, (int)(next_send - now)) <= 0) continue;
            coop_ssize k = coop_recv(fd, buf + have, sizeof buf - 1 - have);
            if (k <= 0) break;
            have += (size_t)k;
            buf[have] = 0;
            char *s = buf, *nl;
            while ((nl = strchr(s, '\n')) && !g_proto_wrong) {
                *nl = 0;
                guest_line(s);
                s = nl + 1;
            }
            if (g_proto_wrong) break;
            have = (size_t)(buf + have - s);
            memmove(buf, s, have);
            if (have == sizeof buf - 1) have = 0;   // a line too long: drop it
        }
        g_joined = 0;
        g_net_players = 0;   // TASK-142
        coop_sock_close(fd);
        plat_mutex_lock(&g_lock);   // TASK-117: no reference until the next session's "c" line
        int was_ref = g_have_id && g_ref_id == g_my_id;
        g_ref_id = -1, g_rest_hold = -1, g_rest_req.on = 0;
        plat_mutex_unlock(&g_lock);
        if (was_ref) coop_weather_role(0), coop_progress_ref(0);
        coop_weather_left();   // TASK-133: the session's targets are gone (the next join's come with its first lines)
        coop_target_off();   // TASK-119: the slots meant this session's players
        if (g_proto_wrong) {   // TASK-096: another co-op version; install the same release as the host
            rt_log("coop: not joined (co-op version mismatch); no more tries");
            return;
        }
        rt_log("coop: host gone; trying again");
        plat_sleep_ms(1000);
    }
}

static int near3(const float *a, const float *b) {
    return fabsf(a[0] - b[0]) < 0.01f && fabsf(a[1] - b[1]) < 0.01f && fabsf(a[2] - b[2]) < 0.01f;
}
// Probe (TOTK_COOP_PATHS=1, host): pointer paths from an actor to other copies of its position, two levels deep:
// actor+o1 -> p1, a triple at p1+o2, or p1+o2 -> p2 and a triple at p2+o3. "m" marks a Matrix34 translation column.
static int pos_at(const char *buf, size_t off, const float me[3]) {
    float v[9];
    memcpy(v, buf + off, 36);
    if (near3(v, me)) return 1;
    float m[3] = {v[0], v[4], v[8]};
    return near3(m, me) ? 2 : 0;
}
static void pos_paths(uint64_t actor, const char *what) {
    static char a[0x800], b1[0x440], b2[0x440];
    float me[3];
    int found = 0;
    if (!rd(actor + POS_AT, me, 12) || !rd(actor, a, sizeof a)) return;
    rt_log("coop: paths: %s %#llx at %.2f %.2f %.2f", what, (unsigned long long)actor, me[0], me[1], me[2]);
    for (int o1 = 0; o1 < 0x800 && found < 40; o1 += 8) {
        uint64_t p1;
        memcpy(&p1, a + o1, 8);
        if (!plausible(p1) || !rd(p1, b1, sizeof b1)) continue;
        for (int o2 = 0; o2 < 0x400; o2 += 4) {
            int k = pos_at(b1, o2, me);
            if (k) rt_log("coop: paths: %s [+%#x]+%#x%s", what, o1, o2, k == 2 ? " m" : ""), found++;
        }
        for (int o2 = 0; o2 < 0x400 && found < 40; o2 += 8) {
            uint64_t p2;
            memcpy(&p2, b1 + o2, 8);
            if (!plausible(p2) || p2 == actor || !rd(p2, b2, sizeof b2)) continue;
            for (int o3 = 0; o3 < 0x400; o3 += 4) {
                int k = pos_at(b2, o3, me);
                if (k) rt_log("coop: paths: %s [[+%#x]+%#x]+%#x%s", what, o1, o2, o3, k == 2 ? " m" : ""), found++;
            }
        }
    }
    rt_log("coop: paths: %s: %d", what, found);
}

static void paths_thread(void *arg) {
    (void)arg;
    while (now_s() < 20) plat_sleep_ms(200);
    uint64_t pl = player_actor();
    if (pl) pos_paths(pl, "Link");
    while (!g_paths_enemy) plat_sleep_ms(200);
    double t = now_s();
    while (now_s() < t + 4) plat_sleep_ms(100);
    if (g_paths_enemy != 1) pos_paths(g_paths_enemy, "enemy");
}

static void clock_thread(void *arg) {
    (void)arg;
    clock_find();
}

static void start_thread(void *arg) {
    (void)arg;
    while (now_s() < 1) plat_sleep_ms(500);   // settings are read and a save runs
    const char *e = cfg_get("TOTK_COOP");
    if (!e || !*e) return;
    if (!RT_V143) { rt_log("coop: 1.4.3 only"); return; }
    if (!strncmp(e, "host:", 5)) g_role = 1;
    else if (!strncmp(e, "join:", 5)) g_role = 2;
    else { rt_log("coop: TOTK_COOP=host:<port> or join:<addr>:<port>, not %s", e); return; }
    parse_tests();
    coop_player_start();
    coop_progress_start(g_role);
    plat_mutex_lock(&g_lock), beaten_file_read(), plat_mutex_unlock(&g_lock);   // TASK-047: the co-op save's beaten list
    const char *pp = cfg_get("TOTK_COOP_PATHS");
    if (g_role == 1 && pp && *pp == '1' && !plat_thread_spawn(paths_thread, NULL, "coop paths", 0)) rt_log("coop: no paths thread");
    rt_log("coop: %s", g_role == 1 ? "host" : "guest");
    if (!plat_thread_spawn(clock_thread, NULL, "coop clock", 0)) rt_log("coop: no clock thread");
    if (!plat_thread_spawn(net_thread, NULL, "coop net", 0)) rt_log("coop: no network thread");
}

__attribute__((constructor)) static void coop_start(void) {
    if (!plat_thread_spawn(start_thread, NULL, "coop start", 0)) rt_log("coop: no thread");
}
