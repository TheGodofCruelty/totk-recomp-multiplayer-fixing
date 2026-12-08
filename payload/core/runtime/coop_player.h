// The other co-op player: what this game sends of its own Link, and the figure it draws of the other's (coop_player.c).
#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
// COOP_PLAYERS: player ids 0..4, the size of every per-player array. 0 is a hosting game; a hosting game's guests are 1..3,
// a stand-alone server's players 1..4 (TASK-116: no game is player 0 there). COOP_MAX_PLAYERS: players in one session.
// COOP_SEND_MS: how often a game sends its Link.
enum { COOP_PLAYERS = 5, COOP_MAX_PLAYERS = 4, COOP_NAME = 32, COOP_SEND_MS = 50 };
void coop_player_start(void);                         // once, when co-op is on: reads the test switches
void coop_player_connected(void);                     // a connection began: the next lines carry the name and armor
size_t coop_player_lines(char *out, size_t cap, int id);   // this game's Link as lines (P, W) of player id; 0 nothing to say
void coop_player_line(char *line);                    // a P or W line from the other game (changed in place)
void coop_player_present(void);                       // each present: the echo test; who is shown (name tags)
// Name tag i of the players shown now: its name, where it goes (above the head) and the distance from this Link (metres,
// negative unknown); 0 past the last.
typedef struct { char name[COOP_NAME]; float feet[3], dist; int id; } CoopTag;
int coop_player_tags(CoopTag *out, int max);
int coop_player_peer(int k, char name[COOP_NAME], float pos[3], float rot[4], char anim[64], float *frame);   // coop_duel.c
int coop_player_seen(int id);   // TASK-116: player id heard from lately
int coop_player_actor(int k, float pos[3], float rot[4], float skel[127][7], char look[3][48], char equip[200],
                      int gst[6], float *charge, char chr[32], float batt[2]);
// TASK-139: the horse a player rides (or their own horse out near them), shown in the others' games as a display copy
// (coop_peer.inc). HORSE_BONES: the skeleton every horse on Horse_Link's rig has (47).
enum { HORSE_BONES = 47 };
typedef struct {
    char name[48], tack[3][48];   // actor name; mane, reins, saddle actors ("" none)
    int color, foot, nature, ridden;
    int has_bind;                 // ridden: the rider's ModelBind local (3x4, rows) to the saddle bone, as the sender's game has it
    float bind[12];
    int hands;                    // ridden: reins held, bit 0 left / bit 1 right (the reins' bind entries 2/3 on the sender); -1 unknown
} CoopHorseLook;
// The game thread: this game's horse as it is now (look; its transform; its HORSE_BONES skeleton entries, 0x60 bytes a bone),
// copied as is (packed only when a line is sent); look NULL: no horse to show.
void coop_player_set_horse(const CoopHorseLook *look, const float pos[3], const float rot9[9], const uint8_t *skel);
// Player k's horse at the moment their figure is shown: look, place, rotation (x, y, z, w), bones (q x,y,z,w + metres).
// 0: no horse shown.
int coop_player_horse(int k, CoopHorseLook *look, float pos[3], float rot[4], float skel[HORSE_BONES][7]);
int coop_battery_own(float out[2]);   // coop_peer.inc (PROP-010): Link's battery as shown (amount, capacity); 0 none
float coop_fade(void);   // coop.c: the black over the picture while a fallen Link is put back, 0 none to 1
// TASK-142 (coop.c): this game's connection to the session, for the HUD label (coop_hudlabel.c); *players = the players in
// the session, this one included (0 when not known).
enum { COOP_NET_NONE, COOP_NET_OFFLINE, COOP_NET_CONNECTING, COOP_NET_ONLINE };
int coop_net_state(int *players);
#ifdef __cplusplus
}
#endif
