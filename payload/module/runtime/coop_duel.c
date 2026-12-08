// Co-op duels (scope milestone 6: "duel ported over"; from the retired separate-worlds build's net_mp.c duel_tick, tag
// separate-worlds-final): with TOTK_COOP_DUEL=1 another player's weapon strikes take life from this game's Link.
// Each other player's animation (their P lines, coop_player_peer) is followed: a strike begins when an attack
// animation starts (or starts over); 150 ms on, while it is under way, it hits when that player stands within the
// weapon's reach of Link, at most 2 m above or below, facing him (within 70 degrees). One hit a strike; the damage by
// weapon (a charged strike twice, from the air half again). A shield raised (a layer of Link's animation *_Guard*)
// toward the striker (within 80 degrees of Link's facing) stops it. The hit goes through the game's own damage step
// (hit_hook.c), so Link reacts as to an enemy's blow. When the life would reach zero the strike leaves one quarter and
// the life comes back full 1.2 s later: nobody dies in a duel. Only this game's setting counts: a player without it
// can't be hit. Called from coop_tick (the game's thread) with this game's player id.
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "cfg.h"
#include "coop_player.h"
#include "host.h"
#include "coop_game.h"
#include "platform/platform.h"

typedef struct { const char *prefix; int quarters; float reach; } Strike;
static const Strike kStrikes[] = {
    {"Lsword_Attack", 6, 2.4f}, {"Spear_Attack", 4, 2.8f}, {"Sword_Blunt_Attack", 4, 1.9f}, {"Sword_Attack", 4, 1.9f},
};

static const Strike *strike_of(const char *anim, int *quarters) {
    for (size_t i = 0; i < sizeof kStrikes / sizeof *kStrikes; i++)
        if (!strncmp(anim, kStrikes[i].prefix, strlen(kStrikes[i].prefix))) {
            int q = kStrikes[i].quarters;
            if (strstr(anim, "Charge")) q *= 2;                                    // a charged strike: twice
            else if (strstr(anim, "Jump") || strstr(anim, "Fall")) q = q * 3 / 2;   // from the air: half again
            *quarters = q;
            return &kStrikes[i];
        }
    return NULL;
}

void coop_duel_tick(int my_id) {
    static int on = -1;
    if (on < 0) {
        const char *e = cfg_get("TOTK_COOP_DUEL");
        on = e && !strcmp(e, "1");
        if (on) rt_log("coop: duels on (TOTK_COOP_DUEL=1): other players' strikes hit this Link");
    }
    if (!on) return;
    static struct { char name[COOP_NAME], anim[64]; float frame; uint64_t began; int hit, quarters; float reach; } sw[COOP_PLAYERS];
    static uint64_t refill_at, next;
    uint64_t now = plat_now_ms();
    if (refill_at && now >= refill_at) {
        int life = 0, max_life = 0;
        if (game_player_life(&life, &max_life)) game_player_life_set(max_life > 0 ? max_life : 12);
        refill_at = 0;
    }
    if (now < next) return;
    next = now + 50;   // 20 times a second, as the players' lines come
    float me[3], my_yaw;
    if (!game_player_pose(me, &my_yaw)) return;
    for (int k = 0; k < COOP_PLAYERS; k++) {
        if (k == my_id) continue;
        char name[COOP_NAME], anim[64];
        float pos[3], rot[4] = {0, 0, 0, 1}, frame = 0;
        if (!coop_player_peer(k, name, pos, rot, anim, &frame)) {
            sw[k].anim[0] = 0;
            continue;
        }
        int quarters = 0;
        const Strike *st = strike_of(anim, &quarters);
        if (!isfinite(frame)) frame = 0;
        if (!st) {
            sw[k].anim[0] = 0;
            continue;
        }
        if (strcmp(anim, sw[k].anim) || frame + 1 < sw[k].frame) {   // a strike begins (or begins again)
            snprintf(sw[k].anim, sizeof sw[k].anim, "%s", anim);
            snprintf(sw[k].name, sizeof sw[k].name, "%s", name);
            sw[k].began = now, sw[k].hit = 0, sw[k].quarters = quarters, sw[k].reach = st->reach;
        }
        sw[k].frame = frame;
        if (sw[k].hit || now - sw[k].began < 150) continue;
        // within reach, and facing Link: the striker's forward (their rotation's local +z) against the way to him
        float dx = me[0] - pos[0], dz = me[2] - pos[2], dist = sqrtf(dx * dx + dz * dz);
        float qx = rot[0], qy = rot[1], qz = rot[2], qw = rot[3];
        float fx = 2 * (qx * qz + qw * qy), fz = 1 - 2 * (qx * qx + qy * qy), fl = sqrtf(fx * fx + fz * fz);
        if (dist > sw[k].reach || fabsf(me[1] - pos[1]) > 2.0f || fl < 1e-3f) continue;
        if (dist > 0.3f && (fx * dx + fz * dz) / (fl * dist) < 0.34f) continue;   // cos 70 degrees
        sw[k].hit = 1;
        char lay[8][64];
        int nl = game_player_anim_layers(lay, 8), guard = 0;
        for (int i = 0; i < nl && i < 3; i++) guard |= strstr(lay[i], "_Guard") != NULL;
        if (guard && isfinite(my_yaw) && dist > 0.1f && (-dx * sinf(my_yaw) - dz * cosf(my_yaw)) / dist > 0.17f) {   // cos 80
            rt_log("coop: duel: %s's %s blocked (%.1f m)", name, sw[k].anim, dist);
            continue;
        }
        int life = 0, max_life = 0;
        if (!game_player_life(&life, &max_life)) continue;
        if (life - sw[k].quarters <= 0) {   // the duel lost: a last blow to one quarter, the life back full
            if (hit_hook_strike(pos, life > 1 ? life - 1 : 0)) refill_at = now + 1200;
            else game_player_life_set(max_life > 0 ? max_life : 12);
        } else if (!hit_hook_strike(pos, sw[k].quarters))
            game_player_life_set(life - sw[k].quarters);
        rt_log("coop: duel: %s's %s hit (%.1f m): %d -> %d quarters", name, sw[k].anim, dist, life,
               life - sw[k].quarters <= 0 ? max_life : life - sw[k].quarters);
    }
}
