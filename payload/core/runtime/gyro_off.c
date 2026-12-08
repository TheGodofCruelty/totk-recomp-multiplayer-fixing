// Stand-ins for the gyro line's hooks in a runtime built without it (tools/build_game.py compiles with RT_NO_GYRO when
// runtime/gyro.c is absent, as qol_off.c does for QoL). In a tree with the gyro line this file compiles to nothing.
#ifdef RT_NO_GYRO
#include "line_hooks.h"

int gyro_mouse_motion(float xrel, float yrel) { (void)xrel, (void)yrel; return 0; }   // input_sdl.c: the mouse stays the mouse
void gyro_drain(void) {}
int gyro_motion_feed(void) { return 0; }   // input.c: the pad's own sensors
#endif
