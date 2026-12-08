// ---- TASK-169: single-player areas and carry Koroks (Saito + Saito's Claude, 2026-12-05). Included by coop.c after the map and
// ground lines (it uses g_peer_field, g_my_field, my_id). Notes: docs/notes/coop-solo-areas.md.
//
// Some places glitch too much with co-op physics on (Saito, 2026-12-05). They are listed as circles or boxes on the surface or in
// the Depths in the server's (or the hosting game's) solo-areas.txt, which the relay sends to every game ("a" lines, coop_relay.c
// solo_*): "a [" starts a new list, "a c <where> <x> <z> <radius> <ymin> <ymax> <name>" a circle, "a b <where> <x1> <z1> <x2> <z2>
// <ymin> <ymax> <name>" a box, "a ]" puts the new list in place. <where> = surface | depths. Games keep no list of their own, so
// every game of a session has the same one.
// Saito's rules:
//   - an area is ACTIVE while any player's Link is in it (this game's own, or another's from their P lines, on the same ground by
//     their f lines); a player who is in it counts until SOLO_EXIT_M past its edge (no flicker at the border); a player not heard
//     from for MAP_KNOWN_S no longer counts;
//   - while active, every physical thing in it (or within SOLO_MARGIN_M of it) is LOCAL in every game: physics sync v2 (y/w/z
//     lines, actor requests, the TASK-088 fallback), glue, the old object lines, shared items, breakables, devices, beaten enemies
//     and enemy hits. Progress, quests, chests, player figures and chat stay shared;
//   - a thing that becomes local while this game owns it stops where it is: one last "at rest" line (its copies stop there).
// Carry Koroks (Saito, same day): the carried Korok (KorokCarryPassenger_Pair, _Pair_BP) and every part of a build it is glued
// to are local everywhere, always: the Korok's own carry logic fought the synced copies.
// Off switch for A/B tests: TOTK_COOP_SOLO=0 (both rules).
#define SOLO_MAX 64
#define SOLO_MARGIN_M 5.0f   // things this near an active area count as in it (one push or Recall step across the edge)
#define SOLO_EXIT_M 5.0f     // a player inside counts until this far past the edge
#define SOLO_KOROK_BUILDS 16
typedef struct { int box, where; float a[4], ymin, ymax; char name[40]; } SoloArea;   // circle: a = x, z, r; box: x1, z1, x2, z2
static SoloArea g_solo[SOLO_MAX], g_solo_new[SOLO_MAX];   // in use (game thread reads) / being received (network thread)
static int g_nsolo, g_nsolo_new, g_solo_fresh;            // g_solo_lk
static PlatMutex g_solo_lk = PLAT_MUTEX_INIT;
static int g_solo_on_area[SOLO_MAX];       // the game thread: which areas are active now
static int g_solo_in[SOLO_MAX][COOP_PLAYERS];   // the game thread: player id counted in area i (for the exit margin)
static uint64_t g_solo_kb[SOLO_KOROK_BUILDS];   // the game thread: builds that hold a carry Korok (the last actor walk)
static int g_nsolo_kb;
static int g_solo_any;                          // the game thread: any area active (a cheap first test)

static int solo_enabled(void) {
    static int v = -1;
    if (v < 0) { const char *e = cfg_get("TOTK_COOP_SOLO"); v = !(e && *e == '0'); if (!v) rt_log("solo areas: off (TOTK_COOP_SOLO=0)"); }
    return v;
}
// TASK-170 (Saito 2026-12-05): shrine key crystals (FldObj_ZonauShrine_KeyCrystal*, the cutscene's Dm_ one) count the same:
// a synced crystal on another game's pedestal started the delivery scene there and pulled that player to the shrine.
static int solo_korok_name(const char *name) {
    return !strncmp(name, "KorokCarryPassenger_Pair", 24) || !strncmp(name, "FldObj_ZonauShrine_KeyCrystal", 29) ||
           !strncmp(name, "Dm_FldObj_ZonauShrine_KeyCrystal", 32);
}

// An "a" line from the relay (the network thread; in a hosting game the relay hands its own list in the same way).
static void solo_line(const char *line) {
    char op = 0, where[16] = "", name[40] = "-";
    float v[6];
    if (sscanf(line, "a %c", &op) != 1) return;
    plat_mutex_lock(&g_solo_lk);
    if (op == '[') g_nsolo_new = 0;
    else if (op == ']') {
        memcpy(g_solo, g_solo_new, sizeof g_solo[0] * (size_t)g_nsolo_new), g_nsolo = g_nsolo_new, g_solo_fresh = 1;
    } else if (g_nsolo_new < SOLO_MAX) {
        SoloArea *s = &g_solo_new[g_nsolo_new];
        memset(s, 0, sizeof *s);
        int ok = 0;
        if (op == 'c') ok = sscanf(line, "a c %15s %f %f %f %f %f %39s", where, &v[0], &v[1], &v[2], &v[4], &v[5], name) >= 6 && v[2] > 0;
        else if (op == 'b') ok = sscanf(line, "a b %15s %f %f %f %f %f %f %39s", where, &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], name) >= 7;
        if (ok) {
            s->box = op == 'b', s->where = !strcmp(where, "depths") ? 2 : 1;
            if (s->box) s->a[0] = fminf(v[0], v[2]), s->a[1] = fminf(v[1], v[3]), s->a[2] = fmaxf(v[0], v[2]), s->a[3] = fmaxf(v[1], v[3]);
            else s->a[0] = v[0], s->a[1] = v[1], s->a[2] = v[2];
            s->ymin = v[4], s->ymax = v[5];
            snprintf(s->name, sizeof s->name, "%s", name);
            g_nsolo_new++;
        }
    }
    plat_mutex_unlock(&g_solo_lk);
}

// Is p (on ground field 1/2) in area s, grown by m metres?
static int solo_in(const SoloArea *s, int field, const float p[3], float m) {
    if (field != s->where || p[1] < s->ymin - m || p[1] > s->ymax + m) return 0;
    if (s->box) return p[0] >= s->a[0] - m && p[0] <= s->a[2] + m && p[2] >= s->a[1] - m && p[2] <= s->a[3] + m;
    float dx = p[0] - s->a[0], dz = p[2] - s->a[1], r = s->a[2] + m;
    return dx * dx + dz * dz <= r * r;
}

typedef struct { uint64_t kb[SOLO_KOROK_BUILDS]; int n, loose; } SoloKorokWalk;
static int solo_korok_cb(uint64_t a, const char *name, void *ctx) {
    SoloKorokWalk *w = ctx;
    if (!solo_korok_name(name)) return 0;
    uint64_t b = actor_build(a);
    if (!b) { w->loose++; return 0; }
    for (int i = 0; i < w->n; i++) if (w->kb[i] == b) return 0;
    if (w->n < SOLO_KOROK_BUILDS) w->kb[w->n++] = b;
    return 0;
}

// The game thread, every frame (coop_tick_body, before the senders): the list, which areas are active, the carry-Korok builds.
static void solo_tick(double t) {
    if (!solo_enabled()) return;
    plat_mutex_lock(&g_solo_lk);
    int fresh = g_solo_fresh;
    g_solo_fresh = 0;
    plat_mutex_unlock(&g_solo_lk);
    if (fresh) {   // a new list: every area starts inactive (the next lines below turn the right ones on again)
        memset(g_solo_on_area, 0, sizeof g_solo_on_area), memset(g_solo_in, 0, sizeof g_solo_in);
        char names[400] = "";
        size_t len = 0;
        for (int i = 0; i < g_nsolo && len + 48 < sizeof names; i++)
            len += (size_t)snprintf(names + len, sizeof names - len, "%s%s", i ? ", " : "", g_solo[i].name);
        rt_log("solo areas: %d from the %s (%s)", g_nsolo, g_role == 1 ? "hosting game" : "server", g_nsolo ? names : "none");
    }
    static double next_walk;
    if (t >= next_walk) {   // the carry Koroks' builds, 4 times a second (a build changes only by the player's glue)
        next_walk = t + 0.25;
        SoloKorokWalk w = {{0}, 0, 0};
        each_actor(solo_korok_cb, &w);
        for (int i = 0; i < w.n; i++) {
            int was = 0;
            for (int j = 0; j < g_nsolo_kb; j++) was |= g_solo_kb[j] == w.kb[i];
            if (!was) rt_log("solo areas: a carry Korok or key crystal is in build %#llx: the whole build is local (TASK-169)", (unsigned long long)w.kb[i]);
        }
        memcpy(g_solo_kb, w.kb, sizeof w.kb), g_nsolo_kb = w.n;
    }
    // the players: this game's Link on its own ground; the others from their P lines on the ground their f lines say
    float pos[COOP_PLAYERS][3];
    int field[COOP_PLAYERS], me = my_id();
    memset(field, 0, sizeof field);
    int mf = __atomic_load_n(&g_my_field, __ATOMIC_RELAXED);
    if (mf > 0 && game_player_pos(pos[me])) field[me] = mf;
    static struct { float p[3]; double at; } last[COOP_PLAYERS];   // a player's last pose (lines stop in menus: kept MAP_KNOWN_S)
    plat_mutex_lock(&g_lock);
    for (int id = 0; id < COOP_PLAYERS; id++)
        if (id != me && g_peer_field[id].at && t - g_peer_field[id].at < MAP_KNOWN_S) field[id] = g_peer_field[id].field;
    plat_mutex_unlock(&g_lock);
    for (int id = 0; id < COOP_PLAYERS; id++) {
        if (id == me || !field[id]) continue;
        char nm[COOP_NAME], anim[64];
        float rot[4], fr;
        if (coop_player_peer(id, nm, pos[id], rot, anim, &fr)) memcpy(last[id].p, pos[id], 12), last[id].at = t;
        else if (last[id].at && t - last[id].at < MAP_KNOWN_S) memcpy(pos[id], last[id].p, 12);
        else field[id] = 0;
    }
    g_solo_any = 0;
    for (int i = 0; i < g_nsolo; i++) {
        int on = 0;
        for (int id = 0; id < COOP_PLAYERS; id++) {
            int in = field[id] && solo_in(&g_solo[i], field[id], pos[id], g_solo_in[i][id] ? SOLO_EXIT_M : 0.0f);
            if (in != g_solo_in[i][id]) {
                if (id == me) rt_log("solo areas: this game's Link %s area '%s'", in ? "entered" : "left", g_solo[i].name);
                else rt_log("solo areas: player %d %s area '%s'", id, in ? "entered" : "left", g_solo[i].name);
            }
            g_solo_in[i][id] = in;
            on |= in;
        }
        if (on != g_solo_on_area[i])
            rt_log("solo areas: '%s' %s", g_solo[i].name, on ? "ACTIVE (a player is in it): things in it are local in every game" : "inactive: synced again");
        g_solo_on_area[i] = on, g_solo_any |= on;
    }
}

// The area index a position on this game's ground is local in (an active area, with the margin), -1 none. The game thread.
static int solo_pos(const float p[3]) {
    if (!g_solo_any) return -1;
    int mf = __atomic_load_n(&g_my_field, __ATOMIC_RELAXED);
    for (int i = 0; i < g_nsolo; i++)
        if (g_solo_on_area[i] && solo_in(&g_solo[i], mf, p, SOLO_MARGIN_M)) return i;
    return -1;
}
// Is this actor local here (a carry Korok, a part of a build with one, or in an active area)? The game thread. why: for the log.
// Logs once per thing and reason (the last 64 things).
static int solo_actor_why(uint64_t a, const char *what) {
    if (!a || !solo_enabled()) return 0;
    char nm[48] = "";
    float p[3];
    int r = 0, area = -1;
    actor_name(a, nm);
    if (solo_korok_name(nm)) r = 1;
    else if (g_nsolo_kb) {
        uint64_t b = actor_build(a);
        for (int i = 0; b && i < g_nsolo_kb; i++) if (g_solo_kb[i] == b) r = 2;
    }
    if (!r && g_solo_any && rd(a + POS_AT, p, 12) && (area = solo_pos(p)) >= 0) r = 3;
    if (r) {
        static struct { uint64_t a; int r; } said[64];
        static int next;
        int k = 0;
        while (k < 64 && !(said[k].a == a && said[k].r == r)) k++;
        if (k == 64) {
            said[next].a = a, said[next].r = r, next = (next + 1) % 64;
            rt_log("solo areas: %s %s kept local (%s): %s", nm[0] ? nm : "?", what ? what : "",
                   r == 1 ? "a carry Korok or key crystal" : r == 2 ? "in a carry Korok's or key crystal's build" : g_solo[area].name, "not sent / not taken from others");
        }
    }
    return r;
}

// Keys (placements / run-time keys) found local here: other games' lines for them are dropped as they come (the network threads),
// so a follow is not started again every frame. Kept SOLO_KEY_S after the last line or check.
#define SOLO_KEYS 128
#define SOLO_KEY_S 2.0
static struct { uint64_t k; double until; } g_solo_keys[SOLO_KEYS];   // g_lock
static double solo_now(void) { return (double)plat_now_ns() / 1e9; }
static void solo_key_mark_locked(uint64_t k) {
    if (!k) return;
    double t = solo_now();
    int fr = -1;
    for (int i = 0; i < SOLO_KEYS; i++) {
        if (g_solo_keys[i].k == k) { g_solo_keys[i].until = t + SOLO_KEY_S; return; }
        if (fr < 0 && g_solo_keys[i].until < t) fr = i;
    }
    if (fr >= 0) g_solo_keys[fr].k = k, g_solo_keys[fr].until = t + SOLO_KEY_S;
}
static void solo_key_mark(uint64_t k) { plat_mutex_lock(&g_lock); solo_key_mark_locked(k); plat_mutex_unlock(&g_lock); }
static int solo_key_skip_locked(uint64_t k) {   // a line for k: drop it? (refreshes the key)
    if (!k) return 0;
    double t = solo_now();
    for (int i = 0; i < SOLO_KEYS; i++)
        if (g_solo_keys[i].k == k && g_solo_keys[i].until >= t) { g_solo_keys[i].until = t + SOLO_KEY_S; return 1; }
    return 0;
}
