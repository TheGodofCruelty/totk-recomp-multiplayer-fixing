// The co-op relay (TASK-116): the part of a co-op session that accepts the players' connections, checks their co-op
// version, gives each a player id and passes every line on to the others by the routing rules. One implementation runs
// in two places:
//   - inside a hosting game (coop.c, TOTK_COOP=host:<port>): the game is player 0 and gets every routed line through
//     RelayHooks.line; ids 1..3 go to the guests;
//   - as the stand-alone server totk-coop-server (coop_server.c, no game): nobody is player 0, ids 1..4 go to the players.
// Plain sockets and threads through coop_net.h (POSIX on Linux, Winsock/Win32 on Windows: TASK-150): no game, runtime or
// platform-layer code, so the server binary needs nothing else.
#pragma once
#include <stddef.h>

// TASK-096: the co-op protocol; every game and server of a session must have the same. 3 (TASK-116): player ids up to 4
// (a server's fourth player), which a version-2 game would drop as out of range. 4 (TASK-117): the world reference ("c"
// lines), C lines with a rest number, rest reports ("r"), C and K lines from any player id. 5 (TASK-118): a server's catch-up
// ("G?" asks the first player for its snapshot; a version-4 game would never answer and the others would wait). 6 (TASK-121):
// quest rewards ("q" lines), which a version-5 server would not pass on or keep, so a quest's reward would quietly never come.
// 7 (TASK-123): "q" lines carry their record's id (one record pays per quest); a version-6 game would take every finisher's
// lines as one record and pay a variant quest twice, and still pay stable points next to the shared flag. 8 (TASK-128): a
// server names its world ("~world <id>" before the catch-up); a game's reward ledger of another world drops its old lines,
// and a game on a server no longer passes on other players' reward lines. A version-7 game would ignore the id and keep
// handing an old world's rewards to a reset one. 9 (TASK-171): staying breaks carry their key's reset type ("b <ph> <r> p
// <type>") and "b r <ph>" forgets one; at a Blood Moon every game and the server forget the ones the game brings back (ore
// deposits). A version-8 game would keep breaking the respawned deposits again and send them back untyped.
#define COOP_PROTO 9
#define COOP_PROTO_LINE "~proto "   // a joining game's first line: "~proto <COOP_PROTO>"
#define COOP_SAVE_LINE "~save "     // an older guest's save-id line (TASK-086), skipped
#define COOP_WORLD_LINE "~world "   // TASK-128: a server's world id (8 hex digits) to a joining game, before its catch-up

typedef struct {
    // a log line (no newline at the end); required
    void (*log)(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
    // a new thread for fn(arg); NULL = a plain pthread. The game passes its own (crash-signal stacks, thread names).
    int (*spawn)(void (*fn)(void *), void *arg, const char *name);
    // a player connected (before its version line) / left (alive = the players still connected); optional
    void (*joined)(int id);
    void (*left)(int id, int alive);
    // a line from player id for the hosting game (NUL-terminated, no newline, writable): the routed line types, own-id
    // B/f only, and H lines for player 0's enemies. NULL on a server (nobody is player 0: those H lines are dropped).
    void (*line)(int id, char *line, size_t len);
} RelayHooks;

// TASK-117: the world reference, the one game whose clock, weather and Blood Moons every game follows. In a hosting game
// it is the host (player 0) for the whole session. On a server the relay names one: the first player to join (version
// checked), and when it leaves the oldest player still connected. Lines:
//   "c <reference id> <Blood Moon count> <rest number> <players>"   relay -> every player, at each join, leave and change of
//       reference; the two numbers are the last ones the reference's C lines carried, so a new reference carries on from them;
//       <players> (TASK-142) = the players in the session now, this one included (relay_players); an older relay leaves it out
//   "C <secs> <block> <block time> <flags> <Blood Moon count> <rest number>"   the reference -> the others, each second
//   "K <climate> <hex>"   the reference's weather (coop_weather.c)
//   "r <target secs> <secs before> <rest number seen> <its id>"   a player's rest (campfire, bed, inn) -> the reference only
// C and K lines from anyone but the reference are dropped; an r line goes to the reference (the hosting game: RelayHooks.line).
#define RELAY_HOST_REF 0    // relay_init's ref: the hosting game (player 0) is the reference
#define RELAY_ELECT_REF -1  // the relay names one (a server)

// first_id: the first player id handed out (1); max_conns: how many players may connect (3 in a hosting game, 4 on a
// server); hit_max: the largest damage an H line may carry (LIFE_MAX); map_send_all: object lines go to everyone (the
// TOTK_COOP_MAP_SEND_ALL test switch). 0 when it cannot allocate.
// ref: RELAY_HOST_REF or RELAY_ELECT_REF (TASK-117).
int relay_init(const RelayHooks *hooks, int first_id, int max_conns, int hit_max, int map_send_all, int ref);
// Listen on port and give every connection a free id and a thread (or "X full" and closed); returns only when it cannot
// listen (-1).
int relay_serve(int port);

// TASK-118 (a server): the beaten list's file (read now, kept up to date; emptied by a Blood Moon). 0: no file (not a server).
int relay_cache_file(const char *path);
// (a server) the catch-up's file (read now: a whole world if it ends in "G!"; kept up to date while the server runs). 0: none.
// Saito 2026-12-01: the server keeps its world with nobody on and across a restart.
int relay_world_file(const char *path);
void relay_cache_save(const char *why);   // write the catch-up's file now if it changed (the server stopping)
// TASK-169: the single-player areas' file (read now and whenever it changes; sent to every player at its join and on each change,
// and to a hosting game through RelayHooks.line). 0: no path, already set, or no thread.
int relay_solo_file(const char *path);
// "G?" (relay -> the first player on an empty server): send your whole snapshot, as a host does ("G" lines ... "G!").

// Lines (whole lines, each ending in '\n') to every connected player except except_id (-1: all).
void relay_broadcast(const char *s, size_t n, int except_id);
// Object and map lines: only to players in the line's map ("@<map>" field), or whose map isn't known (TASK-019).
void relay_broadcast_objects(const char *s, size_t n, int except_id);
// Lines to one player (TASK-047 hits for the enemy's owner).
void relay_to(int id, const char *s, size_t n);
// Is player id connected? How many are?
int relay_live(int id);
int relay_count(void);
// TASK-142: the players in the session: the version-checked connections, plus the hosting game itself (player 0) in one.
int relay_players(void);
int relay_max_conns(void);
// TASK-117: the world reference's id (-1: nobody yet, a server with no player)
int relay_ref(void);

// The status port (the server window, tools/coop/coop_server_view.py): every connection to it gets the status text and is
// closed; read-only, nothing is accepted from it. Tab-separated lines:
//   S <proto> <max players> <started, Unix s> <now, Unix s>
//   p <id> <connected at, Unix s> <address> <map ("" unknown)> <name> <character ("" = Link)>   (one per connected player)
//   r <reference id> <Blood Moon count> <rest number>   (TASK-117; id -1: none)
//   k <progress values> <beaten enemies> <catch-up whole 0/1>   (TASK-118, a server only)
//   e <at, Unix s> <text>   (the last joins, leaves and refusals, oldest first)
size_t relay_status(char *out, size_t cap);
int relay_serve_status(int port);   // a thread serving it on port; 0 when it cannot listen
// PROP-013: backups of the world in <state_dir>/backups (before each join; the newest 100) and a control port bound to
// 127.0.0.1 only ("list", "reset", "rollback <backup>"; port 0: backups only). 0 when it cannot listen.
int relay_serve_control(int port, const char *state_dir);
