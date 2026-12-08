// Co-op "never pause": in a co-op session (TOTK_COOP set) neither player's menus stop the world. The game pauses through
// a data table, Default_engine__system__PauseConfig in Pack/Bootup.Nin_NX_NVN.pack.zs (System/CombinationDataTableData):
// one cell per (subsystem row, pause type) with a bool IsPause, applied once when a menu requests its pause type. The
// inventory and map request PreGamePause while opening, then hold GamePause (or GamePauseWithoutEvent), and
// PostGamePause on closing (Sequence/PlusMinusPauseCapture and friends; docs/notes/saito-actor-pause.md on the share).
// romfs.c serves a copy of the pack with the cells of kCells set to false (coop_pause_build), so with a menu open the
// clock, weather, physics, actors and their attacks go on, while Link's own controls stay paused.
//
// The set and why (the share's docs/notes/coop-tests.md tests 36-58, 2026-11-24): the world rows under PreGamePause and
// GamePause (Saito's coop-nopause: clock, physics, actor update, spawning, perception, attention, chemistry,
// reactions) keep the clock running but actors still freeze; Custom_AllowStartScript is the row that stops actors in
// the menu, and Custom_GameBalance the one that keeps an enemy attacking (paused, it stands or walks off; most likely
// the attack permission manager); those two under all four menu types. Every cell is an explicit IsPause true in the
// 1.4.3 table, so each change is the bool's value word in place: no offset moves and the sizes stay as they are.
// TOTK_COOP_MENU_PAUSE=1 keeps the game's own pause in co-op (for comparisons).
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <zstd.h>

#include "cfg.h"
#include "host.h"
#include "input.h"
#include "input_map.h"
#include "platform/platform.h"

#define MEMBER "System/CombinationDataTableData/Default_engine__system__PauseConfig.pp__CombinationDataTableData.bgyml"
#define MAX_RAW (64u << 20)

static const char *const kCells[] = {
    // coop-nopause (Saito's J-004 set): the world goes on
    "Custom_WorldMgr___PreGamePause", "Custom_WorldMgr___GamePause",                     // clock, weather, sky
    "Custom_PhysicsUpdateWorld___PreGamePause", "Custom_PhysicsUpdateWorld___GamePause", // the physics step
    "Custom_ActorCalcDrawExceptPouchActor___PreGamePause",                               // every actor's update
    "Custom_ActorCalcDrawExceptPouchActor___GamePause",                                  //   and draw
    "Custom_ActorRenderingProxy___PreGamePause", "Custom_ActorRenderingProxy___GamePause",
    "Custom_ASGlobalFrame___PreGamePause", "Custom_ASGlobalFrame___GamePause",           // animation frame
    "Custom_TimerMgr___PreGamePause", "Custom_TimerMgr___GamePause",
    "Custom_AutoPlacementMgr___PreGamePause", "Custom_AutoPlacementMgr___GamePause",     // spawning
    "Custom_PerceptionCalc___PreGamePause", "Custom_PerceptionCalc___GamePause",         // enemies see and hear
    "Custom_AttentionSystem___PreGamePause", "Custom_AttentionSystem___GamePause",
    "Custom_Chemical___PreGamePause", "Custom_Chemical___GamePause",                     // fire, electricity, water
    "Reaction___PreGamePause", "Reaction___GamePause",                                   // hit reactions
    // actors move (coop-tests 40-45)
    "Custom_AllowStartScript___PreGamePause", "Custom_AllowStartScript___GamePause",
    "Custom_AllowStartScript___PostGamePause", "Custom_AllowStartScript___GamePauseWithoutEvent",
    // enemies keep attacking (coop-tests 47-55)
    "Custom_GameBalance___PreGamePause", "Custom_GameBalance___GamePause",
    "Custom_GameBalance___PostGamePause", "Custom_GameBalance___GamePauseWithoutEvent",
    // effects go on, the Depths fog among them (TASK-126, coop-tests 246: with a strip open and the scene drawn, the fog
    // and sky were gone until this row ran; its PreGamePause and PostGamePause cells are an explicit false already)
    "Custom_GameEffect___GamePause", "Custom_GameEffect___GamePauseWithoutEvent",
};
enum { NCELLS = sizeof kCells / sizeof *kCells };

static int served;

int coop_pause_wanted(void) {
    const char *c = cfg_get("TOTK_COOP"), *k = cfg_get("TOTK_COOP_MENU_PAUSE");
    return c && (!strncmp(c, "host:", 5) || !strncmp(c, "join:", 5)) && !(k && !strcmp(k, "1"));
}

int coop_pause_served(void) { return served; }

void coop_pause_set_served(void) { served = 1; }

static int u32_at(const uint8_t *p, size_t n, size_t off, uint32_t *v) {
    if (off > n || n - off < 4) return 0;
    memcpy(v, p + off, 4);
    return 1;
}

// The value of key `name` in the BYML dictionary at d: its type byte and the offset of its value word; 0 when absent.
static int dict_find(const uint8_t *p, size_t n, uint32_t keys, uint32_t nkeys, uint32_t d, const char *name,
                     uint8_t *type, size_t *val) {
    uint32_t head;
    if (!u32_at(p, n, d, &head) || (head & 0xff) != 0xc1) return 0;
    size_t len = strlen(name);
    for (uint32_t i = 0; i < head >> 8; i++) {
        uint32_t e, at;
        if (!u32_at(p, n, d + 4 + 8 * (size_t)i, &e) || (e & 0xffffff) >= nkeys ||
            !u32_at(p, n, keys + 4 + 4 * (size_t)(e & 0xffffff), &at) || keys + (size_t)at + len + 1 > n)
            return 0;
        if (memcmp(p + keys + at, name, len + 1)) continue;
        *type = (uint8_t)(e >> 24);
        *val = d + 8 + 8 * (size_t)i;
        return 1;
    }
    return 0;
}

// Research: TOTK_COOP_PAUSE_EXTRA=<Row___Column>[,...] clears those cells too (each must be an explicit true).
static int extra_cells(const char *out[], int max) {
    static char buf[2048];
    const char *e = cfg_get("TOTK_COOP_PAUSE_EXTRA");
    int n = 0;
    if (!e || !*e || strlen(e) >= sizeof buf) return 0;
    strcpy(buf, e);
    for (char *t = strtok(buf, ","); t && n < max; t = strtok(NULL, ",")) out[n++] = t;
    return n;
}

// Research (TASK-026): TOTK_COOP_PAUSE_KEEP=<text>[,...] leaves every kCells cell whose name contains one of the texts
// paused (the game's own value), to find which cleared cell changes a menu's behaviour.
static int kept_cell(const char *cell) {
    static char buf[1024];
    static const char *tok[32];
    static int n = -1;
    if (n < 0) {
        const char *e = cfg_get("TOTK_COOP_PAUSE_KEEP");
        n = 0;
        if (e && *e && strlen(e) < sizeof buf) {
            strcpy(buf, e);
            for (char *t = strtok(buf, ","); t && n < 32; t = strtok(NULL, ",")) tok[n++] = t;
        }
    }
    for (int i = 0; i < n; i++)
        if (strstr(cell, tok[i])) return 1;
    return 0;
}

// kCells' IsPause set to false in the table BYML p[0..n). All or nothing: 1 when every cell was found holding true.
static int clear_cells(uint8_t *p, size_t n) {
    uint32_t keys, root, head;
    if (n < 16 || memcmp(p, "YB", 2) || !u32_at(p, n, 4, &keys) || !u32_at(p, n, 12, &root) ||
        !u32_at(p, n, keys, &head) || (head & 0xff) != 0xc2) {
        rt_log("coop: pause table: not a BYML with a key table");
        return 0;
    }
    uint32_t nkeys = head >> 8, list;
    uint8_t t;
    size_t v, at[NCELLS];
    if (!dict_find(p, n, keys, nkeys, root, "CellList", &t, &v) || t != 0xc1 || !u32_at(p, n, v, &list)) {
        rt_log("coop: pause table: no CellList");
        return 0;
    }
    // Research (TASK-026): TOTK_COOP_PAUSE_LIST=<text> logs every cell whose name contains the text, with its IsPause
    // ("*" every cell): which rows the table has (one only for the player?).
    const char *want = cfg_get("TOTK_COOP_PAUSE_LIST");
    uint32_t lh;
    if (want && *want && u32_at(p, n, list, &lh) && (lh & 0xff) == 0xc1) {
        int shown = 0;
        for (uint32_t i = 0; i < lh >> 8 && shown < 600; i++) {
            uint32_t e, ka, cell, val;
            size_t vat;
            uint8_t vt;
            if (!u32_at(p, n, list + 4 + 8 * (size_t)i, &e) || (e & 0xffffff) >= nkeys ||
                !u32_at(p, n, keys + 4 + 4 * (size_t)(e & 0xffffff), &ka) || keys + (size_t)ka >= n)
                break;
            const char *name = (const char *)p + keys + ka;
            if (strcmp(want, "*") && !strstr(name, want)) continue;
            int has = u32_at(p, n, list + 8 + 8 * (size_t)i, &cell) && dict_find(p, n, keys, nkeys, cell, "IsPause", &vt, &vat) &&
                      u32_at(p, n, vat, &val);
            rt_log("coop: pause cell %s: IsPause %s", name, has ? (val ? "true" : "false") : "(not set)");
            shown++;
        }
    }
    const char *cells[NCELLS + 64];
    size_t at2[NCELLS + 64];
    int total = 0, kept = 0;
    for (int i = 0; i < NCELLS; i++)
        if (kept_cell(kCells[i])) kept++, rt_log("coop: pause table: %s kept paused (TOTK_COOP_PAUSE_KEEP)", kCells[i]);
        else cells[total++] = kCells[i];
    int base_n = total;
    total += extra_cells(cells + total, 64);
    for (int i = 0; i < total; i++) {
        uint32_t cell, val;
        if (!dict_find(p, n, keys, nkeys, list, cells[i], &t, &v) || t != 0xc1 || !u32_at(p, n, v, &cell)) {
            rt_log("coop: pause table: no cell %s", cells[i]);
            return 0;
        }
        if (!dict_find(p, n, keys, nkeys, cell, "IsPause", &t, &at2[i]) || t != 0xd0 || !u32_at(p, n, at2[i], &val) ||
            val != 1) {
            rt_log("coop: pause table: %s is not an explicit IsPause true (another game version?)", cells[i]);
            return 0;
        }
    }
    for (int i = 0; i < total; i++) memset(p + at2[i], 0, 4);
    // Research (TASK-026): TOTK_COOP_PAUSE_SHARE=<cell>=<from cell>[,...] points <cell>'s entry in CellList at <from cell>'s
    // dictionary (an offset in place: no size change), so a cell the game leaves unset gets that cell's values: e.g.
    // Custom_Player___GamePause=Custom_Player___SceneBeginning pauses Link himself in menus while the world goes on.
    const char *sh = cfg_get("TOTK_COOP_PAUSE_SHARE");
    static char sbuf[1024];
    if (sh && *sh && strlen(sh) < sizeof sbuf) {
        strcpy(sbuf, sh);
        for (char *tk = strtok(sbuf, ","); tk; tk = strtok(NULL, ",")) {
            char *eq = strchr(tk, '=');
            size_t to_at, from_at;
            uint8_t t1, t2;
            uint32_t from_cell;
            if (!eq) continue;
            *eq = 0;
            if (dict_find(p, n, keys, nkeys, list, tk, &t1, &to_at) && t1 == 0xc1 &&
                dict_find(p, n, keys, nkeys, list, eq + 1, &t2, &from_at) && t2 == 0xc1 && u32_at(p, n, from_at, &from_cell)) {
                memcpy(p + to_at, &from_cell, 4);
                rt_log("coop: pause table: %s now shares %s's values (TOTK_COOP_PAUSE_SHARE)", tk, eq + 1);
            } else
                rt_log("coop: pause table: TOTK_COOP_PAUSE_SHARE %s=%s: not both cells found", tk, eq + 1);
        }
    }
    if (total > base_n) rt_log("coop: pause table: %d extra cells cleared (TOTK_COOP_PAUSE_EXTRA)", total - base_n);
    if (kept) rt_log("coop: pause table: %d of the %d cells kept paused", kept, NCELLS);
    (void)at;
    return 1;
}

int coop_pause_build(const void *in, size_t n, const void *zsdic, size_t zsdic_n, void **out, size_t *out_n) {
    *out = NULL;
    if (!coop_pause_wanted()) return 0;
    int ok = 0;
    uint8_t *dics = NULL, *raw = NULL;
    ZSTD_DDict *dd = NULL;
    ZSTD_CDict *cd = NULL;
    void *z = NULL;
    // The dictionaries: Pack/ZsDic.pack.zs is a SARC compressed without one (as camera_speed.c cam_pack_build).
    unsigned long long dn = ZSTD_getFrameContentSize(zsdic, zsdic_n);
    size_t dic_at, dic_n;
    if (dn == ZSTD_CONTENTSIZE_UNKNOWN || dn == ZSTD_CONTENTSIZE_ERROR || dn > MAX_RAW || !(dics = malloc((size_t)dn)) ||
        ZSTD_decompress(dics, (size_t)dn, zsdic, zsdic_n) != dn ||
        !sarc_member(dics, (size_t)dn, "pack.zsdic", &dic_at, &dic_n)) {
        rt_log("coop: no pack.zsdic in Pack/ZsDic.pack.zs; menus pause the world as usual");
        goto done;
    }
    unsigned long long rn = ZSTD_getFrameContentSize(in, n);
    unsigned id = ZSTD_getDictID_fromFrame(in, n);
    dd = ZSTD_createDDict(dics + dic_at, dic_n);
    if (!dd || id != ZSTD_getDictID_fromDDict(dd) || rn == ZSTD_CONTENTSIZE_UNKNOWN ||
        rn == ZSTD_CONTENTSIZE_ERROR || rn > MAX_RAW || !(raw = malloc((size_t)rn))) {
        rt_log("coop: Pack/Bootup.Nin_NX_NVN.pack.zs is not a pack.zsdic frame with a size; menus pause the world as usual");
        goto done;
    }
    ZSTD_DCtx *dctx = ZSTD_createDCtx();
    size_t got = dctx ? ZSTD_decompress_usingDDict(dctx, raw, (size_t)rn, in, n, dd) : 0;
    ZSTD_freeDCtx(dctx);
    size_t at, size;
    if (ZSTD_isError(got) || got != rn || !sarc_member(raw, (size_t)rn, MEMBER, &at, &size) ||
        !clear_cells(raw + at, size)) {
        rt_log("coop: the pause table is not as expected; menus pause the world as usual");
        goto done;
    }
    cd = ZSTD_createCDict(dics + dic_at, dic_n, 9);
    size_t cap = ZSTD_compressBound((size_t)rn), zn = 0;
    ZSTD_CCtx *cctx = cd ? ZSTD_createCCtx() : NULL;
    if (cctx && (z = malloc(cap))) zn = ZSTD_compress_usingCDict(cctx, z, cap, raw, (size_t)rn, cd);
    ZSTD_freeCCtx(cctx);
    if (!z || !zn || ZSTD_isError(zn)) goto done;
    *out = z;
    *out_n = zn;
    z = NULL;
    ok = 1;
    rt_log("coop: menus don't pause the world (%d pause-table cells cleared; TOTK_COOP_MENU_PAUSE=1 keeps the pause)",
           NCELLS);
done:
    free(z);
    free(raw);
    free(dics);
    ZSTD_freeDDict(dd);
    ZSTD_freeCDict(cd);
    return ok;
}

// ---- Link keeps the buttons he held while a menu pauses his controller (TASK-126; replaces TASK-040's quick-list pause)
// The pause manager is the object at [main+0x3add388]. Per pause type it keeps a 32-byte entry (the array at [pm+0x8], u32
// count at pm+0x0): the type's murmur3 hash at +0x8, its row mask as u32 words from +0xc (one bit per table row) and its
// request count at +0x1c. The live state, a bitset at pm+0x30, is the OR of the masks of the requested types; a row's bit is
// found through an open-addressing table (row hashes u32 at [pm+0x10], bit numbers u8 at [pm+0x18], size u32 at pm+0x24,
// start at hash % size), as f_70004400b0 does for Custom_SkipDamageCalc.
// The controller getter main+0x37ccc0(mgr [main+0x3ad8b30], index, name) hashes "Custom_Controller_" + name and, while that
// row's bit is set, returns the empty dummy pad [mgr+0xc0] in place of the real one [mgr+0xa0] (0x37cee8 -> 0x37cf4c).
// Link's input node main+0xf23d70 reads the "Player" pad (0xf23e14) every frame and writes the buttons his actor reads:
// PlayerVirtualKey (pressed) at [[node+0x28]], PlayerVirtualKeyHold at [[node+0x38]] (main+0xf24028 `str x21, [x8]`),
// PlayerVirtualKeyRelease at [[node+0x48]]. The menus' pause types pause Custom_Controller_Player; in the plain game they
// pause Link's update too, so he never sees it. In co-op his update runs (kCells clear Custom_ActorCalcDrawExceptPouchActor),
// so with a strip open he read Hold = 0: R let go, the weapon thrown instead of the picked material (TASK-026, coop-tests
// 165; the bow's fuse list fires the same way). TASK-040 paused every actor again while R/ZR was held; Saito 2026-12-01: no
// strip pauses. Now, at the Hold store: while the controller row is paused only by the four menu pause types, Link keeps
// the Hold he had (without the D-pad, which opens the strips), Pressed and Release stay 0 (nothing new reaches him) and the
// sticks are the dummy's neutral ones; once the menu closes the node reads the real pad again (R let go -> the picked
// material is thrown, as in the plain game). A pause from any other type (events, scene start, game over) keeps the
// game's zeros. Fable static read 2026-12-02 (scratch fable2), sites checked by Saito's Claude.
enum {
    PM_SLOT = 0x3add388,                           // main+: the pause manager's pointer (f_70009a8a7c's first load)
    PM_NTYPES = 0x0, PM_TYPES = 0x8,               // u32 count, pointer to the type entries
    PM_ROW_HASH = 0x10, PM_ROW_BIT = 0x18, PM_ROW_SIZE = 0x24,   // the row lookup table (f_70004400b0)
    PM_STATE = 0x30,                               // the live state bitset
    PT_BYTES = 32, PT_HASH = 0x8, PT_MASK = 0xc, PT_COUNT = 0x1c,   // a type entry
    PM_MAX_TYPES = 64, PM_MAX_ROWS = 4096, PM_MAX_BIT = 127,     // sanity bounds (1.4.3: 22 types, 174 slots, 87 rows)
};
#define MAIN_BASE 0x7000000000ull
#define HASH_CTRL_PLAYER 0x53920242u      // murmur3("Custom_Controller_Player")
#define HOLD_DPAD 0xf40000ull             // the node's Hold bits for its inputs 8-11 (0x100000, 0x240000, 0x400000, 0x800000): the D-pad
static const uint32_t kMenuTypes[] = {
    0xb584333eu, 0xba597383u, 0x90ddf88bu, 0x9310c8edu,   // PreGamePause, GamePause, PostGamePause, GamePauseWithoutEvent
};

static int pm_read(uint64_t a, void *out, size_t n) { return a && plat_mem_read(a, out, n); }

// The row's bit number in the pause manager, -1 when not (yet) there
static int pm_row_bit(uint64_t pm, uint32_t hash) {
    uint64_t hashes = 0, bits = 0;
    uint32_t size = 0;
    if (!pm_read(pm + PM_ROW_HASH, &hashes, 8) || !pm_read(pm + PM_ROW_BIT, &bits, 8) || !pm_read(pm + PM_ROW_SIZE, &size, 4) ||
        !hashes || !bits || !size || size > PM_MAX_ROWS)
        return -1;
    for (uint32_t k = 0, slot = hash % size; k < size; k++, slot = (slot + 1) % size) {
        uint32_t h = 0;
        uint8_t b = 0;
        if (!pm_read(hashes + 4ull * slot, &h, 4)) return -1;
        if (!h) return -1;
        if (h == hash) return pm_read(bits + slot, &b, 1) && b <= PM_MAX_BIT ? b : -1;
    }
    return -1;
}

// 1: Link's controller row is paused now, and only by menu pause types
static int player_ctrl_menu_paused(void) {
    static int bit = -1;
    uint64_t pm = 0, types = 0;
    uint32_t ntypes = 0, state = 0;
    if (!pm_read(MAIN_BASE + PM_SLOT, &pm, 8) || !pm || !pm_read(pm + PM_NTYPES, &ntypes, 4) || !pm_read(pm + PM_TYPES, &types, 8) ||
        !ntypes || ntypes > PM_MAX_TYPES || !types)
        return 0;
    if (bit < 0 && (bit = pm_row_bit(pm, HASH_CTRL_PLAYER)) >= 0)
        rt_log("coop: menus: Custom_Controller_Player is pause bit %d (Link keeps his held buttons in menus)", bit);
    if (bit < 0) return 0;
    uint32_t m = 1u << (bit % 32), word = 4u * (uint32_t)(bit / 32);
    if (!pm_read(pm + PM_STATE + word, &state, 4) || !(state & m)) return 0;
    int menu = 0;
    for (uint32_t k = 0; k < ntypes; k++) {
        uint64_t e = types + (uint64_t)k * PT_BYTES;
        uint32_t h = 0, mask = 0, count = 0;
        if (!pm_read(e + PT_HASH, &h, 4) || !pm_read(e + PT_COUNT, &count, 4) || !pm_read(e + PT_MASK + word, &mask, 4)) return 0;
        if (!count || !(mask & m)) continue;
        int is_menu = 0;
        for (size_t i = 0; i < sizeof kMenuTypes / sizeof *kMenuTypes; i++) is_menu |= h == kMenuTypes[i];
        if (!is_menu) return 0;   // an event, a scene start...: the game's own zeros
        menu = 1;
    }
    return menu;
}

// main+0xf24028 `str x21, [x8]` in Link's input node 0xf23d70: x21 = this frame's Hold, x8 = where it goes
#define GUEST_CAN_THROW_MATERIAL 0x7001d025e0ull   // main+0x1d025e0(actor): can Link throw a material from his ThrowBox now
static int hold_on(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = cfg_get("TOTK_COOP_MENU_HOLD");
        on = served && !(e && *e == '0');
        if (served && !on) rt_log("coop: menus: Link's buttons drop in menus (TOTK_COOP_MENU_HOLD=0)");
    }
    return on;
}

void coop_pause_player_hold(Cpu *c) {
    static int said;
    uint64_t *dst = (uint64_t *)(uintptr_t)c->x[8], v = c->x[21];
    if (hold_on() && player_ctrl_menu_paused()) {
        uint64_t keep = *dst & ~HOLD_DPAD;
        if (keep != v && said++ < 20) rt_log("coop: menus: Link keeps his held buttons %#llx (the paused pad has %#llx)",
                                             (unsigned long long)keep, (unsigned long long)v);
        v = keep;
    }
    *dst = v;
}

// ---- Link doesn't take up a strip's material while the strip is open (TASK-146; Fable static read coop/re/task146-throw,
// sites checked by Saito's Claude 2026-12-02)
// R + D-pad up opens the material strip (the UI's own pad read, Sequence MaterialShortcut). Each cursor move asks the pouch
// for that material (0x20af468: pouch+0x1e5c/0x1e60, request bit pouch+0x1e64), and the pouch update (0x899a64 -> 0x1b60858)
// makes it in Link's ThrowBox, replacing the last one; the strip closes on R let go after WaitEquip saw it finished. Link's
// SelectorPlayerSubSchedulerThrowWeapon asks main+0x1d025e0(actor) "can he throw a material": no while the latch bit 8 of
// [P+0x28] is set (P = [[actor+0x228]+0x3a8]), else Hold bit 12 (R) and a ready ThrowBox item. Yes -> ExecutePlayerThrowMaterial,
// which needs the item ready every frame (0x4b46a4, stricter), else ends Failed; its exit (0x24143cc) sets the latch, and only
// the player update clears it, when Hold bit 12 is 0 (0x4c6fa8). In the plain game a menu pause stops Link's update, so he first
// asks after the strip closed, with the finished item. In co-op his update runs and the Hold hook above keeps R: he asked every
// frame of the strip, entered ThrowMaterial on a half-made item, failed, and the latch (R still held) kept him in ThrowWeapon:
// R let go threw the weapon, no ThrowBox let-go at all (TASK-141 pair run log, t141-a-h). TASK-040's actor pause had hidden it.
// So at the three calls of 0x1d025e0 (0x278e2c4, 0x278fcf4, 0x278fde0): while only menu pause types pause Link's controller,
// the answer is "no", as the frozen game would never have asked; otherwise the game's function runs.
void coop_pause_can_throw_material(Cpu *c) {
    static int said;
    if (hold_on() && player_ctrl_menu_paused()) {
        if (!said++) rt_log("coop: menus: Link waits for the strip to close before taking up its material");
        c->x[0] = 0;
        return;
    }
    c->pc = GUEST_CAN_THROW_MATERIAL;
    rt_dispatch(c);
}

// Two more things Link's update does during an open strip that the frozen Link of the plain game never does (Fable second read,
// coop/re/task146-throw REPORT.md part 2; hands-on t146-a: with the gate above alone the picked material never reached his hand):
// (1) The player update 0x4c2bbc tidies a made-but-unused ThrowBox every frame (0x4c75f8..0x4c76cc -> 0x4c8d18): it asks the pouch
//     to settle the box (pouch+0x1e64 |= 4, `orr w10, w10, #4` at 0x4c8d2c); the pouch's handler 0x899bd8 then deletes the box's
//     content (0x1b57e14) and clears the throw lists and requests (0x209c838). So each pick was made and taken away again while
//     the strip was open. While the menu pause holds Link's controller the request isn't added (w10 unchanged); the UI's own
//     setters of that bit (0x2126804, 0x2127fc4, 0x2182208) are untouched.
// (2) 0x45b178(P), called at 0x446040, turns the strip's GameData bools into Link's input bits and clears them: 0x16fe5c99 "a
//     material picked" -> P+0xb00 bit 22 (the second "yes" of 0x1d025e0), 0x2f03cd3e -> bit 21 (ZR + up: attach), 0xf50e990f ->
//     bit 23. During the strip those were used up on frames where Link must not act. While the menu pause holds his controller
//     the call waits, so the bools reach him on his first frame after it, as in the plain game.
void coop_pause_throwbox_tidy(Cpu *c) {   // replaces `orr w10, w10, #4` at main+0x4c8d2c (x8 the pouch, x9 0x1e64 stay)
    static int held;
    if (hold_on() && player_ctrl_menu_paused()) {
        if (held++ < 5) rt_log("coop: menus: Link's ThrowBox tidy request held back during the strip (%d)", held);
        return;
    }
    c->x[10] = (uint32_t)(c->x[10] | 4);
}

#define GUEST_STRIP_SIGNALS 0x700045b178ull   // main+0x45b178(P): the strip's GameData bools -> Link's input bits 21..23
void coop_pause_strip_signals(Cpu *c) {   // main+0x446040 `bl 0x45b178`
    static int said;
    if (hold_on() && player_ctrl_menu_paused()) {
        if (!said++) rt_log("coop: menus: the strip's signals wait for Link until the menu pause ends");
        return;
    }
    c->pc = GUEST_STRIP_SIGNALS;
    rt_dispatch(c);
}

// ---- Quick-select strips keep the picture live (TASK-126; Saito 2026-12-01: "whenever the game world isn't paused, the view
// isn't either")
// A strip (weapon, shield, bow, R/ZR material lists, the L ability wheel) opens through Sequence/ShortCutPauseOn: it opens
// ShortCutBG_00, captures the screen into it (SeqOneShotRequestCaptureShortCutBG) and switches the scene layer off:
// node 3 SeqOneShotSetLayerVisible(LayerTag = murmur3 "Main" 0x1b6ce343, IsVisible = false), execute main+0x1ffbe64
// clears bit 0 of the layer's u16 at +0x88, and the renderer's layer loop (main+0xd28b4, test at 0xd40a0) draws a layer
// only with bits 0 and 1 set. A strip-to-strip change (ShortcutToShortcut node 82) hides it again; the strips' closing
// sequences set it back. Behind the strip the game then shows ShortCutBG_00's two full-screen pictures of its capture
// panes (P_CaptureClearBG_00 of C_CaptureClearBG_00, P_CaptureBG_00 of the blurred C_CaptureBG_00): a still taken once.
// Measured (coop-tests 246, TOTK_SHOTS frame differences): the picture under a strip is still with the pause table fully
// cleared, and with the capture flag call skipped; the world goes on.
// So in a session: (1) the two sequences are served with that node's IsVisible true (coop_strip_build), so the scene keeps
// being drawn; (2) while ShortCutBG_00 is open its capture panes are refreshed every frame: the screen's request byte
// +0x175 bit 1, which the base screen update main+0x1fb280 turns into a capture refresh at 0x1fb754 -> 0x1fb8b8
// (0x2f13c0 marks every capture pane of the layout dirty) and clears. The background is the game's own blurred picture of
// the live scene. TOTK_COOP_STRIP_LIVE=0 keeps the game's still (for comparisons).
#define LAYER_MAIN 0x1b6ce343u   // murmur3("Main"), the scene layer's tag
#define STRIP_BG "ShortCutBG_00"
#define SCR_REQUEST_AT 0x175     // eui screen: request byte (menu_cursor.c SCR_REQUEST)
#define SCR_REFRESH_CAPTURE 0x02 // its bit for "capture the panes again" (main+0x1fb754)

static int strip_live = -1, strip_served;

int coop_strip_wanted(void) {
    if (strip_live < 0) {
        const char *v = cfg_get("TOTK_COOP_STRIP_LIVE");
        strip_live = coop_pause_wanted() && !(v && *v == '0');
    }
    return strip_live;
}

void coop_strip_set_served(void) { strip_served = 1; }

static uint32_t ainb_u32(const uint8_t *p, size_t n, size_t off, int *ok) {
    uint32_t v = 0;
    if (!u32_at(p, n, off, &v)) *ok = 0;
    return v;
}
static const char *ainb_str(const uint8_t *p, size_t n, uint32_t pool, uint32_t off) {
    size_t at = (size_t)pool + off;
    if (at >= n || !memchr(p + at, 0, n - at)) return "";
    return (const char *)p + at;
}

// Sequence AINB p[0..n) (version 0x407 layout, read as Sequence/*.module.ainb in 1.4.3): every SeqOneShotSetLayerVisible
// node whose int input LayerTag is the scene layer and whose bool input IsVisible is false gets IsVisible true, in place
// (the input value words; no size change). Header: string pool at +0x24, command count +0x0c, node count +0x10, the
// input-parameter tables at +0x34 (u32 offsets per type, int = 0 and bool = 2); nodes of 0x3c bytes after the commands
// (0x74 + 0x18 each): name +0x08, body +0x14; in the body the inputs per type at +0x30 + 16 * type (first index, count);
// an input entry is 16 bytes: name, source node/param, flags, value at +12. Returns how many nodes were changed.
static int strip_layer_visible(uint8_t *p, size_t n) {
    int ok = 1, changed = 0;
    if (n < 0x74 || memcmp(p, "AIB ", 4)) return 0;
    uint32_t pool = ainb_u32(p, n, 0x24, &ok), ncmd = ainb_u32(p, n, 0x0c, &ok), nnode = ainb_u32(p, n, 0x10, &ok);
    uint32_t io = ainb_u32(p, n, 0x34, &ok);
    if (!ok || pool >= n || ncmd > 64 || nnode > 4096) return 0;
    uint32_t int_tab = ainb_u32(p, n, io, &ok), bool_tab = ainb_u32(p, n, io + 8, &ok);
    for (uint32_t i = 0; ok && i < nnode; i++) {
        size_t node = 0x74 + 0x18ull * ncmd + 0x3cull * i;
        if (strcmp(ainb_str(p, n, pool, ainb_u32(p, n, node + 8, &ok)), "SeqOneShotSetLayerVisible")) continue;
        uint32_t body = ainb_u32(p, n, node + 0x14, &ok);
        size_t tag_at = 0, vis_at = 0;
        for (int t = 0; t < 2; t++) {   // int inputs, then bool inputs
            uint32_t first = ainb_u32(p, n, body + 0x30 + 16u * t, &ok), cnt = ainb_u32(p, n, body + 0x34 + 16u * t, &ok);
            for (uint32_t k = 0; ok && k < cnt && k < 16; k++) {
                size_t e = (size_t)(t ? bool_tab : int_tab) + 16ull * (first + k);
                const char *nm = ainb_str(p, n, pool, ainb_u32(p, n, e, &ok));
                if (t == 0 && !strcmp(nm, "LayerTag")) tag_at = e + 12;
                if (t == 1 && !strcmp(nm, "IsVisible")) vis_at = e + 12;
            }
        }
        if (!ok || !tag_at || !vis_at || ainb_u32(p, n, tag_at, &ok) != LAYER_MAIN || ainb_u32(p, n, vis_at, &ok) != 0) continue;
        uint32_t one = 1;
        memcpy(p + vis_at, &one, 4);
        changed++;
    }
    return ok ? changed : 0;
}

int coop_strip_build(const char *rel, const void *in, size_t n, void **out, size_t *out_n) {
    *out = NULL;
    if (!coop_strip_wanted()) return 0;
    uint8_t *p = malloc(n);
    if (!p) return 0;
    memcpy(p, in, n);
    int k = strip_layer_visible(p, n);
    if (k != 1) {   // each of the strips' sequences has exactly one such node in 1.4.3
        rt_log("coop: live picture: %s has %d scene-layer hide nodes, not 1; the game's file is kept (a still under it)", rel, k);
        free(p);
        return 0;
    }
    *out = p;
    *out_n = n;
    return 1;
}

// TASK-145: the full-screen menus. The +/- pause menus (inventory, map, album, compendium, Adventure Log, the System tab)
// open through Sequence/PlusMinusPauseCapture, whose node 1 hides the scene layer like the strips' (and node 2,
// ExecuteOneShotRequestGameScreenCapture, takes the still); their background is PauseMenuBG_00, a full-screen picture of
// its capture pane C_Capture_00. Options and the save list (System tab) hide it again from their own sequences (Option,
// Option.140 node 36, LoadList node 38) and open over PauseMenuBG_00 (their own capture panes are only header and footer
// strips). All are served with the hide node's IsVisible true (romfs.c coop_strip_overlay, the "menus" group) and
// PauseMenuBG_00's capture is refreshed every frame like ShortCutBG_00's. The message log (MessageLog_01, a full-screen
// capture C_Capture_00) keeps the game's still picture: its update (main+0x2161cc0) tests the request byte +0x175 bit 1 before
// its whole state machine (0x2161d84 `tbnz w8, #1` skips states 1 opening and 3 closing), so a bit held every frame kept the log
// from ever closing (TASK-178, players' report "Opening conversation logs will get you stuck on the log screen").
// A live picture behind it would need its hide call 0x2161dec hooked and the bit set only in state 2 (Fable fable-talklog).
static int menu_served;
void coop_menu_set_served(void) { menu_served = 1; }

static void refresh_bg(const char *layout, uint64_t *cache, int *said) {
    uint64_t scr = menu_ui_screen(layout, cache);
    if (!scr) return;
    __atomic_fetch_or((uint8_t *)(uintptr_t)(scr + SCR_REQUEST_AT), (uint8_t)SCR_REFRESH_CAPTURE, __ATOMIC_SEQ_CST);
    if (!(*said)++) rt_log("coop: live picture: %s open, its capture refreshed every frame", layout);
}

void coop_strip_frame(void) {
    static uint64_t c_strip, c_menu;
    static int s_strip, s_menu;
    if (strip_served) refresh_bg(STRIP_BG, &c_strip, &s_strip);
    if (menu_served) refresh_bg("PauseMenuBG_00", &c_menu, &s_menu);
}
