// Which player the host's enemies go for. Engine facts: docs/notes/engine-hooks.md of the project's docs, "Who enemies target" and
// "The ghost" (2026-11-22, confirmed with a blue Bokoblin). 1.4.3 only; the hooks are in coop_hooks.c.
//
// The game's AI only knows the host's Link, and many of its checks need the real Player actor. So an enemy that goes for
// another player keeps Link as its target, but is told he stands where that player is:
//   - its target records' positions are moved to that player after every refresh (the game refreshes them each tick);
//   - what its senses pick up as Link is a copy of Link's perceived thing at that player's place;
//   - the game finds a thing's place through its actor: for that copy it is told the player's (coop_target_actor_pos);
//   - that copy is also put before its senses when the host's Link is out of their reach, so it notices the other player.
// Nothing stands there in the host's game, so its blows cannot land on anyone here. Hits on the guest are the guest's game's
// own (DECISIONS.md 2026-11-22).
//
// An enemy goes for the nearest player. It changes only when another has been SWITCH_M nearer for SWITCH_S.
// TASK-119: every game runs this for the enemies it owns (TASK-047), not only a hosting game (on a server none did, so no
// enemy ever went for another player). "The host" below is this game. Slot 0 is this game's own Link; slot k > 0 is player k,
// except that player 0 (a hosting game, seen from a guest) takes this game's own number, which is free (slot_player).
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "coop_player.h"
#include "coop_target.h"
#include "host.h"
#include "platform/platform.h"

enum {
    COMPS_AT = 0x228, TARGETS_AT = 0x4b0,   // an actor's component table; its target component
    REC_AT = 0x28, REC_SIZE = 0xe8, NREC = 18,   // the target records in it; record 0 is the combat target
    REC_ID = 0x18, REC_STATE = 0xe2,        // the target's actor id; 2 = has a target
    ID_AT = 0x10, POS_AT = 0x2b4,           // actor: its id, its position
    // a perceived thing: one per actor, its own copy of where the actor is and how it can be sensed
    THING_SIZE = 0x268, THING_ID = 0x10, THING_FLAGS = 0x1c, THING_POS = 0x28, THING_VEL = 0x34, THING_LINK = 0x200, LINK_ID = 0x10, THING_REF_ID = 0x210,
    COMPS_SIZE = 0x600, THINGCOMP_ACTOR = 0x18, THINGCOMP_THING = 0x30,   // the component that keeps the thing
    MAX_SLOT = 64,
};
#define SWITCH_M 1.0f
#define SWITCH_S 2.0
static const int kPosAt[4] = {0x20, 0x2c, 0x38, 0x44};   // in a record: the target's place, and points on it

typedef struct { float raw[12], moved[12]; int on; } Moved;   // a record's positions as the game wrote them, and as moved
typedef struct {
    volatile uint64_t actor;     // 0 free. Written by the network thread, read by the hooks; slots never move
    uint64_t rec;
    volatile int player;         // 0 this game's Link, else a slot of g_where (slot_player: whose)
    int want;                    // a nearer player, since want_at
    double want_at;
    int seen;                    // in this pass
    Moved m[NREC];
} Slot;
static Slot g_slot[MAX_SLOT];
static volatile int g_nslot;     // slots ever used
typedef struct { volatile int on; float pos[3]; } Where;
static Where g_where[COOP_PLAYERS + 1];   // [slot], the test stand-in last
static volatile int g_me;                 // TASK-119: this game's player id (0 a hosting game)
static int slot_player(int k) { return k == g_me && g_me ? 0 : k; }   // slot k > 0 -> its player id
static int player_slot(int id) { return id == 0 ? g_me : id == g_me ? -1 : id; }   // -1: this game (slot 0 is its Link)
static volatile int g_any;       // some other player is there: else the hooks do nothing
static volatile uint32_t g_link_id;
static uint64_t g_link_thing;
static float g_link_pos[3];
static uint8_t g_thing[COOP_PLAYERS + 1][THING_SIZE] __attribute__((aligned(16)));
static volatile int g_thing_on[COOP_PLAYERS + 1];
static float g_test_at[3];
static volatile int g_test;
static volatile uint32_t g_n_moved, g_n_shown, g_n_added, g_n_pos;

static int rd(uint64_t a, void *out, size_t n) { return a && plat_mem_read(a, out, n); }
static int rd64(uint64_t a, uint64_t *v) { return rd(a, v, 8); }
static int plausible(uint64_t p) { return p >= 0x10000000ull && p < RT_ADDRESS_LIMIT && !(p & 7); }
static uint32_t ld32(uint64_t a) { return *(volatile uint32_t *)(uintptr_t)a; }

static uint64_t target_records(uint64_t actor) {
    uint64_t t = 0, r = 0;
    return rd64(actor + COMPS_AT, &t) && plausible(t) && rd64(t + TARGETS_AT, &r) && plausible(r) ? r + REC_AT : 0;
}

// ---- the host's game thread: where the others are

// Link's perceived thing: some component of his keeps it.
static uint64_t find_thing(uint64_t link, uint32_t id) {
    uint64_t t = 0, c[COMPS_SIZE / 8];
    if (!rd64(link + COMPS_AT, &t) || !plausible(t) || !rd(t, c, sizeof c)) return 0;
    for (int i = 0; i < COMPS_SIZE / 8; i++) {
        uint64_t a = 0, th = 0;
        uint32_t rid = 0;
        if (plausible(c[i]) && rd64(c[i] + THINGCOMP_ACTOR, &a) && a == link && rd64(c[i] + THINGCOMP_THING, &th) && plausible(th) &&
            rd(th + THING_REF_ID, &rid, 4) && rid == id)
            return th;
    }
    return 0;
}

void coop_target_tick(uint64_t link, int me) {
    CoopTag tags[COOP_PLAYERS];
    int n = coop_player_tags(tags, COOP_PLAYERS), seen[COOP_PLAYERS + 1] = {0};
    if (me != g_me) {   // a new id (a join): the slots meant other players
        coop_target_off();
        memset((void *)g_where, 0, sizeof g_where);
        g_me = me;
    }
    for (int i = 0; i < n; i++) {
        int k = player_slot(tags[i].id);
        if (k < 1 || k >= COOP_PLAYERS) continue;
        memcpy(g_where[k].pos, tags[i].feet, 12);
        seen[k] = 1;
    }
    if (g_test) memcpy(g_where[COOP_PLAYERS].pos, g_test_at, 12), seen[COOP_PLAYERS] = 1;
    uint32_t id = 0, rid = 0;
    uint8_t thing[THING_SIZE];
    int ok = link && rd(link + ID_AT, &id, 4) && rd(link + POS_AT, g_link_pos, 12), any = 0;
    if (ok && !(g_link_thing && rd(g_link_thing + THING_REF_ID, &rid, 4) && rid == id)) {
        static uint64_t next;   // Link's thing appears a little after he does: look once a second
        uint64_t now = plat_now_ms();
        if (now < next) ok = 0;
        else {
            next = now + 1000;
            g_link_thing = find_thing(link, id);
            if (g_link_thing) rt_log("coop: target: Link's thing at %#llx", (unsigned long long)g_link_thing);
        }
    }
    ok = ok && g_link_thing && rd(g_link_thing, thing, sizeof thing);
    g_link_id = id;
    for (int k = 1; k <= COOP_PLAYERS; k++) {
        g_where[k].on = ok && seen[k];
        if (g_where[k].on) {
            memcpy(thing + THING_POS, g_where[k].pos, 12);
            memset(thing + THING_VEL, 0, 12);
            memcpy(g_thing[k], thing, sizeof thing);
            any = 1;
        }
        g_thing_on[k] = g_where[k].on;
    }
    g_any = any;
}

void coop_target_test(const float at[3]) { memcpy(g_test_at, at, 12), g_test = 1; }

// ---- the network thread: who each enemy goes for

static float g_pass_link[3];
static double g_pass_t;

void coop_target_begin(const float link[3], double t) {
    memcpy(g_pass_link, link, 12), g_pass_t = t;
    for (int i = 0; i < g_nslot; i++) g_slot[i].seen = 0;
}

void coop_target_enemy(uint64_t actor, const char *name, const float pos[3]) {
    int i = 0, free_slot = -1;
    for (; i < g_nslot && g_slot[i].actor != actor; i++)
        if (!g_slot[i].actor && free_slot < 0) free_slot = i;
    uint64_t rec = target_records(actor);
    if (!rec) return;
    if (i == g_nslot) {
        if (free_slot >= 0) i = free_slot;
        else if (g_nslot < MAX_SLOT) i = g_nslot;
        else return;
        Slot *s = &g_slot[i];
        memset(s->m, 0, sizeof s->m);
        s->rec = rec, s->player = 0, s->want = 0;
        __atomic_store_n(&s->actor, actor, __ATOMIC_RELEASE);
        if (i == g_nslot) __atomic_store_n(&g_nslot, i + 1, __ATOMIC_RELEASE);
    }
    Slot *s = &g_slot[i];
    s->seen = 1, s->rec = rec;
    int cur = s->player, best = cur;
    float dist[COOP_PLAYERS + 1];
    for (int k = 0; k <= COOP_PLAYERS; k++) {
        const float *q = k ? g_where[k].pos : g_pass_link;
        float dx = q[0] - pos[0], dy = q[1] - pos[1], dz = q[2] - pos[2];
        dist[k] = k && !g_where[k].on ? 1e9f : sqrtf(dx * dx + dy * dy + dz * dz);
    }
    for (int k = 0; k <= COOP_PLAYERS; k++)
        if (dist[k] < dist[best]) best = k;
    int go = cur;
    if (dist[cur] >= 1e9f) go = best;   // the one it was after is gone
    else if (best != cur && dist[best] < dist[cur] - SWITCH_M) {
        if (s->want != best) s->want = best, s->want_at = g_pass_t;
        else if (g_pass_t - s->want_at >= SWITCH_S) go = best;
    } else
        s->want = cur;
    if (go != cur) {
        s->player = s->want = go;
        rt_log("coop: target: %s %#llx goes for player %d (%.1f m; the one before %.1f m)", name, (unsigned long long)actor,
               go ? slot_player(go) : g_me,
               dist[go], dist[cur] < 1e9f ? dist[cur] : -1.0f);
    }
}

void coop_target_end(void) {
    for (int i = 0; i < g_nslot; i++)
        if (g_slot[i].actor && !g_slot[i].seen) g_slot[i].player = 0, g_slot[i].actor = 0;
}

void coop_target_off(void) {
    for (int i = 0; i < g_nslot; i++) g_slot[i].player = 0, g_slot[i].actor = 0;
}

// ---- the hooks (any game thread)

static Slot *slot_of(uint64_t actor) {
    int n = __atomic_load_n(&g_nslot, __ATOMIC_ACQUIRE);
    for (int i = 0; i < n; i++)
        if (g_slot[i].actor == actor) return &g_slot[i];
    return NULL;
}

// Around the refresh of a target record: the positions the game left alone last time must not be moved twice.
static Moved *moved_of(uint64_t rec, Slot **slot) {
    int n = __atomic_load_n(&g_nslot, __ATOMIC_ACQUIRE);
    for (int i = 0; i < n; i++) {
        uint64_t d = rec - g_slot[i].rec;
        if (g_slot[i].actor && d < NREC * REC_SIZE) {
            *slot = &g_slot[i];
            return &g_slot[i].m[d / REC_SIZE];
        }
    }
    return NULL;
}
static void pos_copy(uint64_t rec, float *out, const float *in) {
    for (int k = 0; k < 4; k++) {
        void *p = (void *)(uintptr_t)(rec + (uint64_t)kPosAt[k]);
        if (out) memcpy(out + 3 * k, p, 12);
        else memcpy(p, in + 3 * k, 12);
    }
}

void coop_target_before_refresh(uint64_t rec) {
    Slot *s;
    Moved *m = g_nslot ? moved_of(rec, &s) : NULL;
    if (!m || !m->on) return;
    float now[12];
    pos_copy(rec, now, NULL);
    for (int k = 0; k < 4; k++)   // only what is still as we left it
        if (!memcmp(now + 3 * k, m->moved + 3 * k, 12)) memcpy(now + 3 * k, m->raw + 3 * k, 12);
    pos_copy(rec, NULL, now);
    m->on = 0;
}

void coop_target_after_refresh(uint64_t rec) {
    if (!g_any || ld32(rec + REC_ID) != g_link_id) return;
    Slot *s;
    Moved *m = moved_of(rec, &s);
    int p = m ? s->player : 0;
    if (!p || !g_where[p].on) return;
    pos_copy(rec, m->raw, NULL);
    for (int i = 0; i < 12; i++) m->moved[i] = m->raw[i] + g_where[p].pos[i % 3] - m->raw[i % 3];   // raw[0..2]: Link's place now
    pos_copy(rec, NULL, m->moved);
    m->on = 1;
    __atomic_add_fetch(&g_n_moved, 1, __ATOMIC_RELAXED);
}

// What a sensor of `perceiver` picked up: Link's thing, for an enemy after another player, is the copy at that player's place.
uint64_t coop_target_perceived(uint64_t perceiver, uint64_t thing) {
    if (!g_any || ld32(thing + THING_REF_ID) != g_link_id) return thing;
    Slot *s = slot_of(perceiver);
    int p = s ? s->player : 0;
    if (!p || !g_thing_on[p]) return thing;
    __atomic_add_fetch(&g_n_shown, 1, __ATOMIC_RELAXED);
    return (uint64_t)(uintptr_t)g_thing[p];
}

// Where an actor is, from a link to it: for the link in one of our copies, or in a target record of an enemy after another
// player, that player's place.
int coop_target_actor_pos(uint64_t link, uint64_t out) {
    if (!g_any || ld32(link + LINK_ID) != g_link_id) return 0;
    int p = 0;
    for (int k = 1; k <= COOP_PLAYERS && !p; k++)
        if (link == (uint64_t)(uintptr_t)g_thing[k] + THING_LINK) p = k;
    int n = p ? 0 : __atomic_load_n(&g_nslot, __ATOMIC_ACQUIRE);
    for (int i = 0; i < n && !p; i++)
        if (g_slot[i].actor && link - g_slot[i].rec < NREC * REC_SIZE) {
            if (out - g_slot[i].rec < NREC * REC_SIZE) return 0;   // the refresh: coop_target_after_refresh moves those
            p = g_slot[i].player;
        }
    if (!p || !g_where[p].on) return 0;
    memcpy((void *)(uintptr_t)out, g_where[p].pos, 12);
    __atomic_add_fetch(&g_n_pos, 1, __ATOMIC_RELAXED);
    return 1;
}

// The point on a thing an enemy looks at (its sight line and range): on our copies, as far from the player as it is from Link.
void coop_target_look(uint64_t thing, uint64_t out) {
    for (int k = 1; g_any && k <= COOP_PLAYERS; k++)
        if (thing == (uint64_t)(uintptr_t)g_thing[k] && g_where[k].on) {
            float *p = (float *)(uintptr_t)out;
            for (int i = 0; i < 3; i++) p[i] += g_where[k].pos[i] - g_link_pos[i];   // NaN (none) stays NaN
            return;
        }
}

// At the end of a sensor pass (the perception update f_700045b930, x19 its settings, x20 the list): the player this enemy is
// after, if its sensors did not reach Link. The game's own steps for one thing: f_7000488258 (its place as this enemy
// perceives it), the range, f_7000484b14 (adds it unless it is there).
enum { SENSE_SKIP1 = 0x1, SENSE_RANGE2 = 0x8, SENSE_POS = 0x14, SENSE_NSENSORS = 0x40, SENSE_ACTOR = 0xb0 };
void coop_target_sensed(Cpu *c) {
    uint64_t cfg = c->x[19], list = c->x[20];
    if (!g_any || !ld32(cfg + SENSE_NSENSORS)) return;
    Slot *s = slot_of(*(uint64_t *)(uintptr_t)(cfg + SENSE_ACTOR));
    int p = s ? s->player : 0;
    if (!p || !g_thing_on[p]) return;
    uint64_t thing = (uint64_t)(uintptr_t)g_thing[p];
    const float *me = (const float *)(uintptr_t)(cfg + SENSE_POS), *q = (const float *)(uintptr_t)(thing + THING_POS);
    float dx = me[0] - q[0], dy = me[1] - q[1], dz = me[2] - q[2];
    if (dx * dx + dy * dy + dz * dz > *(const float *)(uintptr_t)(cfg + SENSE_RANGE2)) return;
    if (*(const uint8_t *)(uintptr_t)(cfg + SENSE_SKIP1) && (ld32(thing + THING_FLAGS) & 1)) return;
    static __thread struct { uint64_t cfg; float mtx[12], vel[4]; struct { uint32_t a; uint8_t b, pad[3]; } kind; } w;
    w.cfg = cfg, w.kind.a = 0, w.kind.b = 0;
    uint64_t mtx = (uint64_t)(uintptr_t)w.mtx, vel = (uint64_t)(uintptr_t)w.vel, kind = (uint64_t)(uintptr_t)&w.kind;
    if (!(rt_call(c, 0x7000488258ull, 5, (uint64_t)(uintptr_t)&w.cfg, mtx, vel, kind, thing) & 1)) return;
    dx = me[0] - w.mtx[3], dy = me[1] - w.mtx[7], dz = me[2] - w.mtx[11];
    float d2 = dx * dx + dy * dy + dz * dz;
    if (d2 > *(const float *)(uintptr_t)(cfg + SENSE_RANGE2)) return;
    uint32_t bits;
    memcpy(&bits, &d2, 4);
    c->v[0] = bits;
    if (rt_call(c, 0x7000484b14ull, 6, list, cfg, thing, mtx, vel, kind) & 1) __atomic_add_fetch(&g_n_added, 1, __ATOMIC_RELAXED);
}

void coop_target_stats(uint64_t actor, char *out, int cap) {
    uint64_t rec = target_records(actor);
    uint32_t id = 0;
    uint8_t st = 0;
    float p[3] = {0};
    if (rec) rd(rec + REC_ID, &id, 4), rd(rec + REC_STATE, &st, 1), rd(rec + 0x20, p, 12);
    Slot *s = slot_of(actor);
    snprintf(out, (size_t)cap, "target %s at %.1f %.1f %.1f, player %d (moved %u, shown %u, added %u, asked %u)",
             st != 2 ? "none" : id == g_link_id ? "Link" : "other", p[0], p[1], p[2], s ? s->player : -1, g_n_moved, g_n_shown, g_n_added, g_n_pos);
}
