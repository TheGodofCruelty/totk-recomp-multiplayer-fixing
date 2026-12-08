// The drop spawner hook, owned by the co-op (TASK-150: moved here out of Saito QoL's qol.c, which the public add-on does not
// carry; TASK-137 needs the hook with or without QoL).
//
// Drops (1.4.3; qol.c's header has the whole layout): the spawner 0x1c78060(mgr, dropper actor, actor info, list, reserve) is
// called once per drop at main+0x1c77c78 (0x1c77af8: a break, reserve 0, the items are made now) and main+0x1c77dc0
// (0x1c77d0c: an ore boulder's load in every game, reserve != 0: the items are made hidden into the reserve slot and appear
// at the release, coop_hooks.c host_drop_release). List: +0 u32 entry count, +8 the entries, 0xc8 bytes each: +0 the item's
// name (char *), +0xb8 s8 how many to spawn. The dropper's name is [actor+0x18].
//
// Site (patch set coopdrop, recomp/patches-v143.txt): both bl 0x1c78060 -> page+0xe30 (the slot qol.c had for it).
// host_drop_spawn calls the spawner itself (the replaced work); then TASK-137: the ores a deposit or a boulder dropped here go
// to the other players (coop.c coop_ore_dropped / coop_ore_reserved), counted from the list as the spawner used it.
// With QoL in the build, qol.c registers coop_drop_wrap: it changes the list (multipliers, swaps), runs the spawn and puts the
// list back, so the ores shared are the multiplied ones, as before the move.
#include <stdint.h>
#include <string.h>

#include "cpu.h"
#include "host.h"

#if __has_include("patches.h")
#include "patches.h"
#endif

#define CD_ENTRY_SIZE 0xc8
#define CD_MAX_ENTRIES 64
#define CD_NAME_MAX 128

static int cd_starts(const char *s, const char *p) { return !strncmp(s, p, strlen(p)); }

// TASK-137: 1 an ore deposit, 2 an ore boulder, 0 neither (by actor name; qol.c's D_ORE / D_BOULDER are these)
int coop_mining_kind(const char *n) {
    if (cd_starts(n, "Obj_Mineral")) return 1;
    if (cd_starts(n, "Obj_LiftRock") || !strcmp(n, "AsbObj_RockParts_C_S_01") || !strcmp(n, "AsbObj_RockParts_C_S_05") ||
        !strcmp(n, "AsbObj_SharpRock_A_S_01"))
        return 2;
    return 0;
}

// set by qol.c when the build has it: wraps the spawn (spawn(c) does it, with c's registers as the hook got them)
void (*coop_drop_wrap)(Cpu *c, void (*spawn)(Cpu *c));

#ifdef RT_PATCH_PAGE
#define HOST_DROP_SPAWN (RT_PATCH_PAGE + 0xe30)
#define G(a) (0x7000000000ULL + (a))

void coop_ore_dropped(uint64_t dropper, const char *item, int n);               // coop.c (TASK-137)
void coop_ore_reserved(uint64_t dropper, const char *item, int n, int first);   // coop.c (TASK-137)

static int cd_name(uint64_t p, char *out) {   // a guest string, copied bounded
    if (!p) return 0;
    const char *s = (const char *)(uintptr_t)p;
    size_t n = strnlen(s, CD_NAME_MAX - 1);
    memcpy(out, s, n);
    out[n] = 0;
    return n > 0;
}

static void spawn_and_share(Cpu *c) {
    uint64_t a0 = c->x[0], a1 = c->x[1], a2 = c->x[2], list = c->x[3], a4 = c->x[4];
    c->x[0] = rt_call(c, G(0x1c78060), 5, a0, a1, a2, list, a4);
    char dn[CD_NAME_MAX], item[CD_NAME_MAX];
    if (!a1 || !cd_name(LD64(a1 + 0x18), dn) || !coop_mining_kind(dn) || !list) return;
    uint32_t n = LD32(list);
    if (n > CD_MAX_ENTRIES) return;
    // the list as the spawner used it (QoL's multiplied counts, put back only after this returns)
    uint64_t f = LD64(list + 8);
    if (a4) coop_ore_reserved(a1, NULL, 0, 1);   // a new reserve for this boulder: what it noted before is gone
    for (uint32_t i = 0; f && i < n; i++, f += CD_ENTRY_SIZE) {
        int8_t cnt = *(int8_t *)(uintptr_t)(f + 0xb8);
        if (cnt > 0 && cd_name(LD64(f), item)) a4 ? coop_ore_reserved(a1, item, cnt, 0) : coop_ore_dropped(a1, item, cnt);
    }
}

// main+0x1c77c78 / 0x1c77dc0 `bl 0x1c78060`: x1 the dropper, x3 the list, x4 the reserve slot
static void host_drop_spawn(Cpu *c) {
    void (*wrap)(Cpu *, void (*)(Cpu *)) = coop_drop_wrap;
    if (wrap) wrap(c, spawn_and_share);
    else spawn_and_share(c);
}

__attribute__((constructor)) static void coop_drops_register(void) { rt_register_host(HOST_DROP_SPAWN, host_drop_spawn); }
#endif
