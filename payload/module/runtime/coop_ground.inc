// The ground around every other player's live area (stutter fix, Saito 2026-11-30; Fable static read work/stutter/fable-sections.md).
// PROP-010 puts each remote player's position into a load-position centre (coop_peer.inc, slots 2..5), so the PreActor streaming
// makes the actors and objects around them in this game too. The ground under them does not follow: the game's map collision
// (StaticCompoundBodyMgr, scene module 9, vtable main+0x36d8ba0) loads a 4x4 grid of 250 m cells around ONE centre, this game's
// Link (written by 0x7216f0 into scb+0x930), and the sky islands / castle are named compounds the BancLoadMgr asks for by the
// distance to this game's Link only. Things in another player's area had nothing to stand on here: they sank (play test 2026-11-30:
// sky-island objects drifting down at 0.3-0.5 m/s, 200+ times each) and fed PROP-008's push/rest loops between the games, and the
// enemies there fell; the record streaming then re-made them in bursts (the stutter: 70-95 ms core waits, players apart only).
//
// The fix asks the ground manager itself, by name, for the cells and islands around every other player in this map, the same
// by-name path the game uses for caves, chasms and _DistanceView:
//   request 0x671140(scb, &name, -1, -1, minusField), unload 0x1fcedd4(scb, &name), present 0x1fcf454(scb, &name)
// (`name` points to a char*; the request copies up to 127 characters). Cells are "MainField_<L>-<n>_X<x>_Z<z>" (MinusField_... in
// the Depths, minusField 1) from the manager's own grid fields (+0x18/+0x1c origin, +0x20/+0x24 cell size, +0x28/+0x2c counts);
// romfs Phive/StaticCompoundBody/{MainField,MinusField}/ has every one (40 x 32 each). Islands: the BancLoadMgr's table
// ([mgr+0x3d90], count [mgr+0x3d88], 0x60 each: name +8, +0x59 bit 3 = Castle/). Which ground another player is on (surface, Depths, another map) is what their own ground
// manager says (scene name +0x940, field set +0xb61 set by the game's field switch 0x1f90e88), sent in their "f" line (coop.c
// field_line); not the Sequence_CurrentBanc map lines, which this build never reads (no "in map" line in any log).
// Per other player: 3 x 3 cells with up to two others, 2 x 2 with three or more (Saito's choice: the manager has 64 named entries,
// shared with the game's caves and islands, and drops a request silently when full). Islands: the ones whose box (read live,
// st5 2026-11-30: +0x38/+0x40 min X/Z, +0x30/+0x34 max X/Z, +0x44/+0x48 min/max Y; +0x54 is a far "keep active" distance^2,
// 5100^2 for most, not a load radius) is within GROUND_ISLAND_M of the other player. Cells inside this game's own 4x4 set are left
// to it. Runs in the BancLoadMgr's update (coop_hooks.c host_banc_update, main+0x65a3f0), on the game's own loading path.
// TOTK_PEER_GROUND=0 turns it off (an A/B switch; the live area itself is TOTK_PEER_CENTRES).

#define GROUND_N 48            // names this game may hold for the others (of the manager's 64)
#define GROUND_FREE_KEEP 8     // never take the manager's last free entries (its own caves and islands come first)
#define GROUND_ASK_MAX 6       // requests per update (the manager's request ring holds 32)
#define GROUND_ISLAND_M 250.0f // an island's ground is loaded for a player this near its box (one cell; the actors there load at about this range)
static const uint64_t kScbVt = 0x70036d8ba0ull;
static const uint64_t kGroundAsk = 0x7000671140ull, kGroundDrop = 0x7001fcedd4ull, kGroundHas = 0x7001fcf454ull;
enum { GR_FREE, GR_WANT, GR_ASKED, GR_LOADED };
typedef struct {
    char name[64];
    int minus, state, want, island;
    float box[6];              // an island: min X, max X, min Z, max Z, min Y, max Y (this game's own Link's test before a drop)
} GroundEnt;
static GroundEnt g_gr[GROUND_N];
static struct { const char *p; } g_gr_arg;   // the name argument (the game reads a char* at it)

static int ground_on(void) {
    static int v = -1;
    if (v < 0) { const char *e = cfg_get("TOTK_PEER_GROUND"); v = !(e && *e == '0'); if (!v) rt_log("ground: off (TOTK_PEER_GROUND=0)"); }
    return v;
}
static uint64_t ground_call(Cpu *c, uint64_t fn, uint64_t scb, const char *name, int args, int minus) {
    g_gr_arg.p = name;
    return args == 5 ? rt_call(c, fn, 5, scb, (uint64_t)(uintptr_t)&g_gr_arg, (uint64_t)-1, (uint64_t)-1, (uint64_t)minus)
                     : rt_call(c, fn, 2, scb, (uint64_t)(uintptr_t)&g_gr_arg);
}
static GroundEnt *ground_find(const char *name, int add) {
    GroundEnt *fr = 0;
    for (int i = 0; i < GROUND_N; i++) {
        if (g_gr[i].state != GR_FREE && !strcmp(g_gr[i].name, name)) return &g_gr[i];
        if (!fr && g_gr[i].state == GR_FREE) fr = &g_gr[i];
    }
    if (!add || !fr) return 0;
    memset(fr, 0, sizeof *fr);
    snprintf(fr->name, sizeof fr->name, "%s", name);
    fr->state = GR_WANT;
    return fr;
}
static int ground_near_box(const float b[6], const float p[3]) {
    float m = GROUND_ISLAND_M;
    return p[0] >= b[0] - m && p[0] <= b[1] + m && p[2] >= b[2] - m && p[2] <= b[3] + m && p[1] >= b[4] - m && p[1] <= b[5] + m;
}
// The game's grid rule (0x3c1bd0..0x3c1fe8): the half-cell index decides which side the 4 cells reach to.
static void ground_span(float v, int origin, int size, int count, int n, int *lo, int *hi) {
    int h = (int)floorf((v - (float)origin) / ((float)size * 0.5f)), c0 = h >> 1;
    if (n == 4) *lo = (h & 1) ? c0 - 1 : c0 - 2;
    else if (n == 3) *lo = c0 - 1;
    else *lo = (h & 1) ? c0 : c0 - 1;
    *hi = *lo + n - 1;
    if (*lo < 0) *lo = 0;
    if (*hi > count - 1) *hi = count - 1;
}

// The BancLoadMgr's update, after the game's own pass (coop_hooks.c): the game's thread that loads the map.
void coop_ground_tick(Cpu *c, uint64_t banc) {
    uint64_t scene = 0, mods = 0, scb = 0, vt = 0;
    uint32_t nmod = 0;
    if (!plausible(banc) || !rd64(banc + 0x10, &scene) || !plausible(scene) || !rd(scene + 0x50, &nmod, 4) || nmod < 10 ||
        !rd64(scene + 0x58, &mods) || !plausible(mods) || !rd64(mods + 0x48, &scb) || !plausible(scb) || !rd64(scb, &vt) || vt != kScbVt) {
        static int miss;
        if (miss < 3) miss++, rt_log("ground: no map collision manager from BancLoadMgr 0x%llx (scene 0x%llx, %u modules, module 9 0x%llx vt 0x%llx)",
                                     (unsigned long long)banc, (unsigned long long)scene, nmod, (unsigned long long)scb, (unsigned long long)vt);
        return;
    }
    static int found;
    if (!found) found = 1, rt_log("ground: map collision manager 0x%llx (BancLoadMgr 0x%llx)", (unsigned long long)scb, (unsigned long long)banc);
    uint8_t my_minus = 0;
    uint64_t sp = 0;
    char sname[16] = "";
    rd(scb + 0xb61, &my_minus, 1);
    if (rd64(scb + 0x940, &sp) && sp) rd(sp, sname, sizeof sname - 1);
    int my_field = strcmp(sname, "MainField") ? 0 : (my_minus & 1) ? 2 : 1;
    if (__atomic_exchange_n(&g_my_field, my_field, __ATOMIC_RELAXED) != my_field)
        rt_log("ground: this game is on %s (ground manager scene '%s')", my_field == 2 ? "the Depths" : my_field == 1 ? "the surface" : "another map", sname);
    if (!ground_on()) return;
    int32_t grid[6];   // origin X, Z; cell size X, Z; counts X, Z
    float local[3];
    if (!rd(scb + 0x18, grid, sizeof grid) || grid[2] <= 0 || grid[3] <= 0 || grid[4] <= 0 || grid[4] > 64 || grid[5] <= 0 ||
        grid[5] > 64 || !rd(scb + 0x930, local, sizeof local))
        return;
    // the others in this map, with their live-area centre as the engine has it (coop_peer.inc's slot 2 + k)
    uint64_t h = centre_holder();
    if (!h) return;
    uint32_t flags = 0;
    rd(h + 0x98, &flags, 4);
    float at[PEER_N][3];
    int minus[PEER_N], live[PEER_N], nlive = 0;
    double t = now_s();
    plat_mutex_lock(&g_lock);
    for (int k = 0; k < PEER_N; k++) {
        live[k] = 0;
        int s = 2 + k, idx = 2 * s + ((flags >> s) & 1);
        if (!my_field || !rd(h + 8 + 12ull * idx, at[k], 12) || at[k][0] != at[k][0]) continue;
        int pid = peer_id(k);   // TASK-116: slot 0 is player 0 or 4
        int f = g_peer_field[pid].at && t - g_peer_field[pid].at < MAP_KNOWN_S ? g_peer_field[pid].field : 0;
        if (!f) continue;   // another map, not said lately, or an older build
        minus[k] = f == 2, live[k] = 1, nlive++;
    }
    plat_mutex_unlock(&g_lock);
    for (int i = 0; i < GROUND_N; i++) g_gr[i].want = 0;
    int n = nlive <= 2 ? 3 : 2;
    int llx, lhx, llz, lhz;   // this game's own 4 x 4 (its own field set only)
    ground_span(local[0], grid[0], grid[2], grid[4], 4, &llx, &lhx);
    ground_span(local[2], grid[1], grid[3], grid[5], 4, &llz, &lhz);
    uint64_t isl = 0;
    int32_t nisl = 0;
    rd64(banc + 0x3d90, &isl), rd(banc + 0x3d88, &nisl, 4);
    if (!plausible(isl) || nisl < 0 || nisl > 128) nisl = 0;
    for (int k = 0; k < PEER_N; k++) {
        if (!live[k]) continue;
        int lx, hx, lz, hz;
        ground_span(at[k][0], grid[0], grid[2], grid[4], n, &lx, &hx);
        ground_span(at[k][2], grid[1], grid[3], grid[5], n, &lz, &hz);
        for (int cx = lx; cx <= hx; cx++)
            for (int cz = lz; cz <= hz; cz++) {
                if (minus[k] == (my_minus & 1) && cx >= llx && cx <= lhx && cz >= llz && cz <= lhz) continue;   // the game's own
                char nm[64];
                snprintf(nm, sizeof nm, "%s_%c-%d_X%d_Z%d", minus[k] ? "MinusField" : "MainField", 'A' + cx / 4, cz / 4 + 1, cx % 4, cz % 4);
                GroundEnt *e = ground_find(nm, 1);
                if (e) e->want = 1, e->minus = minus[k];
            }
        if (minus[k]) continue;   // islands and the castle are surface things
        for (int i = 0; i < nisl; i++) {
            uint8_t e[0x60];
            uint64_t np = 0;
            char base[48] = "";
            float bx[6];
            if (!rd(isl + 0x60ull * i, e, sizeof e)) continue;
            memcpy(&np, e + 8, 8);
            memcpy(&bx[0], e + 0x38, 4), memcpy(&bx[1], e + 0x30, 4), memcpy(&bx[2], e + 0x40, 4), memcpy(&bx[3], e + 0x34, 4);
            memcpy(&bx[4], e + 0x44, 4), memcpy(&bx[5], e + 0x48, 4);
            if (!(bx[1] > bx[0]) || !(bx[3] > bx[2]) || !ground_near_box(bx, at[k]) || !plausible(np & ~7ull) || !rd(np, base, sizeof base - 1))
                continue;
            base[sizeof base - 1] = 0;
            char nm[64];
            snprintf(nm, sizeof nm, "%s/%s", (e[0x59] & 8) ? "Castle" : "Sky", base);
            GroundEnt *g = ground_find(nm, 1);
            if (g) g->want = 1, g->minus = 0, g->island = 1, memcpy(g->box, bx, sizeof bx);
        }
    }
    // ask, check, drop (requests only on a change; the presence check twice a second)
    static uint32_t tick;
    int check = (++tick % 30) == 0, asked = 0;
    uint32_t free_n = 0;
    rd(scb + 0xbd0, &free_n, 4);
    static int said;
    for (int i = 0; i < GROUND_N; i++) {
        GroundEnt *e = &g_gr[i];
        if (e->state == GR_FREE) continue;
        if (!e->want) {
            int game_wants = 0;   // an island this game's Link is in range of: the game's own (it asked or will ask for it)
            if (e->island) game_wants = ground_near_box(e->box, local);
            if (e->state != GR_WANT && !game_wants) ground_call(c, kGroundDrop, scb, e->name, 2, 0);
            if (said < 400) said++, rt_log("ground: %s %s", e->name, e->state == GR_WANT ? "no longer wanted" : game_wants ? "left to this game" : "dropped");
            e->state = GR_FREE;
            continue;
        }
        if (e->state == GR_WANT) {
            if (asked >= GROUND_ASK_MAX || (int)free_n - asked <= GROUND_FREE_KEEP) continue;
            if (e->island && ground_call(c, kGroundHas, scb, e->name, 2, 0) & 1) { e->state = GR_LOADED; continue; }   // the game's already
            ground_call(c, kGroundAsk, scb, e->name, 5, e->minus);
            asked++, e->state = GR_ASKED, __atomic_add_fetch(&g_st_ground_asked, 1, __ATOMIC_RELAXED);
            if (said < 400) said++, rt_log("ground: %s asked for (free entries %u)", e->name, free_n);
        } else if (check) {
            int has = (int)(ground_call(c, kGroundHas, scb, e->name, 2, 0) & 1);
            if (has && e->state == GR_ASKED) {
                e->state = GR_LOADED, __atomic_add_fetch(&g_st_ground_loaded, 1, __ATOMIC_RELAXED);
                if (said < 400) said++, rt_log("ground: %s loaded", e->name);
            } else if (!has && e->state == GR_LOADED) {   // gone (the game dropped an island this game's Link left): ask again
                e->state = GR_WANT;
                if (said < 400) said++, rt_log("ground: %s gone, asking again", e->name);
            }
        }
    }
}
