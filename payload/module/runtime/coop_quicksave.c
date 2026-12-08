// TASK-152: the co-op line's part of quick save (moved out of quicksave.c quicksave_on, which calls it at its hook point,
// line_hooks.h; runtime/coop_off.c answers for it in a build without co-op).
#include <stdlib.h>

#include "cfg.h"
#include "host.h"
#include "line_hooks.h"

int coop_quicksave_want(int want) {
    static int told_coop;
    // Co-op (TOTK_COOP): never. A quick load would put one player's world back under the others' (shared progress,
    // the co-op save's checkpoints); the co-op save is kept by the launcher instead (Saito's port note, 2026-11-25)
    // Test switch TOTK_QUICKSAVE_COOP_TEST=1 (TASK-021, coop-tests 160): quick save allowed in co-op anyway, so a test
    // script's QUICKSAVE line stands in for an autosave (the launcher's checkpoint follows a slot change either way).
    const char *coop = cfg_get("TOTK_COOP"), *qt = cfg_get("TOTK_QUICKSAVE_COOP_TEST");
    if (want && coop && *coop && !(qt && atoi(qt) > 0)) {
        if (!told_coop) told_coop = 1, rt_log("quicksave: off in co-op (TOTK_COOP is set)");
        want = 0;
    }
    return want;
}
