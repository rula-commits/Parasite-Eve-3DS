// Camera mode: the game stands still while the player looks around.
//
// A picture is a sorted list of packets: painted tiles, characters, effects, and
// text. When the game is frozen, the last list is taken apart. The characters and
// Aya's weapon are 3D, so they are projected again from the new angle, in eighths
// of a dot. Effects are flat; each is moved to where its own distance puts it. The
// tiles are linked again by the game, for rooms wider than the screen. Moving and
// zooming is one enlargement of everything but text and gauges, done by gpu_3ds.c,
// so the painting and the characters stay together.
#include "common.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "pe1/psyq_gpu.h"
#include <libetc.h>
#include <psyz/gpu.h>
#include "pe1/battle_runtime.h"
#include "pe1/draw_buffers.h"
#include "pe1/draw_state.h"
#include "pe1/field_actor.h"
#include "pe1/game_state.h"
#include "pe1/geom_state.h"
#include "pe1/gte.h"
#include "pe1/menu_widget.h"
#include "pe1/pad_state.h"
#include "pe1/player_entity.h"
#include "pe1/render_buffers.h"
#include "pe1/render_camera.h"
#include "pe1/render_lighting.h"
#include "pe1/render_object.h"
#include "pe1/render_packets.h"
#include "pe1/render_prim.h"
#include "pe1/render_shadow.h"
#include "pe1/scene_dispatch.h"
#include "pe_hooks.h"
#include "pe_mod_host.h"
#include "port_3ds.h"

extern u32 g_GlobalFrameCounter[1];
extern u32 g_EntityRenderScratch[9];
extern u32 g_RenderFadeColour;
int Draw_CheckDrawStatus(void);
int Render_InitRoomPrimState(void *);
s32 Render_BuildMeshList(void);

#define PLACES 4096
#define FIRST 8          // nearer places hold text, gauges, and fades
#define FINE 8           // parts of a dot
#define FAR_AWAY 0x100000
#define RAD 0.01745329252f

static enum { OFF, WANTED, ON, STEP } state;
static int waited;       // game pictures, or refreshes, since the request
static bool leave, changed, want_picture, want_step, text_hidden;
static float yaw, pitch, zoom = 1, pan_x, pan_y;
static int target;       // which figure the camera turns around

typedef struct { RenderObjectEntity *o; FieldActor *a; bool drawn, shadow; int fits, wrong; } Figure;
#define FIGURES 65
static Figure fig[FIGURES];
static int figs;
static const FieldActor *target_actor;

typedef struct { u16 place, len; u32 at; } Extra;
#define EXTRAS 6000
#define WORDS 65536
typedef struct { RenderNativeTag tag; } Head;
static Extra extra[EXTRAS];
static int extras;
static u32 *kept, *text_out, *scene_out; // as the game made them; for this view: text, the rest
static u32 used;

static int slot;         // the draw buffer that holds the frozen picture
static float mid[3];     // the turning point: in the room, then as the camera sees it
static float eye[3];

bool Port_CameraOn(void) { return state >= ON; }
bool Port_CameraBusy(void) { return state != OFF; }
bool Port_CameraHold(void) { return state == STEP; }
bool Port_CameraTextHidden(void) { return text_hidden; }
float Port_CameraZoom(void) { return zoom; }

static bool Possible(void) {
    return Port_GameLoaded() && g_GeomScroll.words.viewMatrix && g_GeomScroll.words.projectionDistance &&
           Draw_CheckDrawStatus() == 0 && !(g_GameState.flags & 0x300) && !(g_GameStateFlags & 0x2004) &&
           (!g_MenuWidgetCurrentNode || g_GameStateFlags & 2) && g_GlobalFrameCounter[0] >= 2 && g_SceneDispatchCur == g_SceneDispatchToken;
}

void Port_CameraOpen(void) {
    if (state != OFF) return;
    if (!kept) kept = malloc(WORDS * 4);
    if (!text_out) text_out = malloc(WORDS * 4);
    if (!scene_out) scene_out = malloc((WORDS + EXTRAS * 2) * 4);
    if (!kept || !text_out || !scene_out) { Port_TouchMessage("Not enough memory for camera mode."); return; }
    state = WANTED;
    waited = 0;
    leave = want_picture = want_step = text_hidden = false;
    yaw = pitch = pan_x = pan_y = 0;
    zoom = 1;
    target_actor = NULL;
}
void Port_CameraClose(void) { leave = true; }
void Port_CameraReset(void) { yaw = pitch = pan_x = pan_y = 0; zoom = 1; changed = true; }
void Port_CameraTurn(float right, float up) { yaw += right; pitch += up; changed |= right != 0 || up != 0; } // degrees
void Port_CameraMove(float right, float down) { pan_x += right / zoom; pan_y += down / zoom; changed |= right != 0 || down != 0; } // dots
void Port_CameraZoomBy(float times) { zoom *= times; changed |= times != 1; }
void Port_CameraText(void) { text_hidden = !text_hidden; changed = true; }
void Port_CameraStep(void) { want_step = true; }
void Port_CameraPicture(void) { want_picture = true; }

// ------------------------------------------------------------ taking the picture apart
static size_t PacketBytes(const RenderObjectHeader *h) {
    return 2 * (h->packet34_count * sizeof(RenderPacket34) + h->packet28_count * sizeof(RenderPacket28) +
                h->packet24_count * sizeof(RenderPacket24) + h->packet1c_count * sizeof(RenderPacket1C));
}
static void AddFigure(RenderObjectEntity *o, FieldActor *a) {
    if (figs < FIGURES && o->header && o->draw_count && o->primitive_buffer && o->matrices) fig[figs++] = (Figure){.o = o, .a = a};
}
static GeomEntry *Entries(int *n) {
    *n = g_GeomState ? g_GeomState->entry_count06 : 0;
    return g_GeomState ? (GeomEntry *)((u8 *)g_GeomState + g_GeomState->entry_offset) : NULL;
}
// Whether this is one of the figure's own packets, for this draw buffer. -1: it lies between two of them.
static int Fits(const Figure *f, const u8 *p) {
    const RenderObjectHeader *h = f->o->header;
    const struct { u32 count, size; } kind[4] = {{h->packet34_count, sizeof(RenderPacket34)}, {h->packet28_count, sizeof(RenderPacket28)},
                                                 {h->packet24_count, sizeof(RenderPacket24)}, {h->packet1c_count, sizeof(RenderPacket1C)}};
    const u8 *b = f->o->primitive_buffer;
    if (p < b) return 0;
    u32 at = (u32)(p - b);
    for (int k = 0; k < 4; k++) {
        u32 all = 2 * kind[k].count * kind[k].size;
        if (at < all) return at % kind[k].size == 0 && (at / kind[k].size & 1) == (u32)slot && ((const RenderNativeTag *)p)->length == (kind[k].size - 8) / 4 ? 1 : -1;
        at -= all;
    }
    return 0;
}
// The game keeps figures that it does not draw. One without a model can still hold what an earlier
// character left behind, and that memory is another one's by now. Only what is in the picture counts.
static void FindDrawn(const RenderNativeTag *ot) {
    const RenderNativeTag *p = &ot[PLACES - 1];
    for (int guard = 0; guard < 40000; guard++) {
        if (!(p >= ot && p < ot + PLACES) && p->length)
            for (int i = 0; i < figs; i++) {
                int f = Fits(&fig[i], (const u8 *)p);
                if (f > 0) fig[i].fits++;
                else if (f < 0) fig[i].wrong++;
            }
        if (p->address == 0xFFFFFF || !p->address) break;
        p = (const RenderNativeTag *)p->address;
    }
    for (int i = 0; i < figs; i++) fig[i].drawn = fig[i].fits && !fig[i].wrong;
    for (int i = 0; i < figs; i++)
        for (int j = i + 1; j < figs && fig[i].drawn; j++) {
            const u8 *a = fig[i].o->primitive_buffer, *b = fig[j].o->primitive_buffer;
            if (!fig[j].drawn || a >= b + PacketBytes(fig[j].o->header) || b >= a + PacketBytes(fig[i].o->header)) continue;
            bool model_i = !fig[i].a || fig[i].a->model_state.model_header, model_j = !fig[j].a || fig[j].a->model_state.model_header;
            bool keep_i = model_i != model_j ? model_i : fig[i].fits >= fig[j].fits;
            (keep_i ? &fig[j] : &fig[i])->drawn = false;
        }
}
static bool Known(const u8 *p) { // a character's or the painting's packet: these are made anew for every view
    for (int i = 0; i < figs; i++) {
        if (fig[i].drawn && Fits(&fig[i], p) > 0) return true;
        if (fig[i].a && fig[i].a->shadow_quads && p == (const u8 *)&fig[i].a->shadow_quads[slot]) return fig[i].shadow = true;
    }
    int n;
    const GeomEntry *e = Entries(&n);
    for (int i = 0; i < n; i++, e++) {
        const u8 *t = e->u30.prim, *g = (const u8 *)e->u34.pagePackets;
        if (t && p >= t && p < t + 2 * e->prim_count * sizeof(RenderTilePacket)) return true;
        if (g && p >= g && p < g + 2 * e->prim_count * sizeof(RenderTexturePagePacket)) return true;
    }
    return false;
}

// Characters are lit only on the sides that were seen. The others get their light here.
static void LightAll(RenderObjectEntity *o) {
    if (o->flags_9C & 6) g_RenderFadeColour = o->fade_blue << 16 | o->fade_green << 8 | o->fade_red;
    else if (!(o->flags_9C & 9)) return; // lit once for all when the room was loaded
    Render_InitRoomPrimState(o);
    Render_DrawObject(o, &g_RenderLightingState);
    if (o->flags_9C & 8) Render_DrawObjectAlt(o, o->script_value9a, o->script_param97, o->script_param98, o->script_param99);
    Render_UpdateClutTable(o, 1, (s16)slot);
    g_RenderFadeColour = 0x808080;
}

static void Capture(void) {
    slot = g_ActiveDrawSlot ^ 1; // the last one that was drawn
    figs = extras = 0;
    used = 0;
    for (FieldActor *a = g_FieldActorListHead; a; a = a->next) AddFigure(&a->render_object, a);
    AddFigure(&g_GameState.scene_object, NULL);
    const RenderNativeTag *ot = (const RenderNativeTag *)g_OtBufferTable[slot], *p = &ot[PLACES - 1];
    int place = PLACES - 1, lost = 0;
    FindDrawn(ot);
    for (int guard = 0; guard < 40000; guard++) {
        if (p >= ot && p < ot + PLACES) place = (int)(p - ot);
        else if (p->length && !Known((const u8 *)p)) {
            if (extras < EXTRAS && p->length < 1024 && used + p->length <= WORDS) {
                extra[extras++] = (Extra){(u16)place, (u16)p->length, used};
                memcpy(kept + used, p + 1, p->length * 4);
                used += p->length;
            } else lost++;
        }
        if (p->address == 0xFFFFFF || !p->address) break;
        p = (const RenderNativeTag *)p->address;
    }
    int saved = g_ActiveDrawSlot, drawn = 0;
    g_ActiveDrawSlot = slot;
    for (int i = 0; i < figs; i++) if (fig[i].drawn) { drawn++; LightAll(fig[i].o); }
    g_ActiveDrawSlot = saved;
    static int logged;
    if (logged++ < 40) Port_Log("camera: %d of %d figures, %d other packets, %lu words, %d lost", drawn, figs, extras, (unsigned long)used, lost);
}

// ------------------------------------------------------------ the view
static float rot[3][3], move[3], turn[3][3]; // room to camera; camera to turned camera
static float dist, ofs_x, ofs_y;             // projection: distance and middle

static void PartToRoom(const RenderMatrix *m, const RenderVec3s *v, float out[3]) {
    for (int i = 0; i < 3; i++)
        out[i] = (m->rotation[i][0] * v->x + m->rotation[i][1] * v->y + m->rotation[i][2] * v->z) / 4096.0f + m->translation[i];
}
static void Middle(const RenderObjectEntity *o, float out[3]) {
    float lo[3] = {1e9f, 1e9f, 1e9f}, hi[3] = {-1e9f, -1e9f, -1e9f};
    for (int i = 0; i < o->header->part_count; i++) {
        const RenderObjectPart *part = &o->parts[i];
        if (part->visible != 1) continue;
        for (int j = 0; j < part->vertex_count; j++) {
            float p[3];
            PartToRoom(&o->matrices[i], &o->vertices[part->vertex_start + j], p);
            for (int k = 0; k < 3; k++) lo[k] = fminf(lo[k], p[k]), hi[k] = fmaxf(hi[k], p[k]);
        }
    }
    for (int k = 0; k < 3; k++) out[k] = lo[k] > hi[k] ? 0 : (lo[k] + hi[k]) / 2;
}
static bool CanTarget(const Figure *f) { return f->drawn && f->a; }
static void PickTarget(void) { // the same figure as before, else Aya, else the first one
    int found = -1;
    for (int i = 0; i < figs; i++) if (CanTarget(&fig[i]) && fig[i].a == target_actor) found = i;
    for (int i = 0; i < figs && found < 0; i++) if (CanTarget(&fig[i]) && fig[i].a == g_PlayerEntity) found = i;
    for (int i = 0; i < figs && found < 0; i++) if (CanTarget(&fig[i])) found = i;
    target = found;
    if (found >= 0) {
        target_actor = fig[found].a;
        Middle(fig[found].o, mid);
    } else if (g_PlayerEntity) {
        mid[0] = g_PlayerEntity->pos_x / 65536.0f; mid[1] = g_PlayerEntity->pos_y / 65536.0f; mid[2] = g_PlayerEntity->pos_z / 65536.0f;
    }
}
void Port_CameraNext(void) {
    for (int k = 1; k <= figs && target >= 0; k++) {
        int i = (target + k) % figs;
        if (!CanTarget(&fig[i])) continue;
        target_actor = fig[i].a;
        break;
    }
    PickTarget();
    pan_x = pan_y = 0;
    changed = true;
}

static float Clamp(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

// Works out the whole view. Returns how far the painting is scrolled, and the point that goes to the middle.
static void View(int *scroll_x, int *scroll_y, float *cx, float *cy) {
    const GteMatrix *m = g_GeomScroll.words.viewMatrix;
    const GeomScrollCoordinates *g = &g_GeomScroll.state.position;
    dist = (float)*g->projectionDistance;
    float r[3][3], n[3], a[3][3];
    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) r[i][j] = m->m[i][j] / 4096.0f;
    for (int i = 0; i < 3; i++) eye[i] = r[i][0] * mid[0] + r[i][1] * mid[1] + r[i][2] * mid[2] + m->t[i];
    float base = asinf(Clamp(r[2][1], -1, 1)) / RAD; // how far the room's camera looks down
    pitch = Clamp(base + pitch, fminf(base, -25), fmaxf(base, 85)) - base;
    if (yaw > 180) yaw -= 360;
    if (yaw < -180) yaw += 360;
    zoom = Clamp(zoom, 1, 6);
    // Around the upright through the turning point, then up or down.
    float len = sqrtf(r[0][1] * r[0][1] + r[1][1] * r[1][1] + r[2][1] * r[2][1]);
    for (int i = 0; i < 3; i++) n[i] = len > 0.01f ? r[i][1] / len : i == 1;
    float c = cosf(yaw * RAD), s = sinf(yaw * RAD), k = 1 - c;
    a[0][0] = c + n[0] * n[0] * k;        a[0][1] = n[0] * n[1] * k - n[2] * s; a[0][2] = n[0] * n[2] * k + n[1] * s;
    a[1][0] = n[1] * n[0] * k + n[2] * s; a[1][1] = c + n[1] * n[1] * k;        a[1][2] = n[1] * n[2] * k - n[0] * s;
    a[2][0] = n[2] * n[0] * k - n[1] * s; a[2][1] = n[2] * n[1] * k + n[0] * s; a[2][2] = c + n[2] * n[2] * k;
    c = cosf(pitch * RAD); s = sinf(pitch * RAD);
    for (int j = 0; j < 3; j++) turn[0][j] = a[0][j], turn[1][j] = c * a[1][j] - s * a[2][j], turn[2][j] = s * a[1][j] + c * a[2][j];
    for (int i = 0; i < 3; i++) {
        move[i] = eye[i];
        for (int j = 0; j < 3; j++) {
            rot[i][j] = turn[i][0] * r[0][j] + turn[i][1] * r[1][j] + turn[i][2] * r[2][j];
            move[i] += turn[i][j] * (m->t[j] - eye[j]);
        }
    }
    // The middle of the picture goes to the figure while zooming in, and stays on the painting.
    float x0 = g->x, x1 = g->x, y0 = g->y, y1 = g->y, tx = 160, ty = 112;
    if (g_GeomState) {
        const CameraViewport *v = (const CameraViewport *)((const u8 *)g_GeomState + g_GeomState->entry_offset_1C) + g->groupSelect;
        if (v->minX <= v->maxX) x0 = fminf(x0, v->minX), x1 = fmaxf(x1, v->maxX);
        if (v->minY <= v->maxY) y0 = fminf(y0, v->minY), y1 = fmaxf(y1, v->maxY);
    }
    if (eye[2] > 32) {
        tx = (s16)g->screenOffsetX + dist * eye[0] / eye[2];
        ty = (s16)g->screenOffsetY + dist * eye[1] / eye[2];
    }
    float in = 1 - 1 / zoom, x = g->x + (tx - 160) * in, y = g->y + (ty - 112) * in;
    float px = Clamp(x + pan_x, x0 - 160 * in, x1 + 160 * in), py = Clamp(y + pan_y, y0 - 112 * in, y1 + 112 * in);
    pan_x = px - x; pan_y = py - y; // pushing against the edge does not add up
    *scroll_x = (int)lrintf(Clamp(px, x0, x1));
    *scroll_y = (int)lrintf(Clamp(py, y0, y1));
    *cx = 160 + px - *scroll_x;
    *cy = 112 + py - *scroll_y;
    ofs_x = (s16)g->screenOffsetX + g->x - *scroll_x;
    ofs_y = (s16)g->screenOffsetY + g->y - *scroll_y;
}

// ------------------------------------------------------------ drawing it
static s16 Part(float v) { return (s16)lrintf(Clamp(v, -1023, 1023) * FINE); }
static u32 Point(float x, float y) { return (u16)Part(x) | (u32)(u16)Part(y) << 16; }

static int Project(const float p[3], u32 *xy) { // a point of the room; returns its distance
    float z = rot[2][0] * p[0] + rot[2][1] * p[1] + rot[2][2] * p[2] + move[2];
    if (z < 40) { *xy = 0; return FAR_AWAY; } // too near or behind: such shapes are left out
    float x = rot[0][0] * p[0] + rot[0][1] * p[1] + rot[0][2] * p[2] + move[0];
    float y = rot[1][0] * p[0] + rot[1][1] * p[1] + rot[1][2] * p[2] + move[1];
    *xy = Point(ofs_x - 0.5f + dist * x / z, ofs_y - 0.5f + dist * y / z); // as the PlayStation cuts off
    return z > 65535 ? 65535 : (int)z;
}
void Port_FinePart(const RenderObjectEntity *o, float out[3]);
static void DrawFigure(RenderObjectEntity *o) {
    int n = o->header->vertex_count;
    float rest[3];
    Port_FinePart(o, rest);
    for (int i = 0; i < o->header->part_count; i++) {
        const RenderObjectPart *part = &o->parts[i];
        if (part->visible != 1) continue;
        float centre[3];
        u32 edge = 0;
        bool cut = o->flags_9C & 0x10; // what lies below a height is drawn together into one point
        if (cut) {
            PartToRoom(&o->matrices[i], &o->bounds_vertices[i * 2], centre);
            centre[1] = o->script_value9a;
            Project(centre, &edge);
        }
        for (int j = 0; j < part->vertex_count && part->vertex_start + j < n; j++) {
            int k = part->vertex_start + j;
            float p[3];
            PartToRoom(&o->matrices[i], &o->vertices[k], p);
            float y = p[1];
            for (int c = 0; c < 3; c++) p[c] += rest[c];
            D_800A636C[k] = Project(p, &D_800B1644[k]);
            if (cut && y > o->script_value9a) D_800B1644[k] = edge;
        }
    }
    Port_FineOff(true); // these corners are fine already, in another way
    Render_DrawTexturedQuads(o);
    Port_FineOff(Port_WholeDots());
    Gpu3ds_ViewFine(o->primitive_buffer, o->primitive_buffer + PacketBytes(o->header));
}

// How the graphics commands of a packet are laid out: where its corners are.
static int Shape(const u32 *w, int left, int at[32], int *n) { // returns its length in words
    u32 code = w[0] >> 24;
    *n = 0;
    if (code < 0x20 || code >= 0x80) return code == 2 ? 3 : 1;
    if (code < 0x40) {
        int corners = code & 8 ? 4 : 3, i = 1;
        for (int k = 0; k < corners; k++) {
            at[(*n)++] = i++;
            if (code & 4) i++;
            if (code & 0x10 && k + 1 < corners) i++;
        }
        return i;
    }
    if (code < 0x60) {
        int points = code & 8 ? 1000 : 2, i = 1;
        for (int k = 0; k < points && i < left; k++) {
            if (code & 8 && k > 1 && (w[i] & 0xF000F000) == 0x50005000) return i + 1;
            if (*n < 32) at[(*n)++] = i;
            i++;
            if (code & 0x10 && (code & 8 || k + 1 < points)) i++;
        }
        return i;
    }
    at[(*n)++] = 1;
    return 2 + !!(code & 4) + !(code & 0x18);
}
static void Link(RenderNativeTag *ot, int place, void *packet, int len) {
    RenderNativeTag *t = packet;
    t->length = len;
    t->address = ot[place].address;
    ot[place].address = (uintptr_t)t;
}
#define X(v) ((float)(((v) & 0x7FF ^ 0x400) - 0x400))
#define Y(v) X((v) >> 16)
// Moves one effect by the turn, as a flat thing that keeps facing the camera. false: it is out of sight.
static bool Turned(u32 *w, int len, int *place) {
    const GeomScrollCoordinates *g = &g_GeomScroll.state.position;
    float ox = (s16)g->screenOffsetX, oy = (s16)g->screenOffsetY, x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    int at[32], n;
    for (int i = 0, l; i < len; i += l) {
        l = Shape(w + i, len - i, at, &n);
        for (int k = 0; k < n; k++) {
            u32 v = w[i + at[k]];
            float wide = 0, high = 0;
            if (w[i] >> 24 >= 0x60) {
                int kind = w[i] >> 27 & 3;
                u32 size = w[i + l - 1];
                wide = kind == 0 ? size & 0x3FF : kind == 1 ? 1 : kind == 2 ? 8 : 16;
                high = kind == 0 ? size >> 16 & 0x1FF : wide;
            }
            x0 = fminf(x0, X(v)); x1 = fmaxf(x1, X(v) + wide);
            y0 = fminf(y0, Y(v)); y1 = fmaxf(y1, Y(v) + high);
        }
    }
    bool whole = x1 - x0 >= 300 && y1 - y0 >= 200; // over the whole picture, like a flash
    float mx = (x0 + x1) / 2, my = (y0 + y1) / 2, z = *place * 4 + 2, nx = mx + ofs_x - ox, ny = my + ofs_y - oy, size = 1;
    if (whole) nx = mx, ny = my;
    else if (x0 <= x1 && (yaw != 0 || pitch != 0)) {
        float v[3] = {(mx - ox) * z / dist - eye[0], (my - oy) * z / dist - eye[1], z - eye[2]}, t[3];
        for (int i = 0; i < 3; i++) t[i] = turn[i][0] * v[0] + turn[i][1] * v[1] + turn[i][2] * v[2] + eye[i];
        if (t[2] < 40) return false;
        nx = ofs_x + dist * t[0] / t[2];
        ny = ofs_y + dist * t[1] / t[2];
        size = z / t[2];
        *place = (int)Clamp(t[2] / 4, FIRST, PLACES - 1);
    }
    for (int i = 0, l; i < len; i += l) {
        l = Shape(w + i, len - i, at, &n);
        float scale = w[i] >> 24 >= 0x60 ? 1 : size; // sprites have whole sizes only
        for (int k = 0; k < n; k++) {
            u32 v = w[i + at[k]];
            w[i + at[k]] = Point(nx + (X(v) - mx) * scale, ny + (Y(v) - my) * scale);
        }
    }
    return true;
}
static bool WholePicture(const u32 *w, int len) { // a fade, or the border of a scene
    int at[32], n;
    for (int i = 0, l; i < len; i += l) {
        l = Shape(w + i, len - i, at, &n);
        if ((w[i] >> 24 & 0xF8) == 0x60 && (w[i + 2] & 0x3FF) >= 300) return true;
    }
    return false;
}

// The last look before it is drawn: a link to anything but a packet would take the game down. What is wrong is cut out.
static bool Sound(RenderNativeTag *ot, const u32 *text, const u32 *scene) {
    static int logged;
    RenderNativeTag *p = &ot[PLACES - 1], *last = p;
    int place = PLACES - 1;
    for (int guard = 0; guard < 40000; guard++) {
        const u32 *w = (const u32 *)p;
        bool own = p >= ot && p < ot + PLACES, good = !((uintptr_t)p & 3);
        if (good && own) place = (int)(p - ot), good = !p->length;
        else if (good) good = ((w >= text_out && w < text) || (w >= scene_out && w < scene) || Known((const u8 *)p) ||
                                (!place && p->length <= 4 && p->address == 0xFFFFFF)) && p->length < 1024; // or the mark that ends every list
        if (!good) {
            if (logged++ < 10) Port_Log("camera: bad link %p from %p, place %d, left out", (void *)p, (void *)last, place);
            if (own) return false;
            last->address = place ? (uintptr_t)&ot[place - 1] : 0xFFFFFF;
        } else last = p;
        if (last->address == 0xFFFFFF) return true;
        if (!last->address) { last->address = 0xFFFFFF; return true; }
        p = (RenderNativeTag *)last->address;
    }
    if (logged++ < 10) Port_Log("camera: a list without an end");
    return false;
}

static uint32_t draw_us, draws;
static void Redraw(void) {
    uint64_t t0 = Port_Us();
    int saved = g_ActiveDrawSlot, sx, sy;
    float cx, cy;
    u32 view[9];
    RenderNativeTag *ot = (RenderNativeTag *)g_OtBufferTable[slot];
    GeomScrollCoordinates *g = &g_GeomScroll.state.position;
    s16 gx = g->x, gy = g->y;
    View(&sx, &sy, &cx, &cy);
    Gpu3ds_View(true, zoom, cx, cy);
    g_ActiveDrawSlot = slot;
    ClearOTagR(ot, PLACES);

    memcpy(view, g_EntityRenderScratch, sizeof view);
    GteMatrix *m = (GteMatrix *)g_EntityRenderScratch; // shadows are drawn by the game itself
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) m->m[i][j] = (s16)lrintf(rot[i][j] * 4096);
        m->t[i] = (s32)lrintf(move[i]);
    }
    for (int i = 0; i < figs; i++) {
        if (fig[i].drawn) DrawFigure(fig[i].o);
        if (fig[i].shadow) {
            gte_SetGeomOffset((int)lrintf(ofs_x), (int)lrintf(ofs_y));
            Render_DrawActorShadow((RenderShadowActor *)fig[i].a);
        }
    }
    memcpy(g_EntityRenderScratch, view, sizeof view);
    gte_ctc2_26(view[8]);
    Render_ResetGteScreenOffset();

    u32 *text = text_out, *scene = scene_out;
    for (int i = extras - 1; i >= 0; i--) { // the last one linked is drawn first
        const Extra *e = &extra[i];
        int place = e->place;
        const u32 *from = kept + e->at;
        if (place < FIRST) {
            if (text_hidden && !WholePicture(from, e->len)) continue;
            if (text + e->len + 2 > text_out + WORDS) continue;
            memcpy(text + 2, from, e->len * 4);
            Link(ot, place, text, e->len);
            text += e->len + 2;
        } else {
            memcpy(scene + 2, from, e->len * 4);
            if (!Turned(scene + 2, e->len, &place)) continue;
            Link(ot, place, scene, e->len);
            scene += e->len + 2;
        }
    }
    Gpu3ds_ViewFine(scene_out, scene);

    g->x = (s16)sx; g->y = (s16)sy;
    if (g_GeomState) Render_BuildMeshList();
    g->x = gx; g->y = gy;
    g_ActiveDrawSlot = saved;

    Psyz_GpuPrepareInterpolatedPresent(-1);
    PutDispEnv(&g_RenderDispEnvArray[slot ^ 1]); // shows what this buffer holds
    Psyz_GpuBeginInterpolationFrame();
    if (Sound(ot, text, scene)) DrawOTagEnv(&ot[PLACES - 1], &g_RenderDrawEnvArray[slot]);
    Gpu3ds_View(false, 1, 160, 112);
    draw_us += (uint32_t)(Port_Us() - t0);
    draws++;
}

// ------------------------------------------------------------ pictures on the SD card
static u32 crc_table[256];
static u32 Crc(u32 c, const u8 *p, size_t n) { while (n--) c = crc_table[(c ^ *p++) & 255] ^ c >> 8; return c; }
static void Big(u8 *p, u32 v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static bool Chunk(FILE *f, const char *name, const u8 *p, u32 n) {
    u8 h[8], t[4];
    Big(h, n);
    memcpy(h + 4, name, 4);
    Big(t, ~Crc(Crc(~0u, h + 4, 4), p, n));
    return fwrite(h, 1, 8, f) == 8 && (!n || fwrite(p, 1, n, f) == n) && fwrite(t, 1, 4, f) == 4;
}
bool Port_WritePng(const char *path, const u16 *px, int w, int h) { // PS1 colours; not packed, which would take long
    if (!crc_table[1])
        for (u32 i = 0; i < 256; i++) { u32 c = i; for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ c >> 1 : c >> 1; crc_table[i] = c; }
    u32 row = 1 + w * 3, size = 2 + h * (5 + row) + 4, a = 1, b = 0;
    u8 *z = malloc(size), *p = z, head[13] = {0};
    if (!z) return false;
    *p++ = 0x78; *p++ = 1;
    for (int y = 0; y < h; y++) {
        *p++ = y == h - 1;
        *p++ = (u8)row; *p++ = (u8)(row >> 8); *p++ = (u8)~row; *p++ = (u8)(~row >> 8);
        u8 *line = p;
        *p++ = 0;
        for (int x = 0; x < w; x++, px++)
            for (int k = 0; k < 15; k += 5) { int v = *px >> k & 31; *p++ = (u8)(v << 3 | v >> 2); }
        for (; line < p; line++) { a += *line; if (a >= 65521) a -= 65521; b += a; if (b >= 65521) b -= 65521; }
    }
    Big(p, b << 16 | a);
    Big(head, w); Big(head + 4, h);
    head[8] = 8; head[9] = 2;
    FILE *f = fopen(path, "wb");
    bool ok = f && fwrite("\x89PNG\r\n\x1a\n", 1, 8, f) == 8 && Chunk(f, "IHDR", head, 13) && Chunk(f, "IDAT", z, size) && Chunk(f, "IEND", NULL, 0);
    if (f && fclose(f)) ok = false;
    if (!ok) remove(path);
    free(z);
    return ok;
}
#define PICTURES "sdmc:/parasite-eve/pictures"
static void SavePicture(void) {
    static int number;
    char path[80], text[80];
    struct stat st;
    mkdir(PICTURES, 0777);
    do snprintf(path, sizeof path, PICTURES "/picture-%03d.png", ++number); while (number < 999 && !stat(path, &st));
    const RECT *r = &g_RenderDrawEnvArray[slot].clip;
    int s = Gpu3ds_GetWide() ? 2 : 1;
    u16 *px = malloc(r->w * r->h * s * s * 2);
    bool ok = px && number < 999;
    if (ok) Gpu3ds_ReadSharp(r->x, r->y, r->w, r->h, px);
    ok = ok && Port_WritePng(path, px, r->w * s, r->h * s);
    free(px);
    snprintf(text, sizeof text, ok ? "Saved as picture-%03d.png" : "The picture could not be saved.", number);
    if (!ok) number--;
    Port_Log("camera: %s", text);
    Port_TouchMessage(text);
}

// ------------------------------------------------------------ in the game's loop
static void Done(const char *why) {
    if (state == ON || state == STEP) {
        Port_ReleasePads();
        Psyz_GpuResetInterpolation();
        Port_Log("camera: closed%s, %lu views, %.1f ms each", why ? why : "", (unsigned long)draws, draws ? draw_us / 1000.0 / draws : 0);
        draw_us = draws = 0;
    }
    state = OFF;
    text_hidden = false;
}
static int Frame(void *ctx, void *user) { // before the game moves on by one picture
    (void)ctx; (void)user;
    if (state == OFF || state == ON) return 0;
    if (!Possible()) {
        if (state == STEP) Done(": the scene changed");
        else if (++waited > 20) { state = OFF; Port_TouchMessage("Camera mode is not possible here."); }
        return 0;
    }
    if (state == WANTED) Port_Log("camera: opened, room %08x, flags %08x", (unsigned)g_SceneDispatchCur, (unsigned)g_GameStateFlags);
    state = ON;
    unsigned paused = g_GameStateFlags & 1;
    g_GameStateFlags |= 1; // the game's own clocks stand still too
    Capture();
    PickTarget();
    changed = true;
    want_step = false;
    bool eyes = false, wide = false;
    for (int since = 0; !leave && !want_step; since++) {
        if (eyes != Gpu3ds_GetEyes() || wide != Gpu3ds_GetWide() || since % 15 == 14) changed = true;
        eyes = Gpu3ds_GetEyes();
        wide = Gpu3ds_GetWide();
        if (changed) { changed = false; Redraw(); }
        VSync(0);
        if (want_picture) { want_picture = false; SavePicture(); }
    }
    g_GameStateFlags = (g_GameStateFlags & ~1u) | paused;
    if (leave) { leave = false; Done(NULL); }
    else { state = STEP; waited = 0; } // the next picture of the game is not shown as it is
    return 0;
}
// Every refresh of the screen. A step that finds no way back must not leave the screen frozen.
void Port_CameraTick(void) {
    if (state == STEP && ++waited > 90) Done(": no picture came");
    if (state == WANTED && ++waited > 120) { state = OFF; Port_TouchMessage("Camera mode is not possible here."); }
}
static int SceneEnd(void *ctx, void *user) { (void)ctx; (void)user; if (state != OFF) Done(": the room was left"); return 0; }

void Port_CameraRegister(const char *id) {
    pe_hook_add(PE_HOOK_FRAME, Frame, NULL, PE_PRIORITY_LATE, id);
    pe_hook_add(PE_HOOK_SCENE_END, SceneEnd, NULL, PE_PRIORITY_NORMAL, id);
}
