// TASK-152: the co-op line's part of the in-game menu (moved out of ui/menu.cpp, which calls these at its hook points,
// line_hooks.h; runtime/coop_off.c answers for them in a build without co-op): the character row of the Game
// modifications tab, the name tags over the other players and the black of a respawn.
#include <float.h>
#include <stdint.h>
#include <stdio.h>

#include "imgui.h"
#include "ui/option_rows.h"

extern "C" {
#include "cfg.h"
#include "coop_player.h"
#include "line_hooks.h"
#include "ui_text.h"
// host.h does not compile as C++; these are from it
int gfx_world_to_screen(const float world[3], float out[2], float *dist);
int gfx_occlusion(const float (*pts)[3], int n, float *visible);
}

// The Game modifications tab (ui/menu.cpp tab_gamemods)
extern "C" void coop_menu_rows(void) {
    {   // co-op: who the others see this player as (coop_player.c my_char, tools/char_model.py CHARS)
        static const char *const vals[] = {"link", "zelda", "zelda_dress", "riju", "tulin", "purah", "teba", "yona", "mineru"};
        const char *names[] = {"Link", "Zelda", menu_text(UI_MENU_COOP_CHARACTER_DRESS), "Riju", "Tulin", "Purah", "Teba", "Yona",
                               "Mineru"};
        opt_choice_list("TOTK_COOP_CHARACTER", UI_MENU_COOP_CHARACTER, vals, names, 9, UI_MENU_COOP_CHARACTER_DESC);
    }
}

// Name tags over the other co-op players (coop_player.c): the name and how far, over the head; faint behind the scene.
static void coop_tags_draw(uint32_t width, uint32_t height, float scale, const CoopTag *tags, int n) {
    ImDrawList *dl = ImGui::GetBackgroundDrawList();   // under the menu's own windows
    ImFont *font = ImGui::GetFont();
    float W = (float)width, H = (float)height, fs = ImGui::GetFontSize() * 0.8f;
    float pts[COOP_PLAYERS][3], vis[COOP_PLAYERS];
    for (int i = 0; i < n; i++) pts[i][0] = tags[i].feet[0], pts[i][1] = tags[i].feet[1] + 1.6f, pts[i][2] = tags[i].feet[2];
    gfx_occlusion(pts, n, vis);
    for (int i = 0; i < n; i++) {
        float head[3] = {tags[i].feet[0], tags[i].feet[1] + 2.05f, tags[i].feet[2]}, h[2];
        if (!gfx_world_to_screen(head, h, NULL)) continue;
        if (h[0] < 0 || h[0] > 1 || h[1] < 0 || h[1] > 1) continue;
        char label[64];
        if (tags[i].dist >= 1000) snprintf(label, sizeof label, "%s  %.1f km", tags[i].name, tags[i].dist / 1000);
        else if (tags[i].dist >= 0) snprintf(label, sizeof label, "%s  %.0f m", tags[i].name, tags[i].dist);
        else snprintf(label, sizeof label, "%s", tags[i].name);
        float a = vis[i] == 0 ? 0.35f : 1.0f;
        ImVec2 ls = font->CalcTextSizeA(fs, FLT_MAX, 0, label);
        ImVec2 lp(h[0] * W - ls.x / 2, h[1] * H - ls.y);
        dl->AddRectFilled(ImVec2(lp.x - 6 * scale, lp.y - 2 * scale), ImVec2(lp.x + ls.x + 6 * scale, lp.y + ls.y + 2 * scale),
                          IM_COL32(0, 0, 0, (int)(150 * a)), 4 * scale);
        dl->AddText(font, fs, lp, IM_COL32(255, 255, 255, (int)(235 * a)), label);
    }
}

// The overlay's frame (ui/menu.cpp menu_overlay_frame, on the present path): the tags and the fade read once a frame by
// coop_menu_overlay_begin, drawn by coop_menu_overlay_draw when the overlay lays out the frame.
static CoopTag tags[COOP_PLAYERS];
static int ntags;
static float fade;

extern "C" int coop_menu_overlay_begin(void) {
    ntags = coop_player_tags(tags, COOP_PLAYERS);
    fade = coop_fade();
    return ntags || !(fade <= 0);
}

extern "C" void coop_menu_overlay_draw(uint32_t width, uint32_t height, float scale, const char **shot) {
    if (ntags) {
        coop_tags_draw(width, height, scale, tags, ntags);
        // test switch TOTK_COOP_SHOT=<dir>: the window's picture with the tags, every 600 frames they show
        static int shown;
        const char *dir = cfg_get("TOTK_COOP_SHOT");
        static char path[512];
        if (dir && *dir && ++shown % 600 == 0) {
            snprintf(path, sizeof path, "%s/tags-%d.png", dir, shown);
            *shot = path;
        }
    }
    if (fade > 0)   // a fallen Link being put back (coop.c respawn_tick): black over everything
        ImGui::GetForegroundDrawList()->AddRectFilled(ImVec2(0, 0), ImVec2((float)width, (float)height),
                                                      IM_COL32(0, 0, 0, (int)(fade * 255 + 0.5f)));
}
