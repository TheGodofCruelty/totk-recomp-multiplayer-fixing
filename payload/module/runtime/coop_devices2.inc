// ---- Zonai devices on/off in every game, with physics sync v2 (Saito + Saito's Claude, 2026-11-29). Included by coop.c after
// coop_glue.inc. The old device sync (devices_send_tick, J-031/J-033) found copies of devices made during play through the old
// object sync (off with v2), only for 9 kinds, never for a part of a build (J-034: a switched copy pushed against the mirrored build)
// and never while moving: with v2 most devices were never switched in the other games. Here:
//  - every device (an actor with the on-state [[[actor+0x228]+0]+0x6a0]+0x38, dev_state), known by its v2 key (placement hash or
//    the spawn registry's key, p2_key), within DEV2_NEAR_M of Link; a part of a build too (the build has one owner and the glue is in
//    every game: a switched copy moves with its driven build, PROP-011);
//  - a change of on-state in any game goes out ("v <key> <state> <player>"; "on" again every DEV2_RESEND_S for a copy made later);
//  - the others switch their own with the game's message from Link's transceiver (dev_switch, the steering stick's 0x6b510000/1), and
//    remember the state they switched to, so that change is not sent back.
// TOTK_COOP_DEVICES2=0: off (the old V lines then run, as without v2).
//
// Glued groups (2026-11-30, Saito's play test: groups switched in weird ways, the wrong battery drained): a group is switched as one,
// only by the game's own group switch (a damage hit by a weapon or arrow, the steering stick held or let go: the build's update sends
// on/off/toggle to every device of the build, main+0x32f130..0x32f4c0, hooked at main+0x32f110 host_dev_group), never by watching
// device states. The game where that happened sends the group's new state once its devices have it ("v <key> <st> <player> g", key of
// one of its devices); its player switched it, so its battery pays and the group runs free in the others' games, which set every
// device of their copy to that state. The last player to switch it pays. Lone devices (no build) keep the per-device path below.
#define DEV2_MAX 64
#define DEV2_NEAR_M 80.0f
#define DEV2_RESEND_S 3.0
// mine: this game's player switched it last (d2: a copy's "on" resend made the host's own device free, so it stopped draining the
// host's battery): only the switcher's game resends "on", and a line never frees a device this game's player switched.
// sst: the state this game last sent (2026-11-30 m8: the on-state byte is not 0/1 only, an "off" left it nonzero for a while, so
// a resend keyed on the byte said "on" again; the resend now follows what was sent).
static struct { uint64_t key, a; int st, expect, mine, sst; double sent; } g_dev2[DEV2_MAX];   // the game thread
static int g_ndev2;
static struct { uint64_t key; int st, from; } g_dev2_in[32];   // v lines in (g_lock)
static int g_ndev2_in;

// Devices another player switched on, here (2026-11-29, both batteries drained in d1: the copy, switched on through this game's Link,
// was the player's to pay). coop_hooks.c host_gear_user makes them user 2 (free) in the gear update; read on the game's threads without
// the lock (a short list of actor addresses). A switch by this game's own player makes it ours again (it pays).
#define DEV2_FREE 64
static volatile uint64_t g_dev2_free[DEV2_FREE];
// fix/coop-build-owner (Saito 2026-12-05): the device's key with it. Autobuild remakes a build's parts and the game hands out the same
// actor addresses again (the stick a001f0190000000f and its successor ...12 both at 0x1c6147218): a new fan at an old free fan's address
// "ran free" before anyone had switched it. dev2_free_check drops entries whose address now holds another thing.
static uint64_t g_dev2_free_key[DEV2_FREE];   // the game thread
static void dev2_free_set(uint64_t a, int on) {   // the game thread
    int k = -1;
    for (int i = 0; i < DEV2_FREE; i++) if (g_dev2_free[i] == a) k = i;
    if (on && k < 0) for (int i = 0; i < DEV2_FREE && k < 0; i++) if (!g_dev2_free[i]) k = i, g_dev2_free[i] = a;
    if (on && k >= 0) g_dev2_free_key[k] = p2_key(a);
    if (!on && k >= 0) g_dev2_free[k] = 0, g_dev2_free_key[k] = 0;
}
static void dev2_free_check(void) {   // the game thread (devices2_tick, 4 times a second)
    for (int i = 0; i < DEV2_FREE; i++)
        if (g_dev2_free[i] && p2_key(g_dev2_free[i]) != g_dev2_free_key[i]) {
            rt_log("coop: devices2: actor %#llx no longer holds device %016llx: not free any more", (unsigned long long)g_dev2_free[i],
                   (unsigned long long)g_dev2_free_key[i]);
            g_dev2_free[i] = 0, g_dev2_free_key[i] = 0;
        }
}
int coop_dev_free(uint64_t actor) {   // the game's threads, every frame per device the player would pay for
    for (int i = 0; i < DEV2_FREE; i++)
        if (g_dev2_free[i] == actor) {
            static volatile uint64_t told[16];   // once per device (2026-11-30: which devices ran free here, for the loose-device check)
            int seen = 0;
            for (int k = 0; k < 16; k++) if (told[k] == actor) seen = 1;
            if (!seen) {
                static volatile int tn;
                told[tn++ & 15] = actor;
                rt_log("coop: devices2: device %#llx runs free here (the other player's switch): this game's battery doesn't pay", (unsigned long long)actor);
            }
            return 1;
        }
    return 0;
}
static int dev2_on(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = cfg_get("TOTK_COOP_DEVICES2");
        on = p2_enabled() && !(e && *e == '0');
        rt_log("coop: devices2: device on/off by key %s", on ? "on" : "off (the old V lines)");
    }
    return on;
}
// ---- fix/coop-build-owner (Saito 2026-12-05, 3 players: "I grab the stick to control them and it completely breaks itself").
// Saito's log: his build (fans a001f019...11/13 + stick ...12, his own) was at rest, then the other games sent "off"/"on" for its
// fans; each such line made his game give the whole build away (m9: the switching game runs the build) and follow their copy, which
// nobody steered there: 5 m snaps, the glue torn, a fan destroyed. And riding the stick never counted as holding the build (p2_held_cb
// knew only Ultrahand, Recall, Autobuild and a held build), so the driver's game made no claim while it steered.
// Now (game events only):
//  - every switch message carries its sender's transceiver id (host_dev_msg, static read of the queue's dispatcher): a switch is this
//    game's player's only when this game's Link sent it or a part of the same build did (its steering stick's On/Off, the build's group
//    switch). Anything else on another game's build is that game's copy doing its own thing: applied here, not sent, not taken.
//  - a part of the build switching its devices on = this game's player holds its steering stick: the build is DRIVEN here until the
//    same build's Off (let go). p2_held_cb counts a driven build as held: its poses go out with held = 1, which beats a game that only
//    sees it moving (PROP-011); both holding: the lower player id, as for Ultrahand.
//  - while a build is driven here another game's switch line is neither applied to it nor makes this game give it away.
#define DRIVE_MAX 8
static struct { uint64_t build, part, key; } g_drive[DRIVE_MAX];   // the game thread: builds driven here, the part that switched them
static int g_ndrive;
static int dev2_driven_here(uint64_t build) {   // the game thread
    if (!build) return 0;
    for (int i = 0; i < g_ndrive; i++) if (g_drive[i].build == build) return 1;
    return 0;
}
static void drive_set(uint64_t build, uint64_t part, int on, const char *pname) {
    int i = 0;
    while (i < g_ndrive && g_drive[i].build != build) i++;
    if (on && i == g_ndrive && g_ndrive < DRIVE_MAX) {
        g_drive[i].build = build, g_drive[i].part = part, g_drive[i].key = p2_key(part), g_ndrive++;
        rt_log("coop: devices2: build %#llx driven here (%s switched it on): held by this game's player until it lets go", (unsigned long long)build, pname);
    } else if (!on && i < g_ndrive) {
        g_drive[i] = g_drive[--g_ndrive];
        rt_log("coop: devices2: build %#llx let go here (%s switched it off)", (unsigned long long)build, pname);
    }
}
static void drive_check(void) {   // the game thread: a driven build whose switching part is gone (or now another thing) is let go
    for (int i = 0; i < g_ndrive; i++)
        if (p2_key(g_drive[i].part) != g_drive[i].key || actor_build(g_drive[i].part) != g_drive[i].build) {
            rt_log("coop: devices2: build %#llx let go here (its switching part is gone)", (unsigned long long)g_drive[i].build);
            g_drive[i--] = g_drive[--g_ndrive];
        }
}
// Who sent a switch to device a: 1 = this game's Link, 2 = a part of a's build (name in out), 0 = something else (out: its id).
typedef struct { uint64_t build, part; uint32_t id; } SenderWalk;
static int sender_cb(uint64_t x, const char *name, void *ctx) {
    SenderWalk *w = ctx;
    (void)name;
    uint32_t id = 0;
    if (!w->part && actor_build(x) == w->build && rd(x + 0x380, &id, 4) && id == w->id) w->part = x;
    return 0;
}
// TASK-174 (a guest's switches on the host's build did nothing there but drained his battery): a sender outside the device's build
// that is a steering stick within STICK_NEAR_M of this game's Link: his own grip on a stick that this game has in another build (the
// bond joining them was never applied here: sent once, dropped while the parts weren't loaded). His switch: shared and taken, as with
// a stick in the same build. 1 = so (out: its name).
#define STICK_NEAR_M 3.0f
typedef struct { uint32_t id; uint64_t a; } StickWalk;
static int stick_cb(uint64_t x, const char *name, void *ctx) {
    StickWalk *w = ctx;
    uint32_t id = 0;
    if (!w->a && !strncmp(name, "SpObj_ControlStick", 18) && rd(x + 0x380, &id, 4) && id == w->id) w->a = x;
    return 0;
}
static int dev2_own_stick(uint32_t sender, char *out, size_t cap) {
    StickWalk w = {sender, 0};
    each_actor(stick_cb, &w);
    uint64_t link = player_actor();
    float p[3], q[3];
    if (!w.a || !link || !rd(w.a + POS_AT, p, 12) || !rd(link + POS_AT, q, 12)) return 0;
    float d2 = (p[0] - q[0]) * (p[0] - q[0]) + (p[1] - q[1]) * (p[1] - q[1]) + (p[2] - q[2]) * (p[2] - q[2]);
    if (d2 > STICK_NEAR_M * STICK_NEAR_M) return 0;
    char nm[48] = "?";
    actor_name(w.a, nm);
    snprintf(out, cap, "%s", nm);
    return 1;
}
static int dev2_sender(uint64_t a, uint32_t sender, uint64_t *part, char *out, size_t cap) {
    uint64_t link = player_actor();
    uint32_t lid = 0;
    *part = 0;
    if (link && rd(link + 0x380, &lid, 4) && lid == sender) { snprintf(out, cap, "Link"); return 1; }
    uint64_t b = actor_build(a);
    if (b) {
        SenderWalk w = {b, 0, sender};
        each_actor(sender_cb, &w);
        if (w.part) {
            char nm[48] = "?";
            actor_name(w.part, nm);
            *part = w.part;
            snprintf(out, cap, "%s", nm);
            return 2;
        }
    }
    snprintf(out, cap, "sender %#x", sender);
    return 0;
}

// ---- glued groups
#define DEVG_MAX 32
static struct { uint64_t build; int act; } g_devg_last[DEVG_MAX];   // per build, the action its requests asked last (writes under g_lock)
static int g_ndevg_last;
static struct { uint64_t build, flags; int act; } g_devg_ev[16];   // new group switches this game made (g_lock)
static int g_ndevg_ev;
static struct { uint64_t key; int st, from; } g_devg_in[16];   // groups another game switched (g_lock)
static int g_ndevg_in;
// host_dev_group (the build's update, any thread): only a change of the requested action is an event (the bits may stay set).
void coop_dev_group(uint64_t build, uint64_t v) {
    if (!g_role || !build || 1) return;   // 2026-11-30: off, the device message hook (coop_dev_msg) carries every switch, a group's too
    int act = ((v >> 33 & 1) || (v >> 25 & 1)) ? 0 : (((v >> 5 & 1) || (v >> 11 & 1)) && (v >> 21 & 1)) ? 1 : (v >> 27 & 1) ? 3 : -1;
    int k = 0, n = g_ndevg_last;
    while (k < n && g_devg_last[k].build != build) k++;
    if (k < n ? g_devg_last[k].act == act : act < 0) return;   // no change (the fast path, no lock)
    plat_mutex_lock(&g_lock);
    k = 0;
    while (k < g_ndevg_last && g_devg_last[k].build != build) k++;
    if (k == g_ndevg_last) k = g_ndevg_last < DEVG_MAX ? g_ndevg_last++ : (int)(build >> 4) % DEVG_MAX;
    g_devg_last[k].build = build, g_devg_last[k].act = act;
    if (act >= 0 && g_ndevg_ev < 16) g_devg_ev[g_ndevg_ev].build = build, g_devg_ev[g_ndevg_ev].flags = v, g_devg_ev[g_ndevg_ev++].act = act;
    plat_mutex_unlock(&g_lock);
}
typedef struct { uint64_t build; uint64_t a[DEV2_MAX]; int n; } DevGScan;
static int devg_scan(uint64_t a, const char *name, void *ctx) {
    (void)name;
    DevGScan *d = ctx;
    if (d->n < DEV2_MAX && actor_build(a) == d->build && dev_state(a) >= 0) d->a[d->n++] = a;
    return 0;
}
static int devg_devices(uint64_t build, DevGScan *d) {   // the game thread: the devices of a build
    memset(d, 0, sizeof *d);
    d->build = build;
    if (build) each_actor(devg_scan, d);
    return d->n;
}
static int devg_state(const DevGScan *d) {   // 1 all on, 0 all off, -1 mixed or none
    int on = 0, off = 0;
    for (int i = 0; i < d->n; i++) dev_state(d->a[i]) ? on++ : off++;
    return d->n && !off ? 1 : d->n && !on ? 0 : -1;
}
// The groups this game switched, waiting for their devices to take the new state (the messages are handled on later frames), and the
// groups set from another game's line (expect: a switch request the game makes for them then is ours, not the player's).
#define DEVG_WAIT_FRAMES 90   // a switch that changes nothing in 1.5 s (no battery, a device that refused) is dropped
static struct { uint64_t build; int act, pre, frames, n; uint64_t flags; uint64_t a[DEV2_MAX]; signed char st0[DEV2_MAX]; } g_devg_wait[16];
static int g_ndevg_wait;
static struct { uint64_t build; int st; } g_devg_expect[16];
static int g_ndevg_expect;
static struct { uint64_t build, key; int st; double sent; } g_devg_mine[16];   // groups this game's player switched last (it pays; "on" resent)
static int g_ndevg_mine;
static void devg_set_mine(uint64_t build, uint64_t key, int st, double wall, int mine) {
    int k = 0;
    while (k < g_ndevg_mine && g_devg_mine[k].build != build) k++;
    if (!mine) { if (k < g_ndevg_mine) g_devg_mine[k] = g_devg_mine[--g_ndevg_mine]; return; }
    if (k == g_ndevg_mine) { if (g_ndevg_mine == 16) k = 0; else g_ndevg_mine++; }
    g_devg_mine[k].build = build, g_devg_mine[k].key = key, g_devg_mine[k].st = st, g_devg_mine[k].sent = wall;
}
// TASK-169: a device (or a device of a build) that is local here: its switches are not sent, the others' not applied.
static int dev2_local(uint64_t key, uint64_t a) {
    if (!a) a = sp_known(key) ? sp_actor(key) : p2_actor_of(key, p2_wall(), NULL);
    if (!a || !solo_actor_why(a, "(device)")) return 0;
    solo_key_mark(key);
    return 1;
}
static void devg_send(uint64_t key, int st) {
    if (dev2_local(key, 0)) return;   // TASK-169
    char line[80];
    int n = snprintf(line, sizeof line, "v %llx %d %d g\n", (unsigned long long)key, st ? 1 : 0, my_id());
    plat_mutex_lock(&g_lock);
    p2_out(line, n);
    plat_mutex_unlock(&g_lock);
}
static void devg_tick(Cpu *c, double wall) {
    static struct { uint64_t build, flags; int act; } ev[16];
    int nev;
    plat_mutex_lock(&g_lock);
    nev = g_ndevg_ev, memcpy(ev, g_devg_ev, sizeof ev[0] * (size_t)nev), g_ndevg_ev = 0;
    plat_mutex_unlock(&g_lock);
    DevGScan d;
    for (int e = 0; e < nev; e++) {   // a group switch made here: wait for its devices
        int k = 0;
        while (k < g_ndevg_wait && g_devg_wait[k].build != ev[e].build) k++;
        if (k == g_ndevg_wait) { if (g_ndevg_wait == 16) continue; g_ndevg_wait++; }
        devg_devices(ev[e].build, &d);
        g_devg_wait[k].build = ev[e].build, g_devg_wait[k].act = ev[e].act, g_devg_wait[k].flags = ev[e].flags, g_devg_wait[k].frames = 0;
        g_devg_wait[k].pre = devg_state(&d);
        // its devices now, with their states: the build object can be replaced (a grab), and a steering stick's own state never follows
        // the others (m6: "mixed", never sent), so done = one of these changed
        g_devg_wait[k].n = d.n;
        for (int i = 0; i < d.n; i++) g_devg_wait[k].a[i] = d.a[i], g_devg_wait[k].st0[i] = (signed char)dev_state(d.a[i]);
        rt_log("coop: devices2: group %#llx: switch request %s (flags %#llx, %d devices, %s now)", (unsigned long long)ev[e].build,
               ev[e].act == 1 ? "on" : ev[e].act == 0 ? "off" : "toggle", (unsigned long long)ev[e].flags, d.n,
               g_devg_wait[k].pre == 1 ? "on" : g_devg_wait[k].pre == 0 ? "off" : "mixed");
    }
    for (int k = 0; k < g_ndevg_wait; k++) {
        int st = -1, act = g_devg_wait[k].act;
        d.n = 0, d.build = g_devg_wait[k].build;
        for (int i = 0; i < g_devg_wait[k].n; i++) {
            int s1 = dev_state(g_devg_wait[k].a[i]);
            if (s1 < 0) continue;   // gone
            d.a[d.n++] = g_devg_wait[k].a[i];
            if (s1 != g_devg_wait[k].st0[i] && (act == 3 || s1 == act)) st = s1;   // this one took the switch
        }
        int done = st >= 0;
        if (!done) {
            if (++g_devg_wait[k].frames >= DEVG_WAIT_FRAMES || !d.n) {
                rt_log("coop: devices2: group %#llx: the switch changed nothing here (%d devices): not sent", (unsigned long long)g_devg_wait[k].build, d.n);
                g_devg_wait[k--] = g_devg_wait[--g_ndevg_wait];
            }
            continue;
        }
        uint64_t build = g_devg_wait[k].build;
        g_devg_wait[k--] = g_devg_wait[--g_ndevg_wait];
        int x = 0;
        while (x < g_ndevg_expect && g_devg_expect[x].build != build) x++;
        if (x < g_ndevg_expect && g_devg_expect[x].st == st) {   // the switch we made from another player's line: theirs
            g_devg_expect[x] = g_devg_expect[--g_ndevg_expect];
            continue;
        }
        if (x < g_ndevg_expect) g_devg_expect[x] = g_devg_expect[--g_ndevg_expect];
        int driven = 0;   // a build another game drives now: its impacts here are the drive's, not a hit (as for lone devices)
        plat_mutex_lock(&g_lock);
        for (int i = 0; i < d.n && !driven; i++) {
            uint64_t kk = p2_key(d.a[i]);
            for (int f = 0; f < g_np2f && !driven && kk; f++) driven = g_p2f[f].ph == kk && !g_p2f[f].resting;
        }
        plat_mutex_unlock(&g_lock);
        if (driven) {
            int back = st ? 0 : 1;
            for (int i = 0; i < d.n; i++) dev_switch(c, d.a[i], back);
            if (g_ndevg_expect < 16) g_devg_expect[g_ndevg_expect].build = build, g_devg_expect[g_ndevg_expect++].st = back;
            rt_log("coop: devices2: group %#llx switched %s here while another game drives it: not a hit, switched back", (unsigned long long)build,
                   st ? "on" : "off");
            continue;
        }
        uint64_t key = 0;
        for (int i = 0; i < d.n && !key; i++) key = p2_key(d.a[i]);
        for (int i = 0; i < d.n; i++) dev2_free_set(d.a[i], 0);   // this game's player switched it: its battery pays
        for (int i = 0; i < g_ndev2; i++)
            for (int j = 0; j < d.n; j++) if (g_dev2[i].a == d.a[j]) g_dev2[i].st = st, g_dev2[i].expect = -1, g_dev2[i].mine = 0;
        devg_set_mine(build, key, st, wall, 1);
        if (!key) {
            rt_log("coop: devices2: group %#llx switched %s here (%d devices): not shared (no device with a key)", (unsigned long long)build, st ? "on" : "off", d.n);
            continue;
        }
        devg_send(key, st);
        rt_log("coop: devices2: group %#llx switched %s here (%d devices, key %016llx): to the others, our battery pays", (unsigned long long)build,
               st ? "on" : "off", d.n, (unsigned long long)key);
    }
    for (int k = 0; k < g_ndevg_mine; k++)   // on: again every DEV2_RESEND_S (a copy made later, a player who joined later)
        if (g_devg_mine[k].st && g_devg_mine[k].key && wall - g_devg_mine[k].sent >= DEV2_RESEND_S) devg_send(g_devg_mine[k].key, 1), g_devg_mine[k].sent = wall;
    static struct { uint64_t key; int st, from; } in[16];
    int nin;
    plat_mutex_lock(&g_lock);
    nin = g_ndevg_in, memcpy(in, g_devg_in, sizeof in[0] * (size_t)nin), g_ndevg_in = 0;
    plat_mutex_unlock(&g_lock);
    for (int k = 0; k < nin; k++) {   // another player's group switch: every device of our copy, theirs to pay
        uint64_t a = sp_known(in[k].key) ? sp_actor(in[k].key) : p2_actor_of(in[k].key, wall, NULL), build = a ? actor_build(a) : 0;
        if (!a || dev2_local(in[k].key, a)) continue;   // TASK-169: local here
        if (dev2_driven_here(build)) {   // fix/coop-build-owner: this game's player steers it: its switches are this game's
            rt_log("coop: devices2: player %d's group switch for build %#llx not applied: driven here", in[k].from, (unsigned long long)build);
            continue;
        }
        if (!build) { d.n = 1, d.a[0] = a, d.build = 0; } else devg_devices(build, &d);
        devg_set_mine(build, 0, 0, wall, 0);   // the other player's now
        int changed = 0;
        for (int i = 0; i < d.n; i++) {
            if (in[k].st) dev2_free_set(d.a[i], 1);
            if ((dev_state(d.a[i]) != 0) != (in[k].st != 0)) dev_switch(c, d.a[i], in[k].st != 0), changed++;
        }
        if (!in[k].st) for (int i = 0; i < d.n; i++) dev2_free_set(d.a[i], 0);
        if (build && changed) {
            int x = 0;
            while (x < g_ndevg_expect && g_devg_expect[x].build != build) x++;
            if (x == g_ndevg_expect && g_ndevg_expect < 16) g_ndevg_expect++;
            if (x < 16) g_devg_expect[x].build = build, g_devg_expect[x].st = in[k].st ? 1 : 0;
        }
        if (changed)
            rt_log("coop: devices2: player %d switched a group %s (key %016llx): %d of %d devices here switched, free here", in[k].from,
                   in[k].st ? "on" : "off", (unsigned long long)in[k].key, changed, d.n);
    }
}

// ---- the game's switch messages (2026-11-30, Saito: a device switches only when the game switches it - a damage hit by a weapon or an
// arrow, the steering stick held or let go - never by watching its state). Every switch the game makes reaches the device's message
// handler (a build's group switch sends one per device, the stick too, and so does our own dev_switch): coop_dev_msg notes it with the
// device's state then; once the state changed, the switch is this game's player's (sent, its battery pays), unless it is the one we
// made from another player's line (expect) or another game drives the device now (its impacts here: switched back).
static struct { uint64_t a; uint32_t type, sender; int st0; } g_devm_ev[64];   // (g_lock)
static int g_ndevm_ev;
void coop_dev_msg(uint64_t actor, uint32_t type, uint32_t sender) {   // any thread
    if (!g_role || !dev2_on() || !actor) return;
    int st0 = dev_state(actor);
    plat_mutex_lock(&g_lock);
    int k = 0;
    while (k < g_ndevm_ev && g_devm_ev[k].a != actor) k++;
    if (k == g_ndevm_ev && g_ndevm_ev < 64) g_ndevm_ev++, g_devm_ev[k].a = actor, g_devm_ev[k].st0 = st0;   // new: its state now
    if (k < g_ndevm_ev) g_devm_ev[k].type = type, g_devm_ev[k].sender = sender;   // a newer message for one noted this frame keeps the first state
    plat_mutex_unlock(&g_lock);
}
#define DEVM_WAIT_FRAMES 90
// A loose device's hit switch (coop_hooks.c host_dev_switch, any thread; Fable loose-device-re 2026-11-30): a hit never becomes a
// message, so the message path never saw it (no sync, and a device the other player had switched stayed free here: no drain).
static struct { uint64_t a; int st; } g_devh_ev[32];   // (g_lock)
static int g_ndevh_ev;
void coop_dev_switched(uint64_t actor, int on, int now, uint8_t m40, uint8_t m9c, uint8_t g8d) {
    if (!g_role || !dev2_on() || !actor) return;
    static int said;
    int hit = !(m40 & 3) && !(m9c & 0x80) && (g8d & 2) && now == on;
    if (said < 60) said++, rt_log("coop: devices2: switch call: actor %#llx asked %s -> %s, message bits %#x %#x, gear %#x: %s", (unsigned long long)actor,
                                 on ? "on" : "off", now ? "on" : "off", m40, m9c, g8d, hit ? "a hit" : "not a hit");
    if (!hit) return;
    plat_mutex_lock(&g_lock);
    if (g_ndevh_ev < 32) g_devh_ev[g_ndevh_ev].a = actor, g_devh_ev[g_ndevh_ev++].st = on;
    plat_mutex_unlock(&g_lock);
}
static struct { uint64_t a; uint32_t type, sender; int st0, frames; } g_devm_wait[64];
static int g_ndevm_wait;
static int dev2_slot(uint64_t a, uint64_t key, int st, double wall) {   // this device's row (made when new), -1 full
    int i = 0;
    while (i < g_ndev2 && g_dev2[i].a != a) i++;
    if (i == g_ndev2) {
        if (g_ndev2 == DEV2_MAX) return -1;
        g_ndev2++;
    } else if (g_dev2[i].key == key) return i;
    // new, or the address now holds another thing (fix/coop-build-owner: an old row's expect swallowed the new device's switch)
    g_dev2[i].key = key, g_dev2[i].a = a, g_dev2[i].st = st, g_dev2[i].expect = -1, g_dev2[i].mine = 0, g_dev2[i].sst = -1, g_dev2[i].sent = wall;
    return i;
}
static void dev2_send(uint64_t key, int st);
// m9 (2026-11-30, Saito): the player who switches a device runs it, like a grab - the host steered a build the guest had glued last,
// the copy's switch was taken for a bump and switched back (off, then on again). Ownership now follows the switch: the switching game
// takes the device and its whole build (glue_build_owner), each other game gives them up when the switch line arrives and follows.
// sent = 1: the old owner's lines still in flight must not count as "another game set it moving first" (p2: !sent ends ownership).
static int dev2_own(uint64_t a, uint64_t key, int take) {   // the game thread; returns how many parts
    int n = actor_build(a) ? glue_build_owner(a, a, take) : (take ? (glue_take(key, a), 1) : (glue_give(key), 1));
    if (take)
        for (int i = 0; i < g_np2o; i++)
            if (g_p2o[i].ph == key || (actor_build(a) && actor_build(g_p2o[i].a) == actor_build(a))) g_p2o[i].sent = 1, g_p2o[i].still_since = 0;
    return n;
}
// One switch this game's player made (the game's switch message, or a loose device's hit): to the others, our player pays, our
// player's game runs the device and its build.
// sender: the message's sender transceiver id (has_sender 0: a hit, no message).
static void devm_switched(Cpu *c, double wall, uint64_t a, int st, const char *why, int has_sender, uint32_t sender) {
    (void)c;
    uint64_t key = p2_key(a);
    char nm[48] = "";
    actor_name(a, nm);
    if (!key) { rt_log("coop: devices2: %s switched %s here (%s): not shared (no key)", nm, st ? "on" : "off", why); return; }
    if (dev2_local(key, a)) return;   // TASK-169: local here (its own log line said why)
    int i = dev2_slot(a, key, st, wall);
    if (i < 0) return;
    if (g_dev2[i].expect == st) { g_dev2[i].st = st, g_dev2[i].expect = -1; return; }   // the switch we made from another player's line
    int driven = 0;
    plat_mutex_lock(&g_lock);
    for (int f = 0; f < g_np2f && !driven; f++) driven = g_p2f[f].ph == key;
    plat_mutex_unlock(&g_lock);
    uint64_t build = actor_build(a);
    if (has_sender && build) {   // fix/coop-build-owner: whose switch it is
        uint64_t part = 0;
        char who[48];
        int cls = dev2_sender(a, sender, &part, who, sizeof who);
        if (cls == 2) drive_set(build, part, st, who);   // its steering stick (or the build's own group switch): held / let go here
        else if (cls == 0 && !p2_is_mine(key) && dev2_own_stick(sender, who, sizeof who)) {   // TASK-174
            rt_log("coop: devices2: %s (%016llx) switched %s here by %s, which this game's Link holds (its build here is split: a bond not "
                   "applied): this player's switch", nm, (unsigned long long)key, st ? "on" : "off", who);
        } else if (cls == 0 && !p2_is_mine(key)) {   // another game's build, switched by its copy here: theirs, not this player's
            g_dev2[i].st = st;
            rt_log("coop: devices2: %s (%016llx) switched %s here by %s, not by this game's player: another game's build, not sent, not taken (%s)",
                   nm, (unsigned long long)key, st ? "on" : "off", who, why);
            return;
        }
        rt_log("coop: devices2: %s (%016llx) switch %s here sent by %s", nm, (unsigned long long)key, st ? "on" : "off", who);
    }
    int parts = dev2_own(a, key, 1);   // this game's player switched it: theirs to run (the whole build)
    if (driven)
        rt_log("coop: devices2: %s (%016llx) switched here while another game had it: %d part(s) ours now", nm, (unsigned long long)key, parts);
    g_dev2[i].st = st, g_dev2[i].expect = -1, g_dev2[i].mine = 1, g_dev2[i].key = key;
    dev2_free_set(a, 0);   // this game's player switched it: its battery pays
    dev2_send(key, st), g_dev2[i].sent = wall, g_dev2[i].sst = st;
    rt_log("coop: devices2: %s (%016llx) switched %s here (%s%s): to the others, our battery pays", nm,
           (unsigned long long)key, st ? "on" : "off", why, actor_build(a) ? ", in a build" : "");
}
static void devm_tick(Cpu *c, double wall) {
    static struct { uint64_t a; uint32_t type, sender; int st0; } ev[64];
    int nev;
    plat_mutex_lock(&g_lock);
    nev = g_ndevm_ev, memcpy(ev, g_devm_ev, sizeof ev[0] * (size_t)nev), g_ndevm_ev = 0;
    plat_mutex_unlock(&g_lock);
    for (int e = 0; e < nev; e++) {
        int k = 0;
        while (k < g_ndevm_wait && g_devm_wait[k].a != ev[e].a) k++;
        if (k == g_ndevm_wait) {
            if (g_ndevm_wait == 64) continue;
            g_ndevm_wait++, g_devm_wait[k].st0 = ev[e].st0;
        }
        g_devm_wait[k].a = ev[e].a, g_devm_wait[k].type = ev[e].type, g_devm_wait[k].sender = ev[e].sender, g_devm_wait[k].frames = 0;
    }
    for (int k = 0; k < g_ndevm_wait; k++) {
        uint64_t a = g_devm_wait[k].a;
        int st = dev_state(a);
        if (st < 0 || st == g_devm_wait[k].st0) {   // gone, or not (yet) switched
            if (st < 0 || ++g_devm_wait[k].frames >= DEVM_WAIT_FRAMES) g_devm_wait[k--] = g_devm_wait[--g_ndevm_wait];
            continue;
        }
        uint32_t type = g_devm_wait[k].type, sender = g_devm_wait[k].sender;
        int raw0 = g_devm_wait[k].st0, raw = st;
        g_devm_wait[k--] = g_devm_wait[--g_ndevm_wait];
        // The message says the direction (on 0x6b510000, off 0x6b510001, toggle 0x6b510003: the other of before); the state byte
        // only says that the device reacted (m8: it has more values than 0/1, "off" moved it 1 -> nonzero).
        st = type == 0x6b510000u ? 1 : type == 0x6b510001u ? 0 : !raw0;
        char why[64];
        snprintf(why, sizeof why, "message %#x, byte %d -> %d", type, raw0, raw);
        devm_switched(c, wall, a, st, why, 1, sender);
    }
    static struct { uint64_t a; int st; } hv[32];
    int nh;
    plat_mutex_lock(&g_lock);
    nh = g_ndevh_ev, memcpy(hv, g_devh_ev, sizeof hv[0] * (size_t)nh), g_ndevh_ev = 0;
    plat_mutex_unlock(&g_lock);
    for (int k = 0; k < nh; k++) devm_switched(c, wall, hv[k].a, hv[k].st, "a hit, no message", 0, 0);
}

static void dev2_line(const char *line) {   // network threads
    unsigned long long key = 0;
    int st = 0, from = -1;
    char g = 0;
    if (!dev2_on() || sscanf(line, "v %llx %d %d %c", &key, &st, &from, &g) < 3 || from == my_id()) return;
    plat_mutex_lock(&g_lock);
    if (solo_key_skip_locked(key)) { plat_mutex_unlock(&g_lock); return; }   // TASK-169: local here
    if (g == 'g') {   // a glued group's switch
        if (g_ndevg_in < 16) g_devg_in[g_ndevg_in].key = key, g_devg_in[g_ndevg_in].st = st, g_devg_in[g_ndevg_in++].from = from;
        plat_mutex_unlock(&g_lock);
        return;
    }
    int k = 0;
    while (k < g_ndev2_in && g_dev2_in[k].key != key) k++;   // the newest state per device
    if (k == g_ndev2_in && g_ndev2_in < 32) g_ndev2_in++;
    if (k < g_ndev2_in) g_dev2_in[k].key = key, g_dev2_in[k].st = st, g_dev2_in[k].from = from;
    plat_mutex_unlock(&g_lock);
}
typedef struct { float me[3]; uint64_t a[DEV2_MAX]; int n; } Dev2Scan;
static int dev2_scan(uint64_t a, const char *name, void *ctx) {
    (void)name;
    Dev2Scan *d = ctx;
    float p[3];
    if (d->n >= DEV2_MAX || dev_state(a) < 0 || !rd(a + POS_AT, p, 12)) return 0;
    float dx = p[0] - d->me[0], dy = p[1] - d->me[1], dz = p[2] - d->me[2];
    if (dx * dx + dy * dy + dz * dz < DEV2_NEAR_M * DEV2_NEAR_M) d->a[d->n++] = a;
    return 0;
}
static void dev2_send(uint64_t key, int st) {
    if (dev2_local(key, 0)) return;   // TASK-169
    char line[80];
    int n = snprintf(line, sizeof line, "v %llx %d %d\n", (unsigned long long)key, st ? 1 : 0, my_id());
    plat_mutex_lock(&g_lock);
    p2_out(line, n);
    plat_mutex_unlock(&g_lock);
}
static void devices2_tick(Cpu *c) {
    if (!g_role || !dev2_on()) return;
    double wall = p2_wall();
    devg_tick(c, wall);
    devm_tick(c, wall);
    static double next;
    if (wall >= next) {   // this game's devices: changes out
        next = wall + 0.25;
        uint64_t link = player_actor();
        Dev2Scan d;
        memset(&d, 0, sizeof d);
        if (link && rd(link + POS_AT, d.me, 12)) each_actor(dev2_scan, &d);
        dev2_free_check(), drive_check();   // fix/coop-build-owner
        for (int i = 0; i < g_ndev2; i++) {   // gone or far: forgotten
            int here = 0;
            for (int j = 0; j < d.n && !here; j++) here = d.a[j] == g_dev2[i].a;
            if (!here || p2_key(g_dev2[i].a) != g_dev2[i].key) dev2_free_set(g_dev2[i].a, 0), g_dev2[i--] = g_dev2[--g_ndev2];
        }
        for (int j = 0; j < d.n; j++) {
            uint64_t a = d.a[j], key = p2_key(a);
            int st = dev_state(a) ? 1 : 0;
            if (!key) continue;   // not shared (no key): nothing to switch in the others
            int i = 0;
            while (i < g_ndev2 && g_dev2[i].a != a) i++;
            if (i == g_ndev2) {   // new here: as it is (a device found off is no news; found on, it is said)
                if (g_ndev2 == DEV2_MAX) continue;
                g_dev2[i].key = key, g_dev2[i].a = a, g_dev2[i].st = st, g_dev2[i].expect = -1, g_dev2[i].mine = 0, g_dev2[i].sst = -1, g_dev2[i].sent = wall, g_ndev2++;
            }
            if (st != g_dev2[i].st) {   // 2026-11-30: no longer a switch by itself (devm_tick has the game's switches); kept up to date
                g_dev2[i].st = st;
                if (g_dev2[i].expect == st) g_dev2[i].expect = -1;
            } else if (g_dev2[i].sst == 1 && g_dev2[i].mine && wall - g_dev2[i].sent >= DEV2_RESEND_S)
                dev2_send(key, st), g_dev2[i].sent = wall;   // on: again for a copy made later
        }
    }
    static struct { uint64_t key; int st, from; } in[32];
    int nin;
    plat_mutex_lock(&g_lock);
    nin = g_ndev2_in, memcpy(in, g_dev2_in, sizeof in[0] * (size_t)nin), g_ndev2_in = 0;
    plat_mutex_unlock(&g_lock);
    for (int k = 0; k < nin; k++) {   // the others': the same state here
        uint64_t a = sp_known(in[k].key) ? sp_actor(in[k].key) : p2_actor_of(in[k].key, wall, NULL);
        if (a && dev2_local(in[k].key, a)) continue;   // TASK-169: local here
        if (a && dev2_driven_here(actor_build(a))) {   // fix/coop-build-owner: this game's player steers its build: not applied, not given away
            rt_log("coop: devices2: player %d's switch %s for %016llx not applied: its build is driven here", in[k].from, in[k].st ? "on" : "off",
                   (unsigned long long)in[k].key);
            continue;
        }
        int st = a ? dev_state(a) : -1;
        int i = 0;
        while (i < g_ndev2 && g_dev2[i].a != a) i++;
        if (i < g_ndev2 && g_dev2[i].key != in[k].key) g_dev2[i] = g_dev2[--g_ndev2], i = g_ndev2;   // the address holds another thing now
        int mine = a && i < g_ndev2 && g_dev2[i].mine;
        if (st >= 0 && in[k].st && !mine) dev2_free_set(a, 1);   // on in the other player's game (not ours): theirs to pay, here too if on already
        if (st < 0 || (st != 0) == (in[k].st != 0)) continue;   // not here, or already so
        if (i == g_ndev2 && g_ndev2 < DEV2_MAX)
            g_dev2[i].key = in[k].key, g_dev2[i].a = a, g_dev2[i].st = st ? 1 : 0, g_dev2[i].sent = wall, g_ndev2++;
        if (i < g_ndev2) g_dev2[i].expect = in[k].st ? 1 : 0, g_dev2[i].mine = 0, g_dev2[i].sst = -1;   // switched by the other player: theirs now
        dev2_free_set(a, 1);   // the other player's: it runs free here
        int parts = dev2_own(a, in[k].key, 0);   // and theirs to run: follow that game for the device and its build
        long long seq = dev_switch(c, a, in[k].st != 0);
        char nm[48] = "";
        actor_name(a, nm);
        rt_log("coop: devices2: %s (%016llx) switched %s here (player %d's, %d part(s) theirs to run), message %lld", nm,
               (unsigned long long)in[k].key, in[k].st ? "on" : "off", in[k].from, parts, seq);
    }
}
