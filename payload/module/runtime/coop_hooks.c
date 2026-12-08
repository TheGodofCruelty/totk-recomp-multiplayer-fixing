// Shared-world co-op: the game-code hooks of set coop (recomp/patches-v143.txt), 1.4.3 only. Compiled per install, as it
// registers host functions on that version's patch page; the work is in coop_target.c.
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>

#include "host.h"
#include "coop_game.h"
#include "coop_weather.h"

#if __has_include("patches.h")
#include "patches.h"
#endif

#ifdef RT_PATCH_PAGE

#define HOST_SENSED (RT_PATCH_PAGE + 0x420)
#define HOST_PERCEIVE (RT_PATCH_PAGE + 0xdb0)
#define HOST_REFRESH (RT_PATCH_PAGE + 0xda0)
#define HOST_LOOK (RT_PATCH_PAGE + 0x400)
#define GUEST_LOOK 0x700092ac0cull
#define HOST_ACTOR_POS (RT_PATCH_PAGE + 0x410)
#define GUEST_REFRESH 0x7000461500ull   // the refresh of a target record
#define HOST_LIFE (RT_PATCH_PAGE + 0x430)
#define HOST_GAME_OVER (RT_PATCH_PAGE + 0x440)
#define HOST_AI_STEP (RT_PATCH_PAGE + 0x450)     // TASK-046: an enemy's AI step main+0x443b08, called at main+0x43c7d4
#define GUEST_AI_STEP 0x7000443b08ull
#define HOST_ITEM_PICKUP_CHECKED (RT_PATCH_PAGE + 0x490)   // main+0x1b2837c / 0x1d33c7c `bl 0x1bd9f24`: the button pick-up (TASK-057)
#define HOST_ITEM_PICKUP (RT_PATCH_PAGE + 0x4a0)           // main+0x42afb0 / 0x1bda188 `bl 0x1bd80b8`: fly-to-player, baskets (TASK-057)
#define GUEST_ITEM_PICKUP_CHECKED 0x7001bd9f24ull
#define GUEST_ITEM_PICKUP 0x7001bd80b8ull
#define HOST_ITEM_RELEASE (RT_PATCH_PAGE + 0x4b0)   // the 7 calls of main+0x1b599ac: a container lets an actor go (TASK-057)
#define GUEST_DAC_RELEASE 0x7001b599acull
#define HOST_ITEM_BLOOM (RT_PATCH_PAGE + 0x4c0)   // main+0x1ba9da4 `add x1, sp, #0x50`, before a Bright Bloom Seed's light is placed (TASK-057)
#define HOST_ITEM_DIED (RT_PATCH_PAGE + 0x4d0)   // main+0x1b4b978 `bl 0x1b4fb9c` in the death request 0x1b4b738: a death accepted (TASK-057)
#define GUEST_DEATH_ACCEPTED 0x7001b4fb9cull
#define HOST_GLUE_MADE (RT_PATCH_PAGE + 0x580)   // main+0x1d677a4 / 0x4702c8 `bl 0x1916830`: a joint made by Ultrahand / Autobuild glue (PROP-011)
#define GUEST_JOINT_CREATE 0x7001916830ull
#define HOST_ANIM_SET (RT_PATCH_PAGE + 0x570)   // main+0xa09bec `bl 0xa0a1f0` in the animation set builder 0xa093bc: cutscene files retargeted (2026-11-30)
#define GUEST_ANIM_SET_BUILD 0x7000a0a1f0ull
#define HOST_GLUE_MADE_AB (RT_PATCH_PAGE + 0x560)   // main+0x4702c8 `bl 0x1916830` in the receiver update 0x46fe60: an Autobuild bond's joint (2026-11-30)
#define HOST_BANC_UPDATE (RT_PATCH_PAGE + 0x610)   // main+0x65a3f0 `bl 0x65b710` in BancLoadMgr::update: the ground around the others (2026-11-30)
#define GUEST_BANC_UPDATE_LOAD 0x700065b710ull
#define HOST_MAPDOTS_BUILD (RT_PATCH_PAGE + 0x620)   // main+0x3f8644 `ldr x19, [sp, #0x170]` in the map layout build 0x3f1db0: the dots' parts made (TASK-114)
#define HOST_TRAVELERS (RT_PATCH_PAGE + 0x820)   // main+0x894020 `ldr x8, [x0, #0x78]` in the traveler manager update 0x893ff0 (TASK-180)
#define HOST_DRAGONS (RT_PATCH_PAGE + 0x830)     // main+0x5eaaf8 `ldrb w8, [x0, #0x41]` in the dragon manager update 0x5eaad0 (TASK-180)
#define HOST_MAPDOTS_FRAME (RT_PATCH_PAGE + 0x630)   // main+0x731244 `ldr x9, [x0, #0x1010]` in the marker update 0x731220: the dots placed (TASK-114)
#define HOST_SET_TIME (RT_PATCH_PAGE + 0x640)   // main+0x21cd7a0 `b 0xb6bff8` (setTime from an event's EventTrigger_SetTime): a rest (TASK-117)
#define GUEST_SET_TIME 0x7000b6bff8ull
#define HOST_CLOCK_UPDATE (RT_PATCH_PAGE + 0x650)   // main+0x68ac90 `bl 0x68c098` in the WorldMgr update 0x68a970: the clock update (TASK-117)
#define GUEST_CLOCK_UPDATE 0x700068c098ull
#define HOST_QUEST_POUCH_ADD (RT_PATCH_PAGE + 0x660)   // main+0x24f6f7c `bl 0x20986b0` in the event action AddOrRemovePouchContent: an event's item add (TASK-121)
#define GUEST_POUCH_ADD 0x70020986b0ull
#define HOST_QUEST_RUPEE_ADD (RT_PATCH_PAGE + 0x670)   // main+0x253d658 `bl 0x21960a0` in the event action IncreaseRupee: an event's rupees (TASK-121)
#define GUEST_RUPEE_ADD 0x70021960a0ull
#define HOST_QUEST_STEP_EVENT (RT_PATCH_PAGE + 0x680)   // main+0x2506680 `bl 0x1a43d9c` in the event action's step change (TASK-121)
#define HOST_QUEST_STEP_LOGIC (RT_PATCH_PAGE + 0x690)   // main+0x1f31ee0 `bl 0x1a43d9c` in the Logic node's step change (TASK-121)
#define GUEST_QUEST_STEP 0x7001a43d9cull
#define HOST_QUEST_STEP_CHECK (RT_PATCH_PAGE + 0x6a0)   // main+0x2506608 `bl 0xd7405c` in the event action's "already Complete" check (TASK-123)
#define GUEST_CHALLENGE_FIND 0x7000d7405cull
// TASK-125: fused-weapon strip pictures (coop/re/task125/report.md; Fable static read, checked by Saito's Claude 2026-12-02).
#define HOST_EQUIP_SYNC_SLOT (RT_PATCH_PAGE + 0x6b0)   // main+0x2829d8 `bl 0x282ed8` in the held-equipment -> pouch sync 0x282870
#define GUEST_POUCH_ENTRY 0x7000282ed8ull               // (gdm, &ref, category, hash "Content", index): the slot's struct ref
#define HOST_ICON_STAMP (RT_PATCH_PAGE + 0x6c0)         // main+0x89c888 `bl 0x923d20` in the icon capture manager 0x896190
// TASK-131: a fuse (Fuse ability on a thing lying in the world; coop/re/fuse/report.md, Fable static read checked by Saito's Claude 2026-12-02)
#define HOST_FUSE_REQUEST (RT_PATCH_PAGE + 0x700)   // (slot moved from 0x6d0 at merge: TASK-130 has it) main+0x1b28320 `bl 0x1b23ed0(att, sender link)`: the target takes the player's fuse request (message 0x09ab0034)
#define HOST_FUSE_COMMIT (RT_PATCH_PAGE + 0x710)    // main+0x475c78 `bl 0x4fd1bc(att, weapon)`: attachTo, the ground thing becomes the weapon's fused part
#define GUEST_FUSE_ACCEPT 0x7001b23ed0ull
#define GUEST_FUSE_ATTACH 0x70004fd1bcull
// TASK-131: the figure's AI node SelectorPouchPlayer re-equips its own actor from THIS game's pouch (coop/re/fuse/figure-weapon-vanish.md)
#define HOST_POUCH_PLAYER_SYNC (RT_PATCH_PAGE + 0x6f0)   // main+0x2791910 `bl 0x2791ee0(node)` in SelectorPouchPlayer's execute 0x27918e0
#define GUEST_POUCH_PLAYER_SYNC 0x7002791ee0ull
#define GUEST_GD_SET_BOOL 0x7000923d20ull               // (gdm, value, &ref, hash): a struct member bool written
#define GUEST_GD_GET_STR 0x70006e76d0ull                // (gdm, &char *, &ref, hash): a struct member string read
#define GUEST_GD_GET_STRUCT 0x700016fac0ull             // (gdm, &ref out, &ref, hash): a struct member struct
#define GUEST_HANDLE_ACTOR 0x70001b0950ull              // (handle, 1): the actor behind an actor handle (the capture model)
#define HOST_ITEM_DROPPED (RT_PATCH_PAGE + 0x6d0)   // the 3 calls of main+0x2098590(actor): a pouch drop's item made (TASK-130; slot moved from 0x6b0 at merge: TASK-125 has it)
#define GUEST_DROP_REGISTER 0x7002098590ull
#define HOST_GEAR_DROPPED (RT_PATCH_PAGE + 0x6e0)   // the 3 calls of main+0x1b694d4(equipComp, asked): a worn piece put on the ground (TASK-130)
#define GUEST_GEAR_DROP 0x7001b694d4ull
#define HOST_PLAYER_HOLD (RT_PATCH_PAGE + 0x730)   // main+0xf24028 `str x21, [x8]` in Link's input node 0xf23d70: his Hold buttons (TASK-126)
#define HOST_DROP_RELEASE (RT_PATCH_PAGE + 0x740)   // main+0x1c77bf8 / 0x1fa4468 `bl 0x1c777b8(slot+0x18, actor or 0, w2, x3)`: a reserved drop released (TASK-137)
#define HOST_EVENT_RESULT (RT_PATCH_PAGE + 0x750)   // main+0x2587aa8 `bl 0xd3e670(gdm, &text, name hash)`: the Game Over flow writes Sequence_EventResult (TASK-141)
#define GUEST_SET_STRING16 0x7000d3e670ull
#define HOST_SEQ_PAUSE (RT_PATCH_PAGE + 0x760)   // main+0xeb5ac8 `bl 0x7d4310(x0, x1)` in SeqOneShotRequestPause: its PauseType's hash (TASK-141)
#define GUEST_SEQ_PAUSE_HASH 0x70007d4310ull
#define HOST_DEATH_GEAR_DROP (RT_PATCH_PAGE + 0x7d0)   // main+0x22e146c / 0x22e14cc / 0x22e152c `bl 0x1b738e4(eu, &args, slot, 0, 0, 0)` in EventPlayerDie's drop step 0x22e13c0 (TASK-167)
#define GUEST_GEAR_DROP_REQUEST 0x70001b738e4ull
#define HOST_CAN_THROW_MATERIAL (RT_PATCH_PAGE + 0x770)   // the 3 calls of main+0x1d025e0(actor) in Link's throw selectors: can he throw a material (TASK-146)
#define HOST_THROWBOX_TIDY (RT_PATCH_PAGE + 0x780)   // main+0x4c8d2c `orr w10, w10, #4`: Link's player update asks the pouch to settle his ThrowBox (TASK-146)
#define HOST_HIT_GATE (RT_PATCH_PAGE + 0x7a0)   // main+0x1a57148 `bl 0x1a52548`: may this attack touch this (non-player) target (TASK-134)
#define GUEST_HIT_GATE 0x7001a52548ull
#define HOST_HIT_FILL (RT_PATCH_PAGE + 0x7b0)   // main+0x1a57178 `bl 0x1a56360`: the hit record of that touch written (TASK-134)
#define GUEST_HIT_FILL 0x7001a56360ull
#define HOST_AFTER_SHOT (RT_PATCH_PAGE + 0x7c0)   // main+0x1b769bc `bl 0x1b78bb0(eu)` in Link's bow shot 0x1b76274: the shot's bookkeeping (TASK-134)
#define GUEST_AFTER_SHOT 0x7001b78bb0ull
#define HOST_STRIP_SIGNALS (RT_PATCH_PAGE + 0x790)   // main+0x446040 `bl 0x45b178(P)`: the strip's GameData bools -> Link's input bits (TASK-146)
#define HOST_WEATHER_TARGET (RT_PATCH_PAGE + 0x720)   // main+0x22da14 `bl 0x22fed8(climate, climates+0x4c68, 0, T, Blood Moon)` in the area weather update 0x22d964: a climate's target weather (TASK-133)
#define GUEST_WEATHER_TARGET 0x700022fed8ull
#define HOST_TRG_GROUP_NEW (RT_PATCH_PAGE + 0x7e0)   // main+0x4b90c / 0x4b968 `bl 0x504d4`: a map logic group made (TASK-175)
#define GUEST_GROUP_MAKE 0x70000504d4ull
#define HOST_GLIDE_ON (RT_PATCH_PAGE + 0x800)    // main+0x23f96fc `bl 0x6bc918`: ExecutePlayerParasailGlide's enter, the glider opens (TASK-177)
#define HOST_GLIDE_OFF (RT_PATCH_PAGE + 0x810)   // main+0x23fa500 `bl 0x6bc918`: its leave, the glider closes (TASK-177)
#define HOST_TRG_GROUP_DEL (RT_PATCH_PAGE + 0x7f0)   // main+0x2aeac44 `ldr x0, [x0, #0x20]`: the group's destructor, before its nodes go (TASK-175)
#define HOST_DEV_SWITCH (RT_PATCH_PAGE + 0x600)   // main+0x9fa91c `bl 0x9fb82c(node, on, 0)`: a device switched, any cause (2026-11-30)
#define GUEST_DEV_SWITCH 0x70009fb82cull
#define HOST_GLUE_FRAMES (RT_PATCH_PAGE + 0x590)   // main+0x1d67750 `bl 0x299daec(rel, rbA, rbB, frameA, frameB)` in the finalise (PROP-011)
#define GUEST_GLUE_REL 0x700299daecull
#define HOST_GLUE_UNBOND (RT_PATCH_PAGE + 0x5a0)   // the 6 calls of main+0x1cf54d4(actor+0x378, joint, destroy, soft): one joint removed (PROP-011)
#define GUEST_JOINT_REMOVE 0x7001cf54d4ull
#define HOST_GEAR_USER (RT_PATCH_PAGE + 0x5c0)   // main+0x4a3598 `str w8, [x19, #0x44]` in the Zonai gear update: who pays its energy (devices2)
#define HOST_GEAR_USER_BUILD (RT_PATCH_PAGE + 0x5d0)   // main+0x4a458c `str x0, [x19, #0x28]`: the same, on its build path
#define HOST_DEV_GROUP (RT_PATCH_PAGE + 0x5e0)   // main+0x32f110 `ldr x11, [x22]` in a build's update: its switch requests [build+0x878] (devices2)
#define HOST_DEV_MSG (RT_PATCH_PAGE + 0x5f0)   // main+0x245c174 `ldr x10, [x10, #0x228]` in a device's message handler: a switch message it takes (devices2)
#define HOST_GLUE_DESTROYED (RT_PATCH_PAGE + 0x5b0)   // main+0xa14354 `mov x20, x0` in 0xa14340 (114 callers): an object destroyed (PROP-011)
#define HOST_ACTOR_CREATED (RT_PATCH_PAGE + 0x510)   // main+0x3d4484 `blr x8` (the create job's virtual +0x58, 0x62e910): an actor made (TASK-088)
#define HOST_POSE_SYNC (RT_PATCH_PAGE + 0x470)   // main+0x245654 / 0x28b5fc / 0x2afaa54 `bl 0x257310`: pose from the rigid body
#define GUEST_POSE_FROM_BODY 0x7000257310ull
#define HOST_WORLD_CALC (RT_PATCH_PAGE + 0x4e0)   // main+0x43642c `bl 0x451390`: a model's world matrices from its skeleton (PROP-010)
#define GUEST_WORLD_CALC 0x7000451390ull
#define HOST_WORLD_CALC2 (RT_PATCH_PAGE + 0x4f0)   // main+0x245964 `bl 0x24cc30`: the same, in the actor pass 0x245030 (PROP-010)
#define GUEST_WORLD_CALC2 0x700024cc30ull
#define HOST_WEAPON_THROWN (RT_PATCH_PAGE + 0x500)   // main+0x1b6a300 `bl 0x567750` in 0x1b6a290: a thrown piece goes to physics
#define GUEST_SET_POSE_567750 0x7000567750ull
#define HOST_SHOT (RT_PATCH_PAGE + 0x520)   // main+0x1bfbb20 / 0x1bf8ffc / 0x1bfbc10 `bl 0x1bfbc44`: a Shooter's launch
#define GUEST_SHOOT_LAUNCH 0x7001bfbc44ull
#define HOST_SHOT_END (RT_PATCH_PAGE + 0x530)   // main+0x1bf68ac `bl 0x7307e8`: a Shootable put to sleep (a projectile ended)
#define GUEST_SHOOTABLE_STATE 0x70007307e8ull
#define HOST_SHOT_WHY (RT_PATCH_PAGE + 0x540)   // the 4 end-reason log calls of ChemicalBallShootModule (`bl 0x408590`)
#define GUEST_LOG_408590 0x7000408590ull
#define HOST_BATTERY (RT_PATCH_PAGE + 0x550)   // (TASK-096: was 0x510, TASK-088 holds that) main+0x67a370 `ldr s9, [sp, #0x30]` in the battery display step 0x67a284
#define HOST_HIT (RT_PATCH_PAGE + 0xf20)    // set hithook (duels): main+0x2fa954 `bl 0x315dd4`
#define GUEST_HIT_CONSUME 0x7000315dd4ull   // turns Link's hit list into damage and reactions
#define GUEST_EVENT_REQUEST 0x7002b231ccull   // request an event from an actor's event component
#define GAME_OVER_EVENT 0x70036788a8ull       // its descriptor for DmF_SY_GameOver
#define SCOPE_END_EVENT 0x70038f8f38ull       // DmF_SY_ScopeEnd's (a short event that ends by itself)

void coop_target_before_refresh(uint64_t rec);   // coop_target.c
uint64_t coop_rest_event(int *rest, char *flow, size_t cap);   // coop.c: TASK-117, the running event and whether it is a rest flow
void coop_rest_set_time(uint64_t ev, int rest, const char *flow, float before, float target);   // coop.c: TASK-117, after the game's setTime
void coop_rest_apply(Cpu *c);   // coop.c: TASK-117, the reference: another player's rest, on the clock-update thread
void coop_rewards_pouch_add(const char *name, int n, int cat, int own_only);   // coop_rewards.c: TASK-121/135, what this game's events pay
void coop_rewards_rupee_add(int n);
void coop_rewards_step(uint32_t quest, uint32_t step, int in_event, int took);
void coop_rewards_attempt(uint32_t quest);
void coop_target_after_refresh(uint64_t rec);
uint64_t coop_target_perceived(uint64_t perceiver, uint64_t thing);
void coop_target_sensed(Cpu *c);
void coop_target_look(uint64_t thing, uint64_t out);
int coop_target_actor_pos(uint64_t link, uint64_t out);
int32_t coop_life_step(uint64_t word, int32_t old, int32_t damage);   // coop.c
void coop_game_over(uint64_t player);   // coop.c: a death noted (TASK-141: the game's own Game Over runs)
int coop_retry(const char *result);     // coop.c: TASK-141, 1 = this "Retry" becomes the co-op Retry (write "" instead)
int coop_retry_pause(void);             // coop.c: TASK-141, 1 = drop this GameOverPause request (the co-op Retry's second)
int coop_death_keeps_gear(int slot);   // coop.c: TASK-167, 1 = skip the death's drop of this worn piece (co-op death)
void coop_ai_step(Cpu *c, uint64_t bsa);
int coop_item_pickup(Cpu *c, uint64_t comp, int route);
void coop_item_released(uint64_t dac, uint64_t slot, uint64_t item);   // coop.c: TASK-057, Link let an item go
void coop_item_dropped(uint64_t actor);   // coop.c: TASK-130, an item this game's Link dropped from his pouch was made
void coop_gear_dropped(Cpu *c, uint64_t comp, int was_down);   // coop.c: TASK-130, a worn piece left its owner's hand
int coop_fuse_request(uint64_t att, uint64_t link);        // coop.c: TASK-131, 1 = refuse (another player's item: claimed instead)
void coop_fuse_commit(Cpu *c, uint64_t att, uint64_t weapon);   // coop.c: TASK-131, a thing in the world became a fused part here
int coop_is_figure(uint64_t actor);   // coop_peer.inc: TASK-131, 1 = another player's figure (CoopPeer_*)
void coop_item_bloom(uint64_t seed, uint64_t arg, uint64_t bud);
void coop_item_died(uint64_t life, int reason);
void coop_actor_created(uint64_t actor, uint64_t init, int ok);
void coop_dev_group(uint64_t build, uint64_t flags);
void coop_dev_msg(uint64_t actor, uint32_t type, uint32_t sender);   // coop_devices2.inc: the game switched a device (any thread)
void coop_glue_made(uint64_t joint);
void coop_ground_tick(Cpu *c, uint64_t banc);   // coop_ground.inc: the ground around every other player   // coop_glue.inc: PROP-011, a joint the player's glue made
uint64_t coop_link_actor(void);   // coop.c
int coop_world_role(void);        // coop.c: TASK-133, 1 = this game is the world reference, 2 = it follows one, 0 = neither
const char *char_model_drawn(void);   // char_model.c: the character this session draws as the player ("" Link)
void coop_dev_switched(uint64_t actor, int on, int now, uint8_t m40, uint8_t m9c, uint8_t g8d);   // coop_devices2.inc: a device switched (any cause)
void coop_glue_frames(uint64_t rba, uint64_t rbb, uint64_t frame_a, uint64_t frame_b);
void coop_glue_unbond(uint64_t joint, int destroy);
void coop_glue_destroyed(uint64_t obj);
int coop_dev_free(uint64_t actor);   // coop_devices2.inc: 1 = a device another player switched on: it runs free here   // coop_glue.inc: PROP-011, 0xa14340's object (acted on only if it is a known glue joint)   // coop_glue.inc: PROP-011, a joint about to be removed   // coop_glue.inc: PROP-011, the finalise's two bodies and B in A   // coop_spawn.inc: TASK-088, an actor made (its creator noted)   // coop.c: TASK-057, an actor's death accepted (our thrown item: its burst)   // coop.c: TASK-057, a seed's light about to be placed          // coop.c: TASK-057, 1 = refuse (another player's item: claimed instead)                  // coop.c: TASK-045, a copy's beam the owner doesn't show
void coop_pose_override(uint64_t actor, uint64_t m34);
int coop_pose_pinned(uint64_t actor);                  // coop.c: is it a pinned actor (one atomic load when none is)   // coop.c: TASK-046, a pinned actor's pose over the body's   // coop.c: TASK-046, an owner's Flux block attacks       // coop.c: TASK-046, an enemy copy follows the host's AI (inside its own step)
void coop_mapdots_build(Cpu *c, uint64_t o, uint64_t heap);   // coop_mapdots.c: TASK-114, the other players' map dots made
void coop_mapdots_frame(Cpu *c, uint64_t o);                  // coop_mapdots.c: and placed, each map/minimap frame
void coop_hudlabel_build(Cpu *c, uint64_t o, uint64_t heap, uint64_t m);   // coop_hudlabel.c: TASK-142, the connection label made
void coop_hudlabel_frame(Cpu *c, uint64_t o);                 // coop_hudlabel.c: made, shown/hidden and set, each frame
void hit_hook_step(Cpu *c);                    // hit_hook.c: another player's duel strike into Link's hit list

// main+0x2fa954 `bl 0x315dd4` (set hithook, duels): x19 the actor whose hit list it is; a strike may be added, then the
// replaced call is made with the same registers and returns to the site.
// main+0x43c7d4 `bl 0x443b08`: x0 the enemy's BSA (its AI). In its own AI step, so the requests a copy replays from the
// host run where the game's own would (TASK-046: requests made from the frame hook raced the actor's AI tick); then the
// replaced call.
static void host_ai_step(Cpu *c) {
    uint64_t keep[32], nzcv = c->nzcv;   // coop_ai_step's game calls (rt_call) leave their own x0..x30 and flags: the AI
    memcpy(keep, c->x, sizeof keep);     // step still needs the call's arguments and return address (ai46c: x0 lost, the
    coop_ai_step(c, c->x[0]);            // step read [0x74])
    memcpy(c->x, keep, sizeof keep), c->nzcv = nzcv;
    c->pc = GUEST_AI_STEP;
    rt_dispatch(c);
}

// main+0x245654 (and the two other callers) `bl 0x257310(actor, Matrix34 *out, s0)`: an actor's pose built from its rigid
// body after the physics step (Fable static read: the body -> actor sync, job kind 1); every later use this frame (the actor's
// pose, its components, the drawing) takes `out`. The original runs, then a pinned actor's pose (an enemy's thing pinned to
// the owner's, TASK-045) goes over it, so the copy's own AI and joints moving its body during the step don't show (Saito:
// blocks strayed, ai46n). Runs on job worker threads. (host_pose_sync, below.)

// The game's pick-up of an item actor (TASK-056: every route ends in 0x1bd80b8; the button route first runs the game's checks in
// 0x1bd9f24). x0 = the item component, w1 = 0 at all four sites; no caller reads a result. Another player's item (a display
// copy) is not picked up here: coop.c sends a claim to its owner, and the owner's grant runs the pick-up later.
static void host_item_pickup_checked(Cpu *c) {
    if (coop_item_pickup(c, c->x[0], 0)) return;
    c->pc = GUEST_ITEM_PICKUP_CHECKED;
    rt_dispatch(c);
}
static void host_item_pickup(Cpu *c) {
    if (coop_item_pickup(c, c->x[0], 1)) return;
    c->pc = GUEST_ITEM_PICKUP;
    rt_dispatch(c);
}

// main+0x1b599ac(dac, slot, x2, w3, w4): one container element let go into the world (Fable static read, coop/re/fable-throw/:
// it detaches it, clears its DAC_IsInDynamicActorContainer, unlinks it and frees the slot). Every exit of Link's held items
// (a throw from his ThrowBox, a drop from his CarryBox) passes here. Noted (coop.c), then the original runs (as the
// function's own first call), then the original runs with the registers as they were; its result goes back (some callers read it).
// x2 = the element actor (confirmed live, 194 i57k/i57l: Item_Enemy_19 thrown from the ThrowBox); no game call is made here.
static void host_item_release(Cpu *c) {
    uint64_t keep[32], nzcv = c->nzcv;
    memcpy(keep, c->x, sizeof keep);
    coop_item_released(keep[0], keep[1], keep[2]);
    memcpy(c->x, keep, sizeof keep), c->nzcv = nzcv;
    c->pc = GUEST_DAC_RELEASE;
    rt_dispatch(c);
}

// main+0x2098590(actor) (TASK-130, Fable static read, local coop/re/fable-quickdrop/FINDINGS.md): the pouch update 0x895cc8 calls it
// once per item a pouch drop created, right after taking the create watcher, with the new actor in x0: materials (ring pouch+0x6f0:
// the inventory drop, the quick menu's D-pad up + Y drop, held materials dropped by a state change, the fuse-separation shop) at
// 0x89aa90, weapons/bows/shields dropped from the inventory (ring pouch+0x808) at 0x89b370, Zonai capsules at 0x89d3d4. None of
// these pass the container let-go 0x1b599ac (live: 4 quick drops, t130 probe 1; host run 2 logged no let-go). Noted, then the
// original runs with the registers as they were.
static void host_item_dropped(Cpu *c) {
    uint64_t keep[32], nzcv = c->nzcv;
    memcpy(keep, c->x, sizeof keep);
    coop_item_dropped(keep[0]);
    memcpy(c->x, keep, sizeof keep), c->nzcv = nzcv;
    c->pc = GUEST_DROP_REGISTER;
    rt_dispatch(c);
}

// main+0x1b694d4(equipComp, asked) (TASK-130, Fable static read, local coop/re/fable-quickdrop/EQUIPPED.md): a worn weapon, bow or
// shield goes to the ground as the same actor (pose and velocity to its body, registered like 0x2098590's items). Called at
// 0x45aa80 (w1 1: a requested drop, e.g. the inventory's Drop on the equipped piece, through the EquipmentUser's flag) and at
// 0x1c2c4c0 / 0x1b6a1d4 (w1 0: a throw with no room, dropped instead); never through the let-go 0x1b599ac or the throw 0x1b6a290.
// Every owner passes here (enemies too): coop.c keeps only this game's Link's. [comp+0x516] is set to 1 only on the path that
// lets the piece go, so it is read before and after the original.
static void host_gear_dropped(Cpu *c) {
    uint64_t comp = c->x[0];
    int was_down = comp ? *(volatile uint8_t *)(uintptr_t)(comp + 0x516) : 0;
    rt_call(c, GUEST_GEAR_DROP, 2, c->x[0], c->x[1]);
    coop_gear_dropped(c, comp, was_down);
}

// main+0x1ba9da4 `add x1, sp, #0x50`, right before `bl 0x2ba758(x0 = the light, &arg, 0)` at 0x1ba9dac in the Bright Bloom Seed's
// state machine 0x1ba937c (Fable static read): the light (LightBallBud_*) is placed at the surface; arg +0 position, +0xc rotation;
// the seed = [x19+0x10]. The hook does the replaced instruction and notes it; the game's own placement call then runs as it was.
// (A first build replaced the bl itself and went on at a mistyped address, 0x7002ba758 for 0x70002ba758: FATAL, 194 i57v.)
static void host_item_bloom(Cpu *c) {
    c->x[1] = c->sp + 0x50;   // the replaced instruction
    uint64_t seed = c->x[19] ? *(volatile uint64_t *)(uintptr_t)(c->x[19] + 0x10) : 0;   // guest address = host address
    coop_item_bloom(seed, c->x[1], c->x[0]);
}

// main+0x1b4b978 `bl 0x1b4fb9c` inside the death request 0x1b4b738(life, reason, sub, w3): reached once per accepted death (after
// the compare-and-swap that moves the death state from 0 to 1), whoever asked: the bomb flower's AI node (OneShotDeathRequestDeath,
// reason 16), a fruit's landing (0x1ba3dcc, 16), fire, an arrow (Fable static read, coop/re/fable-bomb/). x19 = the Life component
// (actor = [x19+0x18]), w1 = the reason. Noted (our own thrown item's burst goes to the others), then the call as it was.
static void host_item_died(Cpu *c) {
    coop_item_died(c->x[19], (int)(uint32_t)c->x[1]);
    c->pc = GUEST_DEATH_ACCEPTED;
    rt_dispatch(c);
}

void coop_peer_world_calc(uint64_t model);   // coop_peer.inc (PROP-010): the copy's skeleton locals take the remote pose
// main+0x43642c `bl 0x451390` (x0 the body model M, x1 [M+0x48]): the last point before world matrices (static read +
// gdb watch3, 2026-11-29: nothing writes a model's skeleton locals after it). Job worker threads, every model: one compare.
static void host_world_calc(Cpu *c) {
    game_player_pose_capture(c->x[0]);   // TASK-179: Link's finished pose for the others
    coop_peer_world_calc(c->x[0]);
    c->pc = GUEST_WORLD_CALC;
    rt_dispatch(c);
}

// main+0x245964 `bl 0x24cc30` (x0 M): gdb watchw, 2026-11-29: this is where actors' world matrices are made (0x28408a0 <-
// 0x24cc30 <- 0x245030 <- 0xae2f60), not at 0x43642c (never reached for the copy or Link).
static void host_world_calc2(Cpu *c) {
    game_player_pose_capture(c->x[0]);   // TASK-179
    coop_peer_world_calc(c->x[0]);
    c->pc = GUEST_WORLD_CALC2;
    rt_dispatch(c);
}

void coop_weapon_thrown(Cpu *c, uint64_t comp);   // coop.c (PROP-010): offer it to the others when Link threw it
// main+0x1b6a300 `bl 0x567750` (x19 the piece's equipment component): every equipment throw (anyone's) passes here once, a
// throw blocked by a wall does not (it becomes a drop). The registers the bl passes are kept around our check.
static void host_weapon_thrown(Cpu *c) {
    uint64_t keep[9];
    memcpy(keep, c->x, sizeof keep);
    uint64_t lr = c->x[30], sp = c->sp;
    coop_weapon_thrown(c, c->x[19]);
    memcpy(c->x, keep, sizeof keep), c->x[30] = lr, c->sp = sp;
    c->pc = GUEST_SET_POSE_567750;
    rt_dispatch(c);
}

void coop_battery_values(Cpu *c);   // coop_peer.inc (PROP-010): Link's own cells noted, a copy's battery given its player's
// main+0x67a370 `ldr s9, [sp, #0x30]` (the capacity, after s8 = the amount): the instruction done here (s9 = the 32 bits at
// sp+0x30, the rest of v9 zeroed, as `ldr s` does), then the values may be swapped for a remote player's copy.
static void host_battery(Cpu *c) {
    uint32_t w = 0;
    memcpy(&w, (const void *)(uintptr_t)(c->sp + 0x30), 4);
    c->v[9] = (__uint128_t)w;
    coop_battery_values(c);
}

void coop_shot(uint64_t shooter_comp, uint64_t shot, const float pos[3], const float dir[3]);   // coop.c (PROP-010): after a launch
void coop_shot_before(uint64_t shooter_comp, uint64_t pos, uint64_t dir);   // coop.c (TASK-134): a figure's shot takes its player's aim
int coop_figure_eu(uint64_t eu);   // coop.c (TASK-134): this EquipmentUser is another player's figure's
// The Shooter launch 0x1bfbc44(shooter comp, shot info, ShootArg*, vec3* pos, bool, vec3* dir) at its three call sites: done, then
// coop_shot looks at what was shot (every shooter in the game passes here: bows, enemies, rods; it filters to Link's fused parts).
static void host_shot(Cpu *c) {
    uint64_t comp = c->x[0], shot = c->x[1];
    float pos[3] = {0, 0, 0}, dir[3] = {0, 0, 0};
    coop_shot_before(comp, c->x[3], c->x[5]);   // TASK-134: may write a figure's shot's start and direction (x3, x5: vec3*)
    if (c->x[3]) memcpy(pos, (const void *)(uintptr_t)c->x[3], 12);
    if (c->x[5]) memcpy(dir, (const void *)(uintptr_t)c->x[5], 12);
    uint64_t r = rt_call(c, GUEST_SHOOT_LAUNCH, 6, c->x[0], c->x[1], c->x[2], c->x[3], c->x[4], c->x[5]);
    coop_shot(comp, shot, pos, dir);
    c->x[0] = r;
}

void coop_shot_end(uint64_t actor);              // coop.c (PROP-010): our shared projectile ended: the others' copies end there
void coop_shot_why(uint64_t actor, int reason);   // coop.c: 1 timer, 2 range, 3 background hit, 4 attack hit (just before the end)
static void host_shot_end(Cpu *c) {   // memory reads and a line only: the bl's registers stay as they are
    uint64_t actor = 0;
    memcpy(&actor, (const void *)(uintptr_t)(c->x[0] + 0x18), 8);
    coop_shot_end(actor);
    c->pc = GUEST_SHOOTABLE_STATE;
    rt_dispatch(c);
}
static void host_shot_why(Cpu *c) {   // the reason by its log text's address (x3): main+0x2c9aead / 0x2cdd462 / 0x2c1636d / 0x2c7164b
    static const uint64_t why[4] = {0x7002c9aeadull, 0x7002cdd462ull, 0x7002c1636dull, 0x7002c7164bull};
    uint64_t m = c->x[19], m8 = 0, m88 = 0, actor = 0;
    if (m && !(m & 7)) {
        memcpy(&m8, (const void *)(uintptr_t)(m + 8), 8);
        if (m8) memcpy(&m88, (const void *)(uintptr_t)(m8 + 8), 8);
        if (m88) memcpy(&actor, (const void *)(uintptr_t)(m88 + 0x1f8), 8);
    }
    for (int i = 0; i < 4; i++) if (c->x[3] == why[i] && actor) coop_shot_why(actor, i + 1);
    c->pc = GUEST_LOG_408590;
    rt_dispatch(c);
}

// main+0x3d4484 `blr x8` in the create job 0x3d4210 (worker threads): the class's virtual +0x58 (0x62e910 for every actor class,
// Fable coop/re/fable-088-device "Hook A"): x0 the new actor, w1 the result (1 = made), x2 the init struct (+0x70 the creator).
// Noted (no game call), then the virtual call as it was (x30 = the site + 4 from our bl: it returns there).
static void host_actor_created(Cpu *c) {
    coop_actor_created(c->x[0], c->x[2], (int)(uint32_t)c->x[1]);
    c->pc = c->x[8];
    rt_dispatch(c);
}

// main+0x1d677a4 (Ultrahand's finalise 0x1d67060) / main+0x4702c8 (the receiver update 0x46fe60, Autobuild's bonds) `bl 0x1916830(world,
// desc)`: the joint is made (the call as it was), then noted with its bodies' poses; its result goes back (the callers set its flags).
// main+0x1d67750 / 0x1d67a78 / 0x1d67ac8 in the same finalise (its three bond set-ups), just before: x1 = rbA, x2 = rbB, x3 = frameA,
// x4 = frameB (the joint keeps B in A = inv(frameA) * frameB; g3: the glue took 0x1d67a78, frameB = the soft bond's sb+0x4c). Noted for the joint made a few instructions later (the registers holding the bodies are reused before 0x1d677a4).
static void host_glue_frames(Cpu *c) {
    coop_glue_frames(c->x[1], c->x[2], c->x[3], c->x[4]);
    c->pc = GUEST_GLUE_REL;
    rt_dispatch(c);
}
// The 6 calls of main+0x1cf54d4(x0 = actor+0x378, x1 = joint, w2 = destroy, w3 = soft too): noted (the joint's bodies, before it goes),
// then the call as it was (a tail call: x30 is the site + 4).
static void host_glue_unbond(Cpu *c) {
    coop_glue_unbond(c->x[1], (int)(c->x[2] & 1));
    c->pc = GUEST_JOINT_REMOVE;
    rt_dispatch(c);
}
// main+0xa14354 `mov x20, x0` in 0xa14340 (after its prologue saved x30): the replaced instruction, then noted (u1: the Ultrahand
// shake-off destroys the joint without 0x1cf54d4). Returns to the site + 4.
static void host_glue_destroyed(Cpu *c) {
    c->x[20] = c->x[0];
    coop_glue_destroyed(c->x[0]);
}
// The Zonai gear update 0x4a3500 (Fable coop/re/fable-battery): w0 = the effective energy user this frame, stored at [x19+0x28]
// (1 = the player: the drain at 0x9fa064 / 0x9fb760 runs; 2 = another, free; 3 = none), x19 = the gear, its actor [x19+0x18]; both
// paths then meet at `cmp w0, #3` (0x4a359c; a flag-setting instruction cannot be a site, the lift refuses it). A device another
// player switched on (devices2) is made user 2 there, as the game marks a placed machine: no drain from this game's battery, no stop
// when it is empty, no wear.
static void gear_user_free(Cpu *c) {
    if ((uint32_t)c->x[0] != 1) return;
    uint64_t gear = c->x[19], actor = gear ? *(volatile uint64_t *)(uintptr_t)(gear + 0x18) : 0;
    if (!actor || !coop_dev_free(actor)) return;
    c->x[0] = (c->x[0] & ~0xffffffffull) | 2;
    *(volatile uint32_t *)(uintptr_t)(gear + 0x28) = 2;
}
// main+0x4a3598 `str w8, [x19, #0x44]` (single devices: user stored at +0x28 just before): the replaced store, then the user.
static void host_gear_user(Cpu *c) {
    *(volatile uint32_t *)(uintptr_t)(c->x[19] + 0x44) = (uint32_t)c->x[8];
    gear_user_free(c);
}
// main+0x4a458c `str x0, [x19, #0x28]` (the build path, after its cmp w0,#3: 1 -> 2 keeps the b.ne to 0x4a359c): the user, then the store.
static void host_gear_user_build(Cpu *c) {
    gear_user_free(c);
    *(volatile uint64_t *)(uintptr_t)(c->x[19] + 0x28) = c->x[0];
}
// main+0x32f110 `ldr x11, [x22]`: the load, then the build's switch requests to devices2. The bits the update acts on right after
// (static read 2026-11-30, main+0x32f130..0x32f4c0): 33 or 25 off to all, 5 or 11 with 21 on to all, 27 with 10 and 26 on/off + toggle,
// 27 toggle (0x6b510003) to its second list.
#define DEV_GROUP_BITS ((1ull << 33) | (1ull << 25) | (1ull << 27) | (1ull << 5) | (1ull << 11))
static void host_dev_group(Cpu *c) {
    uint64_t v = *(volatile uint64_t *)(uintptr_t)c->x[22];
    c->x[11] = v;
    if ((v & DEV_GROUP_BITS) && ((v >> 33 & 1) || (v >> 25 & 1) || (v >> 27 & 1) || (v >> 21 & 1))) coop_dev_group(c->x[22] - 0x878, v);
}
// main+0x245c174 `ldr x10, [x10, #0x228]` (the load, then the switch message to devices2): a device's message handler 0x245c114 past
// its checks (static read 2026-11-30: x10 the device actor, x20 the message); every way the game switches a device ends here: a
// build's group switch (one message per device), the steering stick, and our own dev_switch.
// The message (static read 2026-12-05, the queue's dispatcher main+0x2b77480..0x2b775d0): the 0x20-byte queue entry {payload, u32 sender
// +8, u32 dest +0xc, u32 type +0x10, ..} (poster 0x2b76c34) is copied to the stack as {u32 sender, u32 type, u32 seq, .., u64 payload +0x10}
// and passed as x1: [x20] = the sender's transceiver id (= [sender actor+0x380]), [x20+4] = the type.
static void host_dev_msg(Cpu *c) {
    uint64_t actor = c->x[10];
    uint32_t type = *(volatile uint32_t *)(uintptr_t)(c->x[20] + 4), sender = *(volatile uint32_t *)(uintptr_t)c->x[20];
    c->x[10] = *(volatile uint64_t *)(uintptr_t)(actor + 0x228);
    if (type == 0x6b510000u || type == 0x6b510001u || type == 0x6b510003u) coop_dev_msg(actor, type, sender);
}
// main+0xa09bec `bl 0xa0a1f0(set, files, 0, count, cfg, model, .., args)` in the animation set builder 0xa093bc (Fable charmodel-cutscene-re
// 2026-11-30). The builder's retarget table (cfg+0x18, 32 skeletons, [cfg+0x10] its pointer) is filled only for the AnimationParam rows'
// files (IsRetarget, TASK-064); a cutscene's own animation (UseEventModelAnime Model/<ev>_Link.anim.bfres, added as an extra set by the
// event, 0x2b2f2d0 -> 0x7be1c0) gets no entry, so its bone translations - Link's lengths - are applied as authored: a character drawn
// as the player was squished or stretched to Link's size in every scene with its own file (Saito). When the player is drawn as a
// character, every file without a skeleton gets the rows' one (Player_Animation's Skeleton = Link's animated bones), so the game's own
// retarget runs as in gameplay. Link (no character) and other actors: unchanged. Then the call as it was.
static void host_anim_set(Cpu *c) {
    uint64_t comp = c->x[20], files = c->x[1], cfg = c->x[4];
    uint32_t n = (uint32_t)c->x[3];
    const char *ch = char_model_drawn();
    if (ch && *ch && comp && files && cfg && n && n <= 32) {
        uint64_t actor = *(volatile uint64_t *)(uintptr_t)(comp + 0x70);
        if (actor && actor == coop_link_actor()) {
            volatile uint64_t *tab = (volatile uint64_t *)(uintptr_t)(cfg + 0x18);
            uint64_t donor = 0;
            for (uint32_t i = 0; i < n && !donor; i++) donor = tab[i];
            int filled = 0;
            if (donor)
                for (uint32_t i = 0; i < n; i++)
                    if (!tab[i]) tab[i] = donor, filled++;
            if (filled && !*(volatile uint64_t *)(uintptr_t)(cfg + 0x10)) *(volatile uint64_t *)(uintptr_t)(cfg + 0x10) = cfg + 0x18;
            static int said;
            if (filled && said < 20) said++, rt_log("character models: animation set of %u files: %d without a retarget skeleton given the player's (a cutscene's own animation, drawn as %s)", n, filled, ch);
        }
    }
    c->x[0] = rt_call(c, GUEST_ANIM_SET_BUILD, 8, c->x[0], c->x[1], c->x[2], c->x[3], c->x[4], c->x[5], c->x[6], c->x[7]);
}
// main+0x65a3f0 `bl 0x65b710(this, arg)` = BancLoadMgr::updateLoad in BancLoadMgr::update 0x65a3c0 (Fable static read,
// work/stutter/fable-sections.md): the game's map loading, every frame. After it, coop_ground.inc asks the ground manager for the
// cells and islands around the other players (their live areas had no collision here: the players-apart stutter).
static void host_banc_update(Cpu *c) {
    uint64_t banc = c->x[0];
    c->x[0] = rt_call(c, GUEST_BANC_UPDATE_LOAD, 2, c->x[0], c->x[1]);
    coop_ground_tick(c, banc);
}
// main+0x21cd7a0 `b 0xb6bff8` = setTime(clock, 1, -1, s0 seconds), the tail of the event action EventTrigger_SetTime
// (ExecuteWmSetTime's enter 0x248f1ac -> 0x21cd794; docs/notes/rest-time-skip.md): every rest at a campfire, bed or inn, and
// some story flows. Patched to `b page+0x640`, so x30 is still the action's caller: the game's setTime runs here as rt_call
// (x0..x2 as the site set them, s0 the target, untouched), then co-op shares the rest; the host function's return goes to x30
// as the tail branch would have.
static void host_set_time(Cpu *c) {
    uint64_t clock = c->x[0];
    uint32_t bits = (uint32_t)c->v[0];
    float target, before = 0;
    memcpy(&target, &bits, 4);
    before = *(volatile float *)(uintptr_t)(clock + 0x28);   // the clock seconds before the call
    char flow[64] = "";
    int rest = 0;
    uint64_t ev = coop_rest_event(&rest, flow, sizeof flow);
    rt_call(c, GUEST_SET_TIME, 3, c->x[0], c->x[1], c->x[2]);
    coop_rest_set_time(ev, rest, flow, before, target);
}
// main+0x68ac90 `bl 0x68c098(clock, ctx, commands)`: the regular clock update in the WorldMgr update 0x68a970 (its job's
// thread). A rest another player took is applied first on the reference (coop_rest_apply: the game's setTime, which runs this
// update itself at once), with every register of the site kept; then the regular update as always.
static void host_clock_update(Cpu *c) {
    uint64_t keep[32], nzcv = c->nzcv;
    __uint128_t v0 = c->v[0];
    memcpy(keep, c->x, sizeof keep);
    coop_rest_apply(c);
    memcpy(c->x, keep, sizeof keep), c->nzcv = nzcv, c->v[0] = v0;
    c->x[0] = rt_call(c, GUEST_CLOCK_UPDATE, 3, c->x[0], c->x[1], c->x[2]);
}
// TASK-137 (coop.c coop_ore_released; Fable coop/re/task137-mineral/FINDINGS.md 4): the drop manager releases a reserve slot
// (the items it made hidden when the dropper loaded: a boulder's ores) at 0x1c77bf8 (the AI's drop, 0x1c77af8) and 0x1fa4468 (a
// release that had to wait). Slots are 0x30 bytes at mgr+0x50, keyed by the dropper's actor id at slot+0x10; x0 = slot+0x18. The
// call runs as it was (all four argument registers), then the noted ores go to the others.
void coop_ore_released(uint32_t id);
#define GUEST_DROP_RELEASE 0x7001c777b8ull
static void host_drop_release(Cpu *c) {
    uint32_t id = c->x[0] ? *(volatile uint32_t *)(uintptr_t)(c->x[0] - 8) : 0;   // slot+0x10 (guest address = host address)
    c->x[0] = rt_call(c, GUEST_DROP_RELEASE, 4, c->x[0], c->x[1], c->x[2], c->x[3]);
    coop_ore_released(id);
}
// TASK-133 (coop_weather.c): the weather a climate shows. The site is 0x22fed8's only call; the function reads the climate, the
// sun-shower flag, T (s0) and the Blood Moon factor (s1) and writes nothing but its one-time static guard, so the reference may
// call it for every climate with the site's own x1/w2/s0/s1 (what the game shows there now). A follower returns the reference's
// result for the climate asked (x0's index), the area object being x19. Only x0 is the call's result; the rest are the call's
// scratch registers (x0-x18, v0-v7), which the site gives up anyway; x19-x28 and d8-d15 the guest function keeps.
static void host_weather_target(Cpu *c) {
    uint64_t climate = c->x[0], tail = c->x[1], w2 = c->x[2], area = c->x[19];
    __uint128_t v0 = c->v[0], v1 = c->v[1];
    int own = (int)(int32_t)rt_call(c, GUEST_WEATHER_TARGET, 3, climate, tail, w2);
    int role = coop_world_role();
    if (role == 1 && coop_weather_targets_due()) {
        int8_t t[52];
        for (int i = 0; i < 52; i++) {
            uint64_t ci = coop_weather_climate(i);
            c->v[0] = v0, c->v[1] = v1;
            t[i] = ci ? (int8_t)(int32_t)rt_call(c, GUEST_WEATHER_TARGET, 3, ci, tail, w2) : -1;
        }
        coop_weather_targets_mine(t);
    } else if (role == 2) own = coop_weather_target(climate, own, area);
    c->x[0] = (uint32_t)own;
}
// TASK-121 (coop_rewards.c): what a quest pays here, for the other players. main+0x24f6f7c `bl 0x20986b0` is the event
// action AddOrRemovePouchContent's add (Num >= 1): x1 = &name (a char*), w4 = Num, the rest (x2..x7 and 7 stack words) as the
// node set them; the stack is untouched, so the call runs as it was, with every argument register.
// TASK-135: also w3 = the pouch category (4 = armour; coop/re/fable-135-armour/REPORT.md), the add's result (bool, 0x209a128
// `and w0, w21, #1`: a refused add is no payment) and whether the running event is one whose one-of-a-kind gives stay this
// player's own (a chest each player opens in their own world, Koltin's trades with each player's own gems): see
// event_flow_excluded().
static int event_flow_excluded(Cpu *c);
int plat_mem_read(uint64_t addr, void *out, size_t n);   // platform/platform.h (the runtime lib; not on this file's include path)
static void host_quest_pouch_add(Cpu *c) {
    uint64_t np = c->x[1] ? *(volatile uint64_t *)(uintptr_t)c->x[1] : 0;   // guest address = host address
    char name[48] = "";
    int n = (int)(int32_t)c->x[4], cat = (int)(int32_t)c->x[3];
    if (np) strncpy(name, (const char *)(uintptr_t)np, sizeof name - 1);
    uint64_t res = rt_call(c, GUEST_POUCH_ADD, 8, c->x[0], c->x[1], c->x[2], c->x[3], c->x[4], c->x[5], c->x[6], c->x[7]);
    if (name[0] && (res & 1)) coop_rewards_pouch_add(name, n, cat, cat == 4 ? event_flow_excluded(c) : 0);
    c->x[0] = res;   // after the flow-name calls above (they use x0..x18 as scratch)
}
// TASK-135: the flows the current event has loaded, read as the game's own IncreaseRupee node reads the running one
// (main+0x253d670..0x253d6b8, which compares it with "Npc_Goron018"): ev = [[0x3ada558]+0x58], flows [ev+0xeb8], count
// [ev+0xeb0] (the node indexes it with [ev+0xf18]), each flow's name = *(char **)flow->vt[0x40](flow). Every loaded flow is
// looked at, not only the running one: the add itself runs in the subflow file GetPouchContent, called from the chest's or
// the shop's flow. 1: one of them is a chest (DmF_SY_Treasure*) or Koltin's shop (Npc_NushiShop).
static int event_flow_excluded(Cpu *c) {
    uint64_t mgr = 0, ev = 0, arr = 0, obj = 0, vt = 0, fn = 0, np = 0;
    int32_t cnt = 0;
    if (!plat_mem_read(0x7003ada558ull, &mgr, 8) || !mgr || !plat_mem_read(mgr + 0x58, &ev, 8) || !ev ||
        !plat_mem_read(ev + 0xeb8, &arr, 8) || !arr || !plat_mem_read(ev + 0xeb0, &cnt, 4) || cnt < 1 || cnt > 64) return 0;
    int ex = 0;
    char all[256] = "";
    size_t al = 0;
    for (int i = 0; i < cnt; i++) {
        if (!plat_mem_read(arr + 8ull * (uint64_t)i, &obj, 8) || !obj || !plat_mem_read(obj, &vt, 8) || !vt || !plat_mem_read(vt + 0x40, &fn, 8) || !fn)
            continue;
        uint64_t r = rt_call(c, fn, 1, obj);
        char nm[48] = "";
        if (!r || !plat_mem_read(r, &np, 8) || !np || !plat_mem_read(np, nm, sizeof nm - 1)) continue;
        nm[sizeof nm - 1] = 0;
        if (!strncmp(nm, "DmF_SY_Treasure", 15) || !strcmp(nm, "Npc_NushiShop")) ex = 1;
        if (al + strlen(nm) + 2 < sizeof all) al += (size_t)snprintf(all + al, sizeof all - al, "%s%s", al ? "," : "", nm);
    }
    rt_log("coop: quest rewards: an armour add in event flows [%s]%s", all, ex ? ": a chest or Koltin's shop, stays this player's" : "");
    return ex;
}
// main+0x253d658 `bl 0x21960a0(w0 = delta)`: the event action IncreaseRupee (its only caller); a payment is negative
static void host_quest_rupee_add(Cpu *c) {
    int n = (int)(int32_t)c->x[0];
    c->x[0] = rt_call(c, GUEST_RUPEE_ADD, 1, c->x[0]);
    coop_rewards_rupee_add(n);
}
// main+0x2506680 (event action) / 0x1f31ee0 (Logic node) `bl 0x1a43d9c(manager, w1 quest, w2 step, w3, w4, w5)`: a quest's step
static void quest_step(Cpu *c, int in_event) {
    uint32_t quest = (uint32_t)c->x[1], step = (uint32_t)c->x[2];
    c->x[0] = rt_call(c, GUEST_QUEST_STEP, 6, c->x[0], c->x[1], c->x[2], c->x[3], c->x[4], c->x[5]);
    coop_rewards_step(quest, step, in_event, (int)(c->x[0] & 1));   // TASK-123: 0 = refused (Complete here already)
}
// TASK-123: main+0x2506608 `bl 0xd7405c(manager, &record, w2 quest)` in the event action OneShotChallengeSetStep (run 0x25064e8),
// reached only with IsIgnoreCompletedChallenge: when the quest's record (+0x10, its step) is Complete already the action skips
// the step change (0x2506624 b.eq 0x2506684). x19 is the node; its step name is the char* at [[x19+0x30] & ~3] (0x250663c).
// An event that tries to complete a quest that is Complete here (another player handed it in first) is reported, so a
// hand-in that paid this player is counted as theirs.
#define QUEST_COMPLETE_HASH 0x4c0a63f4u
static void host_quest_step_check(Cpu *c) {
    uint32_t quest = (uint32_t)c->x[2];
    uint64_t node = c->x[19], out = c->x[1];
    c->x[0] = rt_call(c, GUEST_CHALLENGE_FIND, 3, c->x[0], c->x[1], c->x[2]);
    // guest address = host address (as host_quest_pouch_add): the record the game just found, the node's own fields
    uint64_t rec = (c->x[0] & 1) && out ? *(volatile uint64_t *)(uintptr_t)out : 0;
    if (!rec || *(volatile uint32_t *)(uintptr_t)(rec + 0x10) != QUEST_COMPLETE_HASH || !node) return;
    uint64_t sp = *(volatile uint64_t *)(uintptr_t)(node + 0x30) & ~3ull;
    const char *step = sp ? *(const char *volatile *)(uintptr_t)sp : NULL;
    if (step && !strcmp(step, "Complete")) coop_rewards_attempt(quest);
}
// ---- TASK-125: a fused weapon's strip picture (Saito's Claude, 2026-12-02; coop/re/task125/report.md, docs task125-strip-icons.md)
// Cause: the game's held-equipment -> pouch sync 0x282870 runs every frame for each hand slot (w28): it reads the hand's
// Pouch.<kind>.EquipIndex, then writes the live held weapon actor's (x21) Life and, when the live fused part ([x19+0x218],
// x19 = [[x21+0x228]+0x2f8]) differs from Content[EquipIndex].Combined.Name, writes that name there, sets Combined.IsValid
// false and SerialNumber -1 (0x282c94) so the icon capture manager 0x896190 re-captures the slot's picture from its names. It
// never checks that the actor in the hand is the item in that slot. In the game's own strip the world is paused (the strip's
// GamePause stops Link's update, and with it this sync) until the equipment swap is done. In co-op the world runs
// (coop_pause.c), so in the frames between the strip's apply (EquipIndex already the new slot) and the new weapon actor
// in the hand, the sync writes the OLD weapon's fused part and Life into the NEW slot and invalidates it: the manager captures
// that mix (old blade + new boulder, or the previous weapon) and its stamp (0x89c888) marks the slot valid by index, so the
// wrong picture stays; the old weapon's durability can land on the new one too.
// Fix 1 (the cause): a hand slot whose EquipIndex changed while the same actor is still held is mid-swap: the sync skips that
// hand (returns "no slot", the game's own skip at 0x2829dc) until another actor is in the hand, or the slot's names already
// are the held weapon's (a pouch sort moves the index, not the weapon). No timer: the game's own actor change ends it.
// Fix 2 (the stamp): the capture marks a slot valid only when the slot's current Name and Combined.Name are still the ones the
// capture model was made from (the model actor's name, the record's attachment name [rec+0xb0]); otherwise it leaves the slot
// invalid and asks the manager for another scan (mgr+0x1fd45), which captures it again from the current names.
#define EQ_HANDS 9
#define ACTOR_NAME_AT 0x218
static const char *gd_str(Cpu *c, uint64_t gdm, uint64_t ref, uint32_t hash) {
    static uint64_t out;   // guest address = host address
    out = 0;
    if (!(rt_call(c, GUEST_GD_GET_STR, 4, gdm, (uint64_t)(uintptr_t)&out, ref, (uint64_t)hash) & 1) || !out) return NULL;
    return (const char *)(uintptr_t)out;
}
static int gd_combined(Cpu *c, uint64_t gdm, uint64_t ref, uint64_t out16) {
    memset((void *)(uintptr_t)out16, 0, 16);
    return (int)(rt_call(c, GUEST_GD_GET_STRUCT, 4, gdm, out16, ref, 0x42a18401ull) & 1);   // "Combined"
}
static const char *actor_str(uint64_t a) {   // an actor's name, NULL when it doesn't look like one
    if (!a) return NULL;
    uint64_t s = *(volatile uint64_t *)(uintptr_t)(a + ACTOR_NAME_AT);
    if (!s || s >= (1ull << 39)) return NULL;
    const char *n = (const char *)(uintptr_t)s;
    for (int i = 0; i < 64; i++) {
        if (!n[i]) return i >= 3 ? n : NULL;
        if (n[i] < 0x20 || n[i] > 0x7e) return NULL;
    }
    return NULL;
}
static int str_eq(const char *a, const char *b) { return !strcmp(a ? a : "", b ? b : ""); }
static void host_equip_sync_slot(Cpu *c) {
    // per equipment user (the sync's x0, kept as x27 - 0x43a8: it has two callers) and hand slot
    static struct { uint64_t user, last_actor[EQ_HANDS], pending[EQ_HANDS]; int32_t last_index[EQ_HANDS]; } U[4];
    static int said;
    uint64_t gdm = c->x[0], ref = c->x[1], actor = c->x[21], user = c->x[27] - 0x43a8;
    int32_t index = (int32_t)c->x[4];
    uint32_t hand = (uint32_t)c->x[28];
    c->x[0] = rt_call(c, GUEST_POUCH_ENTRY, 5, c->x[0], c->x[1], c->x[2], c->x[3], c->x[4]);
    if (!(c->x[0] & 1) || hand >= EQ_HANDS || !actor) return;
    int u = 0;
    while (u < 4 && U[u].user && U[u].user != user) u++;
    if (u == 4) u = 3;   // more users than ever seen (1.4.3: one): the last entry is reused
    if (U[u].user != user) memset(&U[u], 0, sizeof U[u]), U[u].user = user;
    uint64_t *last_actor = U[u].last_actor, *pending = U[u].pending;
    int32_t *last_index = U[u].last_index;
    if (index != last_index[hand] && actor == last_actor[hand]) pending[hand] = actor;   // the index moved, the hand didn't
    last_index[hand] = index, last_actor[hand] = actor;
    if (!pending[hand]) return;
    if (actor != pending[hand]) { pending[hand] = 0; return; }   // the swap is done: another actor is in the hand
    // the held weapon's fused part, read the way the sync checks it before resolving it (0x2829e8 x22 = [[x21+0x228]+0x208];
    // 0x282b10..0x282b64: the handle at x22+0xb8 (slot) / +0xc0 (id, -1 = none), live when [slot+0x48] == id; the actor is
    // [slot+0x40], not one being deleted ([actor+0x24] 7..11)); its name is [part+0x218] (0x282bf4). Plain reads: the
    // resolver 0x2804d0 itself is only safe after the game's own thread checks (run fix3 faulted in it).
    uint64_t att = *(volatile uint64_t *)(uintptr_t)(actor + 0x228), part = 0;
    uint64_t holder = att ? *(volatile uint64_t *)(uintptr_t)(att + 0x208) : 0;
    if (holder) {
        int32_t id = *(volatile int32_t *)(uintptr_t)(holder + 0xc0);
        uint64_t slot = *(volatile uint64_t *)(uintptr_t)(holder + 0xb8);
        if (id != -1 && slot && slot < (1ull << 39) && *(volatile int32_t *)(uintptr_t)(slot + 0x48) == id) {
            part = *(volatile uint64_t *)(uintptr_t)(slot + 0x40);
            if (part && (uint32_t)(*(volatile int32_t *)(uintptr_t)(part + 0x24) - 7) < 5) part = 0;
        }
    }
    static uint8_t comb[16];
    const char *name = gd_str(c, gdm, ref, 0x25efa387u);   // Content[index].Name
    const char *fused = gd_combined(c, gdm, ref, (uint64_t)(uintptr_t)comb) ? gd_str(c, gdm, (uint64_t)(uintptr_t)comb, 0x25efa387u) : NULL;
    if (name && str_eq(name, actor_str(actor)) && str_eq(fused, part ? actor_str(part) : NULL)) {
        pending[hand] = 0;   // the slot already is the held weapon (a sort): sync as usual
        return;
    }
    if (said++ < 20)
        rt_log("coop: icons: hand %u mid-swap (slot %d is %s+%s, the hand still holds %s+%s): the held-weapon sync waits", hand, index,
               name ? name : "?", fused ? fused : "", actor_str(actor) ? actor_str(actor) : "?", part && actor_str(part) ? actor_str(part) : "");
    c->x[0] = 0;   // the game's own "no slot" path (0x2829dc tbz -> 0x282c58): nothing written for this hand this frame
}
// TASK-131: main+0x1b28320 `bl 0x1b23ed0(att, sender link)` in the target's message handler 0x1b28254 (message 0x09ab0034, sent by the
// player node ExecutePlayerOneTouchBond): x0 = the target's attachment component ([[actor+0x228]+0x120], its actor at [x0+0x18]),
// x1 = the sender's (Link's) link. 0x1b23ed0 accepts it ([att+0x420] = 2) unless the game refuses it (held, already fusing); skipping
// the call is the game's own refusal (nothing written, the request dropped). A display copy of another player's item is refused here and
// claimed from its owner (coop.c coop_fuse_request), the fuse is redone on the grant (items_tick). Its result is not read by the caller.
static void host_fuse_request(Cpu *c) {
    if (coop_fuse_request(c->x[0], c->x[1])) return;
    c->pc = GUEST_FUSE_ACCEPT;
    rt_dispatch(c);
}
// TASK-131: main+0x475c78 `bl 0x4fd1bc(att, weapon)` in the attachment update 0x473ac0 (state 3): attachTo, the one commit of a fuse of a
// thing in the world (the material actor at [x0+0x18], x1 = the weapon or shield). The call as it was (its result is not read: x0 is
// reloaded after it), then co-op is told when it took ([att+0x420] == 4, what QueryIsAttachedAttachmentActor 0x26730c4 reads).
static void host_fuse_commit(Cpu *c) {
    uint64_t att = c->x[0], weapon = c->x[1];
    c->x[0] = rt_call(c, GUEST_FUSE_ATTACH, 2, att, weapon);
    coop_fuse_commit(c, att, weapon);
}
// TASK-131 (run r7, Saito: "when one switches weapon the other player's weapon goes away" on the switcher's screen; Fable static read
// coop/re/fuse/figure-weapon-vanish.md, checked by Saito's Claude 2026-12-02): the figure (CoopPeer_*) carries PouchPlayer's AI root
// (build_coop_peer.py takes AIInfoRef from the look), whose node SelectorPouchPlayer (execute 0x27918e0) calls 0x2791ee0 every frame:
// when THIS game's pouch EquipIndex changed (a global GameData change list, not per actor) it re-equips the node's own actor from
// this game's pouch (0x2793338 -> 0x1b6cd78 / 0x1b70a04, pouch actors drawn in another scene): Link's swap blanked the figure's
// weapon. main+0x2791910 `bl 0x2791ee0(node)` (its only caller; 0x2791ee0 is the only caller of 0x2793338): skipped when the node's
// actor [[[node+8]+8]+0x1f8] is a figure (its gear comes from its player's lines), called as before for anyone else (the result is
// not read by the caller).
static void host_pouch_player_sync(Cpu *c) {
    uint64_t node = c->x[0], n8 = node ? *(volatile uint64_t *)(uintptr_t)(node + 8) : 0;
    uint64_t n88 = n8 ? *(volatile uint64_t *)(uintptr_t)(n8 + 8) : 0, actor = n88 ? *(volatile uint64_t *)(uintptr_t)(n88 + 0x1f8) : 0;
    if (actor && coop_is_figure(actor)) return;
    c->pc = GUEST_POUCH_PLAYER_SYNC;
    rt_dispatch(c);
}
static void host_icon_stamp(Cpu *c) {
    static int said;
    uint64_t gdm = c->x[0], comb = c->x[2], sp = c->sp;
    uint64_t rec = *(volatile uint64_t *)(uintptr_t)(sp + 0x1b0), mgr = *(volatile uint64_t *)(uintptr_t)(sp + 0x1b8);
    uint64_t ref = sp + 0x290;   // Content[slot] (0x89c834)
    uint64_t keep[4] = {c->x[0], c->x[1], c->x[2], c->x[3]};
    const char *name = gd_str(c, gdm, ref, 0x25efa387u), *fused = gd_str(c, gdm, comb, 0x25efa387u);
    uint64_t model = mgr ? rt_call(c, GUEST_HANDLE_ACTOR, 2, mgr + 0x1fd20, 1) : 0;
    uint64_t attp = rec ? *(volatile uint64_t *)(uintptr_t)(rec + 0xb0) : 0;
    const char *base = actor_str(model), *att = attp ? (const char *)(uintptr_t)attp : NULL;
    if (base && name && str_eq(name, base) && str_eq(fused, att)) {
        c->x[0] = rt_call(c, GUEST_GD_SET_BOOL, 4, keep[0], keep[1], keep[2], keep[3]);
        return;
    }
    if (!base || !name) {   // the model or the slot couldn't be read: the game's own stamp (never seen; logged)
        if (said++ < 20) rt_log("coop: icons: capture stamp unchecked (model %s, slot %s)", base ? base : "?", name ? name : "?");
        c->x[0] = rt_call(c, GUEST_GD_SET_BOOL, 4, keep[0], keep[1], keep[2], keep[3]);
        return;
    }
    if (said++ < 20)
        rt_log("coop: icons: picture of %s+%s not kept: the slot is %s+%s now (captured again)", base, att ? att : "", name, fused ? fused : "");
    *(volatile uint8_t *)(uintptr_t)(mgr + 0x1fd45) = 1;   // the manager scans for invalid slots again
    c->x[0] = 0;
}
static void host_quest_step_event(Cpu *c) { quest_step(c, 1); }
static void host_quest_step_logic(Cpu *c) { quest_step(c, 0); }
static void host_glue_made(Cpu *c) {
    uint64_t j = rt_call(c, GUEST_JOINT_CREATE, 2, c->x[0], c->x[1]);
    coop_glue_made(j);
    c->x[0] = j;
}
// main+0x4702c8 `bl 0x1916830(world, desc)` in the receiver update 0x46fe60: Autobuild's queued bond (Fable autobuild-re, checked
// 2026-11-30: x25 = rbA, x26 = rbB, stored in the desc at +0x10/+0x18; x24 = the bond request, frameA at +0x30, frameB at +0x60, the
// two frames passed to 0x8063ec just before). The bodies and B in A are noted as the finalise hook does, then the joint is made.
static void host_glue_made_ab(Cpu *c) {
    coop_glue_frames(c->x[25], c->x[26], c->x[24] + 0x30, c->x[24] + 0x60);
    host_glue_made(c);
}
// main+0x9fa91c `bl 0x9fb82c(node, on, 0)` in the on/off node's decision 0x9fa28c (Fable loose-device-re 2026-11-30): the one call that
// switches a device, whatever the cause. A hit on a loose device never becomes a message (its damage update sets [gear+0x8d] bit 3, the
// gear update makes the player its energy user and asks a one-frame toggle, [gear+0x8d] bit 1); a message switch still has its request
// bits on the node ([node+0x40] & 3, [node+0x9c] & 0x80). The call as it was; a switch that took (the on bit [node+0x9a] & 1 = w1) and
// came from no message goes to devices2.
// TASK-175 (coop_triggers.inc): the live map logic groups. main+0x4b90c / 0x4b968 `bl 0x504d4(mgr, ...)` in the Banc loader
// 0x4b680 make a group from an AiGroups entry (x0..x6 as the site set them; the group comes back in x0); main+0x2aeac44 is the
// first load of the group destructor 0x2aeac28 (`ldr x0, [x0, #0x20]`, x30 saved by its prologue): the group leaves the list
// before its sub-object (bindings, nodes) is deleted, then the load is done here.
void coop_trg_group(uint64_t g, int alive);
static void host_trg_group_new(Cpu *c) {
    c->x[0] = rt_call(c, GUEST_GROUP_MAKE, 7, c->x[0], c->x[1], c->x[2], c->x[3], c->x[4], c->x[5], c->x[6]);
    coop_trg_group(c->x[0], 1);
}
// TASK-177: the glide node's enter and leave each begin with 0x6bc918(node) = the node's actor [[[node+8]+8]+0x1f8]; done here
// (the replaced call), then the glider's state goes to coop_peer.inc.
void coop_glide(uint64_t actor, int on);
static uint64_t glide_node_actor(uint64_t node) {
    uint64_t a = *(volatile uint64_t *)(uintptr_t)(node + 8);
    a = *(volatile uint64_t *)(uintptr_t)(a + 8);
    return *(volatile uint64_t *)(uintptr_t)(a + 0x1f8);
}
static void host_glide_on(Cpu *c) { c->x[0] = glide_node_actor(c->x[0]); coop_glide(c->x[0], 1); }
static void host_glide_off(Cpu *c) { c->x[0] = glide_node_actor(c->x[0]); coop_glide(c->x[0], 0); }
static void host_trg_group_del(Cpu *c) {
    coop_trg_group(c->x[0], 0);
    c->x[0] = *(volatile uint64_t *)(uintptr_t)(c->x[0] + 0x20);
}
static void host_dev_switch(Cpu *c) {
    uint64_t node = c->x[0];
    int on = (int)(c->x[1] & 1);
    uint8_t m40 = *(volatile uint8_t *)(uintptr_t)(node + 0x40), m9c = *(volatile uint8_t *)(uintptr_t)(node + 0x9c), g8d = 0;
    uint64_t actor = 0, gear = 0;
    uint64_t n8 = *(volatile uint64_t *)(uintptr_t)(node + 8), n88 = n8 ? *(volatile uint64_t *)(uintptr_t)(n8 + 8) : 0;
    actor = n88 ? *(volatile uint64_t *)(uintptr_t)(n88 + 0x1f8) : 0;
    uint64_t comps = actor ? *(volatile uint64_t *)(uintptr_t)(actor + 0x228) : 0;
    gear = comps ? *(volatile uint64_t *)(uintptr_t)(comps + 0x530) : 0;
    if (gear) g8d = *(volatile uint8_t *)(uintptr_t)(gear + 0x8d);
    uint64_t r = rt_call(c, GUEST_DEV_SWITCH, 3, c->x[0], c->x[1], c->x[2]);
    c->x[0] = r;
    int now = *(volatile uint16_t *)(uintptr_t)(node + 0x9a) & 1;
    coop_dev_switched(actor, on, now, m40, m9c, g8d);
}

static void host_pose_sync(Cpu *c) {
    uint64_t actor = c->x[0], out = c->x[1];
    if (!coop_pose_pinned(actor)) {   // nearly every actor, and every one while nothing is pinned: straight on (a tail
        c->pc = GUEST_POSE_FROM_BODY;   // call, as the game's own bl would; TASK-046 review: the hook is on every actor)
        rt_dispatch(c);
        return;
    }
    uint64_t r = rt_call(c, GUEST_POSE_FROM_BODY, 2, actor, out);
    coop_pose_override(actor, out);
    c->x[0] = r;
}

// main+0x3f8644 `ldr x19, [sp, #0x170]` in the map layout build 0x3f1db0, right after its GerudoChara pool (0x3f84f0..0x3f8634,
// the pattern copied: find, else allocate 0x98 from [sp+0x168] and copy the template part, append its pane): [sp+0x170] = the
// icon builder O, [sp+0x168] its heap. The replaced load, then the dots' parts are made (rt_calls: every register kept).
static void host_mapdots_build(Cpu *c) {
    uint64_t keep[32], nzcv = c->nzcv, o = *(volatile uint64_t *)(uintptr_t)(c->sp + 0x170);
    uint64_t heap = *(volatile uint64_t *)(uintptr_t)(c->sp + 0x168);
    memcpy(keep, c->x, sizeof keep);
    coop_mapdots_build(c, o, heap);
    // TASK-142: the map screen M = 0x3f1cf4's x20, saved by 0x3f2060's prologue at [sp+0x800] here (sp lowered 0x80 + 0x790)
    coop_hudlabel_build(c, o, heap, *(volatile uint64_t *)(uintptr_t)(c->sp + 0x800));
    memcpy(c->x, keep, sizeof keep), c->nzcv = nzcv;
    c->x[19] = o;   // the replaced instruction
}

// main+0x731244 `ldr x9, [x0, #0x1010]` in the marker update 0x731220 (after its prologue; x0 = O), every map and minimap frame.
// One game call per other player (the layer test 0x401ad0, rt_call: every register kept), then the replaced load.
static void host_mapdots_frame(Cpu *c) {
    uint64_t keep[32], nzcv = c->nzcv, o = c->x[0];
    memcpy(keep, c->x, sizeof keep);
    coop_mapdots_frame(c, o);
    coop_hudlabel_frame(c, o);   // TASK-142: the connection label above the minimap
    memcpy(c->x, keep, sizeof keep), c->nzcv = nzcv;
    c->x[9] = *(volatile uint64_t *)(uintptr_t)(o + 0x1010);
}

// TASK-180: the travelers' and dragons' managers, after their update's prologue (x0 = the manager); every register kept, then
// the replaced load.
void coop_travelers_frame(Cpu *c, uint64_t m);   // coop_travelers.inc
void coop_dragons_frame(Cpu *c, uint64_t m);
static void host_travelers(Cpu *c) {
    uint64_t keep[32], nzcv = c->nzcv, m = c->x[0];
    memcpy(keep, c->x, sizeof keep);
    coop_travelers_frame(c, m);
    memcpy(c->x, keep, sizeof keep), c->nzcv = nzcv;
    c->x[8] = *(volatile uint64_t *)(uintptr_t)(m + 0x78);
}
static void host_dragons(Cpu *c) {
    uint64_t keep[32], nzcv = c->nzcv, m = c->x[0];
    memcpy(keep, c->x, sizeof keep);
    coop_dragons_frame(c, m);
    memcpy(c->x, keep, sizeof keep), c->nzcv = nzcv;
    c->x[8] = *(volatile uint8_t *)(uintptr_t)(m + 0x41);
}

int coop_hit_refused(uint64_t attacker, uint64_t target, uint64_t sensor);   // coop.c (TASK-134)
void coop_hit_filled_by(uint64_t record, uint64_t attacker, uint64_t target);   // coop.c (TASK-134): an arrow of ours on a figure -> its player
// TASK-134 (Fable static read coop/re/task134-hits/report.md): the Tg pass 0x1a56930 is the one producer of hit records on every
// non-player target (Link has his own pass 0x303a70). At 0x1a57148 it asks the gate 0x1a52548 (w0 1 = the hit counts): [x2] the
// attacker (the actor owning the attack sensor), x3 the attack sensor, [x5] the target. A display copy's attack on anything here
// is refused (its owner's world already counted it: no double damage); otherwise the call as it was, and the pair is kept for
// the fill that follows on this thread (0x1a57178 fill 0x1a56360(x0 the record, ...), then count += 1).
static __thread uint64_t t_hit_att, t_hit_tgt;
static void host_hit_gate(Cpu *c) {
    uint64_t att = 0, tgt = 0;
    if (c->x[2]) att = *(volatile uint64_t *)(uintptr_t)c->x[2];
    if (c->x[5]) tgt = *(volatile uint64_t *)(uintptr_t)c->x[5];
    if (coop_hit_refused(att, tgt, c->x[3])) { c->x[0] = 0; return; }
    t_hit_att = att, t_hit_tgt = tgt;
    c->pc = GUEST_HIT_GATE;
    rt_dispatch(c);
}
static void host_hit_fill(Cpu *c) {
    uint64_t rec = c->x[0];
    uint64_t r = rt_call(c, GUEST_HIT_FILL, 4, c->x[0], c->x[1], c->x[2], c->x[3]);
    coop_hit_filled_by(rec, t_hit_att, t_hit_tgt);
    t_hit_att = t_hit_tgt = 0;
    c->x[0] = r;
}

// TASK-134: after a bow shot made it, 0x1b76274 runs 0x1b78bb0(eu): the shot's bookkeeping, which writes the game's own GameData
// (hash 0x90b81999 at 0x1b78c5c..; the player's arrows). Another player's figure fires through the same 0x1b76274 (coop.c
// figure_shoot): for its EquipmentUser that call is skipped, so a figure's shot never touches this player's game data.
static void host_after_shot(Cpu *c) {
    if (coop_figure_eu(c->x[0])) return;
    c->pc = GUEST_AFTER_SHOT;
    rt_dispatch(c);
}

static void host_hit(Cpu *c) {
    hit_hook_step(c);
    c->pc = GUEST_HIT_CONSUME;
    rt_dispatch(c);
}

// main+0x43ae48 and main+0xa70c20 `bl 0x461500`: x0 the record, x1 its actor, x2 (s0 the step)
static void host_refresh(Cpu *c) {
    uint64_t rec = c->x[0];
    coop_target_before_refresh(rec);
    rt_call(c, GUEST_REFRESH, 3, rec, c->x[1], c->x[2]);
    coop_target_after_refresh(rec);
}

// main+0x461e88 `mov x20, x0` in f_7000461e54: x0 points to the link to an actor, x1 is where its place goes. When the
// place is ours, the game's own answer goes to a spare.
static void host_actor_pos(Cpu *c) {
    uint64_t link = *(uint64_t *)(uintptr_t)c->x[0];
    static __thread float spare[4];
    c->x[20] = c->x[0];
    if (coop_target_actor_pos(link, c->x[1])) c->x[1] = (uint64_t)(uintptr_t)spare;
}

// main+0x92a378 `bl 0x92ac0c`: x0 a perceived thing, x8 where the point on it an enemy looks at goes
static void host_look(Cpu *c) {
    uint64_t thing = c->x[0], out = c->x[8];
    rt_call(c, GUEST_LOOK, 1, thing);
    coop_target_look(thing, out);
}

// main+0x45c0b0 `ldr x22, [x0, #0x30]` in the perception update f_700045b930: the thing a sensor picked up
static void host_perceive(Cpu *c) {
    uint64_t t = *(uint64_t *)(uintptr_t)(c->x[0] + 0x30);
    c->x[22] = t ? coop_target_perceived(*(uint64_t *)(uintptr_t)(c->x[19] + 0xb0), t) : 0;
}

// main+0x45bb40 `ldrsw x8, [x19, #0x60]` in f_700045b930, after the sensors
static void host_sensed(Cpu *c) {
    coop_target_sensed(c);
    c->x[8] = (uint64_t)(int64_t)*(int32_t *)(uintptr_t)(c->x[19] + 0x60);
}

// main+0x440424 `sub w13, w10, w8` in Link's life component f_70004400b0: x9 the life word, w10 its value before, w8 the
// damage. The original's difference, except that in co-op a hit that would leave Link at 0 leaves one quarter.
static void host_life(Cpu *c) {
    c->x[13] = (uint32_t)coop_life_step(c->x[9], (int32_t)c->x[10], (int32_t)c->x[8]);
}

// main+0x4c7b18 `bl 0x2b231cc` in Link's update: x0 his event component, x1 the event (only here the Game Over's
// descriptor), x19 Link. The request always goes on (TASK-141: the game's own Game Over, death animation and screen as
// in solo); coop.c notes the death so that the screen's Retry becomes the co-op one.
static void host_game_over(Cpu *c) {
    if (c->x[1] == GAME_OVER_EVENT) coop_game_over(c->x[19]);
    rt_call(c, GUEST_EVENT_REQUEST, 2, c->x[0], c->x[1]);
}

// main+0x2587aa8 `bl 0xd3e670` (set a GameData String16 by name hash: x0 the manager, x1 &text, w2 the hash), the only
// place the Game Over flow's EventSetEventResult writes Sequence_EventResult (hash 0x6000f875; static RE
// coop/re/fable-141-death/report3.md). In co-op a "Retry" is written as "" and coop.c reserves the map change to the save
// point: the Sequence's EventToMain then reloads there with the current GameData (no save load) (TASK-141).
static void host_event_result(Cpu *c) {
    static const char *const empty = "";   // the text pointer the guest reads (the runtime's memory is the guest's)
    uint64_t pv = c->x[1];
    const char *text = pv ? *(const char *const *)(uintptr_t)pv : NULL;   // guest memory is mapped 1:1, as everywhere here
    if ((uint32_t)c->x[2] == 0x6000f875u && text && coop_retry(text))
        c->x[1] = (uint64_t)(uintptr_t)&empty;
    rt_call(c, GUEST_SET_STRING16, 3, c->x[0], c->x[1], c->x[2]);
}

// main+0xeb5ac8 `bl 0x7d4310` in SeqOneShotRequestPause: x0 the hash of its PauseType. The co-op Retry's EventToMain
// branch asks for GameOverPause (0xb5b0a658) again while the flow's request still holds it (reference counted,
// ChangeBanc releases one): that one request becomes hash 0 (no such type, the node requests nothing) (TASK-141).
static void host_seq_pause(Cpu *c) {
    uint64_t h = rt_call(c, GUEST_SEQ_PAUSE_HASH, 2, c->x[0], c->x[1]);
    if ((uint32_t)h == 0xb5b0a658u && coop_retry_pause()) h = 0;
    c->x[0] = h;
}

// main+0x22e146c / 0x22e14cc / 0x22e152c `bl 0x1b738e4(eu, &args, slot, 0, 0, 0)`: EventPlayerDie's drop step 0x22e13c0
// asks Link's EquipmentUser to drop his worn weapon (slot 0), shield (4) and bow (3). In a co-op death the request is
// skipped (coop.c coop_death_keeps_gear, TASK-167: the co-op Retry loads no save, so a dropped piece was lost); otherwise the
// original runs with the same arguments. The callers read no result.
static void host_death_gear_drop(Cpu *c) {
    if (coop_death_keeps_gear((int)(uint32_t)c->x[2])) return;
    rt_call(c, GUEST_GEAR_DROP_REQUEST, 6, c->x[0], c->x[1], c->x[2], c->x[3], c->x[4], c->x[5]);
}

__attribute__((constructor)) static void coop_hooks_register(void) {
    rt_register_host(HOST_GAME_OVER, host_game_over);
    rt_register_host(HOST_AI_STEP, host_ai_step);
    rt_register_host(HOST_ITEM_PICKUP_CHECKED, host_item_pickup_checked);
    rt_register_host(HOST_ITEM_PICKUP, host_item_pickup);
    rt_register_host(HOST_ITEM_RELEASE, host_item_release);
    rt_register_host(HOST_ITEM_DROPPED, host_item_dropped);   // TASK-130
    rt_register_host(HOST_GEAR_DROPPED, host_gear_dropped);   // TASK-130
    rt_register_host(HOST_ITEM_BLOOM, host_item_bloom);
    rt_register_host(HOST_ITEM_DIED, host_item_died);
    rt_register_host(HOST_ACTOR_CREATED, host_actor_created);   // TASK-088
    rt_register_host(HOST_GLUE_MADE, host_glue_made);   // PROP-011
    rt_register_host(HOST_ANIM_SET, host_anim_set);   // character models in cutscenes (2026-11-30)
    rt_register_host(HOST_GLUE_MADE_AB, host_glue_made_ab);   // Autobuild's bonds (2026-11-30)
    rt_register_host(HOST_BANC_UPDATE, host_banc_update);   // the ground around the others (2026-11-30)
    rt_register_host(HOST_DEV_SWITCH, host_dev_switch);   // a loose device's hit switch (2026-11-30)
    rt_register_host(HOST_TRG_GROUP_NEW, host_trg_group_new);   // TASK-175: live map logic groups
    rt_register_host(HOST_TRG_GROUP_DEL, host_trg_group_del);
    rt_register_host(HOST_GLIDE_ON, host_glide_on);   // TASK-177: the glider opens / closes
    rt_register_host(HOST_GLIDE_OFF, host_glide_off);
    rt_register_host(HOST_SET_TIME, host_set_time);   // TASK-117: a rest skips the time for everyone
    rt_register_host(HOST_CLOCK_UPDATE, host_clock_update);   // TASK-117: the reference applies another player's rest
    rt_register_host(HOST_QUEST_POUCH_ADD, host_quest_pouch_add);   // TASK-121: what a quest pays here
    rt_register_host(HOST_QUEST_RUPEE_ADD, host_quest_rupee_add);
    rt_register_host(HOST_QUEST_STEP_EVENT, host_quest_step_event);
    rt_register_host(HOST_QUEST_STEP_LOGIC, host_quest_step_logic);
    rt_register_host(HOST_QUEST_STEP_CHECK, host_quest_step_check);   // TASK-123
    rt_register_host(HOST_EQUIP_SYNC_SLOT, host_equip_sync_slot);   // TASK-125
    rt_register_host(HOST_ICON_STAMP, host_icon_stamp);   // TASK-125
    rt_register_host(HOST_FUSE_REQUEST, host_fuse_request);   // TASK-131
    rt_register_host(HOST_FUSE_COMMIT, host_fuse_commit);     // TASK-131
    rt_register_host(HOST_POUCH_PLAYER_SYNC, host_pouch_player_sync);   // TASK-131
    rt_register_host(HOST_WEATHER_TARGET, host_weather_target);   // TASK-133
    rt_register_host(HOST_DROP_RELEASE, host_drop_release);   // TASK-137
    rt_register_host(HOST_EVENT_RESULT, host_event_result);   // TASK-141: the co-op Retry
    rt_register_host(HOST_SEQ_PAUSE, host_seq_pause);         // TASK-141
    rt_register_host(HOST_DEATH_GEAR_DROP, host_death_gear_drop);   // TASK-167: a co-op death keeps the worn gear
    rt_register_host(HOST_MAPDOTS_BUILD, host_mapdots_build);   // TASK-114
    rt_register_host(HOST_MAPDOTS_FRAME, host_mapdots_frame);   // TASK-114
    rt_register_host(HOST_TRAVELERS, host_travelers);   // TASK-180
    rt_register_host(HOST_DRAGONS, host_dragons);       // TASK-180
    rt_register_host(HOST_GLUE_FRAMES, host_glue_frames);
    rt_register_host(HOST_GLUE_UNBOND, host_glue_unbond);
    rt_register_host(HOST_GLUE_DESTROYED, host_glue_destroyed);
    rt_register_host(HOST_PLAYER_HOLD, coop_pause_player_hold);   // TASK-126: Link keeps his held buttons in menus
    rt_register_host(HOST_CAN_THROW_MATERIAL, coop_pause_can_throw_material);   // TASK-146: no material taken up while the strip is open
    rt_register_host(HOST_THROWBOX_TIDY, coop_pause_throwbox_tidy);   // TASK-146: the pick isn't tidied away during the strip
    rt_register_host(HOST_AFTER_SHOT, host_after_shot);   // TASK-134: a figure's shot leaves this game's data alone
    rt_register_host(HOST_HIT_GATE, host_hit_gate);   // TASK-134: display copies' attacks refused here
    rt_register_host(HOST_HIT_FILL, host_hit_fill);   // TASK-134: our arrow's hit on another player's figure goes to them
    rt_register_host(HOST_STRIP_SIGNALS, coop_pause_strip_signals);   // TASK-146: the strip's signals reach Link after it
    rt_register_host(HOST_GEAR_USER, host_gear_user);
    rt_register_host(HOST_GEAR_USER_BUILD, host_gear_user_build);
    rt_register_host(HOST_DEV_GROUP, host_dev_group);   // devices2: a glued group switched
    rt_register_host(HOST_DEV_MSG, host_dev_msg);   // devices2: the game switched a device
    rt_register_host(HOST_POSE_SYNC, host_pose_sync);
    rt_register_host(HOST_WORLD_CALC, host_world_calc);
    rt_register_host(HOST_WORLD_CALC2, host_world_calc2);
    rt_register_host(HOST_WEAPON_THROWN, host_weapon_thrown);
    rt_register_host(HOST_BATTERY, host_battery);
    rt_register_host(HOST_SHOT, host_shot);
    rt_register_host(HOST_SHOT_END, host_shot_end);
    rt_register_host(HOST_SHOT_WHY, host_shot_why);
    rt_register_host(HOST_HIT, host_hit);
    rt_register_host(HOST_LIFE, host_life);
    rt_register_host(HOST_LOOK, host_look);
    rt_register_host(HOST_ACTOR_POS, host_actor_pos);
    rt_register_host(HOST_REFRESH, host_refresh);
    rt_register_host(HOST_PERCEIVE, host_perceive);
    rt_register_host(HOST_SENSED, host_sensed);
}

#endif
