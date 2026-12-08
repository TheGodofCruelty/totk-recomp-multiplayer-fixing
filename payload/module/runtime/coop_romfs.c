// TASK-152: the co-op line's RomFS overlays (moved out of romfs.c overlay_init, which calls coop_char_overlay and
// coop_romfs_overlay at its hook points, line_hooks.h; runtime/coop_off.c answers for them in a build without co-op):
// files the game reads built for a co-op session and for the character models. romfs.c's read_served and
// serve_generated reach them as romfs_read_served / romfs_serve_generated.
#include <stdlib.h>

#include "char_model.h"
#include "coop_game.h"
#include "host.h"
#include "line_hooks.h"

// The Bootup pack with the menu pause cells cleared in a co-op session (coop_pause.c), so neither player's menus stop the
// world. Built like the camera pack: the base is a mod's Bootup pack when one replaces it, else the RomFS original.
#define BOOTPACK "Pack/Bootup.Nin_NX_NVN.pack.zs"
static void coop_pause_overlay(void) {
    if (!coop_pause_wanted()) return;
    static const char keeps[] = "menus pause the world as usual";
    void *base, *dic_base;
    size_t n, dn;
    void *in = romfs_read_served(BOOTPACK, &base, &n, keeps), *out = NULL;
    void *dic = in ? romfs_read_served("Pack/ZsDic.pack.zs", &dic_base, &dn, keeps) : NULL;
    size_t out_n = 0;
    int ok = in && dic && coop_pause_build(in, n, dic, dn, &out, &out_n);
    free(in);
    free(dic);
    if (ok && romfs_serve_generated(BOOTPACK, base, out, out_n, "coop", "co-op menus", keeps)) coop_pause_set_served();
}

// The quick-select strips' sequences with the scene layer left on in a co-op session (coop_pause.c coop_strip_build,
// TASK-126), so the picture under a strip stays live. Plain AINB files (no compression); the base is a mod's file when one
// replaces it, else the RomFS original. TASK-145: the full-screen menus' sequences the same way (the +/- pause menus:
// inventory, map, album, compendium, Adventure Log; and from their System tab Options and the save list), each its own
// group: a group is live only when every file of it was served.
static int coop_layer_group(const char *const *files, int nfiles, const char *keeps) {
    int served = 0;
    for (int i = 0; i < nfiles; i++) {
        void *base;
        size_t n, out_n = 0;
        void *in = romfs_read_served(files[i], &base, &n, keeps), *out = NULL;
        int ok = in && coop_strip_build(files[i], in, n, &out, &out_n);
        free(in);
        if (ok && romfs_serve_generated(files[i], base, out, out_n, "coop", "co-op live picture", keeps)) served++;
    }
    return served == nfiles;
}
static void coop_strip_overlay(void) {
    if (!coop_strip_wanted()) return;
    static const char *const strips[] = {"Sequence/ShortCutPauseOn.module.ainb", "Sequence/ShortcutToShortcut.module.ainb"};
    if (coop_layer_group(strips, 2, "the picture stops under a strip as usual")) {
        coop_strip_set_served();
        rt_log("coop: strips keep the picture live (scene layer on, background refreshed; TOTK_COOP_STRIP_LIVE=0 keeps the still)");
    }
    // Option and Option.140 are both in the 1.4.3 RomFS (the game's version picks one): both served
    static const char *const menus[] = {"Sequence/PlusMinusPauseCapture.module.ainb", "Sequence/Option.module.ainb",
                                        "Sequence/Option.140.module.ainb", "Sequence/LoadList.module.ainb"};
    if (coop_layer_group(menus, 4, "the picture stops under the full-screen menus as usual")) {
        coop_menu_set_served();
        rt_log("coop: full-screen menus keep the picture live (scene layer on, background refreshed; TOTK_COOP_STRIP_LIVE=0 keeps the still)");
    }
}

// Player.pack with the retargeting AnimationParam while character models are installed (char_model.c): the base is a
// mod's Player.pack when one replaces it, else the RomFS original. Before restbl_overlay, which raises its member's entry.
#define PLAYERPACK "Pack/Actor/Player.pack.zs"
int coop_char_overlay(void) {
    int chars_on;   // romfs.c's: the resource size table raises Link's model's entry
    if (!(chars_on = char_model_init())) return chars_on;
    static const char keeps[] = "characters stand at Link's height";
    void *base, *dic_base;
    size_t n, dn;
    void *in = romfs_read_served(PLAYERPACK, &base, &n, keeps), *out = NULL;
    void *dic = in ? romfs_read_served("Pack/ZsDic.pack.zs", &dic_base, &dn, keeps) : NULL;
    size_t out_n = 0;
    int ok = in && dic && char_model_player_pack(in, n, dic, dn, &out, &out_n);
    free(in);
    free(dic);
    if (ok) romfs_serve_generated(PLAYERPACK, base, out, out_n, "characters", "character animations", keeps);
    return chars_on;
}

// romfs.c overlay_init, after camera_overlay: the menus' files in a co-op session
void coop_romfs_overlay(void) {
    coop_pause_overlay();
    coop_strip_overlay();
}
