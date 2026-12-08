// TASK-171: which staying breaks come back, by the game's own reset type of their placement key (the game, coop.c, and the
// server, coop_relay.c, decide the same way).
//
// A staying break is a placed thing whose 64-bit placement key the game set when it broke (TASK-058). Each key has a reset type
// in GameDataList (Bool64bitKey ResetTypeValue, kept in the manager's table entry {key, reset type +8, value +0xc}): a bit mask
// of the game's reset causes, the enum `ResetType` of the sequence node SeqExecuteResetGameData. That node only does
// `[GameData manager + 0xcb8] |= 1 << ResetType` (main+0x1fdcba8), and the manager's update clears every set key whose reset type
// has a bit of that mask (main+0xa776ac: entries +0xc60, count +0xc58, test `[entry + 8] & mask`). The enum's values, read from
// the immediates in the game's Sequence/*.module.ainb (1.4.3):
//   0 cOnSceneChange (ChangeBanc)          1 cOnGameDayChange (ResetGameDataOnDayChange)   2 cOptionReset
//   3 cOnBloodyMoon (BloodyMoon)            4 cOnStartNewData (NormalTitle)                 5 cOnGameDayChangeRandom
//   6 cOnSceneInitialize                    7 cZonauEnemyRespawnTimer                       9 cOnStartNewDataOnly
//   8 (no sequence module names it): on 100,751 keys, every material: ores, fruit, mushrooms, plants (336 = 16|64|256)
// The reset types of the 130,375 keys: 336 materials (incl. every Obj_Mineral* ore deposit), 88 = 8|16|64 overworld enemies
// (Blood Moon), 80 = 16|64 cracked walls, sky vines, chests (only a new game resets them: they stay), 90 / 82 (day change),
// 208 = 16|64|128 Zonai constructs. So a key with any of the bits 1, 3, 5, 7, 8 is one the game itself brings back during play;
// one with only new-game/scene-initialise/option bits stays for good. Co-op forgets the first kind at a Blood Moon (Saito,
// 2026-12-05: "ore deposits must respawn at a Blood Moon") and keeps the second.
#ifndef COOP_BREAK_RESET_H
#define COOP_BREAK_RESET_H

#include <stdint.h>

#define COOP_RESET_DAY_CHANGE (1u << 1)          // cOnGameDayChange
#define COOP_RESET_BLOOD_MOON (1u << 3)          // cOnBloodyMoon
#define COOP_RESET_DAY_CHANGE_RANDOM (1u << 5)   // cOnGameDayChangeRandom
#define COOP_RESET_ZONAI_TIMER (1u << 7)         // cZonauEnemyRespawnTimer
#define COOP_RESET_MATERIAL (1u << 8)            // the materials' respawn (ores, plants)
#define COOP_RESET_RESPAWNS (COOP_RESET_DAY_CHANGE | COOP_RESET_BLOOD_MOON | COOP_RESET_DAY_CHANGE_RANDOM | COOP_RESET_ZONAI_TIMER | COOP_RESET_MATERIAL)

#define COOP_RESET_NO_KEY 0x80000000u   // a placement the game's table has no key for (not a game bit: stays)

// 1: a staying break with this key reset type comes back (forgotten at a Blood Moon); 0: it stays broken. 0 (unknown) stays.
static inline int coop_break_respawns(uint32_t reset_type) { return (reset_type & COOP_RESET_RESPAWNS) != 0; }

#endif
