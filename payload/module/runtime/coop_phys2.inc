// ---- Physics sync v2 (PROP-008, TASK-076; Saito + Saito's Claude, 2026-11-28). Included by coop.c (uses its helpers).
// On by default; TOTK_COOP_P2=0 brings back the old object movement sync (PROP-005, archived as src tag physics-sync-v1). Shared items
// (TASK-057), breakables (TASK-058) and devices run either way. Findings, probes and every test: docs/notes/physics-sync-v2.md.
//
// One owner per thing: the game whose player moves it (Ultrahand, Recall, a hit, a bomb, a bump, a chain reaction) simulates it with
// the game's own physics and sends its pose ("y <placement> <time> <pos> <quat> <rest> <player id> <build>", ~60/s while it moves,
// then once "at rest"). Ties: the lower player id keeps it. Things the game moves by itself the same in every world (settling at load,
// traps; keyframed bodies) are left vanilla.
// Every other game drives its copy the way the game moves a body for Recall (main+0x1d4a1c8) and Ultrahand (main+0x1cf7430), found by
// probe (r1c-r1e): each frame the copy's linear velocity (main+0x567750) and angular velocity (main+0x25a1f0) are set so it reaches
// the owner's pose, played back g_p2_delay (0.1 s) behind between samples, by the end of the step (dt = this frame's step: the recomp
// steps physics on real frame time). No teleports (a snap only past P2_SNAP_M), so the copy keeps real motion: riders are carried, it
// pushes and hits, and nothing fights its solver (the old sync's teleports did: bouncing, stutter, gaps).
// A copy that is still scenery here (a PreActor: no actor) is turned into its actor the way the game does it (p2_request_actor) with
// the owner's pose written into its record first; outside this game's own area that is refused, and the record gets the rest pose.
// A push here on another player's thing goes to its owner ("z" lines), whose game simulates it. Bosses: coop.c boss_local.
// Test aid only, off unless set: TOTK_COOP_SPAWN_FILE=1 (live spawns from /tmp/p2l/spawn.txt, host). TOTK_COOP_P2_DELAY=<s>.
#define P2_MAX 128          // things followed (moving or at rest) / owned
#define P2_RING 32
#define P2_PULL_S 0.1f          // TASK-174: a copy closes what it is off in about this long (on top of the owner's own velocity)
#define P2_PULL_MPS 12.0f       // TASK-174: and never faster than this for the closing part
#define P2_SNAP_M 2.0f          // a copy this far off is put there (a load, a warp): beyond what one step's drive can close
#define P2_REST_S 0.6           // the owner sends "at rest" after this long still, then stops
#define P2_STILL_M 0.002f       // still = moved less than this between frames (rest jitter is under 1 mm)
#define P2_STILL_Q 0.0015f      // and turned less than this (quaternion components)
#define P2_LOST_S 1.5           // a follower with no line for this long lets go
#define RB_SET_ANGVEL 0x700025a1f0ull   // the rigid body's angular velocity request (probe r1c: called right after 0x567750 by Recall)
#define P2_BUMP_MPS 0.25f       // a resting copy moving faster than this was pushed here; also "moving here" (noise at rest ~0.01 m/s)
#define P2_MINE_MAX 512

typedef struct { double t; float p[3], q[4]; int rest; } P2Sample;
typedef struct {
    uint64_t ph, a, rb;
    P2Sample ring[P2_RING];
    int n, head;       // samples in the ring, next write
    double last_rx;    // wall s of the last line
    int started, mode_set, frames, snaps, turns, resting, sender, rest_written, wait_logged;
    double miss_since;   // TASK-088: since when no actor here (the fallback)
    int sheld;           // PROP-011: the sender's player holds it (Ultrahand/Recall) - its last line said so
    double parked_since;
    double turn_at, turn_gap, bump_at, pull_until;
    double log_at;
    float err_max;
    uint64_t orig_rec;      // TASK-164: the record's own pose before this follow first wrote the owner's pose into it
    float orig_p[3], orig_r[9];
    int orig_saved;
} P2Follow;
typedef struct { uint64_t ph, a; double still_since, named_at; float p[3], q[4]; int held, sent; } P2Own;

static P2Follow g_p2f[P2_MAX];   // under g_lock (lines arrive on the network threads)
static int g_np2f;
static double g_p2_off = 1e9;    // min(arrival - send) over lines: the clock offset plus the least travel time
static P2Own g_p2o[P2_MAX];      // the game thread only
static uint64_t g_p2_held[P2_MAX];   // placements this game's player holds now (under g_lock; lines for them are dropped)
static int g_np2_held;
static uint64_t g_p2_tmp;
static uint64_t g_p2_mine[P2_MINE_MAX];   // placements this game owns (moving or at rest; the game thread)
static int g_np2_mine;
static struct { uint64_t ph; float dv[3]; double at; } g_p2_push[32];   // pushes for things this game owns (under g_lock)
static int g_np2_push;
static int p2_is_mine(uint64_t ph) { for (int i = 0; i < g_np2_mine; i++) if (g_p2_mine[i] == ph) return 1; return 0; }
static void p2_mine_add(uint64_t ph) { if (!p2_is_mine(ph) && g_np2_mine < P2_MINE_MAX) g_p2_mine[g_np2_mine++] = ph; }
static void p2_mine_drop(uint64_t ph) { for (int i = 0; i < g_np2_mine; i++) if (g_p2_mine[i] == ph) { g_p2_mine[i] = g_p2_mine[--g_np2_mine]; return; } }
// ---- TASK-164: why a thing went away (Saito, 2026-12-04: Dungeon046's river board, a game-side loop: Dead -> RespawnTrigger
// Logic_Delete / Logic_Create every ~22 s). v2 knew only "the actor pointer changed" (owner) and "lines stopped for 1.5 s" (follower);
// a follower whose own twin died (or whose owner's did) kept driving or re-making it at the owner's last pose: it wrote that pose (the
// river's end) into the PreActor record and asked for the actor again, so the game's respawn could come back at the pit, twice, or be
// pulled there. Now the game's death hook (coop_item_died -> p2_died, the reason the game gives) decides:
//   owner:    a thing this game owns died here: "y e <key> <reason> <id>" to the others, and it is no longer this game's.
//   follower: the end line ends the follow; a non-break death (the game's own life cycle: abyss, pit, drowned, its logic) is
//             MIRRORED on its twin here (the same death request), so both games' loops stay in step and players can ride the same
//             board (Saito's choice). A break (b lines, TASK-058) is left to breaks. The record gets its own pose back.
//   follower, its own twin died first: the follow ends here, and the owner's lines for that key are dropped until both the owner's
//             end line came (or its lines stopped: P2_LOST_S, the same rule as any follow) AND the game made the thing again here
//             (the create hook, same placement): the old life's poses never drive the new actor.
// No names, no timing of its own: the game's death and create hooks say what happened.
typedef struct { uint64_t ph; int reason, id; } P2Died;
#define P2_DIED_Q 32
static P2Died g_p2_died[P2_DIED_Q], g_p2_ends[P2_DIED_Q];   // deaths here (the death hook's thread) / end lines (network) -> game thread, g_lock
static int g_np2_died, g_np2_ends;
#define P2_DEAD_MAX 64
static struct { uint64_t ph; int ended, made; double last_rx; } g_p2_dead[P2_DEAD_MAX];   // followed things dead here, not yet re-made (g_lock)
static volatile int g_np2_dead;
static int p2_dead_find(uint64_t ph) {   // under g_lock
    for (int i = 0; i < g_np2_dead; i++) if (g_p2_dead[i].ph == ph) return i;
    return -1;
}
static void p2_dead_drop(int i) { g_p2_dead[i] = g_p2_dead[g_np2_dead - 1], g_np2_dead--; }   // under g_lock
static void p2_dead_add(uint64_t ph, int ended, double now) {   // under g_lock
    int i = p2_dead_find(ph);
    if (i < 0) {
        if (g_np2_dead == P2_DEAD_MAX) memmove(g_p2_dead, g_p2_dead + 1, sizeof g_p2_dead[0] * (P2_DEAD_MAX - 1)), g_np2_dead--;   // the oldest goes
        i = g_np2_dead++;
        g_p2_dead[i].ph = ph, g_p2_dead[i].ended = 0, g_p2_dead[i].made = 0;
    }
    g_p2_dead[i].ended |= ended, g_p2_dead[i].last_rx = now;
}
static int g_np2o;
static char g_p2_out[16384];     // "y" lines this game sends (under g_lock)
static size_t g_np2_out;
static int g_p2_on = -1;
static double g_p2_delay = 0.1;

static double p2_wall(void) { return (double)plat_now_ns() / 1e9; }
static int p2_enabled(void) {
    if (g_p2_on < 0) {
        const char *e = cfg_get("TOTK_COOP_P2"), *d = cfg_get("TOTK_COOP_P2_DELAY");
        g_p2_on = !(e && !strcmp(e, "0"));   // default on (PROP-008 play-test defaults, Saito 2026-11-28): TOTK_COOP_P2=0 = the old object sync
        if (d && *d) g_p2_delay = atof(d);
        rt_log("coop: p2: physics sync v2 %s", g_p2_on ? "on: the owner simulates, the others drive their copy the Recall way (TOTK_COOP_P2=0: the old movement sync)"
                                                : "off (TOTK_COOP_P2=0): the old object movement sync");
    }
    return g_p2_on;
}

// The actor's main rigid body (= main+0x98b050) and its current pose: the wrapper's 3x4 row-major at +0x98.
static uint64_t p2_rb(uint64_t a) {
    uint64_t comps = 0, pc = 0, body = 0, rb = 0;
    return rd(a + 0x228, &comps, 8) && plausible(comps) && rd(comps + 0x50, &pc, 8) && plausible(pc) && rd(pc + 0x20, &body, 8) &&
                   plausible(body) && rd(body + 0x150, &rb, 8) && plausible(rb) ? rb : 0;
}
// TASK-088: a run-time thing (no placement) has a key from the spawn registry (coop_spawn.inc); v2 knows things by p2_key.
static uint64_t sp_key_of(uint64_t a);
static int sp_known(uint64_t key);
static uint64_t sp_actor(uint64_t key);
static void sp_seen(uint64_t a, const char *name);
static void sp_tick(Cpu *c, double wall);
static void sp_fallback(Cpu *c, uint64_t key, const float p[3], const float q[4], int author, double wall);
static double g_p2_walk_last;   // wall s of the last full actor walk (p2_walk)
static uint64_t p2_key(uint64_t a) {
    uint64_t h = placement_hash(a);
    return h ? h : sp_key_of(a);
}
static void p2_m2q(const float m[12], float q[4]) {   // row-major 3x4 -> quaternion x y z w
    float r00 = m[0], r01 = m[1], r02 = m[2], r10 = m[4], r11 = m[5], r12 = m[6], r20 = m[8], r21 = m[9], r22 = m[10];
    float tr = r00 + r11 + r22;
    if (tr > 0) { float s = sqrtf(tr + 1) * 2; q[3] = s / 4, q[0] = (r21 - r12) / s, q[1] = (r02 - r20) / s, q[2] = (r10 - r01) / s; }
    else if (r00 > r11 && r00 > r22) { float s = sqrtf(1 + r00 - r11 - r22) * 2; q[3] = (r21 - r12) / s, q[0] = s / 4, q[1] = (r01 + r10) / s, q[2] = (r02 + r20) / s; }
    else if (r11 > r22) { float s = sqrtf(1 + r11 - r00 - r22) * 2; q[3] = (r02 - r20) / s, q[0] = (r01 + r10) / s, q[1] = s / 4, q[2] = (r12 + r21) / s; }
    else { float s = sqrtf(1 + r22 - r00 - r11) * 2; q[3] = (r10 - r01) / s, q[0] = (r02 + r20) / s, q[1] = (r12 + r21) / s, q[2] = s / 4; }
}
static void p2_q2r(const float q[4], float r[9]) {   // quaternion -> row-major 3x3
    float x = q[0], y = q[1], z = q[2], w = q[3];
    r[0] = 1 - 2 * (y * y + z * z), r[1] = 2 * (x * y - z * w), r[2] = 2 * (x * z + y * w);
    r[3] = 2 * (x * y + z * w), r[4] = 1 - 2 * (x * x + z * z), r[5] = 2 * (y * z - x * w);
    r[6] = 2 * (x * z - y * w), r[7] = 2 * (y * z + x * w), r[8] = 1 - 2 * (x * x + y * y);
}
static int p2_pose(uint64_t rb, float p[3], float q[4]) {
    float m[12];
    if (!rb || !rd(rb + 0x98, m, 48)) return 0;
    for (int i = 0; i < 12; i++) if (!isfinite(m[i])) return 0;
    p[0] = m[3], p[1] = m[7], p[2] = m[11];
    p2_m2q(m, q);
    return 1;
}
static void p2_qnorm(float q[4]) {
    float n = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (n > 1e-6f) for (int i = 0; i < 4; i++) q[i] /= n;
}
static void p2_slerp(const float a[4], const float b0[4], float u, float out[4]) {
    float b[4] = {b0[0], b0[1], b0[2], b0[3]};
    float d = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
    if (d < 0) d = -d, b[0] = -b[0], b[1] = -b[1], b[2] = -b[2], b[3] = -b[3];
    if (d > 0.9995f) { for (int i = 0; i < 4; i++) out[i] = a[i] + (b[i] - a[i]) * u; p2_qnorm(out); return; }
    float th = acosf(d), s = sinf(th), wa = sinf((1 - u) * th) / s, wb = sinf(u * th) / s;
    for (int i = 0; i < 4; i++) out[i] = a[i] * wa + b[i] * wb;
}
// The rotation that takes a to b as a rotation vector (axis * angle, rad).
static void p2_qdiff(const float a[4], const float b[4], float w[3]) {
    // e = b * conj(a)
    float ax = -a[0], ay = -a[1], az = -a[2], aw = a[3];
    float ex = b[3] * ax + b[0] * aw + b[1] * az - b[2] * ay;
    float ey = b[3] * ay - b[0] * az + b[1] * aw + b[2] * ax;
    float ez = b[3] * az + b[0] * ay - b[1] * ax + b[2] * aw;
    float ew = b[3] * aw - b[0] * ax - b[1] * ay - b[2] * az;
    if (ew < 0) ex = -ex, ey = -ey, ez = -ez, ew = -ew;
    float s = sqrtf(ex * ex + ey * ey + ez * ez);
    if (s < 1e-7f) { w[0] = 2 * ex, w[1] = 2 * ey, w[2] = 2 * ez; return; }
    float ang = 2 * atan2f(s, ew);
    w[0] = ex / s * ang, w[1] = ey / s * ang, w[2] = ez / s * ang;
}

// ---- the owner's side (game thread)
static void p2_out(const char *line, int n) {   // under g_lock
    if (n > 0 && g_np2_out + (size_t)n < sizeof g_p2_out) memcpy(g_p2_out + g_np2_out, line, (size_t)n), g_np2_out += (size_t)n;
    else if (n > 0) {
        static int told;
        if (!told++) rt_log("coop: p2: outgoing lines full (%zu bytes waiting): a line dropped", g_np2_out);
    }
}
// The lines to send, as many whole lines as fit in cap; the rest stay for the next call (lead's TASK-076 review: all or
// none dropped the whole batch when the caller's room was short - a guest's net thread shares one 16 KiB buffer with a
// join's progress snapshot - and with it an owner's single "at rest" line, so the copy was let go short of its rest pose).
static size_t p2_take_lines(char *out, size_t cap) {
    plat_mutex_lock(&g_lock);
    size_t n = g_np2_out <= cap ? g_np2_out : 0;
    if (!n && g_np2_out)   // not all fit: up to the last whole line that does
        for (size_t k = cap; k > 0; k--)
            if (g_p2_out[k - 1] == '\n') { n = k; break; }
    if (n) {
        memcpy(out, g_p2_out, n);
        memmove(g_p2_out, g_p2_out + n, g_np2_out - n);
        g_np2_out -= n;
    }
    plat_mutex_unlock(&g_lock);
    return n;
}
static int p2_following(uint64_t ph) {   // under g_lock
    for (int i = 0; i < g_np2f; i++) if (g_p2f[i].ph == ph) return 1;
    return 0;
}
typedef struct { uint64_t a[P2_MAX], moving[P2_MAX]; int n, nm; char how[P2_MAX]; } P2Held;
static int p2_recalled(uint64_t a) {   // the game's Recall is moving it: [rb+0x68] bit 38 (set by main+0x447998 for Recall)
    uint64_t rb = p2_rb(a), fl = 0;
    return rb && rd(rb + 0x68, &fl, 8) && (fl >> 38 & 1);
}
static int p2_following(uint64_t ph);
// Claiming anything placed that moves here (settling, traps) is off (Saito: leave what the game moves by itself alone). TODO
// (impulse hooks 0x312718 / 0x29ae114 / 0x44be18): a hit, bomb or arrow on a thing nobody owns yet makes this game its owner.
static int g_p2_claim_moving = 1;   // Saito (2026-11-28 evening): anything a player sets moving syncs, chain reactions too; things the
                                     // game moves the same in every world are claimed by both, the lower id keeps it, the others mirror it
// A placed thing this game's physics moves (not a copy of another's): its body reports speed AND it really moved since the last
// look (0.1 s). s1f: a liftable chest and a spike ball near the start report short speed spikes at rest without moving, in both
// games, and were claimed every few seconds. Bodies the game drives itself (keyframed: [rb+0x68] bit 7) are never claimed.
static struct { uint64_t a; float p[3]; } g_p2_cand[256];   // speed seen at the last look (the game thread)
static int g_np2_cand, g_np2_cand_next;
static struct { uint64_t a; float p[3]; } g_p2_cand_new[256];
static int p2_moving_here(uint64_t a, const char *name) {
    // Things with their own AI move themselves in every world (TASK-082: Animal_SkyCassowary_A's copy was "pushed here" by its own AI
    // 500+ times, each sent to its owner and followed again; birds, fish and insects were claimed and followed the same way).
    if (!strncmp(name, "Enemy_", 6) || !strncmp(name, "Npc_", 4) || !strncmp(name, "Player", 6) || !strncmp(name, "Horse", 5) ||
        !strncmp(name, "Animal_", 7)) return 0;
    uint64_t rb = p2_rb(a), fl = 0;
    float v[3], p[3];
    if (!rb || !rd(rb + 0x68, &fl, 8) || (fl & 0x80) || !rd(rb + 0xf8, v, 12) || !isfinite(v[0] + v[1] + v[2]) || !rd(a + POS_AT, p, 12)) return 0;
    if (v[0] * v[0] + v[1] * v[1] + v[2] * v[2] <= P2_BUMP_MPS * P2_BUMP_MPS) return 0;
    if (g_np2_cand_next < 256) g_p2_cand_new[g_np2_cand_next].a = a, memcpy(g_p2_cand_new[g_np2_cand_next].p, p, 12), g_np2_cand_next++;
    for (int i = 0; i < g_np2_cand; i++)
        if (g_p2_cand[i].a == a) {
            float d[3] = {p[0] - g_p2_cand[i].p[0], p[1] - g_p2_cand[i].p[1], p[2] - g_p2_cand[i].p[2]};
            return d[0] * d[0] + d[1] * d[1] + d[2] * d[2] > 0.02f * 0.02f;
        }
    return 0;   // first look: seen again moving next time
}
static int dev2_driven_here(uint64_t build);   // coop_devices2.inc (fix/coop-build-owner): this game's player steers the build
static int p2_held_cb(uint64_t a, const char *name, void *ctx) {
    P2Held *h = ctx;
    uint64_t ph = placement_hash(a);
    if (!ph) sp_seen(a, name), ph = sp_key_of(a);   // TASK-088: made during play (registered there when it is a shared kind)
    if (h->n >= P2_MAX || !ph) return 0;
    if (fused_attached(a)) return 0;   // TASK-131: fused to a weapon/shield (the same actor): it moves with the hand, not a world thing
    // PROP-011: a part of a build this game's player holds is held too (with the glue in every game the build moves as one; the whole
    // build is this game's, not only the grabbed part - the others' parts followed their old owner and tore the build)
    // fix/coop-build-owner: and a build this game's player steers (its steering stick switched it on here): the driver's game owns it
    if (held_by_ultrahand(a) || held_by_autobuild(a) || p2_recalled(a) || build_held(actor_build(a)) || dev2_driven_here(actor_build(a))) {
        if (solo_actor_why(a, "(physics, held)")) { solo_key_mark(ph); return 0; }   // TASK-169: local here: not this game's to send
        h->a[h->n++] = a, h->how[h->n - 1] = 1;
    } else if (g_p2_claim_moving && h->nm < P2_MAX && p2_moving_here(a, name)) {   // off: Saito 12:05, the game's own movers stay vanilla
        if (solo_actor_why(a, "(physics, moving)")) { solo_key_mark(ph); return 0; }   // TASK-169
        plat_mutex_lock(&g_lock);
        int f = p2_following(ph) || (g_np2_dead && p2_dead_find(ph) >= 0);   // TASK-164: a dead one moving out (its death playing out) is not claimed
        plat_mutex_unlock(&g_lock);
        if (!f) h->moving[h->nm++] = a;
    }
    return 0;
}
static void p2_own_tick(double wall) {
    static double next_scan;
    if (wall >= next_scan) {   // what this game's player holds: the actor list, 10 times a second
        next_scan = wall + 0.1;
        static P2Held h;
        memset(&h, 0, sizeof h);
        g_np2_cand_next = 0;
        each_actor(p2_held_cb, &h);
        memcpy(g_p2_cand, g_p2_cand_new, sizeof g_p2_cand[0] * (size_t)g_np2_cand_next), g_np2_cand = g_np2_cand_next;
        for (int k = 0; k < h.nm; k++) {   // moving here and nobody else's: this game owns it until it rests (a bump, a fall, a hit)
            uint64_t ph = p2_key(h.moving[k]);
            int i = 0;
            while (i < g_np2o && g_p2o[i].ph != ph) i++;
            if (i < g_np2o || g_np2o == P2_MAX) continue;
            memset(&g_p2o[i], 0, sizeof g_p2o[i]), g_p2o[i].ph = ph, g_p2o[i].a = h.moving[k], g_np2o++;
            p2_mine_add(ph);
            char nm[48] = "";
            actor_name(h.moving[k], nm);
            rt_log("coop: p2: own %s placement %016llx (moving here)", nm, (unsigned long long)ph);
        }
        for (int i = 0; i < g_np2o; i++) g_p2o[i].held = 0;
        for (int k = 0; k < h.n; k++) {
            uint64_t ph = p2_key(h.a[k]);
            int i = 0;
            while (i < g_np2o && g_p2o[i].ph != ph) i++;
            if (i == g_np2o) {
                if (g_np2o == P2_MAX) continue;
                memset(&g_p2o[i], 0, sizeof g_p2o[i]), g_p2o[i].ph = ph, g_p2o[i].a = h.a[k], g_np2o++;
                char nm[48] = "";
                float ap[3] = {0, 0, 0};
                actor_name(h.a[k], nm);
                rd(h.a[k] + POS_AT, ap, 12);
                rt_log("coop: p2: own %s placement %016llx at %.1f %.1f %.1f (%s, record %#llx)", nm, (unsigned long long)ph, ap[0], ap[1], ap[2],
                       held_by_ultrahand(h.a[k]) ? "Ultrahand" : held_by_autobuild(h.a[k]) ? "Autobuild" : dev2_driven_here(actor_build(h.a[k])) ? "steering stick" : "Recall", (unsigned long long)(rd64(h.a[k] + 0x370, &g_p2_tmp) ? g_p2_tmp : 0));
            }
            g_p2o[i].held = 1, g_p2o[i].still_since = 0;
            p2_mine_add(ph);
        }
        plat_mutex_lock(&g_lock);
        g_np2_held = 0;
        for (int k = 0; k < h.n; k++) g_p2_held[g_np2_held++] = p2_key(h.a[k]);
        plat_mutex_unlock(&g_lock);
    }
    for (int i = 0; i < g_np2o; i++) {
        P2Own *o = &g_p2o[i];
        float p[3], q[4];
        int gone = p2_key(o->a) != o->ph || !p2_pose(p2_rb(o->a), p, q) || fused_attached(o->a);   // TASK-131: fused here: no longer a world thing
        int rest = 0;
        if (!gone && !o->held) {
            float dp = fabsf(p[0] - o->p[0]) + fabsf(p[1] - o->p[1]) + fabsf(p[2] - o->p[2]);
            float dq = fabsf(q[0] - o->q[0]) + fabsf(q[1] - o->q[1]) + fabsf(q[2] - o->q[2]) + fabsf(q[3] - o->q[3]);
            if (dp < P2_STILL_M && dq < P2_STILL_Q) { if (!o->still_since) o->still_since = wall; }
            else o->still_since = 0;
            rest = o->still_since && wall - o->still_since >= P2_REST_S;
        }
        if (!gone && solo_actor_why(o->a, "(physics, was synced)")) {   // TASK-169: it became local here: one last "at rest" where it is
            char line[200];
            int n = snprintf(line, sizeof line, "y %llx %.4f %.4f %.4f %.4f %.5f %.5f %.5f %.5f 1 %d 0\n", (unsigned long long)o->ph, wall, p[0],
                             p[1], p[2], q[0], q[1], q[2], q[3], my_id());
            plat_mutex_lock(&g_lock);
            p2_out(line, n);
            solo_key_mark_locked(o->ph);
            plat_mutex_unlock(&g_lock);
            rt_log("coop: p2: own placement %016llx is local now (TASK-169): stopped where it is, no longer sent", (unsigned long long)o->ph);
            p2_mine_drop(o->ph);
            g_p2o[i--] = g_p2o[--g_np2o];
            continue;
        }
        if (!gone) {
            memcpy(o->p, p, 12), memcpy(o->q, q, 16);
            char line[200];
            int n = snprintf(line, sizeof line, "y %llx %.4f %.4f %.4f %.4f %.5f %.5f %.5f %.5f %d %d %d\n", (unsigned long long)o->ph, wall, p[0],
                             p[1], p[2], q[0], q[1], q[2], q[3], rest, my_id(), o->held);   // PROP-011: + held
            plat_mutex_lock(&g_lock);
            p2_out(line, n);
            plat_mutex_unlock(&g_lock);
            o->sent++;
            if (o->held && wall - o->named_at >= 2.0) {   // TASK-088: named while held, so a game that lacks it can make it
                char nm[48] = "";
                if (actor_name(o->a, nm)) {
                    n = snprintf(line, sizeof line, "w = %llx %d %s %.4f %.4f %.4f %.5f %.5f %.5f %.5f\n", (unsigned long long)o->ph, my_id(), nm,
                                 p[0], p[1], p[2], q[0], q[1], q[2], q[3]);
                    plat_mutex_lock(&g_lock);
                    p2_out(line, n);
                    plat_mutex_unlock(&g_lock);
                }
                o->named_at = wall;
            }
        }
        if (gone || rest) {
            rt_log("coop: p2: own placement %016llx %s after %d samples", (unsigned long long)o->ph, gone ? "gone" : "at rest", o->sent);
            g_p2o[i--] = g_p2o[--g_np2o];
        }
    }
}

// ---- a line from another game (network threads)
static void p2_line(const char *line) {
    unsigned long long ph;
    double t;
    float p[3], q[4];
    int rest, id = -1, held = 0;
    if (line[1] == ' ' && line[2] == 'e' && line[3] == ' ') {   // TASK-164: "y e <key> <reason> <id>": the owner's thing died there
        int reason = -1;
        if (sscanf(line, "y e %llx %d %d", &ph, &reason, &id) < 3 || id == my_id() || !ph) return;
        plat_mutex_lock(&g_lock);
        if (g_np2_ends < P2_DIED_Q) g_p2_ends[g_np2_ends].ph = ph, g_p2_ends[g_np2_ends].reason = reason, g_p2_ends[g_np2_ends++].id = id;
        plat_mutex_unlock(&g_lock);
        return;
    }
    if (sscanf(line, "y %llx %lf %f %f %f %f %f %f %f %d %d %d", &ph, &t, &p[0], &p[1], &p[2], &q[0], &q[1], &q[2], &q[3], &rest, &id, &held) < 10) return;
    if (id == my_id()) return;
    double now = p2_wall();
    plat_mutex_lock(&g_lock);
    double off = now - t;
    if (off < g_p2_off) g_p2_off = off;
    else g_p2_off += 0.0005;   // follow a slow drift up (~1 ms per 2 lines)
    for (int k = 0; k < g_np2_held; k++)
        if (g_p2_held[k] == ph) { plat_mutex_unlock(&g_lock); return; }
    if (solo_key_skip_locked(ph)) { plat_mutex_unlock(&g_lock); return; }   // TASK-169: local here
    int d = g_np2_dead ? p2_dead_find(ph) : -1;
    if (d >= 0) { g_p2_dead[d].last_rx = now; plat_mutex_unlock(&g_lock); return; }   // TASK-164: the old life's poses (its twin died here)
    int i = 0;
    while (i < g_np2f && g_p2f[i].ph != ph) i++;
    if (i == g_np2f && g_np2f < P2_MAX) memset(&g_p2f[i], 0, sizeof g_p2f[i]), g_p2f[i].ph = ph, g_np2f++;
    if (i < g_np2f) {
        P2Follow *f = &g_p2f[i];
        P2Sample *s = &f->ring[f->head];
        s->t = t, memcpy(s->p, p, 12), memcpy(s->q, q, 16), s->rest = rest;
        f->head = (f->head + 1) % P2_RING;
        if (f->n < P2_RING) f->n++;
        f->last_rx = now, f->sender = id, f->sheld = held;
    }
    plat_mutex_unlock(&g_lock);
}

static void p2_push_line(const char *line) {
    unsigned long long ph;
    float dv[3];
    int id = -1;
    if (sscanf(line, "z %llx %f %f %f %d", &ph, &dv[0], &dv[1], &dv[2], &id) < 4 || id == my_id()) return;
    plat_mutex_lock(&g_lock);
    if (solo_key_skip_locked(ph)) { plat_mutex_unlock(&g_lock); return; }   // TASK-169: local here
    if (g_np2_push < 32) g_p2_push[g_np2_push].ph = ph, memcpy(g_p2_push[g_np2_push].dv, dv, 12), g_p2_push[g_np2_push].at = p2_wall(), g_np2_push++;
    plat_mutex_unlock(&g_lock);
}

// The pose at sender time tt (between the two samples around it; past the newest: carried on by the last two for up to 0.25 s).
// 1 = found; *rest = the newest is the rest pose and tt is past it.
static int p2_at(const P2Follow *f, double tt, float p[3], float q[4], int *rest) {
    *rest = 0;
    if (!f->n) return 0;
    const P2Sample *nw = &f->ring[(f->head + P2_RING - 1) % P2_RING];
    if (tt >= nw->t) {
        memcpy(p, nw->p, 12), memcpy(q, nw->q, 16);
        if (nw->rest) { *rest = 1; return 1; }
        if (f->n >= 2) {
            const P2Sample *pv = &f->ring[(f->head + P2_RING - 2) % P2_RING];
            double span = nw->t - pv->t, ex = tt - nw->t;
            if (span > 1e-4 && ex < 0.25) {
                float u = (float)(ex / span);
                for (int k = 0; k < 3; k++) p[k] = nw->p[k] + (nw->p[k] - pv->p[k]) * u;
            }
        }
        return 1;
    }
    for (int i = 1; i < f->n; i++) {
        const P2Sample *b = &f->ring[(f->head + P2_RING - i) % P2_RING], *a = &f->ring[(f->head + P2_RING - i - 1) % P2_RING];
        if (a->t <= tt && tt <= b->t) {
            float u = b->t > a->t ? (float)((tt - a->t) / (b->t - a->t)) : 1;
            for (int k = 0; k < 3; k++) p[k] = a->p[k] + (b->p[k] - a->p[k]) * u;
            p2_slerp(a->q, b->q, u, q);
            return 1;
        }
    }
    const P2Sample *old = &f->ring[(f->head + P2_RING - f->n) % P2_RING];   // older than the ring: its oldest
    memcpy(p, old->p, 12), memcpy(q, old->q, 16);
    return 1;
}

// ---- scenery -> actor (research.md R6). A placed thing nobody here has touched is a PreActor: a record (0x100 bytes; the
// actor's [actor+0x370]) with +0x20 its actor (0 while it is scenery), +0x40 pos, +0x4c rot, +0x88 placement hash, +0xf0
// 0x7fffffff7fffffff and +0xf8 main+0x2d027d8 (checked here as the record's mark). Records sit in pools at a 0x100 stride, so
// the index is built from the pools around the records of the placed actors this game has (exact placement-hash match). The
// game's own turn-to-actor main+0x2b046f0(record, &opts, &mode) (Ultrahand targeting calls it so: 0x194b060, 0x19d8e0,
// 0x2aecd40) asks the PreActor manager to create its actor (0x5993d0 -> requestCreateActorAsync); it appears a few frames later.
#define P2_REC_MARK 0x7002d027d8ull
#define P2_REC_WIN (1u << 20)        // scanned around each seed record, each way
#define P2_IDX 65536
static struct { uint64_t ph, rec; } g_p2_idx[P2_IDX];   // the game thread only (open addressing)
static int g_p2_nidx;
static uint64_t g_p2_seed_lo[64], g_p2_seed_hi[64];      // pool windows already scanned
static int g_p2_nseed;
// Hotfix 2026-12-05 (Saito's crash 13:56, 2 players): the index above came from a memory scan and lives for the whole run, and
// the mark/hash test passes on a record whose map area has since unloaded: the game frees that memory without clearing it. Eight
// such records (indexed hours earlier, window 0x217832080) were handed to the PreActor create (p2_request_actor) and the game read
// their area's freed placement data: FATAL access violation in main+0x5111a0 (byml read, from 0x7d621c "ConstraintLink").
// The game's own rule for a live placed record (static RE): the PreActor manager [[main+0x395dfe8]] keeps one slot per loaded
// area in two tables (count u32 +0xa8 / slots +0xb0, count u32 +0xb8 / slots +0xc0; slot stride 0x68). A slot holds its records
// at +0x8 (0x100 stride) with +0x10 (u32) of them in use: create 0x59c870 makes record n at base + n*0x100 (0x59d488..0x59d4fc,
// refused unless used < capacity +0x0) and the manager's update 0x59b500/0x59b650 walks exactly these. A record is used only
// while it lies inside a slot's used range. (Run-time records come from the manager's free list, +0xf0/+0xd8, and have no
// placement hash, so p2 never looks them up.) The slot tables are read once per frame (g_p2_frame, p2_tick).
#define P2_PREACTOR_MGR 0x700395dfe8ull
#define P2_SLOT_MAX 2048
static struct { uint64_t lo, hi; } g_p2_slot[P2_SLOT_MAX];
static int g_p2_nslot = -1;   // -1: not read this frame
static unsigned g_p2_frame, g_p2_slot_frame;
static void p2_slots_read(void) {
    g_p2_nslot = 0;
    uint64_t mgr = 0;
    if (!rd64(P2_PREACTOR_MGR, &mgr) || !plausible(mgr) || !rd64(mgr, &mgr) || !plausible(mgr)) return;
    static uint8_t raw[P2_SLOT_MAX * 0x68];
    for (int t = 0; t < 2; t++) {
        uint32_t n = 0;
        uint64_t arr = 0;
        if (!rd(mgr + 0xa8 + 0x10 * t, &n, 4) || !rd64(mgr + 0xb0 + 0x10 * t, &arr) || !n || !plausible(arr)) continue;
        if (n > (uint32_t)(P2_SLOT_MAX - g_p2_nslot)) n = (uint32_t)(P2_SLOT_MAX - g_p2_nslot);
        if (!rd(arr, raw, (size_t)n * 0x68)) continue;
        for (uint32_t i = 0; i < n; i++) {
            uint64_t base;
            uint32_t used;
            memcpy(&base, raw + i * 0x68 + 0x8, 8), memcpy(&used, raw + i * 0x68 + 0x10, 4);
            if (base && used) g_p2_slot[g_p2_nslot].lo = base, g_p2_slot[g_p2_nslot++].hi = base + ((uint64_t)used << 8);
        }
    }
}
static int p2_rec_live(uint64_t r) {   // r is a record the game still uses (inside a loaded area's slot)
    if (g_p2_nslot < 0 || g_p2_slot_frame != g_p2_frame) p2_slots_read(), g_p2_slot_frame = g_p2_frame;
    for (int i = 0; i < g_p2_nslot; i++)
        if (r >= g_p2_slot[i].lo && r < g_p2_slot[i].hi) return !((r - g_p2_slot[i].lo) & 0xff);
    return 0;
}
static int p2_is_rec(uint64_t r, uint64_t *ph) {
    uint64_t m[2];
    return rd(r + 0xf0, m, 16) && m[0] == 0x7fffffff7fffffffull && m[1] == P2_REC_MARK && rd(r + 0x88, ph, 8) && *ph && *ph != ~0ull &&
           p2_rec_live(r);
}
static void p2_idx_put(uint64_t ph, uint64_t rec) {
    if (g_p2_nidx >= P2_IDX * 3 / 4) return;
    unsigned h = (unsigned)(ph ^ ph >> 29) & (P2_IDX - 1);
    while (g_p2_idx[h].ph && g_p2_idx[h].ph != ph) h = (h + 1) & (P2_IDX - 1);
    if (!g_p2_idx[h].ph) g_p2_nidx++;
    g_p2_idx[h].ph = ph, g_p2_idx[h].rec = rec;
}
static uint64_t p2_idx_get(uint64_t ph) {
    unsigned h = (unsigned)(ph ^ ph >> 29) & (P2_IDX - 1);
    for (int n = 0; n < P2_IDX && g_p2_idx[h].ph; n++, h = (h + 1) & (P2_IDX - 1))
        if (g_p2_idx[h].ph == ph) return g_p2_idx[h].rec;
    return 0;
}
static void p2_scan_pool(uint64_t seed) {
    for (int i = 0; i < g_p2_nseed; i++) if (seed >= g_p2_seed_lo[i] && seed < g_p2_seed_hi[i]) return;
    uint64_t lo = seed - P2_REC_WIN, hi = seed + P2_REC_WIN, ph;
    int found = 0;
    for (uint64_t r = lo; r < hi; r += 0x100) if (p2_is_rec(r, &ph)) p2_idx_put(ph, r), found++;
    if (g_p2_nseed < 64) g_p2_seed_lo[g_p2_nseed] = lo, g_p2_seed_hi[g_p2_nseed] = hi, g_p2_nseed++;
    rt_log("coop: p2: record pool %#llx..%#llx: %d records (index %d)", (unsigned long long)lo, (unsigned long long)hi, found, g_p2_nidx);
}
// Placements followed here with no actor found through their record: the 2 s seed walk also looks for their actor (TASK-082: a full
// actor walk per such copy per frame - every read a process_vm_readv - took ~1.2 ms each and grew with play: 78 copies, 7 fps).
static uint64_t g_p2_want[P2_MAX], g_p2_found[P2_MAX][2];
static int g_np2_want, g_np2_found;
static int p2_seed_cb(uint64_t a, const char *name, void *ctx) {
    (void)name, (void)ctx;
    uint64_t rec = 0, ph;
    if (g_np2_want) {
        uint64_t aph = placement_hash(a);
        for (int i = 0; aph && i < g_np2_want; i++)
            if (g_p2_want[i] == aph && g_np2_found < P2_MAX) { g_p2_found[g_np2_found][0] = aph, g_p2_found[g_np2_found++][1] = a; break; }
    }
    if (rd(a + 0x370, &rec, 8) && plausible(rec) && !(rec & 0x7f) && p2_is_rec(rec, &ph)) p2_scan_pool(rec);
    return 0;
}
static double g_p2_walk_next;
static void p2_walk(double wall) {   // at most once per 2 s: the pools around the placed actors there are now, and the wanted actors
    if (wall < g_p2_walk_next) return;
    g_p2_walk_next = wall + 2;
    g_p2_walk_last = wall;
    g_np2_found = 0;
    each_actor(p2_seed_cb, NULL);
    g_np2_want = 0;
}
static uint64_t p2_found(uint64_t ph) {   // an actor the last walk found for ph (checked again: it may have gone since)
    for (int i = 0; i < g_np2_found; i++)
        if (g_p2_found[i][0] == ph) { uint64_t a = g_p2_found[i][1]; return plausible(a) && placement_hash(a) == ph ? a : 0; }
    return 0;
}
static void p2_want(uint64_t ph) { for (int i = 0; i < g_np2_want; i++) if (g_p2_want[i] == ph) return; if (g_np2_want < P2_MAX) g_p2_want[g_np2_want++] = ph; }
static uint64_t p2_record(uint64_t ph, double wall) {   // the PreActor record of a placement here, 0 none found
    uint64_t rec = p2_idx_get(ph), h2;
    if (rec && p2_is_rec(rec, &h2) && h2 == ph) return rec;
    static int stale_said;
    uint64_t m[2];
    if (rec && stale_said < 16 && rd(rec + 0xf0, m, 16) && m[1] == P2_REC_MARK && rd(rec + 0x88, &h2, 8) && h2 == ph)
        stale_said++, rt_log("coop: p2: placement %016llx: its indexed record %#llx is in no loaded area's PreActor slot (area unloaded): "
                             "not used", (unsigned long long)ph, (unsigned long long)rec);
    p2_walk(wall);   // a miss: the next walk seeds the pools
    rec = p2_idx_get(ph);
    return rec && p2_is_rec(rec, &h2) && h2 == ph ? rec : 0;
}
// The game's own request (probe r10, a vanilla Ultrahand grab: Ultrahand only marks the record, the PreActor manager's update
// 0x5945f0 then creates the actor with 0x5993d0(record, opts {byte +0x0d = 1, u32 +0x18 = 1, the rest 0})). The actor goes 1 -> 2
// -> 3 -> 4 in the actor manager's processing list; its first update completes the record (+0x98 bit 30) and hides the scenery
// instance. (0x2b046f0, the Ultrahand-side turn-to-actor, made actors the game never activated: state-3 ghosts, s1j-s1o.)
#define P2_PREACTOR_CREATE 0x70005993d0ull
static int p2_request_actor(Cpu *c, uint64_t rec) {
    static uint8_t opts[0x30] __attribute__((aligned(16)));
    memset(opts, 0, sizeof opts);
    opts[0x0d] = 1, *(uint32_t *)(opts + 0x18) = 1;
    return (int)rt_call(c, P2_PREACTOR_CREATE, 2, rec, (uint64_t)(uintptr_t)opts);
}

static void p2_set_mode(Cpu *c, P2Follow *f, int on) {   // the copy stays a normal dynamic body (s1h: switching motion types
    (void)c;                                              // clashed with the game's own and left bodies stuck keyframed)
    f->mode_set = on;
}
static void p2_drive(Cpu *c, uint64_t rb, const float v[3], const float w[3]) {
    static float lv[3], av[3];   // the game reads them through its own address space (as actor_push)
    memcpy(lv, v, 12), memcpy(av, w, 12);
    rt_call(c, RB_SET_VELOCITY, 3, rb, (uint64_t)(uintptr_t)lv, (uint64_t)0);
    rt_call(c, RB_SET_ANGVEL, 3, rb, (uint64_t)(uintptr_t)av, (uint64_t)0);
}

// ---- the copies' drive (game thread, every frame)
static void p2_follow_tick(Cpu *c, double wall, double dt) {
    static P2Follow work[P2_MAX];
    static int done[P2_MAX];
    plat_mutex_lock(&g_lock);
    int n = g_np2f;
    memcpy(work, g_p2f, sizeof work[0] * (size_t)n);
    double off = g_p2_off;
    plat_mutex_unlock(&g_lock);
    for (int i = 0; i < n; i++) {
        P2Follow *f = &work[i];
        done[i] = 0;
        int mine = 0;
        for (int k = 0; k < g_np2o; k++) if (g_p2o[k].ph == f->ph && g_p2o[k].held) mine = 1;
        if (f->a && p2_key(f->a) != f->ph) {   // the game removed or replaced that actor: never touch its old body again
            rt_log("coop: p2: placement %016llx: its actor here went away (was %#llx), looking again", (unsigned long long)f->ph,
                   (unsigned long long)f->a);
            f->a = f->rb = 0, f->mode_set = 0;
        }
        if (f->a) {
            uint64_t rb = p2_rb(f->a);
            if (rb != f->rb) {
                rt_log("coop: p2: placement %016llx: body changed %#llx -> %#llx", (unsigned long long)f->ph, (unsigned long long)f->rb,
                       (unsigned long long)rb);
                f->rb = rb, f->mode_set = 0;
            }
            if (!rb) f->a = 0;
        }
        float tp[3], tq[4], cp[3], cq[4];
        int rest = 0;
        double tt = wall - off - g_p2_delay + dt;   // the owner's time this copy shows at the end of the next step
        int have_target = p2_at(f, tt, tp, tq, &rest);
        if ((have_target && solo_pos(tp) >= 0) ||
            (f->a && p2_key(f->a) == f->ph && solo_actor_why(f->a, "(physics, a copy)"))) {   // TASK-169: the owner's thing is in an active area, or this copy is local here
            if (have_target && !f->a && solo_pos(tp) >= 0) rt_log("coop: p2: placement %016llx: the owner's pose is in single-player area '%s': not made or driven here",
                                                 (unsigned long long)f->ph, g_solo[solo_pos(tp)].name);
            if (f->mode_set && f->a) p2_set_mode(c, f, 0);
            solo_key_mark(f->ph);
            done[i] = 1;
            continue;
        }
        if (!f->a) {
            int spk = sp_known(f->ph);   // TASK-088: a run-time thing: its actor from the spawn registry (no record, no scenery)
            uint64_t rec = spk ? 0 : p2_record(f->ph, wall), ra = spk ? sp_actor(f->ph) : 0;
            int leaving = 0;
            if (ra || (rec && rd(rec + 0x20, &ra, 8) && plausible(ra) && placement_hash(ra) == f->ph)) {   // the record's own actor
                uint32_t st = 0;
                if (rd(ra + 0x24, &st, 4) && st >= 5) leaving = 1;   // being deleted (our parked ghost): wait until it is gone
                else f->a = ra;
            }
            if (!f->a && !leaving && !spk && !(f->a = p2_found(f->ph))) p2_want(f->ph), p2_walk(wall);   // no per-frame walk (TASK-082)
            f->rb = f->a ? p2_rb(f->a) : 0;
            if (!f->a || !f->rb) {
                f->a = f->rb = 0;
                // Scenery here (Saito, after s1i): the game judges a turn-to-actor request at the RECORD's place, so the owner's
                // current pose goes into the record right before each request (not every frame: s1g's stale scenery twin). A refused
                // request also redraws the scenery there, so a far copy steps along about once a second; at rest it is put once more.
                int at_rest_now = rest && !f->rest_written;
                uint32_t rf = 0;   // s1k: the record changed under a creation in flight left the new actor parked in state 3 (a ghost):
                int in_flight = rec && rd(rec + 0x98, &rf, 4) && (rf & 0xc0000);   // the game's own in-flight bits (0x5993d0)
                if (rec && have_target && !in_flight && !leaving && (at_rest_now || (!rest && wall >= f->turn_at))) {
                    float r[9];
                    p2_q2r(tq, r);
                    if (!f->orig_saved || f->orig_rec != rec)   // TASK-164: its own pose, put back if the follow ends by a death
                        f->orig_saved = rd(rec + 0x40, f->orig_p, 12) && rd(rec + 0x4c, f->orig_r, 36), f->orig_rec = rec;
                    wr(rec + 0x40, tp, 12), wr(rec + 0x4c, r, 36);
                    if (at_rest_now) f->rest_written = 1;
                    f->turn_gap = 1.0;
                    f->turn_at = wall + f->turn_gap;
                    int r2 = p2_request_actor(c, rec);   // the PreActor manager's own creation (tt5: active actors)
                    if (f->turns++ < 2 || at_rest_now)
                        rt_log("coop: p2: placement %016llx is scenery here (record %#llx): put at %.1f %.1f %.1f%s, actor asked (%d)",
                               (unsigned long long)f->ph, (unsigned long long)rec, tp[0], tp[1], tp[2], at_rest_now ? " (rest)" : "", r2);
                }
                if (!rest) f->rest_written = 0;
                if (!rec && !f->started) {
                    f->started = -1;   // logged once
                    rt_log("coop: p2: placement %016llx: no actor and no record here (not loaded?)", (unsigned long long)f->ph);
                }
                // TASK-088 fallback (Saito): another player moves it (Ultrahand/Recall: its "w =" line named it) and it is not in this
                // game: no actor and, after a full walk since, no record (never here, or made during play elsewhere), or a record
                // whose actor the game will not make again (broken or used up here: 3 asks refused). sp_fallback makes a copy by name
                // at the owner's pose under the same key (only near Link, in the same map); v2 then drives it like any copy.
                if (have_target && !spk && !leaving) {
                    if (!f->miss_since) f->miss_since = wall;
                    if ((!rec && g_p2_walk_last > f->miss_since) || (rec && f->turns >= 3)) sp_fallback(c, f->ph, tp, tq, f->sender, wall);
                }
                if (!f->resting && rest) f->resting = 1;
                if (!rest) f->resting = 0;
                if (!f->resting && wall - f->last_rx > P2_LOST_S) done[i] = 1;
                if (rest && f->rest_written) {   // TASK-082: at rest as scenery here, its record holding the rest pose: nothing left to do
                    rt_log("coop: p2: placement %016llx at rest as scenery here: let go", (unsigned long long)f->ph);
                    done[i] = 1;
                }
                continue;
            }
            char nm[48] = "";
            actor_name(f->a, nm);
            rt_log("coop: p2: follow %s placement %016llx (actor %#llx, rb %#llx, record %#llx)", nm, (unsigned long long)f->ph,
                   (unsigned long long)f->a, (unsigned long long)f->rb, (unsigned long long)(rd64(f->a + 0x370, &g_p2_tmp) ? g_p2_tmp : 0));
            f->started = 1, f->log_at = wall, f->turn_gap = 0, f->wait_logged = 0, f->miss_since = 0;
        }
        if (mine) {   // this game's player took it: this game owns it now, its lines go out
            rt_log("coop: p2: follow placement %016llx ends: grabbed here", (unsigned long long)f->ph);
            if (f->mode_set) p2_set_mode(c, f, 0);
            done[i] = 1;
            continue;
        }
        if (!have_target || !p2_pose(f->rb, cp, cq)) continue;
        {   // s1j: an actor our turn-to-actor made sits in state 3 (created, not active: not in the actor list, its drawn pose not
            // updated from its body) for a while; driving or snapping it then left it frozen at its first place. Hands off until 4.
            uint32_t st = 0;
            rd(f->a + 0x24, &st, 4);
            if (st != 4) {
                if (!f->wait_logged) f->wait_logged = 1, rt_log("coop: p2: placement %016llx: actor %#llx not active yet (state %u), waiting",
                                                              (unsigned long long)f->ph, (unsigned long long)f->a, st);
                continue;
            }
            if (f->wait_logged == 1) f->wait_logged = 2, rt_log("coop: p2: placement %016llx: actor active, following", (unsigned long long)f->ph);
        }
        if (rest && f->resting && wall >= f->pull_until) {   // at rest: not driven; a push here goes to the owner (Saito: the owner simulates it)
            float v[3];
            if (rd(f->rb + 0xf8, v, 12) && isfinite(v[0] + v[1] + v[2]) && v[0] * v[0] + v[1] * v[1] + v[2] * v[2] > P2_BUMP_MPS * P2_BUMP_MPS &&
                wall >= f->bump_at) {
                char line[128];
                int ln = snprintf(line, sizeof line, "z %llx %.3f %.3f %.3f %d\n", (unsigned long long)f->ph, v[0], v[1], v[2], my_id());
                plat_mutex_lock(&g_lock);
                p2_out(line, ln);
                plat_mutex_unlock(&g_lock);
                f->bump_at = wall + 0.25, f->pull_until = wall + 0.5;
                rt_log("coop: p2: placement %016llx pushed here (%.2f %.2f %.2f m/s): sent to its owner, copy held at the owner's pose",
                       (unsigned long long)f->ph, v[0], v[1], v[2]);
            } else continue;
        }
        if (!f->mode_set) p2_set_mode(c, f, 1);
        float e[3] = {tp[0] - cp[0], tp[1] - cp[1], tp[2] - cp[2]};
        float err = sqrtf(e[0] * e[0] + e[1] * e[1] + e[2] * e[2]);
        if (err > f->err_max) f->err_max = err;
        f->frames++;
        if (err > P2_SNAP_M) {
            float r[9];
            p2_q2r(tq, r);
            actor_set_transform(c, f->a, tp, r);
            f->snaps++;
            rt_log("coop: p2: placement %016llx snapped (%.2f m off)", (unsigned long long)f->ph, err);
            continue;
        }
        float v[3], w[3];
        p2_qdiff(cq, tq, w);
        float idt = (float)(1.0 / (dt > 0.004 ? dt : 0.004));
        for (int k = 0; k < 3; k++) w[k] *= idt;
        {   // TASK-174: the owner's own velocity (its pose a step earlier to now) plus a gentle pull of what is off (P2_PULL_S, at most
            // P2_PULL_MPS). The whole error in one step (v = error / dt) made any shove here (a rider, the copy's own fans, a body it
            // hits) a velocity of tens of m/s: riders thrown around, a Recalled thing slamming players and breaking on terrain.
            float tp0[3], tq0[4];
            int rest0 = 0;
            if (!p2_at(f, tt - (dt > 0.004 ? dt : 0.004), tp0, tq0, &rest0)) memcpy(tp0, cp, 12);
            float pull[3], pm = 0;
            for (int k = 0; k < 3; k++) pull[k] = (tp0[k] - cp[k]) / P2_PULL_S, pm += pull[k] * pull[k];
            pm = sqrtf(pm);
            float sc = pm > P2_PULL_MPS ? P2_PULL_MPS / pm : 1.0f;
            for (int k = 0; k < 3; k++) v[k] = (tp[k] - tp0[k]) * idt + pull[k] * sc;
        }
        if (rest && wall >= f->pull_until) v[0] = v[1] = v[2] = 0, w[0] = w[1] = w[2] = 0;
        p2_drive(c, f->rb, v, w);
        if (wall >= f->log_at && !f->resting) {
            f->log_at = wall + 0.5;
            rt_log("coop: p2: placement %016llx err %.3f m (max %.3f) v %.2f %.2f %.2f |w| %.2f dt %.4f lag %.3f s, %d frames %d snaps",
                   (unsigned long long)f->ph, err, f->err_max, v[0], v[1], v[2], sqrtf(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]), dt,
                   wall - off - tt, f->frames, f->snaps);
            f->err_max = 0;
        }
        if (rest && !f->resting) {   // stays a copy at rest: watched for pushes here, followed again when the owner moves it
            f->resting = 1;
            rt_log("coop: p2: placement %016llx at rest (%d frames, %d snaps); a push here goes to its owner", (unsigned long long)f->ph,
                   f->frames, f->snaps);
            if (f->mode_set) p2_set_mode(c, f, 0);
        }
        if (!rest) f->resting = 0;
        if (!rest && wall - f->last_rx > P2_LOST_S) {
            rt_log("coop: p2: follow placement %016llx ends: lines stopped (%d frames, %d snaps)", (unsigned long long)f->ph, f->frames, f->snaps);
            if (f->mode_set) p2_set_mode(c, f, 0);
            done[i] = 1;
        }
    }
    plat_mutex_lock(&g_lock);   // write back what the drive learned (the ring stays the network's); drop the finished
    for (int i = 0; i < n; i++)
        for (int j = 0; j < g_np2f; j++) {
            if (g_p2f[j].ph != work[i].ph) continue;
            if (done[i]) g_p2f[j] = g_p2f[--g_np2f];
            else {
                g_p2f[j].a = work[i].a, g_p2f[j].rb = work[i].rb, g_p2f[j].started = work[i].started, g_p2f[j].mode_set = work[i].mode_set;
                g_p2f[j].frames = work[i].frames, g_p2f[j].snaps = work[i].snaps, g_p2f[j].log_at = work[i].log_at;
                g_p2f[j].turns = work[i].turns, g_p2f[j].turn_at = work[i].turn_at, g_p2f[j].turn_gap = work[i].turn_gap;
                g_p2f[j].rest_written = work[i].rest_written, g_p2f[j].wait_logged = work[i].wait_logged, g_p2f[j].parked_since = work[i].parked_since;
                g_p2f[j].resting = work[i].resting, g_p2f[j].bump_at = work[i].bump_at, g_p2f[j].pull_until = work[i].pull_until;
                g_p2f[j].err_max = work[i].err_max, g_p2f[j].miss_since = work[i].miss_since;
                g_p2f[j].orig_saved = work[i].orig_saved, g_p2f[j].orig_rec = work[i].orig_rec;
                memcpy(g_p2f[j].orig_p, work[i].orig_p, 12), memcpy(g_p2f[j].orig_r, work[i].orig_r, 36);
            }
            break;
        }
    plat_mutex_unlock(&g_lock);
}

static int p2_follow_sender(uint64_t ph) {   // under g_lock: the id of the game whose lines this game follows for ph, -1 none
    for (int i = 0; i < g_np2f; i++) if (g_p2f[i].ph == ph) return g_p2f[i].sender;
    return -1;
}
static int p2_follow_held(uint64_t ph) {   // under g_lock: does that game's player hold it (Ultrahand/Recall)
    for (int i = 0; i < g_np2f; i++) if (g_p2f[i].ph == ph) return g_p2f[i].sheld;
    return 0;
}
static uint64_t p2_actor_of(uint64_t ph, double wall, uint64_t *rec_out) {
    if (sp_known(ph)) { if (rec_out) *rec_out = 0; return sp_actor(ph); }   // TASK-088
    uint64_t rec = p2_record(ph, wall), ra = 0;
    if (rec_out) *rec_out = rec;
    if (rec && rd(rec + 0x20, &ra, 8) && plausible(ra) && placement_hash(ra) == ph) return ra;
    if ((ra = p2_found(ph))) return ra;
    p2_want(ph), p2_walk(wall);   // no walk per push (TASK-082)
    return 0;
}
static void p2_pushes_tick(Cpu *c, double wall) {   // another game's push on a thing this game owns: applied here, then sent as moving
    static struct { uint64_t ph; float dv[3]; double at; } q[32];
    static int nq;
    plat_mutex_lock(&g_lock);
    for (int i = 0; i < g_np2_push && nq < 32; i++) q[nq].ph = g_p2_push[i].ph, memcpy(q[nq].dv, g_p2_push[i].dv, 12), q[nq].at = g_p2_push[i].at, nq++;
    g_np2_push = 0;
    plat_mutex_unlock(&g_lock);
    for (int i = 0; i < nq; i++) {
        if (!p2_is_mine(q[i].ph)) { q[i--] = q[--nq]; continue; }   // not this game's: its owner applies it
        uint64_t rec = 0, a = p2_actor_of(q[i].ph, wall, &rec), rb = a ? p2_rb(a) : 0;
        if (!rb) {
            if (rec) p2_request_actor(c, rec);   // folded back into scenery here: wake it, apply it when it is there (up to 1 s)
            if (wall - q[i].at > 1.0) {
                rt_log("coop: p2: push on placement %016llx dropped: no actor here", (unsigned long long)q[i].ph);
                q[i--] = q[--nq];
            }
            continue;
        }
        float cur[3] = {0, 0, 0}, v[3];
        rd(rb + 0xf8, cur, 12);
        for (int k = 0; k < 3; k++) v[k] = (isfinite(cur[k]) ? cur[k] : 0) + q[i].dv[k];
        static float lv[3];
        memcpy(lv, v, 12);
        rt_call(c, RB_SET_VELOCITY, 3, rb, (uint64_t)(uintptr_t)lv, (uint64_t)0);
        int k = 0;
        while (k < g_np2o && g_p2o[k].ph != q[i].ph) k++;
        if (k == g_np2o && g_np2o < P2_MAX) memset(&g_p2o[k], 0, sizeof g_p2o[k]), g_p2o[k].ph = q[i].ph, g_p2o[k].a = a, g_np2o++;
        rt_log("coop: p2: push from another player on placement %016llx applied here (%.2f %.2f %.2f m/s)", (unsigned long long)q[i].ph,
               q[i].dv[0], q[i].dv[1], q[i].dv[2]);
        q[i--] = q[--nq];
    }
}

// Test aid (2026-11-28): live spawns without a restart. The host checks /tmp/p2l/spawn.txt twice a second; "<actor> [metres]" in it
// spawns that actor that far in front of Link (default 12 m), then the file is removed. Research/test builds only.
static void p2_spawn_file_tick(Cpu *c, double wall) {
    static double next;
    static int on = -1;   // test builds only: TOTK_COOP_SPAWN_FILE=1
    if (on < 0) { const char *e = cfg_get("TOTK_COOP_SPAWN_FILE"); on = e && !strcmp(e, "1"); }
    if (!on || g_role != 1 || wall < next) return;
    next = wall + 0.5;
    FILE *f = fopen("/tmp/p2l/spawn.txt", "r");
    if (!f) return;
    char name[64] = "";
    float dist = 12;
    int n = fscanf(f, "%63s %f", name, &dist);
    fclose(f);
    remove("/tmp/p2l/spawn.txt");
    float me[3], yaw;
    if (n < 1 || !game_player_pose(me, &yaw)) return;
    float pos[3] = {me[0] + dist * sinf(yaw), me[1] + 1, me[2] + dist * cosf(yaw)};
    int r = spawn(c, name, pos);
    rt_log("coop: p2: spawn file: %s %.0f m in front of Link (%d)", name, dist, r);
}

// ---- TASK-164: the death hook (coop_item_died; the game's thread): a thing v2 owns or follows died here. Only a note.
static void p2_died(uint64_t actor, int reason) {
    if (!p2_enabled()) return;
    uint64_t ph = p2_key(actor);
    if (!ph) return;
    plat_mutex_lock(&g_lock);
    if ((p2_following(ph) || p2_is_mine(ph)) && g_np2_died < P2_DIED_Q)
        g_p2_died[g_np2_died].ph = ph, g_p2_died[g_np2_died].reason = reason, g_p2_died[g_np2_died++].id = my_id();
    plat_mutex_unlock(&g_lock);
}
// The create hook (coop_actor_created; a worker thread): a placed thing made here. A dead followed thing made again is its next life.
static void p2_created(uint64_t actor, uint64_t creator) {
    (void)creator;   // a respawn trigger may be its creator: the record's placement says which thing it is
    if (!g_np2_dead) return;   // the common case: nothing waiting
    uint64_t rec = *(volatile uint64_t *)(uintptr_t)(actor + 0x370);   // read by the create job itself just before (as kb_created)
    if (!plausible(rec)) return;
    uint64_t ph = *(volatile uint64_t *)(uintptr_t)(rec + 0x88);
    if (!ph || ph == ~0ull) return;
    plat_mutex_lock(&g_lock);
    int i = p2_dead_find(ph);
    if (i >= 0) g_p2_dead[i].made = 1;
    plat_mutex_unlock(&g_lock);
}
// Death reasons the game runs as its own life cycle on a thing (not a player's break, not a pick-up or an unequip or an Autobuild
// preview): a follower gives its twin the same death request (coop.c's DeathReason table, TASK-102).
static int p2_mirror_reason(int r) {
    return r == DR_AI || r == DR_DROWNED || r == DR_FALL_INTO_ABYSS || r == DR_BOILED || r == DR_PHYSICS_KINEMATIC_COLLISION ||
           r == DR_LIFE_CONDITION || r == DR_MELT || r == DR_CRUSHED;
}
// The follow of ph ends (a death): dropped, and its record gets back the pose it had before this follow wrote the owner's. Game thread.
static int p2_follow_end(uint64_t ph) {
    P2Follow f;
    int had = 0;
    plat_mutex_lock(&g_lock);
    for (int j = 0; j < g_np2f; j++)
        if (g_p2f[j].ph == ph) { f = g_p2f[j], g_p2f[j] = g_p2f[--g_np2f], had = 1; break; }
    plat_mutex_unlock(&g_lock);
    if (!had) return 0;
    uint64_t h2 = 0;
    uint32_t rf = 0;
    if (f.orig_saved && p2_is_rec(f.orig_rec, &h2) && h2 == ph && rd(f.orig_rec + 0x98, &rf, 4) && !(rf & 0xc0000)) {
        wr(f.orig_rec + 0x40, f.orig_p, 12), wr(f.orig_rec + 0x4c, f.orig_r, 36);
        rt_log("coop: p2: placement %016llx: its record's own pose put back (%.1f %.1f %.1f)", (unsigned long long)ph, f.orig_p[0], f.orig_p[1], f.orig_p[2]);
    }
    return 1;
}
static void p2_deaths_tick(Cpu *c, double wall) {
    P2Died died[P2_DIED_Q], ends[P2_DIED_Q];
    plat_mutex_lock(&g_lock);
    int nd = g_np2_died, ne = g_np2_ends;
    memcpy(died, g_p2_died, sizeof died[0] * (size_t)nd), memcpy(ends, g_p2_ends, sizeof ends[0] * (size_t)ne);
    g_np2_died = g_np2_ends = 0;
    for (int i = 0; i < g_np2_dead; i++) {   // done waiting: its owner ended it (or went quiet) and the game made it again here
        if (!g_p2_dead[i].ended && wall - g_p2_dead[i].last_rx > P2_LOST_S) g_p2_dead[i].ended = 1;
        if (g_p2_dead[i].ended && g_p2_dead[i].made) {
            rt_log("coop: p2: placement %016llx made again here after its death: followed again", (unsigned long long)g_p2_dead[i].ph);
            p2_dead_drop(i--);
        }
    }
    plat_mutex_unlock(&g_lock);
    for (int i = 0; i < nd; i++) {   // died here
        uint64_t ph = died[i].ph;
        int k = 0;
        while (k < g_np2o && g_p2o[k].ph != ph) k++;
        if (k < g_np2o || p2_is_mine(ph)) {   // ours: the others end their copy (and mirror the death)
            char line[96];
            int n = snprintf(line, sizeof line, "y e %llx %d %d\n", (unsigned long long)ph, died[i].reason, my_id());
            plat_mutex_lock(&g_lock);
            p2_out(line, n);
            plat_mutex_unlock(&g_lock);
            rt_log("coop: p2: own placement %016llx died here (reason %d) after %d samples: end to the others", (unsigned long long)ph,
                   died[i].reason, k < g_np2o ? g_p2o[k].sent : 0);
            if (k < g_np2o) g_p2o[k] = g_p2o[--g_np2o];
            p2_mine_drop(ph);
            plat_mutex_lock(&g_lock);
            p2_dead_add(ph, 1, wall);   // not claimed again while its death plays out; its next life (the create hook) is a new thing
            plat_mutex_unlock(&g_lock);
            continue;
        }
        if (p2_follow_end(ph)) {   // another player's: its twin here died first
            plat_mutex_lock(&g_lock);
            p2_dead_add(ph, 0, wall);
            plat_mutex_unlock(&g_lock);
            rt_log("coop: p2: follow placement %016llx ends: its actor here died (reason %d); its owner's lines wait for its next life here",
                   (unsigned long long)ph, died[i].reason);
        }
    }
    for (int i = 0; i < ne; i++) {   // the owner's thing died there
        uint64_t ph = ends[i].ph;
        int r = ends[i].reason, had = p2_follow_end(ph), waiting;
        plat_mutex_lock(&g_lock);
        int d = p2_dead_find(ph);
        if (d >= 0) g_p2_dead[d].ended = 1;
        waiting = d >= 0;
        plat_mutex_unlock(&g_lock);
        if (waiting) continue;   // ours died first: already waiting for its next life
        const char *what = "the follow ends";
        if (p2_mirror_reason(r)) {   // the game's own life cycle there: the same death here (Saito: both loops in step)
            uint64_t a = p2_actor_of(ph, wall, NULL), comps = 0, life = 0;
            uint32_t st = 0;
            if (a && rd(a + 0x24, &st, 4) && st == 4 && rd(a + 0x228, &comps, 8) && comps && rd(comps + LIFE_COMP_AT, &life, 8) && life) {
                plat_mutex_lock(&g_lock);
                p2_dead_add(ph, 1, wall);   // the late lines of the old life are dropped until it is made again here
                plat_mutex_unlock(&g_lock);
                uint64_t ok = rt_call(c, DEATH_REQUEST, 4, life, (uint64_t)r, (uint64_t)0, (uint64_t)0);
                what = ok & 1 ? "the same death here" : "the same death asked here, the game refused it";
            } else what = a ? "its twin here is not running: left to this game" : "no twin loaded here";
        } else if (death_is_break(r)) what = "a break: left to the breaks lines";
        rt_log("coop: p2: placement %016llx died in player %d's game (reason %d)%s: %s", (unsigned long long)ph, ends[i].id, r,
               had ? "" : " (not followed here)", what);
    }
}

static void p2_tick(Cpu *c) {
    if (!p2_enabled()) return;
    g_p2_frame++;   // the PreActor slot tables are read again on their first use this frame (p2_rec_live)
    static double last;
    double wall = p2_wall(), dt = last ? wall - last : 1.0 / 60;
    last = wall;
    if (dt > 0.1) dt = 0.1;
    sp_tick(c, wall);   // TASK-088: things made during play (before the walk that finds them)
    p2_deaths_tick(c, wall);   // TASK-164: deaths first: a dead thing is neither sent nor driven this frame
    p2_own_tick(wall);
    p2_pushes_tick(c, wall);
    // a thing this game owns (not held) that another game now sends: that game moves it now (Ultrahand/Recall there, or its push
    // came back as motion). Both sending at once (both started moving it): the lower player id keeps it.
    plat_mutex_lock(&g_lock);
    for (int i = 0; i < g_np2o; i++) {
        int s = p2_follow_sender(g_p2o[i].ph);
        if (g_p2o[i].held || s < 0) continue;
        // PROP-011 (Saito): the last player to take it with Ultrahand or Recall is in charge - a holding game beats one that only
        // moves it (the lower-id tie rule alone kept a moving thing with the host while a guest held it). Both holding: the lower id.
        if (s < my_id() || !g_p2o[i].sent || p2_follow_held(g_p2o[i].ph)) {
            rt_log("coop: p2: own placement %016llx ends: player %d moves it", (unsigned long long)g_p2o[i].ph, s);
            p2_mine_drop(g_p2o[i].ph);
            g_p2o[i--] = g_p2o[--g_np2o];
        } else
            for (int j = 0; j < g_np2f; j++)
                if (g_p2f[j].ph == g_p2o[i].ph) { g_p2f[j] = g_p2f[--g_np2f]; break; }   // ours: their copy follows us
    }
    for (int i = 0; i < g_np2f; i++)   // a copy here (another player owns it): not this game's any more
        if (p2_is_mine(g_p2f[i].ph) && !g_p2f[i].resting) {
            int own = 0;
            for (int k = 0; k < g_np2o; k++) if (g_p2o[k].ph == g_p2f[i].ph) own = 1;
            if (!own) p2_mine_drop(g_p2f[i].ph);
        }
    plat_mutex_unlock(&g_lock);
    p2_follow_tick(c, wall, dt);
    p2_spawn_file_tick(c, wall);
}
