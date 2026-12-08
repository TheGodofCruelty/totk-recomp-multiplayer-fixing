// What Link has equipped, by actor name, from the GameData pouch (PROP-010: the others' actor copy of him is equipped by
// name, coop_peer.inc). The old figure's model search through the heap (TASK-013/049/055: weapon, shield, bow, fused objects,
// held item, right arm, battery) was removed with the figure (PROP-010, Saito 2026-11-29: no memory searches).
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "host.h"
#include "coop_game.h"

// PROP-010: what Link has equipped, by actor name, from the pouch alone (no model search): out[0] weapon, [1] shield,
// [2] bow, [3] the weapon's fused object, [4] the shield's ("" none). For the others' actor copy of him, which the game
// equips by name (coop_peer.inc). Returns 1 when the pouch was read.
int game_player_equip(char out[5][64]) {
    static const char *const kinds[3] = {"Weapon", "Shield", "Bow"};
    int ok = 0;
    for (int k = 0; k < 5; k++) out[k][0] = 0;
    for (int k = 0; k < 3; k++) {
        char key[64];
        int32_t idx = -1;
        snprintf(key, sizeof key, "Pouch.%s.EquipIndex", kinds[k]);
        if (!game_int_array_get(game_flag_hash(key), 0, &idx)) continue;
        ok = 1;
        if (idx < 0) continue;
        snprintf(key, sizeof key, "Pouch.%s.Content.Name", kinds[k]);
        if (!game_str_array_get(game_flag_hash(key), idx, out[k])) out[k][0] = 0;
        if (k < 2 && out[k][0]) {
            snprintf(key, sizeof key, "Pouch.%s.Content.Combined.Name", kinds[k]);
            if (!game_str_array_get(game_flag_hash(key), idx, out[3 + k])) out[3 + k][0] = 0;
        }
    }
    return ok;
}
