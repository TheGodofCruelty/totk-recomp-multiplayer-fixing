// TASK-142: the co-op connection label above the minimap ("● Online · N" green, "● Connecting…" yellow, "● Offline" red),
// drawn by the game in its own HUD font. 1.4.3 only; called from the two TASK-114 map hooks in coop_hooks.c
// (host_mapdots_build, host_mapdots_frame), so it needs no patch site of its own. RE: docs/notes/hud-online-label.md.
//
// The label is the game's own UI: a copy of the AppMap layout's time readout part (Pa_Time_00, layout PaAppMapTime2_00:
// a dark box and the text box T_Time_00 in the game's main font, Rodin NTLG, which has ● U+25CF, · U+00B7 and … U+2026),
// made with the game's part copy (as TASK-114's dots) and hung under N_Cut_02, the pane the minimap disc is centred on
// (AppMap_00_MiniMap.bflan: N_Cut_00/02 at the same place, the disc 249 px across). So it moves, scales and hides with the
// minimap: HUD off, menus, cutscenes, the VR HUD panel and the ultrawide layouts all treat it as part of the minimap.
// Saito's choices (2026-12-02): bare text (the box hidden), the whole label coloured, English in every game language.
//
// The full map uses the same layout (the minimap is the AppMap layout in minimap mode), so the label is hidden on every
// frame that is not a minimap one (the marker context's minimap flag, the one the dots use). A solo game makes nothing.
//
// Text: the game's own "set a message on a text box" (0x74a328: stores the record's tag at +0x160, SetString (vtable
// +0x1a0, the game's TextBox subclass 0x74a390), then its refresh (+0x1b0)), after growing the copy's string buffer with
// the text box's own AllocStringBuffer (vtable +0x138; T_Time_00 holds 8 characters, "● Connecting…" needs 13), with the
// graphics device the game's own text box copy passes it ([[[GOT 0x395ec38]]+0x170], 0x406584). Only when the state or
// the count changes; colour = the text box's top and bottom text colours (+0xe8, +0xec; its vertex colour getter 0x10e0ad0).
// The text box is moved out of the readout's N_Capture_00 (drawn into a capture texture that only the hidden box shows) and
// its origin is its right edge (base position 2). The readout's material is the full map's pale blue and tints the colours
// (green-ish "Connecting…", grey-blue "Offline"); Saito 2026-12-02: "it looks fine", left as it is.
#include <stdio.h>
#include <string.h>

#include "cfg.h"
#include "coop_player.h"
#include "host.h"

void coop_hudlabel_build(Cpu *c, uint64_t o, uint64_t heap, uint64_t m);   // coop_hooks.c host_mapdots_build: a new map layout
void coop_hudlabel_frame(Cpu *c, uint64_t o);         // coop_hooks.c host_mapdots_frame: every map and minimap frame

enum {
    // the map icon builder O (map-player-dots.md) and the map screen M that owns it: 0x3f1cf4(M, heap) builds O, stores it
    // at M+0x210 (0x3f1d48) and then fills it (0x3f2060, the build hook's function); M+0x28 = the AppMap layout (the one
    // 0xba0018 sets the time readout in)
    O_ICONS = 0x20,             // the icon layout (Pa_MapIcon_00's part)
    M_ICONS = 0x210, M_LAYOUT = 0x28,
    O_CTX = 0x1030, CTX_FLAGS = 0x51,   // flags bit 0 = minimap
    LAYOUT_PANE = 0x18,         // a layout's (or a part's) top pane (0xba17b8)
    // ui2d panes (map-player-dots.md; name: Pane::FindPaneByName 0x10d6f80 compares +0xb0)
    PANE_PARENT = 0x18, PANE_KIDS = 0x20, PANE_POS = 0x30, PANE_SCALE = 0x48, PANE_SIZE = 0x50, PANE_FLAGS = 0x58, PANE_ALPHA = 0x59,
    PANE_NAME = 0xb0,
    // the game's TextBox (vtables 0x391b118/0x391bf00/0x391c228, ui2d base 0x357f808)
    TB_COLOUR_TOP = 0xe8, TB_COLOUR_BOTTOM = 0xec,   // RGBA (0x10e0ad0: vertex colour i -> text colour i/2)
    TB_MATERIAL = 0x140,        // its material (GetMaterialNum, vtable +0x50 = 0x10e07cc); white colour +0xc as a picture's
    MAT_WHITE = 0x0c,
    TB_TEXT_POS = 0x116,        // bits 0-1 horizontal: 0 centre, 1 left, 2 right (0x10e0c90); T_Time_00 is 2
    TB_TAG = 0x160,             // 0x74a350: the message record's +0x10
    VT_ALLOC_STRING = 0x138,    // AllocStringBuffer(device, buffer chars, string chars) (0x10e15f0; called at 0x3e06c8, 0x4066f0)
    VT_SET_STRING = 0x1a0,      // the game's SetString, 0x74a390: its address identifies the game's TextBox
    PART_SIZE = 0x98, WRAP_PART = 0xe8, PART_PANE = 0x18,   // as coop_mapdots.c (0x3f8554, 0x3f8638)
};
#define G_FIND_PART 0x7000406accull     // (layout, name) -> part
#define G_FIND_WRAP 0x7000401920ull     // (layout, name) -> its entry, or 0
#define G_ALLOC 0x700006a920ull         // (size, heap, align)
#define G_COPY_PART 0x7000402848ull     // (new, template, name, 0)
#define G_APPEND 0x7000406094ull        // (parent pane, child pane)
#define G_SET_MESSAGE 0x700074a328ull   // (text box, &{utf-16 text, length, tag}, 0)
#define G_SET_STRING 0x700074a390ull
#define G_DEVICE_GOT 0x700395ec38ull    // [[it]]+0x170 = the graphics device (0x40656c..0x406584)

// Placement under N_Cut_02 (layout units, y up): the disc's radius 124.5 (249 px, AppMap_00_MiniMap.bflan N_Cut_00), the
// text box's centre 8 above the part's origin (N_Capture_00 y 9 + T_Time_00 y -1, PaAppMapTime2_00.bflyt) and 36 high.
#define DISC_R 124.5f
#define TEXT_UP 8.0f
#define TEXT_H 36.0f
#define GAP 6.0f
#define TEXT_W 400.0f   // wide enough for the longest label at the readout's font size (T_Time_00 is 150)
#define BUF_CHARS 32    // the copy's string buffer (the longest label is 13)
static const char kTemplate[] = "Pa_Time_00", kCopy[] = "Pa_CoopNet_00", kText[] = "T_Time_00";
static const char *const kBox[] = {"P_Time_00", "P_Sh_00", "N_ReCapTime_00"};   // the box: hidden (Saito: bare text)
// RGBA as the text colours hold them (r | g << 8 | b << 16 | a << 24)
#define RGBA(r, g, b) ((uint32_t)(r) | (uint32_t)(g) << 8 | (uint32_t)(b) << 16 | 0xffu << 24)
static const uint32_t kColour[] = {0, RGBA(255, 90, 80), RGBA(255, 210, 60), RGBA(110, 225, 95)};   // by COOP_NET_*

static struct {
    volatile uint64_t o;   // the builder of the layout the label belongs to (0 none)
    uint64_t pane;         // the copy's top pane (0: none)
    uint64_t text;         // its T_Time_00
    int state, players;    // what the text says now (-1 nothing yet)
} g;

static uint64_t rd64(uint64_t a) { return *(volatile uint64_t *)(uintptr_t)a; }
static int plausible(uint64_t p) { return p >= 0x10000000ull && p < RT_ADDRESS_LIMIT && !(p & 7); }
static int named(uint64_t pane, const char *name) { return !strncmp((const char *)(uintptr_t)(pane + PANE_NAME), name, 24); }
static void show(uint64_t pane, int on) {
    volatile uint8_t *f = (volatile uint8_t *)(uintptr_t)(pane + PANE_FLAGS);
    uint8_t v = on ? (*f | 1) : (*f & ~1);
    if (v != *f) *f = v;
}
// A pane by name under pane (itself included), depth first, as Pane::FindPaneByName.
static uint64_t find(uint64_t pane, const char *name, int depth) {
    if (named(pane, name)) return pane;
    uint64_t anchor = pane + PANE_KIDS, link = rd64(anchor);
    for (int k = 0; depth < 8 && k < 64 && plausible(link) && link != anchor; k++, link = rd64(link)) {
        uint64_t r = find(link - 8, name, depth + 1);
        if (r) return r;
    }
    return 0;
}

// The copy, made in the layout build like TASK-114's dots: the build's heap gives no memory later (a first version made it
// on the first frame: "part 0", t142 a1).
void coop_hudlabel_build(Cpu *c, uint64_t o, uint64_t heap, uint64_t m) {
    g.o = 0, g.pane = g.text = 0, g.state = -1;   // a new layout: the old copy went with the old one
    const char *on = cfg_get("TOTK_COOP");
    if (!on || !*on || !plausible(o) || !plausible(heap)) return;   // a solo game: nothing made
    if (!plausible(m) || rd64(m + M_ICONS) != o) {
        rt_log("coop: HUD label: no map screen for the icon builder %#llx (%#llx)", (unsigned long long)o, (unsigned long long)m);
        return;
    }
    uint64_t layout = rd64(m + M_LAYOUT), icons = rd64(o + O_ICONS);
    uint64_t ipane = plausible(icons) ? rd64(icons + LAYOUT_PANE) : 0;
    uint64_t holder = plausible(ipane) ? rd64(ipane + PANE_PARENT) : 0, cut = plausible(holder) ? rd64(holder + PANE_PARENT) : 0;
    if (!plausible(layout) || !plausible(cut) || !named(ipane, "Pa_MapIcon_00") || !named(holder, "N_MapIcon_00") || !named(cut, "N_Cut_02")) {
        rt_log("coop: HUD label: the AppMap layout is not as expected (layout %#llx, N_Cut_02 %#llx): no label",
               (unsigned long long)layout, (unsigned long long)cut);
        return;
    }
    uint64_t sp = c->sp;
    c->sp = (sp - 0x40) & ~15ull;   // the names on the guest stack, below everything the calls use
    char *name = (char *)(uintptr_t)c->sp;
    snprintf(name, 32, "%s", kTemplate);
    uint64_t tmpl = rt_call(c, G_FIND_PART, 2, layout, c->sp), part = 0;
    if (plausible(tmpl) && plausible(rd64(tmpl + PART_PANE))) {
        snprintf(name, 32, "%s", kCopy);
        uint64_t w = rt_call(c, G_FIND_WRAP, 2, layout, c->sp);
        if (w) part = rd64(w + WRAP_PART);   // this layout has it already
        else {
            uint64_t mem = rt_call(c, G_ALLOC, 3, (uint64_t)PART_SIZE, heap, (uint64_t)8);
            if (mem) {
                rt_call(c, G_COPY_PART, 4, mem, tmpl, c->sp, (uint64_t)0);
                part = mem;
                if (plausible(rd64(part + PART_PANE))) rt_call(c, G_APPEND, 2, cut, rd64(part + PART_PANE));
            }
        }
    }
    c->sp = sp;
    uint64_t pane = plausible(part) ? rd64(part + PART_PANE) : 0, text = plausible(pane) ? find(pane, kText, 0) : 0;
    uint64_t vt = text ? rd64(text) : 0;
    if (!text || !plausible(vt) || rd64(vt + VT_SET_STRING) != G_SET_STRING) {
        if (plausible(pane)) show(pane, 0);
        rt_log("coop: HUD label: no copy of %s with its %s (template %#llx, part %#llx; UI heap full?): no label", kTemplate, kText,
               (unsigned long long)tmpl, (unsigned long long)part);
        return;
    }
    uint64_t dev = rd64(G_DEVICE_GOT);
    dev = plausible(dev) ? rd64(dev) : 0;
    dev = plausible(dev) ? rd64(dev + 0x170) : 0;
    if (!plausible(dev)) {
        show(pane, 0);
        rt_log("coop: HUD label: no graphics device: no label");
        return;
    }
    rt_call(c, rd64(vt + VT_ALLOC_STRING), 4, text, dev, (uint64_t)BUF_CHARS, (uint64_t)BUF_CHARS);
    for (size_t i = 0; i < sizeof kBox / sizeof *kBox; i++) {
        uint64_t p = find(pane, kBox[i], 0);
        if (p) show(p, 0);
        else rt_log("coop: HUD label: no %s in the copy (left as it is)", kBox[i]);
    }
    // Out of N_Capture_00: the readout draws that pane into a capture texture that only P_ReCapTime_00 shows on screen (the
    // box, hidden; t142 a3: the text was set and shown, alpha 255, nothing on screen). Unlinked from its parent's child list
    // (link = pane+8: next, prev; a pane alone links to itself, as 0x406094 expects) and appended to the copy's top pane at
    // the place it had (N_Capture_00 -75, 9 + its own 75, -1). Its origin is its right edge (t142 a4: with x 0 the centred text
// sat 200 left of the disc and N_Cut_02's bounds (315 wide) cut all but its end).
    {
        uint64_t link = text + 8, next = rd64(link), prev = rd64(link + 8);
        *(volatile uint64_t *)(uintptr_t)prev = next;
        *(volatile uint64_t *)(uintptr_t)(next + 8) = prev;
        *(volatile uint64_t *)(uintptr_t)link = link, *(volatile uint64_t *)(uintptr_t)(link + 8) = link;
        rt_call(c, G_APPEND, 2, pane, text);
        volatile float *tt = (volatile float *)(uintptr_t)(text + PANE_POS);
        tt[0] = TEXT_W / 2, tt[1] = TEXT_UP;   // T_Time_00's origin is its right edge (bflyt base position 2): box centred on 0
    }
    *(volatile uint8_t *)(uintptr_t)(text + TB_TEXT_POS) &= ~3;   // centred over the disc
    *(volatile float *)(uintptr_t)(text + PANE_SIZE) = TEXT_W;
    volatile float *t = (volatile float *)(uintptr_t)(pane + PANE_POS);
    t[0] = 0, t[1] = DISC_R + GAP + TEXT_H / 2 - TEXT_UP, t[2] = 0;
    *(volatile uint8_t *)(uintptr_t)(pane + PANE_FLAGS) |= 0x10;   // matrix dirty
    *(volatile uint8_t *)(uintptr_t)(text + PANE_FLAGS) |= 0x10;
    // full alpha on the copy's chain: the template's own "In" animation fades it in, and no animation is bound to a copy
    // (as the dots, TASK-114)
    for (uint64_t p = text; p && p != cut; p = rd64(p + PANE_PARENT)) *(volatile uint8_t *)(uintptr_t)(p + PANE_ALPHA) = 255;
    show(pane, 0);
    g.pane = pane, g.text = text, g.state = -1, g.o = o;
    rt_log("coop: HUD label: a copy of %s under N_Cut_02 above the minimap", kTemplate);
}

// "● Online · N" / "● Online" (count not known) / "● Connecting…" / "● Offline", UTF-16; its length.
static int label(uint16_t *out, int state, int players) {
    int k = 0;
    out[k++] = 0x25cf, out[k++] = ' ';
    for (const char *w = state == COOP_NET_ONLINE ? "Online" : state == COOP_NET_CONNECTING ? "Connecting" : "Offline"; *w; w++)
        out[k++] = (uint16_t)*w;
    if (state == COOP_NET_CONNECTING) out[k++] = 0x2026;
    if (state == COOP_NET_ONLINE && players > 0 && players < 10) out[k++] = ' ', out[k++] = 0xb7, out[k++] = ' ', out[k++] = (uint16_t)('0' + players);
    out[k] = 0;
    return k;
}

static void set_text(Cpu *c, int state, int players) {
    uint64_t tb = g.text;
    *(volatile uint32_t *)(uintptr_t)(tb + TB_COLOUR_TOP) = kColour[state];
    *(volatile uint32_t *)(uintptr_t)(tb + TB_COLOUR_BOTTOM) = kColour[state];
    // the readout's material is the full map's pale blue, which multiplies the text colour (t142 a5: yellow showed green, red
    // grey-blue): white, so the label's own colour shows
    uint64_t mat = rd64(tb + TB_MATERIAL);
    if (plausible(mat)) *(volatile uint32_t *)(uintptr_t)(mat + MAT_WHITE) = 0xffffffffu;
    uint64_t sp = c->sp;
    c->sp = (sp - 0x80) & ~15ull;   // the record and the text on the guest stack, below everything the call uses
    uint64_t rec = c->sp, str = rec + 0x20;
    int n = label((uint16_t *)(uintptr_t)str, state, players);
    *(volatile uint64_t *)(uintptr_t)rec = str;
    *(volatile uint32_t *)(uintptr_t)(rec + 8) = (uint32_t)n;
    *(volatile uint64_t *)(uintptr_t)(rec + 0x10) = rd64(tb + TB_TAG);   // the tag it has (0x74a350 stores it back)
    rt_call(c, G_SET_MESSAGE, 3, tb, rec, (uint64_t)0);
    c->sp = sp;
    g.state = state, g.players = players;
    if (state == COOP_NET_ONLINE && players > 0) rt_log("coop: HUD label: Online · %d", players);
    else if (state == COOP_NET_ONLINE) rt_log("coop: HUD label: Online (no count from the relay)");
    else rt_log("coop: HUD label: %s", state == COOP_NET_CONNECTING ? "Connecting…" : "Offline");
}

void coop_hudlabel_frame(Cpu *c, uint64_t o) {
    if (!plausible(o) || g.o != o) return;
    if (!g.pane) return;
    int players, state = coop_net_state(&players);
    int minimap = *(volatile uint8_t *)(uintptr_t)(o + O_CTX + CTX_FLAGS) & 1;
    if (!minimap || state == COOP_NET_NONE) { show(g.pane, 0); return; }
    if (state != g.state || players != g.players) set_text(c, state, players);
    show(g.pane, 1);
    static int said;   // diagnostic, once: the chain from the text up to the layout's top (name, flags, alpha, translate, scale, size)
    if (!said++)
        for (uint64_t p = g.text; plausible(p); p = rd64(p + PANE_PARENT)) {
            const float *f = (const float *)(uintptr_t)(p + PANE_POS);
            rt_log("coop: HUD label: pane %.24s flags %02x alpha %u at %.1f %.1f scale %.2f %.2f size %.0f %.0f",
                   (const char *)(uintptr_t)(p + PANE_NAME), *(volatile uint8_t *)(uintptr_t)(p + PANE_FLAGS),
                   *(volatile uint8_t *)(uintptr_t)(p + PANE_ALPHA), f[0], f[1], f[6], f[7], f[8], f[9]);
        }
}
