// ---- TASK-088: things the game creates during play (no placement) shared with every game. Included by coop.c after coop_phys2.inc.
// (Saito + Saito's Claude, 2026-11-29; Fable static reads coop/re/fable-088-tree, fable-088-device.)
//
// Cause (TASK-088): physics sync v2 (PROP-008) knows a thing only by its placement hash. Run-time actors (a Zonai device out of the
// pouch, a felled tree's trunk and log, Autobuild parts) have none ([record+0x88] = ~0), so v2 never sent them; the old sync's
// "spawn a copy by name" path (objects_send_tick U lines) is off with v2. And a felled lumberjack tree was never felled in the other
// games: their trunk/stump come from the tree's own Lumbered state machine (main+0xe2b5ac), not from the death request breaks sends.
//
// Every run-time thing gets a key that is the same in every game, kept in a registry (actor <-> key); v2 uses it wherever it used
// the placement hash (p2_key), so ownership, the Recall-style drive and pushes work unchanged.
//  - Made by another thing (CreateArg creator, caught at the create job's call main+0x3d4484, coop_hooks.c host_actor_created): its
//    key comes from its creator's key + its name + how many the creator made of that name before ("paired"). Every game that has the
//    creator makes its own (a tree felled in every game makes its trunk and stump in every game; the trunk then makes its log) and the
//    keys pair them up. Never created by name. Things whose creator is an enemy, NPC or animal (or a Flux Construct) are not shared.
//    Except an enemy's, NPC's or animal's death drop (2026-11-30, Saito's play test: an Evermean's Treant_Trunk lifted by the host
//    never reached the guest): the creature dies in every game and each game's death makes the same drop, so once the game accepted
//    its death (the death request hook, sp_died) what it makes is paired by its key like a felled tree's trunk. Its things while alive
//    (arrows, bombs, rocks) stay each game's own.
//  - Made by the player (the create request's creator type is the pouch's or Autobuild's, Fable 088-origin): "ours". The game that made it gives it
//    a key (its player id, a session number, a counter) and says so to the others ("w + <key> <author> <name> <pose>", again every
//    2 s while it exists, so a player who joins or comes near gets it); the others create a copy by name at that pose with the game's
//    own requestCreateActorAsync and know it by the record that call hands back (no search by name or place). Gone here: "w - <key>".
// Only player-made kinds: a run-time record ([record+0x98] bit 22), an Ultrahand component, a rigid body, and not an item, weapon,
// armour, enemy, NPC, animal, horse or Flux Construct block. Item drops stay each player's (Saito QoL) and dropped items are TASK-057's.
// TOTK_COOP_SPAWNS=0: off (v2 then sees only placed things, as before).
#define SP_MAX 256
#define SP_PEND 512
#define SP_ANNOUNCE_S 2.0
#define SP_RUNTIME_BIT 0x400000u   // [record+0x98]: a dynamic (run-time) PreActor (Fable 088-device: placed ones have a real +0x88)
enum { SP_OURS = 1, SP_COPY = 2, SP_PAIRED = 3 };
typedef struct {
    uint64_t key, a, rec, base;   // base: a paired thing's creator key + name (its ordinal counted over these)
    int kind, author;
    char name[48];
    double born, said;
} SpThing;
static SpThing g_sp[SP_MAX];   // the game thread only
static int g_nsp;
// The creator's type at the create job (init+0x78 = CreateArg+0x80, its static RuntimeTypeInfo; Fable coop/re/fable-088-origin):
// the pouch's for a Zonai device out of the pouch (0x20c0f54 -> main+0x3a81668, set at 0x20b2ed0), Autobuild's for its parts
// (0x18b3658 -> main+0x3a4e008; the Actor constructor 0x6898dc marks those too). Only these are "ours": a run-time thing with no
// creator and neither mark is the world's (each game makes its own) and is not sent.
#define SP_TAG_POUCH 0x7003a81668ull
#define SP_TAG_AUTOBUILD 0x7003a4e008ull
// ckey: the creator's placement hash read at the create job itself (run a4: read later from the game thread, a felled tree's was
// gone - "made by Obj_TreeBroadleaf_A_L, which has no key here" - and the trunk and stump went unpaired in that game).
// crec, cname: the creator's record and name read at the create job too (run f1: read later, a deleted trunk's actor address was
// already a Weapon_Sword_044's).
typedef struct { uint64_t a, creator, crec, tag, ckey; double at; char cname[40]; } SpNote;
static SpNote g_sp_made[SP_PEND];   // the create job's notes (worker threads, under g_lock)
#define SP_DEAD 64
static struct { uint64_t a, rec; } g_sp_dead[SP_DEAD];   // creatures whose death this game accepted (ring, under g_lock)
static int g_sp_dead_next;
// coop_item_died (the game's death request, main+0x1b4b978, once per actor): an enemy, NPC or animal is dead here. The ring holds the
// actor and its record, so a reused actor pointer with another record never matches.
static void sp_died(uint64_t actor) {
    char cn[48] = "";
    uint64_t rec = 0;
    if (!actor_name(actor, cn) || (strncmp(cn, "Enemy_", 6) && strncmp(cn, "Npc_", 4) && strncmp(cn, "Animal_", 7))) return;
    if (!rd(actor + 0x370, &rec, 8)) rec = 0;
    plat_mutex_lock(&g_lock);
    g_sp_dead[g_sp_dead_next].a = actor, g_sp_dead[g_sp_dead_next].rec = rec, g_sp_dead_next = (g_sp_dead_next + 1) % SP_DEAD;
    plat_mutex_unlock(&g_lock);
}
static int g_sp_nmade;
// The game thread's notes until the actor is live: a table by actor address (run f1: a list of 512 overflowed with fruit, insects and
// effects a tree makes, and a trunk made at the first hit - live only once the tree falls - was dropped: its log never got a key).
// Open addressing; a = 1 marks a taken slot; a newer note for the same address replaces the older; rebuilt every 30 s, notes kept 600 s.
#define SP_PM 16384
#define SP_NOTE_S 600.0
static SpNote g_sp_pm[SP_PM], g_sp_pm2[SP_PM];
static int g_sp_npm;   // slots in use (live or taken)
static unsigned sp_pm_slot(uint64_t a) { return (unsigned)((a >> 4) * 0x9e3779b1u) & (SP_PM - 1); }
static void sp_pm_put(const SpNote *n) {
    if (g_sp_npm >= SP_PM * 3 / 4) return;
    unsigned h = sp_pm_slot(n->a);
    while (g_sp_pm[h].a && g_sp_pm[h].a != n->a) h = (h + 1) & (SP_PM - 1);
    if (!g_sp_pm[h].a) g_sp_npm++;
    g_sp_pm[h] = *n;
}
static SpNote *sp_pm_get(uint64_t a) {
    unsigned h = sp_pm_slot(a);
    for (int k = 0; k < SP_PM && g_sp_pm[h].a; k++, h = (h + 1) & (SP_PM - 1))
        if (g_sp_pm[h].a == a) return &g_sp_pm[h];
    return NULL;
}
// Things that left the registry lately, by actor (run a4: a trunk is deleted right after it makes its log, so the log's creator
// was no longer in the registry when the walk found the log, and the logs Ultrahand moves were never shared). The game thread.
#define SP_LEFT 64
static struct { uint64_t a, rec, key; double at; } g_sp_left[SP_LEFT];
static int g_sp_left_next;
static struct { char op; uint64_t key; int author; char name[48]; float p[3], q[4]; } g_sp_in[64];   // w lines in (g_lock)
static int g_sp_nin;
static uint32_t g_sp_session, g_sp_serial;
// "w = <key> <author> <name> <pose>": what another player holds (Ultrahand/Recall), by name, for the fallback (g_lock).
#define SP_NAMED 64
static struct { uint64_t key; int author; char name[48]; double at; } g_sp_named[SP_NAMED];
static int g_sp_named_next;
// A copy this game removed by itself (out of its area, the game's own limit): not made again from the 2 s announcements for SP_REGONE_S
// (a safety valve against a make/remove loop, not the cause of anything; the author's "w -" still deletes, its lines still move it).
#define SP_REGONE_S 20.0
static struct { uint64_t key; double at; } g_sp_gone[32];
static int g_sp_gone_next;   // ring position

static int sp_on(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = cfg_get("TOTK_COOP_SPAWNS");
        on = !(e && *e == '0');
        g_sp_session = (uint32_t)(plat_now_ns() ^ plat_now_ns() >> 23) & 0xffff;
        rt_log("coop: spawns: things made during play shared %s (TOTK_COOP_SPAWNS=0: off)", on ? "on" : "off");
    }
    return on;
}

// ---- fix/coop-boss-parts (Saito 2026-12-05, the Water Temple boss with Josh: "we both saw 2 bosses instead of 1 each"). Bosses are
// fought locally in every game (PROP-008, boss_local), but what a boss makes during the fight (Enemy_DungeonBoss_Zora_Bullet_Shark,
// _SharkFin, _TarCreator, _Beam ...: unplaced Enemy_ actors) went out as ordinary enemies (E lines) and every other game spawned and
// drove a mirror of them beside its own boss's: two sharks. Now every actor whose creator (the create job's init+0x70) is a local
// boss, or a thing a local boss made (a part's own parts), is a BOSS PART: each game's own, never sent as an enemy, never mirrored.
static int boss_local(const char *name);   // coop.c
#define BOSS_KIDS 256
static struct { uint64_t a, rec; } g_boss_kid[BOSS_KIDS];   // g_lock; rec = [actor+0x370] when noted (an address the game reuses no longer counts)
static int g_boss_kid_next;
static int boss_kid_locked(uint64_t a) {
    uint64_t rec = 0;
    if (!a || !rd(a + 0x370, &rec, 8)) return 0;
    for (int i = 0; i < BOSS_KIDS; i++)
        if (g_boss_kid[i].a == a && g_boss_kid[i].rec == rec) return 1;
    return 0;
}
static void boss_kid_note(uint64_t actor, uint64_t creator) {   // the create hook (a worker thread)
    if (!creator) return;
    char cn[48] = "";
    int boss = actor_name(creator, cn) && boss_local(cn);
    plat_mutex_lock(&g_lock);
    if (boss || boss_kid_locked(creator)) {
        uint64_t rec = 0;
        rd(actor + 0x370, &rec, 8);
        g_boss_kid[g_boss_kid_next].a = actor, g_boss_kid[g_boss_kid_next].rec = rec, g_boss_kid_next = (g_boss_kid_next + 1) % BOSS_KIDS;
    }
    plat_mutex_unlock(&g_lock);
}

// coop_hooks.c host_actor_created: the create job's virtual +0x58 (main+0x62e910 for every actor class) at main+0x3d4484, x0 = the
// new actor, w1 = the result (1 = made), x2 = the init struct (+0x70 its creator, Fable 088-device "Hook A"). A worker thread: only
// a note; the game thread pairs it with the live actor.
void coop_actor_created(uint64_t actor, uint64_t init, int ok) {
    if (ok == 1 && actor && g_role) st_made(actor);   // the stutter report: every actor the game makes
    if (!g_role || ok != 1 || !actor || !init) return;
    uint64_t creator = *(volatile uint64_t *)(uintptr_t)(init + 0x70);   // guest address = host address
    uint64_t tag = *(volatile uint64_t *)(uintptr_t)(init + 0x78);
    copy_kid_note(actor, creator);   // TASK-134: made by a display copy: its hits refused like the copy's
    kb_created(actor, creator);   // TASK-097: a listed keyless break made again here (a late arrival's load, or its regrowth)
    p2_created(actor, creator);   // TASK-164: a followed thing that died here made again (its next life)
    boss_kid_note(actor, creator);   // fix/coop-boss-parts: made by a local boss (or one of its parts): this game's own
    if (!creator && tag != SP_TAG_POUCH && tag != SP_TAG_AUTOBUILD) return;   // neither made by a thing nor by the player: the world's
    SpNote n;
    memset(&n, 0, sizeof n);
    n.a = actor, n.creator = creator, n.tag = tag, n.at = p2_wall();   // wall s (the game thread compares with p2_wall)
    if (creator) {   // the creator holds a reference (actor+0x1a8) while this runs: its record and name are there
        char cn[48] = "";
        if (actor_name(creator, cn) && (!strncmp(cn, "Enemy_", 6) || !strncmp(cn, "Npc_", 4) || !strncmp(cn, "Animal_", 7) ||
                                        !strncmp(cn, "Horse", 5) || strstr(cn, "Zonau_BlockMaster"))) {
            // an enemy's, NPC's or animal's thing (or a Construct's): each game's own (PROP-005 rule 5: no loose copies), except
            // its death drop (above): made after this game accepted its death
            uint64_t crec0 = *(volatile uint64_t *)(uintptr_t)(creator + 0x370);
            int dead = 0;
            plat_mutex_lock(&g_lock);
            for (int k = 0; k < SP_DEAD && !dead; k++) dead = g_sp_dead[k].a == creator && g_sp_dead[k].rec == crec0;
            plat_mutex_unlock(&g_lock);
            if (!dead) return;
        }
        snprintf(n.cname, sizeof n.cname, "%s", cn);
        uint64_t crec = *(volatile uint64_t *)(uintptr_t)(creator + 0x370), h = 0;
        if (crec && plausible(crec)) n.crec = crec, h = *(volatile uint64_t *)(uintptr_t)(crec + 0x88);
        if (h && h != ~0ull) n.ckey = h;
    }
    plat_mutex_lock(&g_lock);
    if (g_sp_nmade < SP_PEND) g_sp_made[g_sp_nmade++] = n;
    else {
        static int told;
        if (!told++) rt_log("coop: spawns: create notes full this frame (%d): one dropped", SP_PEND);
    }
    plat_mutex_unlock(&g_lock);
}

static SpThing *sp_by_key(uint64_t key) {
    for (int i = 0; i < g_nsp; i++) if (g_sp[i].key == key) return &g_sp[i];
    return NULL;
}
static SpThing *sp_by_actor(uint64_t a) {
    uint64_t rec = 0;
    if (!a || !rd(a + 0x370, &rec, 8) || !rec) return NULL;
    for (int i = 0; i < g_nsp; i++) if (g_sp[i].rec == rec && (g_sp[i].a == a || !g_sp[i].a)) return &g_sp[i];
    return NULL;
}
static uint64_t sp_key_of(uint64_t a) {   // (declared in coop_phys2.inc)
    SpThing *s = sp_by_actor(a);
    return s && s->a == a ? s->key : 0;
}
static int sp_known(uint64_t key) { return sp_by_key(key) != NULL; }
static uint64_t sp_actor(uint64_t key) {   // this game's actor for a key, 0 none (yet)
    SpThing *s = sp_by_key(key);
    uint64_t rec = 0;
    return s && s->a && rd(s->a + 0x370, &rec, 8) && rec == s->rec ? s->a : 0;
}
static uint64_t sp_mix(uint64_t h, uint64_t v) { h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2); return h * 0xff51afd7ed558ccdull; }
static uint64_t sp_base(uint64_t ckey, const char *name) {
    uint64_t h = sp_mix(0xcbf29ce484222325ull, ckey);
    for (const char *s = name; *s; s++) h = sp_mix(h, (uint8_t)*s);
    return h;
}
static void sp_line_out(SpThing *s) {   // "w + <key> <author> <name> <pos> <quat>" (into v2's outgoing lines)
    float p[3], q[4];
    uint64_t rb = p2_rb(s->a);
    if (!rb || !p2_pose(rb, p, q)) return;
    if (solo_actor_why(s->a, "(made during play)")) { solo_key_mark(s->key); return; }   // TASK-169: local here: not announced
    char line[200];
    s->author = my_id();   // only this game's own things are announced: under the id it has now (the host hands ids out again at a reconnect)
    int n = snprintf(line, sizeof line, "w + %llx %d %s %.4f %.4f %.4f %.5f %.5f %.5f %.5f\n", (unsigned long long)s->key, s->author, s->name,
                     p[0], p[1], p[2], q[0], q[1], q[2], q[3]);
    plat_mutex_lock(&g_lock);
    p2_out(line, n);
    plat_mutex_unlock(&g_lock);
}
// Is a "w" line's author in this game's map (or is either map not known)? Its line came, so it is in the game: no "present" test.
// player_in_my_map_locked counts another guest as absent on a guest until that guest said its map ("B" lines), and with physics
// sync v2 no game says one (map_tick runs only with the old movement sync), so a guest never made another guest's things (the
// 2026-11-30 play test: Dani's dropped Zonai devices never showed in Saito's game, both guests). player_in_my_map_locked stays as
// it is for the owner choice (unheld_owner_at needs its "present" test). Under g_lock.
static int sp_author_in_map_locked(int author, double t) {
    const char *m = peer_map_locked(author, t);
    return !g_map[0] || !m[0] || !strcmp(m, g_map);
}
// Why a "w +" for a thing this game doesn't have was not made: logged once per key and reason (the refusals logged nothing before).
static void sp_skip_log(uint64_t key, int author, const char *name, int why, double d) {
    static struct { uint64_t key; int why; } said[64];
    static int next;
    static const char *const w[] = {"", "its player is not in this map", "registry full", "removed here lately", "too far"};
    for (int k = 0; k < 64; k++) if (said[k].key == key && said[k].why == why) return;
    said[next].key = key, said[next].why = why, next = (next + 1) % 64;
    rt_log("coop: spawns: player %d's %s (key %016llx) not made here: %s (%.0f m)", author, name, (unsigned long long)key, w[why], d);
}
static int sp_kind_ok(const char *name) {
    return strncmp(name, "Item_", 5) && strncmp(name, "Weapon_", 7) && strncmp(name, "Armor_", 6) && strncmp(name, "Enemy_", 6) &&
           strncmp(name, "Npc_", 4) && strncmp(name, "Animal_", 7) && strncmp(name, "Player", 6) && strncmp(name, "Horse", 5) &&
           !strstr(name, "Zonau_BlockMaster") && !strstr(name, "CoopPeer");
}

// TASK-164 (d): an enemy made during play, live here: made by a placed actor (its create note's ckey, a Gibdo nest), it gets the maker
// key (coop.c g_ekey): sp_base(maker placement, name) and the lowest number its maker's live ones here don't use.
static void sp_enemy_seen(uint64_t a, const char *name, uint64_t rec) {
    plat_mutex_lock(&g_lock);
    for (int i = 0; i < g_nekey; i++) if (g_ekey[i].rec == rec) { plat_mutex_unlock(&g_lock); return; }
    plat_mutex_unlock(&g_lock);
    SpNote *np = sp_pm_get(a);
    if (!np || np->a == 1 || p2_wall() - np->at > SP_NOTE_S || !np->ckey || !strncmp(np->cname, "Enemy_", 6)) return;   // not a placed maker's
    np->a = 1;   // taken
    uint64_t base = sp_base(np->ckey, name);
    plat_mutex_lock(&g_lock);
    int ord = 0, used = 1;
    while (used) {
        used = 0;
        for (int i = 0; i < g_nekey && !used; i++) used = g_ekey[i].base == base && g_ekey[i].ord == ord;
        if (used) ord++;
    }
    uint64_t key = sp_mix(base, 0x164000ull + (uint64_t)ord);
    if (g_nekey < EKEY_MAX) g_ekey[g_nekey].a = a, g_ekey[g_nekey].rec = rec, g_ekey[g_nekey].base = base, g_ekey[g_nekey].key = key, g_ekey[g_nekey++].ord = ord;
    plat_mutex_unlock(&g_lock);
    rt_log("coop: %s made by %s here: maker key %016llx (#%d), paired with the same in the other games", name, np->cname, (unsigned long long)key, ord);
}
// From p2_held_cb (the 10 Hz actor walk): an actor with no placement. Known: nothing to do; new and player-made: registered.
static void sp_seen(uint64_t a, const char *name) {
    if (!sp_on() || !g_role) return;
    uint64_t rec = 0, comps = 0, rc = 0;
    uint32_t fl = 0, st = 0;
    if (!rd(a + 0x370, &rec, 8) || !plausible(rec)) return;
    for (int i = 0; i < g_nsp; i++)
        if (g_sp[i].rec == rec) {
            if (!g_sp[i].a && g_sp[i].kind == SP_COPY && !strcmp(name, g_sp[i].name)) {   // our copy is there now: its record says so
                g_sp[i].a = a;
                rt_log("coop: spawns: copy of %s (key %016llx, player %d's) is here: actor %#llx", name, (unsigned long long)g_sp[i].key,
                       g_sp[i].author, (unsigned long long)a);
            }
            return;
        }
    // Made during play: a dynamic record with no placement ([record+0x88] = -1, 0x59cb34). A placed thing the game moved onto a
    // dynamic record (0x1954228 -> 0x2b04430: the barrel bomb of run a3, made "ours" in both games) keeps its placement hash there.
    uint64_t rph = 0;
    if (!rd(rec + 0x98, &fl, 4) || !(fl & SP_RUNTIME_BIT) || !rd(rec + 0x88, &rph, 8) || rph != ~0ull || !rd(a + 0x24, &st, 4) || st != 4) return;
    if (!strncmp(name, "Enemy_", 6)) { sp_enemy_seen(a, name, rec); return; }   // TASK-164 (d)
    if (!sp_kind_ok(name) || !rd(a + 0x228, &comps, 8) || !comps || !rd(comps + 0x480, &rc, 8) || !rc || !p2_rb(a)) return;
    if (g_nsp >= SP_MAX) {
        static int told;
        if (!told++) rt_log("coop: spawns: registry full (%d): %s not shared", SP_MAX, name);
        return;
    }
    // An Autobuild ghost (the schematic's preview part, [actor+0x5ac] bit 2, Fable autobuild-re): never shared. Only the parts Build
    // makes real (0x1c07114 clears the bit) are; the ghost's create note is kept fresh meanwhile (a preview can outlast SP_NOTE_S).
    uint8_t ghost = 0;
    if (rd(a + 0x5ac, &ghost, 1) && (ghost & 4)) {
        SpNote *gn = sp_pm_get(a);
        if (gn && gn->a != 1) gn->at = p2_wall();
        return;
    }
    SpNote *np = sp_pm_get(a);
    if (!np || p2_wall() - np->at > SP_NOTE_S) return;   // made by the world (or before the hook saw it): each game's own
    SpNote note = *np;
    np->a = 1;   // taken
    // TASK-131 (runs r4/r5: a boulder stick, Weapon_Sword_168+FldObj_PushRock_A_M_01, made a real rolling boulder in the other world):
    // equipping a fused piece makes its part as a free physics actor, made by the piece's USER (the Player, or the figure CoopPeer_*),
    // that attaches a few updates later (attachment state 0 -> 4 via 0x4751f8, when the piece's equipment component already names it at
    // c+0xb0). It is that piece's part, never a world thing: not shared when it is fused already, or when a piece in its creator's
    // EquipmentUser (dynamic slots 0..5) names it as its fused part.
    if (fused_attached(a)) return;
    if (note.creator) {
        uint64_t eu = actor_eu(note.creator);
        for (int d = 0; eu && d < 6; d++) {
            uint64_t piece = eu_dyn_piece(eu, d);
            if (piece && weapon_fused_part(piece) == a) {
                static int said;
                if (said++ < 20) rt_log("coop: spawns: %s is the fused part of %s's piece (dynamic slot %d): not shared", name, note.cname[0] ? note.cname : "the player", d);
                return;
            }
        }
        uint64_t cm = 0, at = 0;   // diagnostic (TASK-131): a thing with an attachment component that is shared anyway
        uint32_t ast = 0;
        if (eu && rd(a + 0x228, &cm, 8) && plausible(cm) && rd(cm + ATT_COMP_AT, &at, 8) && plausible(at) && rd(at + ATT_STATE_AT, &ast, 4)) {
            static int said;
            if (said++ < 20) rt_log("coop: spawns: %s made by %s has an attachment component (state %u) and no piece names it: shared as made during play", name, note.cname, ast);
        }
    }
    uint64_t creator = note.creator, tag = note.tag, ckey = note.ckey;
    SpThing *s = &g_sp[g_nsp];
    memset(s, 0, sizeof *s);
    snprintf(s->name, sizeof s->name, "%s", name);
    s->a = a, s->rec = rec, s->born = p2_wall();
    if (creator && creator != player_actor() && tag != SP_TAG_POUCH && tag != SP_TAG_AUTOBUILD) {
        const char *cn = note.cname;   // (enemy, NPC, animal and Construct makers were left out at the create job)
        for (int i = 0; !ckey && note.crec && i < g_nsp; i++) if (g_sp[i].rec == note.crec) ckey = g_sp[i].key;   // a registered maker (its record)
        for (int i = 0; !ckey && note.crec && i < SP_LEFT; i++)   // one that left lately (a trunk deleted after making its log)
            if (g_sp_left[i].rec == note.crec && p2_wall() - g_sp_left[i].at < 60) ckey = g_sp_left[i].key;
        if (!ckey) {
            static int said;
            uint64_t crec = note.crec, ch = 0;
            uint32_t cf = 0;
            if (crec) rd(crec + 0x88, &ch, 8), rd(crec + 0x98, &cf, 4);
            if (said++ < 20)
                rt_log("coop: spawns: %s made by %s, which has no key here: not shared (creator record %#llx: +0x88 %016llx, flags %#x)", name, cn,
                       (unsigned long long)crec, (unsigned long long)ch, cf);
            return;
        }
        s->base = sp_base(ckey, name);
        int ord = 0;
        for (int i = 0; i < g_nsp; i++) if (g_sp[i].kind == SP_PAIRED && g_sp[i].base == s->base) ord++;
        s->key = sp_mix(s->base, (uint64_t)ord + 1), s->kind = SP_PAIRED, s->author = -1;
        g_nsp++;
        rt_log("coop: spawns: %s made by %s (key %016llx) here: paired with the same in the other games (#%d)", name, cn,
               (unsigned long long)s->key, ord);
        return;
    }
    s->kind = SP_OURS, s->author = my_id();
    s->key = 0xa000000000000000ull | (uint64_t)(my_id() & 0xff) << 48 | (uint64_t)g_sp_session << 32 | ++g_sp_serial;
    g_nsp++;
    s->said = p2_wall();
    sp_line_out(s);
    float p[3] = {0, 0, 0};
    rd(a + POS_AT, p, 12);
    rt_log("coop: spawns: %s made here at %.1f %.1f %.1f (key %016llx): to the others", name, p[0], p[1], p[2], (unsigned long long)s->key);
}

// "w + <key> <author> <name> <pos> <quat>" / "w - <key> <author>" from another game (network threads).
static void sp_line(const char *line) {
    if (!sp_on()) return;
    char op = 0, name[48] = "";
    unsigned long long key = 0;
    int author = -1;
    float p[3] = {0}, q[4] = {0, 0, 0, 1};
    if (sscanf(line, "w %c %llx %d %47s %f %f %f %f %f %f %f", &op, &key, &author, name, &p[0], &p[1], &p[2], &q[0], &q[1], &q[2], &q[3]) < 3 ||
        author == my_id() || (op != '+' && op != '-' && op != '='))
        return;
    plat_mutex_lock(&g_lock);
    if (op != '-' && (solo_key_skip_locked(key) || solo_pos(p) >= 0)) {   // TASK-169: in an active single-player area / local here
        solo_key_mark_locked(key);
        plat_mutex_unlock(&g_lock);
        return;
    }
    if (op == '=') {
        int k = 0;
        while (k < SP_NAMED && g_sp_named[k].key != key) k++;
        if (k == SP_NAMED) k = g_sp_named_next, g_sp_named_next = (g_sp_named_next + 1) % SP_NAMED;
        g_sp_named[k].key = key, g_sp_named[k].author = author, g_sp_named[k].at = now_s();
        snprintf(g_sp_named[k].name, sizeof g_sp_named[k].name, "%s", name);
        plat_mutex_unlock(&g_lock);
        return;
    }
    int k = 0;
    while (k < g_sp_nin && !(g_sp_in[k].key == key && g_sp_in[k].op == op)) k++;   // a newer pose for one already waiting
    if (k == g_sp_nin && g_sp_nin < 64) g_sp_nin++;
    if (k < g_sp_nin) {
        g_sp_in[k].op = op, g_sp_in[k].key = key, g_sp_in[k].author = author;
        snprintf(g_sp_in[k].name, sizeof g_sp_in[k].name, "%s", name);
        memcpy(g_sp_in[k].p, p, 12), memcpy(g_sp_in[k].q, q, 16);
    }
    plat_mutex_unlock(&g_lock);
}

// requestCreateActorAsync with a pose (spawn() above, with rotation) and the record it hands back (Fable 088-device: *outPre is the
// dynamic PreActor, its +0x20 becomes the actor; x3 = 0 and CreateArg+0x4d = 0: not created asleep). 0 = refused.
static uint64_t sp_create(Cpu *c, const char *name, const float pos[3], const float rot[9]) {
    uint32_t entry[7];
    uint64_t mgr = 0;
    if (!rd(kMain + kRequestCreate, entry, sizeof entry) || memcmp(entry, kSpawnEntry, sizeof entry)) return 0;
    if (!rd64(kMain + kActorMgr, &mgr) || !mgr) return 0;
    static CreateArg arg;
    static BlackboardInit bb;
    static const char *name_ref;
    static char name_buf[64];
    static uint32_t result;
    static uint64_t pre_actor;
    memset(&arg, 0, sizeof arg), memset(&bb, 0, sizeof bb);
    memcpy(arg.position, pos, 12), memcpy(arg.rotation, rot, 36);
    arg.scale[0] = arg.scale[1] = arg.scale[2] = 1;
    arg.name = "";
    bb.size = 32, bb.params = bb.buffer;
    arg.blackboard = &bb;
    arg.transform_flags = 1 | 2 | 4;
    snprintf(name_buf, sizeof name_buf, "%s", name);
    name_ref = name_buf;
    result = 0, pre_actor = 0;
    uint64_t sp = c->sp, base = (sp - 64) & ~15ull;
    uint64_t stack_args[3] = {0, (uint64_t)(uintptr_t)&result, (uint64_t)(uintptr_t)&pre_actor};
    memcpy((void *)(uintptr_t)base, stack_args, sizeof stack_args);
    c->sp = base;
    uint64_t ok = rt_call(c, kMain + kRequestCreate, 8, mgr, (uint64_t)(uintptr_t)&name_ref, (uint64_t)(uintptr_t)&arg, (uint64_t)0, (uint64_t)1,
                          (uint64_t)0, (uint64_t)0, (uint64_t)0);
    c->sp = sp;
    if (!(ok & 1) || !pre_actor) {
        rt_log("coop: spawns: creating %s refused (result %u)", name, result);
        return 0;
    }
    return pre_actor;
}

// The game thread (from p2_tick, before the walk): the create job's notes, the others' lines, gone things, the 2 s announcements.
static void sp_tick(Cpu *c, double wall) {
    if (!sp_on() || !g_role) return;
    static struct { char op; uint64_t key; int author; char name[48]; float p[3], q[4]; } in[64];
    int nin;
    double t = now_s();
    plat_mutex_lock(&g_lock);
    static SpNote made[SP_PEND];
    int nmade = g_sp_nmade;
    memcpy(made, g_sp_made, sizeof made[0] * (size_t)nmade);
    g_sp_nmade = 0;
    nin = g_sp_nin;
    memcpy(in, g_sp_in, sizeof in[0] * (size_t)nin);
    g_sp_nin = 0;
    int in_map[64];
    for (int i = 0; i < nin; i++) in_map[i] = sp_author_in_map_locked(in[i].author, t);
    plat_mutex_unlock(&g_lock);
    for (int i = 0; i < nmade; i++) {
        sp_pm_put(&made[i]);
        if (made[i].tag == SP_TAG_POUCH) rt_log("coop: spawns: the pouch made actor %#llx: shared once it is live", (unsigned long long)made[i].a);
    }
    static double rebuild_at;
    if (wall >= rebuild_at || g_sp_npm >= SP_PM * 3 / 4) {   // drop the taken and the old (a creation the walk never saw live as a shared kind)
        rebuild_at = wall + 30;
        static int said;
        memcpy(g_sp_pm2, g_sp_pm, sizeof g_sp_pm);
        memset(g_sp_pm, 0, sizeof g_sp_pm), g_sp_npm = 0;
        for (int k = 0; k < SP_PM; k++) {
            SpNote *n = &g_sp_pm2[k];
            if (n->a <= 1) continue;
            if (wall - n->at <= SP_NOTE_S) { sp_pm_put(n); continue; }
            char nm[48] = "";
            if ((n->ckey || n->tag == SP_TAG_POUCH || n->tag == SP_TAG_AUTOBUILD) && said < 30 && actor_name(n->a, nm)) {
                uint32_t st = 0;
                rd(n->a + 0x24, &st, 4);
                said++, rt_log("coop: spawns: %s (made by %s, key %016llx) never registered (state %u)", nm, n->cname, (unsigned long long)n->ckey, st);
            }
        }
    }
    for (int i = 0; i < nin; i++) {
        SpThing *s = sp_by_key(in[i].key);
        if (in[i].op == '-') {
            if (s && s->kind == SP_COPY) {
                if (s->a && sp_actor(s->key)) actor_delete(c, s->a);
                rt_log("coop: spawns: %s (key %016llx) gone in player %d's game: our copy deleted", s->name, (unsigned long long)s->key, s->author);
                *s = g_sp[--g_nsp];
            }
            continue;
        }
        if (s) continue;
        if (!in_map[i]) { sp_skip_log(in[i].key, in[i].author, in[i].name, 1, 0); continue; }
        if (g_nsp >= SP_MAX) { sp_skip_log(in[i].key, in[i].author, in[i].name, 2, 0); continue; }
        int recent = 0;
        for (int k = 0; k < 32; k++) if (g_sp_gone[k].key == in[i].key && wall - g_sp_gone[k].at < SP_REGONE_S) recent = 1;
        if (recent) { sp_skip_log(in[i].key, in[i].author, in[i].name, 3, 0); continue; }
        uint64_t link = player_actor();
        float me[3];
        if (!link || !rd(link + POS_AT, me, 12)) continue;
        float dx = in[i].p[0] - me[0], dy = in[i].p[1] - me[1], dz = in[i].p[2] - me[2];
        if (!(dx * dx + dy * dy + dz * dz <= OBJ_SPAWN_REACH_M * OBJ_SPAWN_REACH_M)) {   // TASK-019: never far outside our area
            sp_skip_log(in[i].key, in[i].author, in[i].name, 4, sqrt(dx * dx + dy * dy + dz * dz));
            continue;
        }
        float r[9];
        p2_q2r(in[i].q, r);
        uint64_t rec = sp_create(c, in[i].name, in[i].p, r);
        if (!rec) continue;
        s = &g_sp[g_nsp++];
        memset(s, 0, sizeof *s);
        s->key = in[i].key, s->rec = rec, s->kind = SP_COPY, s->author = in[i].author, s->born = wall;
        snprintf(s->name, sizeof s->name, "%s", in[i].name);
        rt_log("coop: spawns: player %d's %s (key %016llx) made here at %.1f %.1f %.1f (record %#llx)", s->author, s->name,
               (unsigned long long)s->key, in[i].p[0], in[i].p[1], in[i].p[2], (unsigned long long)rec);
    }
    for (int i = 0; i < g_nsp; i++) {
        SpThing *s = &g_sp[i];
        if (!s->a) {
            if (s->kind == SP_COPY && wall - s->born > 10) {   // asked for, never came (refused later by the game)
                rt_log("coop: spawns: copy of %s (key %016llx) never appeared here", s->name, (unsigned long long)s->key);
                *s = g_sp[--g_nsp], i--;
            }
            continue;
        }
        uint32_t st = 0;
        uint64_t rec = 0;
        int gone = !rd(s->a + 0x24, &st, 4) || st >= 7 || !rd(s->a + 0x370, &rec, 8) || rec != s->rec;
        if (gone) {
            if (s->kind == SP_OURS) {
                char line[64];
                int n = snprintf(line, sizeof line, "w - %llx %d\n", (unsigned long long)s->key, my_id());
                plat_mutex_lock(&g_lock);
                p2_out(line, n);
                plat_mutex_unlock(&g_lock);
            }
            g_sp_left[g_sp_left_next].a = s->a, g_sp_left[g_sp_left_next].rec = s->rec, g_sp_left[g_sp_left_next].key = s->key,
            g_sp_left[g_sp_left_next].at = wall;
            g_sp_left_next = (g_sp_left_next + 1) % SP_LEFT;
            if (s->kind == SP_COPY) g_sp_gone[g_sp_gone_next].key = s->key, g_sp_gone[g_sp_gone_next].at = wall, g_sp_gone_next = (g_sp_gone_next + 1) % 32;
            rt_log("coop: spawns: %s (key %016llx, %s) gone here%s", s->name, (unsigned long long)s->key,
                   s->kind == SP_OURS ? "ours" : s->kind == SP_COPY ? "a copy" : "paired", s->kind == SP_OURS ? ": the others delete their copy" : "");
            *s = g_sp[--g_nsp], i--;
            continue;
        }
        if (s->kind == SP_OURS && wall - s->said >= SP_ANNOUNCE_S) s->said = wall, sp_line_out(s);   // a player who joins or comes near
    }
}

// TASK-088 fallback (from p2_follow_tick): another player moves `key` and this game has no such thing (see there). A copy by its
// name at the owner's pose, registered under the same key (SP_COPY, so v2 finds it and drives it). Only within MOVE_NEAR_M of this
// game's Link (anything that near is loaded here: a thing still streaming in is not doubled) and in the same map (TASK-019).
static void sp_fallback(Cpu *c, uint64_t key, const float p[3], const float q[4], int author, double wall) {
    if (!sp_on() || !g_role || sp_by_key(key) || g_nsp >= SP_MAX) return;
    char name[48] = "";
    int in_map = 0;
    double t = now_s();
    plat_mutex_lock(&g_lock);
    for (int k = 0; k < SP_NAMED; k++)
        if (g_sp_named[k].key == key && t - g_sp_named[k].at < 30) { snprintf(name, sizeof name, "%s", g_sp_named[k].name); break; }
    in_map = sp_author_in_map_locked(author, t);
    plat_mutex_unlock(&g_lock);
    if (!name[0] || !in_map) return;   // not named yet (it comes every 2 s while held), or another map
    for (int k = 0; k < 32; k++) if (g_sp_gone[k].key == key && wall - g_sp_gone[k].at < SP_REGONE_S) return;
    static struct { uint64_t key; double at; } tried[16];
    for (int k = 0; k < 16; k++) if (tried[k].key == key && wall - tried[k].at < 5) return;   // one ask per 5 s per key
    static int tn;
    tried[tn].key = key, tried[tn].at = wall, tn = (tn + 1) % 16;
    uint64_t link = player_actor();
    float me[3];
    if (!link || !rd(link + POS_AT, me, 12)) return;
    float dx = p[0] - me[0], dy = p[1] - me[1], dz = p[2] - me[2];
    if (!(dx * dx + dy * dy + dz * dz <= MOVE_NEAR_M * MOVE_NEAR_M)) return;
    float r[9];
    p2_q2r(q, r);
    uint64_t rec = sp_create(c, name, p, r);
    if (!rec) return;
    SpThing *s = &g_sp[g_nsp++];
    memset(s, 0, sizeof *s);
    s->key = key, s->rec = rec, s->kind = SP_COPY, s->author = author, s->born = wall;
    snprintf(s->name, sizeof s->name, "%s", name);
    rt_log("coop: spawns: fallback: player %d moves %s (key %016llx), which is not in this game: made here at %.1f %.1f %.1f", author, name,
           (unsigned long long)key, p[0], p[1], p[2]);
}
