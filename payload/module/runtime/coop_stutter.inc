// Stutter report (Saito 2026-11-30): the U-023 play test stuttered whenever the players were apart (1% lows 15-20 fps, 80-116 frames a
// minute over 50 ms) and scripted runs with two or three games could not bring it back. So every co-op game watches its own frame
// times and, when it stutters, writes what it was doing, for the next play test to name the cause:
//   "stutter: minute ..."  once a minute: the baseline (slow frames, actors made, lines in by type, this code's own cost, ground,
//                          the others' distance and speed), so a stuttering minute can be compared with a smooth one;
//   "stutter: burst ..."   when 8+ frames in 2 s took over 33 ms (at most every 15 s): the same counts for those 2 s, the actors made
//                          by name (the top 8), and the slowest frame's split: co-op tick (coop_tick's own time) and the rest.
// Counts: actors made = every actor the game creates (coop_actor_created, the create job hook: the record streaming's re-makes
// show up here), lines in = co-op lines received by first letter (P/W players, y/z physics, O/U/R/J objects, b breaks, w things made,
// i items, ...), coop ms = wall time inside coop_tick. With TOTK_CORE_DIAG=1 the kernel's per-frame core waits and owners come too.
// TOTK_STUTTER_LOG=0 turns it off.

#define ST_WIN 120          // frames kept (2 s at 60 fps)
#define ST_SLOW_NS 33000000ull
#define ST_NAMES 24
static uint64_t g_st_ft[ST_WIN], g_st_coop[ST_WIN];   // frame wall times and coop_tick times, ns (the game thread)
static uint32_t g_st_pos;
static uint32_t g_st_made, g_st_lines[128], g_st_ground_asked, g_st_ground_loaded;   // atomics (any thread)
static struct { char n[40]; uint32_t c; } g_st_names[ST_NAMES];                   // actors made by name, under g_st_lock
static PlatMutex g_st_lock = PLAT_MUTEX_INIT;

static int st_on(void) {
    static int v = -1;
    if (v < 0) { const char *e = cfg_get("TOTK_STUTTER_LOG"); v = !(e && *e == '0'); }
    return v;
}
static void st_line(char first) { if ((unsigned char)first < 128) __atomic_add_fetch(&g_st_lines[(unsigned char)first], 1, __ATOMIC_RELAXED); }
static void st_made(uint64_t actor) {   // the create job hook (a worker thread)
    if (!st_on()) return;
    __atomic_add_fetch(&g_st_made, 1, __ATOMIC_RELAXED);
    char nm[48];
    if (!actor_name(actor, nm)) return;
    plat_mutex_lock(&g_st_lock);
    int i = 0, low = 0;
    for (; i < ST_NAMES && g_st_names[i].c && strncmp(g_st_names[i].n, nm, sizeof g_st_names[i].n - 1); i++)
        if (g_st_names[i].c < g_st_names[low].c) low = i;
    if (i == ST_NAMES) i = low, g_st_names[i].c = 0;   // full: the rarest name gives its place
    if (!g_st_names[i].c) snprintf(g_st_names[i].n, sizeof g_st_names[i].n, "%s", nm);
    g_st_names[i].c++;
    plat_mutex_unlock(&g_st_lock);
}

// The counts since the last take (a report or the minute line), as text.
typedef struct { uint32_t made, lines[128], asked, loaded; } StCounts;
static StCounts g_st_last;   // the counts at the last line (minute or burst): each line shows what came since
static void st_take(StCounts *since, char *out, size_t cap, int names) {
    StCounts now;
    now.made = __atomic_load_n(&g_st_made, __ATOMIC_RELAXED);
    for (int i = 0; i < 128; i++) now.lines[i] = __atomic_load_n(&g_st_lines[i], __ATOMIC_RELAXED);
    now.asked = __atomic_load_n(&g_st_ground_asked, __ATOMIC_RELAXED), now.loaded = __atomic_load_n(&g_st_ground_loaded, __ATOMIC_RELAXED);
    size_t n = (size_t)snprintf(out, cap, "actors made %u; lines in", now.made - since->made);
    for (int i = 33; i < 127 && n + 12 < cap; i++)
        if (now.lines[i] - since->lines[i]) n += (size_t)snprintf(out + n, cap - n, " %c%u", i, now.lines[i] - since->lines[i]);
    if (n + 40 < cap) n += (size_t)snprintf(out + n, cap - n, "; ground asked %u loaded %u", now.asked - since->asked, now.loaded - since->loaded);
    if (names) {   // the top 8 names made since the burst's window began (the table is cleared after each report)
        plat_mutex_lock(&g_st_lock);
        for (int k = 0; k < 8 && n + 50 < cap; k++) {
            int best = -1;
            for (int i = 0; i < ST_NAMES; i++)
                if (g_st_names[i].c && (best < 0 || g_st_names[i].c > g_st_names[best].c)) best = i;
            if (best < 0) break;
            n += (size_t)snprintf(out + n, cap - n, "%s %s x%u", k ? "," : "; made:", g_st_names[best].n, g_st_names[best].c);
            g_st_names[best].c = 0;
        }
        plat_mutex_unlock(&g_st_lock);
    }
    plat_mutex_lock(&g_st_lock);
    memset(g_st_names, 0, sizeof g_st_names);   // names count from the last line (minute or burst) on
    plat_mutex_unlock(&g_st_lock);
    *since = now;
}
static uint64_t centre_holder(void);
// The others' live-area centres (coop_peer.inc's slots 2..5 in the engine's holder): distance from this game's Link and speed.
static void st_peers(char *out, size_t cap) {
    static float last[4][3];
    static uint64_t last_ns;
    uint64_t h = centre_holder(), now = plat_now_ns(), pl = player_actor();
    float me[3] = {0, 0, 0};
    if (pl) rd(pl + POS_AT, me, 12);
    uint32_t flags = 0;
    size_t n = 0;
    out[0] = 0;
    if (h) rd(h + 0x98, &flags, 4);
    double dt = last_ns && now > last_ns ? (now - last_ns) / 1e9 : 0;
    for (int k = 0; k < 4 && h; k++) {
        float p[3];
        int s = 2 + k, idx = 2 * s + ((flags >> s) & 1);
        if (!rd(h + 8 + 12ull * idx, p, 12) || p[0] != p[0]) { last[k][0] = NAN; continue; }
        float dx = p[0] - me[0], dz = p[2] - me[2], sp = 0;
        if (dt > 0 && last[k][0] == last[k][0]) sp = sqrtf((p[0] - last[k][0]) * (p[0] - last[k][0]) + (p[2] - last[k][2]) * (p[2] - last[k][2])) / (float)dt;
        n += (size_t)snprintf(out + n, cap - n, " p%d %.0f m (%.1f m/s)", k, sqrtf(dx * dx + dz * dz), sp);
        memcpy(last[k], p, sizeof p);
        if (n + 32 > cap) break;
    }
    last_ns = now;
}

// TASK-132: the slowest run of each part of coop_tick since the last line (ns), so a line names what made a slow co-op tick.
enum { STP_PROGRESS, STP_WALK, STP_ITEMS, STP_BREAKS, STP_P2, STP_DEV2, STP_PEERS, STP_TRIG, STP_N };
static const char *const g_stp_name[STP_N] = {"progress", "enemy walk", "items", "breaks", "physics", "devices", "players", "triggers"};
static uint64_t g_stp_max[STP_N];
#define ST_PART(i, call) do { uint64_t st_t0_ = plat_now_ns(); call; uint64_t st_d_ = plat_now_ns() - st_t0_; \
                              if (st_d_ > g_stp_max[i]) g_stp_max[i] = st_d_; } while (0)
static void st_parts(char *out, size_t cap) {   // "enemy walk 0.4, physics 1.2 ms" (the parts over 0.1 ms), then cleared
    size_t n = 0;
    out[0] = 0;
    for (int i = 0; i < STP_N && n + 32 < cap; i++)
        if (g_stp_max[i] >= 100000) n += (size_t)snprintf(out + n, cap - n, "%s%s %.1f", n ? ", " : "", g_stp_name[i], g_stp_max[i] / 1e6);
    if (n && n + 4 < cap) snprintf(out + n, cap - n, " ms");
    memset(g_stp_max, 0, sizeof g_stp_max);
}
// TASK-132: the reads behind the co-op's walks since the last line: all guest reads (any thread), those that went through the
// kernel (not copied directly) and the slowest of those, the longest full actor walk, the owner table's entries in use (of 256).
static void st_reads(char *out, size_t cap) {
    uint64_t reads, slow, max_ns;
    plat_mem_read_stats(&reads, &slow, &max_ns, 1);
    snprintf(out, cap, "reads %llu (%llu via the kernel, slowest %.2f ms), longest actor walk %d, owner table %d of 256",
             (unsigned long long)reads, (unsigned long long)slow, max_ns / 1e6, g_walk_nodes_max, own_in_use());
    g_walk_nodes_max = 0;
}

// coop_tick's wrapper calls these around it (the game thread, once a frame).
static uint64_t g_st_tick_at;
static void st_frame(uint64_t coop_ns) {
    if (!st_on()) return;
    uint64_t now = plat_now_ns(), ft = g_st_tick_at ? now - g_st_tick_at : 0;
    g_st_tick_at = now;
    if (!ft || ft > 2000000000ull) return;   // the first frame, or a load / pause
    uint32_t p = g_st_pos++ % ST_WIN;
    g_st_ft[p] = ft, g_st_coop[p] = coop_ns;
    static uint64_t minute_at, burst_at;
    static uint32_t minute_slow, minute_frames;
    static uint64_t minute_coop_max;
    minute_frames++;
    if (ft > ST_SLOW_NS) minute_slow++;
    if (coop_ns > minute_coop_max) minute_coop_max = coop_ns;
    char cnt[900], peers[160], parts[200];
    if (!minute_at) minute_at = now;
    if (now - minute_at >= 60000000000ull) {
        st_take(&g_st_last, cnt, sizeof cnt, 0);
        st_peers(peers, sizeof peers);
        st_parts(parts, sizeof parts);
        char reads[200];
        st_reads(reads, sizeof reads);
        rt_log("stutter: minute: %u frames, %u over 33 ms, coop tick max %.1f ms (slowest parts: %s); %s; %s; others:%s", minute_frames,
               minute_slow, minute_coop_max / 1e6, parts[0] ? parts : "all under 0.1 ms", reads, cnt, peers[0] ? peers : " none");
        minute_at = now, minute_slow = minute_frames = 0, minute_coop_max = 0;
    }
    if (g_st_pos < ST_WIN || now - burst_at < 15000000000ull) return;
    int slow = 0, worst = 0;
    uint64_t span = 0, coop_sum = 0;
    for (int i = 0; i < ST_WIN; i++) {
        span += g_st_ft[i], coop_sum += g_st_coop[i];
        if (g_st_ft[i] > ST_SLOW_NS) slow++;
        if (g_st_ft[i] > g_st_ft[worst]) worst = i;
    }
    if (slow < 8) return;
    burst_at = now;
    st_take(&g_st_last, cnt, sizeof cnt, 1);
    st_peers(peers, sizeof peers);
    st_parts(parts, sizeof parts);
    rt_log("stutter: burst: %d of the last %d frames over 33 ms (%.1f s, worst %.1f ms, its coop tick %.1f ms; coop tick %.1f ms of "
           "the whole span; slowest parts since the last line: %s); since the last stutter line: %s; others:%s", slow, ST_WIN, span / 1e9,
           g_st_ft[worst] / 1e6, g_st_coop[worst] / 1e6, coop_sum / 1e6, parts[0] ? parts : "all under 0.1 ms", cnt, peers[0] ? peers : " none");
}
