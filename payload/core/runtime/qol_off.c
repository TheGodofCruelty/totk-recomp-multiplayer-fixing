// Stand-ins for the Saito QoL line's hooks in a runtime built without it (tools/build_game.py compiles with RT_NO_QOL when
// runtime/qol.c is absent, as vr_off.c does for VR and coop_off.c for co-op). In a tree with QoL this file compiles to
// nothing.

// TASK-152 runtime hooks (line_hooks.h): the QoL code moved out of upstream's files, answered as it ran without QoL
#ifdef RT_NO_QOL
#include <stddef.h>

#include "line_hooks.h"

void qol_menu_rows(void) {}   // ui/menu.cpp: no QoL rows (as #ifndef RT_NO_QOL left them out)
const char *qol_ui_text(const char *lang, UiTextId id) { (void)lang, (void)id; return NULL; }   // ui_text.c: no QoL texts
#endif
