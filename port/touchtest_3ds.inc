#include "pe_hooks.h"
#include <unistd.h>
// Made-up room, fight and menu, to try the touch screen without game data.
#include "pe1/collision_database.h"
#include "pe1/field_actor.h"
#include "pe1/battle.h"
#include "pe1/menu_widget.h"
#include "pe1/player_entity.h"
#include "pe1/render_matrix_slot.h"
#include "pe1/entity_allocation.h"
#include "pe1/mouse_input.h"
#include "pe1/pad_state.h"

#include "pe1/text_render.h"
#include <psyz/gpu.h>
#include "pe1/render_packets.h"
#include "pe1/render_buffers.h"
#include "pe1/draw_buffers.h"
#include "pe1/text_render.h"
#define PLACE(x, y) ((u32)(x) | (u32)(y) << 16)
static void Steps(int n, const char *name) {
    Port_Log("scene %s", name);
    u32 seen = 0;
    int ox = -9, oy = -9;
    for (int i = 0; i < n; i++) {
        static u32 colour;
        RECT r = {0, 0, 320, 224};
        ClearImage(&r, 30, 50, 90);
        MenuWidgetNode *m = g_MenuWidgetCurrentNode;
        if (m && m->mode == 2) {
            int x, y;
            MenuWidget_ScreenPosition(m, &x, &y);
            for (int c = 0; c < m->x_limit * m->visible_rows; c++) {
                int cx = c % m->x_limit, cy = c / m->x_limit;
                RECT q = {x + cx * m->draw_state + 1, y + cy * m->disabled + 1, m->draw_state - 2, m->disabled - 2};
                int on = cx == m->cursor_x && cy == m->cursor_y;
                ClearImage(&q, on ? 250 : 90, on ? 200 : 90, on ? 40 : 110);
            }
            if (m->cursor_x != ox || m->cursor_y != oy) Port_Log("menu cursor %d,%d", ox = m->cursor_x, oy = m->cursor_y);
        }
        if (m) { // letters as the game draws them: textured sprites
            static struct { RenderNativeTag tag; u32 w[4]; } letter[40];
            static RenderNativeTag first[2];
            static DRAWENV env;
            static const char words[] = "File loaded  Unused File 00:10:42";
            int x = 60, n = 0;
            SetDefDrawEnv(&env, 0, 0, 320, 224);
            env.tpage = 5;
            env.isbg = 0;
            ClearOTagR(first, 2);
            for (int k = 0; words[k]; k++) {
                PeTextLetter l;
                PeText_ResolveLetter(PE_TEXT_MENU, (u8)words[k], 1, &l);
                if (words[k] != ' ') {
                    u32 w[4] = {0x64808080, PLACE(x + l.x, 190), l.u | l.v << 8 | (u32)(34 << 6 | 448 >> 4) << 16, PLACE(l.w, 12)};
                    memcpy(letter[n].w, w, sizeof w);
                    letter[n].tag.length = 4;
                    letter[n].tag.address = first[1].address;
                    first[1].address = (uintptr_t)&letter[n++];
                }
                x += l.advance;
            }
            DrawOTagEnv(&first[1], &env);
        }
        DrawSync(0);
        VSync(2);
        Field_HandleStateTransition();
        if (g_SceneDispatchCur) { PE_HOOK(PE_HOOK_FRAME, NULL); PE_HOOK(PE_HOOK_FRAME_DRAWN, NULL); }
        if (g_FieldPadPressed) Port_Log("game buttons pressed %08x", (unsigned)g_FieldPadPressed);
        g_PlayerEntity->pos_x += 0x60000;
    }
}

// Stands in for what the discs put in video memory: a 12x12 font and a window tile.
#include "pe1/resident_tables.h"
#include "pe1/text_render.h"
void Draw_BlendColor(int);
static void MadeUpArt(void) {
    static u16 page[48 * 64], art[32 * 8], clut[16];
    const unsigned char *font = Port_Font();
    g_ResidentDataPack.directory.glyphMetrics = 0x100;
    for (int c = 33; c < 127; c++) {
        int code = PeText_GameCode(c);
        if (code < 0) continue;
        int left = 7, right = 0;
        for (int y = 0; y < 8; y++)
            for (int x = 0; x < 8; x++)
                if (font[c * 8 + y] & 0x80 >> x) {
                    int px = code % 21 * 12 + 2 + x, py = code / 21 * 12 + 2 + y;
                    page[py * 64 + px / 4] |= 1 << (px & 3) * 4;
                    if (x < left) left = x;
                    if (x > right) right = x;
                }
        g_ResidentDataPack.bytes[0x100 + code] = (u8)((right - left + 1) << 4 | (left + 2));
    }
    g_ResidentDataPack.bytes[0x100 + 15] = 0x40; // space
    clut[1] = 0x7BDE;
    RECT r = {320, 0, 64, 48}, r2 = {448, 34, 16, 1}, r3 = {448, 0, 8, 32}, r4 = {448, 228, 16, 1};
    LoadImage(&r, (u_long *)page);
    LoadImage(&r2, (u_long *)clut);
    for (int y = 0; y < 32; y++)
        for (int x = 0; x < 32; x++) art[y * 8 + x / 4] |= (1 + ((x * 5 ^ y * 3) >> 3 & 3)) << (x & 3) * 4;
    for (int i = 0; i < 16; i++) clut[i] = (u16)((3 + i) | (3 + i) << 5 | (5 + i) << 10);
    LoadImage(&r3, (u_long *)art);
    LoadImage(&r4, (u_long *)clut);
    DrawSync(0);
}

// A shape crossing the screen, drawn in the order of the game's own loop.
#include <psyz/gpu.h>
#include "pe1/render_packets.h"
#include "pe1/render_buffers.h"
#include "pe1/draw_buffers.h"
static void Moving(int n) {
    static DRAWENV draw[2];
    static DISPENV disp[2];
    static RenderNativeTag ot[2][4];
    static struct { RenderNativeTag tag; u32 w[8]; } shape[2];
    static struct { RenderNativeTag tag; u32 w[3]; } still[2];
    int s = 0;
    for (int i = 0; i < 2; i++) {
        SetDefDrawEnv(&draw[i], 0, i * 224, 320, 224);
        SetDefDispEnv(&disp[i], 0, (1 - i) * 224, 320, 224);
        disp[i].screen.y = 8;
        disp[i].screen.h = 224;
        draw[i].isbg = 1;
        draw[i].r0 = 20; draw[i].g0 = 30; draw[i].b0 = 40;
    }
    Psyz_GpuClearInterpolationPackets();
    Psyz_GpuRegisterInterpolationPair(shape[0].w, shape[1].w);
    for (int f = 0; f < n; f++) {
        Port_FrameStart();
        static u32 made_up[4096];
        for (int i = 0; i < 400000; i++) made_up[i & 4095] += i; // stands in for the game's own work
        ClearOTagR(ot[s], 4);
        int x = f * 5 % 260;
        u32 w[8] = {0x38503CFF, PLACE(x, 60), 0x78C85A, PLACE(x + 60, 70), 0xFA5A3C, PLACE(x, 120), 0x5AF0FA, PLACE(x + 60, 130)};
        memcpy(shape[s].w, w, sizeof w);
        u32 t[3] = {0x60C8C8C8, PLACE(0, 214), PLACE(320, 10)};
        memcpy(still[s].w, t, sizeof t);
        shape[s].tag.length = 8;
        still[s].tag.length = 3;
        shape[s].tag.address = ot[s][1].address;
        still[s].tag.address = (uintptr_t)&shape[s];
        ot[s][1].address = (uintptr_t)&still[s];
        Psyz_GpuPrepareInterpolatedPresent(-1);
        DrawSync(0);
        Psyz_GpuPrepareInterpolatedPresent(draw[1 - s].clip.y);
        VSync(2);
        PutDispEnv(&disp[s]);
        Psyz_GpuBeginInterpolationFrame();
        Psyz_GpuSetInterpolationCamera(0, 0);
        DrawOTagEnv(&ot[s][3], &draw[s]);
        s ^= 1;
    }
    for (int i = 0; i < 9; i++) {
        char lines[9][44];
        Port_InfoLines(lines, 9);
        Port_Log("info %s", lines[i]);
    }
}

// The way from the title screen (24-bit pictures) to its load screen.
void Gpu3ds_Poison(void);
void Draw_SetPresentEnabled(int);
void Draw_InitBuffers(void);
void Draw_SelectBuffer(void);
void Draw_PresentFrame(int);
void Draw_SetPresentImage(void *);
static void LoadScreen(void) {
    static u16 picture[320 * 240], strip[480 * 240];
    static struct { _Alignas(16) u8 packets[0x4000]; RenderNativeTag ordering[4096]; } store[2];
    for (int i = 0; i < 320 * 240; i++) picture[i] = (u16)(5 + i % 320 / 32 | (4 + i / 320 / 20) << 5 | 6 << 10);
    for (int i = 0; i < 480 * 240; i++) strip[i] = 0x4040;
    g_RenderFrontBufferBase[0] = store[0].packets;
    g_RenderBackBufferBase[0] = store[1].packets;
    g_OtBufferTable[0] = (void *)store[0].ordering;
    g_RenderOtBufferBaseAlt[0] = (void *)store[1].ordering;
    DISPENV title;
    SetDefDispEnv(&title, 0, 0, 320, 240);
    title.isrgb24 = 1;
    Gpu3ds_Poison();
    RECT all = {0, 0, 480, 480}, one = {0, 0, 480, 240};
    ClearImage(&all, 0, 0, 0);
    PutDispEnv(&title);
    for (int i = 0; i < 60; i++) { LoadImage(&one, (u_long *)strip); DrawSync(0); VSync(2); }
    SetDispMask(0);
    all.w = 320;
    ClearImage(&all, 0, 0, 0);
    DrawSync(0);
    VSync(0);
    Draw_SetPresentEnabled(1);
    Draw_InitBuffers();
    Draw_SelectBuffer();
    Draw_PresentFrame(2);
    Draw_SetPresentImage(picture);
    SetDispMask(1);
    Port_Log("scene load screen");
    for (int i = 0; i < 150; i++) {
        extern unsigned char *g_DrawPacketCursor;
        extern unsigned int *g_DrawOrderingTableEntry;
        Draw_SelectBuffer();
        struct { RenderNativeTag tag; u32 w[3]; } *t = (void *)g_DrawPacketCursor;
        u32 w[3] = {0x60F0F0F0, PLACE(40, 60), PLACE(60, 20)};
        memcpy(t->w, w, sizeof w);
        t->tag.length = 3;
        RenderNativeTag *ot = (RenderNativeTag *)g_DrawOrderingTableEntry;
        t->tag.address = ot->address;
        ot->address = (uintptr_t)t;
        extern int g_DrawPresentEnabled; extern void *g_DrawPresentImage;
        Draw_PresentFrame(1);
    }
    u16 got[2];
    Gpu3ds_Read(10, 100, 1, 1, &got[0]);
    Gpu3ds_Read(10, 324, 1, 1, &got[1]);
    Port_Log("load screen: %s (%04x %04x)", got[0] == picture[89 * 320 + 10] && got[1] == got[0] ? "ok" : "WRONG", got[0], got[1]);
    Draw_SetPresentImage(0);
    Draw_SetPresentEnabled(0);
}

// "stuck-test.txt" checks the freeze report with a loop that never ends.
__attribute__((noinline)) static int NeverEnds(volatile int *x) { while (*x) ; return *x + 1; }
__attribute__((noinline)) static int CallsNeverEnds(int a) { volatile int x = a; return NeverEnds(&x) + a; }

// The extras: every switch, and a save that is written, forgotten and read back.
#include "pe_hooks.h"
#include "pe1/inventory_state.h"
#include "pe1/inventory_slots.h"
#include "pe1/inventory.h"
static int bad;
static void Check(const char *what, int ok) { Port_Log("extras test: %-34s %s", what, ok ? "ok" : "FAILED"); bad += !ok; }
static void PressSwitch(const char *name, int times) {
    for (int i = 0; i < Port_ExtraCount(); i++)
        if (!strcmp(Port_ExtraName(i), name)) while (times--) Port_ExtraStep(i);
}
static int Hold(int id) { int item = id, n = -1, *arg[2] = {&item, &n}; return PE_HOOK(PE_HOOK_ITEM_COUNT, arg) ? n : -1; }
static void Frames(int n) { while (n--) { PE_HOOK(PE_HOOK_FRAME, NULL); PE_HOOK(PE_HOOK_FRAME_DRAWN, NULL); } }

static int SaveAs(const char *path, u8 *block) {
    char temp[200];
    snprintf(temp, sizeof temp, "%s.tmp", path);
    if (pe_mod_save_path(path) < 0) return 0;
    memset(block, 0, 0x2000);
    if (PE_HOOK(PE_HOOK_SAVE_WRITE, block) < 0) return 0;
    FILE *f = fopen(temp, "wb");
    if (!f) return 0;
    fwrite(block, 1, 0x2000, f);
    fclose(f);
    if (!pe_mod_save_publish(temp, path)) return 0;
    pe_mod_save_committed(path);
    return 1;
}
static int LoadFrom(const char *path, u8 *block) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    int n = fread(block, 1, 0x2000, f);
    fclose(f);
    if (n != 0x2000 || pe_mod_load_admit(path, block) < 0) return 0;
    PE_HOOK(PE_HOOK_SAVE_READ, block);
    return 1;
}
static void ExtrasTest(void) {
    static u8 block[0x2000];
    const char *a = "sdmc:/parasite-eve/memory-cards/bu00/BASLUS-00662TESTA", *b = "sdmc:/parasite-eve/memory-cards/bu00/BASLUS-00662TESTB";
    bool on, any = false;
    mkdir("sdmc:/parasite-eve/memory-cards/bu00", 0777);
    for (int i = 0; i < Port_ExtraCount(); i++) { Port_ExtraValue(i, &on); any |= on; }
    Check("all off at first", !any);
    for (int i = 0; i < Port_ExtraCount(); i++) {
        char line[200];
        int n = 0;
        for (int k = 0; k < 6; k++) { n += snprintf(line + n, sizeof line - n, " %s,", Port_ExtraValue(i, &on)); Port_ExtraStep(i); }
        Port_Log("extras test: %s:%s", Port_ExtraName(i), line);
        for (int k = 0; k < 8; k++) { Port_ExtraValue(i, &on); if (on) Port_ExtraStep(i); }
    }
    PressSwitch("Skip talking", 3); // speeding up scenes had switched it on
    for (int i = any = 0; i < Port_ExtraCount(); i++) { Port_ExtraValue(i, &on); any |= on; }
    Check("all off again", !any);

    // Item 5 is made up as a medicine.
    g_ResidentDataPack.directory.itemBaseData = 0x1000;
    g_ResidentDataPack.directory.statGrowth = 0x1000 + 0x100 * sizeof(ItemDataRecord);
    for (int i = 0; i < 0x100; i++) ((ItemDataRecord *)&g_ResidentDataPack.bytes[0x1000])[i].kind = i == 4 ? 12 : 1;
    g_AyaSaveState.inventory_slot_count = 20;
    g_InvItemPtr = g_AyaInventoryItems;
    g_InvSlotLimit = 20;
    memset(g_AyaInventoryItems, 0, 40);
    g_AyaInventoryItems[0] = 5;
    s32 id = 5;
    PE_HOOK(PE_HOOK_NEW_GAME, (&(PeHookNewGame){0}));
    Check("off: medicine takes a slot", !PE_HOOK(PE_HOOK_ITEM_ADD, &id));
    PressSwitch("Stacks up to 99", 1);
    int joined = 0;
    for (int i = 0; i < 11; i++) joined += PE_HOOK(PE_HOOK_ITEM_ADD, &id) != 0;
    Port_Log("extras test: %d of 11 stacked, count %d", joined, Hold(5));
    Check("on: medicines stack", joined == 11 && Hold(5) == 12);
    Check("save with stacks", SaveAs(a, block));
    Check("save over the same file", SaveAs(a, block));
    for (int i = 0; i < 3; i++) PE_HOOK(PE_HOOK_ITEM_ADD, &id);
    Check("save again after a change", SaveAs(a, block) && Hold(5) == 15);
    PE_HOOK(PE_HOOK_NEW_GAME, (&(PeHookNewGame){0}));
    Check("a new game has no stacks", Hold(5) != 15);
    Check("save the new game elsewhere", SaveAs(b, block));
    Check("load the first save", LoadFrom(a, block));
    PE_HOOK(PE_HOOK_SCENE_START, NULL);
    Check("its stacks are back", Hold(5) == 15);

    // The sewers.
    g_SceneDispatchCur = g_SceneDispatchToken = 1 << 17 | 6 << 12 | 8 << 7;
    Frames(2);
    int w, h;
    uint32_t version;
    Check("no map while off", !Port_AreaMap(&w, &h, &version));
    PressSwitch("Sewer, Chrysler maps", 1);
    for (int col = 2; col < 9; col++) { g_ScriptVariableBank[55] = 2 + (col > 5); g_ScriptVariableBank[56] = col; Frames(1); }
    Check("sewer map while on", Port_AreaMap(&w, &h, &version) != NULL);
    Check("save with a map", SaveAs(a, block));
    PE_HOOK(PE_HOOK_NEW_GAME, (&(PeHookNewGame){0}));
    Check("load with a map", LoadFrom(a, block));
    Frames(1);
    PressSwitch("Stacks up to 99", 1);
    Frames(3);
    int copies = 0;
    for (int i = 0; i < 20; i++) copies += g_AyaInventoryItems[i] == 5;
    Port_Log("extras test: %d single medicines after switching off", copies);
    Check("off again: every copy is kept", copies == 15);

    // Saving anywhere, in slot 3.
    {
        char info[2][40];
        g_ResidentDataPack.directory.saveIcon = 0x4000;
        remove("sdmc:/parasite-eve/quicksave_2.pec");
        g_AyaSaveState.equipped_weapon_slot = g_AyaSaveState.equipped_armor_slot = -1;
        Check("slot 3 is empty", !Port_SlotInfo(2, info));
        g_SceneDispatchCur = g_SceneDispatchToken = 1 << 17 | 6 << 12 | 8 << 7;
        memset(g_AyaInventoryItems, 0, 40);
        g_AyaInventoryItems[0] = 5;
        PE_HOOK(PE_HOOK_NEW_GAME, (&(PeHookNewGame){0}));
        PressSwitch("Stacks up to 99", 1);
        for (int i = 0; i < 14; i++) PE_HOOK(PE_HOOK_ITEM_ADD, &id);
        Port_Log("extras test: before, game flags %08x %08x, list limit %d", (unsigned)g_GameStateFlags, (unsigned)g_GameStateFlagsWord, g_InvSlotLimit);
        Port_QuickSave(2);
        Frames(2);
        Check("slot 3 is saved", Port_SlotInfo(2, info));
        Port_Log("extras test: %s, %s", info[0], info[1]);
        int hp = g_AyaSaveState.current_hp;
        g_AyaSaveState.current_hp = 3;
        memset(g_AyaInventoryItems, 0, 40);
        g_GameState.flags &= ~0x800;
        Port_QuickLoad(2);
        Frames(2);
        Check("slot 3 is loaded", g_AyaSaveState.current_hp == hp && Hold(5) == 15);
        Port_Log("extras test: room %08x, flags %08x", (unsigned)g_SceneDispatchToken, (unsigned)g_GameState.flags);
        Port_Log("extras test: game flags %08x %08x, list limit %d", (unsigned)g_GameStateFlags, (unsigned)g_GameStateFlagsWord, g_InvSlotLimit);
        g_SceneDispatchToken = g_SceneDispatchCur;
        g_GameState.flags = 0;
        g_GameStateFlags &= ~0x2000u; // the game's next room does this
    }

    // Speed of scenes, and what the hooks cost.
    for (int s = 1; s <= 3; s++) {
        Port_SetSpeed(s);
        u64 t = Port_Us();
        int n = VSync(-1);
        for (int i = 0; i < 30; i++) { ClearImage(&(RECT){0, 0, 320, 224}, i, 0, 0); DrawSync(0); VSync(2); }
        Port_Log("extras test: speed %d: %d refreshes in %d ms", s, VSync(-1) - n, (int)((Port_Us() - t) / 1000));
    }
    Port_SetSpeed(1);
    PressSwitch("Always run", 1);
    u64 t = Port_Us();
    int factor = 0x10000;
    for (int i = 0; i < 1000; i++) { PE_HOOK(PE_HOOK_PLAYER_MOVE, (&(PeHookPlayerMove){.actor = (BattleEntity *)g_PlayerEntity, .factor = &factor, .running = 1})); }
    Port_Log("extras test: %d us for 1000 calls", (int)(Port_Us() - t));
    PressSwitch("Always run", 1);
    Port_ExtrasSave();
    Port_Log("extras test: %d failed", bad);
    g_GameState.flags = 0;
}

// A made-up room for the 3D screen: a tiled floor and wall, a pillar, a figure
// that stands on the floor, and a gauge. Both eyes' pictures go to files.
#include "pe1/geom_state.h"
void Port_TestSlider(bool);
static void Raw(const char *name, const u16 *p, int n) { FILE *f = fopen(name, "wb"); if (f) { fwrite(p, 2, n, f); fclose(f); } }
static int EdgeShift(const u16 *l, const u16 *r, int y, u16 colour) { // where the first dot of a colour is, right minus left, in dots
    int a = -1, b = -1;
    for (int x = 0; x < 320; x++) { if (a < 0 && l[y * 320 + x] == colour) a = x; if (b < 0 && r[y * 320 + x] == colour) b = x; }
    return a < 0 || b < 0 ? 99 : b - a;
}
static void EyesTest(void) {
    static RenderNativeTag ot[2][4096];
    typedef struct { RenderNativeTag tag; u32 w[6]; } Shape;
    static Shape shapes[2][400];
    static DRAWENV draw[2];
    static DISPENV disp[2];
    static GteMatrix view;
    static u16 left[320 * 224], right[320 * 224];
    s32 h = 400;
    FieldActor *aya = g_PlayerEntity;
    // A camera 30 degrees down, 900 from the figure, on a floor at height 0.
    view = (GteMatrix){0};
    view.m[0][0] = 4096; view.m[1][1] = 3547; view.m[1][2] = -2048; view.m[2][1] = 2048; view.m[2][2] = 3547;
    view.t[2] = 900;
    g_ViewMatrixSlot.value = &view;
    g_GeomScroll.state.position.projectionDistance = &h;
    g_GeomScroll.state.position.screenOffsetX = 160;
    g_GeomScroll.state.position.screenOffsetY = 140;
    aya->pos_x = aya->pos_y = aya->pos_z = 0;
    g_OtBufferTable[0] = (void *)ot[0];
    g_OtBufferTable[1] = (void *)ot[1];
    Port_TestSlider(false);
    Port_Log("3D test: %s", Gpu3ds_SetEyes(1) ? "on" : "NOT on");
    for (int i = 0; i < 2; i++) {
        SetDefDrawEnv(&draw[i], 0, i * 224, 320, 224);
        SetDefDispEnv(&disp[i], 0, (1 - i) * 224, 320, 224);
        draw[i].isbg = 1;
    }
    Psyz_GpuClearInterpolationPackets();
    for (int i = 0; i < 400; i++) Psyz_GpuRegisterInterpolationPair(shapes[0][i].w, shapes[1][i].w);
    int s = 0;
    u64 t0 = Port_Us();
    for (int f = 0; f < 90; f++) {
        Port_FrameStart();
        ClearOTagR(ot[s], 4096);
        int n = 0;
#define ADD(place, len, ...) do { Shape *q = &shapes[s][n++]; u32 w[] = {__VA_ARGS__}; memcpy(q->w, w, sizeof w); q->tag.length = len; \
            q->tag.address = ot[s][place].address; ot[s][place].address = (uintptr_t)q; } while (0)
        for (int y = 0; y < 14; y++)
            for (int x = 0; x < 20; x++) // the painted room, at the back of the list; a hole where the pillar's own layer is
                if (!(x == 13 && y >= 4 && y < 9)) ADD(4000, 3, 0x60000000 | ((x ^ y) & 1 ? 0x506070 : 0x405060) + (y < 5 ? 0x200000 : 0), PLACE(x * 16, y * 16), PLACE(16, 16));
        for (int y = 4; y < 9; y++) ADD(700 / 4, 3, 0x6030A030, PLACE(13 * 16, y * 16), PLACE(16, 16)); // a pillar nearer than the figure
        ADD(900 / 4, 5, 0x283030E0, PLACE(150 + f % 10 * 4, 70), PLACE(170 + f % 10 * 4, 70), PLACE(150 + f % 10 * 4, 140), PLACE(170 + f % 10 * 4, 140)); // the figure, walking
        ADD(4, 3, 0x60F0F000, PLACE(20, 200), PLACE(80, 8)); // a gauge
        ADD(3, 3, 0x62080808, PLACE(0, 0), PLACE(320, 224)); // a fade over everything
        Psyz_GpuPrepareInterpolatedPresent(-1);
        DrawSync(0);
        Psyz_GpuPrepareInterpolatedPresent(draw[1 - s].clip.y);
        VSync(2);
        PutDispEnv(&disp[s]);
        Psyz_GpuBeginInterpolationFrame();
        Psyz_GpuSetInterpolationCamera(0, 0);
        DrawOTagEnv(&ot[s][4095], &draw[s]);
        s ^= 1;
    }
    Port_FrameStart();
    int top = draw[1 - s].clip.y;
    Gpu3ds_ReadEye(0, top, 320, 224, right);
    Gpu3ds_Read(0, top, 320, 224, left);
    Raw("sdmc:/parasite-eve/left.raw", left, 320 * 224);
    Raw("sdmc:/parasite-eve/right.raw", right, 320 * 224);
    int black = 0;
    for (int i = 0; i < 320 * 224; i++) black += right[i] == 0;
    Port_Log("3D test: 90 pictures in %d ms, aya %d, floor at her feet 1/%d, far 1/%d", (int)((Port_Us() - t0) / 1000), (int)g_depth.aya,
             (int)(1 / (g_depth.ix * 160 + g_depth.iy * 140 + g_depth.i0)), (int)(1 / (g_depth.ix * 160 + g_depth.iy * 0 + g_depth.i0)));
    Port_Log("3D test: side of figure %d, pillar %d, gauge %d dots; %d black dots", EdgeShift(left, right, 100, left[100 * 320 + 190]),
             EdgeShift(left, right, 100, left[100 * 320 + 216]), EdgeShift(left, right, 204, left[204 * 320 + 50]), black);
    static u16 half_left[320 * 224], half_right[320 * 224];
    Gpu3ds_ReadMid(0, 0, 320, 224, half_left);
    Gpu3ds_ReadMid(512, 0, 320, 224, half_right);
    Raw("sdmc:/parasite-eve/halfright.raw", half_right, 320 * 224);
    Port_Log("3D test: halfway, side of figure %d, gauge %d dots", EdgeShift(half_left, half_right, 100, left[100 * 320 + 190]),
             EdgeShift(half_left, half_right, 204, left[204 * 320 + 50]));
    Port_Log("3D test: halfway pictures shown %d, stalls %d", (int)g_port.mids, (int)g_port.stalls);
    Gpu3ds_SetEyes(0);
    Port_LoadOptions();
    Port_TestSlider(true);
}

static void TouchTest(void) {
    if (access("sdmc:/parasite-eve/abort-test.txt", F_OK) == 0) { fprintf(stderr, "a test message\n"); abort(); }
    if (access("sdmc:/parasite-eve/fault-test.txt", F_OK) == 0) { void Port_TestFault(void); Port_TestFault(); }
    if (access("sdmc:/parasite-eve/stuck-test.txt", F_OK) == 0) Port_Log("%d", CallsNeverEnds(5));
    static FieldActor aya;
    static Combatant core;
    static GteMatrix view;
    static CollisionVertexXZ v[] = {{(u16)-900, (u16)-400}, {300, (u16)-400}, {300, 0}, {(u16)-900, 0}, {900, 0}, {900, 700}, {300, 700}};
    static CollisionTriangleXZ t[4];
    static const u8 idx[4][3] = {{0, 1, 2}, {0, 2, 3}, {2, 4, 5}, {2, 5, 6}};
    static CollisionDatabase db;
    DISPENV disp;
    for (int i = 0; i < 4; i++) for (int k = 0; k < 3; k++) t[i].layout.links.vertices[k] = idx[i][k];
    db.triangleCount = 4;
    db.vertices.xz = v;
    db.triangles.xz = t;
    Boot_BuildRenderFlagTable();
    Boot_ResetPadInput();
    extern int g_FieldRenderFlagTable[];
    u32 reset = 0, raw = 0x90F;
    for (int i = 0; i < 32; i++) if (g_FieldRenderFlagTable[i] & 0xFFFF & raw) reset |= 1u << i;
    u32 swapped = 0, sw = (raw & 0xFF) << 8 | raw >> 8;
    for (int i = 0; i < 32; i++) if (g_FieldRenderFlagTable[i] & 0xFFFF & sw) swapped |= 1u << i;
    Port_Log("title buttons: raw %04x field %08x or %08x", raw, reset, swapped);
    SetDefDispEnv(&disp, 0, 0, 320, 224);
    PutDispEnv(&disp);
    SetDispMask(1);
    g_CollisionDb = &db;
    g_PlayerEntity = &aya;
    aya.pos_x = -(800 << 16);
    aya.pos_z = -(200 << 16);
    view.m[0][0] = view.m[1][1] = view.m[2][2] = 4096;
    g_ViewMatrixSlot.value = &view;
    g_AyaSaveState.max_hp = 45;
    g_AyaSaveState.current_hp = 31;
    core.curHP = 11; core.maxHP = 45; core.currentPe = 30000; core.maxPe = 65536; core.atb = 0x1800;
    Port_LoadOptions();
    Port_ExtrasStart();
    ExtrasTest();
    EyesTest();
    LoadScreen();
    Port_Log("scene moving");
    Moving(240);
    disp.screen.y = 8;
    disp.screen.h = 224;
    PutDispEnv(&disp);
    Steps(100, "field");
    MadeUpArt();
    Draw_BlendColor(0x404040);
    Steps(420, "field with art");
    g_ActiveActor = &core;
    g_GameStateFlags |= 2;
    Steps(150, "fight");
    g_GameStateFlags &= ~2u;
    MenuWidget_InitPool();
    MenuWidgetNode *list = MenuWidget_CreateNode(1, 0, 0);
    Port_Log("list at %d,%d cells %dx%d grid %dx%d of %d", list->x, list->y, list->draw_state, list->disabled, list->grid_width, list->visible_rows, list->y_limit);
    list->x = 40; list->y = 40; // a plain two-column list, whatever the disc would say
    list->draw_state = 110; list->disabled = 16;
    list->grid_width = list->x_limit = 2;
    list->visible_rows = list->visible_rows_mirror = list->y_limit = 8;
    list->has_scroll = 0;
    MenuWidget_SetCurrentNode(list);
    Steps(240, "menu");
    g_SceneDispatchCur = g_SceneDispatchToken = 0xA9400048;
    Steps(240, "title");
    Stop("This is the error screen test.");
}
