// ---- PROP-011 prototype: Ultrahand / Autobuild glue the same in every game (Saito + Saito's Claude, 2026-11-29). Included by coop.c
// after coop_spawn.inc. Fable static read: coop/re/fable-glue/FINDINGS.md.
//
// A glue bond is a physics joint between two parts' rigid bodies (no list in the build; the build is the set of parts joined). The
// game makes it with 0x1916830(world, desc); the joint keeps body A at [joint+0x100], body B at [joint+0x108], and holds B where it
// was relative to A when it was made: T = inv(W_A) * W_B (the bodies' world 3x4 at rb+0x98). Ultrahand's finalise (0x1d67060, call at
// main+0x1d677a4) and Autobuild's receiver update (0x46fe60, call at main+0x4702c8) are the player's glue; both are hooked
// (coop_hooks.c host_glue_made). The game that glued sends "g + <keyA> <bodyA> <keyB> <bodyB> <T: 12 floats> <author>"; every other
// game puts its copy of B at W_A' * T (its own A) and glues them with the game's own bond call 0x1c05a98(receiverA, bodyA, rbB,
// &identity, &T) - the frames as Ultrahand passes them (frameA identity, frameB = B in A). The s2a attempt (coop.c glue_sets) passed
// them inverted (rotation transposed, offset mirrored): its builds flew apart.
// Skipped when the two copies are already one build here (that game made the same bond itself). A message whose parts are not here yet
// waits up to GLUE_WAIT_S (the TASK-088 fallback may still be making them). Ungluing: not yet (a later step).
// TOTK_COOP_GLUE=0: off.
#define GLUE_BOND 0x7001c05a98ull
#define GLUE_BODY_OF 0x7000456d70ull   // (phys, body index) -> rigid body
#define GLUE_WAIT_S 30.0   // TASK-174: was 5 (a bond for parts still loading here was dropped for good: a split build, devices that didn't answer)
#define GLUE_KEY_WAIT_S 3.0   // a bond made here whose part has no key yet: kept this long (Autobuild's zonaite parts)
#define GUEST_JOINT_REMOVE_C 0x7001cf54d4ull   // (actor+0x378, joint, destroy, soft): the game's own removal of one joint
typedef struct { uint64_t ka, kb; int ia, ib, author, wait_logged; float t[12]; double at; char op; } GlueMsg;   // wait_logged: an unglue waiting for a held build was logged
static struct { uint64_t rba, rbb, joint; float t[12]; } g_glue_made[32];   // the hook's notes (g_lock)
static struct { uint64_t rba, rbb, joint; } g_glue_gone[32];   // joints removed by the player here (g_lock)
static int g_nglue_gone;
// Every glue joint between shared parts here (ours and the others' made here), so another game's unglue removes this game's own one.
#define GLUE_JOINTS 128
static struct { uint64_t ka, kb, joint; } g_glue_j[GLUE_JOINTS];   // the game thread
static int g_nglue_j;
static __thread int t_glue_applying;   // the mod itself is making or removing a bond (not the player's: never sent)
static __thread uint64_t t_glue_applied;   // the joint the mod's bond call made
static int g_nglue_made;
static GlueMsg g_glue_in[32];   // "g +" lines in (g_lock)
static int g_nglue_in;

static int glue_on(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = cfg_get("TOTK_COOP_GLUE");
        on = !(e && *e == '0');
        rt_log("coop: glue: shared glue %s (TOTK_COOP_GLUE=0: off)", on ? "on" : "off");
    }
    return on;
}
static void m34_inv_mul(const float a[12], const float b[12], float out[12]) {   // inv(a) * b, both rigid 3x4 row-major [R|t]
    for (int r = 0; r < 3; r++) {
        for (int c = 0; c < 3; c++) out[r * 4 + c] = a[0 * 4 + r] * b[0 * 4 + c] + a[1 * 4 + r] * b[1 * 4 + c] + a[2 * 4 + r] * b[2 * 4 + c];
        float d0 = b[3] - a[3], d1 = b[7] - a[7], d2 = b[11] - a[11];
        out[r * 4 + 3] = a[0 * 4 + r] * d0 + a[1 * 4 + r] * d1 + a[2 * 4 + r] * d2;
    }
}
static void m34_mul(const float a[12], const float b[12], float out[12]) {   // a * b
    for (int r = 0; r < 3; r++) {
        for (int c = 0; c < 3; c++) out[r * 4 + c] = a[r * 4 + 0] * b[0 * 4 + c] + a[r * 4 + 1] * b[1 * 4 + c] + a[r * 4 + 2] * b[2 * 4 + c];
        out[r * 4 + 3] = a[r * 4 + 0] * b[3] + a[r * 4 + 1] * b[7] + a[r * 4 + 2] * b[11] + a[r * 4 + 3];
    }
}
static uint64_t glue_body_actor_ptr(uint64_t rb) {   // [[rb+0x110]+0x18] (Fable; checked against the actor's own body below)
    uint64_t u = 0, a = 0;
    return rb && rd(rb + 0x110, &u, 8) && plausible(u) && rd(u + 0x18, &a, 8) && plausible(a) ? a : 0;
}
typedef struct { uint64_t rb, a; } BodyFind;
static int body_find_cb(uint64_t a, const char *name, void *ctx) {
    (void)name;
    BodyFind *f = ctx;
    if (p2_rb(a) == f->rb) { f->a = a; return 1; }
    return 0;
}
static uint64_t glue_body_actor(uint64_t rb) {   // the actor whose main rigid body is rb (by data: the actor's own body pointer)
    uint64_t a = glue_body_actor_ptr(rb);
    if (a && p2_rb(a) == rb) return a;
    BodyFind f = {rb, 0};
    each_actor(body_find_cb, &f);
    return f.a;
}
static int glue_body_index(uint64_t rb) {   // rb+0x1e8 bits 1/2/3 -> 0/1/2 (Fable: the CmbAct record's body index)
    uint32_t f = 0;
    if (!rd(rb + 0x1e8, &f, 4)) return 0;
    return f & 2 ? 0 : f & 4 ? 1 : f & 8 ? 2 : 0;
}

// coop_hooks.c host_glue_frames, then host_glue_made, on the same thread a few instructions apart (Ultrahand's finalise 0x1d67060).
// g1: reading the bodies off the joint (+0x100/+0x108) gave no rigid bodies (garbage names, a "key" of instruction words): the bodies
// and B in A are taken from the finalise's own call 0x299daec(rel, rbA, rbB, identity, B-in-A) instead.
static __thread struct { uint64_t rba, rbb; float t[12]; int have; } t_glue;
void coop_glue_frames(uint64_t rba, uint64_t rbb, uint64_t frame_a, uint64_t frame_b) {
    t_glue.have = 0;
    static int said;
    if (g_role && said++ < 20) rt_log("coop: glue: finalise: rbA %#llx rbB %#llx frames %#llx %#llx", (unsigned long long)rba, (unsigned long long)rbb,
                                      (unsigned long long)frame_a, (unsigned long long)frame_b);
    // frame_b points into the game's stack (sp+0x50): above plausible()'s heap range (g2: every glue was thrown away there)
    if (!g_role || !plausible(rba) || !plausible(rbb) || !frame_a || !frame_b) return;
    t_glue.rba = rba, t_glue.rbb = rbb;
    float fa[12], fb[12];
    memcpy(fa, (const void *)(uintptr_t)frame_a, 48), memcpy(fb, (const void *)(uintptr_t)frame_b, 48);
    m34_inv_mul(fa, fb, t_glue.t);   // B in A, whatever common space the two frames use
    t_glue.have = 1;
}
void coop_glue_made(uint64_t joint) {
    if (t_glue_applying) { t_glue_applied = joint; return; }   // our own bond call (0x1c05ce4): its joint, for the table
    int have = t_glue.have;
    t_glue.have = 0;
    static int said;
    if (g_role && said++ < 20) rt_log("coop: glue: joint %#llx made (finalise noted: %d)", (unsigned long long)joint, have);
    if (!g_role || !joint || !have || !glue_on()) return;
    plat_mutex_lock(&g_lock);
    if (g_nglue_made < 32)
        g_glue_made[g_nglue_made].rba = t_glue.rba, g_glue_made[g_nglue_made].rbb = t_glue.rbb, g_glue_made[g_nglue_made].joint = joint,
        memcpy(g_glue_made[g_nglue_made].t, t_glue.t, 48), g_nglue_made++;
    plat_mutex_unlock(&g_lock);
}

// A joint about to be removed (the 6 callers of 0x1cf54d4: shake-off, damage, a part going away, remove-all). Only glue joints
// ([joint+0xec], what the finalise and the bond call set) that are destroyed, and not ones the mod removes itself.
void coop_glue_unbond(uint64_t joint, int destroy) {
    if (!g_role || !destroy || t_glue_applying || !plausible(joint) || !glue_on()) return;
    if (!*(volatile uint8_t *)(uintptr_t)(joint + 0xec)) return;
    uint64_t rba = *(volatile uint64_t *)(uintptr_t)(joint + 0x100), rbb = *(volatile uint64_t *)(uintptr_t)(joint + 0x108);
    plat_mutex_lock(&g_lock);
    if (g_nglue_gone < 32) g_glue_gone[g_nglue_gone].rba = rba, g_glue_gone[g_nglue_gone].rbb = rbb, g_glue_gone[g_nglue_gone].joint = joint, g_nglue_gone++;
    plat_mutex_unlock(&g_lock);
}
// The known glue joints for the destroy hook (any thread): a copy of the table's joint pointers under g_lock; g_glue_nknown is read
// without the lock first (0 = nothing glued: the 114 callers of 0xa14340 pay one load).
static uint64_t g_glue_known[GLUE_JOINTS];
static volatile int g_glue_nknown;
static void glue_known_sync(void) {   // the game thread, after the table changed
    plat_mutex_lock(&g_lock);
    for (int i = 0; i < g_nglue_j; i++) g_glue_known[i] = g_glue_j[i].joint;
    g_glue_nknown = g_nglue_j;
    plat_mutex_unlock(&g_lock);
}
void coop_glue_destroyed(uint64_t obj) {
    if (!g_glue_nknown || t_glue_applying || !obj) return;
    plat_mutex_lock(&g_lock);
    int known = 0;
    for (int i = 0; i < g_glue_nknown; i++) if (g_glue_known[i] == obj) known = 1;
    if (known && g_nglue_gone < 32) {
        uint64_t rba = *(volatile uint64_t *)(uintptr_t)(obj + 0x100), rbb = *(volatile uint64_t *)(uintptr_t)(obj + 0x108);
        g_glue_gone[g_nglue_gone].rba = rba, g_glue_gone[g_nglue_gone].rbb = rbb, g_glue_gone[g_nglue_gone].joint = obj, g_nglue_gone++;
    }
    plat_mutex_unlock(&g_lock);
}
static void glue_j_put(uint64_t ka, uint64_t kb, uint64_t joint) {
    if (!joint) return;
    for (int i = 0; i < g_nglue_j; i++) if (g_glue_j[i].joint == joint) { g_glue_j[i].ka = ka, g_glue_j[i].kb = kb; return; }
    if (g_nglue_j == GLUE_JOINTS) memmove(g_glue_j, g_glue_j + 1, sizeof g_glue_j[0] * (GLUE_JOINTS - 1)), g_nglue_j--;
    g_glue_j[g_nglue_j].ka = ka, g_glue_j[g_nglue_j].kb = kb, g_glue_j[g_nglue_j].joint = joint, g_nglue_j++;
    glue_known_sync();
}
static void glue_j_forget(uint64_t joint) {
    for (int i = 0; i < g_nglue_j; i++) if (g_glue_j[i].joint == joint) g_glue_j[i--] = g_glue_j[--g_nglue_j];
    glue_known_sync();
}

// "g + <keyA> <bodyA> <keyB> <bodyB> <12 floats> <author>" / "g - <keyA> <keyB> <author>" (network threads).
static void glue_line(const char *line) {
    if (!glue_on()) return;
    GlueMsg m;
    memset(&m, 0, sizeof m);
    unsigned long long ka = 0, kb = 0;
    float *t = m.t;
    if (line[2] == '-') {
        if (sscanf(line, "g - %llx %llx %d", &ka, &kb, &m.author) != 3 || m.author == my_id()) return;
        m.ka = ka, m.kb = kb, m.at = p2_wall(), m.op = '-';
        plat_mutex_lock(&g_lock);
        if (g_nglue_in < 32) g_glue_in[g_nglue_in++] = m;
        plat_mutex_unlock(&g_lock);
        return;
    }
    m.op = '+';
    if (sscanf(line, "g + %llx %d %llx %d %f %f %f %f %f %f %f %f %f %f %f %f %d", &ka, &m.ia, &kb, &m.ib, &t[0], &t[1], &t[2], &t[3], &t[4], &t[5],
               &t[6], &t[7], &t[8], &t[9], &t[10], &t[11], &m.author) != 17 || m.author == my_id())
        return;
    m.ka = ka, m.kb = kb, m.at = p2_wall();
    plat_mutex_lock(&g_lock);
    if (g_nglue_in < 32) g_glue_in[g_nglue_in++] = m;
    plat_mutex_unlock(&g_lock);
}

// One owner per build (g4, Saito: "the last person who glued or touched it in charge"): the two glued parts had two owners (A this
// game's, B still the host's: the tie rule "the lower id keeps it" never handed B over), each game drove its part to its own pose
// against the joint, snapped 2-5 m a frame and tore the build. The game that glued takes both (owns them, follows nobody's lines for
// them); every other game gives both up when the bond arrives and follows. A later grab moves the whole build to the grabber
// (p2_held_cb: a held build's parts are held).
static void glue_take(uint64_t key, uint64_t a) {   // the game thread
    int i = 0;
    while (i < g_np2o && g_p2o[i].ph != key) i++;
    if (i == g_np2o && g_np2o < P2_MAX) memset(&g_p2o[i], 0, sizeof g_p2o[i]), g_p2o[i].ph = key, g_p2o[i].a = a, g_np2o++;
    p2_mine_add(key);
    plat_mutex_lock(&g_lock);
    for (int j = 0; j < g_np2f; j++) if (g_p2f[j].ph == key) { g_p2f[j--] = g_p2f[--g_np2f]; }
    plat_mutex_unlock(&g_lock);
}
static void glue_give(uint64_t key) {   // the game thread
    for (int i = 0; i < g_np2o; i++) if (g_p2o[i].ph == key) g_p2o[i--] = g_p2o[--g_np2o];
    p2_mine_drop(key);
}

// Every part of a's build (the glued set, actor_build) by key: the last player to glue owns the whole build, not only the two parts
// the new bond joins (Saito's play test 2026-11-30: the rest of a group kept its old owner once the hold ended, so one build had two
// owners). take = 1: this game's (the gluer); 0: given up (another game glued: follow its lines for all of them).
typedef struct { uint64_t build, build2, a, b; int take, n; } GlueBuildWalk;
static int glue_build_cb(uint64_t x, const char *name, void *ctx) {
    GlueBuildWalk *w = ctx;
    (void)name;
    uint64_t bx = actor_build(x);
    if (!(x == w->a || x == w->b || (bx && (bx == w->build || bx == w->build2)))) return 0;
    uint64_t k = p2_key(x);
    if (!k) return 0;
    if (w->take) glue_take(k, x);
    else glue_give(k);
    w->n++;
    return 0;
}
// Both parts' builds: in a game that applied another's bond, a part may not have joined the other's build (m5: the fan stayed build 0
// beside the trunk's build), so either build, and both parts themselves, count.
static int glue_build_owner(uint64_t a, uint64_t b, int take) {   // the game thread; returns how many parts
    GlueBuildWalk w = {actor_build(a), actor_build(b), a, b, take, 0};
    each_actor(glue_build_cb, &w);
    return w.n;
}

static uint64_t glue_actor(uint64_t key, double wall) {   // this game's actor for a key (placed or made during play)
    uint64_t a = sp_known(key) ? sp_actor(key) : p2_actor_of(key, wall, NULL);
    uint32_t st = 0;
    return a && rd(a + 0x24, &st, 4) && st == 4 ? a : 0;
}

// The game thread (from coop_tick, after p2_tick).
static void glue_tick(Cpu *c) {
    if (!g_role || !glue_on()) return;
    double wall = p2_wall();
    // made: this tick's bonds plus the ones still waiting for a key (2026-11-30, Autobuild: a zonaite part Build made real is
    // registered by the next actor walk, its joint is made in the same or the next frame: the bond waits, it isn't dropped).
    static struct { uint64_t rba, rbb, joint; float t[12]; double since; } made[64];
    static int nmade;
    plat_mutex_lock(&g_lock);
    for (int i = 0; i < g_nglue_made && nmade < 64; i++)
        made[nmade].rba = g_glue_made[i].rba, made[nmade].rbb = g_glue_made[i].rbb, made[nmade].joint = g_glue_made[i].joint,
        memcpy(made[nmade].t, g_glue_made[i].t, 48), made[nmade++].since = wall;
    g_nglue_made = 0;
    plat_mutex_unlock(&g_lock);
    for (int i = 0; i < nmade; i++) {   // ours: to the others, by key
        uint64_t a = glue_body_actor(made[i].rba), b = glue_body_actor(made[i].rbb), ka = a ? p2_key(a) : 0, kb = b ? p2_key(b) : 0;
        char na[48] = "", nb[48] = "";
        actor_name(a, na), actor_name(b, nb);
        if (a && !ka) sp_seen(a, na), ka = p2_key(a);   // made during play and not registered yet: now ("w +" goes out ahead of "g +")
        if (b && !kb) sp_seen(b, nb), kb = p2_key(b);
        if (!ka || !kb) {
            if (a && b && wall - made[i].since < GLUE_KEY_WAIT_S) continue;   // kept: tried again next tick
            rt_log("coop: glue: %s + %s glued here, not shared: %s has no key", na, nb, ka ? nb : na);
            made[i--] = made[--nmade];
            continue;
        }
        if (solo_korok_name(na) || solo_korok_name(nb) || solo_actor_why(a, "(glued here)") || solo_actor_why(b, "(glued here)")) {   // TASK-169
            rt_log("coop: glue: %s + %s glued here, not shared: local here (a carry Korok or a single-player area)", na, nb);
            solo_key_mark(ka), solo_key_mark(kb);
            made[i--] = made[--nmade];
            continue;
        }
        if (wall - made[i].since > 0.05) rt_log("coop: glue: %s + %s: key there after %.2f s", na, nb, wall - made[i].since);
        const float *t = made[i].t;
        char line[400];
        int n = snprintf(line, sizeof line, "g + %llx %d %llx %d %.5f %.5f %.5f %.5f %.5f %.5f %.5f %.5f %.5f %.5f %.5f %.5f %d\n",
                         (unsigned long long)ka, glue_body_index(made[i].rba), (unsigned long long)kb, glue_body_index(made[i].rbb), t[0], t[1], t[2],
                         t[3], t[4], t[5], t[6], t[7], t[8], t[9], t[10], t[11], my_id());
        plat_mutex_lock(&g_lock);
        p2_out(line, n);
        plat_mutex_unlock(&g_lock);
        glue_take(ka, a), glue_take(kb, b);
        int parts = glue_build_owner(a, b, 1);   // the whole build is this game's (the last to glue owns it)
        glue_j_put(ka, kb, made[i].joint);
        rt_log("coop: glue: %s (%016llx) + %s (%016llx) glued here: to the others, the build (%d parts) ours now (B in A %.3f %.3f %.3f)", na,
               (unsigned long long)ka, nb, (unsigned long long)kb, parts, t[3], t[7], t[11]);
        made[i--] = made[--nmade];
    }
    static struct { uint64_t rba, rbb, joint; } gone[32];
    int ngone;
    plat_mutex_lock(&g_lock);
    ngone = g_nglue_gone, memcpy(gone, g_glue_gone, sizeof gone[0] * (size_t)ngone), g_nglue_gone = 0;
    plat_mutex_unlock(&g_lock);
    for (int i = 0; i < ngone; i++) {   // the player unglued here (or a glued part went): the others remove theirs
        static uint64_t recent[16];   // one joint is reported by both hooks (0x1cf54d4 and 0xa14340): sent once
        static int rn;
        int dup = 0;
        for (int k = 0; k < 16; k++) if (recent[k] == gone[i].joint) dup = 1;
        if (dup) continue;
        recent[rn] = gone[i].joint, rn = (rn + 1) % 16;
        uint64_t ka = 0, kb = 0;
        for (int k = 0; k < g_nglue_j; k++) if (g_glue_j[k].joint == gone[i].joint) ka = g_glue_j[k].ka, kb = g_glue_j[k].kb;
        if (!ka) {   // a joint not in the table (glued before this session, or by the game itself): by its bodies
            uint64_t a = glue_body_actor(gone[i].rba), b = glue_body_actor(gone[i].rbb);
            ka = a ? p2_key(a) : 0, kb = b ? p2_key(b) : 0;
        }
        glue_j_forget(gone[i].joint);
        if (!ka || !kb) continue;
        char line[96];
        int n = snprintf(line, sizeof line, "g - %llx %llx %d\n", (unsigned long long)ka, (unsigned long long)kb, my_id());
        plat_mutex_lock(&g_lock);
        p2_out(line, n);
        plat_mutex_unlock(&g_lock);
        rt_log("coop: glue: bond %016llx + %016llx removed here: to the others", (unsigned long long)ka, (unsigned long long)kb);
    }
    static GlueMsg q[64];
    static int nq;
    plat_mutex_lock(&g_lock);
    for (int i = 0; i < g_nglue_in && nq < 64; i++) q[nq++] = g_glue_in[i];
    g_nglue_in = 0;
    plat_mutex_unlock(&g_lock);
    for (int i = 0; i < nq; i++) {   // the others': the same bond here
        GlueMsg *m = &q[i], cur;   // cur: the message once it is taken off the queue (its slot then holds the last one)
        if (m->op == '-') {   // another player unglued: remove this game's joint between the same two parts
            // Not while this game's player holds the build (Ultrahand/Recall): Ultrahand keeps its own pointers to the held build's
            // joints and is only told of a removal on the game's own paths (shake-off, damage), so removing one under it with
            // 0x1cf54d4 left Ultrahand on a freed joint (guest crash 2026-11-30: rt_dispatch into main+0x97df14 after the host's
            // bomb unglued a build the guest held). The holder's game decides while it holds; the unglue waits and is applied
            // once the build is let go, so both games end with the same bonds.
            int held = 0;
            plat_mutex_lock(&g_lock);
            for (int k = 0; k < g_np2_held && !held; k++) held = g_p2_held[k] == m->ka || g_p2_held[k] == m->kb;
            plat_mutex_unlock(&g_lock);
            if (held) {
                if (!m->wait_logged)
                    rt_log("coop: glue: player %d unglued %016llx + %016llx: held here, waits until it is let go", m->author,
                           (unsigned long long)m->ka, (unsigned long long)m->kb), m->wait_logged = 1;
                continue;
            }
            cur = *m, m = &cur; q[i--] = q[--nq];
            uint64_t a = glue_actor(m->ka, wall), b = glue_actor(m->kb, wall), ra = a ? p2_rb(a) : 0, rbb2 = b ? p2_rb(b) : 0;
            int done = 0;
            for (int k = 0; k < g_nglue_j && !done; k++) {
                if (!((g_glue_j[k].ka == m->ka && g_glue_j[k].kb == m->kb) || (g_glue_j[k].ka == m->kb && g_glue_j[k].kb == m->ka))) continue;
                uint64_t j = g_glue_j[k].joint, ja = 0, jb = 0;
                // still a joint between these two bodies here (not one the game already removed and reused)
                if (!a || !b || !rd(j + 0x100, &ja, 8) || !rd(j + 0x108, &jb, 8) || !((ja == ra && jb == rbb2) || (ja == rbb2 && jb == ra))) {
                    glue_j_forget(j);
                    k--;
                    continue;
                }
                uint64_t owner = ja == ra ? a : b;
                t_glue_applying = 1;
                rt_call(c, GUEST_JOINT_REMOVE_C, 4, owner + 0x378, j, (uint64_t)1, (uint64_t)0);
                t_glue_applying = 0;
                glue_j_forget(j);
                done = 1;
            }
            rt_log("coop: glue: player %d unglued %016llx + %016llx: %s", m->author, (unsigned long long)m->ka, (unsigned long long)m->kb,
                   done ? "removed here too" : "no such bond here");
            continue;
        }
        uint64_t a = glue_actor(m->ka, wall), b = glue_actor(m->kb, wall);
        if (!a || !b) {
            if (wall - m->at > GLUE_WAIT_S) {
                rt_log("coop: glue: player %d's bond %016llx + %016llx dropped: %s not here", m->author, (unsigned long long)m->ka,
                       (unsigned long long)m->kb, a ? "B" : b ? "A" : "A and B");
                cur = *m, m = &cur; q[i--] = q[--nq];
            }
            continue;
        }
        char na[48] = "", nb[48] = "";
        actor_name(a, na), actor_name(b, nb);
        if (solo_actor_why(a, "(glue from another game)") || solo_actor_why(b, "(glue from another game)")) {   // TASK-169: local here
            cur = *m, m = &cur; q[i--] = q[--nq];
            rt_log("coop: glue: player %d's bond %s + %s not made here: a part is local here (TASK-169)", m->author, na, nb);
            continue;
        }
        uint64_t ba = actor_build(a), bb = actor_build(b);
        if (ba && ba == bb) {
            cur = *m, m = &cur; q[i--] = q[--nq];
            glue_give(m->ka), glue_give(m->kb);   // the gluer's build now: follow its lines for both parts
            rt_log("coop: glue: player %d's bond %s + %s: already one build here", m->author, na, nb);
            continue;
        }
        uint64_t recv = comp_at(a, 0x480), pa = comp_at(a, 0x50), pb = comp_at(b, 0x50), physA = 0, physB = 0, d8 = 0;
        if (pa) rd(pa + 0x20, &physA, 8);
        if (pb) rd(pb + 0x20, &physB, 8);
        if (physA) rd(physA + 0xd8, &d8, 8);
        uint64_t rba = physA ? rt_call(c, GLUE_BODY_OF, 2, physA, (uint64_t)m->ia) : 0, rbb = physB ? rt_call(c, GLUE_BODY_OF, 2, physB, (uint64_t)m->ib) : 0;
        float wa[12], wb[12];
        if (!recv || !d8 || !comp_at(a, 0x288) || !rba || !rbb || !rd(rba + 0x98, wa, 48)) {
            // 2026-11-30 (Autobuild): a copy made just before its bond ("w +" then "g +") is there but not live yet: the bond waits in
            // the queue (it was dropped here before), up to GLUE_WAIT_S from its arrival.
            int late = wall - m->at > GLUE_WAIT_S;
            if (late || !m->wait_logged)
                rt_log("coop: glue: player %d's bond %s + %s: parts not ready here (receiver %#llx, bodies %#llx %#llx)%s", m->author, na, nb,
                       (unsigned long long)recv, (unsigned long long)rba, (unsigned long long)rbb, late ? ": dropped" : ": waits"), m->wait_logged = 1;
            if (late) { cur = *m, m = &cur; q[i--] = q[--nq]; }
            continue;
        }
        if (m->wait_logged) rt_log("coop: glue: player %d's bond %s + %s: parts ready after %.2f s", m->author, na, nb, wall - m->at);
        cur = *m, m = &cur; q[i--] = q[--nq];
        glue_give(m->ka), glue_give(m->kb);   // the gluer's build now: follow its lines for both parts
        m34_mul(wa, m->t, wb);   // B where the owner has it, relative to our A
        float pos[3] = {wb[3], wb[7], wb[11]}, rot[9] = {wb[0], wb[1], wb[2], wb[4], wb[5], wb[6], wb[8], wb[9], wb[10]};
        actor_set_transform(c, b, pos, rot);
        static float fa[12], fb[12];
        static const float ident[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
        memcpy(fa, ident, sizeof fa), memcpy(fb, m->t, sizeof fb);
        t_glue_applying = 1, t_glue_applied = 0;
        rt_call(c, GLUE_BOND, 5, recv, (uint64_t)m->ia, rbb, (uint64_t)(uintptr_t)fa, (uint64_t)(uintptr_t)fb);
        t_glue_applying = 0;
        if (plausible(t_glue_applied)) {   // flagged as Ultrahand's finalise flags its joint (0x1d677b4..bc): a glue bond, shake-off-able here
            static const uint8_t one = 1;
            wr(t_glue_applied + 0xec, &one, 1), wr(t_glue_applied + 0xef, &one, 1), wr(t_glue_applied + 0xf1, &one, 1);
        }
        glue_j_put(m->ka, m->kb, t_glue_applied);
        int given = glue_build_owner(a, b, 0);   // the gluer's build now: follow its lines for every part of it, not only these two
        rt_log("coop: glue: player %d's bond %s + %s made here (B put at %.2f %.2f %.2f); build %#llx %#llx -> %#llx %#llx, %d parts the gluer's", m->author,
               na, nb, pos[0], pos[1], pos[2], (unsigned long long)ba, (unsigned long long)bb, (unsigned long long)actor_build(a),
               (unsigned long long)actor_build(b), given);
    }
}
