// Co-op line (TASK-152: moved out of resolution.c as it was): room in the game's heaps for the other players' live areas
// (TASK-123). resolution.c tex_heap_extra_kib calls coop_tex_heap_kib (vk_line_hooks.h) and memory.c
// res_coop_pool_extra_bytes (host.h); coop_off.c stands in for both without co-op.
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "cfg.h"
#include "coop_player.h"   // COOP_MAX_PLAYERS: the co-op texture heap (TASK-123)
#include "host.h"
#include "vk_line_hooks.h"

// Co-op (TASK-123, Saito 2026-12-01): each other player's surroundings stay loaded in this game (PROP-010's live areas, a
// load centre per player: coop_peer.inc centre_set), so things between players look right at any distance. Their world
// textures stream into the same TextureHeap, which the game sizes for ONE area: a far-away player's area (~146 MiB measured,
// guest on the Great Sky Island, host in Eldin 4.2 km away) left under 2 % free, and the game's memory check (0x580858, free
// < 2 % of TextureHeap) started its panic Blood Moon (DmF_SY_WorldResetForMemoryShortage) seconds after a join. The heap is
// sized at start and players join later, so room for the most other players a session has (COOP_MAX_PLAYERS - 1) is reserved
// whenever co-op is on; RAM is committed only as their areas load (memory.c), VRAM does not change (measured). Saito chose
// 512 MiB per area (room for denser places than the one measured). Not with TOTK_PEER_CENTRES=0 (no live areas).
#define COOP_AREA_TEX_MB 512
// Hotfix 2026-12-01 evening (3 players, Saito + Dani + Josh): a remote area holds the same kind of textures as this game's own,
// so its room scales with what the game's own textures need: x (the shipped heap + this game's own growth) / the shipped heap,
// i.e. x7.7 with HDPacks 4K (512 MiB was sized from ~146 MiB measured with the game's own textures). System RAM, committed only
// as areas load (TASK-123: VRAM unchanged).
static int coop_areas_on(void) {
    const char *c = cfg_get("TOTK_COOP"), *pc = cfg_get("TOTK_PEER_CENTRES");
    return c && (!strncmp(c, "host:", 5) || !strncmp(c, "join:", 5)) && !(pc && *pc == '0');
}
// The same evening: a 3-player join crashed with "MapPhysicalMemory ... failed 0x10801" (the application pool full: heap 8.5 GiB,
// mapped 1.08 GiB of a 9.6 GiB pool) and a FATAL access violation after it. The remote areas also take the game's mapped memory
// (streaming, map sections, actors), outside the heaps, and co-op had added none. Room per other player in the pool; a limit,
// not an allocation (pages are used only when the game maps them).
#define COOP_AREA_POOL_MB 1024
uint64_t res_coop_pool_extra_bytes(void) {
    if (!coop_areas_on()) return 0;
    static int said;
    uint64_t b = (uint64_t)(COOP_MAX_PLAYERS - 1) * COOP_AREA_POOL_MB << 20;
    if (!said++) rt_log("resolution: co-op: application pool +%llu MiB for the other players' live areas (%d x %d MiB)",
                        (unsigned long long)(b >> 20), COOP_MAX_PLAYERS - 1, COOP_AREA_POOL_MB);
    return b;
}

// resolution.c tex_heap_extra_kib (vk_line_hooks.h): the larger of TOTK_TEX_HEAP_EXTRA_MB and what an enabled mod's own
// HeapDef adds to the texture heap (mod_tex_heap_kib) is own_kib, the room this game's OWN area needs (shipped_kib: the
// shipped TextureHeap, resolution.c TEX_HEAP_KIB). Co-op's room for the other players' areas (coop_tex_heap_kib) comes ON TOP of it.
// Hotfix 2026-12-01 (U-027 play test): taking the largest of all three gave co-op nothing whenever an HD texture pack was
// on (HDPacks 4K grows the heap by 3.3 GiB, more than co-op's 1.5 GiB): the pack's textures filled the room meant for the
// other players' areas and a join started the panic Blood Moon (MemoryShortageBloodyMoon) over and over.
// TASK-162 quick cap (Saito 2026-12-04): room for ONE other player's area, not COOP_MAX_PLAYERS - 1. With HDPacks 4K the full
// room was +11.9 GiB (TextureHeap 16.1 GB): in a long VR session VRAM ran full and the game's newest GPU buffers stayed in system
// memory (25 fps, Fable J); the likely link is that a heap that size never makes the game evict textures. Trade-off Saito chose:
// with two far-away players at once the heap can run short again (the panic Blood Moon of TASK-123). TOTK_COOP_TEX_AREAS (test
// switch, 1..COOP_MAX_PLAYERS-1) sets the number of areas. Interim until TextureHeap grows live like TASK-158's heaps.
static int coop_tex_areas(void) {
    const char *e = getenv("TOTK_COOP_TEX_AREAS");
    int n = e ? atoi(e) : 1;
    return n < 1 ? 1 : n > COOP_MAX_PLAYERS - 1 ? COOP_MAX_PLAYERS - 1 : n;
}
uint64_t coop_tex_heap_kib(uint64_t own_kib, uint64_t shipped_kib) {
    if (!coop_areas_on()) return 0;
    int n = coop_tex_areas();
    uint64_t r = own_kib, p = (uint64_t)n * ((uint64_t)COOP_AREA_TEX_MB << 10) * (shipped_kib + own_kib) / shipped_kib;
    static int said;
    if (p && !said++)
        rt_log("resolution: co-op: TextureHeap +%llu MiB for %d other player's live area(s) (%d x %llu MiB: %d MiB scaled by this "
               "game's own textures; TASK-162 cap, TOTK_COOP_TEX_AREAS), on top of this game's own +%llu MiB", (unsigned long long)(p >> 10), n,
               n, (unsigned long long)(p >> 10) / n, COOP_AREA_TEX_MB, (unsigned long long)(r >> 10));
    return p;
}

// Hotfix 2026-12-04 (Dani, U-037, 3 players): "MSFB" then the panic Blood Moon. Cause B = an actor's own heap could not be
// made out of "ActorInstanceHeap" (resolution.c res_actor_heap_extra_kib has the RE), which the game sizes for ONE area's
// actors; this game also holds each other player's area (live areas, as for the TextureHeap above). Room for one shipped
// ActorInstanceHeap per other player of the largest session (COOP_MAX_PLAYERS - 1), in it and its parent "Actor". System
// RAM, committed only as actors are made (no VRAM, so no TASK-162 cap).
uint64_t coop_actor_heap_kib(uint64_t shipped_kib) {
    if (!coop_areas_on()) return 0;
    uint64_t p = (uint64_t)(COOP_MAX_PLAYERS - 1) * shipped_kib;
    static int said;
    if (p && !said++)
        rt_log("resolution: co-op: Actor and ActorInstanceHeap +%llu MiB for the other players' live areas (%d x %llu MiB, the "
               "shipped ActorInstanceHeap)", (unsigned long long)(p >> 10), COOP_MAX_PLAYERS - 1,
               (unsigned long long)(shipped_kib >> 10));
    return p;
}
