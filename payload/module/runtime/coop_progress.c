// Co-op shared progress, live (scope-shared-world.md "Shared progress"; Josh 2026-11-24): the world part of GameData
// (shrines, Lightroots, quests and their flags, towers, Koroks, locations, events played, the Compendium...) is kept
// the same in every player's game while they play. The flags are the list in coop_shared_flags.h (made by
// tools/coop/shared_flags.py from Saito's flag table: plain bool/enum/int values, permanent, saved, and not a
// character's own; see that tool for the rule). Each player keeps their own inventory, status, chests and plants.
//
// Both sides poll the listed values four times a second and send what changed as "G <hash hex> <value>" lines; the
// other side writes them (quietly, straight into the flag table, as game_flags.c does) and takes them as its known
// state, so they don't come back. When a guest joins, the host sends all of them (a snapshot, ended by "G!"): the
// co-op save's world is the host's. The guest sends nothing until the snapshot is in. TASK-118: on a server the relay
// keeps what the players sent and gives a joiner that before "G!"; the first player on an empty server gets "G?" instead
// and sends its own snapshot as a host does (it starts the server's catch-up).
//
// A reload (a death's map reload, a save loaded) puts the game's own saved values back, which may be only a handful
// (the flags that changed since this player's last save). Link's actor goes away and comes back in a reload: the
// first poll RELOAD_SETTLE_MS after he is back writes the known shared state back instead of sending what changed, so a
// reload never undoes shared progress. No polling while there is no Link. A burst of more than BURST changes in one
// poll is taken as a reload too.
// A flag that changes more than MUTE_CHANGES times in a minute on its own is muted (a counter, not progress) and
// logged once.
//
// Rewards for every character (scope): when another player's change clears a shrine here (DungeonState -> Clear) this
// game gets a Light of Blessing (Obj_DungeonClearSeal); a Korok found (IsAppearKorok -> 1, KorokCarryProgress -> Clear)
// gives a Korok seed (Obj_KorokNuts). Not for the snapshot at a join (that is the catch-up kit's job). The pouch add
// runs on the game's thread (coop_progress_tick, from coop_tick): the pouch add by name main+0x20986b0 with the item's
// pouch category from main+0x2195a40, as qol.c adds picked plants, and the game's pick-up notice (UIPickUpScreen).
//
// Off unless TOTK_COOP_PROGRESS=1 (for now: until the co-op save exists, a guest's own solo progress would be
// overwritten by the host's). A quest's step (Step_<quest>) from another player is also taken by the game's own step
// change, so the Adventure Log and the quest follow live (take_step; Saito's J-018). Story movies another player saw are
// no longer replayed here (J-019's replay removed 2026-12-01, Saito: its generated list held the Blood Moon videos too);
// their played flags stay shared like any other. A quest's end reward goes to the players who didn't finish it
// (coop_rewards.c, TASK-121). Not yet: UInt flags and unnamed structs (J-015).
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cfg.h"
#include "cpu.h"
#include "host.h"
#include "coop_game.h"
#include "platform/platform.h"
#include "coop_shared_flags.h"
#include "coop_bundles.h"
#include "coop_quest_steps.h"   // TASK-081: each quest's steps in the game's order
#include "coop_story_flags.h"   // TASK-182: story bools the game only sets; the flags each movie always sets
#include "coop_quest_minigames.h"   // TASK-136: the minigame quests and minigame steps no other game takes
// TASK-136 (Saito, 2026-12-01 U-031: "another player starting talking to an npc or quest teleports everyone to it"): Saito's log,
// in a shrine, took another player's Step_SkyIsland_MiniGame_01 = HardGamePlaying (an IsMiniGame step); his game went into the
// sky-dive minigame at once (event fade, Link at the other player's dive spot), and its Finish -> Ready reloaded his save. The
// step change itself only writes the quest record (0x1a43d9c -> 0x1a432d4, coop-double-rewards.md); the game's minigame mode
// follows the record's step. So a pure minigame (a GameSafetySetting, no Category) is never shared, and an IsMiniGame step of
// another quest is neither sent nor taken (the quest follows at its next ordinary step). Their one-time prizes go to everyone
// another way (coop_rewards.c's minigame prizes). Data: tools/coop/quest_minigames.py from RSDB/Challenge.
// TASK-170 (Saito 2026-12-05): a key-crystal shrine's delivery steps are this player's own. Delivering a crystal set
// KeyCrystalDungeonState.<shrine> through PointAndActiveWarp -> ChangeToKeyStone -> Open; sent on, the other games played the
// delivery scene too, which puts Link at the pedestal (Dani was taken to Saito's shrine, Dungeon134). Only the end states
// (Open, Enter, Clear: the shrine opened, entered, done) are shared; the steps before are neither sent nor taken.
// TASK-178 (players' report: "unlocking a sky tower at the same time one player will be released and have falling VFXs stuck to
// them"): the tower launch reads IsOpenCannon.TowerNN twice (DmF_SY_Cannon's start: not open -> its first-launch end End_1st emits
// Ply_Scan_Air / _LeftHand on Link; LaunchPlayerNN after it: open -> released, the scan DmF_SY_MapOpen that fades them skipped).
// Another player's open flag landing between the two left the effects on for good. These flags (and DmF_SY_Cannon's played flag,
// read nine times on its first-launch path) are held while this game runs an event and written when it ends (Fable
// fable-178-skyview/report.md). Not sent back meanwhile: P.cur keeps this game's value until the write.
static int event_read_flag(uint32_t flag) {
    static uint32_t f[16];
    static int have;
    if (!have) {
        char nm[64];
        for (int n = 0; n < 15; n++) snprintf(nm, sizeof nm, "IsOpenCannon.Tower%02d", n + 1), f[n] = game_flag_hash(nm);
        f[15] = game_flag_hash("HavePlayedEvent.DmF_SY_Cannon");
        have = 1;
    }
    for (int n = 0; n < 16; n++) if (f[n] == flag) return 1;
    return 0;
}
static struct { int i; int32_t v; } g_evheld[16];   // under lock
static int g_nevheld;
// TASK-178 (players' report: "Lightroots will only reveal the map and lighten the area to the other player after a save and
// reload"): the Depths darkness and map reveal are one mask (MinusFieldMapMask) that re-reads the Lightroot flags only on the
// Lightroot's event, the game's changed-flag ring, or after a load (SeqOneShotRequestUpdateMinusFieldMapMaskAll). A raw write of an
// ArrivalPointState flag (order 2: the 120 Lightroots) asks for the game's own refresh-all once, on the game thread.
static volatile int g_mask_refresh;
#define KC_SHRINES 152   // KeyCrystalDungeonState.Dungeon000..151 (the game's flag list, gd_names.py)
static int keycrystal_step(uint32_t flag, uint32_t v) {
    static uint32_t kc[KC_SHRINES];
    static int have;
    if (!have) {
        char nm[64];
        for (int n = 0; n < KC_SHRINES; n++) snprintf(nm, sizeof nm, "KeyCrystalDungeonState.Dungeon%03d", n), kc[n] = game_flag_hash(nm);
        have = 1;
    }
    int is = 0;
    for (int n = 0; n < KC_SHRINES && !is; n++) is = kc[n] == flag;
    if (!is) return 0;
    return v != 0x1818ec02u && v != 0x7e731eeeu && v != 0x62965740u;   // murmur3 "Open", "Enter", "Clear"
}

static int minigame_value(uint32_t flag, uint32_t v) {
    for (size_t k = 0; k < sizeof kMinigameQuests / sizeof kMinigameQuests[0]; k++)
        if (kMinigameQuests[k] == flag) return 1;
    for (size_t k = 0; k < sizeof kMinigameSteps / sizeof kMinigameSteps[0]; k++)
        if (kMinigameSteps[k].flag == flag && kMinigameSteps[k].step == v) return 1;
    return 0;
}
#include "coop_hidden_items.h"
#include "input.h"   // menu_ui_open: the game's own UI screens
#define NCOUNT (sizeof kCounterFlags / sizeof kCounterFlags[0])
#define QUEST_COMPLETE 0x4c0a63f4u   // murmur3("Complete"): a quest's last step (Step_<quest>)
// TASK-168: the Master Sword for every player (master_sword_check, below)
#define HAVE_MASTER_SWORD 0x3f48a65fu     // HaveMasterSword
#define MASTER_SWORD "Weapon_Sword_070"
static volatile int g_ms_check;          // 1: check at the next free moment (set by another player's flag or a load)

// coop_rewards.c (TASK-121): quest rewards for every player
void coop_rewards_start(int on);
void coop_rewards_connected(void);
void coop_rewards_line(const char *line);
void coop_rewards_other(uint32_t quest);
int coop_rewards_event_running(void);   // TASK-178: an event runs in this game now
int coop_rewards_wants_all(void);
size_t coop_rewards_lines(char *out, size_t cap, int ready, const uint32_t *done, int ndone);
void coop_rewards_tick(Cpu *c, int synced);
void coop_rewards_minigame_won(uint32_t guard);   // TASK-136

enum { NFLAGS = sizeof kSharedFlags / sizeof kSharedFlags[0] };
#define POLL_MS 250
#define RESOLVE_MS 5000    // the table's entries again (a reload may move them)
#define BURST 150          // more changes than this in one poll: a reload
#define RELOAD_SETTLE_MS 2000
#define MUTE_CHANGES 6     // own changes of one flag within MUTE_WINDOW_MS: muted
#define MUTE_WINDOW_MS 60000

// The map stamps (Saito's J-023): 300 slots of three arrays under MapData.IconData (struct aa009a6b): the map layer
// (an enum: Sky/Ground/Underground), the stamp (an enum: Invalid = an empty slot, Sword, Pot, ...) and the place on the
// map (Vector2: x, z).
#define STAMPS 300
#define STAMP_LAYERS 0xd2025694u
#define STAMP_TYPES 0x14d7f4c4u
#define STAMP_PLACES 0xf24fc2e7u
#define STAMP_INVALID 0x7e3d1e46u   // murmur3("Invalid")
// The map pins (Saito's J-029): struct f071a94b, slot i = the pin of colour i (Red, Blue, Yellow, Green, Purple,
// LightBlue); placed when the colour array holds that colour (Invalid not), the place in the Vector3 array.
#define PINS 6
#define PIN_COLOURS 0x1b62aa42u
#define PIN_PLACES 0x5f93e70fu

// Queued rewards/steps/items. A join snapshot brings a whole game's worth at once (TASK-081: Saito's save gave 98
// Lights, 132 seeds, 24 gems and 2 hearts = 256, the old size, and the host's abilities that came next were dropped). The game
// has 152 shrines, 1000 Koroks, 147 Bubbul gems, 6 boss hearts, ~300 quests, ~126 story movies (played flags only) and ~60 abilities
// and story items: 2048 holds all of it.
#define ACTS_MAX 2048
static struct {
    int on, role;          // role 1 host, 2 guest
    int have;              // values read at least once
    int synced;            // guest: the host's snapshot is in (host: always)
    unsigned kept;         // PROP-009: done here, not at the host's snapshot: kept and sent back
    uint64_t at[NFLAGS];   // value addresses (0: not in this game's table)
    uint64_t copy_at[NFLAGS];   // TASK-172: type 'A' only, the saved copy's element 0 (game_flag_copy_at)
    int32_t cur[NFLAGS];   // the shared state as this side knows it
    uint8_t muted[NFLAGS], nchg[NFLAGS];
    // TASK-122: a quest step this game was told to take (another player's, live or from the join catch-up), from the flag's
    // write until the game's own record has it: on the way the game shows the steps before it (its quest manager writes back
    // the step it knew, e.g. Ready; take_step passes NotReady -> Ready -> ... -> the target, the game's own order). Those are
    // not this player's progress and are not sent; reaching the target ends it; a step past the target is this player's own
    // progress again.
    uint8_t stepping[NFLAGS];     // 1 written, the game's step change still to run; 2 it ran
    unsigned quest_unread;        // TASK-122: catch-up quest steps this game had no place for yet (not written)
    int stepping_said;            // quests still on their way after the catch-up's batch (logged when they are all there)
    int32_t step_to[NFLAGS];
    uint64_t chg_since[NFLAGS];
    uint64_t next_poll, next_resolve;
    uint64_t link, link_back_at;   // Link's actor as last seen; when a new one appeared (0: no reload pending)
    int snap_next;         // host: the next flag of a pending snapshot (-1 none)
    int is_ref;            // TASK-119: a joined game that is the world reference (settles pin slots as a host does)
    int seed;              // TASK-118: a server asked this game for the first snapshot ("G?"): it sends one as a host does
    int pending[NFLAGS];   // flags changed here, to send
    int npending;
    unsigned sent, applied, restored, muted_n;
    struct { uint8_t kind; uint32_t quest, step; uint64_t key; char item[64]; } acts[ACTS_MAX];   // for the game's thread: 1 Light of
    int nacts;                 // Blessing, 2 Korok seed, 3 a quest's step change, (4 unused: was a story movie), 5 an ability or story item,
                               // 6 counted items (Sage's Wills; quest = how many), 7 a Bubbul gem, 8 a heart container
    int will_last, will_known, will_expect;   // this game's Sage's Wills, and how many came from others (not ours)
    int will_own;          // own Wills not sent yet: the game's thread names their chest first (TASK-033)
    uint32_t will_mask;    // TASK-095: the 20 Will chests (kWillChests) opened here or whose Will came from another player
    int will_mask_known;   // the game's thread has read them (the host's snapshot waits for it)
    int will_back;         // guest: send this game's Will chests to the host once its snapshot is in (as PROP-009)
    int32_t cnt_last[NCOUNT], cnt_add[NCOUNT];   // the defeated counters (J-036/038): as last seen; others' increases to add
    int32_t cnt_expect[NCOUNT];   // guest: rises to come from our copies of the host's enemies dying (not ours to send)
    uint64_t cnt_expect_until[NCOUNT];
    int cnt_known;
    char count_out[8192];
    size_t ncount_out;
    char items[2][64][64];     // this game's abilities and one-of-a-kind key items as last read (story items for everyone)
    int nitems[2], items_known;
    uint64_t next_items;
    char item_out[4096];       // "A <item>" lines to send
    size_t nitem_out;
    int items_all;             // send the whole list (a join)
    struct { uint32_t layer, type; float x, z; } stamps[STAMPS];   // the map stamps as last read (or written by us)
    struct { uint32_t colour; float p[3]; } pins[PINS];            // the map pins, likewise
    int stamps_known, stamps_all;
    char stamp_out[16384];     // "M" lines to send
    size_t nstamp_out;
} P;
// The defeated counters (kCounterFlags, Saito's J-036/J-038): summed. Each game sends the increases it made itself,
// "N <hash> <n>", and adds the others' to its own; an increase that came from another player is counted as seen, so it
// is never sent back (counters_poll).
static int counter_index(uint32_t h) {
    int lo = 0, hi = (int)NCOUNT - 1;
    while (lo <= hi) {
        int m = (lo + hi) / 2;
        if (kCounterFlags[m].hash == h) return m;
        if (kCounterFlags[m].hash < h) lo = m + 1; else hi = m - 1;
    }
    return -1;
}
#define CLEAR_VALUE 0x62965740u   // murmur3("Clear"): DungeonState and KorokCarryProgress
static PlatMutex lock = PLAT_MUTEX_INIT;

// TASK-173: counters of what THIS player spent, which shared_flags.py's rule took for world progress. Npc_Goddess_UtuwaSum (Lights
// given at Goddess Statues, +4 per vessel: DmF_SY_StatueVenus ends its offers at 152) held the group's total in every game (Saito's
// 140 against 61 shrines: three more vessels by anyone and every statue would stop); ExchangedCaveMasterMedalNum is Koltin's count
// of gems traded (his prize tiers), NpcDemonStatue_UtuwaSum the Horned Statue's. Each player's own: never sent, never taken.
static int own_counter(uint32_t hash) {
    return hash == 0xaf0492e8u /* Npc_Goddess_UtuwaSum */ || hash == 0x2cda0c19u /* NpcDemonStatue_UtuwaSum */ ||
           hash == 0xc553b03eu /* ExchangedCaveMasterMedalNum */;
}
static int find(uint32_t hash) {
    if (own_counter(hash)) return -1;   // TASK-173
    int lo = 0, hi = NFLAGS - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (kSharedFlags[mid].hash == hash) return mid;
        if (kSharedFlags[mid].hash < hash) lo = mid + 1;
        else hi = mid - 1;
    }
    return -1;
}

// The three tables as copied by this poll (copy_tables): a value is read from the copy when its address lies in it.
static struct { uint64_t base[3], size[3]; uint8_t *buf[3]; int ok; } T;

static void copy_tables(void) {
    T.ok = 0;
    uint64_t base[3], size[3];
    if (!game_flag_tables(base, size)) return;
    for (int k = 0; k < 3; k++) {
        if (size[k] != T.size[k]) free(T.buf[k]), T.buf[k] = size[k] ? malloc(size[k]) : NULL;
        T.base[k] = base[k], T.size[k] = size[k];
        if (size[k] && (!T.buf[k] || !plat_mem_read(base[k], T.buf[k], size[k]))) return;
    }
    T.ok = 1;
}

// TASK-172: the catch-up's Hestu values (host or server), held until "G!" (hestu_join, below)
#define HESTU_N (sizeof kHestuGroup / sizeof kHestuGroup[0])
static struct { int32_t v[HESTU_N]; uint8_t have[HESTU_N]; int any; } g_hestu;   // the catch-up's values, until "G!"

static int read_value(int i, int32_t *v) {
    if (!P.at[i]) return 0;
    if (kSharedFlags[i].type == 'A') return plat_mem_read(P.at[i], v, 4);   // TASK-172: an array element, outside the copied tables
    if (T.ok) {
        int k = kSharedFlags[i].type == 'B' ? 0 : kSharedFlags[i].type == 'E' ? 1 : 2;
        uint64_t off = P.at[i] - T.base[k];
        if (P.at[i] >= T.base[k] && off + 4 <= T.size[k]) {
            if (k == 0) *v = T.buf[k][off] != 0;
            else memcpy(v, T.buf[k] + off, 4);
            return 1;
        }
    }
    if (kSharedFlags[i].type == 'B') {
        uint8_t b;
        if (!plat_mem_read(P.at[i], &b, 1)) return 0;
        *v = b != 0;
        return 1;
    }
    return plat_mem_read(P.at[i], v, 4);
}

// The value and the copy the game saves (coop-tests 100: a save keeps the copy, not the value): a bool's byte 23 after
// its value byte 22, an enum's and an int's word +32 after the value at +28.
// TASK-172: an int array's element 0 ('A') has its saved copy in another array (P.copy_at).
static void write_value(int i, int32_t v) {
    game_flag_write_at(P.at[i], kSharedFlags[i].type, v);
    if (kSharedFlags[i].type == 'E' && kSharedFlags[i].order == 2) g_mask_refresh = 1;   // TASK-178: a Lightroot
    if (kSharedFlags[i].type == 'A' && P.copy_at[i] && plat_mem_readable(P.copy_at[i], 4)) *(volatile int32_t *)(uintptr_t)P.copy_at[i] = v;
}

static uint64_t resolve_one(int i) {
    if (own_counter(kSharedFlags[i].hash)) return P.at[i] = 0;   // TASK-173: this player's own (not polled, not written)
    P.at[i] = game_flag_value_at(kSharedFlags[i].hash, kSharedFlags[i].type);
    if (kSharedFlags[i].type == 'A') P.copy_at[i] = P.at[i] ? game_flag_copy_at(kSharedFlags[i].hash, 'A') : 0;
    return P.at[i];
}

static int resolve(void) {
    int n = 0;
    for (int i = 0; i < NFLAGS; i++)
        if (resolve_one(i)) n++;
    return n;
}

static void will_recv_load(void);   // TASK-090 (with the Will chests below)
void coop_progress_start(int role) {
    const char *e = cfg_get("TOTK_COOP_PROGRESS");
    P.on = e && !strcmp(e, "1");
    P.role = role;
    P.synced = role == 1;
    P.snap_next = -1;
    if (P.on) will_recv_load();   // TASK-090: the chests whose Will came from another player, kept across sessions
    coop_rewards_start(P.on);   // TASK-121
    if (P.on) rt_log("coop: shared progress on (%d flags; TOTK_COOP_PROGRESS=1), no story movie replay", NFLAGS);
}

void coop_progress_ref(int is_ref) {
    plat_mutex_lock(&lock);
    P.is_ref = is_ref;
    plat_mutex_unlock(&lock);
}

void coop_progress_connected(void) {   // host: a guest joined; guest: joined the host
    plat_mutex_lock(&lock);
    if (P.role == 1) P.snap_next = 0;
    else P.synced = 0, P.will_back = 1, P.seed = 0, P.snap_next = -1, memset(&g_hestu, 0, sizeof g_hestu);   // TASK-172
    P.items_all = 1;   // this side's abilities and story items, all of them, so the other side can catch up
    P.stamps_all = 1;  // and its map stamps
    plat_mutex_unlock(&lock);
    coop_rewards_connected();   // TASK-121: and every quest reward line it knows
}

// ---- abilities and story items for everyone (scope: "abilities unlock for everyone as the story gives them"; quest
// items for every character). Each game reads its own Pouch.SpecialPower names (Ultrahand, Fuse, ...) and its
// one-of-a-kind key items (Pouch.KeyItem with no count: the Purah Pad, the camera, the paraglider, quest rewards) once a
// second; what is new is announced ("A <item>"), and a game that hasn't got it adds it (the pouch add, as the rewards).
// Counted key items stay each player's: Lights and seeds come as rewards, gems/charges/maps/coupons are loot. On a join
// both sides send their whole list, so a player catches up on what came while they were away.
#define POWER_NAMES 0x12560253u    // Pouch.SpecialPower.Content.Name
#define KEY_NAMES 0x22c6530au      // Pouch.KeyItem.Content.Name
#define KEY_COUNTS 0x60fac288u     // Pouch.KeyItem.Content.StockNum (-1: not counted)

// 1 when both lists could be read, even empty: a character with nothing yet has a known (empty) list. It returned "has
// any" before, so a new character's lists were never known and its FIRST ability or story item became the known state
// unannounced: the play test's Fuse (josh) and the Pad/Ultrahand (saito) reached the other game only in a join's whole
// list (TASK-067, coop-tests 199).
// Key items the game never puts in a slot (kHiddenItems, from the game's own PouchContentParam: SpecialDeal
// NotPushToPouch) are owned when their IsGet.<name> is set: the Purah Pad's Album, the camera's Compendium, the Pad's
// fast travel. Read with the slots, they reach the others as any story item does (TASK-074, coop-tests 204: before, the
// Album came only from a hand-written "comes with" list for the Pad, and the rest never).
#define NHIDDEN (sizeof kHiddenItems / sizeof kHiddenItems[0])
static int hidden_owned(size_t i) {   // 1 set, 0 not, -1 not readable yet
    uint64_t at = game_flag_value_at(kHiddenItems[i].is_get, 'B');
    if (!at || !plat_mem_readable(at, 1)) return -1;
    return *(volatile uint8_t *)(uintptr_t)at != 0;
}
static int hidden_index(const char *item) {
    for (size_t i = 0; i < NHIDDEN; i++)
        if (!strcmp(kHiddenItems[i].name, item)) return (int)i;
    return -1;
}
static int read_items(char out[2][64][64], int n[2]) {
    n[0] = n[1] = 0;
    char name[64];
    int got[2] = {0, 0};
    for (int i = 0; i < 64 && game_str_array_get(POWER_NAMES, i, name); i++) {
        got[0] = 1;
        if (name[0]) memcpy(out[0][n[0]++], name, 64);
    }
    for (int i = 0; i < 64 && game_str_array_get(KEY_NAMES, i, name); i++) {
        int32_t cnt = 0;
        got[1] = 1;
        if (name[0] && game_int_array_get(KEY_COUNTS, i, &cnt) && cnt < 0) memcpy(out[1][n[1]++], name, 64);
    }
    for (size_t i = 0; i < NHIDDEN; i++) {
        int own = hidden_owned(i);
        if (own < 0) return 0;   // the lists are known only with these (else a flag that turns readable looks new)
        if (own && n[1] < 64) snprintf(out[1][n[1]++], 64, "%s", kHiddenItems[i].name);
    }
    return got[0] && got[1];
}

static int has_item(const char *item) {
    char cur[2][64][64];
    int n[2];
    if (!read_items(cur, n)) return -1;
    for (int k = 0; k < 2; k++)
        for (int i = 0; i < n[k]; i++)
            if (!strcmp(cur[k][i], item)) return 1;
    return 0;
}

static void item_announce(const char *item) {
    size_t len = strlen(item);
    if (P.nitem_out + len + 4 > sizeof P.item_out) return;
    P.nitem_out += (size_t)snprintf(P.item_out + P.nitem_out, sizeof P.item_out - P.nitem_out, "A %s\n", item);
}

// Sage's Wills (Josh 2026-11-25: shared): no flag marks each one, so this game's count is watched; a rise that didn't
// come from another player ("S Obj_SageWill <n>", given here: will_expect) is announced, and the others add as many.
#define SAGE_WILL "Obj_SageWill"
static void wills_poll(int reload) {
    char name[64];
    int32_t cnt = -1;
    for (int i = 0; i < 64 && game_str_array_get(KEY_NAMES, i, name); i++)
        if (!strcmp(name, SAGE_WILL)) { game_int_array_get(KEY_COUNTS, i, &cnt); break; }
    int now_n = cnt > 0 ? cnt : 0;
    if (P.will_known && !reload && P.synced && now_n > P.will_last) {
        int rise = now_n - P.will_last, from_others = rise < P.will_expect ? rise : P.will_expect;
        P.will_expect -= from_others;
        int own = rise - from_others;
        if (own > 0) P.will_own += own;   // sent by coop_progress_tick with the chest it came from
    }
    P.will_last = now_n, P.will_known = 1;
}

// Guest: a copy of the host's enemy died here (coop.c mirror_life): the host counts that defeat and sends it, so the
// rise it makes in this game's counters of that kind (within 10 s) isn't sent back
void coop_progress_copy_defeated(const char *kind) {
    if (!P.on || !kind) return;
    plat_mutex_lock(&lock);
    uint64_t until = plat_now_ms() + 10000;
    for (size_t i = 0; i < NCOUNT; i++)
        if (!strcmp(kCounterFlags[i].kind, kind)) P.cnt_expect[i]++, P.cnt_expect_until[i] = until;
    plat_mutex_unlock(&lock);
}

static void counters_poll(int reload) {   // under lock
    int sent = 0, added = 0, mirrored = 0, last_i = -1;
    uint64_t now = plat_now_ms();
    for (size_t i = 0; i < NCOUNT; i++) {
        if (P.cnt_expect[i] && now > P.cnt_expect_until[i]) P.cnt_expect[i] = 0;
        uint64_t at = game_flag_value_at(kCounterFlags[i].hash, 'I');
        if (!at || !plat_mem_readable(at, 8)) continue;
        int32_t v = *(volatile int32_t *)(uintptr_t)at, was = v;
        // 1. this game's own rise since the last poll: a copy of the host's enemy dying is the host's (undone here, it
        //    comes as the host's N line); the rest is this game's own and is sent
        if (P.cnt_known && !reload && P.synced && v > P.cnt_last[i]) {
            int rise = v - P.cnt_last[i], theirs = rise < P.cnt_expect[i] ? rise : P.cnt_expect[i];
            rt_log("coop: counters: %08x (%s) %d -> %d here: %d this game's own (sent), %d a copy's (the host's, undone)",
                   kCounterFlags[i].hash, kCounterFlags[i].kind, P.cnt_last[i], v, rise - theirs, theirs);
            P.cnt_expect[i] -= theirs, mirrored += theirs, v -= theirs;
            if (rise > theirs && P.ncount_out + 32 < sizeof P.count_out) {
                P.ncount_out += (size_t)snprintf(P.count_out + P.ncount_out, sizeof P.count_out - P.ncount_out, "N %08x %d\n",
                                                 kCounterFlags[i].hash, rise - theirs);
                sent += rise - theirs;
            }
        }
        // 2. the other players' increases (counted as seen). Done after 1: when a guest's hit kills its copy, the copy's
        //    rise and the host's N line for that kill can come in the same poll (TASK-012: it was counted twice)
        if (P.cnt_add[i]) {
            rt_log("coop: counters: %08x (%s) %d -> %d: +%d from the other players", kCounterFlags[i].hash, kCounterFlags[i].kind,
                   v, v + P.cnt_add[i], P.cnt_add[i]);
            v += P.cnt_add[i], added += P.cnt_add[i], P.cnt_add[i] = 0;
        }
        if (v != was) game_flag_write_at(at, 'I', v);
        if (P.cnt_known && v != P.cnt_last[i]) last_i = (int)i;
        P.cnt_last[i] = v;
    }
    P.cnt_known = 1;
    if (last_i >= 0 && (sent || added || mirrored))
        rt_log("coop: shared progress: counter %08x (%s) now %d", kCounterFlags[last_i].hash, kCounterFlags[last_i].kind, P.cnt_last[last_i]);
    if (sent) rt_log("coop: shared progress: %d enemy defeat(s) here: counted for the other players", sent);
    if (added) rt_log("coop: shared progress: %d enemy defeat(s) by the other players added here", added);
    if (mirrored) rt_log("coop: shared progress: %d defeat(s) of copies of the host's enemies: the host's, not counted again", mirrored);
}

static void items_poll(uint64_t now, int reload) {
    if (now < P.next_items && !P.items_all) return;
    P.next_items = now + 1000;
    wills_poll(reload);
    counters_poll(reload);
    char cur[2][64][64];
    int n[2];
    if (!read_items(cur, n)) return;
    if (P.items_known && !reload && P.synced)
        for (int k = 0; k < 2; k++)
            for (int i = 0; i < n[k]; i++) {
                int seen = 0;
                for (int j = 0; j < P.nitems[k] && !seen; j++) seen = !strcmp(P.items[k][j], cur[k][i]);
                if (!seen) {
                    rt_log("coop: shared progress: %s is new here (%s): to the other players", cur[k][i], k ? "story item" : "ability");
                    item_announce(cur[k][i]);
                }
            }
    if (P.items_all && P.synced) {
        for (int k = 0; k < 2; k++)
            for (int i = 0; i < n[k]; i++) item_announce(cur[k][i]);
        P.items_all = 0;
        rt_log("coop: shared progress: this game's %d abilities and %d story items sent (a join)", n[0], n[1]);
    }
    memcpy(P.items, cur, sizeof cur), memcpy(P.nitems, n, sizeof n), P.items_known = 1;
}

// ---- shared map stamps (scope: "shared map markers"; Saito's J-023 proposal 1). Each game reads its 300 stamp slots
// once a second; a slot that changed is announced: "M + <layer> <type> <x> <z>" for a stamp now there, "M - <type> <x>
// <z>" for one gone. The other game puts a new one in its own first free slot (two players stamping at once can't take
// each other's slot), unless it has that stamp there already, and takes a gone one out by type and place. Both copies
// of each array are written (the saved one too), so the next autosave keeps it. On a join both sides send all theirs.
typedef struct { uint64_t live, saved; uint32_t count; int size; } Arr;

static int stamp_arrays(Arr a[3]) {
    const uint32_t h[3] = {STAMP_LAYERS, STAMP_TYPES, STAMP_PLACES};
    for (int k = 0; k < 3; k++)
        if (!game_array_elems(h[k], &a[k].live, &a[k].saved, &a[k].count, &a[k].size) || a[k].count < STAMPS) return 0;
    return 1;
}

static int read_stamps(Arr a[3], uint32_t layer[STAMPS], uint32_t type[STAMPS], float xz[STAMPS][2]) {
    return plat_mem_read(a[0].live, layer, 4 * STAMPS) && plat_mem_read(a[1].live, type, 4 * STAMPS) &&
           plat_mem_read(a[2].live, xz, 8 * STAMPS);
}

static void write_slot(Arr a[3], int i, uint32_t layer, uint32_t type, float x, float z) {
    float xz[2] = {x, z};
    for (int c = 0; c < 2; c++) {   // the live arrays and the saved copies
        uint64_t L = c ? a[0].saved : a[0].live, T2 = c ? a[1].saved : a[1].live, X = c ? a[2].saved : a[2].live;
        if (!L || !T2 || !X || !plat_mem_readable(X + 8ull * (uint64_t)i, 8)) continue;
        *(volatile uint32_t *)(uintptr_t)(L + 4ull * (uint64_t)i) = layer;
        *(volatile uint32_t *)(uintptr_t)(T2 + 4ull * (uint64_t)i) = type;
        memcpy((void *)(uintptr_t)(X + 8ull * (uint64_t)i), xz, 8);
    }
    P.stamps[i].layer = layer, P.stamps[i].type = type, P.stamps[i].x = x, P.stamps[i].z = z;
}

static void stamp_say(const char *fmt, ...) {
    char line[128];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (n > 0 && P.nstamp_out + (size_t)n < sizeof P.stamp_out) memcpy(P.stamp_out + P.nstamp_out, line, (size_t)n), P.nstamp_out += (size_t)n;
}

static void stamps_poll(int reload) {
    Arr a[3];
    static uint32_t layer[STAMPS], type[STAMPS];
    static float xz[STAMPS][2];
    if (!stamp_arrays(a) || !read_stamps(a, layer, type, xz)) return;
    if (P.stamps_known && !reload && P.synced)
        for (int i = 0; i < STAMPS; i++) {
            int was = P.stamps[i].type != STAMP_INVALID, now = type[i] != STAMP_INVALID;
            if (P.stamps[i].type == type[i] && P.stamps[i].layer == layer[i] && P.stamps[i].x == xz[i][0] && P.stamps[i].z == xz[i][1])
                continue;
            if (was) stamp_say("M - %x %.1f %.1f\n", P.stamps[i].type, P.stamps[i].x, P.stamps[i].z);
            if (now) stamp_say("M + %x %x %.1f %.1f\n", layer[i], type[i], xz[i][0], xz[i][1]);
            rt_log("coop: shared progress: map stamp slot %d %s here: to the other players", i, now ? "placed" : "removed");
        }
    if (P.stamps_all && P.synced) {
        for (int i = 0; i < STAMPS; i++)
            if (type[i] != STAMP_INVALID) stamp_say("M + %x %x %.1f %.1f\n", layer[i], type[i], xz[i][0], xz[i][1]);
        P.stamps_all = 0;
    }
    for (int i = 0; i < STAMPS; i++) P.stamps[i].layer = layer[i], P.stamps[i].type = type[i], P.stamps[i].x = xz[i][0], P.stamps[i].z = xz[i][1];
    P.stamps_known = 1;
}

// Pins: "Q <slot> <colour> <x> <y> <z>" placed or moved, "Q <slot> -" removed; the other game writes the place first,
// then the colour (both copies). One pin per colour per world, so a pin placed elsewhere simply moves.
// The same colour changed in two games at once (TASK-051): every pin line passes through the host, and the host's order
// decides ("last" = the last one the host applied). The host sends every pin it applies from a guest's line out again, to
// every game including its sender, so all games end with the host's latest. Without it two crossing lines (host's red at A,
// guest's red at B) swapped the pins: each game showed the other's. A game that writes a pin it already shows doesn't send
// it on (P.pins is updated with the write, so pins_poll sees no change): no loop.
static int pin_arrays(Arr a[2]) {
    return game_array_elems(PIN_COLOURS, &a[0].live, &a[0].saved, &a[0].count, &a[0].size) && a[0].count >= PINS &&
           game_array_elems(PIN_PLACES, &a[1].live, &a[1].saved, &a[1].count, &a[1].size) && a[1].count >= PINS && a[1].size == 12;
}

static void pins_poll(int reload) {
    Arr a[2];
    uint32_t col[PINS];
    float pos[PINS][3];
    if (!pin_arrays(a) || !plat_mem_read(a[0].live, col, sizeof col) || !plat_mem_read(a[1].live, pos, sizeof pos)) return;
    int send_all = P.stamps_all;   // a join: all placed pins too (stamps_poll clears the flag after us)
    for (int i = 0; i < PINS; i++) {
        int placed = col[i] != STAMP_INVALID, was = P.pins[i].colour != STAMP_INVALID && P.pins[i].colour;
        int moved = memcmp(P.pins[i].p, pos[i], 12) != 0;
        if (P.stamps_known && !reload && P.synced) {
            if (placed && (!was || moved || send_all)) stamp_say("Q %d %x %.2f %.2f %.2f\n", i, col[i], pos[i][0], pos[i][1], pos[i][2]);
            else if (!placed && was) stamp_say("Q %d -\n", i);
            if (placed != was || (placed && moved))
                rt_log("coop: shared progress: map pin %d %s here: to the other players", i, placed ? "placed" : "removed");
        }
        P.pins[i].colour = col[i], memcpy(P.pins[i].p, pos[i], 12);
    }
}

static void pin_line(const char *line) {   // under lock
    Arr a[2];
    int i;
    unsigned colour;
    float p[3];
    if (!P.synced || !pin_arrays(a) || sscanf(line, "Q %d", &i) != 1 || i < 0 || i >= PINS) return;
    if (sscanf(line, "Q %d %x %f %f %f", &i, &colour, &p[0], &p[1], &p[2]) == 5) {
        for (int c = 0; c < 2; c++) {   // the place first, then the colour that makes it a placed pin
            uint64_t X = c ? a[1].saved : a[1].live, C = c ? a[0].saved : a[0].live;
            if (X && plat_mem_readable(X + 12ull * (uint64_t)i, 12)) memcpy((void *)(uintptr_t)(X + 12ull * (uint64_t)i), p, 12);
            if (C && plat_mem_readable(C + 4ull * (uint64_t)i, 4)) *(volatile uint32_t *)(uintptr_t)(C + 4ull * (uint64_t)i) = colour;
        }
        P.pins[i].colour = colour, memcpy(P.pins[i].p, p, 12);
        rt_log("coop: shared progress: map pin %d at %.0f %.0f %.0f from the other player", i, p[0], p[1], p[2]);
        if (P.role == 1 || P.is_ref) stamp_say("Q %d %x %.2f %.2f %.2f\n", i, colour, p[0], p[1], p[2]);   // the host's (TASK-119: the reference's) order is the order
    } else {
        for (int c = 0; c < 2; c++) {
            uint64_t C = c ? a[0].saved : a[0].live;
            if (C && plat_mem_readable(C + 4ull * (uint64_t)i, 4)) *(volatile uint32_t *)(uintptr_t)(C + 4ull * (uint64_t)i) = STAMP_INVALID;
        }
        P.pins[i].colour = STAMP_INVALID;
        rt_log("coop: shared progress: map pin %d removed by the other player", i);
        if (P.role == 1 || P.is_ref) stamp_say("Q %d -\n", i);
    }
}

static int near_xz(float ax, float az, float bx, float bz) { return (ax - bx) * (ax - bx) + (az - bz) * (az - bz) < 1.0f; }

static void stamp_line(const char *line) {   // under lock
    Arr a[3];
    unsigned layer, type;
    float x, z;
    if (!P.synced || !stamp_arrays(a)) return;
    if (sscanf(line, "M + %x %x %f %f", &layer, &type, &x, &z) == 4 && type != STAMP_INVALID) {
        int free_slot = -1;
        for (int i = 0; i < STAMPS; i++) {
            if (P.stamps[i].type == type && near_xz(P.stamps[i].x, P.stamps[i].z, x, z)) return;   // there already
            if (free_slot < 0 && P.stamps[i].type == STAMP_INVALID) free_slot = i;
        }
        if (free_slot < 0) return;
        write_slot(a, free_slot, layer, type, x, z);
        rt_log("coop: shared progress: map stamp %08x at %.0f %.0f from the other player (slot %d)", type, x, z, free_slot);
    } else if (sscanf(line, "M - %x %f %f", &type, &x, &z) == 3) {
        for (int i = 0; i < STAMPS; i++)
            if (P.stamps[i].type == type && near_xz(P.stamps[i].x, P.stamps[i].z, x, z)) {
                write_slot(a, i, P.stamps[i].layer, STAMP_INVALID, P.stamps[i].x, P.stamps[i].z);
                rt_log("coop: shared progress: map stamp %08x at %.0f %.0f removed by the other player (slot %d)", type, x, z, i);
                return;
            }
    }
}

// Reads the values (at most every POLL_MS); under lock.
static int step_index(uint32_t flag, uint32_t v);   // below (a quest step's place in its quest)
static void poll_values(void) {
    uint64_t now = plat_now_ms();
    if (now < P.next_poll) return;
    P.next_poll = now + POLL_MS;
    if (now >= P.next_resolve) {
        int n = resolve();
        P.next_resolve = now + RESOLVE_MS;
        if (!P.have && n) rt_log("coop: shared progress: %d of %d flags in this game", n, NFLAGS);
        if (!n) return;
    }
    uint64_t link = game_player_actor();
    if (link != P.link) {
        if (P.have && link) P.link_back_at = now, P.next_resolve = 0;   // back after a reload: settle, then restore
        P.link = link;
    }
    // A load (the load list, the Game Over screen, quick load, Continue after the title screen) reads the save's
    // progress.sav, and reads it again after Link is back: its values land after the reload's first poll, so with Link's
    // actor alone they were taken for this player's own changes and sent, undoing the others' progress in every game
    // (TASK-067: the play test's guest at the title screen and back; coop-tests 199 x67c). Each read starts the settle
    // again: the restore runs RELOAD_SETTLE_MS after the last one. Loads before the first poll are the start's.
    static uint32_t loads_seen = UINT32_MAX;
    uint32_t loads = fs_save_load_count();
    if (loads != loads_seen) {
        if (P.have && loads_seen != UINT32_MAX) {
            if (!P.link_back_at) rt_log("coop: shared progress: the game is loading a save: what it brings back is not sent");
            P.link_back_at = now, P.next_resolve = 0;
        }
        loads_seen = loads;
    }
    if (!link) return;
    int reload = 0;
    if (P.link_back_at) {
        if (now - P.link_back_at < RELOAD_SETTLE_MS) return;
        P.link_back_at = 0, reload = 1;
    }
    if (now >= P.next_items || P.items_all || P.stamps_all) pins_poll(reload), stamps_poll(reload);   // once a second
    items_poll(now, reload);
    static int chg[NFLAGS];
    static int32_t val[NFLAGS];
    static unsigned polls;
    uint64_t t0 = plat_now_ns() / 1000;
    copy_tables();
    int nc = 0;
    for (int i = 0; i < NFLAGS; i++) {
        int32_t v;
        if (!read_value(i, &v)) continue;
        if (!P.have) { P.cur[i] = v; continue; }
        if (P.stepping[i] == 2 && v == P.step_to[i] && v == P.cur[i]) {   // TASK-122: the step change ran and the flag has the step
            P.stepping[i] = 0;
            if (P.stepping_said > 0 && !--P.stepping_said) rt_log("coop: shared progress: every catch-up quest has its step here now");
        }
        if (v != P.cur[i]) chg[nc] = i, val[nc++] = v;
    }
    if (polls++ % 1200 == 0) rt_log("coop: shared progress: a poll of %d flags took %llu us", NFLAGS, (unsigned long long)(plat_now_ns() / 1000 - t0));
    if (!P.have) { P.have = 1; return; }
    if (!nc) {
        if (reload) rt_log("coop: shared progress: Link reloaded, no shared flag changed");
        return;
    }
    if (reload || nc > BURST || !P.synced) {
        // a reload (or the guest before the snapshot): the known shared state back into the game
        if (P.synced) {
            for (int k = 0; k < nc; k++) write_value(chg[k], P.cur[chg[k]]);
            P.restored += (unsigned)nc;
            rt_log("coop: shared progress: %d flags changed by a reload: the shared state written back", nc);
        }
        return;
    }
    for (int k = 0; k < nc; k++) {
        int i = chg[k];
        if (P.stepping[i]) {   // TASK-122: our own step change under way (seen: the catch-up's quests passing through Ready)
            int a = step_index(kSharedFlags[i].hash, (uint32_t)val[k]), b = step_index(kSharedFlags[i].hash, (uint32_t)P.step_to[i]);
            if (val[k] == P.step_to[i] && P.stepping[i] == 2) {   // there, after the step change: nothing new to send
                P.stepping[i] = 0, P.cur[i] = val[k];
                if (P.stepping_said > 0 && !--P.stepping_said) rt_log("coop: shared progress: every catch-up quest has its step here now");
                continue;
            }
            if (val[k] == P.step_to[i] || a < 0 || b < 0 || a < b) { P.cur[i] = val[k]; continue; }   // on its way: not ours
            P.stepping[i] = 0;   // further than it was told: this player's own progress (sent below)
        }
        if (P.muted[i]) { P.cur[i] = val[k]; continue; }
        if (now - P.chg_since[i] > MUTE_WINDOW_MS) P.chg_since[i] = now, P.nchg[i] = 0;
        if (++P.nchg[i] > MUTE_CHANGES) {
            P.muted[i] = 1, P.muted_n++;
            rt_log("coop: shared progress: %08x changes too often (%d in a minute): muted", kSharedFlags[i].hash, P.nchg[i]);
            P.cur[i] = val[k];
            continue;
        }
        P.cur[i] = val[k];
        if (kSharedFlags[i].quest && minigame_value(kSharedFlags[i].hash, (uint32_t)val[k])) continue;   // TASK-136: this player's minigame
        if (kSharedFlags[i].type == 'E' && keycrystal_step(kSharedFlags[i].hash, (uint32_t)val[k])) {   // TASK-170
            static int said;
            if (said++ < 20) rt_log("coop: shared progress: %08x = %08x is a key-crystal delivery step: kept to this player (TASK-170)", kSharedFlags[i].hash, (uint32_t)val[k]);
            continue;
        }
        if (P.npending < NFLAGS) P.pending[P.npending++] = i;
        if (P.sent + P.npending <= 200)
            rt_log("coop: shared progress: %08x is now %d here (%c)", kSharedFlags[i].hash, val[k], kSharedFlags[i].type);
    }
}

// TASK-095 (Saito 2026-11-29: "handle the Sage's Wills the same way we handle shrines"): the 20 Sage's Will chests
// (TBox actors with Drop__DropActor = Obj_SageWill, all MainField/Sky; placement hashes from work/actors.json, the same
// list as Completionist Radar's). Each has a Bool64bitKey row in GameDataList (its "opened"; the save lists the set ones:
// 11 of 20 in Saito's save of 2026-11-29). At a join the host sends every one opened here or received ("S Obj_SageWill 1
// <hash>") before "G!", the guest sends its own back after it, and a game pays one only for a chest not opened here and
// not received before, then marks that chest opened (main+0x2ab6dcc, the game's own set) so it can't pay a second one.
static const uint64_t kWillChests[20] = {
    0xf780f78786f1d2a0ull, 0xac4e4eaf6407fa20ull, 0xd23ea2eeae3538c4ull, 0xb201aaf76eaeb3d2ull, 0x1812d5dd4ef8e713ull,
    0x6882417160977dcaull, 0xc6755fd547b2220cull, 0xc66bccf9067079d5ull, 0x1b11c0de5ee0af53ull, 0xe5b43e117bc9ab49ull,
    0x7bd64ac25cb9db77ull, 0xec4e0f5470bf9966ull, 0x8cfa12597ab18f52ull, 0xd5313194bf5cdd08ull, 0x2a3350a404da8513ull,
    0x750a5d848b97c180ull, 0x1b8bf90dba5bd03dull, 0x6a008bda6563a12dull, 0x89191f3dcfc6077dull, 0x9592e71ee6dcfee7ull,
};
static size_t will_lines(char *out, size_t cap) {   // under lock
    size_t n = 0;
    int c = 0;
    for (int i = 0; i < 20; i++)
        if (P.will_mask >> i & 1 && n + 48 < cap)
            n += (size_t)snprintf(out + n, cap - n, "S %s 1 %llx\n", SAGE_WILL, (unsigned long long)kWillChests[i]), c++;
    rt_log("coop: shared progress: %d Sage's Will chests opened or received here sent to the %s", c, P.role == 1 ? "guests (join snapshot)" : P.seed ? "server (the first snapshot)" : "others");
    return n;
}

// The lines to send (both sides), at most cap bytes.
size_t coop_progress_lines(char *out, size_t cap) {
    if (!P.on) return 0;
    size_t n = 0;
    plat_mutex_lock(&lock);
    poll_values();
    if ((P.role == 1 || P.seed) && P.snap_next >= 0 && P.have) {   // TASK-118: also a server's first player
        while (P.snap_next < NFLAGS && n + 32 < cap) {
            int i = P.snap_next++;
            if (P.at[i]) n += (size_t)snprintf(out + n, cap - n, "G %x %d\n", kSharedFlags[i].hash, P.cur[i]);
        }
        if (P.snap_next >= NFLAGS && P.will_mask_known && n + 20 * 48 + 4 < cap) {
            n += will_lines(out + n, cap - n);   // TASK-095: the Will chests, as the shrines: opened anywhere, paid where not
            n += (size_t)snprintf(out + n, cap - n, "G!\n");
            P.snap_next = -1;
            rt_log("coop: shared progress: snapshot sent to the %s", P.role == 1 ? "guest" : "server (the session's first)");
        }
    }
    if (P.role != 1 && P.synced && P.will_back && P.will_mask_known && n + 20 * 48 < cap) {
        n += will_lines(out + n, cap - n);   // TASK-095: this guest's Will chests to the host (and on to the others)
        P.will_back = 0;
    }
    int k = 0;
    if (P.synced)
        for (; k < P.npending && n + 32 < cap; k++) {
            int i = P.pending[k];
            n += (size_t)snprintf(out + n, cap - n, "G %x %d\n", kSharedFlags[i].hash, P.cur[i]);
            P.sent++;
        }
    if (P.nitem_out && n + P.nitem_out < cap) memcpy(out + n, P.item_out, P.nitem_out), n += P.nitem_out, P.nitem_out = 0;
    if (P.nstamp_out && n + P.nstamp_out < cap) memcpy(out + n, P.stamp_out, P.nstamp_out), n += P.nstamp_out, P.nstamp_out = 0;
    if (P.ncount_out && n + P.ncount_out < cap) memcpy(out + n, P.count_out, P.ncount_out), n += P.ncount_out, P.ncount_out = 0;
    memmove(P.pending, P.pending + k, (size_t)(P.npending - k) * sizeof P.pending[0]);
    P.npending -= k;
    {   // TASK-121: quest reward lines (a join's whole list waits until this game is synced and has its values)
        static uint32_t done[NFLAGS];
        int nd = 0;
        if (coop_rewards_wants_all() && P.synced && P.have)
            for (int i = 0; i < NFLAGS; i++)
                if (kSharedFlags[i].quest && P.at[i] && (uint32_t)P.cur[i] == QUEST_COMPLETE) done[nd++] = kSharedFlags[i].quest;
        if (n + 1 < cap) n += coop_rewards_lines(out + n, cap - n, P.synced && P.have, done, nd);
    }
    plat_mutex_unlock(&lock);
    return n;
}

// ---- rewards (TASK-033, coop-tests 171; TASK-021's findings, coop-tests 160)
// The join snapshot pays too: each player plays their own save (TASK-090: the launcher never builds or pays one), so a
// reward flag the snapshot still changes here is progress the others made without this player, paid nowhere yet; the
// snapshot is this player's whole catch-up. On in a co-op
// profile the launcher made (its coop-profile.txt); TOTK_COOP_SNAPSHOT_PAY=0/1 overrides.
static int snapshot_pay(void) {
    static int v = -1;
    if (v < 0) {
        const char *e = cfg_get("TOTK_COOP_SNAPSHOT_PAY");
        char path[1024];
        snprintf(path, sizeof path, "%s/coop-profile.txt", rt_config()->profile);
        FILE *f = e && *e ? NULL : fopen(path, "r");
        v = e && *e ? atoi(e) > 0 : f != NULL;   // TASK-077: kept (a profile without the launcher's ledger isn't paid for the snapshot)
        if (f) fclose(f);
        rt_log("coop: shared progress: rewards %s the join snapshot (%s)", v ? "also for" : "not for",
               e && *e ? "TOTK_COOP_SNAPSHOT_PAY" : v ? "a launcher-made co-op profile" : "no coop-profile.txt in the profile");
    }
    return v;
}
static int key_count(const char *item) {   // this game's count of a key item (0 none)
    char name[64];
    int32_t cnt = 0;
    for (int i = 0; i < 64 && game_str_array_get(KEY_NAMES, i, name); i++)
        if (!strcmp(name, item)) { game_int_array_get(KEY_COUNTS, i, &cnt); break; }
    return cnt > 0 ? cnt : 0;
}
// Sage's Will chests (lead decision 2026-11-26: one Will per chest per player). A Will got here is sent with the chest
// it came from ("S Obj_SageWill <n> <chest placement hash>", the nearest placed TBox within WILL_CHEST_M of Link when
// the count rose). A game that gets one remembers the chest, and if this player then opens that chest too, the Will
// it gives is taken back (the Will count set one lower) and not sent on; a game that had opened that chest itself
// gets none. (Marking the chest opened on receipt was tried: the game's Bool64bitKey table only holds keys already
// set, main+0x2ab6dcc changes existing ones, so a chest not opened here can't be marked.) Every chest a Will came from
// (own or received) is listed in <profile>/coop-will-chests.txt; TASK-090: the list is kept across sessions and its
// "received" chests are read at start (the launcher no longer marks them opened in a rebuilt save), so a Will received
// in an earlier session is still taken back when this player opens that chest. A Will chest opened while this player
// was away gives them nothing until they open it themselves.
// Test switch TOTK_COOP_WILL_CHEST=<placement hash hex>: own Wills are named as from that chest.
#define WILL_CHEST_M 8.0f
uint64_t coop_nearest_placement(const char *prefix, float max_m);   // coop.c
int coop_delete_nearest(Cpu *c, const char *name, float max_m);    // coop.c (TASK-174)
#define GEM_SWEEP_M 120.0f   // a frog's gem lies within this of the Link who saw it die (mirrors bind within 100 m)
static uint64_t g_gem_sweep_until;
static void will_chest_note(uint64_t key, const char *how) {
    char path[1024];
    snprintf(path, sizeof path, "%s/coop-will-chests.txt", rt_config()->profile);
    FILE *f = fopen(path, "a");
    if (f) fprintf(f, "%016llx %s\n", (unsigned long long)key, how), fclose(f);
}

// A shrine another player cleared while this game's Link is in that same shrine pays no co-op Light there: the game's
// own altar pays him (coop-tests 160: two Lights for whoever touched it second). The gift waits while he is in that
// map (DungeonState.<map>, Sequence_CurrentBanc) and is paid when he leaves it, unless this game's Light count rose
// meanwhile (his altar paid). Not kept across a quit.
#define LIGHT "Obj_DungeonClearSeal"
static struct { uint32_t shrine; int lights_at; } g_held[16];
static int g_nheld;
// TASK-174: the shrine Link is in, watched from his entry: its Light count then (co-op's own gifts while inside absorbed), whether
// the shrine was Clear here already, whether its altar paid. A rise in the count inside is the altar: for a shrine Clear at entry
// (paid already: by co-op, or by this player before) it is a second Light and is taken back (a player redoing a shrine another
// cleared got the co-op Light and the altar's); otherwise it pays this visit's held co-op Light (no co-op Light then).
// Replaces the hold's own baseline, which was read when the queued gift came up (after the player's altar had paid: two Lights).
static struct { uint32_t shrine; int base, clear_at_entry, altar_paid; uint64_t quiet_until; } g_sh;
static uint32_t current_shrine(void) {   // DungeonState.<map> of the map Link is in (0: none read)
    char banc[64] = "", nm[96];
    if (!game_str64_get(game_flag_hash("Sequence_CurrentBanc"), banc) || !banc[0]) return 0;
    snprintf(nm, sizeof nm, "DungeonState.%s", banc);
    return game_flag_hash(nm);
}

// ---- PROP-009 (Saito, 2026-11-28): at a join, completed things are merged both ways, never lost. For the flags that carry a
// reward (a shrine's DungeonState -> Clear: a Light of Blessing; a Korok: a seed; a Bubbul frog: a gem), "done" beats "not done":
// a guest keeps what it has done that the host's snapshot hasn't, and sends it to the host after the snapshot (a live change
// there: the host and every other guest get it, with its reward). Everything else keeps the host's value (some flags go back on
// purpose as quests advance). Abilities and story items already merge both ways (items_all). Rewards: one for each thing a merge
// or a live change completes for a player, never for what they had (so their spent Lights don't matter): the host and the other
// guests are paid by the live path; the joining guest for what the host's snapshot completes (as before, in launcher profiles,
// whose ledger knows what was paid: snapshot_pay, TASK-033).
// TASK-174: a Korok pair ("carry him to his friend", KorokCarryProgress: the table's only reward-2 enums, 100 of them) pays 2
// seeds at its reunion; a hidden Korok (IsAppearKorok, bools) 1. The other players were given 1 for a pair.
static int flag_seeds(uint32_t hash) {
    int i = find(hash);
    return i >= 0 && kSharedFlags[i].type == 'E' ? 2 : 1;
}
static int is_done(int i, int32_t v) {
    if (!kSharedFlags[i].reward) return 0;
    return kSharedFlags[i].type == 'B' ? v != 0 : (uint32_t)v == CLEAR_VALUE;
}
static int step_index(uint32_t flag, uint32_t v) {   // a quest step's place in its quest (kQuestSteps), -1 unknown
    int lo = 0, hi = (int)(sizeof kQuestSteps / sizeof kQuestSteps[0]) - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (kQuestSteps[mid].flag == flag) {
            for (int k = 0; k < kQuestSteps[mid].count; k++) if (kQuestStepValues[kQuestSteps[mid].first + k] == v) return k;
            return -1;
        }
        if (kQuestSteps[mid].flag < flag) lo = mid + 1;
        else hi = mid - 1;
    }
    return -1;
}
// TASK-081 (Saito 2026-11-29: "sync quest flags the same way as shrines"): at a join, progress beats no progress, in both
// directions: a quest's step further along (the game's own step order), a bool the game only ever sets (an event played,
// a place visited, kForwardBools), a shrine Clear / Korok / Bubbul frog (is_done). The host's snapshot brings the host's lead; a guest
// keeps what it has further along and sends it to the host, which passes it on (PROP-009's path).
static int ahead(int i, int32_t mine, int32_t theirs) {
    if (is_done(i, mine) && !is_done(i, theirs)) return 1;
    if (kSharedFlags[i].type == 'B') {   // only where the game only ever sets it (kForwardBools; see tools/coop/quest_steps.py)
        if (!mine || theirs) return 0;
        int lo = 0, hi = (int)(sizeof kForwardBools / sizeof kForwardBools[0]) - 1;
        while (lo <= hi) {
            int mid = (lo + hi) / 2;
            if (kForwardBools[mid] == kSharedFlags[i].hash) return 1;
            if (kForwardBools[mid] < kSharedFlags[i].hash) lo = mid + 1; else hi = mid - 1;
        }
        lo = 0, hi = (int)(sizeof kStoryForwardBools / sizeof kStoryForwardBools[0]) - 1;   // TASK-182
        while (lo <= hi) {
            int mid = (lo + hi) / 2;
            if (kStoryForwardBools[mid] == kSharedFlags[i].hash) return 1;
            if (kStoryForwardBools[mid] < kSharedFlags[i].hash) lo = mid + 1; else hi = mid - 1;
        }
        return 0;
    }
    if (kSharedFlags[i].type == 'E' && kSharedFlags[i].quest) {
        int a = step_index(kSharedFlags[i].hash, (uint32_t)mine), b = step_index(kSharedFlags[i].hash, (uint32_t)theirs);
        return a >= 0 && b >= 0 && a > b;
    }
    return 0;
}
// TASK-182 (Nexus report 2026-12-08: the Great Sky Island shrines never opened): a movie played whose flag is missing. The
// Temple of Time door sets SageOfSky_IsActivateCDungeon only when it plays Rauru's Dm_OP_0035 for the first time; a join that kept
// the played flag (forward) but took the host's 0 for the shrine flag (it was host-wins) left the world without it for good.
// kEventImplies (tools/coop/story_flags.py): flags every play of a movie sets. Once synced, settled and with no event running
// here, a played movie's missing flag is set; the next poll sends it on as this game's own change.
static void story_repair(void) {
    for (size_t k = 0; k < sizeof kEventImplies / sizeof kEventImplies[0]; k++) {
        int ip = find(kEventImplies[k].played), iff = find(kEventImplies[k].flag);
        int32_t played = 0, flag = 0;
        if (ip < 0 || iff < 0 || !read_value(ip, &played) || !read_value(iff, &flag) || played != 1 || flag) continue;
        write_value(iff, 1);
        rt_log("coop: shared progress: %08x set: movie %08x was played without it (TASK-182)", kEventImplies[k].flag, kEventImplies[k].played);
    }
}
// TASK-081: the events that come with a heart container (the boss's heart in the temple; Event/EventFlow DmT_*_BossOut and
// DmT_BZ_GoBackBC show Item_HeartUtuwa). A player who gets one of these as progress from another player (it wasn't played
// here) gets the heart container here; one who fought it picked up their own (the flag is set here already: no line).
static const uint32_t kHeartEvents[] = {
    0x2cec3909,   // HavePlayedEvent.DmT_ZO_BossOut
    0x2ef6cb51,   // HavePlayedEvent.DmT_ZN_BossOut
    0x719fe32e,   // HavePlayedEvent.DmT_GE_BossOut
    0x7aada4db,   // HavePlayedEvent.DmT_BZ_GoBackBC
    0x7ebe5fd4,   // HavePlayedEvent.DmT_GO_BossOut
    0x984bf146,   // HavePlayedEvent.DmT_RT_BossOut
};
static int heart_event(uint32_t h) {
    for (size_t k = 0; k < sizeof kHeartEvents / sizeof kHeartEvents[0]; k++) if (kHeartEvents[k] == h) return 1;
    return 0;
}

// TASK-083: the fast-travel points (a shrine's DungeonState, a Lightroot's ArrivalPointState, a Skyview Tower's
// IsActivateCannon/IsOpenCannon, a shrine's IsVisitLocation.DungeonNNN; kSharedFlags[].order, from shared_flags.py) merge the
// same way, by how far they are: a shrine a guest activated (Open) that the host's snapshot still has as Appear stays activated
// and goes to the host, so nobody loses a travel point at a join (before, only Clear was kept and Open went back to Appear).
// How far: 1 over 0 for a bool, else the value's place in the enum's own GameDataList order (Hidden|Appear|Open|Enter|Clear).
// The other flags: is_done (0 or 1), so a reward flag is kept as PROP-009 had it and the rest stay host-wins (-1 never keeps).
static int progress_rank(int i, int32_t v) {
    int o = kSharedFlags[i].order;
    if (o == 1) return v != 0;
    if (o >= 2 && o - 2 < (int)(sizeof kProgressOrders / sizeof kProgressOrders[0])) {
        for (int k = 0; k < PROGRESS_ORDER_MAX && kProgressOrders[o - 2][k]; k++)
            if (kProgressOrders[o - 2][k] == (uint32_t)v) return k;
        return -1;   // a value outside the game's list: leave it to the host
    }
    return kSharedFlags[i].reward ? is_done(i, v) : -1;
}

// At a join: this player is further than the host's snapshot says (a reward done, a travel point further on).
static int further_here(int i, int32_t here, int32_t host) {
    int a = progress_rank(i, here), b = progress_rank(i, host);
    return a > 0 && b >= 0 && a > b;
}

// TASK-172 (Saito 2026-12-05: Hestu not at Lookout Landing; "we need furthest player rules for this also"): where Hestu stands
// is one state spread over his OldKorok_* flags (kHestuGroup, from shared_flags.py). His own flow (Event/EventFlow/Npc_OldKorok
// Event318 -> 324 -> 253/254) moves him from his first spot to Lookout Landing once 2 upgrades were bought from him there
// (ExpandPouchNum[0]): AtFirst 0, AtTravel 1, TravelState[0] 1; Logic/E-4_c314 then places him at Lookout Landing (created on
// AtTravel or a sage quest done, deleted on AtFinal). Per flag "furthest" can't merge that (AtFirst and later AtTravel go back to
// 0 as he moves on), so at a join the whole group is compared: a guest holds the catch-up's Hestu values (host or server) until
// "G!", then keeps its own group if its Hestu is further (and sends it, PROP-009's path) or takes the catch-up's. Equal: the
// catch-up's, as before. Live lines stay as they are (every game moves him from the same place once joined).
#define HESTU_AT_FINAL 0xb98ebbf8u      // OldKorok_AtFinal: at the Korok Forest
#define HESTU_AT_TRAVEL 0x7fc01f1cu     // OldKorok_AtTravel: Lookout Landing
#define HESTU_HELPED 0x1207793du        // OldKorok_Helped: rescued (his quest, OldKorokHelp)
#define HESTU_TRAVEL 0xac5aa3b6u        // OldKorok_TravelState[0]
#define HESTU_UPGRADES 0x4ddaad86u      // OldKorok_ExpandPouchNum[0]: upgrades bought from him

static int hestu_slot(uint32_t h) {
    int lo = 0, hi = (int)HESTU_N - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (kHestuGroup[mid] == h) return mid;
        if (kHestuGroup[mid] < h) lo = mid + 1; else hi = mid - 1;
    }
    return -1;
}

// How far Hestu is: his place (Korok Forest 3, Lookout Landing 2, rescued 1, not yet 0), then TravelState, then the upgrades.
// get(slot, &v): 1 with the value; a value missing counts as 0.
static int64_t hestu_rank(int (*get)(int, int32_t *)) {
    int32_t f = 0, t = 0, h = 0, ts = 0, up = 0;
    get(hestu_slot(HESTU_AT_FINAL), &f), get(hestu_slot(HESTU_AT_TRAVEL), &t), get(hestu_slot(HESTU_HELPED), &h);
    get(hestu_slot(HESTU_TRAVEL), &ts), get(hestu_slot(HESTU_UPGRADES), &up);
    int stage = f ? 3 : t ? 2 : h ? 1 : 0;
    ts = ts < 0 ? 0 : ts > 999 ? 999 : ts, up = up < 0 ? 0 : up > 999 ? 999 : up;
    return (int64_t)stage * 1000000 + ts * 1000 + up;
}
static int hestu_theirs(int k, int32_t *v) {
    if (k < 0 || !g_hestu.have[k]) return 0;
    *v = g_hestu.v[k];
    return 1;
}
static int hestu_here(int k, int32_t *v) {
    int i = k < 0 ? -1 : find(kHestuGroup[k]);
    if (i < 0 || (!P.at[i] && !resolve_one(i))) return 0;
    int copied = T.ok;   // the game's value now, not the last poll's copy
    T.ok = 0;
    int ok = read_value(i, v);
    T.ok = copied;
    return ok;
}

// "G!" (lock held): settle Hestu between this game and the catch-up.
static void hestu_join(void) {
    int64_t here = hestu_rank(hestu_here), theirs = hestu_rank(hestu_theirs);
    int keep = here > theirs, n = 0;
    for (int k = 0; k < (int)HESTU_N; k++) {
        int i = find(kHestuGroup[k]);
        int32_t v;
        if (i < 0) continue;
        if (keep) {
            if (!hestu_here(k, &v)) continue;
            P.cur[i] = v;
            if (P.npending < NFLAGS) P.pending[P.npending++] = i;
            n++;
        } else if (g_hestu.have[k]) {
            int32_t now_v;
            if (!hestu_here(k, &now_v) || now_v != g_hestu.v[k]) write_value(i, g_hestu.v[k]), n++, P.applied++;
            P.cur[i] = g_hestu.v[k];
        }
    }
    if (keep) P.kept++;
    if (g_hestu.any || here) rt_log("coop: shared progress: Hestu (TASK-172): here %lld, catch-up %lld: %s (%d of his flags %s)", (long long)here,
           (long long)theirs, keep ? "further here: this game's Hestu kept and sent to the others" : "the catch-up's Hestu taken",
           n, keep ? "sent" : "written");
    memset(&g_hestu, 0, sizeof g_hestu);
}

// A "G" line from the other side.
void coop_progress_line(const char *line) {
    if (!P.on) return;
    plat_mutex_lock(&lock);
    if (line[0] == 'q' && line[1] == ' ') coop_rewards_line(line);   // TASK-121: a quest's reward (another player's quest)
    else if (line[0] == 'Q' && line[1] == ' ') pin_line(line);   // another player's map pin
    else if (line[0] == 'N' && line[1] == ' ') {   // another player's enemy defeats (a counter's increase)
        unsigned h = 0;
        int n = 0, i;
        if (P.synced && sscanf(line, "N %x %d", &h, &n) == 2 && n > 0 && n < 1000 && (i = counter_index(h)) >= 0) P.cnt_add[i] += n;
    }
    else if (line[0] == 'S' && line[1] == ' ') {   // another player's counted shared item (Sage's Wills)
        char item[64];
        int n = 0;
        unsigned long long key = 0;   // the chest it came from (TASK-033; none from an older build)
        // TASK-095: kept before the host's snapshot is in too (its Will chests come before "G!"); acted on once synced
        if (sscanf(line, "S %63s %d %llx", item, &n, &key) >= 2 && n > 0 && n < 100 && !strcmp(item, SAGE_WILL) && P.nacts < ACTS_MAX) {
            P.acts[P.nacts].kind = 6, P.acts[P.nacts].quest = (uint32_t)n, P.acts[P.nacts].key = key;
            snprintf(P.acts[P.nacts].item, sizeof P.acts[0].item, "%s", item);
            P.nacts++;
            P.will_expect += n;
        }
    } else if (line[0] == 'M' && line[1] == ' ') stamp_line(line);   // another player's map stamp
    else if (line[0] == 'A' && line[1] == ' ') {   // another player's ability or story item
        // Kept even before the host's snapshot is in (TASK-038): the host sends its whole list on a join together with the
        // first snapshot lines, before "G!", and a guest that dropped them never got the host's abilities and story items
        // (coop-tests 159). They wait in the queue: nothing in it is acted on until this game is synced.
        const char *item = line + 2;
        if (strlen(item) < 64 && P.nacts < ACTS_MAX) {
            int dup = 0;
            for (int k = 0; k < P.nacts && !dup; k++) dup = P.acts[k].kind == 5 && !strcmp(P.acts[k].item, item);
            if (!dup) {   // to the front (TASK-081): a catching-up player gets the abilities before the rewards' banners
                memmove(P.acts + 1, P.acts, (size_t)P.nacts * sizeof P.acts[0]);
                P.acts[0].kind = 5, P.acts[0].step = 0, P.acts[0].quest = 0, P.acts[0].key = 0;
                snprintf(P.acts[0].item, sizeof P.acts[0].item, "%s", item);
                P.nacts++;
            }
        }
    } else if (!strcmp(line, "G?")) {   // TASK-118: the server has nobody to catch us up from: our world starts its catch-up
        P.seed = 1, P.synced = 1, P.will_back = 0, P.snap_next = 0;
        memset(&g_hestu, 0, sizeof g_hestu);   // TASK-172: no catch-up to compare Hestu with
        rt_log("coop: shared progress: the first on the server: this game's snapshot goes to it (the others catch up from it)");
    } else if (!strcmp(line, "G!")) {
        hestu_join();   // TASK-172: before synced (its sends go out with the pending ones)
        P.synced = 1;
        int waiting = 0;
        for (int k = 0; k < P.nacts; k++) waiting += P.acts[k].kind == 5;
        rt_log("coop: shared progress: the host's snapshot is in (%u flags set here; %d of the host's abilities/story items "
               "waiting to be checked; %u things done here and not at the host kept and sent to it)", P.applied, waiting, P.kept);
    } else {
        unsigned h;
        int v, i;
        if (sscanf(line, "G %x %d", &h, &v) == 2 && (i = find(h)) >= 0 && kSharedFlags[i].quest && minigame_value(h, (uint32_t)v)) {
            static int said;   // TASK-136: another player's minigame: not taken here (it would start the minigame in this game)
            if (said++ < 20) rt_log("coop: shared progress: %08x = %08x is another player's minigame: not taken here", h, (uint32_t)v);
        } else if (sscanf(line, "G %x %d", &h, &v) == 2 && (i = find(h)) >= 0 && kSharedFlags[i].type == 'E' && keycrystal_step(h, (uint32_t)v)) {
            static int said;   // TASK-170: another player's key-crystal delivery step: taken here it plays the delivery scene here
            if (said++ < 20) rt_log("coop: shared progress: %08x = %08x is another player's key-crystal delivery step: not taken here (TASK-170)", h, (uint32_t)v);
        } else if (sscanf(line, "G %x %d", &h, &v) == 2 && (i = find(h)) >= 0) {
            if (!P.at[i]) resolve_one(i);
            int hk;
            if (P.role != 1 && !P.synced && (hk = hestu_slot(h)) >= 0) {   // TASK-172: Hestu settles as a whole at "G!"
                g_hestu.v[hk] = v, g_hestu.have[hk] = 1, g_hestu.any = 1;
                plat_mutex_unlock(&lock);
                return;
            }
            if (P.synced && event_read_flag(h)) {   // TASK-178: written when this game's event (a tower launch) is over
                int k = 0;
                while (k < g_nevheld && g_evheld[k].i != i) k++;
                if (k < 16) g_evheld[k].i = i, g_evheld[k].v = v, g_nevheld += k == g_nevheld;
                rt_log("coop: shared progress: %08x = %d from the other player: held until this game's event is over (TASK-178)", h, v);
                plat_mutex_unlock(&lock);
                return;
            }
            int32_t now_v;
            int copied = T.ok;   // the game's value now, not the last poll's copy
            T.ok = 0;
            int got = P.at[i] && read_value(i, &now_v);
            T.ok = copied;
            // TASK-083's travel points (further_here) and TASK-081's quests, forward-only bools and rewards (ahead): further here wins
            if (P.at[i] && got && P.role != 1 && !P.synced && (further_here(i, now_v, v) || ahead(i, now_v, v))) {
                // PROP-009: the host's snapshot has not done what this player has: kept here, sent to the host once synced
                // (TASK-083: also a travel point this player has further on, e.g. a shrine activated here and only seen there)
                if (P.npending < NFLAGS) P.pending[P.npending++] = i;
                P.kept++;
                if (P.kept <= 50) rt_log("coop: shared progress: %08x done here, not at the host: kept, sent to the others (here %d, host %d)", h, now_v, v);
                P.cur[i] = now_v;
                plat_mutex_unlock(&lock);
                return;
            }
            if (kSharedFlags[i].quest && !P.synced && !P.at[i]) P.quest_unread++;   // TASK-122: no place for it in this game yet
            if (P.at[i] && (!got || now_v != v)) {
                if (got && v && !now_v) coop_rewards_minigame_won(h);   // TASK-136: another player's minigame prize (rupees)
                write_value(i, v);
                if (kSharedFlags[i].quest && (uint32_t)v == QUEST_COMPLETE && got)   // TASK-121: completed by another player
                    coop_rewards_other(kSharedFlags[i].quest);
                P.applied++;
                int r = kSharedFlags[i].reward;
                int became = kSharedFlags[i].type == 'B' ? v && !P.cur[i] : (uint32_t)v == CLEAR_VALUE && (uint32_t)P.cur[i] != CLEAR_VALUE;
                // TASK-033: also what the join snapshot brings (the host's progress since its last write-back: paid nowhere yet)
                if (r && became && (P.synced || snapshot_pay()) && P.nacts < ACTS_MAX)
                    P.acts[P.nacts].kind = (uint8_t)(r == 3 ? 7 : r), P.acts[P.nacts].quest = h, P.acts[P.nacts].step = !P.synced, P.nacts++;
                if (heart_event(h) && v && !P.cur[i] && (P.synced || snapshot_pay()) && P.nacts < ACTS_MAX)   // TASK-081
                    P.acts[P.nacts].kind = 8, P.acts[P.nacts].quest = h, P.acts[P.nacts].step = !P.synced, P.nacts++;
                // the game's own step change (J-018). TASK-122: also for a step the join catch-up brings (before "G!": a host's
                // snapshot or the server's cache); the flag alone reached the Adventure Log only after a reload, so a catching-up
                // player saw finished side and main quests missing. key 1 = from the catch-up: taken quietly, all together.
                // From the write on (not only from take_step): until the game's own record has the step too, its quest manager
                // writes the step it knows back into the flag (q2: a new game put 8 of the catch-up's quests back to Ready
                // before the step batch ran), which is not this player's progress either (poll_values, P.stepping).
                if (kSharedFlags[i].quest) P.stepping[i] = 1, P.step_to[i] = v;
                if (kSharedFlags[i].quest && P.nacts < ACTS_MAX)
                    P.acts[P.nacts].kind = 3, P.acts[P.nacts].quest = kSharedFlags[i].quest, P.acts[P.nacts].step = (uint32_t)v,
                    P.acts[P.nacts].key = !P.synced, P.nacts++;
                if (P.synced && P.applied <= 400) rt_log("coop: shared progress: %08x set to %d from the other player", h, v);
                if (h == HAVE_MASTER_SWORD && v) g_ms_check = 1;   // TASK-168: the Master Sword for this player too
            }
            P.cur[i] = v;
        }
    }
    plat_mutex_unlock(&lock);
}

// ---- rewards, on the game's thread
#define G(a) (0x7000000000ULL + (a))
static uint64_t call_with_stack(Cpu *c, uint64_t fn, const uint64_t r[8], const uint64_t *stk, int n) {
    uint64_t sp = c->sp, room = ((uint64_t)n * 8 + 15) & ~15ull;
    c->sp -= room;
    for (int i = 0; i < n; i++) ST64(c->sp + 8 * (uint64_t)i, stk[i]);
    uint64_t r0 = rt_call(c, fn, 8, r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7]);
    c->sp = sp;
    return r0;
}

static void give_n(Cpu *c, const char *item, int n);
static void give(Cpu *c, const char *item) { give_n(c, item, 1); }
static void give_lights(Cpu *c, int n) {   // TASK-174: co-op's own Lights: the shrine watcher takes the rise as no altar's
    give_n(c, LIGHT, n);
    g_sh.quiet_until = plat_now_ms() + 3000;
}
static void give_n(Cpu *c, const char *item, int n) {
    // TASK-159: a bundle (Item_Ore_L_Bundle_B = 5 Item_Ore_L) is given as its contents. The pouch add gives a bundle by
    // calling itself once more (main+0x2099608, a second ~54 KiB guest frame), which overflows this thread's guest stack
    // (coop_tick's; the event threads have the room): quest 62c43857's reward crashed the other player's game at main+0x20986b0.
    // The contents are what the game's own add would give (BundleActor x BundleActorNum x the count); tools/coop/bundles.py.
    const char *bundle = item;
    if (coop_bundle_contents(&item, &n))
        rt_log("coop: shared progress: %s is a bundle: given as %s x%d (TASK-159)", bundle, item, n);
    int hidden = hidden_index(item);
    static uint64_t name_ref;
    static uint32_t cat;
    static struct { uint8_t raw[0x230]; } fake;   // the notice reads only the name (+0x18) and +0x228 (null)
    name_ref = (uint64_t)(uintptr_t)item, cat = 0;
    rt_call(c, G(0x2195a40), 2, (uint64_t)(uintptr_t)&cat, (uint64_t)(uintptr_t)&name_ref);   // its pouch category
    const uint64_t r[8] = {LD64(LD64(G(0x39601e8))), (uint64_t)(uintptr_t)&name_ref, LD64(G(0x395db70)), cat, (uint64_t)(n > 0 ? n : 1), 1, 0, 0};
    const uint64_t stk[8] = {0, 0xffffffffull, 0xffffffffull, 0xffffffffull, 0xffffffffull, 0xffffffffull, 0, 0};
    call_with_stack(c, G(0x20986b0), r, stk, 8);
    // no pick-up notice for an item with no slot: the game's own events add those silently (Dm_OP_0006's Album)
    uint64_t screen = hidden >= 0 ? 0 : rt_call(c, G(0x1bdabe0), 2, LD64(LD64(G(0x3960158))), (uint64_t)0x3f4f927f);   // UIPickUpScreen
    if (screen) {
        memset(&fake, 0, sizeof fake);
        ST64((uint64_t)(uintptr_t)&fake + 0x18, (uint64_t)(uintptr_t)item);
        rt_call(c, G(0x21681a4), 2, screen, (uint64_t)(uintptr_t)&fake);
    }
    rt_log("coop: shared progress: %s given (category %u): %s", item, cat,
           !strcmp(item, "Obj_DungeonClearSeal") ? "the other player's shrine" : !strcmp(item, "Obj_KorokNuts")
                                                       ? "the other player's Korok" : !strcmp(item, "CaveMasterMedal")
                                                       ? "the other player's Bubbul gem" : "the other player has it");
}

// A quest step from another player: the challenge manager ([main+0x3a59c40]) keeps its own record of each quest's
// step, which the Adventure Log and the quest state read; the Step_ flag alone shows only after a reload (Saito's J-018).
// 0x1a43d9c(manager, quest, step, ignore the progress banner, 1, force): what the event action
// EventExecuteProgressChallengeStep's node calls, with force 1 so NotReady -> a step and changes after Complete work.
// TASK-122: quiet (the join catch-up's steps): the 4th argument set, so no progress banner for each of them.
static void take_step(Cpu *c, uint32_t quest, uint32_t step, int quiet) {
    uint64_t mgr = LD64(G(0x3a59c40));
    if (!mgr) return;
    int fi = -1;   // TASK-122: the steps it passes through on the way are not this player's progress (poll_values)
    plat_mutex_lock(&lock);
    for (int i = 0; i < NFLAGS && fi < 0; i++)
        if (kSharedFlags[i].quest == quest) fi = i, P.stepping[i] = 1, P.step_to[i] = (int32_t)step;
    plat_mutex_unlock(&lock);
    rt_call(c, G(0x1a43d9c), 6, mgr, (uint64_t)quest, (uint64_t)step, (uint64_t)(quiet != 0), (uint64_t)1, (uint64_t)1);
    if (fi >= 0) {   // 2: the step change ran (only now may the flag at its step end the wait)
        plat_mutex_lock(&lock);
        if (P.stepping[fi] && P.step_to[fi] == (int32_t)step) P.stepping[fi] = 2;
        plat_mutex_unlock(&lock);
    }
    if (!quiet) rt_log("coop: shared progress: quest %08x took step %08x (the other player's)", quest, step);
}

// The game's Bool64bitKey get/set (keyed by placement hash: a chest's "opened"): main+0x2ab6c98(mgr, &value, key) returns
// 1 if the key is in the table (keys set so far: an unopened chest is not), with its value.
static int chest_opened(Cpu *c, uint64_t key) {   // 1 opened here, 0 not, -1 not in this game's table
    static uint8_t v;
    uint64_t mgr = LD64(LD64(G(0x395dff0)));   // the GameData manager
    if (!mgr || !key) return -1;
    v = 0;
    return (rt_call(c, G(0x2ab6c98), 3, mgr, (uint64_t)(uintptr_t)&v, key) & 1) ? v : -1;
}
static uint64_t g_will_recv[128];   // chests whose Will came from another player (the game's thread; TASK-090: every session)
static int g_nwill_recv;
static void will_recv_load(void) {   // at start: the profile's list (TASK-090; it was emptied at each start before)
    char path[1024], line[96], how[16];
    snprintf(path, sizeof path, "%s/coop-will-chests.txt", rt_config()->profile);
    FILE *f = fopen(path, "r");
    if (!f) return;
    unsigned long long key;
    while (fgets(line, sizeof line, f) && g_nwill_recv < (int)(sizeof g_will_recv / sizeof g_will_recv[0]))
        if (sscanf(line, "%llx %15s", &key, how) == 2 && key && !strcmp(how, "received")) g_will_recv[g_nwill_recv++] = key;
    fclose(f);
    if (g_nwill_recv) rt_log("coop: shared progress: %d Sage's Will chests whose Will came from another player (earlier sessions)",
                             g_nwill_recv);
}
static int will_received(uint64_t key) {
    for (int i = 0; i < g_nwill_recv; i++)
        if (g_will_recv[i] == key) return 1;
    return 0;
}
// ---- fix/coop-will-ledger (Saito 2026-12-05: his Sage's Will total one short, none spent). A Will from another player went into
// <profile>/coop-will-chests.txt as "received" the moment it was given, but the Will itself lives only in the save: when the game
// loaded a save before saving again (a Game Over / Retry, a Blood Moon reload, quitting before the next save) the Will was gone
// and the list still said "received", so no later join paid it again (Saito's chest 8cfa12597ab18f52: listed, 0 Wills in his saves
// before he opened his own first chest). Now a received Will is PENDING until the game saves (fs_save_commit_count moves: the save
// has it) and only then written to the list; a save load first (fs_save_load_count moves) drops it from this session's list and
// gives it again once the load has settled (the action queue holds it while the game is busy).
#define WILL_PEND_MAX 24
static struct { uint64_t key; int n; uint32_t commits, loads; } g_will_pend[WILL_PEND_MAX];   // the game's thread
static int g_nwill_pend;
static void will_pend_add(uint64_t key, int n) {
    if (g_nwill_pend == WILL_PEND_MAX) {   // full (never in practice: 20 chests): written now, as before
        will_chest_note(key, "received");
        return;
    }
    g_will_pend[g_nwill_pend].key = key, g_will_pend[g_nwill_pend].n = n;
    g_will_pend[g_nwill_pend].commits = fs_save_commit_count(), g_will_pend[g_nwill_pend].loads = fs_save_load_count();
    g_nwill_pend++;
}
static void will_pend_poll(void) {   // the game's thread, every poll
    if (!g_nwill_pend) return;
    uint32_t commits = fs_save_commit_count(), loads = fs_save_load_count();
    for (int k = 0; k < g_nwill_pend; k++) {
        uint64_t key = g_will_pend[k].key;
        if (commits != g_will_pend[k].commits) {   // the game saved since the Will was given: the save has it
            will_chest_note(key, "received");
            rt_log("coop: shared progress: the Sage's Will from chest %016llx is in a save now: listed as received", (unsigned long long)key);
        } else if (loads != g_will_pend[k].loads) {   // a save loaded first: the Will went with the reload
            for (int i = 0; i < g_nwill_recv; i++)
                if (g_will_recv[i] == key) { g_will_recv[i--] = g_will_recv[--g_nwill_recv]; }
            plat_mutex_lock(&lock);
            if (P.nacts < ACTS_MAX) {
                P.acts[P.nacts].kind = 6, P.acts[P.nacts].quest = (uint32_t)g_will_pend[k].n, P.acts[P.nacts].step = 0, P.acts[P.nacts].key = key;
                snprintf(P.acts[P.nacts].item, sizeof P.acts[0].item, "%s", SAGE_WILL);
                P.nacts++;
                P.will_expect += g_will_pend[k].n;
            }
            plat_mutex_unlock(&lock);
            rt_log("coop: shared progress: a save loaded before the game saved the Sage's Will from chest %016llx: given again after the load",
                   (unsigned long long)key);
        } else continue;
        g_will_pend[k--] = g_will_pend[--g_nwill_pend];
    }
}
static int key_take_back(const char *item, int n) {   // this game's count of that key item n lower; 1 if done
    char name[64];
    int32_t cnt = 0;
    for (int i = 0; i < 64 && game_str_array_get(KEY_NAMES, i, name); i++)
        if (!strcmp(name, item)) return game_int_array_get(KEY_COUNTS, i, &cnt) && game_int_array_set(KEY_COUNTS, i, cnt - n > 0 ? cnt - n : 0);
    return 0;
}
static int wills_take_back(int n) { return key_take_back(SAGE_WILL, n); }   // this game's Will count n lower; 1 if done
// TASK-178: the Depths mask refreshed as the game's own node does (main+0xb54bc0, SeqOneShotRequestUpdateMinusFieldMapMaskAll):
// mask = [[[[main+0x395dc78]]+0x128]+0xa58]; 0xb54c14(mask) clears the one-region request, 0xb54c30(mask) re-reads every
// Lightroot's state (0x1452d8, through the flag getter: the word co-op wrote) and redraws all.
static void depths_mask_refresh(Cpu *c) {
    g_mask_refresh = 0;
    uint64_t gfx = LD64(LD64(G(0x395dc78))), sub = gfx ? LD64(gfx + 0x128) : 0, mask = sub ? LD64(sub + 0xa58) : 0;
    if (!mask) { rt_log("coop: shared progress: a Lightroot from another player, no Depths mask to refresh now"); return; }
    rt_call(c, G(0xb54c14), 1, mask);
    rt_call(c, G(0xb54c30), 1, mask);
    rt_log("coop: shared progress: a Lightroot from another player: the Depths map and light refreshed (TASK-178)");
}
static void chest_mark_opened(Cpu *c, uint64_t key) {   // TASK-095: the game's own set (as 0x1953330: mgr, w1 value, x2 key);
    uint64_t mgr = LD64(LD64(G(0x395dff0)));                // it only queues the write, a get reads it a frame or so later
    if (mgr && key) rt_call(c, G(0x2ab6dcc), 3, mgr, (uint64_t)1, key);
}
static void will_mask_poll(Cpu *c) {   // the game's thread, once a second: which of the 20 are opened or received here
    static uint32_t logged_opened, logged_missing;
    static int first = 1;
    uint32_t m = 0, opened = 0, missing = 0;
    for (int i = 0; i < 20; i++) {
        int o = chest_opened(c, kWillChests[i]);
        if (o < 0) missing |= 1u << i;
        if (o == 1) opened |= 1u << i;
        if (o == 1 || will_received(kWillChests[i])) m |= 1u << i;
    }
    if (missing && missing != logged_missing)
        rt_log("coop: shared progress: Sage's Will chests not in this game's Bool64bitKey table: mask %05x", missing), logged_missing = missing;
    if (first || opened != logged_opened)
        rt_log("coop: shared progress: Sage's Will chests opened here: %d (mask %05x), opened or received: mask %05x",
               __builtin_popcount(opened), opened, m);
    first = 0, logged_opened = opened;
    plat_mutex_lock(&lock);
    P.will_mask = m, P.will_mask_known = 1;
    plat_mutex_unlock(&lock);
}
// TASK-081: one heart container here. Link's max life is the word 0x10 after his life word ([actor+0x600]+0x248, +0x298;
// found by probe on Saito's save: life 26, max 96 quarter hearts at +0x10); the PlayerStatus.Life/MaxLife flags only mirror
// them, so both are written. The game's own heart container fills the hearts too.
static int heart_give(void) {
    uint64_t a = game_player_life_addr();
    int32_t m = 0, fm = 0;
    if (!a || !plat_mem_read(a + 0x10, &m, 4) || !game_int_get(game_flag_hash("PlayerStatus.MaxLife"), &fm) || m != fm || m <= 0 || m >= 30 * 4)
        return 0;   // not the word we know (or already 30 hearts)
    m += 4;
    *(volatile int32_t *)(uintptr_t)(a + 0x10) = m;
    game_int_set(game_flag_hash("PlayerStatus.MaxLife"), m);
    game_player_life_set(m);
    game_int_set(game_flag_hash("PlayerStatus.Life"), m);
    return m;
}
// Hotfix 2026-12-01 (Saito, 3-player play): another player's progress is held while this game is busy and applied right
// after. A teleport stuck for good on its loading screen just as another player's quest step (Step_HorseInnChallenge001 ->
// Repair) was taken here with the map open: the step change (0x1a43d9c, the event action's call) can start the quest's own
// events, and nothing was ever held for menus, loads or cutscenes. Busy = the game's own state, the screens quicksave.c
// checks too: the pause/map menu (AppMenuBG_00), a loading or event fade, a dialogue box, the HUD hidden (a cutscene or an
// event), or Sequence_ControlInEvent not Idle (a teleport is ChangeBancOnEvent). Held: quest steps, gives, rewards.
static const char *progress_busy(void) {
    static uint64_t seq_at;
    static uint32_t idle;
    if (!idle) idle = game_flag_hash("Idle");
    if (!seq_at) seq_at = game_flag_value_at(0x8c1bbe2fu, 'E');   // Sequence_ControlInEvent (coop.c SEQ_CONTROL_IN_EVENT)
    uint32_t sv = 0;
    if (seq_at && plat_mem_read(seq_at, &sv, 4) && sv && sv != idle) return "an event or a map change (Sequence_ControlInEvent)";
    if (menu_ui_open("AppMenuBG_00")) return "the map or the pause menu";
    if (menu_ui_open("LoadingFade_00") || menu_ui_open("EventFade_00")) return "a loading or event fade";
    if (menu_ui_open("MessageDialog_00")) return "a dialogue box";
    if (!menu_ui_open("PlayerStatus_00")) return "the HUD hidden (a cutscene or an event)";
    return NULL;
}

// ---- TASK-129: IsGet for every ability and story item in the pouch. The ability wheel (set-up main+0x2180f10, slots
// filled at 0x2181204..0x21812d8) shows an ability only when IsGet.<name> is set (0x3d01a0: the IsGet struct's member
// for murmur3(<name>)); it never reads the Pouch.SpecialPower list (coop/re/isget-wheel/report.md, confirmed in game:
// coop-tests 248). The pouch add a give uses (0x20986b0) queues IsGet and IsGetAnyway itself (0x209ad3c..0x209ae1c), so
// a give made today sets them; a save hit before (Dani's U-027 save: Ultrahand in the pouch, IsGet 0, IsGetAnyway 1,
// so no Ultrahand on the wheel) is repaired here: after every load and every event/menu (and a moment after every give) each
// ability and one-of-a-kind story item that has a slot but IsGet / IsGetAnyway 0 gets them set by the game's own setter
// (0x923d20, the queued GameData bool write the pouch add and the world pickup 0x1b22ea0 use), on the game's thread.
// Key items with no slot (kHiddenItems) are owned BY their IsGet, so they are left alone.
#define ISGET_STRUCT 0xade0ef78u        // murmur3("IsGet"): the struct; its members are murmur3(<actor name>)
#define ISGET_ANYWAY_STRUCT 0x34bf6c2du // murmur3("IsGetAnyway")
static int isget_member_set(Cpu *c, uint32_t struct_hash, const char *name) {
    static struct { uint64_t p; uint32_t index; uint8_t is_array, pad[3]; } handle;   // the game's 16-byte struct handle
    memset(&handle, 0, sizeof handle);
    uint64_t mgr = LD64(LD64(G(0x395dff0)));   // the GameData manager (= [main+0x3ad66b0])
    if (!mgr || !(rt_call(c, G(0x3cffe8), 3, mgr, (uint64_t)(uintptr_t)&handle, (uint64_t)struct_hash) & 1)) return 0;
    rt_call(c, G(0x923d20), 4, mgr, (uint64_t)1, (uint64_t)(uintptr_t)&handle, (uint64_t)game_flag_hash(name));
    return 1;
}
// 1 done, -1 the lists or flags not readable yet (again later)
static int isget_repair(Cpu *c) {
    char cur[2][64][64];
    int n[2], fixed = 0;
    if (!read_items(cur, n)) return -1;
    for (int k = 0; k < 2; k++)
        for (int i = 0; i < n[k]; i++) {
            const char *name = cur[k][i];
            if (k && hidden_index(name) >= 0) continue;
            char f[96];
            snprintf(f, sizeof f, "IsGet.%s", name);
            int got = game_flag_get(game_flag_hash(f));
            snprintf(f, sizeof f, "IsGetAnyway.%s", name);
            int any = game_flag_get(game_flag_hash(f));
            if (got < 0 && any < 0) continue;   // no such flags (not a pouch item with a record)
            if (got == 0 && isget_member_set(c, ISGET_STRUCT, name)) fixed++;
            if (any == 0) isget_member_set(c, ISGET_ANYWAY_STRUCT, name);
            if (got == 0 || any == 0)
                rt_log("coop: shared progress: %s is in the pouch (%s) but IsGet %d / IsGetAnyway %d: set, so it shows like a picked-up one",
                       name, k ? "story item" : "ability", got, any);
        }
    if (fixed) rt_log("coop: shared progress: IsGet repaired for %d item(s)", fixed);
    return 1;
}
static uint64_t g_isget_check_at;   // when the next IsGet check is due (0: none)

// ---- TASK-168 (Saito 2026-12-04: "everyone should get it"): the Master Sword for every player. HaveMasterSword is shared
// story progress (the Light Dragon's logic Enemy_Dragon_Light_MasterSword_4a15 deletes the sword you grab,
// Weapon_Sword_070_ForGrabEvent, once it is set), but the sword itself is each player's pouch: when one player pulled it,
// the others' dragons lost theirs and nobody gave them one. A game whose HaveMasterSword is set but which never owned the
// sword (IsGet.Weapon_Sword_070 0) gets it with the pouch add the rewards use. Checked only when the flag came from another
// player and after a load or join settled, never on this game's own grab: Grab_MasterSword sets HaveMasterSword before
// the later Dm_SK events hand the sword over, and it autosaves before that, so no save holds the half-done grab.
static void master_sword_check(Cpu *c) {
    g_ms_check = 0;
    int have = game_flag_get(HAVE_MASTER_SWORD), got = game_flag_get(game_flag_hash("IsGet." MASTER_SWORD));
    if (have != 1 || got != 0) return;
    rt_log("coop: shared progress: HaveMasterSword is set but this player never had the Master Sword: given (TASK-168)");
    give(c, MASTER_SWORD);
}

// ---- TASK-173 (Saito 2026-12-05: "check how many i SHOULD have from what has been done, how many i spent, and give me whatever
// i am missing"). A Light, seed or Will the co-op gave is in the pouch only; the flag that paid it is shared and written back
// after a reload, so a death or load before the next save lost the reward for good (the flag no longer changes, nothing pays it
// again). Now, after every join and every load (once it settled, nothing open, nothing queued to give), each is counted:
//   should have = earned in this world + this player's own offset - spent;   missing = should have - in the pouch
// and what is missing is given (one pick-up notice per kind). Never taken away.
// - Lights of Blessing: earned = shrines Clear (kSharedFlags reward 1); spent = 4 per heart or stamina vessel this character
//   bought (DmF_SY_StatueVenus takes 4 Lights for one): its hearts over 3 less the world's boss hearts, plus its stamina vessels.
//   (Npc_Goddess_UtuwaSum counts the same, but it was a shared flag holding the group's total: own_counter() above.)
// - Korok seeds: earned = Koroks found (reward 2, one seed each, as the live gift); spent = Hestu's price for every pouch slot
//   above the start (Pouch.<Weapon|Bow|Shield>.ValidNum[0] over 8 / 5 / 4, prices GameParameter/PouchExpandGlobalSetting:
//   the flow's EventTriggerSetNeedKorokNutsNumToGameDataInt reads them by the pouch's size).
// - Sage's Wills: earned = the Will chests opened or received here (will_mask); spent = 4 for each sage's Obj_SageSoulPlus_* (the
//   statue's UpdateSageSoulSeq takes 4 Wills for one).
// The offset (<profile>/coop-counts.txt, per server world): a character from a solo game brings Lights, seeds and Wills this
// world never paid (Saito's Korok seeds: 66 Koroks here, 100 seeds). At the first count of a world it is what the player has
// beyond this world's count (never below 0), so only what is lost from then on is given back; a constant error in a spent
// count cancels the same way. Off with TOTK_COOP_COUNTS=0.
// TASK-176 (Saito 2026-12-07, a 3-player report: "one of us has more/less Korok Seeds, Blessings, Bubbul gems"):
// - seeds spent as the game charges them: Hestu's price step is QueryGetPouchExpandNum = slots - (start + extra), the weapon
//   extra being PlayerStatus member 0xbea644e9 (0..2; read with the game's own struct calls, as its query 0x26603d0 does); the
//   old count left the extra out and over-priced every weapon slot (Saito: 25 counted, 12 paid);
// - Bubbul gems counted too: earned = IsGetCaveMasterMedal flags done (reward 3), spent = this player's own
//   ExchangedCaveMasterMedalNum (Koltin adds each trade's cost), only ever topped up (Saito: QoL drop extras stay);
// - "v3": the offsets counted once more with the right prices. A launcher-made co-op profile that counted in this world only
//   started here: offsets 0 (old shortfalls, e.g. Korok pairs paid 1 before 1.1.2, are given), and what it holds above
//   should-have (duplicate Lights, overpaid seeds) is taken away once, unless coop_counts_take_extras = 0 (TOTK_COOP_COUNTS_
//   TAKE_EXTRAS; Saito's group keeps its extras). Any other profile keeps max(0, held + spent - earned) as before.
#define COUNT_SETTLE_MS 3000
enum { CNT_LIGHT, CNT_SEED, CNT_WILL, CNT_GEM, CNT_N };
static const char *const kCountItem[CNT_N] = {LIGHT, "Obj_KorokNuts", SAGE_WILL, "CaveMasterMedal"};
static const char *const kCountName[CNT_N] = {"lights", "seeds", "wills", "gems"};
#define GEMS_TRADED 0xc553b03eu   // ExchangedCaveMasterMedalNum: this player's gems handed to Koltin (own_counter)
static uint64_t g_count_at;   // when the next count is due (0: none)
uint32_t coop_rewards_world_id(void);   // coop_rewards.c: the server world's id (0: host mode)
static int key_present(const char *item) {   // in the key items at all (an uncounted one has StockNum -1)
    char name[64];
    for (int i = 0; i < 64 && game_str_array_get(KEY_NAMES, i, name); i++)
        if (!strcmp(name, item)) return 1;
    return 0;
}
// TASK-176: the weapon pouch's extra slots, as Hestu's price query reads them (0x26604d4..0x2660518: the PlayerStatus struct's
// handle from 0x3cffe8, then member 0xbea644e9 through 0x19f9d4, kept within 0..2). -1: not readable now.
static int weapon_extra(Cpu *c) {
    uint64_t mgr = LD64(LD64(G(0x395dff0)));
    if (!mgr) return -1;
    struct { uint64_t a; uint32_t b; uint8_t d; uint8_t pad[3]; } handle = {0, 0, 0, {0}};
    int32_t v = 0;
    if (!(rt_call(c, G(0x3cffe8), 3, mgr, (uint64_t)(uintptr_t)&handle, (uint64_t)0x060890b0u) & 1)) return 0;   // the game: 0 then
    if (!(rt_call(c, G(0x19f9d4), 4, mgr, (uint64_t)(uintptr_t)&v, (uint64_t)(uintptr_t)&handle, (uint64_t)0xbea644e9u) & 1)) return 0;
    return v < 0 ? 0 : v > 2 ? 2 : v;
}
static int seeds_spent(int wextra) {   // -1: not readable now
    static const int w[] = {1, 2, 3, 5, 8, 12, 17, 25, 35, 45}, b[] = {1, 2, 3, 5, 8, 12, 17, 25, 35},
                     s[] = {1, 2, 3, 4, 5, 10, 10, 10, 10, 10, 15, 15, 15, 15, 15, 20};
    static const struct { const char *flag; int start; const int *price; int n; } t[3] = {
        {"Pouch.Weapon.ValidNum", 8, w, 10}, {"Pouch.Bow.ValidNum", 5, b, 9}, {"Pouch.Shield.ValidNum", 4, s, 16}};
    if (wextra < 0) return -1;
    int sum = 0;
    for (int k = 0; k < 3; k++) {
        int32_t v = 0;
        if (!game_int_array_get(game_flag_hash(t[k].flag), 0, &v)) return -1;
        int up = v - t[k].start - (k == 0 ? wextra : 0);   // TASK-176: the game's ExpandNum
        if (up > t[k].n) up = t[k].n;
        for (int j = 0; j < up; j++) sum += t[k].price[j];
    }
    return sum;
}
// 3: a TASK-176 line for this world ("v3", gems too); 2: TASK-174's "v2"; 1: TASK-173's; 0: none. Below 3 the offsets are
// counted again (TASK-176). *other: the profile has counted in another world too (its items are not all from this one).
static int counts_offsets(uint32_t world, int off[CNT_N], int *other) {
    char path[1024], line[160];
    snprintf(path, sizeof path, "%s/coop-counts.txt", rt_config()->profile);
    FILE *f = fopen(path, "r");
    int got = 0, o[CNT_N] = {0};
    unsigned w;
    *other = 0;
    while (f && fgets(line, sizeof line, f)) {
        if (sscanf(line, "world %x", &w) == 1 && w != world) *other = 1;
        if (sscanf(line, "world %x v3 lights %d seeds %d wills %d gems %d", &w, &o[0], &o[1], &o[2], &o[3]) == 5 && w == world) got = 3, memcpy(off, o, sizeof o);
        else if (got < 3 && sscanf(line, "world %x v2 lights %d seeds %d wills %d", &w, &o[0], &o[1], &o[2]) == 4 && w == world) got = 2, memcpy(off, o, sizeof o);
        else if (got < 2 && sscanf(line, "world %x lights %d seeds %d wills %d", &w, &o[0], &o[1], &o[2]) == 4 && w == world) got = 1, memcpy(off, o, sizeof o);
    }
    if (f) fclose(f);
    return got;
}
// 1 done, 0 not now (try again soon)
static int counts_check(Cpu *c) {
    int earned[CNT_N] = {0}, spent[CNT_N] = {0}, held[CNT_N], off[CNT_N] = {0};
    plat_mutex_lock(&lock);
    int ready = P.have && !P.nacts && P.will_mask_known && !g_nheld && !P.will_own;   // TASK-174: P.have (a host is synced at once, before its first poll)
    if (ready) {
        for (int i = 0; i < NFLAGS; i++)
            if (kSharedFlags[i].reward == 1 && is_done(i, P.cur[i])) earned[CNT_LIGHT]++;
            else if (kSharedFlags[i].reward == 2 && is_done(i, P.cur[i])) earned[CNT_SEED] += kSharedFlags[i].type == 'E' ? 2 : 1;   // TASK-174
            else if (kSharedFlags[i].reward == 3 && is_done(i, P.cur[i])) earned[CNT_GEM]++;   // TASK-176
        earned[CNT_WILL] = __builtin_popcount(P.will_mask);
    }
    plat_mutex_unlock(&lock);
    if (!ready || g_nwill_pend) return 0;
    // Lights: 4 per vessel bought = this character's hearts over the start's 3 (less the boss hearts the world's temples gave,
    // kHeartEvents) plus its stamina vessels (200 each over the start's 1000); the Horned Statue's swaps keep the sum.
    int32_t life = 0;
    float stam = 0;
    if (!game_int_get(game_flag_hash("PlayerStatus.MaxLife"), &life) || !game_float_get(game_flag_hash("PlayerStatus.MaxStamina"), &stam) ||
        stam < 1000.0f || stam > 3000.0f || (spent[CNT_SEED] = seeds_spent(weapon_extra(c))) < 0) {
        static int said;
        if (!said++) rt_log("coop: counts (TASK-173): hearts/stamina not readable (life %d, stamina %.0f): counted later", life, stam);
        return 0;
    }
    int boss = 0;
    for (size_t k = 0; k < sizeof kHeartEvents / sizeof kHeartEvents[0]; k++) boss += game_flag_get(kHeartEvents[k]) == 1;
    int vessels = (life / 4 - 3 - boss) + (int)((stam - 1000.0f + 1.0f) / 200.0f);
    spent[CNT_LIGHT] = vessels > 0 ? 4 * vessels : 0;
    {   // the statue's own counter back to this player's (it held the group's total while it was shared: own_counter())
        int32_t u = -1;
        if (game_int_get(0xaf0492e8u, &u) && u != spent[CNT_LIGHT]) {
            rt_log("coop: counts (TASK-173): Npc_Goddess_UtuwaSum %d (the group's, from when it was shared) -> %d, this player's own", u, spent[CNT_LIGHT]);
            game_int_set(0xaf0492e8u, spent[CNT_LIGHT]);
        }
    }
    static const char *const plus[] = {"Obj_SageSoulPlus_Rito", "Obj_SageSoulPlus_Goron", "Obj_SageSoulPlus_Zora",
                                       "Obj_SageSoulPlus_Gerudo", "Obj_SageSoulPlus_Zonau"};
    for (size_t k = 0; k < sizeof plus / sizeof plus[0]; k++) spent[CNT_WILL] += 4 * key_present(plus[k]);
    {
        int32_t g = 0;
        spent[CNT_GEM] = game_int_get(GEMS_TRADED, &g) && g > 0 ? g : 0;   // TASK-176: Koltin's own counter (own_counter)
    }
    for (int k = 0; k < CNT_N; k++) held[k] = key_count(kCountItem[k]);
    uint32_t world = coop_rewards_world_id();
    int other = 0, had = counts_offsets(world, off, &other);
    if (had < 3) {   // TASK-176: counted again with the game's own prices
        int here_only = snapshot_pay() && !other;   // a launcher-made co-op profile that only played this world: started here
        const char *te = cfg_get("TOTK_COOP_COUNTS_TAKE_EXTRAS");
        int take = here_only && !(te && *te && atoi(te) <= 0);
        for (int k = 0; k < CNT_N; k++) {
            int extra = held[k] + spent[k] - earned[k];
            // started here: offset 0 (old shortfalls given now); its extras either go once (below) or, kept, stay its own offset
            // so they are never counted as missing later. Elsewhere: what it brought, as before.
            off[k] = extra > 0 && (!here_only || !take || k == CNT_WILL || k == CNT_GEM) ? extra : 0;
            // the extras of a character started here, taken away once: Lights and seeds only (Wills come one per chest,
            // gems are only topped up: drop mods may raise them)
            if (take && extra > 0 && (k == CNT_LIGHT || k == CNT_SEED)) {
                int ok = key_take_back(kCountItem[k], extra);
                rt_log("coop: counts (TASK-176): %s: %d in the pouch over what this world gave less what was spent (%d): %s",
                       kCountName[k], extra, earned[k] - spent[k], ok ? "taken away once" : "could not be taken away");
                if (ok) held[k] -= extra;
            } else if (here_only && extra > 0)
                rt_log("coop: counts (TASK-176): %s: %d over what this world gave less what was spent: kept (%s)", kCountName[k], extra,
                       k == CNT_GEM || k == CNT_WILL ? "only topped up" : "coop_counts_take_extras = 0");
        }
        char path[1024];
        snprintf(path, sizeof path, "%s/coop-counts.txt", rt_config()->profile);
        FILE *f = fopen(path, "a");
        if (f) fprintf(f, "world %08x v3 lights %d seeds %d wills %d gems %d\n", world, off[0], off[1], off[2], off[3]), fclose(f);
        rt_log("coop: counts (TASK-176): counted again in world %08x (%s, weapon pouch extra %d): offsets lights %d, seeds %d, wills %d, gems %d",
               world, here_only ? "a co-op profile started in this world" : "a profile with items from elsewhere", weapon_extra(c),
               off[0], off[1], off[2], off[3]);
    }
    for (int k = 0; k < CNT_N; k++) {
        int missing = earned[k] + off[k] - spent[k] - held[k];
        rt_log("coop: counts (TASK-173): %s earned %d + own %d - spent %d = %d, in the pouch %d%s", kCountName[k], earned[k], off[k],
               spent[k], earned[k] + off[k] - spent[k], held[k], missing > 0 ? ": the missing ones given" : "");
        if (missing <= 0) continue;
        if (k == CNT_WILL) {   // not this player's own Wills: wills_poll must not send them on
            plat_mutex_lock(&lock);
            P.will_expect += missing;
            plat_mutex_unlock(&lock);
        }
        if (k == CNT_LIGHT) give_lights(c, missing);
        else give_n(c, kCountItem[k], missing);
    }
    return 1;
}

void coop_progress_tick(Cpu *c) {
    if (!P.on || !game_player_actor()) return;
    const char *busy = progress_busy();
    {
        static const char *said;
        if (busy != said && P.synced && (P.nacts || said))
            rt_log("coop: shared progress: %s%s", busy ? "held while this game shows " : "this game is free again: held progress goes on",
                   busy ? busy : ""), said = busy;
    }
    coop_rewards_tick(c, P.synced && !busy);   // TASK-121: every frame (it watches the game's events), pays one at a time; held while busy
    {   // TASK-182: every 2 s once synced, settled, nothing open and no event running here
        static uint64_t next_repair;
        uint64_t t = plat_now_ms();
        if (P.synced && !busy && !P.link_back_at && t >= next_repair && !coop_rewards_event_running()) {
            next_repair = t + 2000;
            plat_mutex_lock(&lock);
            story_repair();
            plat_mutex_unlock(&lock);
        }
    }
    if (g_nevheld && !busy && !coop_rewards_event_running()) {   // TASK-178: the held tower flags, once no event runs here
        plat_mutex_lock(&lock);
        for (int k = 0; k < g_nevheld; k++) {
            int i = g_evheld[k].i;
            int32_t now_v = 0, v = g_evheld[k].v;
            if (P.at[i] && (!read_value(i, &now_v) || now_v != v)) write_value(i, v);
            P.cur[i] = v;
            rt_log("coop: shared progress: %08x = %d written now that this game's event is over (TASK-178)", kSharedFlags[i].hash, v);
        }
        g_nevheld = 0;
        plat_mutex_unlock(&lock);
    }
    { static int test = -1;   // test switch TOTK_COOP_TEST_MASK=1 (env only): one refresh once the save is in, as a lit Lightroot would ask
      if (test < 0) { const char *e = getenv("TOTK_COOP_TEST_MASK"); test = e && *e == '1'; }
      if (test == 1 && P.synced && !busy) test = 0, g_mask_refresh = 1, rt_log("coop: test: Depths mask refresh asked (TOTK_COOP_TEST_MASK)"); }
    if (g_mask_refresh && !busy) depths_mask_refresh(c);   // TASK-178: a Lightroot another player lit
    static uint64_t next;
    uint64_t now = plat_now_ms();
    if (now < next) return;
    will_pend_poll();   // fix/coop-will-ledger: before anything is given this poll
    {   // TASK-095: the Will chests, once a second
        static uint64_t next_will;
        if (now >= next_will) next_will = now + 1000, will_mask_poll(c);
    }
    {   // Test switch TOTK_COOP_TEST_GIVE=<item>@<s> (TASK-067): at <s> seconds of this process this game's own pouch add
        // gives <item> once, as the story's hand-over does (the same pouch add the co-op gives use): a new ability or
        // story item of this game's own, for the live path's test (coop-tests 199)
        static int state = -1;
        static char item[64];
        static double at;
        if (state < 0) {
            const char *e = cfg_get("TOTK_COOP_TEST_GIVE");
            const char *a = e ? strchr(e, '@') : NULL;
            state = a && (size_t)(a - e) < sizeof item ? (memcpy(item, e, (size_t)(a - e)), item[a - e] = 0, at = atof(a + 1), 1) : 0;
        }
        static uint64_t t0;
        if (!t0) t0 = now;
        if (state == 1 && (double)(now - t0) / 1000.0 >= at) {
            state = 0;
            rt_log("coop: shared progress: test give %s (TOTK_COOP_TEST_GIVE)", item);
            give(c, item);
        }
    }
    {   // TASK-129: the IsGet check after every load (a new Link actor or a save read) and after every event or menu (the
        // Great Sky Island shrine flows DmF_SY_SmallDungeon3Arrive/4Return take abilities out and put them back: the pouch
        // remove 0x209b754 clears IsGet only), once things settled and nothing is open
        static uint32_t loads_seen = UINT32_MAX;
        static uint64_t link_seen;
        static int was_busy;
        static uint32_t ms_loads = UINT32_MAX;   // TASK-168: the load the Master Sword check last ran after
        static uint64_t ms_link;
        uint32_t loads = fs_save_load_count();
        uint64_t link = game_player_actor();
        int loaded = loads != loads_seen || link != link_seen;   // TASK-173: a load (not an event or menu ending)
        if (loaded) loads_seen = loads, link_seen = link, g_isget_check_at = now + RELOAD_SETTLE_MS;
        if (was_busy && !busy && !g_isget_check_at) g_isget_check_at = now + 1000;
        was_busy = busy != NULL;
        if (g_isget_check_at && now >= g_isget_check_at && !busy) {
            g_isget_check_at = isget_repair(c) < 0 ? now + 1000 : 0;
            if (!g_isget_check_at && (loads != ms_loads || link != ms_link)) ms_loads = loads, ms_link = link, g_ms_check = 1;   // TASK-168
        }
        if (g_ms_check && P.synced && !busy) master_sword_check(c);   // TASK-168
        // TASK-173: count after every load and after the join (the snapshot's rewards given first: the queue is empty then)
        static int counts_on = -1, was_synced;
        if (counts_on < 0) {
            const char *e = cfg_get("TOTK_COOP_COUNTS");
            counts_on = e && *e ? atoi(e) > 0 : snapshot_pay();
        }
        if (counts_on && ((P.synced && !was_synced) || loaded)) g_count_at = now + RELOAD_SETTLE_MS + COUNT_SETTLE_MS;
        was_synced = P.synced;
        if (g_count_at && now >= g_count_at && P.synced && !busy && !g_isget_check_at)
            g_count_at = counts_check(c) ? 0 : now + 1000;
    }
    if (g_gem_sweep_until) {   // TASK-174: a gem still to drop here for a frog another player's game took the gem of
        static uint64_t at;
        if (now > g_gem_sweep_until) g_gem_sweep_until = 0;
        else if (now >= at) {
            at = now + 500;
            if (coop_delete_nearest(c, "CaveMasterMedal", GEM_SWEEP_M))
                rt_log("coop: shared progress: another player took this frog's gem: the one dropped here removed"), g_gem_sweep_until = 0;
        }
    }
    static uint64_t sh_next;
    if (now >= sh_next) {   // TASK-174: the shrine watcher (game's thread only), 4 times a second
        sh_next = now + 250;
        uint32_t here = current_shrine();
        if (here != g_sh.shrine) {
            int i = here ? find(here) : -1, clear = 0;
            if (i >= 0) {
                plat_mutex_lock(&lock);
                clear = P.have && P.at[i] && is_done(i, P.cur[i]);
                plat_mutex_unlock(&lock);
            }
            g_sh.shrine = here, g_sh.base = key_count(LIGHT), g_sh.clear_at_entry = clear, g_sh.altar_paid = 0;
            if (here && clear) rt_log("coop: shared progress: shrine %08x entered, Clear here already: an altar Light in it is a second one", here);
        } else if (here) {
            int lights = key_count(LIGHT);
            if (now < g_sh.quiet_until || lights < g_sh.base) g_sh.base = lights;   // co-op's own gift landing, or a load
            else if (lights > g_sh.base) {
                int rise = lights - g_sh.base, k = 0;
                g_sh.base = lights;
                while (k < g_nheld && g_held[k].shrine != here) k++;
                if (k < g_nheld) {
                    rt_log("coop: shared progress: shrine %08x: this game's own altar paid its Light (+%d): no co-op Light", here, rise);
                    g_held[k] = g_held[--g_nheld], g_sh.altar_paid = 1;
                } else if (g_sh.clear_at_entry && snapshot_pay()) {   // co-op pays this profile its shared shrines
                    int ok = key_take_back(LIGHT, rise);
                    if (ok) g_sh.base -= rise;
                    rt_log("coop: shared progress: shrine %08x was Clear here already (paid before): its altar's %d Light(s) %s", here, rise,
                           ok ? "taken back" : "could not be taken back");
                } else g_sh.altar_paid = 1;
            }
        }
        for (int k = 0; k < g_nheld; k++)   // a held Light whose shrine Link left without its altar paying: the co-op Light now
            if (here && here != g_held[k].shrine) {
                rt_log("coop: shared progress: shrine %08x left without its altar's Light: the co-op Light now", g_held[k].shrine);
                g_held[k--] = g_held[--g_nheld], give_lights(c, 1), next = now + 1500;
                return;
            }
    }
    plat_mutex_lock(&lock);
    int own = P.will_own;
    P.will_own = 0;
    plat_mutex_unlock(&lock);
    if (own > 0) {   // Wills got here: which chest (the nearest placed TBox), then to the others
        const char *tk = cfg_get("TOTK_COOP_WILL_CHEST");   // test switch: name this chest (scripts can't open one)
        uint64_t key = tk && *tk ? strtoull(tk, NULL, 16) : coop_nearest_placement("TBox", WILL_CHEST_M);
        if (key && will_received(key)) {   // its Will came from another player already: one per chest per player
            int ok = wills_take_back(own);
            if (ok) {
                plat_mutex_lock(&lock);
                P.will_last -= own;   // our own lowering is no news
                plat_mutex_unlock(&lock);
            }
            rt_log("coop: shared progress: chest %016llx: its Sage's Will came from the other player already: this one %s",
                   (unsigned long long)key, ok ? "taken back" : "could not be taken back");
            return;
        }
        plat_mutex_lock(&lock);
        if (P.ncount_out + 64 < sizeof P.count_out)
            P.ncount_out += (size_t)snprintf(P.count_out + P.ncount_out, sizeof P.count_out - P.ncount_out, "S %s %d %llx\n", SAGE_WILL, own,
                                             (unsigned long long)key);
        plat_mutex_unlock(&lock);
        rt_log("coop: shared progress: %d Sage's Will(s) got here (chest %016llx%s): to the other players", own,
               (unsigned long long)key, key ? "" : ": none found near Link");
        if (key) will_chest_note(key, "own");
    }
    if (!P.nacts || !P.synced) return;   // a guest acts once the host's snapshot is in (its list may come before, TASK-038)
    if (busy) return;   // hotfix: held while this game is in a menu, a load or an event (progress_busy); nothing is dropped
    next = now + 1500;   // one at a time, so each notice or banner shows
    plat_mutex_lock(&lock);
    int kind = P.acts[0].kind;
    uint32_t quest = P.acts[0].quest, step = P.acts[0].step;
    uint64_t key = P.acts[0].key;
    static char item[64];
    memcpy(item, P.acts[0].item, sizeof item);
    memmove(P.acts, P.acts + 1, (size_t)--P.nacts * sizeof P.acts[0]);
    plat_mutex_unlock(&lock);
    if (kind == 5) {
        int have = has_item(item);
        if (have == 0) give(c, item), g_isget_check_at = now + 3000;   // (TASK-129: its IsGet checked 3 s later) only what this game hasn't got (an echo of our own is no news); an item with
        else if (have < 0 && step < 60) {   // this game's lists not readable yet (a load): again in a moment, not dropped
            plat_mutex_lock(&lock);
            if (P.nacts < ACTS_MAX) {
                P.acts[P.nacts].kind = 5, P.acts[P.nacts].step = step + 1;
                snprintf(P.acts[P.nacts].item, sizeof P.acts[0].item, "%s", item);
                P.nacts++;
            }
            plat_mutex_unlock(&lock);
        } else if (have < 0) rt_log("coop: shared progress: %s from another player: this game's lists never readable, not given", item);
        return;                         // no slot shows as owned (IsGet) a poll later: the game applies the add after this call
    }
    if (kind == 6) {   // Sage's Wills another player got: one per chest per player
        if (key && will_received(key)) {   // TASK-095: a join sends every chest again: paid once
            plat_mutex_lock(&lock);
            P.will_expect -= (int)quest;
            if (P.will_expect < 0) P.will_expect = 0;
            plat_mutex_unlock(&lock);
            return;
        }
        if (key && chest_opened(c, key) == 1) {
            rt_log("coop: shared progress: the other player's Sage's Will from chest %016llx: this game opened that chest itself, no second one",
                   (unsigned long long)key);
            plat_mutex_lock(&lock);
            P.will_expect -= (int)quest;   // that rise isn't coming
            if (P.will_expect < 0) P.will_expect = 0;
            plat_mutex_unlock(&lock);
            return;
        }
        give_n(c, item, (int)quest);
        if (key) {
            if (g_nwill_recv < (int)(sizeof g_will_recv / sizeof g_will_recv[0])) g_will_recv[g_nwill_recv++] = key;
            will_pend_add(key, (int)quest);   // fix/coop-will-ledger: listed once a save has it
            chest_mark_opened(c, key);   // TASK-095: and the chest shows opened here (the take-back stays as the fallback)
            rt_log("coop: shared progress: the other player's Sage's Will came from chest %016llx: given, chest marked opened here",
                   (unsigned long long)key);
        }
        next = now + 300;   // a join's Wills come one after another, quickly
        return;
    }
    if ((kind == 1 || kind == 2 || kind == 7) && step) {   // TASK-081: the join snapshot's rewards of this kind, all at once
        int n = kind == 2 ? flag_seeds(quest) : 1, things = 1;   // TASK-174: a Korok pair is 2 seeds
        plat_mutex_lock(&lock);
        for (int k = 0; k < P.nacts; k++)
            if (P.acts[k].kind == kind && P.acts[k].step) {
                n += kind == 2 ? flag_seeds(P.acts[k].quest) : 1, things++;
                memmove(P.acts + k, P.acts + k + 1, (size_t)(P.nacts - k - 1) * sizeof P.acts[0]), P.nacts--, k--;
            }
        plat_mutex_unlock(&lock);
        const char *it = kind == 1 ? LIGHT : kind == 2 ? "Obj_KorokNuts" : "CaveMasterMedal";
        rt_log("coop: shared progress: %d %s for %d things from the join snapshot (done while this player was away): given at once", n, it, things);
        if (kind == 1) give_lights(c, n);
        else give_n(c, it, n);
        return;
    }
    if (kind == 7) {   // another player's Bubbul gem
        // TASK-174: the frog died in both games (shared life) and each dropped its own gem: the one lying here goes, or this player
        // picks it up as well (two gems). Looked for now and, for a drop still to come, a few more seconds (g_gem_sweep_until).
        give(c, "CaveMasterMedal");
        if (coop_delete_nearest(c, "CaveMasterMedal", GEM_SWEEP_M)) rt_log("coop: shared progress: another player took this frog's gem: the one lying here removed");
        else g_gem_sweep_until = now + 15000;
        return;
    }
    if (kind == 8) {   // TASK-081: a boss's heart container another player's progress brought
        int m = heart_give();
        if (m) rt_log("coop: shared progress: event %08x came from another player%s: a heart container here (now %d hearts)", quest,
                      step ? " (in the join snapshot)" : "", m / 4);
        else if (step < 60) {   // Link's life not readable now (a load, an event): again in a moment
            plat_mutex_lock(&lock);
            if (P.nacts < ACTS_MAX) P.acts[P.nacts].kind = 8, P.acts[P.nacts].quest = quest, P.acts[P.nacts].step = step + 1, P.nacts++;
            plat_mutex_unlock(&lock);
        } else rt_log("coop: shared progress: event %08x: its heart container could not be given (life not readable)", quest);
        return;
    }
    if (kind == 3 && key) {   // TASK-122: the join catch-up's quest steps: STEP_BATCH now (this one and the next ones), quietly
        enum { STEP_BATCH = 32 };
        int n = 1, left = 0;
        static int done;
        take_step(c, quest, step, 1);
        plat_mutex_lock(&lock);
        for (int k = 0; k < P.nacts && n < STEP_BATCH; k++)
            if (P.acts[k].kind == 3 && P.acts[k].key) {
                uint32_t q = P.acts[k].quest, st = P.acts[k].step;
                memmove(P.acts + k, P.acts + k + 1, (size_t)(P.nacts - k - 1) * sizeof P.acts[0]), P.nacts--, k--, n++;
                plat_mutex_unlock(&lock);
                take_step(c, q, st, 1);
                plat_mutex_lock(&lock);
            }
        for (int k = 0; k < P.nacts; k++) left += P.acts[k].kind == 3 && P.acts[k].key;
        plat_mutex_unlock(&lock);
        done += n;
        if (!left) {
            int on_way = 0;
            plat_mutex_lock(&lock);
            for (int i = 0; i < NFLAGS; i++) on_way += P.stepping[i] != 0;
            P.stepping_said = on_way;
            unsigned unread = P.quest_unread;
            plat_mutex_unlock(&lock);
            rt_log("coop: shared progress: %d quest steps from the join catch-up taken (the game's step change, no banners): "
                   "the Adventure Log shows them; %d still on their way, %u not placed (no flag here yet)", done, on_way, unread);
            done = 0;
        }
        next = now + 100;   // the rest in the next batches
        return;
    }
    if (kind == 3) take_step(c, quest, step, 0);
    else if (kind == 1) {
        if (step) rt_log("coop: shared progress: shrine %08x came in the join snapshot (cleared while this player was away)", quest);
        if (quest && quest == current_shrine() && g_sh.shrine == quest && g_sh.altar_paid)   // TASK-174
            rt_log("coop: shared progress: shrine %08x cleared by another player: this game's own altar paid its Light already: no co-op Light", quest);
        else if (quest && quest == current_shrine() && g_nheld < (int)(sizeof g_held / sizeof g_held[0])) {
            g_held[g_nheld].shrine = quest, g_held[g_nheld].lights_at = key_count(LIGHT), g_nheld++;
            rt_log("coop: shared progress: shrine %08x cleared by another player while this game's Link is in it: its Light waits (the altar here pays it, else on leaving)", quest);
        } else give_lights(c, 1);
    } else {
        int n = flag_seeds(quest);   // TASK-174: a Korok pair is 2
        if (n > 1) rt_log("coop: shared progress: Korok pair %08x done by another player: %d seeds", quest, n);
        give_n(c, "Obj_KorokNuts", n);
    }
}

// ---- for coop_rewards.c (TASK-121)
int coop_progress_has_item(const char *item) { return has_item(item); }
int coop_progress_shared_flag(uint32_t hash) { return find(hash) >= 0; }   // TASK-123: a value the G lines copy
void coop_progress_give(Cpu *c, const char *item, int n) { give_n(c, item, n), g_isget_check_at = plat_now_ms() + 3000; }
int coop_progress_quest_state(uint32_t quest) {   // 1 its Step_ is Complete here, 0 not, -1 not readable yet, -2 not a shared quest
    int r = -2;
    plat_mutex_lock(&lock);
    for (int i = 0; i < NFLAGS; i++)
        if (kSharedFlags[i].quest == quest) { r = P.have && P.at[i] ? (uint32_t)P.cur[i] == QUEST_COMPLETE : -1; break; }
    plat_mutex_unlock(&lock);
    return r;
}
