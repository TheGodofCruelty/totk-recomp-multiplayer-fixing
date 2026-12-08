// The co-op relay (TASK-116; coop_relay.h): connections, version check, player ids and the routing of every line, the
// same in a hosting game and in the stand-alone server. Moved out of coop.c (guest_conn, host_accept, broadcast,
// broadcast_objects, hit_to_guest, outbox_put of rc1 317e977) without changing what goes where:
//   - one thread per player reads its lines and sends it what waits in its outbox (OUTBOX bytes; more is dropped and
//     counted, as before);
//   - the routed line types (ROUTED) go on to every other player as they came; object/map lines (O U R B J i) only to
//     players in the line's map or whose map isn't known (TASK-019); a B (map) or f (ground) line goes nowhere unless it
//     is about the sender's own id;
//   - an H line (a hit on an enemy, TASK-047) goes to the enemy's owner only; owner 0 is the hosting game's;
//   - each routed line is then handed to the hosting game (hooks.line), which is what the host did with it before;
//   - TASK-117: the world reference (coop_relay.h): C and K lines only from it, to everyone else; r lines (rests) only to it;
//     a "c" line names it to everyone at each join and leave. A server names the oldest version-checked player.
//   - TASK-118 (a server only): the catch-up cache: the progress a joiner needs, kept from every player's lines, given to each
//     joiner before its "G!" (see "the catch-up cache" below). A hosting game sends its own snapshot, as before.
// Plain POSIX: the stand-alone server (coop_server.c) links this file and nothing else of the runtime.
#include "coop_relay.h"

#include "coop_net.h"   // TASK-150: sockets, locks, threads on Linux and Windows

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <dirent.h>
#include <time.h>

// The shared-progress flag table (kSharedFlags: which flag is Step_<quest>), for the server's quest-reward gate below. Its
// other tables are not used here.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-const-variable"
#include "coop_shared_flags.h"
#include "coop_break_reset.h"   // TASK-171: which staying breaks come back at a Blood Moon
#pragma GCC diagnostic pop
#define QUEST_COMPLETE 0x4c0a63f4u   // murmur3("Complete"): a quest's last step (as coop_progress.c)

enum {
    MAX_CONNS = 8,          // array size; relay_init's max_conns (3 or 4) is the limit
    OUTBOX = 1 << 20,       // what may wait for one player (TASK-118: 1 MiB, a whole catch-up of ~300 KB in one go; was 256 KiB)
    IN_BUF = 65536, LINE_MAX_ = 8192,
};
#define MAP_KNOWN_S 10.0    // a player's map is taken as known this long after its last B line (coop.c's MAP_KNOWN_S)
#define ROUTED "PWGAMOSUQRVNBDJEFLTibyzwgvfq"   // the line types passed on (the host's list in rc1 317e977; q: TASK-121)
#define OBJECT_LINES "OURBJi"                  // of those, the ones that go only to players in the line's map

typedef struct {
    coop_sock fd;
    int id;
    volatile int live;
    volatile int kick;      // TASK-150: kick_all; its thread ends at the next 10 ms poll (Winsock's shutdown need not wake a poll)
    coop_mutex lk;
    char *out;
    size_t nout;
    unsigned dropped;
    char map[64];           // its map from its own B lines (under g_maplk)
    double map_at;
    char held[64];          // the map whose object lines it was last held back from (one log line per change; g_maplk)
    // for the status port (server window, TASK-116), under g_maplk: from its own W lines and the socket
    char name[32], chr[32], addr[48];
    long long since;        // when it connected (Unix seconds)
    // TASK-117 (under g_maplk): its version line came (only then may it be the reference), and in which order (the oldest
    // player is the one with the lowest number; seconds would tie)
    int ok;
    unsigned long long seq;
    int psync;              // TASK-118 (under g_cachelk): it has its catch-up ("G!"): progress lines go to it live from now on
} Conn;

static RelayHooks g_h;
static Conn g_conn[MAX_CONNS];
static int g_first_id = 1, g_max = 3, g_hit_max = 1000000, g_send_all;
static coop_mutex g_maplk = COOP_MUTEX_INIT;
// the last joins, leaves and refusals, for the status port (g_maplk)
enum { EVENTS = 20 };
static struct { long long at; char text[160]; } g_ev[EVENTS];
static int g_nev;
static long long g_started;
// TASK-117 (under g_maplk): the world reference (-1 none), whether the hosting game is it for good, the last Blood Moon count
// and rest number its C lines carried (what a new reference carries on from), and the join order counter
static int g_ref = -1, g_ref_host;
static int g_ref_bm, g_ref_gen;
static void cache_blood_moon(int count);   // TASK-118
static int cache_init(int on);
static unsigned long long g_seq;

static void event(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void event(const char *fmt, ...) {
    char m[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(m, sizeof m, fmt, ap);
    va_end(ap);
    g_h.log("%s", m);
    coop_mutex_lock(&g_maplk);
    int k = g_nev++ % EVENTS;
    g_ev[k].at = (long long)time(NULL);
    snprintf(g_ev[k].text, sizeof g_ev[k].text, "%s", m + (strncmp(m, "coop: ", 6) ? 0 : 6));
    coop_mutex_unlock(&g_maplk);
}

static double mono_s(void) { return coop_mono_s(); }

static int send_text(coop_sock fd, const char *s) {
    size_t n = strlen(s);
    while (n) {
        coop_ssize k = coop_send(fd, s, n);
        if (k <= 0) return 0;
        s += k, n -= (size_t)k;
    }
    return 1;
}

static int spawn(void (*fn)(void *), void *arg, const char *name) {
    if (g_h.spawn) return g_h.spawn(fn, arg, name);
    return coop_thread_detached(fn, arg);   // the server: a plain detached thread
}

int relay_init(const RelayHooks *hooks, int first_id, int max_conns, int hit_max, int map_send_all, int ref) {
    g_h = *hooks;
    g_ref_host = ref == RELAY_HOST_REF, g_ref = g_ref_host ? 0 : -1, g_ref_bm = g_ref_gen = 0;
    if (!cache_init(!g_ref_host)) return 0;   // TASK-118: a server keeps the catch-up
    g_first_id = first_id, g_max = max_conns < 1 ? 1 : max_conns > MAX_CONNS ? MAX_CONNS : max_conns;
    g_hit_max = hit_max, g_send_all = map_send_all;
    g_started = (long long)time(NULL);
    for (int i = 0; i < g_max; i++)
        if (!g_conn[i].out) {
            coop_mutex_init(&g_conn[i].lk);
            if (!(g_conn[i].out = malloc(OUTBOX))) return 0;
        }
    return 1;
}

int relay_max_conns(void) { return g_max; }

int relay_ref(void) {
    coop_mutex_lock(&g_maplk);
    int r = g_ref;
    coop_mutex_unlock(&g_maplk);
    return r;
}

int relay_live(int id) {
    for (int i = 0; i < g_max; i++)
        if (g_conn[i].live && g_conn[i].id == id) return 1;
    return 0;
}

int relay_count(void) {
    int n = 0;
    for (int i = 0; i < g_max; i++) n += g_conn[i].live != 0;
    return n;
}

static void put(Conn *c, const char *s, size_t n) {
    coop_mutex_lock(&c->lk);
    if (c->live && c->out && c->nout + n <= OUTBOX) memcpy(c->out + c->nout, s, n), c->nout += n;
    else if (c->live) c->dropped++;
    coop_mutex_unlock(&c->lk);
}

void relay_to(int id, const char *s, size_t n) {
    for (int i = 0; i < g_max; i++)
        if (g_conn[i].live && g_conn[i].id == id) { put(&g_conn[i], s, n); return; }
}

void relay_broadcast(const char *s, size_t n, int except_id) {
    if (!n) return;
    for (int i = 0; i < g_max; i++)
        if (g_conn[i].live && g_conn[i].id != except_id) put(&g_conn[i], s, n);
}

// The map a line is about: its "@<map>" field ("" none).
static void line_map(const char *line, size_t len, char out[64]) {
    out[0] = 0;
    const char *at = memchr(line, '@', len);
    if (!at) return;
    size_t n = 0;
    for (at++; at < line + len && *at != '\n' && *at != ' ' && n < 63; at++) out[n++] = *at;
    out[n] = 0;
}

// s holds whole lines; the buffer is this call's own (filled lines go to the outbox whenever it is full).
void relay_broadcast_objects(const char *s, size_t n, int except_id) {
    if (!n) return;
    char buf[4096];
    double t = mono_s();
    for (int i = 0; i < g_max; i++) {
        Conn *c = &g_conn[i];
        if (!c->live || c->id == except_id) continue;
        char cm[64];
        coop_mutex_lock(&g_maplk);
        snprintf(cm, sizeof cm, "%s", c->map[0] && t - c->map_at < MAP_KNOWN_S ? c->map : "");
        coop_mutex_unlock(&g_maplk);
        size_t m = 0;
        for (const char *l = s, *e; l < s + n; l = e) {
            e = memchr(l, '\n', (size_t)(s + n - l));
            e = e ? e + 1 : s + n;
            char lm[64];
            line_map(l, (size_t)(e - l), lm);
            int pass = *l == 'B' || !cm[0] || !lm[0] || !strcmp(cm, lm) || g_send_all, say = 0;
            if (!pass) {
                coop_mutex_lock(&g_maplk);
                if (strcmp(c->held, lm)) snprintf(c->held, sizeof c->held, "%s", lm), say = 1;
                coop_mutex_unlock(&g_maplk);
            }
            if (say) g_h.log("coop: objects: player %d is in map '%s': objects from '%s' are not sent to it", c->id, cm, lm);
            if (!pass) continue;
            size_t ln = (size_t)(e - l);
            if (m + ln > sizeof buf) put(c, buf, m), m = 0;   // full: what it holds goes now
            if (ln > sizeof buf) put(c, l, ln);               // a line longer than the buffer: on its own
            else memcpy(buf + m, l, ln), m += ln;
        }
        if (m) put(c, buf, m);
    }
}

// TASK-117: name the reference again if there is none (under g_maplk): the version-checked player that joined first. A
// hosting game is the reference itself for the whole session. With nobody left the counts start again at 0.
static void elect_locked(void) {
    if (g_ref_host) { g_ref = 0; return; }
    if (g_ref >= 0) return;
    Conn *best = NULL;
    for (int i = 0; i < g_max; i++)
        if (g_conn[i].live && g_conn[i].ok && (!best || g_conn[i].seq < best->seq)) best = &g_conn[i];
    if (best) g_ref = best->id;
    else g_ref_bm = g_ref_gen = 0;   // nobody left: the next player starts a fresh session (TASK-109: nothing carried over)
}

// TASK-142: the players in the session (under g_maplk): the version-checked ones, and a hosting game itself (player 0).
static int players_locked(void) {
    int n = g_ref_host;
    for (int i = 0; i < g_max; i++) n += g_conn[i].live && g_conn[i].ok;
    return n;
}
int relay_players(void) {
    coop_mutex_lock(&g_maplk);
    int n = players_locked();
    coop_mutex_unlock(&g_maplk);
    return n;
}

// ---- TASK-169: the single-player areas (Saito, 2026-12-05). A hand-edited text file next to the world (the server: <state dir>/
// solo-areas.txt; a hosting game: TOTK_COOP_SOLO_FILE or coop-solo-areas.txt in its folder), one area a line, '#' starts a comment:
//   circle <surface|depths> <x> <z> <radius> [<ymin> <ymax>] [<name>]
//   box    <surface|depths> <x1> <z1> <x2> <z2> [<ymin> <ymax>] [<name>]
// Read at start and again whenever it changes (checked every SOLO_CHECK_MS), and sent whole ("a [", one "a c"/"a b" line an area,
// "a ]") to every player at its join and to everyone on each change; a hosting game gets the same lines through RelayHooks.line.
// The games decide from it (coop_solo.inc); nothing else here changes. A bad line is skipped and logged.
#define SOLO_CHECK_MS 2000
#define SOLO_TEXT 16384
static char g_solo_path[512];
static char g_solo_text[SOLO_TEXT];   // the lines as sent (g_sololk)
static size_t g_nsolo_text;
static coop_mutex g_sololk = COOP_MUTEX_INIT;

static int solo_num(const char *s, float *v) {
    char *end;
    *v = strtof(s, &end);
    return end != s && !*end;
}
// The file as "a" lines into out; returns the number of areas, -1 when there is no file.
static int solo_parse(FILE *f, char *out, size_t cap, size_t *len) {
    char ln[256];
    int n = 0, no = 0;
    *len = (size_t)snprintf(out, cap, "a [\n");
    while (fgets(ln, sizeof ln, f)) {
        no++;
        char *h = strchr(ln, '#');
        if (h) *h = 0;
        char *tok[12];
        int nt = 0;
        for (char *t = strtok(ln, " \t\r\n"); t && nt < 12; t = strtok(NULL, " \t\r\n")) tok[nt++] = t;
        if (!nt) continue;
        int box = !strcmp(tok[0], "box"), need = box ? 4 : 3;
        float v[6] = {0, 0, 0, 0, -10000.0f, 10000.0f};
        const char *name = NULL;
        int nn = 0, ok = (box || !strcmp(tok[0], "circle")) && nt >= 2 + need && (!strcmp(tok[1], "surface") || !strcmp(tok[1], "depths"));
        for (int i = 2; ok && i < nt; i++) {
            float x;
            if (nn < need + 2 && solo_num(tok[i], &x)) { if (nn < need) v[nn] = x; else v[4 + nn - need] = x; nn++; }
            else if (i == nt - 1) name = tok[i];
            else ok = 0;
        }
        if (ok && (nn != need && nn != need + 2)) ok = 0;
        if (ok && !box && !(v[2] > 0)) ok = 0;
        if (!ok) { g_h.log("coop: solo areas: line %d skipped (not \"circle|box surface|depths numbers [name]\")", no); continue; }
        char nm[40];
        snprintf(nm, sizeof nm, "%s", name ? name : "");
        if (!nm[0]) snprintf(nm, sizeof nm, "line%d", no);
        if (*len + 160 >= cap) { g_h.log("coop: solo areas: too many, the rest skipped (from line %d)", no); break; }
        if (box) *len += (size_t)snprintf(out + *len, cap - *len, "a b %s %.2f %.2f %.2f %.2f %.2f %.2f %s\n", tok[1], v[0], v[1], v[2], v[3], v[4], v[5], nm);
        else *len += (size_t)snprintf(out + *len, cap - *len, "a c %s %.2f %.2f %.2f %.2f %.2f %s\n", tok[1], v[0], v[1], v[2], v[4], v[5], nm);
        n++;
    }
    *len += (size_t)snprintf(out + *len, cap - *len, "a ]\n");
    return n;
}
static void solo_hand_host(const char *text, size_t n) {   // a hosting game: its own copy, line by line
    if (!g_h.line) return;
    char ln[256];
    for (const char *s = text, *e; s < text + n && (e = memchr(s, '\n', (size_t)(text + n - s))); s = e + 1) {
        size_t k = (size_t)(e - s) < sizeof ln - 1 ? (size_t)(e - s) : sizeof ln - 1;
        memcpy(ln, s, k), ln[k] = 0;
        g_h.line(0, ln, k);
    }
}
static void solo_load(int force) {
    static long long mtime = -1, size = -1;
    struct stat st;
    long long m = -2, z = -2;
    if (!stat(g_solo_path, &st)) m = (long long)st.st_mtime, z = (long long)st.st_size;
    if (!force && m == mtime && z == size) return;
    mtime = m, size = z;
    static char text[SOLO_TEXT];
    size_t len = 0;
    int n = 0;
    FILE *f = m == -2 ? NULL : fopen(g_solo_path, "r");
    if (f) n = solo_parse(f, text, sizeof text, &len), fclose(f);
    else len = (size_t)snprintf(text, sizeof text, "a [\na ]\n");
    coop_mutex_lock(&g_sololk);
    size_t keep = n ? len : 0;   // no areas: nothing for a joiner (a change to none is still sent to everyone below)
    int same = keep == g_nsolo_text && !memcmp(text, g_solo_text, keep);
    memcpy(g_solo_text, text, keep), g_nsolo_text = keep;
    coop_mutex_unlock(&g_sololk);
    if (same && !force) return;
    if (force && !n) return;   // the first read found none: nothing to say
    g_h.log("coop: solo areas: %d from %s%s", n, g_solo_path, f ? "" : " (no file: none)");
    relay_broadcast(text, len, -1);
    solo_hand_host(text, len);
}
static void solo_join(int id) {   // a version-checked player joined: the list
    char text[SOLO_TEXT];
    coop_mutex_lock(&g_sololk);
    size_t n = g_nsolo_text;
    memcpy(text, g_solo_text, n);
    coop_mutex_unlock(&g_sololk);
    if (n) relay_to(id, text, n);
}
static void solo_watch(void *arg) {
    (void)arg;
    for (;;) coop_sleep_ms(SOLO_CHECK_MS), solo_load(0);
}
int relay_solo_file(const char *path) {
    if (!path || !*path || g_solo_path[0]) return 0;
    snprintf(g_solo_path, sizeof g_solo_path, "%s", path);
    solo_load(1);
    return spawn(solo_watch, NULL, "coop solo areas");
}

// TASK-117: the "c" line (coop_relay.h) to one player (to_id) or to everyone (-1). TASK-142: with the players in the session.
static void announce_ref(int to_id) {
    char m[64];
    coop_mutex_lock(&g_maplk);
    int n = snprintf(m, sizeof m, "c %d %d %d %d\n", g_ref, g_ref_bm, g_ref_gen, players_locked());
    coop_mutex_unlock(&g_maplk);
    if (to_id >= 0) relay_to(to_id, m, (size_t)n);
    else relay_broadcast(m, (size_t)n, -1);
}

// ---- TASK-118: the catch-up cache (a server only: with a hosting game the host's game sends its own snapshot, as before)
// What a hosting game gives a joining guest (coop_progress.c's snapshot, the Will chests, its abilities and story items, map
// stamps and pins; coop.c's beaten placed enemies and staying/keyless breaks), the server keeps from the lines every player
// sends, and gives each joiner before "G!"; from then on the joiner gets those lines live. Rules, as the games apply the
// same lines live:
//   G <hash> <value>                 the last value wins (a game writes every live G line it gets)
//   S <item> <n> <chest>             one per chest (the Sage's Wills, TASK-095)
//   A <item>                         one per name (abilities and story items: only ever added)
//   M + <layer> <type> <x> <z> / M - <type> <x> <z>   one per stamp (type and place, as the games match them); "-" drops it
//   Q <slot> ... / Q <slot> -        one per pin slot; "-" drops it
//   D <placement>                    the beaten list (one per enemy): kept in a file (relay_cache_file), emptied by a Blood Moon
//   b <ph> <reason> p [<type>]       a staying break, one per placement; <type> its key's reset type (TASK-171): one that comes
//                                    back (coop_break_reset.h: ore deposits) is dropped at a Blood Moon; "b r <ph>" drops one
//   b k <ph> ... / b g <ph>          a keyless break, one per placement; "b g" drops it; emptied by a Blood Moon
//   q <quest> <src> <kind> <name> <n>   a quest's reward (TASK-121), one per line: a joiner pays what it didn't finish itself
// The first player on an empty server has nobody to catch up from: the relay asks it for its own snapshot ("G?"), as a host
// sends one, and takes its lines into the cache; at its "G!" every waiting joiner gets the cache. When it leaves before that,
// the next waiting one is asked. With nobody left the session's cache is forgotten (TASK-109: a fresh session starts from the
// next first player's save), except the beaten list (Saito, 2026-12-01: kept until a Blood Moon, also across a restart).
// Saito, 2026-12-01 later (TASK-120 test: a progress player joins and leaves, then a fresh game joins and should get it all):
// the server KEEPS the catch-up with nobody on (the above "forgotten" is gone), and in its state folder (relay_world_file:
// catchup.txt, written when it changed, at most every WORLD_SAVE_S, when the last player leaves and when the server stops),
// read back at start. The server's world is the progress of everyone who played on it; to start a world from scratch, stop
// the service and delete the file.
enum { G_MAX = 32768, G_SLOTS = 1 << 16, SET_LINE = 120 };
typedef struct { unsigned long long key; char line[SET_LINE]; } SetEnt;
typedef struct { SetEnt *e; int n, max; unsigned dropped; } LineSet;
static coop_mutex g_cachelk = COOP_MUTEX_INIT;
static int g_cache_on;                          // a server (set by relay_init)
static uint32_t *g_gk, *g_gslot;                // the G values: hashes in the order first seen, a hash index (1 + place)
static int32_t *g_gv;
static int g_ng;
static LineSet g_will, g_items, g_stamps, g_pins, g_dead, g_bstay, g_bkey, g_qrew;
// Quest-reward gate (hotfix 2026-12-01, Saito: "2 sages" after every server reset). Each game keeps its reward lines in its
// profile's ledger (coop_rewards.c) across sessions and worlds and sends them all at every join, so a reset world got the
// old world's rewards back (the Zora and Rito sage items, for quests nobody had done in it). A "q" line of a quest with a
// Step_ flag is therefore held here until that quest is Complete in this server's world (a G line); only then is it kept
// and passed on. Held lines are memory only and go with a reset. A quest without a Step_ flag passes as before.
static LineSet g_qwait;
// TASK-128: the world's id (random, never 0). Saved in the catch-up file and in every backup as a "~world <id>" line, given
// to every joining game before its catch-up (the game's reward ledger of another world drops its old lines), new on a
// reset; a rollback brings back that backup's id (a backup from before TASK-128 has none: it gets a new one).
static uint32_t g_world_id;
static int g_seeded, g_seeder = -1;             // the cache holds a whole snapshot; the player asked for one (-1 none)
static char g_dead_path[512];
static char g_world_path[512];                  // the catch-up's file ("" none: memory only, until the server stops)
static int g_world_dirty;                       // changed since it was written (g_cachelk)
#define WORLD_SAVE_S 30

static uint32_t new_world_id(void) {   // random, never 0
    uint32_t id = 0;
    if (!coop_random(&id, sizeof id)) id = (uint32_t)time(NULL) * 2654435761u ^ (uint32_t)coop_pid();
    return id ? id : 1;
}

static int set_init(LineSet *s, int max);
static int cache_init(int on) {   // relay_init: on = a server
    g_cache_on = on;
    if (!on || g_gk) return 1;
    g_world_id = new_world_id();   // memory only until relay_world_file reads the world's own (or saves this one)
    g_gk = calloc(G_MAX, sizeof *g_gk), g_gv = calloc(G_MAX, sizeof *g_gv), g_gslot = calloc(G_SLOTS, sizeof *g_gslot);
    return g_gk && g_gv && g_gslot && set_init(&g_will, 64) && set_init(&g_items, 512) && set_init(&g_stamps, 600) &&
           set_init(&g_pins, 16) && set_init(&g_dead, 4096) && set_init(&g_bstay, 1024) && set_init(&g_bkey, 256) &&
           set_init(&g_qrew, 2048) && set_init(&g_qwait, 2048);
}

static unsigned long long fnv(const char *s, size_t n) {
    unsigned long long h = 1469598103934665603ull;
    for (size_t i = 0; i < n; i++) h = (h ^ (unsigned char)s[i]) * 1099511628211ull;
    return h;
}
static int set_init(LineSet *s, int max) { s->max = max, s->n = 0; return (s->e = calloc((size_t)max, sizeof *s->e)) != NULL; }
static int set_find(const LineSet *s, unsigned long long k) {
    for (int i = 0; i < s->n; i++)
        if (s->e[i].key == k) return i;
    return -1;
}
static int set_put(LineSet *s, unsigned long long k, const char *line, size_t len) {   // 1: new
    int i = set_find(s, k), fresh = i < 0;
    if (fresh && s->n >= s->max) { s->dropped++; return 0; }
    if (fresh) i = s->n++;
    s->e[i].key = k;
    snprintf(s->e[i].line, SET_LINE, "%.*s", (int)(len < SET_LINE ? len : SET_LINE - 1), line);
    return fresh;
}
static int set_del(LineSet *s, unsigned long long k) {
    int i = set_find(s, k);
    if (i < 0) return 0;
    memmove(s->e + i, s->e + i + 1, (size_t)(s->n - i - 1) * sizeof *s->e);
    s->n--;
    return 1;
}
static void g_put(uint32_t h, int32_t v) {
    uint32_t i = (h * 2654435761u) & (G_SLOTS - 1);
    for (; g_gslot[i]; i = (i + 1) & (G_SLOTS - 1))
        if (g_gk[g_gslot[i] - 1] == h) { g_gv[g_gslot[i] - 1] = v; return; }
    if (g_ng >= G_MAX) return;
    g_gk[g_ng] = h, g_gv[g_ng] = v, g_gslot[i] = (uint32_t)++g_ng;
}
static int g_get(uint32_t h, int32_t *v) {   // 1: the catch-up has a value for flag h
    for (uint32_t i = (h * 2654435761u) & (G_SLOTS - 1); g_gslot[i]; i = (i + 1) & (G_SLOTS - 1))
        if (g_gk[g_gslot[i] - 1] == h) { *v = g_gv[g_gslot[i] - 1]; return 1; }
    return 0;
}

// The quest-reward gate (g_qwait). Step_<quest>'s flag hash, 0 when the quest has none (not gated).
static uint32_t quest_step_flag(uint32_t quest) {
    for (size_t i = 0; quest && i < sizeof kSharedFlags / sizeof kSharedFlags[0]; i++)
        if (kSharedFlags[i].quest == quest) return kSharedFlags[i].hash;
    return 0;
}
// 1: a "q" line may pass (its quest is Complete in this world, or it has no Step_ flag)
static int quest_done_here(const char *s) {
    unsigned q;
    int32_t v;
    if (sscanf(s, "q %x", &q) != 1) return 1;
    uint32_t f = quest_step_flag(q);
    return !f || (g_get(f, &v) && (uint32_t)v == QUEST_COMPLETE);
}
static void broadcast_synced(const char *s, size_t n, int except_id);
// Flag h became v: if it is a quest's Step_ and now Complete, its held reward lines are kept and go to everyone.
static void qwait_release(uint32_t h, int32_t v) {
    if (!g_qwait.n || (uint32_t)v != QUEST_COMPLETE) return;
    for (int i = 0; i < g_qwait.n;) {
        unsigned q;
        if (sscanf(g_qwait.e[i].line, "q %x", &q) == 1 && quest_step_flag(q) == h) {
            char l[SET_LINE + 2];
            int n = snprintf(l, sizeof l, "%s", g_qwait.e[i].line);
            set_put(&g_qrew, g_qwait.e[i].key, l, (size_t)n);
            g_h.log("coop: quest rewards: quest %08x is Complete in the world now: its held reward line goes out (%s)", q, l);
            l[n] = '\n';
            broadcast_synced(l, (size_t)n + 1, -1);
            set_del(&g_qwait, g_qwait.e[i].key);
            g_world_dirty = 1;
        } else i++;
    }
}

// TASK-157: enemies placed in a shrine are never shared as beaten (coop.c, beaten_file_read): dropped here as well.
#include "coop_shrine_enemies.h"
static int dead_line_shrine(const char *s) {
    unsigned long long h;
    return sscanf(s, "D %llx", &h) == 1 && shrine_enemy(h);
}

// The beaten list's file: every placement, one hex number a line; appended to, rewritten when emptied.
static void dead_file_add(unsigned long long h) {
    FILE *f = g_dead_path[0] ? fopen(g_dead_path, "a") : NULL;
    if (f) fprintf(f, "%llx\n", h), fclose(f);
}
static void dead_file_clear(void) {
    FILE *f = g_dead_path[0] ? fopen(g_dead_path, "w") : NULL;
    if (f) fclose(f);
}

int relay_cache_file(const char *path) {
    if (!g_cache_on || !path || !*path) return 0;
    coop_mutex_lock(&g_cachelk);
    snprintf(g_dead_path, sizeof g_dead_path, "%s", path);
    FILE *f = fopen(path, "r");
    char l[64];
    int n = 0, shrine = 0;
    while (f && fgets(l, sizeof l, f)) {
        unsigned long long h;
        char d[40];
        if (sscanf(l, "%llx", &h) != 1 || !h) continue;
        if (shrine_enemy(h)) shrine++;   // TASK-157: never kept (an older server's entry)
        else n += set_put(&g_dead, h, d, (size_t)snprintf(d, sizeof d, "D %llx r", h));   // TASK-174: " r" a replay (not a kill now)
    }
    if (f) fclose(f);
    if (shrine) {   // the file without them
        dead_file_clear();
        for (int i = 0; i < g_dead.n; i++) {
            unsigned long long h;
            if (sscanf(g_dead.e[i].line, "D %llx", &h) == 1) dead_file_add(h);
        }
        event("coop: beaten list file %s: %d shrine enemies dropped (shrines are never shared as beaten, TASK-157)", path, shrine);
    }
    coop_mutex_unlock(&g_cachelk);
    event("coop: beaten list file %s: %d beaten placed enemies (they stay beaten until a Blood Moon)", path, n);
    return 1;
}

// A cached line type (above): into the cache (the caller holds g_cachelk). 1: it is one (it goes to the players that have
// their catch-up, not to the others: they get it with the cache), 0: route it as any other line.
static int cache_take(const char *s, size_t len) {
    unsigned h = 0, x = 0;
    int v = 0, i = 0;
    unsigned long long k = 0;
    char t[3][24];
    switch (*s) {
    case 'G':
        if (sscanf(s, "G %x %d", &h, &v) != 2) return 0;
        g_put(h, v);
        qwait_release(h, v);
        return 1;
    case 'S':
        if (sscanf(s, "S %*s %d %llx", &v, &k) < 2) return 0;
        set_put(&g_will, k ? k : fnv(s, len), s, len);
        return 1;
    case 'A':
        if (len < 3) return 0;
        set_put(&g_items, fnv(s + 2, len - 2), s, len);
        return 1;
    case 'M':
        if (sscanf(s, "M + %x %23s %23s %23s", &x, t[0], t[1], t[2]) == 4) {
            char key[80];
            set_put(&g_stamps, fnv(key, (size_t)snprintf(key, sizeof key, "%s %s %s", t[0], t[1], t[2])), s, len);
        } else if (sscanf(s, "M - %23s %23s %23s", t[0], t[1], t[2]) == 3) {
            char key[80];
            set_del(&g_stamps, fnv(key, (size_t)snprintf(key, sizeof key, "%s %s %s", t[0], t[1], t[2])));
        } else return 0;
        return 1;
    case 'Q':
        if (sscanf(s, "Q %d", &i) != 1) return 0;
        if (strstr(s, " -")) set_del(&g_pins, (unsigned long long)i);
        else set_put(&g_pins, (unsigned long long)i, s, len);
        return 1;
    case 'D':
        if (sscanf(s, "D %llx", &k) != 1 || !k) return 0;
        if (shrine_enemy(k)) return 2;   // TASK-157: a shrine's (an older game's, or a backup's at a rollback): not kept, not passed on
        {   // TASK-174: kept (and replayed at a join) as "D <h> r": the receiver kills a twin it sees for a live D only
            char d[40];
            if (set_put(&g_dead, k, d, (size_t)snprintf(d, sizeof d, "D %llx r", k))) dead_file_add(k);
        }
        return 1;
    case '~': {   // TASK-128: the world's id (the catch-up file or a backup; a game never sends one)
        unsigned id;
        if (strncmp(s, COOP_WORLD_LINE, sizeof COOP_WORLD_LINE - 1) || sscanf(s + sizeof COOP_WORLD_LINE - 1, "%x", &id) != 1 || !id) return 0;
        g_world_id = id;
        return 1;
    }
    case 'q':   // TASK-121: a quest's reward
        if (len < 4) return 0;
        if (set_find(&g_qrew, fnv(s, len)) >= 0) return 2;   // known already: nothing new to pass on
        if (!quest_done_here(s)) {   // the gate (g_qwait): held until its quest is Complete in this world
            if (set_put(&g_qwait, fnv(s, len), s, len)) g_h.log("coop: quest rewards: held, its quest is not Complete in this world: %.*s", (int)len, s);
            return 2;
        }
        set_put(&g_qrew, fnv(s, len), s, len);
        return 1;
    case 'b':
        if (sscanf(s, "b k %llx", &k) == 1 && k) set_put(&g_bkey, k, s, len);
        else if (sscanf(s, "b g %llx", &k) == 1 && k) set_del(&g_bkey, k);
        else if (sscanf(s, "b r %llx", &k) == 1 && k) set_del(&g_bstay, k);   // TASK-171: it comes back (a game classified an older entry)
        else if (sscanf(s, "b %llx %d %c", &k, &v, (char *)t[0]) == 3 && t[0][0] == 'p' && k) set_put(&g_bstay, k, s, len);
        else return 0;   // a live break (not staying): to everyone as before
        return 1;
    }
    return 0;
}

// The catch-up's lines (the caller holds g_cachelk); dead: also the beaten list ("D" lines: a backup, PROP-013; the
// catch-up's own file leaves them to beaten.txt)
static void world_write_locked(FILE *f, int dead) {
    fprintf(f, COOP_WORLD_LINE "%08x\n", g_world_id);   // TASK-128
    for (int i = 0; i < g_ng; i++) fprintf(f, "G %x %d\n", g_gk[i], g_gv[i]);
    const LineSet *sets[] = {&g_will, &g_items, &g_stamps, &g_pins, &g_bstay, &g_bkey, &g_qrew};
    for (size_t k = 0; k < sizeof sets / sizeof sets[0]; k++)
        for (int i = 0; i < sets[k]->n; i++) fprintf(f, "%s\n", sets[k]->e[i].line);
    for (int i = 0; dead && i < g_dead.n; i++) fprintf(f, "%s\n", g_dead.e[i].line);
    if (g_seeded) fprintf(f, "G!\n");
}

// The catch-up into its file (the caller holds g_cachelk): the same lines a joiner gets, then "G!" when the cache holds a
// whole snapshot; written to a new file and renamed over the old one, so a crash never leaves half a file.
static void world_save_locked(const char *why) {
    if (!g_world_path[0] || !g_world_dirty) return;
    char tmp[540];
    snprintf(tmp, sizeof tmp, "%s.new", g_world_path);
    FILE *f = fopen(tmp, "w");
    if (!f) { g_h.log("coop: cannot write %s", tmp); return; }
    fprintf(f, "# totk-coop-server catch-up (TASK-118/120): the world's progress kept by the server; delete with the service stopped to start afresh\n");
    world_write_locked(f, 0);
    int bad = ferror(f);
    if (fclose(f) || bad || coop_rename_over(tmp, g_world_path)) { g_h.log("coop: cannot write %s", g_world_path); return; }
    g_world_dirty = 0;
    g_h.log("coop: catch-up saved (%s): %d progress values, %d Will chests, %d abilities/items, %d stamps, %d pins, %d staying + %d keyless breaks, %d quest rewards",
            why, g_ng, g_will.n, g_items.n, g_stamps.n, g_pins.n, g_bstay.n, g_bkey.n, g_qrew.n);
}

void relay_cache_save(const char *why) {
    if (!g_cache_on) return;
    coop_mutex_lock(&g_cachelk);
    world_save_locked(why);
    coop_mutex_unlock(&g_cachelk);
}

static void world_saver(void *arg) {
    (void)arg;
    for (;;) {
        coop_sleep_ms(WORLD_SAVE_S * 1000);
        relay_cache_save("changed");
    }
}

int relay_world_file(const char *path) {
    if (!g_cache_on || !path || !*path) return 0;
    coop_mutex_lock(&g_cachelk);
    snprintf(g_world_path, sizeof g_world_path, "%s", path);
    FILE *f = fopen(path, "r");
    char *l = malloc(LINE_MAX_);
    int n = 0, whole = 0;
    uint32_t made = g_world_id;   // TASK-128: cache_init's new id; a file from before TASK-128 has none and keeps this one
    while (f && l && fgets(l, LINE_MAX_, f)) {
        size_t len = strcspn(l, "\n");
        l[len] = 0;
        if (!strcmp(l, "G!")) whole = 1;
        else if (*l != '#' && *l != 'D' && cache_take(l, len)) n++;   // the beaten list has its own file
    }
    if (f) fclose(f);
    free(l);
    g_seeded = whole;
    if (g_world_id == made) g_world_dirty = 1;   // the new id goes into the file at the next save
    uint32_t wid = g_world_id;
    coop_mutex_unlock(&g_cachelk);
    event("coop: catch-up file %s: %d lines, %d progress values%s; world id %08x%s", path, n, g_ng,
          whole ? " (a whole world: the first player gets it)" : n ? " (no whole snapshot yet)" : "", wid,
          wid == made ? " (new)" : "");
    spawn(world_saver, NULL, "coop world save");
    return 1;
}

// The whole cache to player c (the caller holds g_cachelk): the snapshot, then "G!", then the rest (stamps and pins are
// dropped by a game before its "G!", coop_progress.c). From now on c gets the cached line types live.
static void cache_dump_locked(Conn *c) {
    size_t cap = (size_t)g_ng * 24 + 64, used = 0;
    const LineSet *sets[] = {&g_items, &g_stamps, &g_pins, &g_dead, &g_bstay, &g_bkey, &g_qrew};
    cap += (size_t)g_will.n * (SET_LINE + 1);
    for (size_t k = 0; k < sizeof sets / sizeof sets[0]; k++) cap += (size_t)sets[k]->n * (SET_LINE + 1);
    char *b = malloc(cap);
    if (!b) return;
#define PUT(...) do { int k_ = snprintf(b + used, cap - used, __VA_ARGS__); if (k_ > 0 && (size_t)k_ < cap - used) used += (size_t)k_; } while (0)
    for (int i = 0; i < g_ng; i++) PUT("G %x %d\n", g_gk[i], g_gv[i]);
    for (int i = 0; i < g_will.n; i++) PUT("%s\n", g_will.e[i].line);
    PUT("G!\n");
    for (size_t k = 0; k < sizeof sets / sizeof sets[0]; k++)
        for (int i = 0; i < sets[k]->n; i++) PUT("%s\n", sets[k]->e[i].line);
#undef PUT
    put(c, b, used);
    free(b);
    c->psync = 1;
    g_h.log("coop: player %d caught up from the server: %d progress values, %d Will chests, %d abilities/items, %d stamps, %d "
            "pins, %d beaten enemies, %d staying + %d keyless breaks, %d quest rewards (%zu bytes)", c->id, g_ng, g_will.n, g_items.n,
            g_stamps.n, g_pins.n, g_dead.n, g_bstay.n, g_bkey.n, g_qrew.n, used);
}

// Ask player c for its snapshot (the caller holds g_cachelk): the beaten list first (a player's own list only has its own).
static void cache_ask_seed_locked(Conn *c) {
    g_seeder = c->id;
    for (int i = 0; i < g_dead.n; i++) {
        char l[SET_LINE + 2];
        int n = snprintf(l, sizeof l, "%s\n", g_dead.e[i].line);
        put(c, l, (size_t)n);
    }
    put(c, "G?\n", 3);
    g_h.log("coop: player %d is the first: its snapshot starts the server's catch-up", c->id);
}

// A version-checked player joined (TASK-118): its catch-up, or it is asked for the first snapshot, or it waits for that one.
static void backup_take_locked(const char *why);   // PROP-013
static void cache_join(Conn *c) {
    if (!g_cache_on) return;
    coop_mutex_lock(&g_cachelk);
    char why[80];   // PROP-013: the world as it is before this player's lines can change it
    snprintf(why, sizeof why, "p%d-%s", c->id, c->addr);
    backup_take_locked(why);
    c->psync = 0;
    char w[32];   // TASK-128: the world's id before anything of the catch-up (the game's ledger drops another world's lines)
    put(c, w, (size_t)snprintf(w, sizeof w, COOP_WORLD_LINE "%08x\n", g_world_id));
    if (g_seeded) cache_dump_locked(c);
    else if (g_seeder < 0) cache_ask_seed_locked(c);
    else g_h.log("coop: player %d waits for player %d's snapshot (the server's first)", c->id, g_seeder);
    coop_mutex_unlock(&g_cachelk);
}

// The first player's "G!": the cache is whole; everyone waiting gets it.
static void cache_seeded(Conn *c) {
    coop_mutex_lock(&g_cachelk);
    if (c->id == g_seeder) {
        g_seeded = 1, g_seeder = -1, c->psync = 1, g_world_dirty = 1;
        g_h.log("coop: player %d's snapshot is in: %d progress values (the server's catch-up)", c->id, g_ng);
        for (int i = 0; i < g_max; i++)
            if (g_conn[i].live && g_conn[i].ok && !g_conn[i].psync && &g_conn[i] != c) cache_dump_locked(&g_conn[i]);
    }
    coop_mutex_unlock(&g_cachelk);
}

// A player left: if it was asked for the first snapshot, the next waiting one is; with nobody left the session is forgotten.
static void cache_left(Conn *c, int anyone) {
    if (!g_cache_on) return;
    coop_mutex_lock(&g_cachelk);
    c->psync = 0;
    if (g_seeder == c->id) {
        g_seeder = -1;
        Conn *next = NULL;
        for (int i = 0; i < g_max; i++)
            if (g_conn[i].live && g_conn[i].ok && !g_conn[i].psync && (!next || g_conn[i].seq < next->seq)) next = &g_conn[i];
        if (next) cache_ask_seed_locked(next);
    }
    if (!anyone) {   // Saito 2026-12-01: kept (the world's progress stays on the server), and written now
        g_h.log("coop: nobody left: the server keeps the catch-up (%d progress values%s) and the beaten list (%d)", g_ng,
                g_seeded ? "" : ", no whole snapshot yet", g_dead.n);
        world_save_locked("nobody left");
    }
    coop_mutex_unlock(&g_cachelk);
}

// TASK-171: 1 if a staying break's line ("b <ph> <reason> p <type>") names a reset type the game brings back (an ore deposit).
// A line without a type (an older game's or file's) stays: the first game that gets it classifies it ("b r" or a typed line).
static int bstay_respawns(const char *line) {
    unsigned rtype = 0;
    return sscanf(line, "b %*x %*d p %u", &rtype) == 1 && coop_break_respawns(rtype);
}
// The reference's Blood Moon count went up: the beaten enemies, the keyless breaks and the staying breaks the game brings back
// (TASK-171) come back, as in every game.
static void cache_blood_moon(int count) {
    if (!g_cache_on) return;
    coop_mutex_lock(&g_cachelk);
    int d = g_dead.n, k = g_bkey.n, sd = 0;
    g_dead.n = 0, g_bkey.n = 0, g_world_dirty = 1;
    dead_file_clear();
    for (int i = 0; i < g_bstay.n; i++)
        if (bstay_respawns(g_bstay.e[i].line)) set_del(&g_bstay, g_bstay.e[i--].key), sd++;
    int sk = g_bstay.n;
    coop_mutex_unlock(&g_cachelk);
    event("coop: Blood Moon (number %d of the session): the server's beaten list (%d) and keyless breaks (%d) emptied; staying breaks: %d dropped "
          "(they come back: ore deposits and the like), %d kept (they stay broken)", count, d, k, sd, sk);
}

// Lines to every player that has its catch-up, except except_id (the caller holds g_cachelk).
static void broadcast_synced(const char *s, size_t n, int except_id) {
    for (int i = 0; i < g_max; i++)
        if (g_conn[i].live && g_conn[i].psync && g_conn[i].id != except_id) put(&g_conn[i], s, n);
}

// A B line of the sender's own id: where it is now (for relay_broadcast_objects).
static void own_map(Conn *c, const char *line) {
    char banc[64] = "";
    if (sscanf(line, "B %*d %63s", banc) != 1) return;
    coop_mutex_lock(&g_maplk);
    snprintf(c->map, sizeof c->map, "%s", banc), c->map_at = mono_s();
    coop_mutex_unlock(&g_maplk);
}

// A W line of the sender's own id ("W\t<id>\t<name>\t<look x3>\t<character>\t..."; coop_player.c): its name and
// character for the status port.
static void own_look(Conn *c, const char *line) {
    const char *f[8] = {0};
    int n = 0;
    f[n++] = line;
    for (const char *p = line; *p && n < 8; p++)
        if (*p == '\t') f[n++] = p + 1;
    if (n < 3) return;
    coop_mutex_lock(&g_maplk);
    size_t k = strcspn(f[2], "\t");
    snprintf(c->name, sizeof c->name, "%.*s", (int)(k < sizeof c->name ? k : sizeof c->name - 1), f[2]);
    c->chr[0] = 0;
    if (n >= 7) k = strcspn(f[6], "\t"), snprintf(c->chr, sizeof c->chr, "%.*s", (int)(k < sizeof c->chr ? k : sizeof c->chr - 1), f[6]);
    coop_mutex_unlock(&g_maplk);
}

static void conn_main(void *arg) {
    Conn *c = arg;
    coop_sock fd = c->fd;
    char hello[80];
    snprintf(hello, sizeof hello, "I %d - v%d\n", c->id, COOP_PROTO);   // TASK-090/091: no save id ("-" for an older guest); TASK-096 version
    event("coop: player %d connected from %s (%d in the game)", c->id, c->addr, relay_count());
    if (g_h.joined) g_h.joined(c->id);
    char *in = malloc(IN_BUF), *line = malloc(LINE_MAX_), *pend = malloc(OUTBOX + 1);
    size_t have = 0;
    int proto_ok = 0;   // TASK-096: the player's first line said this version
    int gone = !in || !line || !pend || !send_text(fd, hello);
    while (!gone && !c->kick) {
        coop_mutex_lock(&c->lk);   // what waits for this player
        size_t n = c->nout;
        if (n) memcpy(pend, c->out, n), c->nout = 0;
        coop_mutex_unlock(&c->lk);
        if (n) {
            pend[n] = 0;
            if (!send_text(fd, pend)) break;
        }
        if (coop_poll1(fd, 10) <= 0) continue;
        coop_ssize k = coop_recv(fd, in + have, IN_BUF - 1 - have);   // readable: does not block
        if (k <= 0) { gone = 1; break; }
        have += (size_t)k, in[have] = 0;
        char *s = in, *nl;
        while ((nl = strchr(s, '\n'))) {
            *nl = 0;
            size_t len = (size_t)(nl - s);
            if (!proto_ok) {   // TASK-096: the first line is the player's protocol version
                int v = -1;
                if (!strncmp(s, COOP_PROTO_LINE, sizeof COOP_PROTO_LINE - 1)) v = atoi(s + sizeof COOP_PROTO_LINE - 1);
                if (v != COOP_PROTO) {
                    char x[40];
                    snprintf(x, sizeof x, "X version %d\n", COOP_PROTO);
                    send_text(fd, x);
                    if (v < 0) event("coop: player %d turned away: an older co-op build (no version line; this one is version %d). "
                                       "Every player needs the same release", c->id, COOP_PROTO);
                    else event("coop: player %d turned away: co-op version %d, this one %d. Every player needs the same release",
                                 c->id, v, COOP_PROTO);
                    gone = 1;
                    break;
                }
                proto_ok = 1;
                coop_mutex_lock(&g_maplk);   // TASK-117: may be the reference now (the first player on a server)
                c->ok = 1, c->seq = ++g_seq;
                int was = g_ref;
                elect_locked();
                int now_ref = g_ref;
                coop_mutex_unlock(&g_maplk);
                if (now_ref != was) event("coop: player %d is the world reference (clock, weather, Blood Moon): the first to join", now_ref);
                announce_ref(-1);   // everyone: who the reference is (the reference sends its whole weather on it)
                cache_join(c);      // TASK-118: its catch-up (a server)
                solo_join(c->id);   // TASK-169: the single-player areas
                s = nl + 1;
                continue;
            }
            if (!strncmp(s, COOP_SAVE_LINE, sizeof COOP_SAVE_LINE - 1)) {   // an older guest's save id (TASK-079/086): not used
                s = nl + 1;
                continue;
            }
            if ((*s == 'C' || *s == 'K') && s[1] == ' ') {   // TASK-117: the world's clock and weather, from the reference only
                coop_mutex_lock(&g_maplk);
                int from_ref = !g_ref_host && c->id == g_ref, bm, gen;
                int rose = 0;   // TASK-118: the reference's Blood Moon count went up: a Blood Moon (the beaten list is emptied)
                if (from_ref && *s == 'C' && sscanf(s, "C %*f %*d %*f %*x %d %d", &bm, &gen) == 2) rose = bm > g_ref_bm, g_ref_bm = bm, g_ref_gen = gen;
                coop_mutex_unlock(&g_maplk);
                if (rose) cache_blood_moon(bm);
                if (from_ref && len + 2 < LINE_MAX_) memcpy(line, s, len), line[len] = '\n', relay_broadcast(line, len + 1, c->id);
            } else if (*s == 'r' && s[1] == ' ' && len + 2 < LINE_MAX_) {   // TASK-117: a rest, for the reference to apply
                int ref = relay_ref();
                if (g_ref_host && g_h.line) memcpy(line, s, len + 1), g_h.line(c->id, line, len);
                else if (ref >= 0 && ref != c->id) memcpy(line, s, len), line[len] = '\n', relay_to(ref, line, len + 1);
            } else if (g_cache_on && !strcmp(s, "G!")) {   // TASK-118: the first player's snapshot is whole
                cache_seeded(c);
            } else if (*s == 'D' && dead_line_shrine(s)) {   // TASK-157: an older game's D for a shrine enemy: dropped (no cache: a hosting game)
            } else if (*s && strchr(ROUTED, *s) && len + 2 < LINE_MAX_) {
                memcpy(line, s, len), line[len] = '\n';   // on to the others as it came (objects: to those in its map)
                int own = (*s != 'B' && *s != 'f') || atoi(s + 2) == c->id;   // a map / ground line for another id: dropped
                int cached = 0;
                if (own && g_cache_on) {   // TASK-118: into the catch-up; then live only to those that have theirs
                    coop_mutex_lock(&g_cachelk);
                    line[len] = 0;
                    if ((cached = cache_take(line, len)) == 1) line[len] = '\n', broadcast_synced(line, len + 1, c->id), g_world_dirty = 1;   // 2: held or known (the quest-reward gate)
                    coop_mutex_unlock(&g_cachelk);
                    line[len] = '\n';
                }
                if (!own || cached) {}
                else if (strchr(OBJECT_LINES, *s)) relay_broadcast_objects(line, len + 1, c->id);
                else relay_broadcast(line, len + 1, c->id);
                line[len] = 0;
                if (own && *s == 'B') own_map(c, line);
                if (*s == 'W' && atoi(s + 2) == c->id) own_look(c, line);
                if (own && g_h.line) g_h.line(c->id, line, len);
            } else if (*s == 'H') {   // TASK-047: a hit on an enemy; "H <id> <damage> [owner]" (no owner: an older game's, player 0's)
                unsigned long long eid;
                int dmg, owner = 0;
                if (sscanf(s, "H %llx %d", &eid, &dmg) == 2 && dmg > 0 && dmg <= g_hit_max) {
                    sscanf(s, "H %*x %*d %d", &owner);
                    if (owner > 0 && owner != c->id) {   // another player's enemy: passed on to it as it came
                        if (len + 2 < LINE_MAX_) memcpy(line, s, len), line[len] = '\n', relay_to(owner, line, len + 1);
                    } else if (owner == 0 && g_h.line) {
                        memcpy(line, s, len + 1);
                        g_h.line(c->id, line, len);
                    }
                }
            }
            s = nl + 1;
        }
        have = (size_t)(in + have - s);
        memmove(in, s, have);
        if (have == IN_BUF - 1) have = 0;
    }
    coop_mutex_lock(&c->lk);
    c->live = 0, c->nout = 0;
    coop_mutex_unlock(&c->lk);
    coop_sock_close(fd);
    free(in), free(line), free(pend);
    coop_mutex_lock(&g_maplk);
    c->map[0] = 0, c->map_at = 0, c->held[0] = 0, c->name[0] = 0, c->chr[0] = 0;
    int was_ref = c->ok && !g_ref_host && g_ref == c->id;
    c->ok = 0;
    if (was_ref) g_ref = -1, elect_locked();   // TASK-117: handed on to the oldest player still here
    int now_ref = g_ref;
    coop_mutex_unlock(&g_maplk);
    int alive = relay_count();
    event("coop: player %d gone (%d left; %u sends dropped)", c->id, alive, c->dropped);
    if (was_ref && now_ref >= 0) event("coop: player %d is the world reference now (player %d, the reference, left)", now_ref, c->id);
    else if (was_ref) event("coop: no world reference (player %d, the reference, left; nobody else here)", c->id);
    if (proto_ok) announce_ref(-1);   // everyone: the reference (perhaps a new one; the new one sends its whole weather on it)
    cache_left(c, now_ref >= 0);      // TASK-118 (nobody version-checked left: no reference)
    if (g_h.left) g_h.left(c->id, alive);
}

// A new player's socket (TCP_NODELAY already set by relay_serve): a free id and a thread, or "X full" and closed.
static void relay_accept(coop_sock fd) {
    for (int i = 0; i < g_max; i++) {
        Conn *c = &g_conn[i];
        if (c->live || !c->out) continue;
        c->fd = fd, c->id = g_first_id + i, c->nout = 0, c->dropped = 0, c->kick = 0;
        struct sockaddr_storage sa;
        socklen_t sl = sizeof sa;
        char addr[48] = "?";
        if (!getpeername(fd, (struct sockaddr *)&sa, &sl) && sa.ss_family == AF_INET)
            inet_ntop(AF_INET, &((struct sockaddr_in *)&sa)->sin_addr, addr, sizeof addr);
        coop_mutex_lock(&g_maplk);
        c->map[0] = 0, c->map_at = 0, c->held[0] = 0, c->name[0] = 0, c->chr[0] = 0, c->ok = 0;
        snprintf(c->addr, sizeof c->addr, "%s", addr), c->since = (long long)time(NULL);
        coop_mutex_unlock(&g_maplk);
        c->live = 1;
        if (spawn(conn_main, c, "coop player")) return;
        c->live = 0;
        break;
    }
    send_text(fd, "X full\n");
    event("coop: a player was turned away (full: %d players connected)", relay_count());
    coop_sock_close(fd);
}

int relay_serve(int port) {
    coop_sock ls = coop_listen_tcp(port, 0);
    if (!coop_sock_ok(ls)) return -1;
    for (;;) {
        coop_sock fd = accept(ls, NULL, NULL);
        if (!coop_sock_ok(fd)) continue;
        coop_sockopt_int(fd, IPPROTO_TCP, TCP_NODELAY, 1);
        relay_accept(fd);
    }
}

// The status text (coop_relay.h): tab-separated lines, newest event last.
size_t relay_status(char *out, size_t cap) {
    size_t n = 0;
    double t = mono_s();
#define ADD(...) do { int k_ = snprintf(out + n, cap > n ? cap - n : 0, __VA_ARGS__); if (k_ > 0) n += (size_t)k_; if (n >= cap) n = cap ? cap - 1 : 0; } while (0)
    ADD("S\t%d\t%d\t%lld\t%lld\n", COOP_PROTO, g_max, g_started, (long long)time(NULL));
    coop_mutex_lock(&g_maplk);
    for (int i = 0; i < g_max; i++) {
        Conn *c = &g_conn[i];
        if (!c->live) continue;
        ADD("p\t%d\t%lld\t%s\t%s\t%s\t%s\n", c->id, c->since, c->addr, c->map[0] && t - c->map_at < MAP_KNOWN_S ? c->map : "",
            c->name, c->chr);
    }
    ADD("r\t%d\t%d\t%d\n", g_ref, g_ref_bm, g_ref_gen);   // TASK-117
    if (g_cache_on) ADD("k\t%d\t%d\t%d\n", g_ng, g_dead.n, g_seeded);   // TASK-118 (plain reads: a status, not a decision)
    int from = g_nev > EVENTS ? g_nev - EVENTS : 0;
    for (int k = from; k < g_nev; k++) ADD("e\t%lld\t%s\n", g_ev[k % EVENTS].at, g_ev[k % EVENTS].text);
    coop_mutex_unlock(&g_maplk);
#undef ADD
    return n;
}

static void status_main(void *arg) {
    coop_sock ls = (coop_sock)(uintptr_t)arg;
    static char buf[16384];
    for (;;) {
        coop_sock fd = accept(ls, NULL, NULL);
        if (!coop_sock_ok(fd)) continue;
        relay_status(buf, sizeof buf);
        send_text(fd, buf);
        coop_sock_close(fd);
    }
}

int relay_serve_status(int port) {
    coop_sock ls = coop_listen_tcp(port, 0);
    if (!coop_sock_ok(ls)) return 0;
    if (!spawn(status_main, (void *)(uintptr_t)ls, "coop status")) {
        coop_sock_close(ls);
        return 0;
    }
    return 1;
}

// ---- PROP-013 (Saito, 2026-12-01): backups of the server's world, reset and rollback.
// A player who joins with the wrong save can push the server's world far forward (PROP-009: progress beats no progress), and
// the catch-up keeps it. So before each version-checked join changes it, the world (catch-up + beaten list) is copied to
// <state dir>/backups/<YYYYmmdd-HHMMSS.mmm>-p<id>-<address>.txt (not when it is the same as the last copy); the newest
// BACKUPS_MAX are kept. The control port (relay_serve_control, bound to 127.0.0.1 only: Saito, "on the server PC only")
// takes one command per connection: "list" (the backups, newest first), "reset" (an empty world: the next first player's save
// starts it again) and "rollback <name>" (that backup). Both first copy the world as it is ("before-reset"/"before-rollback",
// so they can be undone), then disconnect every player (Saito: kick, then do it), then replace the world and write its files.
#define BACKUPS_MAX 100
static char g_backup_dir[540];
static unsigned long long g_backup_last;   // fnv of the last copy's text (a join that changed nothing makes none)

static int backup_cmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }
static int backup_names(char ***out) {   // the copies' names, oldest first (the names start with their time); caller frees
    DIR *d = g_backup_dir[0] ? opendir(g_backup_dir) : NULL;
    int n = 0, cap = 0;
    char **v = NULL;
    struct dirent *e;
    while (d && (e = readdir(d))) {
        size_t l = strlen(e->d_name);
        if (l < 5 || strcmp(e->d_name + l - 4, ".txt")) continue;
        if (n == cap) {
            char **w = realloc(v, (size_t)(cap = cap ? cap * 2 : 64) * sizeof *v);
            if (!w) break;
            v = w;
        }
        v[n++] = strdup(e->d_name);
    }
    if (d) closedir(d);
    if (n) qsort(v, (size_t)n, sizeof *v, backup_cmp);
    *out = v;
    return n;
}
static void backup_names_free(char **v, int n) {
    for (int i = 0; i < n; i++) free(v[i]);
    free(v);
}

// The world's text (world_write_locked) into a malloc'd buffer; 1 on success. Linux: a memory stream; Windows has none, so
// it goes through a scratch file in the backup folder (TASK-150).
static int world_text_locked(char **text, size_t *len) {
#ifdef _WIN32
    char tmp[600];
    coop_mkdir(g_backup_dir);
    snprintf(tmp, sizeof tmp, "%s/.world-text.tmp", g_backup_dir);
    FILE *m = fopen(tmp, "w+b");
    if (!m) return 0;
    world_write_locked(m, 1);
    long n = ftell(m);
    *text = n >= 0 ? malloc((size_t)n + 1) : NULL;
    int ok = *text && fseek(m, 0, SEEK_SET) == 0 && fread(*text, 1, (size_t)n, m) == (size_t)n;
    fclose(m);
    remove(tmp);
    if (!ok) { free(*text); *text = NULL; return 0; }
    (*text)[n] = 0, *len = (size_t)n;
    return 1;
#else
    FILE *m = open_memstream(text, len);
    if (!m) return 0;
    world_write_locked(m, 1);
    fclose(m);
    return 1;
#endif
}

static void backup_take_locked(const char *why) {   // the caller holds g_cachelk
    if (!g_backup_dir[0] || (!g_ng && !g_dead.n && !g_items.n && !g_will.n && !g_qrew.n)) return;
    char *text = NULL;
    size_t len = 0;
    if (!world_text_locked(&text, &len)) return;
    unsigned long long h = fnv(text, len);
    if (h == g_backup_last) { free(text); return; }
    coop_mkdir(g_backup_dir);
    char stamp[32], name[200], path[800];
    time_t now;
    long ms;
    struct tm tm;
    coop_now_real(&now, &ms);
    strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", coop_localtime(&now, &tm));   // + milliseconds: names sort by time within a second too
    snprintf(name, sizeof name, "%s.%03ld-%s", stamp, ms, why);
    for (char *q = name; *q; q++)
        if (!((*q >= '0' && *q <= '9') || (*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z') || *q == '-' || *q == '.')) *q = '_';
    snprintf(path, sizeof path, "%s/%s.txt", g_backup_dir, name);
    for (int k = 2; access(path, F_OK) == 0 && k < 100; k++) snprintf(path, sizeof path, "%s/%s-%d.txt", g_backup_dir, name, k);
    FILE *f = fopen(path, "w");
    if (!f) { g_h.log("coop: backup: cannot write %s", path); free(text); return; }
    fprintf(f, "# totk-coop-server backup (PROP-013): the world before \"%s\"; restore it from the server window (Backups)\n", why);
    int ok = fwrite(text, 1, len, f) == len;
    ok &= fclose(f) == 0;
    free(text);
    if (!ok) { g_h.log("coop: backup: cannot write %s", path); return; }
    g_backup_last = h;
    char **v;
    int n = backup_names(&v), cut = n > BACKUPS_MAX ? n - BACKUPS_MAX : 0;
    for (int i = 0; i < cut; i++) {
        char old[800];
        snprintf(old, sizeof old, "%s/%s", g_backup_dir, v[i]);
        unlink(old);
    }
    backup_names_free(v, n);
    event("coop: world backed up (%s): %d progress values, %d beaten enemies%s", strrchr(path, '/') + 1, g_ng, g_dead.n,
          cut ? " (oldest dropped: 100 kept)" : "");
}

static void cache_clear_locked(void) {   // an empty world (the caller holds g_cachelk)
    g_ng = 0;
    memset(g_gslot, 0, G_SLOTS * sizeof *g_gslot);
    LineSet *sets[] = {&g_will, &g_items, &g_stamps, &g_pins, &g_dead, &g_bstay, &g_bkey, &g_qrew, &g_qwait};
    for (size_t k = 0; k < sizeof sets / sizeof sets[0]; k++) sets[k]->n = 0;
    g_seeded = 0, g_seeder = -1, g_world_dirty = 1;
    g_world_id = new_world_id();   // TASK-128: a new world (a rollback's backup brings back its own id, cache_take)
    dead_file_clear();
}

static void kick_all(void) {   // every player disconnected (their games try to rejoin as after any drop)
    coop_mutex_lock(&g_maplk);
    for (int i = 0; i < g_max; i++)
        if (g_conn[i].live) g_conn[i].kick = 1, shutdown(g_conn[i].fd, COOP_SHUT_BOTH);
    coop_mutex_unlock(&g_maplk);
    for (int k = 0; k < 100 && relay_count(); k++) coop_sleep_ms(50);   // their threads close (cache_left writes the old world)
}

// reset (name NULL) or rollback to backup name; the reply text into out
static void world_replace(const char *name, char *out, size_t cap) {
    char path[800] = "";
    if (name) {
        size_t l = strlen(name);
        if (!*name || strchr(name, '/') || strchr(name, '\\') || strchr(name, ':') || strstr(name, "..") || l < 5 || strcmp(name + l - 4, ".txt")) {
            snprintf(out, cap, "error no such backup: %s\n", name);
            return;
        }
        snprintf(path, sizeof path, "%s/%s", g_backup_dir, name);
        if (access(path, R_OK)) { snprintf(out, cap, "error no such backup: %s\n", name); return; }
    }
    int players = relay_count();
    coop_mutex_lock(&g_cachelk);
    backup_take_locked(name ? "before-rollback" : "before-reset");
    coop_mutex_unlock(&g_cachelk);
    kick_all();
    coop_mutex_lock(&g_cachelk);
    cache_clear_locked();
    int lines = 0, whole = 0;
    FILE *f = name ? fopen(path, "r") : NULL;
    char *l = f ? malloc(LINE_MAX_) : NULL;
    while (l && fgets(l, LINE_MAX_, f)) {
        size_t len = strcspn(l, "\n");
        l[len] = 0;
        if (!strcmp(l, "G!")) whole = 1;
        else if (*l != '#' && cache_take(l, len)) lines++;   // "D" lines go back into beaten.txt (cache_take)
    }
    if (f) fclose(f);
    free(l);
    g_seeded = whole;
    world_save_locked(name ? "rollback" : "reset");
    int ng = g_ng, nd = g_dead.n;
    uint32_t wid = g_world_id;
    coop_mutex_unlock(&g_cachelk);
    if (name) {
        event("coop: world rolled back to %s (%d progress values, %d beaten enemies; %d players disconnected; world id %08x)", name, ng, nd,
              players, wid);
        snprintf(out, cap, "ok rolled back to %s: %d progress values, %d beaten enemies, %d lines\n", name, ng, nd, lines);
    } else {
        event("coop: world reset: empty (the next first player's save starts it again; %d players disconnected; new world id %08x)",
              players, wid);
        snprintf(out, cap, "ok reset: the world is empty\n");
    }
}

static void control_main(void *arg) {
    coop_sock ls = (coop_sock)(uintptr_t)arg;
    static char buf[32768];
    for (;;) {
        coop_sock fd = accept(ls, NULL, NULL);
        if (!coop_sock_ok(fd)) continue;
        char cmd[256];
        size_t n = 0;
        while (n < sizeof cmd - 1 && coop_poll1(fd, 2000) > 0) {
            coop_ssize k = coop_recv(fd, cmd + n, sizeof cmd - 1 - n);
            if (k <= 0) break;
            n += (size_t)k;
            if (memchr(cmd, '\n', n)) break;
        }
        cmd[n] = 0;
        cmd[strcspn(cmd, "\r\n")] = 0;
        size_t used = 0;
        buf[0] = 0;
        if (!strcmp(cmd, "list")) {
            char **v;
            int nb = backup_names(&v);
            for (int i = nb - 1; i >= 0 && used + 400 < sizeof buf; i--) {
                char p[800];
                struct stat st;
                snprintf(p, sizeof p, "%s/%s", g_backup_dir, v[i]);
                long long sz = stat(p, &st) ? -1 : (long long)st.st_size;
                used += (size_t)snprintf(buf + used, sizeof buf - used, "b\t%s\t%lld\n", v[i], sz);
            }
            backup_names_free(v, nb);
            coop_mutex_lock(&g_cachelk);
            used += (size_t)snprintf(buf + used, sizeof buf - used, "k\t%d\t%d\t%d\n", g_ng, g_dead.n, BACKUPS_MAX);
            coop_mutex_unlock(&g_cachelk);
        } else if (!strcmp(cmd, "reset")) world_replace(NULL, buf, sizeof buf);
        else if (!strncmp(cmd, "rollback ", 9)) world_replace(cmd + 9, buf, sizeof buf);
        else snprintf(buf, sizeof buf, "error commands: list | reset | rollback <backup>\n");
        send_text(fd, buf);
        coop_sock_close(fd);
    }
}

int relay_serve_control(int port, const char *state_dir) {
    if (!g_cache_on || !state_dir || !*state_dir) return 0;
    snprintf(g_backup_dir, sizeof g_backup_dir, "%.*s/backups", coop_first_path_len(state_dir), state_dir);
    if (!port) return 1;   // backups at joins, no control port
    coop_sock ls = coop_listen_tcp(port, 1);   // 127.0.0.1 only
    if (!coop_sock_ok(ls)) return 0;
    if (!spawn(control_main, (void *)(uintptr_t)ls, "coop control")) {
        coop_sock_close(ls);
        return 0;
    }
    return 1;
}
