// ---- TASK-175: shared triggers. Included by coop.c after coop_devices2.inc.
// Saito 2026-12-06: "one player will unlock a door or something else and the others don't see the door open until they relog"
// (the Water Temple). A door, gate or water level is driven by a map logic graph (Banc AiGroups, AINB) and opens only when THIS
// game's own trigger fires (its ball in its switch, its wheel powered...); the shared flag only says how it opens. So the trigger
// outputs themselves are shared ("This needs to work for all triggers"): kCoopTriggers (tools/coop/shared_triggers.py) lists
// every device / sensor output that leads to a shared flag, by group Banc hash, bound placement hash, node index and output name.
//
// The game's structures (TASK-175 notes; static reading of main 1.4.3, confirmed by read-only probes):
//   group: +8 the Banc AiGroup hash; +0x40 a sub-object with vptr main+0x3945990 (how a group is recognised);
//          [group+0x20] = sub (vptr main+0x36328e0): [sub+0x28] entries, [sub+0x30] bindings of 0x20 bytes
//          {device node, 0, placement hash, module path} (empty: node 0, hash -1).
//   node:  +8 its context (vptr main+0x3920e68: +0x10 resource -> +0x10 AINB file; +0x28 node count, +0x30 entries of 0x18
//          bytes, entry+0 = node), +0x1c its index. An output is a field holding a tagged pointer (low 2 bits flags) to a
//          4-byte slot the readers of that output read. Device nodes (vptr main+0x3945ee0) keep their pins in a tree at
//          [node+0x20] (left +0, right +8; +0x20 name, +0x28 field); the two sensor classes (main+0x36bf260 and
//          main+0x36bf7c0) have IsHit at +0x60 and IsNotHit at +0x68.
//   A group is made at main+0x4b90c / 0x4b968 (bl 0x504d4) and destroyed through 0x2aeac28 (its sub first): coop_hooks.c
//   host_trg_group_new / host_trg_group_del keep g_trg_groups (any thread, under g_trg_lock).
//
// Each game: a trigger output of its own that changes goes out ("T <group> <placement> <node> <pin> <0|1> <player>"; "1"
// again every TRG_RESEND_S while it stays on, for a player whose area loads later). Another player's "1" makes the output 1
// here too: the node is pointed at a slot of ours (its own value keeps going there, still sent when it changes) and the real
// slot is held at 1 (a sensor's IsNotHit at 0) until every player who said 1 says 0, then the node gets its slot back.
// TOTK_COOP_TRIGGERS=0: off.
#include "coop_shared_triggers.h"

#define TRG_GROUPS_MAX 8192
#define TRG_RESEND_S 5.0
#define TRG_TICK_S 0.1
#define TRG_VT_SUB (0x7000000000ull + 0x3945990)   // a group's sub-object at +0x40 (base class ctor 0x2aeab4c)
#define TRG_VT_GSUB (0x7000000000ull + 0x36328e0)  // [group+0x20]: the bindings' holder
#define TRG_VT_CTX (0x7000000000ull + 0x3920e68)   // a module instance (context)
#define TRG_VT_DEVICE (0x7000000000ull + 0x3945ee0)   // ActorLogic* nodes
#define TRG_VT_SENSOR1 (0x7000000000ull + 0x36bf260)  // HoldActorObserverBySensorHitInfo
#define TRG_VT_SENSOR2 (0x7000000000ull + 0x36bf7c0)  // HoldActorObserverWithInstanceNameBySensorHitInfo
#define TRG_PIN_ISHIT 0xbd693427u                     // murmur3("IsHit")

static PlatMutex g_trg_lock = PLAT_MUTEX_INIT;
static uint64_t g_trg_groups[TRG_GROUPS_MAX];   // live groups (g_trg_lock)
static int g_ntrg_groups, g_trg_full_told;
// per kCoopTriggers entry (the game thread, g_trg_lock while the tick runs)
typedef struct {
    uint64_t group, node;      // where it was found last (0: not live)
    uint64_t field, field2;    // the output's field (and a sensor's IsNotHit field)
    uint64_t orig, orig2;      // the fields' own values while held (0: not held)
    uint32_t *mine, *mine2;    // our slots while held
    uint8_t local, remote;     // this game's own value; the players (bit per id) who said 1
    double sent;
} TrgState;
static TrgState g_trg[COOP_TRIGGER_COUNT ? COOP_TRIGGER_COUNT : 1];
static uint32_t *g_trg_slots;   // guest-visible slots for held outputs (2 per trigger)
static struct { int idx, from, on; } g_trg_in[64];   // T lines in (g_lock)
static int g_ntrg_in;
static int g_trg_on = -1;

static int trg_on(void) {
    if (g_trg_on < 0) {
        const char *e = getenv("TOTK_COOP_TRIGGERS");
        g_trg_on = !(e && !strcmp(e, "0")) && COOP_TRIGGER_COUNT > 0;
        if (g_trg_on && !g_trg_slots) g_trg_slots = mem_kernel_alloc(8ull * COOP_TRIGGER_COUNT, 16);
        if (!g_trg_slots) g_trg_on = 0;
        rt_log("coop: shared triggers %s (%d in the table)", g_trg_on ? "on" : "off (TOTK_COOP_TRIGGERS=0)", COOP_TRIGGER_COUNT);
    }
    return g_trg_on;
}

// coop_hooks.c: a group made (the loader's thread) / about to be destroyed (its sub is deleted right after). Any thread.
void coop_trg_group(uint64_t g, int alive) {
    if (!g) return;
    plat_mutex_lock(&g_trg_lock);
    int k = 0;
    while (k < g_ntrg_groups && g_trg_groups[k] != g) k++;
    if (alive && k == g_ntrg_groups) {
        if (g_ntrg_groups < TRG_GROUPS_MAX) g_trg_groups[g_ntrg_groups++] = g;
        else if (!g_trg_full_told) g_trg_full_told = 1, rt_log("coop: triggers: more than %d logic groups, the rest not watched", TRG_GROUPS_MAX);
    } else if (!alive) {
        if (k < g_ntrg_groups) g_trg_groups[k] = g_trg_groups[--g_ntrg_groups];
        for (int i = 0; i < COOP_TRIGGER_COUNT; i++)   // its nodes go now: never touched again
            if (g_trg[i].group == g) g_trg[i].group = g_trg[i].node = g_trg[i].field = g_trg[i].field2 = 0, g_trg[i].orig = g_trg[i].orig2 = 0;
    }
    plat_mutex_unlock(&g_trg_lock);
}

static uint64_t trg_q(uint64_t a) { uint64_t v = 0; return rd(a, &v, 8) ? v : 0; }
static uint32_t trg_u(uint64_t a) { uint32_t v = 0; return rd(a, &v, 4) ? v : 0; }

static int trg_find_first(uint64_t group) {   // the first table entry of a group (sorted by group), -1 if none
    int lo = 0, hi = COOP_TRIGGER_COUNT;
    while (lo < hi) { int m = (lo + hi) / 2; if (kCoopTriggers[m].group < group) lo = m + 1; else hi = m; }
    return lo < COOP_TRIGGER_COUNT && kCoopTriggers[lo].group == group ? lo : -1;
}
static int trg_index(uint64_t group, uint64_t placement, int node, uint32_t pin) {
    for (int i = trg_find_first(group); i >= 0 && i < COOP_TRIGGER_COUNT && kCoopTriggers[i].group == group; i++)
        if (kCoopTriggers[i].placement == placement && kCoopTriggers[i].node == node && kCoopTriggers[i].pin == pin) return i;
    return -1;
}

// A device node's pin field by name hash: the tree at [node+0x20] (left +0, right +8; name +0x20, field +0x28).
static uint64_t trg_pin_field(uint64_t rec, uint32_t pin, int depth) {
    if (!rec || depth > 24) return 0;
    uint64_t f = trg_pin_field(trg_q(rec), pin, depth + 1);
    if (f) return f;
    char nm[48] = "";
    uint64_t s = trg_q(rec + 0x20);
    if (s && rd(s, nm, sizeof nm - 1) && game_flag_hash(nm) == pin) return rec + 0x28;
    return trg_pin_field(trg_q(rec + 8), pin, depth + 1);
}

// The node of entry i in group g: the device bound to the placement, or the node at that index in the same module.
static uint64_t trg_node(uint64_t g, int i, uint64_t *vt_out) {
    const CoopTrigger *t = &kCoopTriggers[i];
    uint64_t sub = trg_q(g + 0x20);
    if (trg_q(sub) != TRG_VT_GSUB) return 0;
    uint32_t n = trg_u(sub + 0x28);
    uint64_t tab = trg_q(sub + 0x30);
    if (n > 4096 || !tab) return 0;
    for (uint32_t k = 0; k < n; k++) {
        uint64_t e = tab + 0x20ull * k, bound = trg_q(e);
        if (!bound || trg_q(e + 0x10) != t->placement) continue;
        uint64_t ctx = trg_q(bound + 8), node = bound;
        if (trg_q(ctx) != TRG_VT_CTX) continue;
        if ((trg_u(bound + 0x1c) & 0xffff) != t->node) {   // a sensor beside its area device, in the same module
            uint32_t cnt = trg_u(ctx + 0x28);
            if (t->node >= cnt) continue;
            node = trg_q(trg_q(ctx + 0x30) + 0x18ull * t->node);
            if (!node || trg_q(node + 8) != ctx || (trg_u(node + 0x1c) & 0xffff) != t->node) continue;
        }
        uint64_t vt = trg_q(node);
        if (vt != TRG_VT_DEVICE && vt != TRG_VT_SENSOR1 && vt != TRG_VT_SENSOR2) continue;
        *vt_out = vt;
        return node;
    }
    return 0;
}

static void trg_send(int i, int on) {
    const CoopTrigger *t = &kCoopTriggers[i];
    char line[128];
    int n = snprintf(line, sizeof line, "T %llx %llx %u %x %d %d\n", (unsigned long long)t->group, (unsigned long long)t->placement,
                     (unsigned)t->node, t->pin, on ? 1 : 0, my_id());
    plat_mutex_lock(&g_lock);
    p2_out(line, n);
    plat_mutex_unlock(&g_lock);
}

static void trg_line(const char *line) {   // network threads
    unsigned long long g = 0, p = 0;
    unsigned node = 0, pin = 0;
    int on = 0, from = -1;
    if (!trg_on() || sscanf(line, "T %llx %llx %u %x %d %d", &g, &p, &node, &pin, &on, &from) < 6 || from == my_id() || from < 0 || from > 7) return;
    int i = trg_index(g, p, (int)node, pin);
    if (i < 0) return;   // not in this build's table
    plat_mutex_lock(&g_lock);
    if (g_ntrg_in < 64) g_trg_in[g_ntrg_in].idx = i, g_trg_in[g_ntrg_in].from = from, g_trg_in[g_ntrg_in++].on = on;
    plat_mutex_unlock(&g_lock);
}

static void trg_hold(int i, TrgState *s) {   // another player's 1: our slots in, the real ones held (g_trg_lock)
    if (s->orig || !s->field) return;
    uint64_t f = trg_q(s->field);
    if (!(f & ~3ull)) return;
    s->mine = &g_trg_slots[2 * i], s->mine2 = &g_trg_slots[2 * i + 1];
    *s->mine = *(volatile uint32_t *)(uintptr_t)(f & ~3ull);
    s->orig = f;
    *(volatile uint64_t *)(uintptr_t)s->field = (uint64_t)(uintptr_t)s->mine | (f & 3);
    rt_log("coop: triggers: %016llx/%016llx node %u: another player's on, applied here", (unsigned long long)kCoopTriggers[i].group,
           (unsigned long long)kCoopTriggers[i].placement, (unsigned)kCoopTriggers[i].node);
    if (s->field2) {
        uint64_t f2 = trg_q(s->field2);
        if (f2 & ~3ull) *s->mine2 = *(volatile uint32_t *)(uintptr_t)(f2 & ~3ull), s->orig2 = f2,
                        *(volatile uint64_t *)(uintptr_t)s->field2 = (uint64_t)(uintptr_t)s->mine2 | (f2 & 3);
    }
}
static void trg_release(TrgState *s) {   // nobody else says 1: the node's own slots back (g_trg_lock)
    if (s->orig && s->field && trg_q(s->field) == ((uint64_t)(uintptr_t)s->mine | (s->orig & 3)))
        *(volatile uint64_t *)(uintptr_t)s->field = s->orig;
    if (s->orig2 && s->field2 && trg_q(s->field2) == ((uint64_t)(uintptr_t)s->mine2 | (s->orig2 & 3)))
        *(volatile uint64_t *)(uintptr_t)s->field2 = s->orig2;
    s->orig = s->orig2 = 0;
}

static void triggers_tick(Cpu *c) {   // the game thread
    (void)c;
    if (!g_role || !trg_on()) return;
    static struct { int idx, from, on; } in[64];
    int nin;
    plat_mutex_lock(&g_lock);
    nin = g_ntrg_in, memcpy(in, g_trg_in, sizeof in[0] * (size_t)nin), g_ntrg_in = 0;
    plat_mutex_unlock(&g_lock);
    for (int k = 0; k < nin; k++) {
        TrgState *s = &g_trg[in[k].idx];
        uint8_t was = s->remote;
        if (in[k].on) s->remote |= (uint8_t)(1u << in[k].from); else s->remote &= (uint8_t)~(1u << in[k].from);
        if (!was != !s->remote)
            rt_log("coop: triggers: player %d's trigger %016llx/%016llx node %u %s", in[k].from, (unsigned long long)kCoopTriggers[in[k].idx].group,
                   (unsigned long long)kCoopTriggers[in[k].idx].placement, (unsigned)kCoopTriggers[in[k].idx].node, s->remote ? "on: held here" : "off");
    }
    plat_mutex_lock(&g_trg_lock);
    for (int i = 0; i < COOP_TRIGGER_COUNT; i++)   // held: the readers see 1 (a sensor's IsNotHit 0), every frame
        if (g_trg[i].orig && g_trg[i].node) {
            *(volatile uint32_t *)(uintptr_t)(g_trg[i].orig & ~3ull) = 1;
            if (g_trg[i].orig2) *(volatile uint32_t *)(uintptr_t)(g_trg[i].orig2 & ~3ull) = 0;
        }
    double wall = p2_wall();
    static double next;
    if (wall < next) { plat_mutex_unlock(&g_trg_lock); return; }
    next = wall + TRG_TICK_S;
    for (int gi = 0; gi < g_ntrg_groups; gi++) {
        uint64_t g = g_trg_groups[gi];
        if (trg_q(g + 0x40) != TRG_VT_SUB) continue;
        uint64_t gh = trg_q(g + 8);
        int first = trg_find_first(gh);
        for (int i = first; i >= 0 && i < COOP_TRIGGER_COUNT && kCoopTriggers[i].group == gh; i++) {
            TrgState *s = &g_trg[i];
            uint64_t vt = 0, node = trg_node(g, i, &vt);
            if (node != s->node || g != s->group) {   // found anew (or gone): what we held there is not ours any more
                if (s->node && s->group == g) trg_release(s);
                s->orig = s->orig2 = 0, s->node = node, s->group = node ? g : 0, s->field = s->field2 = 0;   // local kept: a 1 sent before is taken back if it is 0 now
                if (node && vt == TRG_VT_DEVICE) s->field = trg_pin_field(trg_q(node + 0x20), kCoopTriggers[i].pin, 0);
                else if (node && kCoopTriggers[i].pin == TRG_PIN_ISHIT) s->field = node + 0x60, s->field2 = node + 0x68;
                if (node && !s->field) node = 0, s->node = 0;
            }
            if (!node) continue;
            if (s->remote) {
                trg_hold(i, s);
                if (s->orig) {
                    *(volatile uint32_t *)(uintptr_t)(s->orig & ~3ull) = 1;
                    if (s->orig2) *(volatile uint32_t *)(uintptr_t)(s->orig2 & ~3ull) = 0;
                }
            } else if (s->orig) trg_release(s);
            uint64_t f = trg_q(s->field);
            uint32_t v = s->orig ? *s->mine : (f & ~3ull) ? trg_u(f & ~3ull) : 0;
            int on = (v & 0xff) != 0;
            if (on != s->local || (on && wall - s->sent >= TRG_RESEND_S)) {
                if (on != s->local)
                    rt_log("coop: triggers: trigger %016llx/%016llx node %u %s here", (unsigned long long)gh,
                           (unsigned long long)kCoopTriggers[i].placement, (unsigned)kCoopTriggers[i].node, on ? "on" : "off");
                s->local = (uint8_t)on, s->sent = wall;
                trg_send(i, on);
            }
        }
    }
    plat_mutex_unlock(&g_trg_lock);
}
