// totk-coop-server (TASK-116): the stand-alone co-op relay. No game, no game files: it accepts up to four players (ids
// 1..4), checks their co-op version and passes their lines on exactly as a hosting game does (coop_relay.c, the same
// code). Built by tools/build_coop_server.py (runtime/coop_relay.c + this file); kept outside runtime/ so the runtime
// library's runtime/*.c never takes its main().
//   totk-coop-server [--port N] [--status-port N]
//   --port: players connect here (default 5578; TOTK_COOP_SERVER_PORT also works)
//   --status-port: the read-only status for the server window tools/coop/coop_server_view.py (default port + 1; 0 off)
//   --state-dir: where the beaten list is kept (TASK-118; default $STATE_DIRECTORY, which systemd's StateDirectory= sets;
//                none: not kept across a restart); PROP-013: also its backups (<state dir>/backups, before each join, 100 kept)
//   --control-port: reset / rollback for the server window, on 127.0.0.1 only (PROP-013; default status port + 1; 0 off)
//   --stdin-control: "stop" on stdin or stdin closing saves the world and ends the server (TASK-150: the app on Windows)
// Logs one line per join, leave and refusal to stdout (TASK-143: the server app writes it to <app folder>/world/server.log).
// TASK-117: the first player to join is the world reference (clock, weather, Blood Moon), handed on to the oldest player
// still connected when it leaves (coop_relay.h).
#define _GNU_SOURCE
#include "coop_relay.h"
#include "coop_net.h"   // TASK-150: Linux and Windows

#ifndef _WIN32
#include <pthread.h>
#include <signal.h>
#endif
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum { SERVER_PLAYERS = 4, DEFAULT_PORT = 5578, HIT_MAX = 1000000 /* coop.c LIFE_MAX */ };

#ifdef _WIN32
// TASK-150, Windows: Ctrl-C, Ctrl-Break (the server app's Stop sends CTRL_BREAK_EVENT to the server's process group) and the
// console window's close run this on a thread of their own, so the catch-up's file is written as on Linux's SIGTERM.
static BOOL WINAPI stop_handler(DWORD ev) {
    relay_cache_save("stopping");
    printf("coop server: stopping (console event %lu)\n", (unsigned long)ev);
    fflush(stdout);
    ExitProcess(0);
    return TRUE;
}
#else
// SIGTERM / SIGINT (the server app's Stop, Ctrl-C): the catch-up's file is written, then the server ends. Taken by one thread with
// sigwait (both are blocked in every thread), so the save runs as normal code, not in a signal handler.
static void *stop_main(void *arg) {
    sigset_t *set = arg;
    int sig = 0;
    sigwait(set, &sig);
    relay_cache_save("stopping");
    printf("coop server: stopping (signal %d)\n", sig);
    fflush(stdout);
    exit(0);
    return NULL;
}
#endif

// --stdin-control (TASK-150: the server app on Windows, where it can send no signal to a window-less child): a line "stop" on
// stdin, or stdin closing (the app ended, even by a crash), writes the catch-up's file and ends the server.
static void stdin_main(void *arg) {
    (void)arg;
    // raw reads of fd 0, not fgets: a thread blocked in stdio holds stdin's lock, and exit() (main returning when the port is
    // taken) waits for every stream's lock, so the server would hang instead of ending
    char l[256];
    size_t n = 0;
    const char *why = "stdin closed";
    for (;;) {
#ifdef _WIN32
        int k = _read(0, l + n, (unsigned)(sizeof l - 1 - n));
#else
        ssize_t k = read(0, l + n, sizeof l - 1 - n);
#endif
        if (k <= 0) break;
        n += (size_t)k, l[n] = 0;
        if (strstr(l, "stop")) { why = "stop command"; break; }
        char *nl = strrchr(l, '\n');   // keep only an unfinished last line
        if (nl) n = strlen(nl + 1), memmove(l, nl + 1, n + 1);
        if (n == sizeof l - 1) n = 0;
    }
    relay_cache_save("stopping");
    printf("coop server: stopping (%s)\n", why);
    fflush(stdout);
    exit(0);
}

static void server_log(const char *fmt, ...) {
    char when[32];
    time_t now = time(NULL);
    struct tm tm;
    strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S", coop_localtime(&now, &tm));
    va_list ap;
    va_start(ap, fmt);
    printf("%s ", when);
    vprintf(fmt, ap);
    putchar('\n');
    fflush(stdout);
    va_end(ap);
}

int main(int argc, char **argv) {
    int port = DEFAULT_PORT, status = -1, control = -1, stdin_ctl = 0;
    const char *state = getenv("STATE_DIRECTORY");   // systemd: StateDirectory= (may list several, ':'-separated: the first)
    const char *e = getenv("TOTK_COOP_SERVER_PORT");
    if (e && *e) port = atoi(e);
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--port") && i + 1 < argc) port = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--status-port") && i + 1 < argc) status = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--state-dir") && i + 1 < argc) state = argv[++i];
        else if (!strcmp(argv[i], "--control-port") && i + 1 < argc) control = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--stdin-control")) stdin_ctl = 1;
        else if (!strcmp(argv[i], "--version")) { printf("totk-coop-server co-op version %d\n", COOP_PROTO); return 0; }
        else {
            fprintf(stderr, "usage: %s [--port N] [--status-port N] [--control-port N] [--state-dir DIR] [--stdin-control] [--version]\n", argv[0]);
            return 2;
        }
    }
    if (status < 0) status = port + 1;
    if (control < 0) control = status ? status + 1 : 0;
    if (port <= 0 || port > 65535 || status > 65535) { fprintf(stderr, "bad port %d / status port %d\n", port, status); return 2; }
#ifdef _WIN32
    if (!coop_net_init()) { fprintf(stderr, "coop server: no network (WSAStartup failed)\n"); return 1; }
    SetConsoleCtrlHandler(stop_handler, TRUE);
#else
    signal(SIGPIPE, SIG_IGN);
    static sigset_t stop;   // before any thread: every thread inherits the blocked set
    sigemptyset(&stop), sigaddset(&stop, SIGTERM), sigaddset(&stop, SIGINT);
    pthread_sigmask(SIG_BLOCK, &stop, NULL);
    pthread_t st;
    pthread_create(&st, NULL, stop_main, &stop);
#endif
    if (stdin_ctl && !coop_thread_detached(stdin_main, NULL)) { server_log("coop server: no stdin thread"); return 1; }
    RelayHooks h = {.log = server_log};   // no game: no line hook (H lines for player 0 are dropped), plain threads
    if (!relay_init(&h, 1, SERVER_PLAYERS, HIT_MAX, 0, RELAY_ELECT_REF)) { server_log("coop server: out of memory"); return 1; }
    server_log("coop server: co-op version %d, listening on port %d for up to %d players (ids 1..%d); the first to join is "
               "the world reference (clock, weather, Blood Moon)", COOP_PROTO, port, SERVER_PLAYERS, SERVER_PLAYERS);
    if (state && *state) {   // TASK-118: the beaten list survives a restart
        char path[512];
        snprintf(path, sizeof path, "%.*s/beaten.txt", coop_first_path_len(state), state);
        relay_cache_file(path);
        snprintf(path, sizeof path, "%.*s/catchup.txt", coop_first_path_len(state), state);   // Saito 2026-12-01: the world stays
        relay_world_file(path);
        snprintf(path, sizeof path, "%.*s/solo-areas.txt", coop_first_path_len(state), state);   // TASK-169: single-player areas
        relay_solo_file(path);
        if (!relay_serve_control(control, state)) server_log("coop server: cannot listen on the control port %d (127.0.0.1)", control);
        else server_log("coop server: world backups in %.*s/backups (before each join, the newest 100)%s", coop_first_path_len(state), state,
                        control ? "; reset/rollback on 127.0.0.1 control port (the server window on this PC)" : "");
    } else server_log("coop server: no --state-dir: the beaten list and the catch-up are not kept across a restart (no backups)");
    if (status && !relay_serve_status(status)) server_log("coop server: cannot listen on the status port %d (the window can't connect)", status);
    else if (status) server_log("coop server: status for the server window on port %d", status);
    relay_serve(port);
    server_log("coop server: cannot listen on port %d", port);
    return 1;
}
