// TASK-180 (players' report 2026-12-07: "Overworld carriages and NPCs positions will be unsynced for the other player"):
// the road NPCs and carriages are the game's travelers (game::traveler::TravelerMgr, Game/TravelerInfo/TravelerInfo.byml, 63
// routes). Their place is neither time-driven nor saved: the manager walks unloaded ones by a fixed step per update, and every
// rest re-rolls them at random (0x1d74374) in the resting game only (Fable coop/re/fable-npc-sync/report.md).
// Manager: [[main+0x39665b8]]; +0x58/+0x60 Link x/z; +0x70 record count; +0x78 records (0x1e0 bytes each).
// Record: +0x08 link data / +0x10 id (-1: no actor); +0x20 name string; +0xb8 place; +0xe8 heading (s8); +0xf0 route position
// (0x8a10f0's object); +0xfc progress (route points, float); +0x140 point count; +0x148 points (0x88 each: +0x00 Index, +0x08
// RailHash, +0x78 Trans); +0x198 flags (u16).
//
// Step 1 (this commit): a probe, test switches only (env), log only unless TOTK_COOP_TRAVEL_TEST is set:
//   TOTK_COOP_PROBE_TRAVEL=1   every 5 s: count; per record name, flags, progress, heading, place, and its live actor's name
//                              through [[rec+8]+0x40] (actor+0x218) when [rec+0x10] != -1
//   TOTK_COOP_TRAVEL_TEST=<name>  once, 20 s in: that traveler (unloaded) put at its route point nearest Link with the game's own
//                              0x1d73f2c(record, index, heading), then the relocation's flag change (f & ~0x100) | 0x2000; the
//                              probe then shows whether the game makes its actor there
#define TRV_REC 0x1e0
static uint64_t g_near[MAX_MIRROR];   // coop.c (defined later): the enemies near this player
static int g_nnear;
static char g_trv_pick[48];   // the probe: the traveler the placement test moved (logged every round)
static uint64_t trv_mgr(void) { uint64_t m = 0; return rd64((kMain + 0x39665b8), &m) && plausible(m) && rd64(m, &m) && plausible(m) ? m : 0; }
static int trv_name(uint64_t rec, char out[48]) {
    uint64_t s = 0;
    out[0] = 0;
    if (!rd64(rec + 0x20, &s) || !plausible(s) || !rd(s, out, 47)) return 0;
    out[47] = 0;
    int n = 0;
    while (out[n] >= 0x20 && out[n] < 0x7f) n++;
    out[n] = 0;
    return n > 2;
}
static uint64_t trv_actor(uint64_t rec) {   // its live actor, the engine's way (link data +0x40 while +0x48 == id)
    uint32_t id = 0xffffffffu, did = 0;
    uint64_t data = 0, a = 0;
    if (!rd(rec + 0x10, &id, 4) || id == 0xffffffffu || !rd64(rec + 8, &data) || !plausible(data) || !rd(data + 0x48, &did, 4) || did != id ||
        !rd64(data + 0x40, &a) || !plausible(a)) return 0;
    return a;
}
static void travelers_probe(Cpu *c, double t) {
    static int on = -1;
    static double next, test_at;
    static const char *test;
    if (on < 0) {
        const char *e = getenv("TOTK_COOP_PROBE_TRAVEL");
        test = getenv("TOTK_COOP_TRAVEL_TEST");
        on = (e && *e == '1') || (test && *test);
        test_at = t + 20;
    }
    if (!on) return;
    uint64_t m = trv_mgr();
    int32_t n = 0;
    float lx = 0, lz = 0;
    if (!m || !rd(m + 0x70, &n, 4) || n <= 0 || n > 128) { if (t >= next) next = t + 5, rt_log("coop: travelers probe: no manager (0x%llx, %d)", (unsigned long long)m, n); return; }
    uint64_t recs = 0;
    rd64(m + 0x78, &recs), rd(m + 0x58, &lx, 4), rd(m + 0x60, &lz, 4);
    if (test && *test && t >= test_at) {   // the placement test, once
        uint64_t hit = 0;
        char nm[48];
        static char pick[48];
        if (!strcmp(test, "auto")) {   // the unloaded traveler whose route passes closest to Link
            float bestd = 1e30f;
            for (int i = 0; i < n; i++) {
                uint64_t r = recs + (uint64_t)i * TRV_REC, pts = 0;
                int32_t cnt = 0;
                if (trv_actor(r) || !trv_name(r, nm) || !rd(r + 0x140, &cnt, 4) || !rd64(r + 0x148, &pts) || !plausible(pts)) continue;
                for (int k = 0; k < cnt && k < 4096; k++) {
                    float p[3];
                    if (!rd(pts + (uint64_t)k * 0x88 + 0x78, p, 12)) break;
                    float d = (p[0] - lx) * (p[0] - lx) + (p[2] - lz) * (p[2] - lz);
                    if (d < bestd) bestd = d, snprintf(pick, sizeof pick, "%s", nm);
                }
            }
            rt_log("coop: travelers test: auto picked '%s' (its route %.0f m from Link)", pick, sqrtf(bestd));
            test = pick;
        }
        for (int i = 0; i < n && !hit; i++) if (trv_name(recs + (uint64_t)i * TRV_REC, nm) && !strcmp(nm, test)) hit = recs + (uint64_t)i * TRV_REC;
        if (!hit) rt_log("coop: travelers test: no traveler '%s'", test);
        else if (trv_actor(hit)) rt_log("coop: travelers test: '%s' is live here already: not moved", test);
        else {
            int32_t cnt = 0;
            uint64_t pts = 0;
            rd(hit + 0x140, &cnt, 4), rd64(hit + 0x148, &pts);
            int best = -1;
            float bd = 1e30f;
            for (int k = 0; k < cnt && k < 4096 && plausible(pts); k++) {
                float p[3];
                if (!rd(pts + (uint64_t)k * 0x88 + 0x78, p, 12)) break;
                float d = (p[0] - lx) * (p[0] - lx) + (p[2] - lz) * (p[2] - lz);
                if (d < bd) bd = d, best = k;
            }
            int8_t dir = 1;
            rd(hit + 0xe8, &dir, 1);
            if (best >= 0) {
                rt_call(c, (kMain + 0x1d73f2c), 3, hit, (uint64_t)best, (uint64_t)(int64_t)(dir < 0 ? -1 : 1));
                uint16_t f = 0;
                if (rd(hit + 0x198, &f, 2)) f = (uint16_t)((f & ~0x100) | 0x2000), wr(hit + 0x198, &f, 2);
                snprintf(g_trv_pick, sizeof g_trv_pick, "%s", test);
                rt_log("coop: travelers test: '%s' put at its point %d of %d, %.0f m from Link (heading %d, flags now %04x)", test, best, cnt, sqrtf(bd), dir, f);
            } else rt_log("coop: travelers test: '%s' has no route points (%d at 0x%llx)", test, cnt, (unsigned long long)pts);
        }
        test = NULL;
    }
    if (t < next) return;
    next = t + 5;
    {   // the dragons (Fable fable-dragons): their saved place, written by the DragonMgr every update; and any near as an actor
        static const uint32_t pos[4] = {0x0a5af3abu, 0x15f90c21u, 0x46172e30u, 0xf7acde09u};
        static const char *const nm[4] = {"Light", "Fire", "Electric", "Ice"};
        static float last[4][3];
        static double last_t;
        for (int k = 0; k < 4; k++) {
            float v[3] = {0};
            int ok = game_vec3_get(pos[k], v);
            float d = last_t ? sqrtf((v[0] - last[k][0]) * (v[0] - last[k][0]) + (v[1] - last[k][1]) * (v[1] - last[k][1]) + (v[2] - last[k][2]) * (v[2] - last[k][2])) : 0;
            float dx = v[0] - lx, dz = v[2] - lz;
            rt_log("coop: dragons probe: %-8s %s at %.0f %.0f %.0f (%.0f m from Link), %.1f m/s", nm[k], ok ? "saved" : "NO FLAG", v[0], v[1], v[2],
                   sqrtf(dx * dx + dz * dz), last_t ? d / (float)(t - last_t) : 0.0f);
            memcpy(last[k], v, sizeof v);
        }
        last_t = t;
        for (int i = 0; i < g_nnear; i++) {
            char an[48];
            if (actor_name(g_near[i], an) && !strncmp(an, "Enemy_Dragon_", 13)) rt_log("coop: dragons probe:   near as an actor: %s (enemy sync sees it)", an);
        }
    }
    rt_log("coop: travelers probe: %d records, Link at %.0f %.0f", n, lx, lz);
    for (int i = 0; i < n; i++) {
        uint64_t r = recs + (uint64_t)i * TRV_REC, a = trv_actor(r);
        char nm[48], an[48] = "";
        uint16_t f = 0;
        int8_t dir = 0;
        float prog = 0, p[3] = {0};
        uint32_t id = 0;
        trv_name(r, nm), rd(r + 0x198, &f, 2), rd(r + 0xe8, &dir, 1), rd(r + 0xfc, &prog, 4), rd(r + 0xb8, p, 12), rd(r + 0x10, &id, 4);
        if (a) actor_name(a, an);
        float dx = p[0] - lx, dz = p[2] - lz;
        if (a || (f & 9) || dx * dx + dz * dz < 600.0f * 600.0f || (g_trv_pick[0] && !strcmp(nm, g_trv_pick)))
            rt_log("coop: travelers probe:   %2d %-34s flags %04x dir %d prog %7.2f at %.0f %.0f %.0f (%.0f m) id %08x actor %s", i, nm, f, dir, prog,
                   p[0], p[1], p[2], sqrtf(dx * dx + dz * dz), id, a ? an : "-");
    }
}

// ---- The sync (TASK-180). Reference-owned (the TASK-117 world reference, world_ref()): its table goes with its clock each second
// (world_lines: "K n" travelers, "K d" dragons); every other game writes it into its own records that the game itself would step
// (not live there), with the game's own placement calls, on the manager's own thread (the hooks below). No relay change (K lines
// are routed already). Not covered: a traveler/dragon live in a non-reference game while the reference's copy is unloaded (each
// game's own AI moves it then; it re-aligns once it unloads there). Travelers live at the reference are not sent (their record is
// stale while live); dragons are always sent (the record's mover follows the live actor, 0x1c6cca8).
#define TRV_MAX 64
typedef struct { float prog; int8_t dir; uint8_t have; } TrvVal;
static PlatMutex g_trv_lock = PLAT_MUTEX_INIT;
static TrvVal g_trv_mine[TRV_MAX], g_trv_ref[TRV_MAX];   // this game's (for the reference's lines) / the reference's (followers)
static int g_trv_n;
static uint32_t g_trv_set, g_trv_ref_set;   // FNV-1a of the traveler names in record order: both games must have the same list
static int g_trv_ref_new;
typedef struct { uint32_t key; float pose[12]; uint8_t have; } DrgVal;   // key = its GameDataHashPos; pose = sead Matrix34f rows
#define DRG_MAX 4
static DrgVal g_drg_mine[DRG_MAX], g_drg_ref[DRG_MAX];
static int g_drg_ref_new;
static uint32_t g_trv_written, g_drg_written;   // counts for the log

static int trv_stepped_here(uint16_t f, uint64_t rec) {   // the game walks it itself (no actor, none being made, 0x893ff0's test)
    int32_t id = 0;
    return !(f & (1u | 8u | 0x10u | 0x200u | 0x400u)) && rd(rec + 0x10, &id, 4) && id == -1;
}
// Traveler manager update 0x893ff0 (main+0x894020 hook, x0 = manager): once a second, this game's values out, the reference's in.
void coop_travelers_frame(Cpu *c, uint64_t m) {
    static uint64_t next;   // the update is a job (six callers): one pass a second, whichever thread comes first
    uint64_t now = plat_now_ms(), was = __atomic_load_n(&next, __ATOMIC_RELAXED);
    if (!g_role || now < was || !__atomic_compare_exchange_n(&next, &was, now + 1000, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) return;
    int32_t n = 0;
    uint64_t recs = 0;
    if (!rd(m + 0x70, &n, 4) || n <= 0 || n > TRV_MAX || !rd64(m + 0x78, &recs) || !plausible(recs)) return;
    uint32_t set = 2166136261u;
    char nm[48];
    for (int i = 0; i < n; i++) {
        trv_name(recs + (uint64_t)i * TRV_REC, nm);
        for (const char *s = nm; *s; s++) set = (set ^ (uint8_t)*s) * 16777619u;
        set = (set ^ '|') * 16777619u;
    }
    TrvVal mine[TRV_MAX] = {{0}};
    for (int i = 0; i < n; i++) {
        uint64_t r = recs + (uint64_t)i * TRV_REC;
        uint16_t f = 0;
        if (rd(r + 0x198, &f, 2) && trv_stepped_here(f, r) && rd(r + 0xfc, &mine[i].prog, 4) && rd(r + 0xe8, &mine[i].dir, 1) && isfinite(mine[i].prog))
            mine[i].have = 1;
    }
    TrvVal ref[TRV_MAX];
    int use = 0;
    plat_mutex_lock(&g_trv_lock);
    memcpy(g_trv_mine, mine, sizeof mine), g_trv_n = n, g_trv_set = set;
    if (!world_ref() && g_trv_ref_new && g_trv_ref_set == set) memcpy(ref, g_trv_ref, sizeof ref), use = 1;
    else if (!world_ref() && g_trv_ref_new && g_trv_ref_set != set) {
        static int said;
        if (!said++) rt_log("coop: travelers: the reference's traveler list differs from this game's (%08x, here %08x): not followed", g_trv_ref_set, set);
    }
    g_trv_ref_new = 0;
    plat_mutex_unlock(&g_trv_lock);
    if (!use) return;
    __uint128_t v0 = c->v[0];
    int moved = 0;
    for (int i = 0; i < n; i++) {
        if (!ref[i].have || !mine[i].have) continue;
        uint64_t r = recs + (uint64_t)i * TRV_REC;
        int32_t cnt = 0;
        rd(r + 0x140, &cnt, 4);
        int dir = ref[i].dir < 0 ? -1 : 1;
        int idx = dir > 0 ? (int)floorf(ref[i].prog) : (int)ceilf(ref[i].prog);
        if (idx + dir < 0 || idx + dir >= cnt) dir = -dir;   // at a route end: the game turns there too (and so it is compared below)
        if (idx < 0 || idx >= cnt || idx + dir < 0 || idx + dir >= cnt) continue;
        // 3 route points: the fastest background walk is ~1.2 points a second (TASK-180 probe) and the step is per update, so two
        // games at different frame rates drift apart all the time; at 0.5 a follower re-placed ~3.7 travelers a second (pair test)
        if (dir == (mine[i].dir < 0 ? -1 : 1) && fabsf(ref[i].prog - mine[i].prog) < 3.0f) continue;
        // the relocation's own sequence (0x1d74540-0x1d7455c), then the fraction (0x8a10f0 as 0x1d74018 calls it) and its place copy
        if (g_trv_written) {   // a re-placement after the first pass: which and why (the first 8)
            static int said;
            char nm2[48];
            if (said++ < 8) trv_name(r, nm2), rt_log("coop: travelers: again %d %s: reference %.2f heading %d, here %.2f heading %d (route %d points)", i, nm2,
                                                     ref[i].prog, ref[i].dir, mine[i].prog, mine[i].dir, cnt);
        }
        if (!rt_call(c, kMain + 0x1d73f2c, 3, r, (uint64_t)idx, (uint64_t)(int64_t)dir)) continue;
        float fp = ref[i].prog;
        uint32_t bits;
        memcpy(&bits, &fp, 4);
        c->v[0] = bits;
        rt_call(c, kMain + 0x8a10f0, 1, r + 0xf0);
        uint8_t place[12];
        if (rd(r + 0xf0, place, 12)) wr(r + 0xb8, place, 12);
        uint16_t f = 0;
        if (rd(r + 0x198, &f, 2)) f = (uint16_t)((f & ~0x100) | 0x2000), wr(r + 0x198, &f, 2);
        moved++;
    }
    c->v[0] = v0;
    g_trv_written += (uint32_t)moved;
    static uint64_t said_at;
    if (moved && now - said_at >= 60000) said_at = now, rt_log("coop: travelers: %d placed as the world reference has them (%u so far)", moved, g_trv_written);
}

static void coop_dragons_pass(Cpu *c, uint64_t m);
// Dragon manager update 0x5eaad0 (main+0x5eaaf8 hook, x0 = manager): every frame, this game's dragons out; the reference's in,
// when a new table came. Record (0x68 each at [mgr+0x38], count [mgr+0x30]): +0 its DragonInfo (+0x5c IsForbid hash, +0x60
// GameDataHashPos), +0x48 mover (pose [mover+0x18]: 9 rotation floats row-major, position at +0x24), +0x50 placement entity
// (actor [entity+0x20] & ~3, live when [actor+0x24] == 4), +0x58 flags (bit 0 placed, bit 2 actor wanted, bit 6 event hold).
// Write: 0x1c6940c(record, Matrix34f*) = the AI node OneShotDragonWarpToDestinationAnchor's warp (nearest rail, bit 1 -> the actor).
void coop_dragons_frame(Cpu *c, uint64_t m) {
    static volatile int busy;   // one pass at a time (a job may run on two threads)
    if (!g_role || __atomic_exchange_n(&busy, 1, __ATOMIC_ACQUIRE)) return;
    coop_dragons_pass(c, m);
    __atomic_store_n(&busy, 0, __ATOMIC_RELEASE);
}
static void coop_dragons_pass(Cpu *c, uint64_t m) {
    int32_t n = 0;
    uint64_t recs = 0;
    if (!rd(m + 0x30, &n, 4) || n <= 0 || n > DRG_MAX || !rd64(m + 0x38, &recs) || !plausible(recs)) return;
    DrgVal mine[DRG_MAX] = {{0}};
    int live[DRG_MAX] = {0}, ok[DRG_MAX] = {0};
    for (int i = 0; i < n; i++) {
        uint64_t r = recs + (uint64_t)i * 0x68, info = 0, mover = 0, pm = 0, ent = 0, act = 0;
        uint32_t fl = 0, key = 0, forbid = 0, st = 0;
        float rot[9], pos[3];
        if (!rd64(r, &info) || !plausible(info) || !rd(info + 0x60, &key, 4) || !rd(r + 0x58, &fl, 4) || !rd64(r + 0x48, &mover) || !plausible(mover) ||
            !rd64(mover + 0x18, &pm) || !plausible(pm) || !rd(pm, rot, 36) || !rd(pm + 0x24, pos, 12)) continue;
        rd(info + 0x5c, &forbid, 4);
        if (rd64(r + 0x50, &ent) && plausible(ent) && rd64(ent + 0x20, &act) && plausible(act & ~3ull) && rd(((act & ~3ull) + 0x24), &st, 4)) live[i] = st == 4;
        if (!(fl & 1) || (fl & 0x40) || (forbid && game_flag_get(forbid) > 0)) continue;   // not placed yet, an event holds it, forbidden
        ok[i] = !(fl & 4) && !live[i];   // ours to write: no actor wanted or live here
        mine[i].key = key, mine[i].have = 1;
        for (int k = 0; k < 3; k++) mine[i].pose[k * 4] = rot[k * 3], mine[i].pose[k * 4 + 1] = rot[k * 3 + 1], mine[i].pose[k * 4 + 2] = rot[k * 3 + 2], mine[i].pose[k * 4 + 3] = pos[k];
    }
    DrgVal ref[DRG_MAX];
    int use = 0;
    plat_mutex_lock(&g_trv_lock);
    memcpy(g_drg_mine, mine, sizeof mine);
    if (!world_ref() && g_drg_ref_new) memcpy(ref, g_drg_ref, sizeof ref), use = 1;
    g_drg_ref_new = 0;
    plat_mutex_unlock(&g_trv_lock);
    if (!use) return;
    for (int i = 0; i < n; i++) {
        if (!ok[i] || !mine[i].have) continue;
        for (int k = 0; k < DRG_MAX; k++) {
            if (!ref[k].have || ref[k].key != mine[i].key) continue;
            float dx = ref[k].pose[3] - mine[i].pose[3], dy = ref[k].pose[7] - mine[i].pose[7], dz = ref[k].pose[11] - mine[i].pose[11];
            // 30 m = 6 s of a dragon's flight (5 m/s, TASK-180 probe): the table's own age (one second) never triggers a warp
            if (dx * dx + dy * dy + dz * dz < 30.0f * 30.0f) break;
            static float mtx[12];
            memcpy(mtx, ref[k].pose, sizeof mtx);
            rt_call(c, kMain + 0x1c6940c, 2, recs + (uint64_t)i * 0x68, (uint64_t)(uintptr_t)mtx);
            // Then onto the rail, as the game does after its own placement at load (0x5eb1dc-0x5eb228) and after a rail change: the
            // warp's nearest-point search stops within 0.1 m, and the steering (0x5edb58) flies on the rail only within one step of
            // it, else it stalls (a Light Dragon warped at 160 fps stood still; Fable fable-dragons/light-stall.md).
            // 0x5f3280(mover + 0x28, &pos, rot9) = the rail point at the mover's place and the rail frame; used when within 1 m
            // of the reference's position (the game's own limit at load, 0x5eb1d8), so an event-flown dragon stays a plain warp.
            uint64_t rec = recs + (uint64_t)i * 0x68, mover = 0, rail = 0, S = 0;
            uint8_t closed = 0;
            if (rd64(rec + 0x48, &mover) && plausible(mover) && rd64(mover + 0x30, &rail) && plausible(rail) && rd(rail + 0x41, &closed, 1) && closed &&
                rd64(mover + 0x18, &S) && plausible(S)) {
                static float on_pos[3], on_rot[9];
                rt_call(c, kMain + 0x5f3280, 3, mover + 0x28, (uint64_t)(uintptr_t)on_pos, (uint64_t)(uintptr_t)on_rot);
                float ex = on_pos[0] - ref[k].pose[3], ey = on_pos[1] - ref[k].pose[7], ez = on_pos[2] - ref[k].pose[11];
                if (ex * ex + ey * ey + ez * ez < 1.0f) wr(S + 0x24, on_pos, 12), wr(S, on_rot, 36);
            }
            g_drg_written++;
            rt_log("coop: dragons: %08x moved %.0f m to where the world reference has it (%.0f %.0f %.0f)", mine[i].key, sqrtf(dx * dx + dy * dy + dz * dz),
                   ref[k].pose[3], ref[k].pose[7], ref[k].pose[11]);
            break;
        }
    }
}

// The reference's lines, with its clock (world_lines, once a second).
static size_t travelers_world_lines(char *out, size_t cap) {
    size_t len = 0;
    plat_mutex_lock(&g_trv_lock);
    if (g_trv_n && cap > 64) {
        len += (size_t)snprintf(out, cap, "K n %08x %d", g_trv_set, g_trv_n);
        for (int i = 0; i < g_trv_n && len + 24 < cap; i++)
            if (g_trv_mine[i].have) len += (size_t)snprintf(out + len, cap - len, " %d:%.2f:%d", i, g_trv_mine[i].prog, g_trv_mine[i].dir < 0 ? -1 : 1);
        if (len + 1 < cap) out[len++] = '\n';
    }
    for (int i = 0; i < DRG_MAX; i++) {
        if (!g_drg_mine[i].have || len + 200 >= cap) continue;
        const float *p = g_drg_mine[i].pose;
        len += (size_t)snprintf(out + len, cap - len, "K d %08x %.4f %.4f %.4f %.1f %.4f %.4f %.4f %.1f %.4f %.4f %.4f %.1f\n", g_drg_mine[i].key,
                                p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7], p[8], p[9], p[10], p[11]);
    }
    plat_mutex_unlock(&g_trv_lock);
    return len;
}
// A follower: "K n <set> <count> <i>:<prog>:<dir> ..." / "K d <key> <12 floats>". Returns 1 when the line was one of these.
static int travelers_line(const char *line) {
    if (!strncmp(line, "K n ", 4)) {
        unsigned set = 0;
        int cnt = 0, at = 0;
        if (sscanf(line + 4, "%x %d%n", &set, &cnt, &at) < 2) return 1;
        TrvVal t[TRV_MAX] = {{0}};
        const char *s = line + 4 + at;
        int i, d, used;
        float p;
        while (sscanf(s, " %d:%f:%d%n", &i, &p, &d, &used) == 3) {
            if (i >= 0 && i < TRV_MAX && isfinite(p)) t[i].prog = p, t[i].dir = (int8_t)(d < 0 ? -1 : 1), t[i].have = 1;
            s += used;
        }
        plat_mutex_lock(&g_trv_lock);
        memcpy(g_trv_ref, t, sizeof t), g_trv_ref_set = set, g_trv_ref_new = 1;
        plat_mutex_unlock(&g_trv_lock);
        return 1;
    }
    if (!strncmp(line, "K d ", 4)) {
        DrgVal v = {0};
        unsigned key = 0;
        float *p = v.pose;
        if (sscanf(line + 4, "%x %f %f %f %f %f %f %f %f %f %f %f %f", &key, p, p + 1, p + 2, p + 3, p + 4, p + 5, p + 6, p + 7, p + 8, p + 9, p + 10, p + 11) != 13)
            return 1;
        for (int k = 0; k < 12; k++) if (!isfinite(p[k])) return 1;
        v.key = key, v.have = 1;
        plat_mutex_lock(&g_trv_lock);
        int k = 0;
        while (k < DRG_MAX && g_drg_ref[k].have && g_drg_ref[k].key != key) k++;
        if (k < DRG_MAX) g_drg_ref[k] = v, g_drg_ref_new = 1;
        plat_mutex_unlock(&g_trv_lock);
        return 1;
    }
    return 0;
}
// TASK-180: the roaming dragons are Enemy_Dragon_Fire / _Ice / _Electric / _Light_001/2 (not the boss, Enemy_Dragon_Darkness*):
// never taken as enemies (sent, mirrored, their parts): two games' dragons are the same only through the table above.
static int roaming_dragon(const char *name) { return !strncmp(name, "Enemy_Dragon_", 13) && strncmp(name + 13, "Darkness", 8); }
