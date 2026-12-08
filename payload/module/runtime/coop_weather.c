// The host's weather in the guest's game. 1.4.3. Engine facts (2026-11-23, confirmed by writing them: 0 clear, 2 rain, 3 heavy
// rain, 5 snow; docs/notes/engine-hooks.md "Weather"): the environment object [[main+0x395dc20]] holds the weather object at
// +0xd0: the climate Link is in (int, < 52) at +0x1f4, the array of climates at +0x220, 0x178 bytes each:
//   +0 pointer to its parameters, +8 int: its own index (0..51), then 3 days from +0xc, 0x78 bytes each: 6 ints, the weather
//   of the day's parts (which part is which hour isn't known), and 24 random floats.
// The game makes a day's forecast itself, from its own random numbers, so two games differ. The host sends what its climates
// hold; the guest writes it, and again when its own game has changed it.
// TASK-133 (docs/notes/engine-hooks.md "Weather the game shows"): the forecast alone is not what a game shows. Each frame the
// area weather update (0x22d964) asks main+0x22fed8(climate, climates+0x4c68, 0, T, Blood Moon factor) for the climate's target
// weather: the forecast of the 4-hour block, then day/night locks, then the sun-shower flag (climates+0x4c6c, set each daytime
// hour by a 5% lottery 0x22bb54 from the game's own random numbers: a clear forecast becomes 8, rain in sunshine, in the plain
// climates) and the Blood Moon's clear sky. So the reference sends that function's result for every climate ("K w" line) and
// the other games return the reference's result for the climate asked (coop_hooks.c host_weather_target): rain starts and stops
// with the reference's, whatever the lottery here says. What stays each game's own: which climate each area object is in (Link's
// place), the local overrides after it (dragons, magic, events in 0x22d964) and the cold places' rain-to-snow at queries.
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "coop_weather.h"
#include "host.h"
#include "platform/platform.h"

enum {
    kEnvRoot = 0x395dc20, ENV_WEATHER = 0xd0, W_CLIMATE = 0x1f4, W_CLIMATES = 0x220,
    NCLIMATE = 52, CLIMATE_SIZE = 0x178, CLIMATE_INDEX = 8, CLIMATE_DATA = 0xc, DATA_SIZE = 0x174 - 0xc,   // what is sent: the 3 days
    DAY_AT = 0xc, DAY_SIZE = 0x78, DAYS = 3, BLOCKS = 6, MAX_WEATHER = 15,
};
static const uint64_t kMain = 0x7000000000ull;
static uint8_t g_sent[NCLIMATE][DATA_SIZE];     // host
static int g_have_sent[NCLIMATE];
static uint8_t g_host[NCLIMATE][DATA_SIZE];     // guest
static volatile int g_have[NCLIMATE];
static PlatMutex g_lock = PLAT_MUTEX_INIT;
// TASK-133: each climate's target weather (main+0x22fed8's result; 0..10, -1 not known)
static int8_t g_tgt_mine[NCLIMATE];       // reference: this game's, last computed (coop_weather_targets_mine)
static int8_t g_tgt_sent[NCLIMATE];       // reference: what the last "K w" line said
static int g_tgt_have_mine, g_tgt_have_sent;
static int8_t g_tgt_ref[NCLIMATE];        // follower: the reference's, from its last "K w" line
static volatile int g_tgt_have;
static volatile int g_snap_gen;           // follower: counts the joins / reference changes whose targets are shown at once
static struct { uint64_t area; int gen; } g_snapped[8];   // the area objects set at once for which g_snap_gen (game thread)
static int8_t g_tgt_logged[NCLIMATE];     // follower: the last difference logged per climate (log on change only)
enum { SUN_SHOWER = 0x4c6c,   // byte after the 52 climates: the sun-shower flag (0x22bb54 sets it, 0x22fed8 reads it)
       AREA_CLIMATE = 0x1c, AREA_PREV = 0x2c, AREA_CUR = 0x30, AREA_BLEND = 0x34, MAX_TARGET = 10 };

static int rd(uint64_t a, void *out, size_t n) { return a && plat_mem_read(a, out, n); }
static int plausible(uint64_t p) { return p >= 0x10000000ull && p < RT_ADDRESS_LIMIT && !(p & 7); }

static uint64_t climates(int *now) {
    uint64_t a = 0, env = 0, w = 0, arr = 0;
    int32_t c = -1;
    if (!rd(kMain + kEnvRoot, &a, 8) || !plausible(a) || !rd(a, &env, 8) || !plausible(env) || !rd(env + ENV_WEATHER, &w, 8) ||
        !plausible(w) || !rd(w + W_CLIMATES, &arr, 8) || !plausible(arr) || !rd(w + W_CLIMATE, &c, 4))
        return 0;
    if (now) *now = c;
    return arr;
}

// The forecast's ints are small (seen: 0-3, 7, 10): anything else is not a forecast.
static int is_climate(uint64_t arr, int i) {
    int32_t v;
    return rd(arr + (uint64_t)i * CLIMATE_SIZE + CLIMATE_INDEX, &v, 4) && v == i;
}
static int sane(const uint8_t *d) {
    int32_t v;
    for (int day = 0; day < DAYS; day++)
        for (int b = 0; b < BLOCKS; b++) {
            memcpy(&v, d + DAY_AT - CLIMATE_DATA + day * DAY_SIZE + 4 * b, 4);
            if (v < 0 || v > MAX_WEATHER) return 0;
        }
    return 1;
}

size_t coop_weather_lines(char *out, size_t cap, int all) {
    uint64_t arr = climates(NULL);
    size_t len = 0;
    if (!arr) return 0;
    for (int i = 0; i < NCLIMATE; i++) {
        uint8_t d[DATA_SIZE];
        if (!is_climate(arr, i) || !rd(arr + (uint64_t)i * CLIMATE_SIZE + CLIMATE_DATA, d, sizeof d) || !sane(d)) continue;
        if (!all && g_have_sent[i] && !memcmp(d, g_sent[i], sizeof d)) continue;
        if (len + 2 * DATA_SIZE + 16 > cap) break;   // the rest next time
        len += (size_t)snprintf(out + len, cap - len, "K %d ", i);
        for (int k = 0; k < DATA_SIZE; k++) len += (size_t)snprintf(out + len, cap - len, "%02x", d[k]);
        out[len++] = '\n';
        memcpy(g_sent[i], d, sizeof d);
        g_have_sent[i] = 1;
    }
    // TASK-133: the target of every climate, when one changed (or all asked). "K w <52 bytes hex>": an older relay passes it on
    // (a K line from the reference) and an older game drops it (no climate number after the K).
    plat_mutex_lock(&g_lock);
    int8_t tg[NCLIMATE];
    int have = g_tgt_have_mine, send = have && (all || !g_tgt_have_sent || memcmp(g_tgt_mine, g_tgt_sent, sizeof tg));
    if (send) memcpy(tg, g_tgt_mine, sizeof tg);
    plat_mutex_unlock(&g_lock);
    if (send && len + 2 * NCLIMATE + 8 <= cap) {
        len += (size_t)snprintf(out + len, cap - len, "K w ");
        for (int i = 0; i < NCLIMATE; i++) len += (size_t)snprintf(out + len, cap - len, "%02x", (uint8_t)tg[i]);
        out[len++] = '\n';
        plat_mutex_lock(&g_lock);
        memcpy(g_tgt_sent, tg, sizeof tg), g_tgt_have_sent = 1;
        plat_mutex_unlock(&g_lock);
    }
    return len;
}

static int hexval(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; }

static void target_line(const char *s) {   // TASK-133: "K w <52 bytes hex>"
    int8_t t[NCLIMATE];
    for (int i = 0; i < NCLIMATE; i++, s += 2) {
        int a = hexval(s[0]), b = a < 0 ? -1 : hexval(s[1]);
        if (b < 0) return;
        t[i] = (int8_t)(a << 4 | b);
        if (t[i] < -1 || t[i] > MAX_TARGET) return;
    }
    plat_mutex_lock(&g_lock);
    int first = !g_tgt_have;
    memcpy(g_tgt_ref, t, sizeof t), g_tgt_have = 1;
    if (first) g_snap_gen++, memset(g_tgt_logged, -1, sizeof g_tgt_logged);   // the first after a join / reference change: at once
    plat_mutex_unlock(&g_lock);
    if (first) rt_log("coop: weather: the reference's shown weather is followed (targets of %d climates)", NCLIMATE);
}

void coop_weather_line(const char *line) {
    int i, at = 0;
    uint8_t d[DATA_SIZE];
    if (!strncmp(line, "K w ", 4)) { target_line(line + 4); return; }
    if (sscanf(line, "K %d %n", &i, &at) < 1 || !at || i < 0 || i >= NCLIMATE) return;
    const char *s = line + at;
    for (int k = 0; k < DATA_SIZE; k++, s += 2) {
        int a = hexval(s[0]), b = a < 0 ? -1 : hexval(s[1]);
        if (b < 0) return;
        d[k] = (uint8_t)(a << 4 | b);
    }
    if (!sane(d)) return;
    plat_mutex_lock(&g_lock);
    memcpy(g_host[i], d, sizeof d);
    g_have[i] = 1;
    plat_mutex_unlock(&g_lock);
}

void coop_weather_tick(double t) {
    static double next;
    if (t < next) return;
    next = t + 1;
    uint64_t arr = climates(NULL);
    if (!arr) return;
    int changed = 0;
    plat_mutex_lock(&g_lock);
    for (int i = 0; i < NCLIMATE; i++) {
        uint8_t d[DATA_SIZE];
        uint64_t a = arr + (uint64_t)i * CLIMATE_SIZE + CLIMATE_DATA;
        if (!g_have[i] || !is_climate(arr, i) || !rd(a, d, sizeof d) || !sane(d) || !memcmp(d, g_host[i], sizeof d)) continue;
        mem_thaw(a, sizeof d);
        memcpy((void *)(uintptr_t)a, g_host[i], sizeof d);
        changed++;
    }
    plat_mutex_unlock(&g_lock);
    if (changed) rt_log("coop: weather: %d climates set to the host's", changed);
}

void coop_weather_role(int ref) {
    plat_mutex_lock(&g_lock);
    memset((void *)g_have, 0, sizeof g_have);
    memset(g_have_sent, 0, sizeof g_have_sent);
    g_tgt_have = 0, g_tgt_have_sent = 0, g_tgt_have_mine = 0;   // TASK-133: the new reference's targets come with its next lines
    memset(g_tgt_logged, -1, sizeof g_tgt_logged);
    plat_mutex_unlock(&g_lock);
    rt_log("coop: weather: %s", ref ? "this game's is the world's now (the world reference)" : "the world reference's is followed");
}

void coop_weather_test(int value) {
    int c = -1;
    uint64_t arr = climates(&c);
    int32_t v = value;
    if (!arr || c < 0 || c >= NCLIMATE || !is_climate(arr, c)) return;
    if (value < 0) {   // TASK-133: the sun-shower flag (what the lottery 0x22bb54 sets), for this game's plain climates
        uint8_t on = 1;
        mem_thaw(arr + SUN_SHOWER, 1);
        memcpy((void *)(uintptr_t)(arr + SUN_SHOWER), &on, 1);
        rt_log("coop: test weather: sun shower on (Link's climate %d)", c);
        return;
    }
    uint64_t a = arr + (uint64_t)c * CLIMATE_SIZE;
    mem_thaw(a, CLIMATE_SIZE);
    for (int day = 0; day < DAYS; day++)
        for (int b = 0; b < BLOCKS; b++) memcpy((void *)(uintptr_t)(a + DAY_AT + (uint64_t)(day * DAY_SIZE + 4 * b)), &v, 4);
    rt_log("coop: test weather %d in climate %d", value, c);
}

// TASK-133: the reference's own targets, every climate, computed on the game thread (coop_hooks.c) at most twice a second.
int coop_weather_targets_due(void) {
    static uint64_t next;
    uint64_t now = plat_now_ms();
    if (now < next) return 0;
    next = now + 500;
    return 1;
}

uint64_t coop_weather_climate(int i) {   // the climate entry i (0 when there is none), for computing its target
    uint64_t arr = climates(NULL);
    return arr && i >= 0 && i < NCLIMATE && is_climate(arr, i) ? arr + (uint64_t)i * CLIMATE_SIZE : 0;
}

void coop_weather_targets_mine(const int8_t *t) {
    int8_t old[NCLIMATE];
    plat_mutex_lock(&g_lock);
    int had = g_tgt_have_mine;
    memcpy(old, g_tgt_mine, sizeof old);
    memcpy(g_tgt_mine, t, sizeof old), g_tgt_have_mine = 1;
    plat_mutex_unlock(&g_lock);
    if (!had) return;
    char buf[512];
    size_t n = 0;
    for (int i = 0; i < NCLIMATE && n + 24 < sizeof buf; i++)
        if (old[i] != t[i]) n += (size_t)snprintf(buf + n, sizeof buf - n, " %d:%d->%d", i, old[i], t[i]);
    if (n) rt_log("coop: weather: the reference's shown weather changed (climate:old->new):%s", buf);
}

// Follower: the weather main+0x22fed8 returns for this climate here (own) -> what this game shows: the reference's. At a join or
// a reference change the area object (x19 of 0x22d964) is set to it with the blend done, as the game's own immediate path
// (a load) does, so the sky is the reference's at once; later changes blend as the game's own do.
int coop_weather_target(uint64_t climate, int own, uint64_t area) {
    int32_t i = -1;
    if (!g_tgt_have || !rd(climate + CLIMATE_INDEX, &i, 4) || i < 0 || i >= NCLIMATE) return own;
    int ref = g_tgt_ref[i];
    if (ref < 0) return own;
    if (g_tgt_logged[i] != (int8_t)(ref != own ? ref : -2)) {
        g_tgt_logged[i] = (int8_t)(ref != own ? ref : -2);
        if (ref != own) rt_log("coop: weather: climate %d shows the reference's %d (this game's own would be %d)", i, ref, own);
        else rt_log("coop: weather: climate %d shows the reference's %d, the same as this game's own", i, ref);
    }
    int gen = g_snap_gen, k = 0, free_k = -1;
    for (; k < 8 && g_snapped[k].area != area; k++)
        if (free_k < 0 && (!g_snapped[k].area || g_snapped[k].gen != gen)) free_k = k;
    if (gen && plausible(area) && (k == 8 || g_snapped[k].gen != gen)) {   // this area object, once per join / reference change
        int32_t cur = -1, idx = -1;
        if (rd(area + AREA_CLIMATE, &idx, 4) && idx == i && rd(area + AREA_CUR, &cur, 4) && cur != ref) {
            float one = 1.0f;
            int32_t v = ref;
            mem_thaw(area + AREA_PREV, 12);
            memcpy((void *)(uintptr_t)(area + AREA_PREV), &v, 4);
            memcpy((void *)(uintptr_t)(area + AREA_CUR), &v, 4);
            memcpy((void *)(uintptr_t)(area + AREA_BLEND), &one, 4);
            rt_log("coop: weather: climate %d set to the reference's %d at once (was %d)", i, ref, cur);
        }
        if (k == 8) k = free_k >= 0 ? free_k : 0;
        g_snapped[k].area = area, g_snapped[k].gen = gen;
    }
    return ref;
}

void coop_weather_left(void) {   // TASK-133: out of the session: nothing of the last reference's is followed any more
    plat_mutex_lock(&g_lock);
    g_tgt_have = 0;
    memset((void *)g_have, 0, sizeof g_have);
    plat_mutex_unlock(&g_lock);
}
