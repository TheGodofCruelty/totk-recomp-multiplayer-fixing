// The game draws a chosen story character as the player (PROP-007 / TASK-064). 1.4.3 only.
//
// What the player chose (coop_character: zelda, zelda_dress, riju, tulin, purah; F1 > Game modifications, single
// player and co-op alike) is drawn by the game itself, in every pass and both VR eyes, with the game's own lighting,
// shadows and animation, by three mechanisms of the game's own:
// 1. The model. tools/char_model.py builds each character's model at install time from the player's own game files
//    (<profile>/characters/<id>.bfres.mc): her model with Link's skeleton bones she lacks appended (his player code,
//    physics and helper bones look them up by name) and the model inside renamed Link_RaulSkin. When the game opens
//    Model/Link.Link_RaulSkin.bfres.mc, romfs.c serves the chosen character's file in its place (char_model_open).
// 2. Animation retargeting. Player.pack's AnimationParam gets IsRetarget / RetargetModel Skeleton on its skeletal
//    animation projects (char_model_player_pack, the member from tools/char_model.py), as NPCs have: Link's animations
//    keep the model's own bone lengths (her eyes stay in her head, her feet on the ground). Link with the flags is
//    unchanged (seen in game), so the member goes in whenever the character files are there.
// 3. Link's clothing. Each armour piece he wears (head, upper, lower) and his two base clothing layers
//    (Armor_Default_Extra_00/01) is an actor of its own, bound to the player's skeleton by bone name, so it is drawn on
//    the character too. While a character is drawn, char_model_tick switches each of them off with the game's own model
//    visibility setter (main+0x1b87b50(model component, visible), as its head-armour event path 0x4597fc does) every
//    frame: a newly equipped piece is a new actor, visible until then.
//
// 4. Head pieces' hide groups. Each head piece hides groups of the player model's materials by name (Player.pack's
//    EquipmentUserParam HiddenMaterialGroupList: G_Head hair, G_Head_All eyes/eyelashes/face, G_Earring, ...). Link's
//    model lacks the materials his own hair and masks are meant to leave alone, a character's has them, so hats made Zelda
//    bald and masks took Riju's eyes (2026-11-30). While a character is drawn, Player.pack's EquipmentUserParam comes from
//    tools/char_model.py with every listed material renamed <name>_Link: the groups are found and hide nothing.
//
// The choice is taken once, at start (chosen_at_start): the game loads the player's model file once a session and keeps
// it (a load of the save reuses it; pointing the actor table's Player record at another model name mid-session left the
// player without a body, 2026-11-27), so a new choice applies when the game is started again (a notice says so). The
// inventory's figure (PauseMenuPlayer) is made from the same file. In co-op the others draw this player as a figure of
// the character this session started with (coop_player.c my_char), and this player's pose goes to them in Link's palette
// layout (char_model_palm, player_read.c).
//
// Not yet: the characters' cloth (hair, feathers, dresses move rigidly with their bones).
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zstd.h>

#include "cfg.h"
#include "char_model.h"
#include "host.h"
#include "coop_game.h"
#include "restbl.h"
#include "ui/menu.h"
#include "ui_text.h"

#define MOD_MAIN_BASE 0x7000000000ull
#define SET_VISIBLE 0x1b87b50ull     // (model component, bool): its visibility (+0x9c) and the dirty bit 0x100000 (+0xac)
#define COMPONENTS 0x228             // actor: its component table
#define C_EQUIP 0x230                //   the EquipmentUser (main+0xcbffa0)
#define C_MODEL 0x280                //   the model component (main+0x4597fc)
#define EU_LINKS 0xe0                // EquipmentUser: its equipment slots, 0x18 bytes each: +8 actor holder, +0x10 id
#define EU_SLOTS 12                  //   (0..2 head/upper/lower, 7/8 the base clothing layers; weapons, the Purah Pad,
                                     //   the arm and the battery in the others: only Armor_* actors are switched off)
#define MODEL_VISIBLE 0x9c
#define LINK_MODEL "Model/Link.Link_RaulSkin.bfres.mc"
#define LINK_KEY "Model/Link.Link_RaulSkin.bfres"
#define ANIM_MEMBER "Component/AnimationParam/Player.engine__component__AnimationParam.bgyml"
#define EQUIP_MEMBER "Component/EquipmentUserParam/Player.game__component__EquipmentUserParam.bgyml"
#define MAX_RAW (64u << 20)

enum { MAX_CHARS = 16 };
static struct { char id[32], own[96]; uint64_t total, own_total; } chars[MAX_CHARS];
static int nchars;
// Player.pack's members replaced by files of the characters' folder (tools/char_model.py): the retargeting AnimationParam
// whenever character files are there, the EquipmentUserParam whose hide groups name no real material only for a session
// that draws a character (head pieces hide the player model's materials by group: masks took Riju's eyes, hats her hair)
enum { MEMBERS = 2 };
static struct { const char *name, *file; size_t old_n, new_n; } members[MEMBERS] = {
    {ANIM_MEMBER, "Player.AnimationParam.bgyml"},
    {EQUIP_MEMBER, "Player.EquipmentUserParam.bgyml"},
};
static size_t pack_old, pack_new;    // Player.pack unpacked, before and after (its own entry grows too)
static int drawn_k = -1;             // the character this session draws (chars[]), -1 Link
static CharPalm palm_buf;
static const CharPalm *palm;         // its palette map, NULL for Link or without one

// The characters' folder: <profile>/characters, else the install's own profile's (<romfs>/../profile/characters, where the
// setup writes it) when another profile folder is in use (the co-op launcher's), as link_figure.c finds its files
static char chars_dir[1100];

static void dir_of(char *out, size_t cap, const char *leaf) {
    snprintf(out, cap, "%s%s%s", chars_dir, leaf ? "/" : "", leaf ? leaf : "");
}

// The setting's character among the installed ones (chars[] index), -1 for Link or one without a file
static int chosen(void) {
    const char *v = cfg_value("TOTK_COOP_CHARACTER");
    for (int k = 0; k < nchars; k++)
        if (v && !strcmp(v, chars[k].id)) return k;
    return -1;
}

// Its palette map (co-op): without it the others' figure of this player is posed by animation alone
static const CharPalm *palm_load(const char *id) {
    char leaf[64], path[1200];
    snprintf(leaf, sizeof leaf, "%s.palm", id);
    dir_of(path, sizeof path, leaf);
    uint64_t n = 0;
    uint8_t *d = plat_file_read(path, &n);
    uint32_t ln = 0, hn = 0;
    CharPalm *pm = NULL;
    if (d && n >= 16) memcpy(&ln, d + 8, 4), memcpy(&hn, d + 12, 4);
    if (d && !memcmp(d, "CPAL", 4) && ln && ln <= CHAR_PALM_MAX && hn && hn <= 512 && n == 16 + (uint64_t)ln * 52) {
        pm = &palm_buf;
        pm->link_n = (int)ln, pm->her_n = (int)hn;
        for (uint32_t k = 0; k < ln && pm; k++) {
            memcpy(&pm->e[k], d + 16 + k * 52, 4);
            memcpy(pm->c[k], d + 20 + k * 52, 48);
            if (pm->e[k] < 0 || pm->e[k] >= (int32_t)hn) pm = NULL;
        }
    }
    if (!pm) rt_log("character models: %s is missing or not a palette map; friends see %s posed by animation only", path, id);
    free(d);
    return pm;
}

int char_model_init(void) {
    if (!RT_V143) return 0;
    char path[1200];
    uint64_t n = 0;
    char *t = NULL;
    for (int k = 0; k < 2 && !t; k++) {
        if (k && !rt_config()->romfs) break;
        if (k) snprintf(chars_dir, sizeof chars_dir, "%s/../profile/characters", rt_config()->romfs);
        else snprintf(chars_dir, sizeof chars_dir, "%s/characters", rt_config()->profile);
        dir_of(path, sizeof path, "characters.txt");
        t = (char *)plat_file_read(path, &n);
    }
    if (!t) return 0;
    char *s = t, *e = t + n;
    while (s < e) {
        char *nl = memchr(s, '\n', (size_t)(e - s));
        if (!nl) nl = e;
        char id[32], own[96] = "", line[256];
        unsigned long long total, own_total = 0;
        size_t len = (size_t)(nl - s) < sizeof line - 1 ? (size_t)(nl - s) : sizeof line - 1;
        memcpy(line, s, len), line[len] = 0;
        if (sscanf(line, "%31[a-z0-9_]\t%llu\t%95[A-Za-z0-9_.]\t%llu", id, &total, own, &own_total) == 4 &&
            nchars < MAX_CHARS) {
            snprintf(chars[nchars].id, sizeof chars[nchars].id, "%s", id);
            snprintf(chars[nchars].own, sizeof chars[nchars].own, "%s", own);
            chars[nchars].total = total, chars[nchars++].own_total = own_total;
        }
        s = nl + 1;
    }
    free(t);
    // This session's character: the setting now, if her model file is there
    drawn_k = chosen();
    if (drawn_k >= 0) {
        char leaf[64];
        snprintf(leaf, sizeof leaf, "%s.bfres.mc", chars[drawn_k].id);
        dir_of(path, sizeof path, leaf);
        if (plat_fs_kind(path) != PLAT_FS_FILE) rt_log("character models: %s is missing; Link is drawn", path), drawn_k = -1;
    }
    if (drawn_k >= 0) palm = palm_load(chars[drawn_k].id);
    rt_log("character models: %d in %s; this session draws %s as the player", nchars, chars_dir,
           drawn_k >= 0 ? chars[drawn_k].id : "Link");
    return nchars > 0;
}

int char_model_open(const char *rel, PlatFile **f, uint64_t *size) {
    if (drawn_k < 0 || strcmp(rel, LINK_MODEL)) return 0;
    char leaf[64], path[1200];
    snprintf(leaf, sizeof leaf, "%s.bfres.mc", chars[drawn_k].id);
    dir_of(path, sizeof path, leaf);
    PlatFileId fid;
    PlatFile *o = plat_file_open(path);
    if (o && !plat_file_id(o, &fid)) plat_file_close(o), o = NULL;
    if (!o) {
        rt_log("character models: %s could not be opened; Link is drawn", path);
        return 0;
    }
    *f = o;
    *size = fid.size;
    return 1;
}

int char_model_on(void) { return nchars > 0; }

const char *char_model_drawn(void) { return drawn_k >= 0 ? chars[drawn_k].id : ""; }

const CharPalm *char_model_palm(void) { return palm; }

// ---- Player.pack: the AnimationParam member replaced (appended at the end, its node pointed there; every other member
// stays where it is: a rewritten Player.pack, every member moved, kept the game from booting)
static uint32_t rd16(const uint8_t *p) { return p[0] | p[1] << 8; }
static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static void wr32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8), p[2] = (uint8_t)(v >> 16), p[3] = (uint8_t)(v >> 24); }

// The SFAT node of member `name`, and the archive's data offset; NULL when absent or not a SARC archive
static uint8_t *sarc_node(uint8_t *p, size_t n, const char *name, size_t *data) {
    if (n < 0x14 || memcmp(p, "SARC", 4) || rd16(p + 6) != 0xfeff) return NULL;
    size_t head = rd16(p + 4);
    *data = rd32(p + 12);
    if (head + 12 > n || memcmp(p + head, "SFAT", 4)) return NULL;
    size_t count = rd16(p + head + 6), nodes = head + rd16(p + head + 4), names = nodes + count * 16;
    if (names + 8 > n || memcmp(p + names, "SFNT", 4)) return NULL;
    names += rd16(p + names + 4);
    for (size_t i = 0; i < count; i++) {
        uint8_t *e = p + nodes + i * 16;
        uint32_t attr = rd32(e + 4);
        size_t s = names + (size_t)(attr & 0xffffff) * 4;
        if ((attr >> 24) && s < n && !strncmp((const char *)p + s, name, n - s)) return e;
    }
    return NULL;
}

// The pack.zsdic dictionary of Pack/ZsDic.pack.zs (a SARC compressed without one), malloc'd archive in *arc
static int zsdic(const void *z, size_t zn, uint8_t **arc, size_t *at, size_t *len) {
    unsigned long long dn = ZSTD_getFrameContentSize(z, zn);
    *arc = NULL;
    if (dn == ZSTD_CONTENTSIZE_UNKNOWN || dn == ZSTD_CONTENTSIZE_ERROR || dn > MAX_RAW || !(*arc = malloc((size_t)dn)) ||
        ZSTD_decompress(*arc, (size_t)dn, z, zn) != dn)
        return 0;
    size_t data;
    uint8_t *e = sarc_node(*arc, (size_t)dn, "pack.zsdic", &data);
    if (!e) return 0;
    *at = data + rd32(e + 8), *len = rd32(e + 12) - rd32(e + 8);
    return *at + *len <= dn;
}

int char_model_player_pack(const void *in, size_t n, const void *zs, size_t zs_n, void **out, size_t *out_n) {
    *out = NULL;
    if (!nchars) return 0;
    char path[1200];
    uint8_t *file[MEMBERS] = {0}, *dics = NULL, *raw = NULL, *grown = NULL;
    uint64_t fn[MEMBERS] = {0};
    ZSTD_DDict *dd = NULL;
    ZSTD_CDict *cd = NULL;
    void *z = NULL;
    int ok = 0;
    size_t dat, dlen;
    for (int m = 0; m < MEMBERS; m++) {
        if (m == 1 && drawn_k < 0) continue;   // Link keeps his own hide groups
        dir_of(path, sizeof path, members[m].file);
        file[m] = plat_file_read(path, &fn[m]);
        if (!file[m] && m == 0) {
            rt_log("character models: no %s; characters stand at Link's height", path);
            goto done;
        }
        if (!file[m]) rt_log("character models: no %s (a setup before char-models-5): Link's head pieces hide parts of her", path);
    }
    if (!zsdic(zs, zs_n, &dics, &dat, &dlen)) {
        rt_log("character models: no pack dictionary; characters stand at Link's height");
        goto done;
    }
    unsigned long long rn = ZSTD_getFrameContentSize(in, n);
    dd = ZSTD_createDDict(dics + dat, dlen);
    if (!dd || ZSTD_getDictID_fromFrame(in, n) != ZSTD_getDictID_fromDDict(dd) || rn == ZSTD_CONTENTSIZE_UNKNOWN ||
        rn == ZSTD_CONTENTSIZE_ERROR || rn > MAX_RAW || !(raw = malloc((size_t)rn)))
        goto bad;
    ZSTD_DCtx *dctx = ZSTD_createDCtx();
    size_t got = dctx ? ZSTD_decompress_usingDDict(dctx, raw, (size_t)rn, in, n, dd) : 0;
    ZSTD_freeDCtx(dctx);
    if (ZSTD_isError(got) || got != rn) goto bad;
    // each member's node pointed at its file, appended at the end in turn (0x100-aligned): every other member stays put
    size_t data = 0, at[MEMBERS], total = (size_t)rn;
    uint8_t *node[MEMBERS] = {0};
    for (int m = 0; m < MEMBERS; m++) {
        if (!file[m]) continue;
        if (!(node[m] = sarc_node(raw, (size_t)rn, members[m].name, &data))) goto bad;
        at[m] = (total + 0xff) & ~(size_t)0xff;
        total = at[m] + (size_t)fn[m];
    }
    if (!(grown = calloc(1, total))) goto bad;
    memcpy(grown, raw, (size_t)rn);
    for (int m = 0; m < MEMBERS; m++) {
        if (!file[m]) continue;
        uint8_t *e = grown + (node[m] - raw);
        members[m].old_n = rd32(e + 12) - rd32(e + 8), members[m].new_n = (size_t)fn[m];
        memcpy(grown + at[m], file[m], (size_t)fn[m]);
        wr32(e + 8, (uint32_t)(at[m] - data)), wr32(e + 12, (uint32_t)(at[m] + fn[m] - data));
    }
    pack_old = (size_t)rn, pack_new = total;
    wr32(grown + 8, (uint32_t)total);
    cd = ZSTD_createCDict(dics + dat, dlen, 9);
    size_t cap = ZSTD_compressBound(total), zn = 0;
    ZSTD_CCtx *cctx = cd ? ZSTD_createCCtx() : NULL;
    if (cctx && (z = malloc(cap))) zn = ZSTD_compress_usingCDict(cctx, z, cap, grown, total, cd);
    ZSTD_freeCCtx(cctx);
    if (!z || !zn || ZSTD_isError(zn)) goto bad;
    *out = z, *out_n = zn, z = NULL, ok = 1;
    rt_log("character models: Player.pack's animations retargeted (AnimationParam %zu -> %zu bytes)", members[0].old_n,
           members[0].new_n);
    if (members[1].new_n)
        rt_log("character models: Player.pack's head-piece hide groups name no material of hers (EquipmentUserParam %zu -> %zu bytes)",
               members[1].old_n, members[1].new_n);
    goto done;
bad:
    for (int m = 0; m < MEMBERS; m++) members[m].old_n = members[m].new_n = 0;
    rt_log("character models: Player.pack is not as expected; characters stand at Link's height");
done:
    free(z), free(grown), free(raw), free(dics);
    for (int m = 0; m < MEMBERS; m++) free(file[m]);
    ZSTD_freeDDict(dd);
    ZSTD_freeCDict(cd);
    return ok;
}
int char_model_restbl(Restbl *out, const Restbl *base) {
    int raised = 0;
    uint32_t entry, want;
    // Link's model, served as this session's character: her own model's entry grown by what tools/char_model.py added
    // (the generic rule from Link's entry gave 2.4 MB for the dress, and the game stayed on a black screen at boot)
    if (drawn_k >= 0) {
        char key[160];
        snprintf(key, sizeof key, "Model/%s.bfres", chars[drawn_k].own);
        if (restbl_get(base, key, &entry)) {
            want = restbl_grow(key, entry, chars[drawn_k].own_total, chars[drawn_k].total, 0);
            raised += restbl_raise(out, LINK_KEY, want);
            rt_log("character models: Link's model entry raised to %u for %s (her own %u)", want, chars[drawn_k].id, entry);
        }
    }
    if (pack_new && restbl_get(base, "Pack/Actor/Player.pack", &entry)) {
        want = restbl_grow("Pack/Actor/Player.pack", entry, pack_old, pack_new, 0);
        raised += restbl_raise(out, "Pack/Actor/Player.pack", want);
    }
    for (int m = 0; m < MEMBERS; m++)
        if (members[m].new_n && restbl_get(base, members[m].name, &entry))
            raised += restbl_raise(out, members[m].name, restbl_grow(members[m].name, entry, members[m].old_n, members[m].new_n, 0));
    return raised;
}

// ---- once a frame
static int readable(uint64_t p, uint64_t n) { return p >= 0x10000 && p < (1ull << 47) && mem_guest_readable(p, n); }

static int game_object(uint64_t p) {
    if (!readable(p, 0x230)) return 0;
    uint64_t vt = LD64(p);
    return vt >= MOD_MAIN_BASE && vt < MOD_MAIN_BASE + 0x3adf000;
}

// Every Armor_* actor the player's EquipmentUser holds, switched off with the game's own setter
static void clothing_off(Cpu *c, uint64_t player) {
    uint64_t comps = game_object(player) ? LD64(player + COMPONENTS) : 0;
    uint64_t eu = readable(comps, C_EQUIP + 8) ? LD64(comps + C_EQUIP) : 0;
    if (!readable(eu, EU_LINKS + EU_SLOTS * 0x18)) return;
    static int said;
    for (int i = 0; i < EU_SLOTS; i++) {
        uint64_t link = eu + EU_LINKS + (uint64_t)i * 0x18, holder = LD64(link + 8);
        int32_t id = (int32_t)LD32(link + 0x10);
        if (id == -1 || !readable(holder, 0x50) || (int32_t)LD32(holder + 0x48) != id) continue;
        uint64_t a = LD64(holder + 0x40);
        if (!game_object(a) || LD32(a + 0x24) - 7u < 5) continue;   // being deleted
        uint64_t name = LD64(a + 0x18);
        if (!readable(name, 8) || memcmp((const void *)(uintptr_t)name, "Armor_", 6)) continue;
        uint64_t ac = LD64(a + COMPONENTS), mc = readable(ac, C_MODEL + 8) ? LD64(ac + C_MODEL) : 0;
        if (!readable(mc, 0xb0) || !LD8(mc + MODEL_VISIBLE)) continue;
        rt_call(c, MOD_MAIN_BASE + SET_VISIBLE, 2, mc, 0ull);
        if (said < 20) said++, rt_log("character models: %.40s switched off (slot %d)", (const char *)(uintptr_t)name, i);
    }
}

void char_model_tick(Cpu *c) {
    if (!nchars || !RT_V143) return;
    uint64_t player = game_player_actor();
    if (drawn_k >= 0 && player) clothing_off(c, player);
    // A choice changed during the session applies at the next start: said once per change
    static int said = -2;
    int want = chosen();
    if (said == -2) said = drawn_k;
    if (want != said) {
        said = want;
        if (want != drawn_k) {
            menu_toast(UI_CHAR_RESTART, 5000);
            rt_log("character models: %s chosen; the game draws it from the next start", want >= 0 ? chars[want].id : "Link");
        }
    }
}
