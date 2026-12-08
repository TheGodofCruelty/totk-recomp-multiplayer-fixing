# TotK Recomp Multiplayer

Online co-op for **TotK Recomp** (https://github.com/valentderah/totk-pc-recomp), the PC recompilation of *The Legend of
Zelda: Tears of the Kingdom*. Up to four players each play their own game with their own save, and the games share
one world.

**This is an add-on.** It contains no game code, no game files and no keys, and it decrypts nothing. First install
TotK Recomp from your own legally dumped copy of the game, following TotK Recomp's own instructions. The add-on then
adds co-op to that install and rebuilds the game there, using only files the install already holds. Your saves are not
touched: co-op games use their own saves (one per friend group), and starting TotK Recomp normally still plays alone.

It works together with the **VR for TotK Recomp** add-on: install either one, or both one after the other in any order.

No keys, dumps or game files are provided, and there is no help with copies not dumped from your own game and console.

## What you need

- **TotK Recomp 0.5.2, exactly this release**, installed and working:
  https://github.com/valentderah/totk-pc-recomp/releases/tag/v0.5.2. The add-on checks the version and refuses any
  other one. Each add-on release names the TotK Recomp release it is built for.
- **Windows 10 or 11 (64-bit), or Linux (x86-64)**. Windows and Linux players can play together.
- **The same add-on version on every player's PC**. A game or server with another version turns the player away and
  says why.
- About 2 GB of free disk space, and 5 to 15 minutes: the installer compiles the game's runtime on your PC, with the
  compiler that comes with TotK Recomp's setup.

## Installing

### Windows
1. Install the game with TotK Recomp's Windows setup (`TotK-Setup-0.5.2-windows.zip`, unzipped, `TotK-Setup.exe`),
   as its instructions describe. Start it once to check it works. Keep the unzipped setup folder.
2. Unzip `TotK-Recomp-Multiplayer-<version>-windows.zip` to a folder of your choice. Pick a place you can write to,
   such as your Games or Documents folder, not Program Files.
3. Run **`Install TotK Recomp Multiplayer.exe`**. The first time, it asks for your TotK Recomp setup folder (the
   one with `TotK-Setup.exe`). A window then shows each step. It finds your TotK Recomp install by itself, and you can
   pick another one there. Close the game before you press **Install**.
4. When it is done, start **`TotK Recomp Multiplayer.exe`** from the same folder (the co-op launcher).

### Linux
1. Install the game with TotK Recomp's AppImage (`TotK-Setup-0.5.2-x86_64-pgo.AppImage`), as its
   instructions describe. Start it once to check it works. Keep the AppImage.
2. Unpack the add-on: `unzip TotK-Recomp-Multiplayer-<version>-linux.zip` (or your file manager's Extract).
3. In the unpacked folder run **`./install.sh`**. It looks for the AppImage beside it, in `~/Downloads`,
   `~/Applications` and your home folder. Otherwise give the path: `./install.sh ~/somewhere/TotK-Setup-....AppImage`.
   It unpacks the AppImage next to the add-on (`--appimage-extract`; nothing runs from it but its Python), then opens
   the same installer window as on Windows.
4. Start **TotK Recomp Multiplayer** from the app menu, or `./totk-recomp-multiplayer` in the add-on folder.

### What the installer does
It keeps the add-on's files in your install, in `<your install>/addons/`, and makes a setup there: a copy of your
TotK Recomp setup with the add-on's files laid over it (and those of the VR add-on, if that is installed too). That
setup's installer, which is TotK Recomp's own with our changes, then rebuilds the game in your install: it compiles the
runtime on your PC and builds the co-op parts (the other players' figures and characters) from your game files. Nothing
reads your keys or your dump again.

If you run TotK Recomp's own setup on the install later, it builds plain TotK Recomp again: run the add-on installer
again afterwards.

## Playing

The launcher (the **TotK Recomp Launcher**) keeps **profiles**, one per save, for example one per friend group, so
different friend groups never mix saves. Your normal TotK Recomp saves are separate as well. A new profile starts a
fresh co-op save right after the opening.

In a profile, choose your player name and **character** (Link, Zelda, Riju, Tulin, Purah, Teba, Yona or Mineru;
the others see you as that character). Then choose a mode:

- **Host:** your game is the meeting point and the others join you. Your PC must accept TCP port **5578** (see
  below).
- **Join:** type the host's address, or the address of a co-op server.
- **Solo (no co-op):** the same save, played alone as normal TotK Recomp (no co-op at all). What you do solo is part of
  the save, and your friends' games catch up with it the next time you play together.

With the **VR for TotK Recomp** add-on installed too, the launcher shows a tick box **Launch in VR (SteamVR should be open
first)** above Play, in every mode: tick it (each profile remembers it) and start SteamVR before you press Play. Only your game starts in
VR; the others can play flat.

Press **Play**. Each player plays in their own game. While they are connected you see each other with your gear and
characters. The games share story and shrine progress, quests and their rewards, map stamps and pins, and the time of
day, weather and Blood Moons (the host's). They also share enemies beaten and things broken or built (Ultrahand, glue,
Zonai devices), and fights against bosses. Ore from a deposit you break goes to everyone online. Each save keeps its own
items and progress, and a player who joins later catches up with what the others did.

### A co-op server (optional)
With a server nobody has to host, and the world keeps going when players leave. Start **TotK Recomp Multiplayer
Server** on any PC (Windows: `TotK Recomp Multiplayer Server.exe`; Linux: app menu or
`./totk-recomp-multiplayer-server`). Everyone then **joins** its address. It needs no game files and runs on any PC.
For a PC without the game, the server is also a download of its own (TotK-Recomp-Multiplayer-Server-<version>-windows/-linux.zip):
unzip and run, nothing to install.
Details: `<your install>/addons/setup/server/README.md` after installing.

### Connecting over the internet
- **On one home network:** allow the game through the firewall. Windows asks the first time: allow it on private
  networks.
- **Friends elsewhere:** the simplest and safest way is a VPN that puts everyone on one network, such as
  **Tailscale** or ZeroTier. Everyone joins using the host's VPN address.
- **Port forwarding** TCP 5578 on the host's router also works. There is **no password**: anyone who knows your address
  can join while you host.

## Updating
Download the new add-on and unpack it over the old one (or into a new folder), then run the installer again. It
rebuilds your install with the new version, and keeps your profiles, saves and a server's world. When TotK Recomp
itself moves to a new release, wait for the add-on release that names it. All players update together.

## Removing
Run the installer again and press **Remove** (Linux without a window: `./install.sh --cli --remove`). It rebuilds your
install without co-op; with the VR add-on still installed, that stays. With no add-on left, your install is plain
TotK Recomp again. Then delete the add-on folder. On Linux the app-menu entries go too.
The launcher's profiles and their saves stay, in case you come back: `%LOCALAPPDATA%\totk-coop` on Windows, or
`~/.local/share/totk-coop` on Linux. Delete that folder to remove them. Settings are in
`%APPDATA%\totk-coop-launcher.json`, or `~/.config/totk-coop-launcher.json`.

## Problems
- **"this add-on is made for 0.5.2+... only"**: your TotK Recomp setup is another release. Get the one named above.
- **"not a TotK Recomp setup folder"**: choose the unzipped (Windows) or unpacked (Linux) TotK Recomp setup itself.
- **"not a finished TotK Recomp install"**: install and start the game with TotK Recomp first, then run the add-on
  installer again.
- **"made for TotK Recomp ..., not this setup: update that add-on too"**: the VR add-on in your install is for another
  release. Update both add-ons to versions for the same TotK Recomp release.
- **The install fails while compiling**: please send `addon-install.log`.
- **A friend is turned away**: you are on different add-on versions. Everyone updates to the same one.
- **Cannot connect**: check the address and port 5578, and the firewall or VPN on the host's PC.
- Logs: the add-on folder's `addon-install.log` (the installer) and your install's `logs/totk.log` (the game). Please
  include them in reports.

## Credits
- **TotK Recomp**: Valiantsin Dzerakh and contributors (MIT). This add-on is built on it and would not exist without it.
- **TotK Recomp Multiplayer**: Josh and Saito (MIT, `LICENSE.txt`).
- Third-party parts and their licences: `THIRD_PARTY_NOTICES.md`.

AI coded using Claude Code's latest models, and heavily play-tested and checked by human gamers and developers.

*The Legend of Zelda: Tears of the Kingdom* is a trademark of Nintendo. This project is not affiliated with, endorsed
by or sponsored by Nintendo. It is free and non-commercial.
