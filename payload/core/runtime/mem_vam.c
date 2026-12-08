// The patch-page bytes of set vamgrow (TASK-158, runtime/mem_vam.h), for memory.c. Install-side (tools/build_game.py
// INSTALL_SIDE): the page's address comes from this install's patches.h, which the prebuilt library can't include.
// Core patch-page slots +0xe60..0xe61 (tools/lines/lines.py SLOTS): +0xe60 the request the patched code sets (the game
// found its resource cache empty and was still short), +0xe61 the byte the game stores at its panic site (0x40 / 0x80).
#include <stdint.h>

#if __has_include("patches.h")
#include "patches.h"
#endif

uint8_t *mem_vam_slots(void) {
#ifdef RT_PATCH_PAGE
    return (uint8_t *)(uintptr_t)(RT_PATCH_PAGE + 0xe60);
#else
    return 0;
#endif
}
