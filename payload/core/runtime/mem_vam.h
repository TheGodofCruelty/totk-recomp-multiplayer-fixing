// The game's virtual address memory budget, grown at run time (TASK-158). Pure policy, no OS calls: memory.c owns the
// state and the lock, tests/mem_vam_check.c drives these functions directly.
//
// Why: the resource system's allocator ForResourceV (NinVirtualAddressHeap, main 0x92f6d8) measures its free room with
// nn::os::QueryMemoryInfo, which is GetInfo 6 (total) - GetInfo 7 (used). When its resource cache is empty and free
// stayed under its threshold T0 ([X+0x28]) it sets bit 7 of [X+0x10], and the game's memory-shortage check (main
// 0x1fd32ec, cause bit 0x8, printed "MSFR") starts the panic Blood Moon. The total the game is told is the shipped
// pool, although the port can map far more (co-op's pool room is hidden from it for boot heap sizing, memory.c
// mem_info). recomp/patches-v143.txt set vamgrow turns the game's own "cache empty and still short" decision at the
// two places that make it (0x92fda8, 0x158cf8) into a request byte on the patch page (core slot +0xe60, the
// byte the game stores at +0xe61, memory.c); memory.c answers the request by
// telling the game one more step of total, and only when the host can't afford a step does the game's panic stay.
//
// The step is the game's own budget for mapped memory: told total - heap - module images at the first SetHeapSize
// (the shipped VirtualAddressMemory, 1076 MiB), so the game's own trimming against T0/T1 keeps working per area and
// a burst (a teleport loading a new area while a far co-op peer's stays loaded) gets a whole area's worth.
#pragma once
#include <stdint.h>

#define MEM_VAM_RESERVE (4ull << 30)   // host RAM always kept free (Saito, 2026-12-03); past it the panic stays
#define MEM_VAM_SOFT 0x40              // the game's own "under T1, keep trimming" state (main 0x92f978): no panic
#define MEM_VAM_PANIC 0x80             // the shipped value: cause bit 0x8, the panic Blood Moon

typedef struct {
    uint64_t told;     // total the game is told (GetInfo 6/21); 0 until armed
    uint64_t step;     // one growth step
    uint64_t grown;    // sum of the steps given so far (also raises the map limit)
    unsigned steps;    // how many
    int capped;        // the last request found no host room: the game's panic is allowed
} MemVam;

// First SetHeapSize: the told total and the heap are known, so the game's mapped-memory budget is too.
static inline int mem_vam_arm(MemVam *v, uint64_t told, uint64_t heap, uint64_t image) {
    if (v->told || told <= heap + image) return 0;
    v->told = told;
    v->step = told - heap - image;
    return 1;
}

// A request from the game. phys_room = the host's available RAM now. Returns 1 when a step was given.
static inline int mem_vam_grow(MemVam *v, uint64_t phys_room) {
    if (!v->told) return 0;
    if (phys_room < v->step || phys_room - v->step < MEM_VAM_RESERVE) {
        v->capped = 1;
        return 0;
    }
    v->told += v->step;
    v->grown += v->step;
    v->steps++;
    v->capped = 0;
    return 1;
}

// The byte the patched panic site stores: the soft state while the port can grow, the shipped panic at the cap.
static inline uint8_t mem_vam_bit(const MemVam *v) { return v->told && !v->capped ? MEM_VAM_SOFT : MEM_VAM_PANIC; }

// GetInfo 7/22: never more than the told total (the SDK subtracts unsigned: used > total would read as huge free).
static inline uint64_t mem_vam_used(const MemVam *v, uint64_t used) { return v->told && used > v->told ? v->told : used; }

// MapPhysicalMemory: within the pool plus what was grown always; past it only while the host still has the RAM.
static inline int mem_vam_map_ok(uint64_t total_after, uint64_t pool, uint64_t grown, uint64_t fresh,
                                 uint64_t phys_room) {
    return total_after <= pool + grown || fresh <= phys_room;
}
