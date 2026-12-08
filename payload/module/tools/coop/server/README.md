# totk-coop-server: the dedicated co-op server (TASK-116), run by the server app (TASK-143)

A small program with no game and no game files. It does what a hosting game's connection part does (the same code,
`runtime/coop_relay.c`): it takes up to **four** players, checks they run the same co-op version, gives them player ids
**1-4** and passes every line on to the others by the usual rules (objects only to players in the same map, a hit only to
the enemy's owner). Nobody has to host: every game joins as a guest. It runs on Linux (x86-64, glibc 2.17 or newer) and on
Windows 10/11 (TASK-150).

## What players see on a server
**The world reference (TASK-117):** the first player to join is the session's **world reference**: every game follows its
time of day, its weather and its Blood Moons, as guests follow a host. When it leaves, the player connected longest takes
over without a jump (its clock already follows), carrying on the Blood Moon count. The server window marks who it is.
**Resting** at a campfire, in a bed or at an inn moves the time of day **for everyone**: the reference's game takes the same
rest (its own setTime, so a Blood Moon at that midnight is put off as the game does it, never started inside the rest).
Everything players send themselves works as with a host: seeing each other (positions, gear, characters), shared progress
lines, kills, breaks, objects, Ultrahand/glue, devices, each player's own enemies, hits.
**Catch-up for late joiners (TASK-118):** the server keeps what a joining player needs (shared progress, Sage's Will chests,
abilities and story items, map stamps and pins, beaten placed enemies, staying and keyless breaks) from every player's lines and
gives it to each joiner before play starts; the first player on a new server sends its own snapshot to start it. **The server
keeps this world**: with nobody on, and across restarts, in `<app folder>/world/catchup.txt` (written when it changed, at most
every 30 s, when the last player leaves and when the server stops). The **beaten list** is kept beside it (`beaten.txt`),
emptied by the reference's Blood Moon (keyless breaks too). State folder: the app's `world/` (Settings can move it), or
`--state-dir DIR` for the program alone.
**Start a world from scratch:** **Reset world...** in the app (a copy is kept in Backups). Hosting in a game works exactly as
before (the host is the reference; a guest's rest moves the host's time too).

## The server app
The setup's **`server/`** folder is the whole server and is **portable**: the program (`totk-coop-server`, on Windows
`totk-coop-server.exe`), the window (`coop_server_view.py`), the theme (`sv_ttk/`) and, once it ran, its settings
(`server.json`) and its **world** (`world/`: `catchup.txt`, `beaten.txt`, `backups/`, `server.log`).
Start it with **TotK Recomp Multiplayer Server** (the add-on's starter: `totk-recomp-multiplayer-server` on Linux, which also
has an app-menu entry, `TotK Recomp Multiplayer Server.exe` on Windows).

Opening the app starts the server at once (`--no-start`: opens stopped). The window shows the server bar (running or
stopped, **Start / Stop / Restart**, **Settings...** for the game port, status port and world folder) above the players,
joins/leaves and world backups. **Stop** and **Restart** save the world first and disconnect everyone (their HUD label goes
Offline); Restart starts again with the same world. **Closing the window stops the server** (world saved); with players
connected it asks first. The server runs only while the app is open: it is a child of the window (it stops and saves when the
window's end of its stdin pipe closes, even if the window crashes), never a service.

**Updating:** updating the add-on keeps `server/world/` and `server/server.json`, so the world and settings stay; every player
needs the same co-op version as the server (an older one is turned away with a log line).

## Ports
TCP **5578** (players) and **5579** (the server window's read-only status); reset/rollback use 5580 on 127.0.0.1 only.
The PC running the server must accept TCP 5578 (and 5579 if someone watches it from another PC):
- **On a LAN:** allow the ports in the firewall (Windows asks the first time the server listens: allow it on private
  networks; Linux with ufw: `sudo ufw allow 5578:5579/tcp`).
- **Friends elsewhere:** the simplest and safest is a VPN that puts you on one network, such as **Tailscale** or ZeroTier:
  friends join the server PC's VPN address. **Port forwarding** TCP 5578 on the router to the server PC also works, but the
  server has **no password**: anyone who knows the address can join while it runs.

## Joining
In the co-op launcher, choose **Join** and type the server's address (as for a host): its LAN address, VPN address or (port
forwarding) public address or host name. Same as `TOTK_COOP=join:<address>:5578`.

## Seeing who is on it
`<setup>/totk-coop-server-view` (Linux) opens a window with each connected player (id, name, character, map, connected since,
address) and the last joins and leaves; it refreshes every two seconds. Type `<server address>` (status port 5579 is the
default) and press Connect; it remembers the address. `--once <address>` prints the same as text. On the server PC the app
shows the same.

## Options (the program alone: tests, a terminal)
`totk-coop-server [--port N] [--status-port N] [--control-port N] [--state-dir DIR] [--stdin-control] [--version]`: game port
(default 5578, or `TOTK_COOP_SERVER_PORT`), status port (default game port + 1; `0` turns it off), control port (status + 1),
world folder. It logs to stdout; Ctrl-C (Linux also SIGTERM; Windows also Ctrl-Break and closing its console) saves the world
and ends it; with `--stdin-control`, "stop" on stdin or stdin closing does the same (the app uses that).
