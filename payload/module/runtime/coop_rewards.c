// Co-op quest rewards for every player (TASK-121; docs/notes/coop-quest-rewards.md). Shared progress already moves each
// quest's step (Step_<quest>) to every game; this pays what a quest hands out at its end (items, rupees, stable points) to
// the players who did not finish it themselves, once.
//
// Where a reward comes from (static RE, TASK-121): no table in the game says what a quest pays. Each quest's event flow
// pays it with the game's own actions: PouchSystemActor.EventTriggerAddOrRemovePouchContent (node body main+0x24f6b18,
// which adds by name with main+0x20986b0 at main+0x24f6f7c), GameSystemActor.EventTriggerIncreaseRupee (main+0x253d63c,
// which adds with main+0x21960a0 at main+0x253d658) and the stable's AddPoint (HorseInnMemberPoint). The quest itself ends
// with the step change to Complete: the event action at main+0x2506680 and the Logic node at main+0x1f31ee0, both
// `bl 0x1a43d9c(challenge manager, quest, step, ...)`.
//
// The finishing game records (Saito, 2026-12-01: "record + table"): the four calls are hooked (coop_hooks.c). While an
// event runs ([[main+0x3ada558]+0x58], the event manager's current event), every item add and rupee add it makes is noted;
// when that event moved a quest to Complete, at the event's end what it paid goes to the others as
//   q <quest hash> e <kind> <name> <n>      (kind i item, r rupees, p stable points; "q <quest> e - - 0": it paid nothing)
// so a quest whose reward depends on the player (already owned, a counter, a choice) pays the others exactly what it paid
// here. A quest finished with no record (before co-op, or by a Logic node outside an event) is sent from the static list
// instead, its fixed rewards only (coop_quest_rewards.h, "q <quest> t ..."): at a join, for every quest Complete here.
// Heart and stamina vessels are never sent (Saito: they are bought with Lights of Blessing, which everyone already gets).
//
// The paying game (the game's thread, once synced): a "q" line is paid once, unless this player finished that quest
// themselves (its Step_ is Complete here and did not come from another player) or was already paid for it from the other
// source. A one-of-a-kind item (an ability, an uncounted key item, an item the pouch never shows, an armour piece) is
// skipped only when this player already has it (Saito); counted things are always paid. An item the pouch can't take
// (main+0x20ae25c, the game's own check) is held and tried again every HOLD_RETRY_MS, never dropped. Rupees go through the
// game's rupee add (main+0x21960a0), stable points into HorseInnMemberPoint.
//
// The ledger (<profile>/coop-quest-rewards.txt, kept across sessions): every reward line known here (recorded or received,
// passed on at a join), the quests finished here ("own"), the quests that came from another player ("other") and what was
// paid ("paid"/"skip"). A server keeps the "q" lines in its catch-up (coop_relay.c).
//
// One owner per reward (TASK-123, docs/notes/coop-double-rewards.md; Saito 2026-12-01):
// - Every reward the shared progress already pays by its own path is never sent or paid here: a shared value (stable points:
//   HorseInnMemberPoint is a shared flag, so the G line copies the finisher's value; adding the q line's points too gave
//   everyone +2n), Lights of Blessing, Korok seeds, Bubbul gems, Sage's Wills and vessels (their flags pay them), and a story
//   item (an ability, an uncounted key item, an item the pouch never shows: whatever is in the finisher's own story-item
//   lists, which the "A" lines pass on; both paths at a join could add one twice before either showed it as owned).
// - One record pays per quest: every line carries its record's id (the finisher's id, "me" in its ledger; 0 for the static
//   list), and once a line of one record was paid here, the other records of that quest are skipped (two players who
//   finished a variant quest apart, one paid rupees and one the weapon: a third player got both).
// - Paid only while no event runs here, and an event that tries to move the quest to Complete and pays something counts as
//   finished here even when the game refused its step (the quest was Complete already: another player handed it in first
//   while this player's own hand-in talk ran; the game's flow paid this player too). The refusal is seen at the event
//   action's "already Complete" check (main+0x2506608, coop_hooks.c) and by the step change's result (main+0x1a43d9c
//   returns 0 when it refuses).
//
// Rewards belong to one world (TASK-128, Saito 2026-12-01: "2 sages" after every server reset, "this shouldnt be needed"):
// - A line is paid only once its quest is Complete in this world (Step_<quest> here); until then it is held and looked at
//   again every QUEST_WAIT_MS (one log line, no spam). A quest without a Step_ flag: as before. Every mode.
// - A server names its world ("~world <id>", coop_relay.c, before the catch-up). A ledger of another world (or of none: one
//   from before TASK-128) drops its rec/paid/skip/other lines, keeps "me" and "own", and stores the id ("world <id>").
// - On a server the server's world is the only source of other players' lines: at a join a game sends only its own records
//   (this world's, rid = me) and the static-list fallback for quests Complete in its own save. A hosting game (no id) still
//   passes on every line it knows (nothing else keeps them while the finisher is offline), with the pay check above.
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "coop_bundles.h"
#include "cpu.h"
#include "host.h"
#include "coop_game.h"
#include "platform/platform.h"
#include "coop_quest_rewards.h"

#define G(a) (0x7000000000ULL + (a))
#define KNOWN_MAX 2048
#define OWN_MAX 512
#define REC_MAX 64
#define COMP_MAX 16
#define HOLD_RETRY_MS 30000
#define PAY_GAP_MS 1500   // one at a time, so each pick-up notice shows
#define QUEST_WAIT_MS 10000   // TASK-128: a line whose quest is not Complete here yet is looked at again this often

// coop_progress.c
int coop_progress_has_item(const char *item);       // 1 owned (ability, uncounted key item, hidden item), 0 not, -1 unknown
void coop_progress_give(Cpu *c, const char *item, int n);
int coop_progress_quest_state(uint32_t quest);      // 1 its Step_ is Complete here, 0 not, -1 not readable yet, -2 no such flag

typedef struct {
    uint32_t quest, rid;   // rid: the record (the finisher's id; 0 the static list or a line from before TASK-123)
    char src, kind;   // src e (recorded) / t (the static list); kind i / r / p / - (paid nothing)
    char name[48];
    int n;
    uint8_t state;    // 0 to check, 1 paid, 2 skipped, 3 held (the pouch had no room)
    uint8_t waits;    // TASK-128: held because its quest is not Complete here yet (said once in the log)
    uint8_t pend;     // TASK-173: paid in this session, not in a save yet (the ledger's "paid" waits for the game's next save)
    uint32_t commits, loads;   // TASK-173: fs_save_commit_count / fs_save_load_count when it was paid
    uint64_t retry_at;
} Rew;

static struct {
    int on;
    uint32_t me;      // this game's record id (TASK-123), kept in the ledger
    uint32_t world;   // TASK-128: the server world this ledger's lines belong to (0: none named: host mode, or from before)
    int server;       // TASK-128: this connection is to a server (its "~world" line came)
    char path[1024];
    Rew known[KNOWN_MAX];
    int nknown;
    uint32_t own[OWN_MAX], other[OWN_MAX];
    int nown, nother;
    // recording (the finishing game)
    uint64_t ev;      // the current event (0 none)
    int gen;          // events seen; a recorded add belongs to the event of its generation
    int32_t pts_at;   // HorseInnMemberPoint when the event began
    struct { int gen; char kind; char name[48]; int n; int cat, own_only; } rec[REC_MAX];   // cat: pouch category (TASK-135)
    int nrec;
    struct { uint32_t quest; int gen, took; } comp[COMP_MAX];   // quests this event moved to Complete (took 1) or tried to (0)
    int ncomp;
    char out[8192];   // lines to send
    size_t nout;
    int send_all;     // a join: every known reward line to the others
    char *all;        // that text, sent in pieces
    size_t nall, sent_all;
    uint64_t next_pay;
} R;
static PlatMutex rl = PLAT_MUTEX_INIT;

static int in_set(const uint32_t *s, int n, uint32_t q) {
    for (int i = 0; i < n; i++) if (s[i] == q) return 1;
    return 0;
}
static void note(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void note(const char *fmt, ...) {   // a ledger line
    if (!R.path[0]) return;
    FILE *f = fopen(R.path, "a");
    if (!f) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}
static int find_known(uint32_t q, char src, uint32_t rid, char kind, const char *name) {
    for (int i = 0; i < R.nknown; i++)
        if (R.known[i].quest == q && R.known[i].src == src && R.known[i].rid == rid && R.known[i].kind == kind && !strcmp(R.known[i].name, name))
            return i;
    return -1;
}
static int add_known(uint32_t q, char src, uint32_t rid, char kind, const char *name, int n) {   // the index (new or old), -1 full
    int i = find_known(q, src, rid, kind, name);
    if (i >= 0 || R.nknown >= KNOWN_MAX) return i;
    Rew *r = &R.known[R.nknown];
    memset(r, 0, sizeof *r);
    r->quest = q, r->rid = rid, r->src = src, r->kind = kind, r->n = n;
    snprintf(r->name, sizeof r->name, "%s", name);
    return R.nknown++;
}
static int has_record(uint32_t q) {
    for (int i = 0; i < R.nknown; i++) if (R.known[i].quest == q) return 1;
    return 0;
}
static int is_vessel(const char *name) {
    return !strncmp(name, "Obj_HeartUtuwa", 14) || !strncmp(name, "Obj_StaminaUtuwa", 16);
}
// TASK-123: a reward another path of the shared progress owns (NULL: the quest path's). Checked where a line is sent and
// where it is paid, so a line from an older game is not paid twice either.
int coop_progress_shared_flag(uint32_t hash);   // coop_progress.c: 1 when the flag is one the G lines copy
static const char *other_path(char kind, const char *name) {
    if (kind == 'p') return coop_progress_shared_flag(game_flag_hash(name)) ? "a shared value: the G lines give every game the finisher's value" : NULL;
    if (kind != 'i') return NULL;
    if (is_vessel(name)) return "a vessel (bought with Lights, which everyone gets)";
    if (!strcmp(name, "Obj_DungeonClearSeal") || !strcmp(name, "Obj_KorokNuts") || !strcmp(name, "CaveMasterMedal") ||
        !strcmp(name, "Obj_SageWill"))
        return "paid by its own flag (shrine, Korok, Bubbul frog, Will chest)";
    return NULL;
}
// TASK-123: the sending game's own story item (in its ability / uncounted key item / hidden item lists): the "A" lines own it
static int story_item(char kind, const char *name) {
    return kind == 'i' && coop_progress_has_item(name) == 1;
}
static const char *not_sent(char kind, const char *name) {
    const char *why = other_path(kind, name);
    return why ? why : story_item(kind, name) ? "a story item: the story-item sync (A lines) passes it on" : NULL;
}

static void ledger_load(void) {
    FILE *f = fopen(R.path, "r");
    if (!f) return;
    char l[256], src, kind, name[48];
    unsigned q, rid, me;
    int n, recs = 0;
    while (fgets(l, sizeof l, f)) {
        int i;
        rid = 0;   // lines from before TASK-123 have none
        if (sscanf(l, "rec %x %c %c %47s %d %x", &q, &src, &kind, name, &n, &rid) >= 5) {
            if (add_known(q, src, rid, kind, name, n) >= 0) recs++;
        } else if (sscanf(l, "paid %x %c %c %47s %x", &q, &src, &kind, name, &rid) >= 4 && (i = find_known(q, src, rid, kind, name)) >= 0)
            R.known[i].state = 1;
        else if (sscanf(l, "skip %x %c %c %47s %x", &q, &src, &kind, name, &rid) >= 4 && (i = find_known(q, src, rid, kind, name)) >= 0)
            R.known[i].state = 2;
        else if (sscanf(l, "me %x", &me) == 1 && me) R.me = me;
        else if (sscanf(l, "world %x", &me) == 1) R.world = me;   // TASK-128 (the last one counts)
        else if (sscanf(l, "own %x", &q) == 1 && !in_set(R.own, R.nown, q) && R.nown < OWN_MAX) R.own[R.nown++] = q;
        else if (sscanf(l, "other %x", &q) == 1 && !in_set(R.other, R.nother, q) && R.nother < OWN_MAX) R.other[R.nother++] = q;
    }
    fclose(f);
    int owed = 0;
    for (int i = 0; i < R.nknown; i++) owed += R.known[i].state == 0 && R.known[i].kind != '-';
    rt_log("coop: quest rewards: ledger %s: %d reward lines, %d quests finished here, %d from others, %d still to check; world %08x",
           R.path, recs, R.nown, R.nother, owed, R.world);
}

void coop_rewards_start(int on) {
    plat_mutex_lock(&rl);
    R.on = on;
    if (on) {
        snprintf(R.path, sizeof R.path, "%s/coop-quest-rewards.txt", rt_config()->profile);
        ledger_load();
        if (!R.me) {   // TASK-123: this profile's record id, made once (random; 0 is the static list's)
            if (!plat_random(&R.me, sizeof R.me)) R.me = (uint32_t)(plat_now_ms() * 2654435761u);   // TASK-150: Windows too
            if (!R.me) R.me = 1;
            note("me %08x", R.me);
        }
        rt_log("coop: quest rewards: this game's record id %08x", R.me);
    }
    plat_mutex_unlock(&rl);
}

// ---- the finishing game: what its own events pay
static uint64_t current_event(void) {
    uint64_t mgr = 0, ev = 0;
    if (!plat_mem_read(G(0x3ada558), &mgr, 8) || !mgr || !plat_mem_read(mgr + 0x58, &ev, 8)) return 0;
    return ev;
}
int coop_rewards_event_running(void) { return current_event() != 0; }   // TASK-178 (coop_progress.c's held tower flags)
static void out_line(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void out_line(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int k = vsnprintf(R.out + R.nout, sizeof R.out - R.nout, fmt, ap);
    va_end(ap);
    if (k > 0 && (size_t)k < sizeof R.out - R.nout) R.nout += (size_t)k;
    else R.out[R.nout] = 0, rt_log("coop: quest rewards: send buffer full: a reward line dropped");
}
static void send_known(uint32_t q, char src, char kind, const char *name, int n) {   // recorded here: kept and sent
    uint32_t rid = src != 't' ? R.me : 0;   // e and a (TASK-135) are this game's records
    if (find_known(q, src, rid, kind, name) >= 0) return;
    int i = add_known(q, src, rid, kind, name, n);
    if (i >= 0) R.known[i].state = 2;   // our own: nothing to pay here
    note("rec %08x %c %c %s %d %08x", q, src, kind, name, n, rid);
    out_line("q %08x %c %c %s %d %08x\n", q, src, kind, name, n, rid);
}
// A quest this game moved to Complete: what its event paid (src e), or with no event the static list's (src t).
static void finish(uint32_t q, int gen) {
    int sent = 0;
    if (!in_set(R.own, R.nown, q) && R.nown < OWN_MAX) R.own[R.nown++] = q, note("own %08x", q);
    if (gen) {
        for (int i = 0; i < R.nrec; i++) {
            if (R.rec[i].gen != gen || !R.rec[i].n || R.rec[i].own_only) continue;   // TASK-135: a chest's / Koltin's: this player's
            int n = R.rec[i].n;   // the same item twice in one event (Zora_MessageBottle): one line with the sum
            for (int j = i + 1; j < R.nrec; j++)
                if (R.rec[j].gen == gen && R.rec[j].kind == R.rec[i].kind && !strcmp(R.rec[j].name, R.rec[i].name)) n += R.rec[j].n, R.rec[j].n = 0;
            const char *why = not_sent(R.rec[i].kind, R.rec[i].name);
            if (why) {
                rt_log("coop: quest rewards: quest %08x finished here paid %s x%d: not sent, %s", q, R.rec[i].name, n, why);
                continue;
            }
            send_known(q, 'e', R.rec[i].kind, R.rec[i].name, n), sent++;
            rt_log("coop: quest rewards: quest %08x finished here paid %s x%d: to the others", q, R.rec[i].name, n);
        }
        int32_t pts = 0;
        if (game_int_get(game_flag_hash("HorseInnMemberPoint"), &pts) && pts > R.pts_at) {
            const char *why = not_sent('p', "HorseInnMemberPoint");
            if (why) rt_log("coop: quest rewards: quest %08x finished here paid %d stable point(s): not sent, %s", q, pts - R.pts_at, why);
            else send_known(q, 'e', 'p', "HorseInnMemberPoint", pts - R.pts_at), sent++,
                 rt_log("coop: quest rewards: quest %08x finished here paid %d stable point(s): to the others", q, pts - R.pts_at);
        }
        if (!sent) send_known(q, 'e', '-', "-", 0), rt_log("coop: quest rewards: quest %08x finished here: its event paid nothing", q);
        return;
    }
    for (size_t k = 0; k < sizeof kQuestRewards / sizeof kQuestRewards[0]; k++)
        if (kQuestRewards[k].quest == q && !not_sent(kQuestRewards[k].kind, kQuestRewards[k].name))
            send_known(q, 't', kQuestRewards[k].kind, kQuestRewards[k].name, kQuestRewards[k].n), sent++;
    rt_log("coop: quest rewards: quest %08x finished here outside an event: %d fixed reward(s) from the list to the others", q, sent);
    if (!sent) send_known(q, 't', '-', "-", 0);
}
// The current event as the game has it now (under rl): an event that ended settles the quests it finished.
static int g_finished_gen;   // TASK-135: the last event generation that finished a quest (finish() ran for it)
static int finished_in(int gen) { return gen && g_finished_gen == gen; }
static void event_check(void) {
    uint64_t ev = current_event();
    if (ev == R.ev) return;
    if (R.ev) {   // the event ended (or another began in its place)
        int paid = 0;
        for (int i = 0; i < R.nrec; i++) paid += R.rec[i].gen == R.gen;
        for (int k = 0; k < R.ncomp; k++) {
            if (R.comp[k].gen != R.gen) continue;
            // TASK-123: an event that only TRIED to complete the quest (the game refused: Complete here already) and paid
            // something was this player's own hand-in: finished here. One that paid nothing passed an old Complete again.
            if (R.comp[k].took || paid) finish(R.comp[k].quest, R.gen), g_finished_gen = R.gen;
            else rt_log("coop: quest rewards: quest %08x: an event tried its Complete again (refused) and paid nothing: not counted", R.comp[k].quest);
            R.comp[k--] = R.comp[--R.ncomp];
        }
        // TASK-135 (Saito 2026-12-02, "both layers"): an armour piece (pouch category 4) an event gave that finished no quest
        // (a minigame's prize, a Yiga hostage's thanks, the Froggy pieces handed over, a pending prize collected later) goes to
        // the others too, as "q 00000000 a i <name> 1 <me>": paid once to a player who never had it (pay()). Not a chest's or
        // Koltin's trade (own_only: each player opens / buys their own). Rewards of an event that did finish a quest went with
        // its "e" lines above (finish()), which take every item the event paid.
        for (int i = 0; i < R.nrec; i++) {
            if (R.rec[i].gen != R.gen || R.rec[i].cat != 4) continue;
            if (R.rec[i].own_only) { rt_log("coop: quest rewards: armour %s from a chest or Koltin's shop: not sent", R.rec[i].name); continue; }
            if (finished_in(R.gen)) continue;
            if (find_known(0, 'a', R.me, 'i', R.rec[i].name) < 0) {
                send_known(0, 'a', 'i', R.rec[i].name, 1);
                rt_log("coop: quest rewards: armour %s from an event that finished no quest: to the others", R.rec[i].name);
            }
        }
        int w = 0;
        for (int i = 0; i < R.nrec; i++) if (R.rec[i].gen != R.gen) R.rec[w++] = R.rec[i];
        R.nrec = w;   // an event that finished no quest: what it paid was no quest reward (armour aside, above)
    }
    R.ev = ev;
    if (ev) {
        R.gen++;
        R.pts_at = 0;
        game_int_get(game_flag_hash("HorseInnMemberPoint"), &R.pts_at);
    }
}
static void record(char kind, const char *name, int n, int cat, int own_only) {
    if (!R.on || n <= 0) return;   // vessels too (TASK-123: the event paid something; finish() doesn't send them)
    plat_mutex_lock(&rl);
    event_check();
    if (R.ev && R.nrec < REC_MAX) {
        R.rec[R.nrec].gen = R.gen, R.rec[R.nrec].kind = kind, R.rec[R.nrec].n = n, R.rec[R.nrec].cat = cat, R.rec[R.nrec].own_only = own_only;
        snprintf(R.rec[R.nrec].name, sizeof R.rec[0].name, "%s", name);
        R.nrec++;
    }
    plat_mutex_unlock(&rl);
}
// coop_hooks.c, after the game's own call: an event's pouch add (main+0x24f6f7c) and rupee add (main+0x253d658)
void coop_rewards_pouch_add(const char *name, int n, int cat, int own_only) { record('i', name, n, cat, own_only); }
void coop_rewards_rupee_add(int n) { record('r', "rupee", n, 0, 0); }
// coop_hooks.c, after the game's own step change: the event action (in_event 1, main+0x2506680) or a Logic node (main+0x1f31ee0);
// took: what 0x1a43d9c returned (0: it refused, the quest was Complete already, TASK-123). Also from the event action's own
// "already Complete" check (main+0x2506608: coop_rewards_attempt), which skips the step change altogether.
static void comp_note(uint32_t quest, int gen, int took) {   // under rl: once per quest and event
    for (int k = 0; k < R.ncomp; k++)
        if (R.comp[k].quest == quest && R.comp[k].gen == gen) { R.comp[k].took |= took; return; }
    if (R.ncomp < COMP_MAX) R.comp[R.ncomp].quest = quest, R.comp[R.ncomp].gen = gen, R.comp[R.ncomp].took = took, R.ncomp++;
}
void coop_rewards_step(uint32_t quest, uint32_t step, int in_event, int took) {
    if (!R.on || step != COMPLETE_STEP) return;
    plat_mutex_lock(&rl);
    event_check();
    int gen = in_event && R.ev ? R.gen : 0;
    if (gen) comp_note(quest, gen, took);
    else if (took) finish(quest, 0);
    plat_mutex_unlock(&rl);
    if (gen || took)
        rt_log("coop: quest rewards: quest %08x %s here (%s)", quest, took ? "Complete" : "tried to Complete again (refused)",
               gen ? "an event: settled when it ends" : "no event");
}
void coop_rewards_attempt(uint32_t quest) {   // the event action's step change skipped: the quest is Complete here already
    if (!R.on) return;
    plat_mutex_lock(&rl);
    event_check();
    if (R.ev) comp_note(quest, R.gen, 0);
    plat_mutex_unlock(&rl);
    rt_log("coop: quest rewards: quest %08x: an event tried to Complete it again (the game skipped it): settled when the event ends", quest);
}

// ---- lines
// coop_progress.c, a G line wrote Step_<quest> = Complete here (another player's progress, live or in a catch-up)
void coop_rewards_other(uint32_t quest) {
    if (!R.on) return;
    plat_mutex_lock(&rl);
    if (!in_set(R.other, R.nother, quest) && !in_set(R.own, R.nown, quest) && R.nother < OWN_MAX)
        R.other[R.nother++] = quest, note("other %08x", quest);
    plat_mutex_unlock(&rl);
}
// A "q" line from another player (kept before this game is synced too; paid once it is)
void coop_rewards_line(const char *line) {
    unsigned q, rid = 0;   // a line from before TASK-123 has no record id
    char src, kind, name[48];
    int n;
    if (!R.on || sscanf(line, "q %x %c %c %47s %d %x", &q, &src, &kind, name, &n, &rid) < 5 || (src != 'e' && src != 't' && src != 'a')) return;
    if (src == 't') rid = 0;   // the static list is one record, whoever sends it
    plat_mutex_lock(&rl);
    if (find_known(q, src, rid, kind, name) < 0 && add_known(q, src, rid, kind, name, n) >= 0)
        note("rec %08x %c %c %s %d %08x", q, src, kind, name, n, rid);
    plat_mutex_unlock(&rl);
}
void coop_rewards_connected(void) {
    plat_mutex_lock(&rl);
    R.send_all = 1;
    R.server = 0;   // TASK-128: until the server's "~world" line says otherwise (a hosting game sends none)
    plat_mutex_unlock(&rl);
}
// TASK-128: the server's world id (coop.c, the "~world" line; before the catch-up, so before any of this world's lines).
// A ledger of another world drops what belongs to that world and keeps who this profile is ("me") and what it finished.
void coop_rewards_world(uint32_t id) {
    if (!R.on || !id) return;
    plat_mutex_lock(&rl);
    R.server = 1;
    if (id == R.world) {
        plat_mutex_unlock(&rl);
        rt_log("coop: quest rewards: the server's world %08x is this ledger's: its lines stay", id);
        return;
    }
    int recs = R.nknown, others = R.nother;
    R.nknown = 0, R.nother = 0;
    free(R.all), R.all = NULL, R.nall = R.sent_all = 0;   // a join list built from the old lines (not sent yet)
    R.world = id;
    char tmp[1040];
    snprintf(tmp, sizeof tmp, "%s.new", R.path);
    FILE *f = R.path[0] ? fopen(tmp, "w") : NULL;
    int ok = f != NULL;
    if (f) {
        fprintf(f, "me %08x\nworld %08x\n", R.me, R.world);
        for (int i = 0; i < R.nown; i++) fprintf(f, "own %08x\n", R.own[i]);
        ok = !ferror(f);
        ok &= !fclose(f) && plat_file_replace(tmp, R.path);   // TASK-150: rename() refuses to replace a file on Windows
    }
    plat_mutex_unlock(&rl);
    rt_log("coop: quest rewards: the server's world %08x is not this ledger's: %d reward lines and %d quests from others dropped "
           "(%d quests finished here kept)%s", id, recs, others, R.nown, ok ? "" : "; the ledger could not be rewritten");
}
int coop_rewards_wants_all(void) { return R.on && R.send_all; }
// The lines to send (coop_progress_lines, under its lock). ready: this game is synced and has read its values; done/ndone:
// the quests Complete here (for the join list's fallback: a quest Complete here with no record goes from the static list).
size_t coop_rewards_lines(char *out, size_t cap, int ready, const uint32_t *done, int ndone) {
    if (!R.on) return 0;
    size_t n = 0;
    plat_mutex_lock(&rl);
    if (R.send_all && ready && !R.all) {
        size_t c = (size_t)(R.nknown + ndone * 4 + 4) * 80;
        R.all = malloc(c), R.nall = 0, R.sent_all = 0;
        int recs = 0, fall = 0;
        for (int i = 0; R.all && i < R.nknown; i++) {
            const Rew *r = &R.known[i];
            if (r->kind != '-' && not_sent(r->kind, r->name)) continue;   // TASK-123: another path's (a line from before it)
            if (R.server && (r->src == 't' || r->rid != R.me)) continue;   // TASK-128: the server has the others' lines
            R.nall += (size_t)snprintf(R.all + R.nall, c - R.nall, "q %08x %c %c %s %d %08x\n", r->quest, r->src, r->kind, r->name, r->n,
                                       r->rid), recs++;
        }
        for (int d = 0; R.all && d < ndone; d++) {
            if (has_record(done[d])) continue;
            for (size_t k = 0; k < sizeof kQuestRewards / sizeof kQuestRewards[0] && R.nall + 80 < c; k++)
                if (kQuestRewards[k].quest == done[d] && !not_sent(kQuestRewards[k].kind, kQuestRewards[k].name))
                    R.nall += (size_t)snprintf(R.all + R.nall, c - R.nall, "q %08x t %c %s %d 00000000\n", done[d], kQuestRewards[k].kind,
                                               kQuestRewards[k].name, kQuestRewards[k].n), fall++;
        }
        R.send_all = 0;
        rt_log("coop: quest rewards: a join: %d reward lines %s and %d from the list (quests Complete here with no record) to the others", recs,
               R.server ? "recorded here (a server: it has the other players' lines)" : "known here", fall);
    }
    if (R.all) {   // whole lines only, as much as fits
        while (R.sent_all < R.nall) {
            const char *s = R.all + R.sent_all, *e = memchr(s, '\n', R.nall - R.sent_all);
            size_t len = e ? (size_t)(e - s) + 1 : R.nall - R.sent_all;
            if (n + len >= cap) break;
            memcpy(out + n, s, len), n += len, R.sent_all += len;
        }
        if (R.sent_all >= R.nall) free(R.all), R.all = NULL;
    }
    if (R.nout && n + R.nout < cap) memcpy(out + n, R.out, R.nout), n += R.nout, R.nout = 0;
    plat_mutex_unlock(&rl);
    return n;
}

// ---- paying (the game's thread)
static int armour_owned(const char *item) {
    char name[64];
    uint32_t h = game_flag_hash("Pouch.Armor.Content.Name");
    for (int i = 0; i < 512 && game_str_array_get(h, i, name); i++)
        if (!strcmp(name, item)) return 1;
    return 0;
}
static int pouch_room(Cpu *c, const char *item, int n) {   // the game's own check (main+0x20ae25c, QueryPouchMgrIsEnablePushToPouch)
    static uint64_t name_ref;
    uint64_t pm = 0;
    if (!plat_mem_read(G(0x39601e8), &pm, 8) || !pm || !plat_mem_read(pm, &pm, 8) || !pm) return 0;
    coop_bundle_contents(&item, &n);   // TASK-159: room for what the give adds (a bundle's contents, coop_progress.c give_n)
    name_ref = (uint64_t)(uintptr_t)item;
    return (int)(rt_call(c, G(0x20ae25c), 5, pm, (uint64_t)(uintptr_t)&name_ref, (uint64_t)(uint32_t)n, (uint64_t)0, (uint64_t)0) & 1);
}
// TASK-135: a one-of-a-kind piece of gear (armour, horse tack) this player has, or had: its IsGet.<item> (each player's own,
// set by the game's pouch add and never cleared: an upgraded armour piece is another actor, ArmorNextRankActor, but its base's
// IsGet stays) or, for armour, the name in the armour pouch. 1 had it, 0 never, -1 not readable now.
static int is_got(const char *item);
static int one_of_a_kind(const char *item) { return !strncmp(item, "Armor_", 6) || !strncmp(item, "GameRomHorse", 12); }
static int gear_had(const char *item) {
    int got = is_got(item);
    if (got != 0) return got == 1 ? 1 : -1;
    return !strncmp(item, "Armor_", 6) && armour_owned(item);
}
static void gear_mark(const char *item) {   // after a give: the guard against a second one (the pouch add queues it too, TASK-129)
    char n[96];
    snprintf(n, sizeof n, "IsGet.%s", item);
    game_flag_set(game_flag_hash(n), 1);
}
// 1 paid, 2 skipped, 3 held (try again), 0 not now (unknown state)
static int pay(Cpu *c, const Rew *r, int own, int quest_here, int other, int other_src_paid) {
    const char *why = NULL;
    if (r->kind == '-') return 2;
    if (own || (quest_here == 1 && !other)) why = "finished by this player";
    else if (other_src_paid) why = "already paid for this quest from another record (one record pays per quest)";
    else why = other_path(r->kind, r->name);   // TASK-123: another path pays it
    if (why) {
        rt_log("coop: quest rewards: quest %08x %s x%d not paid here: %s", r->quest, r->name, r->n, why);
        return 2;
    }
    if (r->kind == 'i') {
        int has = coop_progress_has_item(r->name), gear = one_of_a_kind(r->name) ? gear_had(r->name) : 0;
        if (has < 0 || gear < 0) return 0;
        if (has || gear) {
            rt_log("coop: quest rewards: quest %08x: %s is one of a kind and this player has it already: not paid", r->quest, r->name);
            return 2;
        }
        if (!pouch_room(c, r->name, r->n)) return 3;
        coop_progress_give(c, r->name, r->n);
        if (one_of_a_kind(r->name)) gear_mark(r->name);
        rt_log("coop: quest rewards: quest %08x (another player's) paid %s x%d here (%s)", r->quest, r->name, r->n,
               r->src == 'e' ? "as their event paid it" : r->src == 'a' ? "armour from their event that finished no quest" : "the quest's fixed reward");
        return 1;
    }
    if (r->kind == 'r') {
        rt_call(c, G(0x21960a0), 1, (uint64_t)(int64_t)r->n);
        rt_log("coop: quest rewards: quest %08x (another player's) paid %d rupees here", r->quest, r->n);
        return 1;
    }
    if (r->kind == 'p') {
        int32_t v = 0;
        uint32_t h = game_flag_hash("HorseInnMemberPoint");
        if (!game_int_get(h, &v)) return 0;
        game_int_set(h, v + r->n);
        rt_log("coop: quest rewards: quest %08x (another player's) paid %d stable point(s) here (%d -> %d)", r->quest, r->n, v, v + r->n);
        return 1;
    }
    return 2;
}
// ---- TASK-136: minigame one-time prizes for every player (Saito, 2026-12-01: "make them share the loot"; "if the player doesn't
// already have the item he gets it next load"). Each prize is guarded by a saved bool the minigame's flow sets when it pays
// (static RE of the event flows, coop/re/minigame-prizes/minigame_prizes.tsv). Those bools are shared flags, so before this a
// win by one player set them in every game: the others never got the prize and could not win it any more.
// Items: whenever a guard is set here (from anyone, now or in the past: retroactive) and this player never had the item
// (IsGet.<item>, which is each player's own), the item is given once and IsGet set; checked every PRIZE_CHECK_MS, only while
// no event runs and the guard was already set at the check before (the winner's own flow sets it a moment before it hands
// the prize over). Rupees: a save can't say who won, so only a win that arrives from another player while the guard is still
// clear here pays them (coop_rewards_minigame_won). The horse-race stable-point bonus is already shared (HorseInnMemberPoint).
//
// TASK-135 (Saito 2026-12-02: every quest armour reward reaches every player; Pony Point horse tack shared too): the same rule
// for every one-of-a-kind gear reward whose giving flow sets a shared condition: a bool guard ('b') or a quest's Step_ at
// Complete ('q', the guard is the quest's name hash; coop_progress_quest_state). Static RE: coop/re/fable-135-armour/
// (REPORT.md, gives.tsv, oneofakind.tsv; HorseInn_RewardItemPresent traced with trace.py PointGift_For_You). These also cover a
// late joiner and pieces won before co-op: the conditions are shared flags, in every join snapshot. wait1/wait2: a shared bool
// that says the winner's piece is still pending (the pouch was full: the flow sets it, the steward hands the piece over at the
// next talk and clears it); the row waits while one is set, so the winner is not given it twice.
#define PRIZE_CHECK_MS 5000
static const struct { uint32_t guard; char kind; const char *item; int rupees; uint32_t wait1, wait2; } kMinigamePrizes[] = {
    {0xe1d07012, 'b', "Armor_1006_Upper", 0, 0x8ab329f5, 0xa9f46670},   // SkyIsland0001_ArmorGet (DivingSkyIsland#59; Glide Shirt); waits
                                                                        // MiniGame_SkyIsland0001_Armor[AndZonanium]NotReceived
    {0xba8d1299, 'b', "Armor_1006_Lower", 0, 0xc549f2fc, 0x486fccd8},   // SkyIsland0002_ArmorGet (#69; Glide Tights); 0002 waits
    {0xd3ed8c58, 'b', "Armor_1006_Head", 0, 0xcceff1bd, 0xccb598eb},    // SkyIsland0003_ArmorGet (#70; Glide Mask); 0003 waits
    {0x971ce805, 'b', "Weapon_Shield_001", 0, 0, 0},     // ShieldSurfing_Reward1_Get .. 9 (one per time tier)
    {0x7325c6e7, 'b', "Weapon_Shield_031", 0, 0, 0},
    {0xf07b1baa, 'b', "Weapon_Shield_034", 0, 0, 0},
    {0x19574458, 'b', "Weapon_Shield_032", 0, 0, 0},
    {0x3aded7b9, 'b', "Weapon_Shield_035", 0, 0, 0},
    {0x5307a096, 'b', "Weapon_Shield_042", 0, 0, 0},
    {0xfeaebb31, 'b', "Weapon_Shield_002", 0, 0, 0},
    {0x11b61159, 'b', "Weapon_Shield_003", 0, 0, 0},
    {0x29c2b03d, 'b', "Weapon_Shield_022", 0, 0, 0},
    {0x009397de, 'b', "Obj_SubstituteCloth_06", 0, 0, 0},  // SecretBase_MiniGame_Rank1Reward
    {0x740f2cd5, 'b', "Obj_HiddenScroll_00", 0, 0, 0},     // SecretBase_MiniGame_Rank2Reward
    {0xf5b000ea, 'b', "Armor_115_Head", 0, 0, 0},          // SecretBase_MiniGame_Rank3Reward
    {0x36f49b35, 'b', "Obj_SubstituteCloth_02", 0, 0, 0},  // Circuit_Desert_GoodResult
    {0x56d70705, 'b', NULL, 300, 0, 0},                    // BallBring_MiniGame_GetGold (a gold rupee)
    {0xee2b3e3e, 'b', NULL, 300, 0, 0},                    // Hebra_SkyRingChallenge_MiniGame_GotExpertPerfectPrize (a gold rupee)
    // TASK-135: armour from NPC events that finish no quest (Yiga hostages; the Froggy pieces handed over by the newspaper)
    {0x9e48ae99, 'b', "Armor_1300_Head", 0, 0, 0},         // FirstPlateauBase_IsGetReward (Npc_Road_041#5; Yiga Mask)
    {0xdaa76d8b, 'b', "Armor_1300_Lower", 0, 0, 0},        // CaveBase_IsGetReward (Npc_HyruleDepthHatago006#4; Yiga Tights)
    {0x44d182e0, 'b', "Armor_1300_Upper", 0, 0, 0},        // AkkareBase_IsGetReward (Npc_MiniGame_Crosscountry#5; Yiga Armor)
    {0x82a7336c, 'b', "Armor_1046_Upper", 0, 0, 0},        // NewsPaper_BodyArmor_Presented (TribuneReward#66; Froggy Sleeve)
    {0xa28d70ae, 'b', "Armor_1046_Lower", 0, 0, 0},        // NewsPaper_FootArmor_Presented (TribuneReward#33; Froggy Leggings)
    // TASK-135: armour from quests that are "variant" in the static list (coop_quest_rewards.h keeps "fixed" ones only)
    {0x0c063c8a, 'q', "Armor_1046_Head", 0, 0, 0},         // NewsPaper_Mitsuba Complete (Npc_oasis037#182; Froggy Hood)
    {0x6b51a3ca, 'q', "Armor_006_Upper", 0, 0, 0},         // RepairArmor Complete (SageOfZora#726; Zora Armor)
    {0x3ca9d93a, 'q', "Armor_022_Head", 0, 0, 0},          // NushiShop_Tutorial Complete (NushiShop_Tutorial#19; Bokoblin Mask)
    // TASK-135: Pony Point gifts (HorseInn_RewardItemPresent, PointGift_For_You; Saito: shared)
    {0xb851acd0, 'b', "GameRomHorseSaddle_07", 0, 0, 0},   // HouseInn_GetUmayadoWagon (#25; Towing Harness; the game's spelling)
    {0x540df09a, 'b', "GameRomHorseSaddle_01", 0, 0, 0},   // HorseInn_GetSaddleReins_01 (#48/#50; Traveler's Saddle + Bridle)
    {0x540df09a, 'b', "GameRomHorseReins_01", 0, 0, 0},
    {0x9aab759c, 'b', "GameRomHorseSaddle_03", 0, 0, 0},   // HorseInn_GetSaddleReins_02 (#53/#55; Knight's Saddle + Bridle)
    {0x9aab759c, 'b', "GameRomHorseReins_03", 0, 0, 0},
    {0x0f1015e0, 'b', "GameRomHorseSaddle_05", 0, 0, 0},   // HorseInn_GetSaddleReins_03 (#58/#60; Extravagant Saddle + Bridle)
    {0x0f1015e0, 'b', "GameRomHorseReins_05", 0, 0, 0},
};
enum { NPRIZES = sizeof kMinigamePrizes / sizeof kMinigamePrizes[0] };
static uint8_t g_prize_seen[NPRIZES];             // the condition held at the last check
static volatile int32_t g_prize_rupees[NPRIZES];  // wins from another player whose rupees are still to pay
static int is_got(const char *item) {
    char n[96];
    snprintf(n, sizeof n, "IsGet.%s", item);
    return game_flag_get(game_flag_hash(n));
}
void coop_rewards_minigame_won(uint32_t guard) {   // coop_progress: another player's win arrived while the guard is clear here
    for (int k = 0; k < NPRIZES; k++)
        if (kMinigamePrizes[k].kind == 'b' && kMinigamePrizes[k].guard == guard && kMinigamePrizes[k].rupees)
            __atomic_add_fetch(&g_prize_rupees[k], 1, __ATOMIC_RELAXED);
}
static int prize_condition(int k) {   // 1 the row's shared condition holds here
    if (kMinigamePrizes[k].kind == 'q') return coop_progress_quest_state(kMinigamePrizes[k].guard) == 1;
    return game_flag_get(kMinigamePrizes[k].guard) == 1;
}
static int minigame_prizes_tick(Cpu *c) {   // 1: something was given (the caller spaces the next payment)
    static uint64_t next;
    uint64_t now = plat_now_ms();
    if (now < next) return 0;
    next = now + PRIZE_CHECK_MS;
    for (int k = 0; k < NPRIZES; k++) {
        if (kMinigamePrizes[k].rupees) {
            if (__atomic_load_n(&g_prize_rupees[k], __ATOMIC_RELAXED) > 0) {
                __atomic_sub_fetch(&g_prize_rupees[k], 1, __ATOMIC_RELAXED);
                rt_call(c, G(0x21960a0), 1, (uint64_t)(int64_t)kMinigamePrizes[k].rupees);
                rt_log("coop: minigame prizes: another player's win (guard %08x): %d rupees here", kMinigamePrizes[k].guard,
                       kMinigamePrizes[k].rupees);
                return 1;   // one at a time
            }
            continue;
        }
        int set = prize_condition(k), was = g_prize_seen[k];
        g_prize_seen[k] = (uint8_t)set;
        if (!set || !was) continue;
        if ((kMinigamePrizes[k].wait1 && game_flag_get(kMinigamePrizes[k].wait1) == 1) ||
            (kMinigamePrizes[k].wait2 && game_flag_get(kMinigamePrizes[k].wait2) == 1))
            continue;   // TASK-135: the winner's piece is still pending at the steward
        const char *item = kMinigamePrizes[k].item;
        if (gear_had(item) != 0 || is_got(item) != 0) continue;   // had it (or not readable now)
        if (!pouch_room(c, item, 1)) {
            static uint64_t said;
            if (now - said > 60000) said = now, rt_log("coop: minigame prizes: %s waits (no room in the pouch)", item);
            continue;
        }
        coop_progress_give(c, item, 1);
        gear_mark(item);   // the pouch add queues it too (TASK-129); set now as well: it is the guard against a second give
        rt_log("coop: minigame prizes: %s given (%s %08x, this player never had it)", item,
               kMinigamePrizes[k].kind == 'q' ? "quest Complete" : "guard set", kMinigamePrizes[k].guard);
        return 1;   // one at a time
    }
    return 0;
}

// ---- TASK-137: another player's mined ores (a deposit or an ore boulder broken in their game; coop.c coop_ore_dropped). Each
// "b o" line is a copy for this pouch, paid once with the game's pouch add and pick-up notice (coop_progress_give), one every
// ORE_GAP_MS so each notice shows, only while no event runs (as the quest rewards). Live only (Saito 2026-12-02: players online
// when it was mined; nothing kept, so nothing twice on a rejoin). A pouch that can't take it (the game's own check): not paid,
// as the player could not have picked it up either.
#define ORE_Q 64
#define ORE_GAP_MS 700
static struct { char name[48]; int n; unsigned long long from; } g_ore[ORE_Q];
static int g_nore;
static uint64_t g_ore_next;
void coop_rewards_ore(const char *item, int n, unsigned long long from) {   // network threads
    plat_mutex_lock(&rl);
    int ok = g_nore < ORE_Q;
    if (ok) snprintf(g_ore[g_nore].name, sizeof g_ore[0].name, "%s", item), g_ore[g_nore].n = n, g_ore[g_nore++].from = from;
    plat_mutex_unlock(&rl);
    if (!ok) rt_log("coop: ores: %s x%d from another player's mining not paid: %d copies are waiting already", item, n, ORE_Q);
}
static void ore_tick(Cpu *c) {
    uint64_t now = plat_now_ms();
    if (now < g_ore_next) return;
    plat_mutex_lock(&rl);
    int have = g_nore > 0;
    char name[48] = "";
    int n = 0;
    unsigned long long from = 0;
    if (have) {
        memcpy(name, g_ore[0].name, sizeof name), n = g_ore[0].n, from = g_ore[0].from;
        memmove(&g_ore[0], &g_ore[1], (size_t)(g_nore - 1) * sizeof g_ore[0]), g_nore--;
    }
    plat_mutex_unlock(&rl);
    if (!have) return;
    if (!pouch_room(c, name, n)) {
        rt_log("coop: ores: %s x%d (another player mined %016llx): no room in the pouch: not paid", name, n, from);
        return;
    }
    coop_progress_give(c, name, n);
    rt_log("coop: ores: %s x%d paid here (another player mined %016llx)", name, n, from);
    g_ore_next = now + ORE_GAP_MS;
}

// TASK-173 (Saito 2026-12-05: rewards lost to a death or load before a save): an item or rupees paid here went into the ledger
// as "paid" at once, but they live only in the save: a load before the next save took them away and the ledger kept them paid
// (never again). Now a payment stays pending until the game saves (fs_save_commit_count moves: the save has it, "paid" is
// written) and a load first (fs_save_load_count moves) puts the line back to unpaid, so it is paid again once the load settled
// (the pay loop runs only while synced and no event runs). Stable points are a shared flag (written back after a reload): as before.
#define RELOAD_PAY_MS 5000
static void pend_poll(uint64_t now) {   // under rl
    uint32_t commits = fs_save_commit_count(), loads = fs_save_load_count();
    for (int i = 0; i < R.nknown; i++) {
        Rew *k = &R.known[i];
        if (!k->pend) continue;
        if (commits != k->commits) {
            k->pend = 0;
            note("paid %08x %c %c %s %08x", k->quest, k->src, k->kind, k->name, k->rid);
        } else if (loads != k->loads) {
            k->pend = 0, k->state = 0, k->retry_at = now + RELOAD_PAY_MS;
            rt_log("coop: quest rewards: quest %08x %s x%d: a save loaded before the game saved it: paid again after the load (TASK-173)",
                   k->quest, k->name, k->n);
        }
    }
}
uint32_t coop_rewards_world_id(void) { return R.world; }   // TASK-173: coop_progress.c's counts are kept per world

void coop_rewards_tick(Cpu *c, int synced) {
    if (!R.on) return;
    plat_mutex_lock(&rl);
    pend_poll(plat_now_ms());
    plat_mutex_unlock(&rl);
    if (synced && !R.ev && plat_now_ms() >= R.next_pay && minigame_prizes_tick(c)) {   // TASK-136
        plat_mutex_lock(&rl);
        R.next_pay = plat_now_ms() + PAY_GAP_MS;   // TASK-135: a give here and a "q" line's are spaced like two lines
        plat_mutex_unlock(&rl);
        return;
    }
    if (synced && !R.ev) ore_tick(c);   // TASK-137 (its own ORE_GAP_MS spacing)
    plat_mutex_lock(&rl);
    event_check();
    uint64_t now = plat_now_ms();
    int pick = -1;
    if (synced && now >= R.next_pay && !R.ev)   // TASK-123: never during an event (it may be this player's own hand-in)
        for (int i = 0; i < R.nknown && pick < 0; i++)
            if ((R.known[i].state == 0 || R.known[i].state == 3) && now >= R.known[i].retry_at) pick = i;
    if (pick < 0) { plat_mutex_unlock(&rl); return; }
    Rew r = R.known[pick];
    int other = in_set(R.other, R.nother, r.quest), own = in_set(R.own, R.nown, r.quest), osp = 0;
    for (int i = 0; r.src != 'a' && i < R.nknown; i++)   // TASK-135: an "a" line has no quest: each piece pays on its own
        osp |= R.known[i].quest == r.quest && (R.known[i].src != r.src || R.known[i].rid != r.rid) && R.known[i].state == 1;
    plat_mutex_unlock(&rl);
    int here = r.src == 'a' ? -2 : coop_progress_quest_state(r.quest);   // coop_progress's lock: not under rl
    int wait = here == 0 && r.kind != '-' && !own;   // TASK-128: its quest is not Complete in this world: held, not paid
    if (here == -2) here = 0;   // no Step_ flag shared for it: only the ledger's "own" says it was finished here
    int st = wait || (here < 0 && r.kind != '-') ? 0 : pay(c, &r, own, here, other, osp);
    plat_mutex_lock(&rl);
    pick = find_known(r.quest, r.src, r.rid, r.kind, r.name);   // TASK-128: a world change may have emptied the lines meanwhile
    if (pick < 0) { plat_mutex_unlock(&rl); return; }
    Rew *k = &R.known[pick];
    if (wait) {
        if (!k->waits) rt_log("coop: quest rewards: quest %08x %s x%d held: the quest is not Complete in this world (looked at again every %d s)",
                              r.quest, r.name, r.n, QUEST_WAIT_MS / 1000);
        k->waits = 1, k->retry_at = now + QUEST_WAIT_MS;
    } else if (st == 0) k->retry_at = now + 2 * PAY_GAP_MS;   // not readable yet: this one later, the others meanwhile
    else if (st == 3) {
        if (k->state != 3) rt_log("coop: quest rewards: quest %08x: no room in the pouch for %s x%d: held, tried again every %d s",
                                  r.quest, r.name, r.n, HOLD_RETRY_MS / 1000);
        k->state = 3, k->retry_at = now + HOLD_RETRY_MS;
    } else {
        k->state = (uint8_t)st;
        if (st == 1 && (r.kind == 'i' || r.kind == 'r')) k->pend = 1, k->commits = fs_save_commit_count(), k->loads = fs_save_load_count();
        else note("%s %08x %c %c %s %08x", st == 1 ? "paid" : "skip", r.quest, r.src, r.kind, r.name, r.rid);
        if (st == 1) R.next_pay = now + PAY_GAP_MS;
    }
    plat_mutex_unlock(&rl);
}
