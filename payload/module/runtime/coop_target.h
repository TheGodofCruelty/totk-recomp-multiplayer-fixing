// Which player the host's enemies go for (coop_target.c).
#pragma once
#include <stdint.h>
// Host, each present: Link's actor (0 none) and whether anyone else plays; takes the other players' places from coop_player.
void coop_target_tick(uint64_t link, int me);   // me: this game's player id (TASK-119: every game, not only the host)
// Host, network thread: one pass over the enemies near the host, four times a second. begin, each enemy, end.
void coop_target_begin(const float link[3], double t);
void coop_target_enemy(uint64_t actor, const char *name, const float pos[3]);
void coop_target_end(void);
void coop_target_off(void);   // nobody else plays: every enemy back to the host
// Test stand-in for another player: TOTK_COOP_GHOST=<metres ahead of Link>@<world s> (coop.c).
void coop_target_test(const float at[3]);
void coop_target_stats(uint64_t actor, char *out, int cap);   // for the test log
