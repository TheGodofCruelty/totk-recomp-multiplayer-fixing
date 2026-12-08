// TASK-114: the other co-op players on the map and the minimap, one coloured dot each, on the layer they are on. 1.4.3 only;
// the two hooks are in coop_hooks.c (host_mapdots_build, host_mapdots_frame), the RE in docs/notes/map-player-dots.md.
//
// The dots are the game's own UI: copies of the map's treasure-target marker part (Pa_TargetTreasure_00, the part the game
// itself copies for its treasure-marker pool) made with the game's own part copy, once per map layout build, and hung under
// N_SageRoot_00 (drawn above shrines, towers and stamps, below pins and Link's arrow). Of each copy only P_Attention_00 is
// shown (a filled soft circle, Target_Circle144_00^s, normal blend), tinted through its material's white colour. Two copies
// per player: a dark, slightly bigger one under a coloured one (the outline).
//
// Placement is the horse marker's (0x20f6538, the game's marker for one moving thing): the part's pane at 3 * (x, -z), scale
// 1 / [[ctx+0x10]] (0x20f67e4: the icon root is scaled by the map's zoom, so a marker undoes it to keep its size; scale 1 is only
// the horse's ridden case);
// on the minimap a thing past the visible radius [[ctx+0x38]] / 3 / [[ctx+0x10]] map units from the centre is out of the
// circle (the horse is clamped to the rim there; a player is hidden: no direction arrows, TASK-114 scope). ctx = O+0x1030, the
// marker context the game hands every marker (0x96ef4c), so the values are the same ones the game's own markers use.
//
// Layer (0 Sky, 1 Surface, 2 Depths): the game's own rule, the one every marker's layer test uses. A marker shows when
// 0x401ad0(&its world position, 0) equals the shown layer [[ctx+0x18]] (Dragon Tears 0x20fd0b0, treasure 0x20fdbac, ...),
// and the minimap gives Link's own marker his layer the same way: 0x401ad0(&{x, y + 105.5, z}, 0) (0xb9fbc8, into map screen
// +0x2c4). So each game works out every other player's layer itself from where they stand, as it does for Link: no layer
// is sent. ([[ctx+8]] is the zoom level, 0..3; the minimap is zoom 1.)
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "cfg.h"
#include "coop_player.h"
#include "host.h"

void coop_mapdots_build(Cpu *c, uint64_t o, uint64_t heap);   // coop_hooks.c, inside the map layout build
void coop_mapdots_frame(Cpu *c, uint64_t o);                  // coop_hooks.c, the map/minimap marker update (every frame)

enum {
    NSLOT = COOP_MAX_PLAYERS - 1,   // every other player (filled in order, not by id)
    NPART = 2 * NSLOT,          // slot k: part 2k the outline, 2k+1 the colour
    // the map icon builder O (0x3f1db0 builds it, 0x731220 updates it every frame)
    O_LAYOUT = 0x20,            // its layout (part lookups)
    O_SAGE_ROOT = 0xbd8,        // N_SageRoot_00 (0x3f84a4)
    O_CTX = 0x1030,             // the marker context (0x96ef4c: every marker's +0x30)
    CTX_LAYER = 0x18, CTX_SCALE = 0x10, CTX_CENTRE = 0x28, CTX_RADIUS = 0x38, CTX_FLAGS = 0x51,   // pointers, except FLAGS
    // ui2d panes (gen_treasure_art.py, notes/radar-map-re.md; list checked live, t114 a2): parent +0x18, child list anchor
    // +0x20 (first [anchor], next [link], link = pane+8, last in file first), translate +0x30, scale +0x48, size +0x50, flags +0x58 (bit 0 shown, bit 4 matrix dirty),
    // alpha +0x59, a picture's material +0xd8 (white colour +0xc, RGBA)
    PANE_KIDS = 0x20, PANE_POS = 0x30, PANE_SCALE = 0x48, PANE_SIZE = 0x50, PANE_FLAGS = 0x58, PANE_ALPHA = 0x59,
    PIC_MATERIAL = 0xd8, MAT_WHITE = 0x0c,
    PART_PANE = 0x18,           // a part (0x402848's object): its pane
    WRAP_PART = 0xe8,           // 0x401920's find result: the part (0x3f8638)
    PART_SIZE = 0x98,           // 0x3f8554
};
// game functions (main + offset)
#define G_FIND_PART 0x7000406accull    // (layout, name) -> part
#define G_FIND_WRAP 0x7000401920ull    // (layout, name) -> its entry, or 0
#define G_ALLOC 0x700006a920ull        // (size, heap, align)
#define G_COPY_PART 0x7000402848ull    // (new, template, name, 0)
#define G_APPEND 0x7000406094ull       // (parent pane, child pane)
#define G_LAYER_AT 0x7000401ad0ull     // (&world position x, y, z, 0) -> map layer
#define S_TEMPLATE 0x7002ca30b0ull     // "Pa_TargetTreasure_00"

// Dot sizes in map pixels (P_Attention_00 is 144 px under N_LoopIn_00's 1.5 scale; the texture's soft rim is about its outer
// fifth). Link's arrow is about 50 px, the horse icon 45. Saito 2026-12-01 (m4): 60 % of the first 30/40 px.
#define DOT_PX 18.0f
#define RIM_PX 24.0f
#define LINK_Y_UP 105.5f   // what the minimap adds to Link's height before his layer test (0xb9fb9c: 0x42d30000)
static const float kLoopScale = 1.5f, kCircle = 144.0f;

typedef struct {
    uint64_t pane;     // the part's pane (placed)
    uint64_t circle;   // its P_Attention_00 (sized, tinted)
} Part;
static struct {
    volatile uint64_t o;   // the builder these parts belong to; 0 none
    Part part[NPART];
} g;
static int g_logged;

static uint64_t rd64(uint64_t a) { return *(volatile uint64_t *)(uintptr_t)a; }
static float rdf(uint64_t a) { return *(volatile float *)(uintptr_t)a; }
static int plausible(uint64_t p) { return p >= 0x10000000ull && p < RT_ADDRESS_LIMIT && !(p & 7); }

// A pane's children, last in file first (at most n).
static int kids(uint64_t pane, uint64_t *out, int n) {
    uint64_t anchor = pane + PANE_KIDS, link = rd64(anchor);
    int k = 0;
    while (k < n && plausible(link) && link != anchor) out[k++] = link - 8, link = rd64(link);
    return k;
}
static int sized(uint64_t pane, float w, float h) { return rdf(pane + PANE_SIZE) == w && rdf(pane + PANE_SIZE + 4) == h; }
static void show(uint64_t pane, int on) {
    volatile uint8_t *f = (volatile uint8_t *)(uintptr_t)(pane + PANE_FLAGS);
    uint8_t v = on ? (*f | 1) : (*f & ~1);
    if (v != *f) *f = v;
}

// The copy's panes (PaMapIconTargetTreasure_00.bflyt): N_InOut_00 > {N_LoopIn_00 > {P_Attention_00 144x144, P_AttentionAdd_00
// 144x144, P_Effect_00 96x96}, P_Stamp_00 61x84}. Everything but P_Attention_00 hidden. 0 when the shape is not that.
static void dump(uint64_t pane, int depth) {   // diagnostic: the copy's pane tree (sizes, raw list words)
    uint64_t k[8];
    int n = kids(pane, k, 8);
    rt_log("coop: map dots: %*spane %#llx size %.0fx%.0f kids %d [+0x18]=%#llx [+0x20]=%#llx", depth * 2, "", (unsigned long long)pane,
           rdf(pane + PANE_SIZE), rdf(pane + PANE_SIZE + 4), n, (unsigned long long)rd64(pane + 0x18), (unsigned long long)rd64(pane + 0x20));
    for (int i = 0; i < n && depth < 4; i++) dump(k[i], depth + 1);
}

static uint64_t keep_circle(uint64_t pane) {
    uint64_t io[2], in[4], loop[4];
    if (kids(pane, io, 2) != 1 || kids(io[0], in, 4) != 2) return 0;
    uint64_t stamp = sized(in[0], 61, 84) ? in[0] : in[1], loopin = stamp == in[0] ? in[1] : in[0];
    if (!sized(stamp, 61, 84) || kids(loopin, loop, 4) != 3) return 0;
    if (!sized(loop[0], 96, 96) || !sized(loop[1], 144, 144) || !sized(loop[2], 144, 144)) return 0;
    show(stamp, 0), show(loop[0], 0), show(loop[1], 0);   // P_Stamp_00, P_Effect_00, P_AttentionAdd_00
    return loop[2];                                        // P_Attention_00 (first in file)
}

void coop_mapdots_build(Cpu *c, uint64_t o, uint64_t heap) {
    g.o = 0;   // a new layout: whatever was built before is gone with the old one
    const char *on = cfg_get("TOTK_COOP");
    if (!on || !*on || !plausible(o) || !plausible(heap)) return;   // a solo game: nothing made
    uint64_t layout = rd64(o + O_LAYOUT), parent = rd64(o + O_SAGE_ROOT);
    if (!plausible(layout) || !plausible(parent)) {
        rt_log("coop: map dots: no layout or no N_SageRoot_00 (%#llx %#llx)", (unsigned long long)layout, (unsigned long long)parent);
        return;
    }
    uint64_t tmpl = rt_call(c, G_FIND_PART, 2, layout, S_TEMPLATE);
    if (!plausible(tmpl) || !plausible(rd64(tmpl + PART_PANE))) {
        rt_log("coop: map dots: no Pa_TargetTreasure_00");
        return;
    }
    uint64_t sp = c->sp;
    c->sp = (sp - 0x40) & ~15ull;   // the copy's name on the guest stack, below everything the calls use
    char *name = (char *)(uintptr_t)c->sp;
    Part p[NPART];
    int ok = 1;
    for (int i = 0; i < NPART && ok; i++) {
        snprintf(name, 32, "Pa_CoopDot_%02d", i);
        uint64_t part = 0, w = rt_call(c, G_FIND_WRAP, 2, layout, c->sp);
        if (w) part = rd64(w + WRAP_PART);   // this layout has it already (the builder ran again)
        else {
            uint64_t mem = rt_call(c, G_ALLOC, 3, (uint64_t)PART_SIZE, heap, (uint64_t)8);
            if (!mem) { ok = 0; break; }   // the UI heap is full: no dots rather than a crash
            rt_call(c, G_COPY_PART, 4, mem, tmpl, c->sp, (uint64_t)0);
            part = mem;
            rt_call(c, G_APPEND, 2, parent, rd64(part + PART_PANE));
        }
        p[i].pane = plausible(part) ? rd64(part + PART_PANE) : 0;
        p[i].circle = plausible(p[i].pane) ? keep_circle(p[i].pane) : 0;
        if (!p[i].circle) {
            ok = 0;
            rt_log("coop: map dots: copy %d: part %#llx", i, (unsigned long long)part);
            if (plausible(p[i].pane)) dump(p[i].pane, 0);
        }
        else show(p[i].pane, 0);
    }
    c->sp = sp;
    if (!ok) {
        for (int i = 0; i < NPART; i++) if (plausible(p[i].pane)) show(p[i].pane, 0);
        rt_log("coop: map dots: copies not as expected (UI heap full or another layout): no dots");
        return;
    }
    memcpy(g.part, p, sizeof p);
    g.o = o;
    rt_log("coop: map dots: %d copies of Pa_TargetTreasure_00 under N_SageRoot_00", NPART);
}

// The colour of a player: FNV-1a (32-bit) of the name's bytes, then murmur3's fmix32 finalizer, -> hue = hash % 360 degrees,
// saturation 0.8, value 1, so every dot is bright on the dark map. The same name gives the same colour in every game and
// session. fmix32 because FNV-1a's low bits barely change between short names (Saito 297, Dani 331, Josh 261, Zelda 283: all
// purple to pink, Saito's pair m4); mixed: Saito 358, Dani 162, Josh 250, Tulin 30. Two names may still land on near hues
// (about 1 in 10 for two players within 18 degrees either way); that is accepted.
static uint32_t name_rgba(const char *s) {
    uint32_t h = 2166136261u;
    for (; *s; s++) h = (h ^ (uint8_t)*s) * 16777619u;
    h ^= h >> 16, h *= 0x85ebca6bu, h ^= h >> 13, h *= 0xc2b2ae35u, h ^= h >> 16;
    float hue = (float)(h % 360u) / 60.0f, sat = 0.8f, x = 1.0f - fabsf(fmodf(hue, 2.0f) - 1.0f);
    float r = 0, gr = 0, b = 0;
    switch ((int)hue) {
    case 0: r = 1, gr = x; break;
    case 1: r = x, gr = 1; break;
    case 2: gr = 1, b = x; break;
    case 3: gr = x, b = 1; break;
    case 4: r = x, b = 1; break;
    default: r = 1, b = x; break;
    }
    r = 1 - sat + sat * r, gr = 1 - sat + sat * gr, b = 1 - sat + sat * b;
    return (uint32_t)lrintf(r * 255) | (uint32_t)lrintf(gr * 255) << 8 | (uint32_t)lrintf(b * 255) << 16 | 0xffu << 24;
}

static void place(const Part *p, float x, float y, float inv, float px, uint32_t rgba) {
    volatile float *t = (volatile float *)(uintptr_t)(p->pane + PANE_POS);
    t[0] = x, t[1] = y, t[2] = 0;
    volatile float *s = (volatile float *)(uintptr_t)(p->pane + PANE_SCALE);
    s[0] = s[1] = inv;   // the map's zoom undone: the same size at every zoom level
    volatile float *cs = (volatile float *)(uintptr_t)(p->circle + PANE_SCALE);
    cs[0] = cs[1] = px / (kCircle * kLoopScale);
    *(volatile uint8_t *)(uintptr_t)(p->circle + PANE_ALPHA) = 255;
    *(volatile uint8_t *)(uintptr_t)(p->pane + PANE_FLAGS) |= 0x10;
    *(volatile uint8_t *)(uintptr_t)(p->circle + PANE_FLAGS) |= 0x10;
    uint64_t mat = rd64(p->circle + PIC_MATERIAL);
    if (plausible(mat)) *(volatile uint32_t *)(uintptr_t)(mat + MAT_WHITE) = rgba;
    show(p->pane, 1);
}

void coop_mapdots_frame(Cpu *c, uint64_t o) {
    if (!plausible(o) || g.o != o) return;
    uint64_t ctx = o + O_CTX, layer_at = rd64(ctx + CTX_LAYER);
    if (!plausible(layer_at & ~7ull)) return;
    int shown = *(volatile int32_t *)(uintptr_t)layer_at;
    int minimap = *(volatile uint8_t *)(uintptr_t)(ctx + CTX_FLAGS) & 1;
    CoopTag tag[COOP_PLAYERS];
    int n = coop_player_tags(tag, COOP_PLAYERS), used = 0;
    float scale = rdf(rd64(ctx + CTX_SCALE)), radius = rdf(rd64(ctx + CTX_RADIUS));
    uint64_t centre = rd64(ctx + CTX_CENTRE);
    float cx = rdf(centre), cy = rdf(centre + 4);
    uint64_t sp = c->sp;
    c->sp = (sp - 0x20) & ~15ull;   // the position for the layer test, on the guest stack below everything the call uses
    volatile float *at = (volatile float *)(uintptr_t)c->sp;
    for (int i = 0; i < n && used < NSLOT; i++) {
        float x = tag[i].feet[0], y = -tag[i].feet[2];   // map plane: (x, -z)
        at[0] = tag[i].feet[0], at[1] = tag[i].feet[1] + LINK_Y_UP, at[2] = tag[i].feet[2];
        int layer = (int)(int32_t)rt_call(c, G_LAYER_AT, 2, c->sp, (uint64_t)0);
        if (layer != shown) continue;
        if (minimap && scale > 0) {
            float r = radius / 3.0f / scale, dx = x - cx, dy = y - cy;
            if (dx * dx + dy * dy > r * r) continue;
        }
        const Part *rim = &g.part[2 * used], *dot = &g.part[2 * used + 1];
        float inv = scale > 0 ? 1.0f / scale : 1.0f;
        place(rim, 3 * x, 3 * y, inv, RIM_PX, 0xff141414u);
        place(dot, 3 * x, 3 * y, inv, DOT_PX, name_rgba(tag[i].name));
        used++;
        if (!g_logged) g_logged = 1, rt_log("coop: map dots: %s shown (layer %d, %s)", tag[i].name, shown, minimap ? "minimap" : "map");
    }
    c->sp = sp;
    for (int k = used; k < NSLOT; k++) show(g.part[2 * k].pane, 0), show(g.part[2 * k + 1].pane, 0);
}
