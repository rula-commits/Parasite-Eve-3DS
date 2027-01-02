// The bottom screen: a room map while exploring, large buttons and gauges in a
// fight, and the game's own menus, mirrored so that their rows can be tapped.
// Windows and letters are the game's: its tile, frame, font and Window Color,
// taken from video memory once the game has put them there.
#include "common.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <libetc.h>
#include "pe1/aya.h"
#include "pe1/battle.h"
#include "pe1/battle_runtime.h"
#include "pe1/collision_database.h"
#include "pe1/draw_state.h"
#include "pe1/field_actor.h"
#include "pe1/game_state.h"
#include "pe1/geom_state.h"
#include "pe1/menu_widget.h"
#include "pe1/mouse_input.h"
#include "pe1/player_entity.h"
#include "pe1/render_matrix_slot.h"
#include "pe1/scene_dispatch.h"
#include "pe1/resident_tables.h"
#include "pe1/text_render.h"
#include "port_3ds.h"

#undef MIN
#undef MAX
#undef CLAMP
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define CLAMP(v, a, b) ((v) < (a) ? (a) : (v) > (b) ? (b) : (v))
#define W 320
#define H 240
#define RGB(r, g, b) ((u16)(((r) >> 3) << 11 | ((g) >> 2) << 5 | (b) >> 3))
enum { BG = 0, INK = RGB(232, 236, 240), DIM = RGB(150, 160, 172), AMBER = RGB(255, 205, 80) };

static u16 px[H][W];
static int dx0 = W, dy0 = H, dx1, dy1; // changed area

static void Touched(int x0, int y0, int x1, int y1) {
    if (x0 < dx0) dx0 = x0;
    if (y0 < dy0) dy0 = y0;
    if (x1 > dx1) dx1 = x1;
    if (y1 > dy1) dy1 = y1;
}
static void Fill(int x, int y, int w, int h, u16 c) {
    int x1 = x + w > W ? W : x + w, y1 = y + h > H ? H : y + h;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x >= x1 || y >= y1) return;
    for (int j = y; j < y1; j++)
        for (int i = x; i < x1; i++) px[j][i] = c;
    Touched(x, y, x1, y1);
}

// ------------------------------------------------------------ the game's windows and letters
#define FONT_ROWS 48 // digits and Latin letters
static u16 tile[32][32], letters[FONT_ROWS][256]; // letters: 0 where nothing is drawn
static bool have_tile, have_font;
static u32 frame_colour[2] = {0x404040, 0x404040}; // Window Color and the shade made from it

static u16 FromPs1(u16 c) { return (u16)((c & 31) << 11 | (c >> 5 & 31) << 6 | (c >> 10 & 31)); }

static bool LoadTile(void) {
    static u16 raw[32 * 8], clut[16];
    Gpu3ds_Read(448, 228, 16, 1, clut);
    Gpu3ds_Read(448, 0, 8, 32, raw);
    int seen = 0;
    for (int y = 0; y < 32; y++)
        for (int x = 0; x < 32; x++) {
            int i = raw[y * 8 + x / 4] >> (x & 3) * 4 & 15;
            seen |= clut[i] ? 1 << i : 0;
            tile[y][x] = FromPs1(clut[i]);
        }
    return __builtin_popcount(seen) >= 3;
}
static bool LoadFont(void) {
    static u16 raw[FONT_ROWS * 64], clut[16];
    if (!g_ResidentDataPack.directory.glyphMetrics) return false;
    Gpu3ds_Read(448, 34, 16, 1, clut);
    Gpu3ds_Read(320, 0, 64, FONT_ROWS, raw);
    for (int y = 0; y < FONT_ROWS; y++)
        for (int x = 0; x < 256; x++) {
            u16 c = clut[raw[y * 64 + x / 4] >> (x & 3) * 4 & 15];
            letters[y][x] = c ? FromPs1(c) | 0x20 : 0; // 0x20: black that is drawn
        }
    for (int c = 'A'; c <= 'Z'; c++) { // does it look like letters?
        PeTextLetter l;
        PeText_ResolveLetter(PE_TEXT_MENU, c, 1, &l);
        int ink = 0;
        if (l.w < 2 || l.w > 12 || l.v + 12 > FONT_ROWS) return false;
        for (int y = 0; y < 12; y++)
            for (int x = 0; x < l.w; x++) ink += letters[l.v + y][l.u + x] != 0;
        if (ink < 8 || ink == 12 * l.w) return false;
    }
    return true;
}

static u16 Mix(u16 c, u32 colour, int half, int sign) { // colour: 0xBBGGRR, as the PS1 adds or takes it
    int r = (c >> 11) + sign * (int)((colour & 0xFF) >> 3 >> half), b = (c & 31) + sign * (int)((colour >> 16 & 0xFF) >> 3 >> half);
    int g = (c >> 5 & 63) + sign * (int)((colour >> 8 & 0xFF) >> 2 >> half);
    return (u16)(CLAMP(r, 0, 31) << 11 | CLAMP(g, 0, 63) << 5 | CLAMP(b, 0, 31));
}
#define CURSOR 0xFF4000 // the blue of the game's menu cursor

static u16 Back(int x, int y) { // inside of a window
    if (have_tile) return tile[y & 31][x & 31];
    int n = (x * 7 + y * 13 ^ x * y) & 15;
    return n < 4 ? RGB(40, 44, 48) : RGB(32, 36, 40);
}
static void Window(int x, int y, int w, int h, bool lit) {
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) {
            u16 c = Back(i, j);
            if (lit) c = Mix(c, CURSOR, 1, 1);
            int top = j, left = i, low = h - 1 - j, right = w - 1 - i, near = MIN(MIN(top, left), MIN(low, right));
            if (near < 2) { // two lines of frame: lighter above and left, darker below and right
                if (near == top) c = Mix(c, frame_colour[0], 0, 1);
                else if (near == low) c = Mix(c, frame_colour[1], 0, -1);
                else if (near == left) c = Mix(c, frame_colour[0], 1, 1);
                else c = Mix(c, frame_colour[1], 1, -1);
            }
            px[y + j][x + i] = c;
        }
    Touched(x, y, x + w, y + h);
}
static void Inside(int wx, int wy, int x, int y, int w, int h) { // wipes part of the window at wx, wy
    for (int j = y; j < y + h; j++)
        for (int i = x; i < x + w; i++) px[j][i] = Back(i - wx, j - wy);
    Touched(x, y, x + w, y + h);
}

static int Letter(int x, int y, int scale, u16 c, char ch, bool draw) { // returns how far to move on
    if (have_font) {
        PeTextLetter l;
        PeText_ResolveLetter(PE_TEXT_MENU, (u8)ch, 1, &l);
        for (int j = 0; draw && ch != ' ' && j < 12; j++)
            for (int i = 0; i < l.w; i++) {
                u16 p = letters[(l.v + j) % FONT_ROWS][(l.u + i) & 255];
                if (!p) continue;
                if (c != INK) p = (u16)(((p >> 11) * (c >> 11) / 31) << 11 | ((p >> 5 & 63) * (c >> 5 & 63) / 63) << 5 | (p & 31) * (c & 31) / 31);
                Fill(x + (l.x + i) * scale, y + j * scale, scale, scale, p);
            }
        return l.advance * scale;
    }
    const unsigned char *font = Port_Font();
    for (int j = 0; draw && j < 8; j++)
        for (int i = 0; i < 8; i++)
            if (font[(unsigned char)ch * 8 + j] & (0x80 >> i)) Fill(x + i * scale, y + (j + 2) * scale, scale, scale, c);
    return 8 * scale;
}
static int TextWidth(int scale, const char *s) {
    int w = 0;
    while (*s) w += Letter(0, 0, scale, 0, *s++, false);
    return w;
}
static void Text(int x, int y, int scale, u16 c, const char *s) {
    while (*s) x += Letter(x, y, scale, c, *s++, true);
}
static void TextMid(int x, int w, int y, int scale, u16 c, const char *s) { Text(x + (w - TextWidth(scale, s)) / 2, y, scale, c, s); }

// ------------------------------------------------------------ buttons
enum { A_NONE, A_PAD, A_SHARP, A_SMOOTH, A_OPTIONS, A_WHEEL_UP, A_WHEEL_DOWN, A_BACK, A_TITLE, A_QUIT, A_EXTRAS, A_EXTRA, A_SAVES, A_SAVE, A_LOAD,
       A_NEARER, A_FARTHER, A_CAMERA, A_CAM_IN, A_CAM_OUT, A_CAM_NEXT, A_CAM_RESET, A_CAM_STEP, A_CAM_TEXT, A_CAM_PICTURE };
typedef struct { short x, y, w, h; int action; u32 pad; const char *label, *note; } Button;

static const Button field_buttons[] = {
    {224, 69, 92, 44, A_PAD, PADRup, "Menu", "Items"},
    {224, 116, 92, 44, A_PAD, PADRdown, "Act", "Use, talk"},
    {224, 163, 92, 23, A_SAVES, 0, "Save, load", 0},
    {224, 188, 92, 23, A_CAMERA, 0, "Camera", 0},
    {224, 213, 92, 23, A_OPTIONS, 0, "Options", 0},
    {144, 4, 38, 21, A_FARTHER, 0, "-", 0}, // the map's own
    {182, 4, 38, 21, A_NEARER, 0, "+", 0}, {0}};
static const Button fight_buttons[] = {
    {4, 90, 206, 70, A_PAD, PADRdown, "Attack", "Tap again to fire"},
    {4, 164, 206, 72, A_PAD, PADRup, "Commands", "Items, PE, escape"},
    {214, 90, 102, 35, A_PAD, PADLright, "Target", "Next one"},
    {214, 127, 102, 35, A_PAD, PADRright, "Cancel", 0},
    {214, 164, 102, 35, A_CAMERA, 0, "Camera", 0},
    {214, 201, 102, 35, A_OPTIONS, 0, "Options", 0}, {0}};
static const Button menu_buttons[] = {
    {0, 224, 160, 16, A_BACK, 0, "Back", 0},
    {160, 224, 80, 16, A_WHEEL_UP, 0, "Up", 0},
    {240, 224, 80, 16, A_WHEEL_DOWN, 0, "Down", 0}, {0}};
static const Button choice_buttons[] = { // a question in a conversation
    {0, 224, 90, 16, A_BACK, 0, "Back", 0},
    {90, 224, 90, 16, A_CAMERA, 0, "Camera", 0},
    {180, 224, 70, 16, A_WHEEL_UP, 0, "Up", 0},
    {250, 224, 70, 16, A_WHEEL_DOWN, 0, "Down", 0}, {0}};
static const Button camera_buttons[] = {
    {4, 128, 76, 36, A_CAM_OUT, 0, "Zoom out", "L"},
    {83, 128, 76, 36, A_CAM_IN, 0, "Zoom in", "R"},
    {162, 128, 76, 36, A_CAM_NEXT, 0, "Who", "SELECT"},
    {241, 128, 75, 36, A_CAM_RESET, 0, "Reset", "START"},
    {4, 167, 76, 36, A_CAM_STEP, 0, "Step", "A"},
    {83, 167, 76, 36, A_CAM_TEXT, 0, "Text", 0},
    {162, 167, 76, 36, A_CAM_PICTURE, 0, "Picture", "Y"},
    {241, 167, 75, 36, A_CAMERA, 0, "Close", "B"}, {0}};
static const Button title_buttons[] = { // the title screen
    {0, 224, 80, 16, A_BACK, 0, "Back", 0},
    {80, 224, 120, 16, A_SAVES, 0, "Load a slot", 0},
    {200, 224, 60, 16, A_WHEEL_UP, 0, "Up", 0},
    {260, 224, 60, 16, A_WHEEL_DOWN, 0, "Down", 0}, {0}};
static const Button option_buttons[] = {
    {4, 4, 102, 40, A_SHARP, 0, "Sharp picture", 0},
    {109, 4, 102, 40, A_SMOOTH, 0, "60 a second", 0},
    {214, 4, 102, 40, A_EXTRAS, 0, "Extras", "More options"},
    {4, 200, 106, 36, A_TITLE, PADL1 | PADL2 | PADR1 | PADR2 | PADstart | PADselect, "Title screen", 0}, // the game's own way back
    {114, 200, 106, 36, A_QUIT, 0, "Quit game", 0},
    {224, 200, 92, 36, A_OPTIONS, 0, "Close", "B"}, {0}};
static Button extra_buttons[16]; // two columns of switches, then Close
static const Button *ExtraButtons(void) {
    if (!extra_buttons[0].w) {
        int n = MIN(Port_ExtraCount(), 10);
        for (int i = 0; i < n; i++)
            extra_buttons[i] = (Button){(short)(i & 1 ? 162 : 4), (short)(4 + i / 2 * 39), 154, 37, A_EXTRA, (u32)i, Port_ExtraName(i), 0};
        extra_buttons[n] = (Button){224, 200, 92, 36, A_EXTRAS, 0, "Close", "B"};
    }
    return extra_buttons;
}
#define SLOTS 5
static char slot_text[SLOTS][2][40];
static bool slot_used[SLOTS];
static Button save_buttons[SLOTS * 2 + 2];
static const Button *sure; // tapped once: a second tap does it
static unsigned sure_until;

static const Button *held;

static void DrawButton(const Button *b) {
    const char *note = b->note;
    if (b->action == A_SHARP) note = Gpu3ds_GetEyes() ? "Not in 3D" : Gpu3ds_GetWide() ? "On" : "Off";
    if (b->action == A_SMOOTH) note = Gpu3ds_GetSmooth() ? "On" : "Off";
    bool on = b->action == A_SHARP || b->action == A_SMOOTH || b == sure;
    if (b->action == A_EXTRA) note = Port_ExtraValue((int)b->pad, &on);
    if (b->action == A_CAM_TEXT) note = Port_CameraTextHidden() ? "Hidden, X" : "Shown, X", on = Port_CameraTextHidden();
    if (b == sure) note = b->action == A_SAVE || b->action == A_LOAD ? "Sure?" : "Tap again";
    Window(b->x, b->y, b->w, b->h, b == held);
    int scale = b->h >= (b->w < 100 ? 44 : 50) && TextWidth(2, b->label) <= b->w - 12 ? 2 : 1;
    int text = 12 * scale + (note ? 16 : 0), y = b->y + (b->h - text) / 2;
    TextMid(b->x, b->w, y, scale, INK, b->label);
    if (note) TextMid(b->x, b->w, y + 12 * scale + 4, 1, on ? AMBER : b == held ? INK : DIM, note);
}

// ------------------------------------------------------------ which screen
enum { S_NONE, S_FIELD, S_FIGHT, S_MENU, S_OPTIONS, S_EXTRAS, S_SAVES, S_CAMERA };
static int screen;
static bool options, extras, saves;
static unsigned frame, choice_frame;

// The game reports the dialogue choices that it draws; the linker sends that call here.
void __real_Mouse_NoteDialogueChoice(int left, int right, int y, int count);
void __wrap_Mouse_NoteDialogueChoice(int left, int right, int y, int count) {
    choice_frame = frame + 1;
    __real_Mouse_NoteDialogueChoice(left, right, y, count);
}

bool Port_GameLoaded(void) { return g_AyaSaveState.max_hp && g_PlayerEntity && (u32)g_SceneDispatchCur != 0xA9400048u; } // not the title
static int PickScreen(void) {
    bool loaded = Port_GameLoaded();
    // The game goes on behind these screens. When it opens a menu or a fight begins, its own screen is needed.
    static bool was_menu, was_fight;
    bool menu = loaded && g_MenuWidgetCurrentNode, fight = loaded && g_GameStateFlags & 2;
    if ((menu && !was_menu) || (fight && !was_fight)) {
        if (extras) Port_ExtrasSave();
        saves = options = extras = false;
    }
    was_menu = menu;
    was_fight = fight;
    if (Port_CameraOn()) return S_CAMERA;
    if (saves) return S_SAVES;
    if (options) return extras ? S_EXTRAS : S_OPTIONS;
    if (!loaded || g_MenuWidgetCurrentNode || (choice_frame && frame - choice_frame <= 4)) return S_MENU;
    return g_GameStateFlags & 2 ? S_FIGHT : S_FIELD;
}
static const Button *Buttons(void) {
    static const Button *const sets[] = {option_buttons, field_buttons, fight_buttons, menu_buttons, option_buttons, 0, save_buttons, camera_buttons};
    if (screen == S_EXTRAS) return ExtraButtons();
    if (screen == S_MENU && (u32)g_SceneDispatchCur == 0xA9400048u) return title_buttons;
    if (screen == S_MENU && !g_MenuWidgetCurrentNode && Port_GameLoaded()) return choice_buttons;
    return sets[screen];
}

// ------------------------------------------------------------ room map
#define MX 8
#define MY 24
#define MW 208
#define MH 208
#define NEAREST 3
static u16 map[MH][MW];                          // the part in the window
static u8 kind[MH * NEAREST][MW * NEAREST];      // all of it, at this size: 0 nothing, 1 floor, 2 its edge
static const void *map_db;
static int map_check, map_turn = -1;
static float map_scale;
static int map_cx, map_cz;
static int dot_x = -1, dot_y;
static int near = 1;                             // how many times larger the maps are
static bool panned;                              // the player moved the map: it stays there until Aya walks off
static int look_x, look_y;                       // the place of the map in the middle of the window
static int pan_from_x, pan_from_z;
static bool map_moved;
static void PanMap(int right, int down) {
    look_x -= right;
    look_y -= down;
    if (g_PlayerEntity) { pan_from_x = g_PlayerEntity->pos_x >> 16; pan_from_z = g_PlayerEntity->pos_z >> 16; }
    panned = map_moved = true;
}

static bool VertexXZ(unsigned index, int *x, int *z) {
    if (index > 0x7FFF) return false;
    if (g_CollisionPlaneTable) {
        const CollisionVertexXYZ *v = &g_CollisionDb->vertices.xyz[index];
        *x = (s16)v->x; *z = (s16)v->z;
    } else {
        const CollisionVertexXZ *v = &g_CollisionDb->vertices.xz[index];
        *x = (s16)v->x; *z = (s16)v->z;
    }
    return true;
}
static const u16 *TriangleVertices(int i) {
    return g_CollisionPlaneTable ? g_CollisionDb->triangles.xyz[i].layout.links.vertices
                                 : g_CollisionDb->triangles.xz[i].layout.links.vertices;
}

// Quarter turn that puts "away from the camera" at the top of the map.
static int CameraTurn(void) {
    const GteMatrix *m = g_ViewMatrixSlot.value;
    if (!m) return 0;
    int fx = m->m[2][0], fz = m->m[2][2];
    if (abs(fz) >= abs(fx)) return fz >= 0 ? 0 : 2;
    return fx >= 0 ? 1 : 3;
}
static void ToMap(int x, int z, int *mx, int *my) {
    int a = x - map_cx, b = z - map_cz, u, v; // u: right, v: away
    switch (map_turn) {
    case 0: u = a; v = b; break;
    case 1: u = -b; v = a; break;
    case 2: u = -a; v = -b; break;
    default: u = b; v = -a;
    }
    // The camera's right-hand side decides whether the picture is mirrored.
    const GteMatrix *m = g_ViewMatrixSlot.value;
    if (m) {
        int rx = map_turn == 0 ? 1 : map_turn == 2 ? -1 : 0, rz = map_turn == 1 ? -1 : map_turn == 3 ? 1 : 0;
        if (m->m[0][0] * rx + m->m[0][2] * rz < 0) u = -u;
    }
    *mx = MW * near / 2 + (int)(u * map_scale);
    *my = MH * near / 2 - (int)(v * map_scale);
}

static void MapTriangle(int ax, int ay, int bx, int by, int cx, int cy) {
    int x0 = MIN(ax, MIN(bx, cx)), x1 = MAX(ax, MAX(bx, cx)), y0 = MIN(ay, MIN(by, cy)), y1 = MAX(ay, MAX(by, cy));
    x0 = MAX(x0, 0); y0 = MAX(y0, 0); x1 = MIN(x1, MW * near - 1); y1 = MIN(y1, MH * near - 1);
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++) {
            int p = (bx - ax) * (y - ay) - (by - ay) * (x - ax);
            int q = (cx - bx) * (y - by) - (cy - by) * (x - bx);
            int r = (ax - cx) * (y - cy) - (ay - cy) * (x - cx);
            if ((p >= 0 && q >= 0 && r >= 0) || (p <= 0 && q <= 0 && r <= 0)) kind[y][x] = 1;
        }
}

static bool BuildMap(void) {
    int n = g_CollisionDb ? g_CollisionDb->triangleCount : 0;
    int x0 = 32767, z0 = 32767, x1 = -32768, z1 = -32768;
    memset(kind, 0, sizeof kind);
    if (!n || !g_CollisionDb->vertices.pointer || !g_CollisionDb->triangles.pointer) return false;
    for (int i = 0; i < n; i++)
        for (int k = 0; k < 3; k++) {
            int x, z;
            if (!VertexXZ(TriangleVertices(i)[k], &x, &z)) continue;
            x0 = MIN(x0, x); x1 = MAX(x1, x); z0 = MIN(z0, z); z1 = MAX(z1, z);
        }
    if (x1 <= x0 || z1 <= z0) return false;
    map_cx = (x0 + x1) / 2;
    map_cz = (z0 + z1) / 2;
    map_scale = (float)(MW - 16) * near / MAX(x1 - x0, z1 - z0);
    for (int i = 0; i < n; i++) {
        int mx[3], my[3], ok = 1;
        for (int k = 0; k < 3; k++) {
            int x, z;
            ok &= VertexXZ(TriangleVertices(i)[k], &x, &z);
            if (ok) ToMap(x, z, &mx[k], &my[k]);
        }
        if (ok) MapTriangle(mx[0], my[0], mx[1], my[1], mx[2], my[2]);
    }
    for (int y = 1; y < MH * near - 1; y++) // edge: floor that touches no floor
        for (int x = 1; x < MW * near - 1; x++)
            if (kind[y][x] && (!kind[y][x - 1] || !kind[y][x + 1] || !kind[y - 1][x] || !kind[y + 1][x])) kind[y][x] = 2;
    return true;
}
static void MapWindow(void) { // the part around look_x, look_y
    for (int y = 0; y < MH; y++)
        for (int x = 0; x < MW; x++) {
            int kx = x + look_x - MW / 2, ky = y + look_y - MH / 2;
            u8 k = kx >= 0 && ky >= 0 && kx < MW * near && ky < MH * near ? kind[ky][kx] : 0;
            u16 c = Back(MX - 4 + x, MY - 4 + y);
            map[y][x] = !k ? c : k == 2 ? RGB(150, 190, 255) : Mix(c, CURSOR, 1, 1);
        }
}

static void Restore(int x, int y, int w, int h) { // map picture under the player's mark
    for (int j = MAX(y, 0); j < MIN(y + h, MH); j++)
        for (int i = MAX(x, 0); i < MIN(x + w, MW); i++) px[MY + j][MX + i] = map[j][i];
    Touched(MX + MAX(x, 0), MY + MAX(y, 0), MX + MIN(x + w, MW), MY + MIN(y + h, MH));
}

// The port's maps of the sewers and the Chrysler Building, where there is one.
static bool room_view; // the player tapped the map to see the room instead
static bool AreaThere(void) {
    int w, h;
    uint32_t v;
    return Port_AreaMap(&w, &h, &v) != NULL;
}
static void DrawArea(bool fresh) {
    static uint32_t drawn;
    int w, h, size = 2 * near;
    uint32_t version;
    const uint8_t *p = Port_AreaMap(&w, &h, &version);
    if (!panned) { look_x = w * near; look_y = h * near; }
    look_x = CLAMP(look_x, 0, w * size);
    look_y = CLAMP(look_y, 0, h * size);
    if (!fresh && !map_moved && version == drawn) return;
    drawn = version;
    map_moved = false;
    Inside(4, 4, MX, MY, MW, MH);
    int ox = MX + MW / 2 - look_x, oy = MY + MH / 2 - look_y;
    for (int y = 1; y < h - 1; y++)
        for (int x = 1; x < w - 1; x++) {
            const uint8_t *c = p + (y * w + x) * 4;
            if (c[0] == 0x14 && c[1] == 0x1c && c[2] == 0x26) continue;
            int x0 = MAX(ox + x * size, MX), y0 = MAX(oy + y * size, MY), x1 = MIN(ox + (x + 1) * size, MX + MW), y1 = MIN(oy + (y + 1) * size, MY + MH);
            if (x0 < x1 && y0 < y1) Fill(x0, y0, x1 - x0, y1 - y0, RGB(c[0], c[1], c[2]));
        }
}

static void DrawMap(bool fresh) {
    int turn = CameraTurn();
    // Rooms reuse the same record, so its contents are what tells them apart.
    int check = g_CollisionDb ? g_CollisionDb->triangleCount * 31 + (int)g_CollisionDb->triangles.word +
                                    (int)g_CollisionDb->vertices.word * 7 : 0;
    static bool have;
    static int built, shown_x, shown_y;
    if (map_db != g_CollisionDb || check != map_check || turn != map_turn || near != built) {
        if (check != map_check || turn != map_turn) panned = false;
        map_db = g_CollisionDb;
        map_check = check;
        map_turn = turn;
        built = near;
        have = BuildMap();
        fresh = true;
    }
    int x = 0, y = 0, ax = g_PlayerEntity->pos_x >> 16, az = g_PlayerEntity->pos_z >> 16;
    if (have) ToMap(ax, az, &x, &y);
    if (abs(ax - pan_from_x) + abs(az - pan_from_z) > 200) panned = false;
    if (!panned) { // all of it, or the part around Aya
        look_x = CLAMP(x, MW / 2, MW * near - MW / 2);
        look_y = CLAMP(y, MH / 2, MH * near - MH / 2);
    }
    look_x = CLAMP(look_x, 0, MW * near);
    look_y = CLAMP(look_y, 0, MH * near);
    map_moved = false;
    if (fresh || look_x != shown_x || look_y != shown_y) {
        shown_x = look_x;
        shown_y = look_y;
        MapWindow();
        Restore(0, 0, MW, MH);
        if (!have) TextMid(MX, MW, MY + MH / 2 - 4, 1, DIM, "No map here");
        dot_x = -1;
    }
    if (!have) return;
    x += MW / 2 - look_x;
    y += MH / 2 - look_y;
    if (panned) { if (x < 3 || y < 3 || x > MW - 4 || y > MH - 4) x = y = -1; } // out of the window
    else x = CLAMP(x, 3, MW - 4), y = CLAMP(y, 3, MH - 4);
    if (x == dot_x && y == dot_y) return;
    if (dot_x >= 0) Restore(dot_x - 3, dot_y - 3, 7, 7);
    if (x >= 0) {
        Fill(MX + x - 3, MY + y - 3, 7, 7, BG);
        Fill(MX + x - 2, MY + y - 2, 5, 5, AMBER);
    }
    dot_x = x;
    dot_y = y;
}

// ------------------------------------------------------------ gauges, in the game's own colours
typedef struct { u8 r0, g0, b0, r1, g1, b1; } Shades;
static const Shades hp_shades = {0, 0x82, 0x36, 0x4A, 0xFF, 0x3B}, pe_shades = {0xFF, 0x3D, 0x81, 0x83, 0x13, 1},
                    at_shades = {0, 0x46, 0x82, 0x9F, 0xFF, 0xF9};
static int Ratio(int v, int max, int w) { return max > 0 ? CLAMP((int)((s64)v * w / max), 0, w) : 0; }
static void Gauge(int x, int y, int w, int h, int full, const Shades *c) {
    for (int i = 0; i < w; i++) {
        u16 p = i >= full ? RGB(0x1D, 0x2A, 0x2A)
                          : RGB(c->r0 + (c->r1 - c->r0) * i / w, c->g0 + (c->g1 - c->g0) * i / w, c->b0 + (c->b1 - c->b0) * i / w);
        for (int j = 0; j < h; j++) px[y + j][x + i] = j == 0 || j == h - 1 || i == 0 || i == w - 1 ? BG : p;
    }
    Touched(x, y, x + w, y + h);
}

static bool area; // which of the two maps is drawn
static void DrawField(bool fresh) {
    static int hp = -1, level;
    if (fresh) {
        Fill(0, 0, W, H, BG);
        Window(4, 4, 216, 232, false);
        bool there = AreaThere();
        Text(12, 9, 1, INK, there ? room_view ? "Room, tap: area" : "Area, tap: room" : "Room map");
        Window(224, 4, 92, 62, false);
        hp = -1;
    }
    if (area) DrawArea(fresh);
    else DrawMap(fresh);
    if (hp != g_AyaSaveState.current_hp * 1000 + g_AyaSaveState.max_hp || level != g_AyaSaveState.level) {
        char s[24];
        hp = g_AyaSaveState.current_hp * 1000 + g_AyaSaveState.max_hp;
        level = g_AyaSaveState.level;
        Inside(224, 4, 228, 8, 84, 54);
        snprintf(s, sizeof s, "Level %d", level + 1);
        Text(232, 11, 1, INK, s);
        snprintf(s, sizeof s, "HP %d/%d", g_AyaSaveState.current_hp, g_AyaSaveState.max_hp);
        Text(232, 28, 1, g_AyaSaveState.current_hp * 4 <= g_AyaSaveState.max_hp ? AMBER : INK, s);
        Gauge(232, 46, 76, 9, Ratio(g_AyaSaveState.current_hp, g_AyaSaveState.max_hp, 76), &hp_shades);
    }
}

static void DrawFight(bool fresh) {
    static int old[3];
    const Combatant *a = g_ActiveActor;
    if (fresh) {
        Fill(0, 0, W, H, BG);
        Window(4, 4, 312, 82, false);
        Text(14, 13, 1, INK, "HP");
        Text(14, 38, 1, INK, "PE");
        Text(14, 63, 1, INK, "AT");
        old[0] = old[1] = old[2] = -1;
    }
    if (!a) return;
    int now[3] = {a->curHP * 1000 + a->maxHP, Ratio(a->currentPe, a->maxPe, 262), Ratio(a->atb, 0x2328, 262)};
    if (now[0] != old[0]) {
        char s[24];
        snprintf(s, sizeof s, "%d/%d", a->curHP, a->maxHP);
        Gauge(44, 12, 192, 15, Ratio(a->curHP, a->maxHP, 192), &hp_shades);
        Inside(4, 4, 240, 10, 72, 18);
        Text(244, 13, 1, a->curHP * 4 <= a->maxHP ? AMBER : INK, s);
    }
    if (now[1] != old[1]) Gauge(44, 37, 262, 15, now[1], &pe_shades);
    if (now[2] != old[2]) Gauge(44, 62, 262, 15, now[2], &at_shades);
    memcpy(old, now, sizeof old);
}

static void DrawOptions(bool fresh) {
    static char old[9][44];
    char now[9][44];
    if (fresh) {
        Fill(0, 0, W, H, BG);
        Window(4, 48, 312, 148, false);
        char version[40];
        int pieces, pages;
        Gpu3ds_HdStats(&pieces, &pages);
        if (pieces) snprintf(version, sizeof version, "HD: %d, %s", pages, strstr(PORT_NAME, "test")); // how many textures were replaced
        else snprintf(version, sizeof version, "%s", strstr(PORT_NAME, "test"));
        Text(308 - TextWidth(1, version), 55, 1, DIM, version);
        memset(old, 0, sizeof old);
    }
    memset(now, 0, sizeof now);
    Port_InfoLines(now, 9);
    if (sure) snprintf(now[8], 44, "Unsaved progress will be lost.");
    for (int i = 0; i < 9; i++)
        if (memcmp(old[i], now[i], 44)) {
            Inside(4, 48, 8, 54 + i * 15, i ? 304 : 200, 14);
            const char *s = now[i];
            while (*s == ' ') s++;
            Text(12, 55 + i * 15, 1, i == 8 && sure ? AMBER : INK, s);
        }
    memcpy(old, now, sizeof old);
}

static void DrawExtras(bool fresh) {
    if (!fresh) return;
    Fill(0, 0, W, H, BG);
    Window(4, 200, 216, 36, false);
    Text(12, 205, 1, DIM, "Tap to change. With all off,");
    Text(12, 219, 1, DIM, "it is the original game.");
}

#define TURN_W 154 // of the two pads: turn on the left, move on the right
static void DrawCamera(bool fresh) {
    static int zoom;
    int now = (int)(Port_CameraZoom() * 10 + 0.5f);
    if (fresh) {
        Fill(0, 0, W, H, BG);
        Window(4, 4, TURN_W, 121, false);
        TextMid(4, TURN_W, 44, 1, INK, "Slide here to turn");
        TextMid(4, TURN_W, 62, 1, DIM, "Circle Pad");
        Window(162, 4, TURN_W, 121, false);
        TextMid(162, TURN_W, 44, 1, INK, "Slide here to move");
        TextMid(162, TURN_W, 62, 1, DIM, "C-Stick or D-Pad");
        Window(4, 206, 312, 30, false);
        TextMid(4, 312, 215, 1, DIM, "The painted room itself cannot turn.");
        zoom = -1;
    }
    if (now != zoom) {
        char t[16];
        zoom = now;
        snprintf(t, sizeof t, "%d.%dx", now / 10, now % 10);
        Inside(162, 4, 170, 100, 138, 16);
        TextMid(162, TURN_W, 102, 1, now > 10 ? AMBER : DIM, t);
    }
}

static void OpenSaves(void) {
    Button *b = save_buttons;
    bool playing = Port_GameLoaded();
    for (int i = 0; i < SLOTS; i++) {
        slot_used[i] = Port_SlotInfo(i, slot_text[i]);
        short y = (short)(4 + i * 39);
        if (playing) *b++ = (Button){188, y, 62, 37, A_SAVE, (u32)i, "Save", 0};
        if (slot_used[i]) *b++ = (Button){254, y, 62, 37, A_LOAD, (u32)i, "Load", 0};
    }
    *b++ = (Button){224, 200, 92, 36, A_SAVES, 0, "Close", "B"};
    *b = (Button){0};
    saves = true;
}
static void DrawSaves(bool fresh) {
    if (!fresh) return;
    Fill(0, 0, W, H, BG);
    for (int i = 0; i < SLOTS; i++) {
        Window(4, 4 + i * 39, 180, 37, false);
        Text(12, 9 + i * 39, 1, INK, slot_text[i][0]);
        Text(12, 23 + i * 39, 1, DIM, slot_text[i][1]);
    }
    Window(4, 200, 216, 36, false);
    Text(12, 205, 1, DIM, "Loading restarts the room.");
    Text(12, 219, 1, DIM, "Fights are not kept.");
}

// A line at the foot of the screen for a few seconds.
static char message[120];
static unsigned message_until;
void Port_TouchMessage(const char *text) {
    snprintf(message, sizeof message, "%s", text);
    message_until = 0;
}

// It has a window of its own, over nothing that can be tapped.
static void DrawMessage(void) {
    static const struct { short x, w, foot; } room[] = {[S_FIELD] = {4, 216, 236}, [S_FIGHT] = {4, 312, 86}, [S_MENU] = {0, 320, 240}, [S_OPTIONS] = {4, 312, 196},
                                                        [S_EXTRAS] = {4, 216, 236}, [S_SAVES] = {4, 216, 236}, [S_CAMERA] = {4, 312, 236}};
    if (!message_until) message_until = frame + 300;
    int x = room[screen].x, w = room[screen].w, foot = room[screen].foot, cut[5] = {0}, n = 1;
    char line[120];
    for (int i = 1, space = 0; message[i - 1] && n < 4; i++) { // broken at the last space that fits
        snprintf(line, sizeof line, "%.*s", i - cut[n - 1], message + cut[n - 1]);
        if (TextWidth(1, line) > w - 16 && space > cut[n - 1]) cut[n++] = space;
        if (message[i] == ' ') space = i + 1;
        cut[n] = i;
    }
    int h = n * 14 + 14;
    if (h < 30) h = 30;
    if (screen == S_MENU) h = n * 14 + 4;
    static int tall, tall_screen;
    if (screen == tall_screen && h < tall) { tall = 0; screen = S_NONE; return; } // clears what the last one covered
    tall = h;
    tall_screen = screen;
    Window(x, foot - h, w, h, false);
    for (int i = 0; i < n; i++) {
        snprintf(line, sizeof line, "%.*s", cut[i + 1] - cut[i], message + cut[i]);
        TextMid(x, w, foot - h + (h - n * 14) / 2 + 1 + i * 14, 1, AMBER, line);
    }
    if ((int)(frame - message_until) >= 0) { *message = 0; tall = 0; screen = S_NONE; } // draws everything again
}

// ------------------------------------------------------------ once per screen refresh
static u32 pad_now;
static unsigned pad_until;

static void Press(const Button *b, int x, int y);
u32 Port_TouchPad(void) { return pad_now; }
// The B button: closes what "Close" would close.
bool Port_TouchPanel(void) { return saves || options; }
void Port_TouchClose(void) {
    if (saves) saves = false;
    else if (extras) { extras = false; Port_ExtrasSave(); }
    else options = false;
}

static void Press(const Button *b, int x, int y) {
    bool ask = b->action == A_TITLE || b->action == A_QUIT || (b->action == A_SAVE && slot_used[b->pad]) || (b->action == A_LOAD && Port_GameLoaded());
    if (ask && b != sure) {
        sure = b;
        sure_until = frame + 300; // five seconds
        return;
    }
    sure = NULL;
    switch (b->action) {
    case A_PAD: pad_now = b->pad; pad_until = frame + 6; break; // long enough for a slow picture rate
    case A_SHARP: if (!Gpu3ds_GetEyes()) Port_SetOptions(!Gpu3ds_GetWide(), Gpu3ds_GetSmooth()); break;
    case A_SMOOTH: Port_SetOptions(Gpu3ds_GetWide(), !Gpu3ds_GetSmooth()); break;
    case A_OPTIONS: options = !options; extras = false; break;
    case A_EXTRAS: extras = !extras; if (!extras) Port_ExtrasSave(); break;
    case A_EXTRA: Port_ExtraStep((int)b->pad); break;
    case A_SAVES: if (saves) saves = false; else OpenSaves(); break;
    case A_SAVE: saves = false; Port_QuickSave((int)b->pad); break;
    case A_LOAD: saves = false; Port_QuickLoad((int)b->pad); break;
    case A_QUIT: Port_Quit(); break;
    case A_TITLE: options = false; pad_now = b->pad; pad_until = frame + 10; Port_Log("Title screen button"); break;
    case A_NEARER: case A_FARTHER: {
        int old = near;
        near = CLAMP(near + (b->action == A_NEARER ? 1 : -1), 1, NEAREST);
        look_x = look_x * near / old; // the middle stays where it is
        look_y = look_y * near / old;
        if (near == 1) panned = false;
        map_moved = true;
        break;
    }
    case A_CAMERA: if (Port_CameraBusy()) Port_CameraClose(); else Port_CameraOpen(); break;
    case A_CAM_NEXT: Port_CameraNext(); break;
    case A_CAM_RESET: Port_CameraReset(); break;
    case A_CAM_STEP: Port_CameraStep(); break;
    case A_CAM_TEXT: Port_CameraText(); break;
    case A_CAM_PICTURE: Port_CameraPicture(); break;
    case A_BACK: Mouse_TestEvent(x, y, MOUSE_RIGHT); break;
    case A_WHEEL_UP: Mouse_TestEvent(x, y, MOUSE_WHEEL_UP); break;
    case A_WHEEL_DOWN: Mouse_TestEvent(x, y, MOUSE_WHEEL_DOWN); break;
    }
}

#ifdef TOUCH_TEST
void (*test_tick)(void); // once a refresh
int test_touch, test_x, test_y; // 1: down, -1: up, 0: the real one
const u16 *TestPanel(void) { return &px[0][0]; }
#endif
void Port_TouchFrame(bool down, int x, int y) {
    static bool was;
    static int lx, ly;
    static const Button *drawn_held;
    static int drag, drag_x, drag_y; // 1: the map, 2: turning, 3: moving
    static bool dragged;
    frame++;
#ifdef TOUCH_TEST
    if (test_tick) test_tick();
    if (test_touch) { down = test_touch > 0; x = test_x; y = test_y; }
#endif
    int next = PickScreen();
    bool fresh = next != screen, themed = false;
    if ((!have_tile || !have_font) && next != S_MENU && frame % 32 == 0) {
        // Before the game's own pictures are in video memory, a movie may be in their place. The letters can be told
        // from that, the tile cannot: so it is only taken while the letters are there.
        static u16 good[FONT_ROWS][256];
        memcpy(good, letters, sizeof good);
        bool there = LoadFont();
        if (!there) memcpy(letters, good, sizeof good);
        themed = there && ((!have_tile && (have_tile = LoadTile())) | (!have_font && (have_font = true)));
        if (themed) Port_Log("touch screen: window tile %d, font %d", have_tile, have_font);
    }
    u32 c0 = g_DrawBlendColorPair[0] & 0xFFFFFF, c1 = g_DrawBlendColorPair[1] & 0xFFFFFF;
    if (c0 && (c0 != frame_colour[0] || c1 != frame_colour[1])) { // the player changed Window Color
        frame_colour[0] = c0;
        frame_colour[1] = c1;
        themed = true;
    }
    if (themed && !fresh) fresh = true;
    if (themed) map_check = ~map_check;
    if (next != screen) {
        screen = next;
        held = NULL;
        if ((int)(frame - pad_until) >= 0) pad_now = 0;
        sure = NULL;
        Gpu3ds_MirrorBottom(screen == S_MENU);
    }
    const Button *hit = NULL;
    for (const Button *b = Buttons(); down && b->w; b++)
        if (x >= b->x && x < b->x + b->w && y >= b->y && y < b->y + b->h) hit = b;
    if (down && !was) {
        if (hit) drag = 0;
        else if (screen == S_FIELD && x < 220) drag = 1;
        else if (screen == S_CAMERA && y < 125) drag = x < 160 ? 2 : 3;
        else drag = 0;
        drag_x = x; drag_y = y;
        dragged = false;
        if (hit) Press(held = hit, x, y);
        else if (screen == S_MENU && y < 224) Mouse_TestEvent(x, y, MOUSE_LEFT);
    } else if (down && screen == S_MENU && !held && y < 224 && (x != lx || y != ly)) {
        Mouse_TestEvent(x, y, MOUSE_MOVE);
    }
    if (down && was && drag && (dragged || abs(x - drag_x) > 3 || abs(y - drag_y) > 3)) {
        int right = x - drag_x, below = y - drag_y;
        dragged = true;
        drag_x = x; drag_y = y;
        if (right || below) {
            if (drag == 1 && screen == S_FIELD) PanMap(right, below);
            else if (drag == 2) Port_CameraTurn(right * -0.8f, below * 0.6f);
            else if (drag == 3) Port_CameraMove(-right, -below); // the picture goes with the finger
        }
    }
    if (!down && was && drag == 1 && !dragged && screen == S_FIELD) { // a tap: back to Aya, or the other map
        if (panned) panned = false, map_moved = true;
        else if (AreaThere()) room_view = !room_view;
    }
    if (down && held && screen == S_CAMERA) {
        if (held->action == A_CAM_IN) Port_CameraZoomBy(1.02f);
        if (held->action == A_CAM_OUT) Port_CameraZoomBy(1 / 1.02f);
    }
    if (!down) held = NULL, drag = 0;
    if (pad_now && !(held && held->action == A_PAD) && (int)(frame - pad_until) >= 0) pad_now = 0;
    was = down;
    lx = x;
    ly = y;

    static const Button *drawn_set;
    if (Buttons() != drawn_set) { drawn_set = Buttons(); fresh = true; }
    static bool there;
    if (AreaThere() != there || area != (AreaThere() && !room_view)) {
        there = AreaThere();
        area = there && !room_view;
        panned = false;
        fresh = true;
    }
    if (screen == S_FIELD) DrawField(fresh);
    else if (screen == S_FIGHT) DrawFight(fresh);
    else if (screen == S_OPTIONS) DrawOptions(fresh);
    else if (screen == S_EXTRAS) DrawExtras(fresh);
    else if (screen == S_SAVES) DrawSaves(fresh);
    else if (screen == S_CAMERA) DrawCamera(fresh);
    else if (fresh) Fill(0, 0, W, H, BG);
    if (sure && (int)(frame - sure_until) >= 0) sure = NULL;
    static const Button *drawn_sure;
    static bool drawn_hidden;
    if (drawn_hidden != Port_CameraTextHidden()) {
        drawn_hidden = !drawn_hidden;
        for (const Button *b = camera_buttons; screen == S_CAMERA && b->w; b++) if (b->action == A_CAM_TEXT) DrawButton(b);
    }
    if (fresh || held != drawn_held || sure != drawn_sure)
        for (const Button *b = Buttons(); b->w; b++)
            if (fresh || b == held || b == drawn_held || b == sure || b == drawn_sure) DrawButton(b);
    // One switch can change another, so all of them are drawn again after a tap.
    if (screen == S_EXTRAS && held != drawn_held && !fresh)
        for (const Button *b = Buttons(); b->w; b++) if (b->action == A_EXTRA) DrawButton(b);
    drawn_sure = sure;
    drawn_held = held;
    if (*message) DrawMessage();
    if (dx1 > dx0) Gpu3ds_Panel(&px[0][0], dx0, dy0, dx1, dy1);
    dx0 = W; dy0 = H; dx1 = dy1 = 0;
}
