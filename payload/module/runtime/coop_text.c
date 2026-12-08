// TASK-152: the co-op line's texts (moved out of ui_text.c): the character row (ui/coop_menu.cpp) and char_model.c's
// restart note, in every language that has them. ui_text.c reads them through coop_ui_text where its own catalog has no
// entry (line_hooks.h; runtime/coop_off.c answers NULL without the line); the ids stay in ui_text.h. A missing entry
// falls back to English, as in ui_text.c.
#include <stddef.h>
#include <string.h>

#include "line_hooks.h"
#include "ui_text.h"

// English
static const char *const coop_en[UI_TEXT_COUNT] = {
    [UI_MENU_COOP_CHARACTER] = "Character",
    [UI_MENU_COOP_CHARACTER_DESC] = "Who you play as. The game draws the character in Link's place, with your weapons, armour bonuses and moves working as usual (she keeps her own outfit). A new choice applies when you restart the game. In a co-op game the other players see you as her too.",
    [UI_MENU_COOP_CHARACTER_DRESS] = "Zelda (royal dress)",
    [UI_CHAR_RESTART] = "Your character changes when you restart the game",
};

// Russian
static const char *const coop_ru[UI_TEXT_COUNT] = {
    [UI_MENU_COOP_CHARACTER] = "Персонаж",
    [UI_MENU_COOP_CHARACTER_DESC] = "За кого вы играете. Игра рисует персонажа на месте Линка; оружие, бонусы брони и движения работают как обычно (персонаж остаётся в своей одежде). Новый выбор вступает в силу после перезапуска игры. В совместной игре другие игроки тоже видят вас этим персонажем.",
    [UI_MENU_COOP_CHARACTER_DRESS] = "Зельда (королевское платье)",
    [UI_CHAR_RESTART] = "Персонаж сменится после перезапуска игры",
};

// Simplified Chinese
static const char *const coop_zh_hans[UI_TEXT_COUNT] = {
    [UI_MENU_COOP_CHARACTER] = "角色",
    [UI_MENU_COOP_CHARACTER_DESC] = "你所扮演的角色。游戏会在林克的位置绘制该角色，武器、防具效果和动作照常生效（角色保留自己的服装）。新的选择在重新启动游戏后生效。联机游戏中其他玩家也会看到你是这个角色。",
    [UI_MENU_COOP_CHARACTER_DRESS] = "塞尔达（皇室礼服）",
    [UI_CHAR_RESTART] = "重新启动游戏后更换角色",
};

// Brazilian Portuguese
static const char *const coop_pt_br[UI_TEXT_COUNT] = {
    [UI_MENU_COOP_CHARACTER] = "Personagem",
    [UI_MENU_COOP_CHARACTER_DESC] = "Com quem você joga. O jogo desenha o personagem no lugar do Link, com suas armas, bônus de armadura e movimentos funcionando normalmente (o personagem mantém a própria roupa). Uma nova escolha vale quando você reiniciar o jogo. Num jogo cooperativo os outros jogadores também veem você assim.",
    [UI_MENU_COOP_CHARACTER_DRESS] = "Zelda (vestido real)",
    [UI_CHAR_RESTART] = "Seu personagem muda quando você reiniciar o jogo",
};

static const struct { const char *lang; const char *const *text; } coop_rows[] = {
    {"en", coop_en}, {"ru", coop_ru}, {"zh-Hans", coop_zh_hans}, {"pt-BR", coop_pt_br},
};

const char *coop_ui_text(const char *lang, UiTextId id) {
    for (size_t i = 0; i < sizeof coop_rows / sizeof *coop_rows; i++)
        if (!strcmp(coop_rows[i].lang, lang)) return coop_rows[i].text[id];
    return NULL;
}
