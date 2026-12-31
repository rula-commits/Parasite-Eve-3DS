// Functions that no header of the game or of this kit declares.
s32 Render_BuildMeshList(void);
void pe_toast(const char *);
u32 linearSpaceFree(void);
void __wrap_Mouse_NoteDialogueChoice(int, int, int, int);
#include "pe_hooks.h"
#include <unistd.h>
// Made-up room, fight and menu, to try the touch screen without game data.
#include "pe1/collision_database.h"
#include "pe1/field_collision.h"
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
        // Again in the same slot: the console refuses to rename onto a file that is there.
        g_AyaSaveState.current_hp--;
        Port_QuickSave(2);
        Frames(2);
        char was[40];
        snprintf(was, sizeof was, "%s", info[1]);
        Check("slot 3 is saved over", Port_SlotInfo(2, info) && strcmp(was, info[1]));
        Port_Log("extras test: %s, before %s", info[1], was);
        { // a replacement that was cut short: the old file comes back
            rename("sdmc:/parasite-eve/quicksave_2.pec", "sdmc:/parasite-eve/quicksave_2.pec.old~");
            FILE *part = fopen("sdmc:/parasite-eve/quicksave_2.pec.tmp.1", "w");
            if (part) fclose(part);
            Port_RecoverFiles("sdmc:/parasite-eve");
            Check("a cut-short save is put back", Port_SlotInfo(2, info) && access("sdmc:/parasite-eve/quicksave_2.pec.old~", F_OK) &&
                                                 access("sdmc:/parasite-eve/quicksave_2.pec.tmp.1", F_OK));
        }
        for (int i = 0; i < 2; i++) { // the settings file, twice
            Port_ExtraStep(0);
            Port_ExtrasSave();
            char line[200];
            bool kept = false, on;
            Port_ExtraValue(0, &on);
            FILE *ini = fopen("sdmc:/parasite-eve/pe_mods.ini", "r");
            while (ini && fgets(line, sizeof line, ini)) if (strstr(line, "Always run=")) kept = atoi(strchr(line, '=') + 1) == on;
            if (ini) fclose(ini);
            Check("settings are kept", kept);
        }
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
        // Her place in the room: saved here, loaded at the door.
        static struct { s16 height; u16 count, list[4]; } floor = {0, 4, {0, 1, 2, 3}};
        static CollisionRegionEntry region;
        CollisionRegionTable regions = g_RegionHeightTable;
        region.word = (uintptr_t)&floor;
        g_RegionHeightTable.address = (uintptr_t)&region;
        g_CollisionDb->regionCount = 1;
        FieldActor *aya = g_PlayerEntity;
        const int door = -(800 << 16), deep = 600 << 16;
        g_GameStateFlagsWord = 0;
        g_GameStateFlags = 0;
        for (int round = 0; round < 2; round++) {
            aya->pos_x = round ? 100 << 16 : deep; aya->pos_z = round ? -(300 << 16) : 400 << 16; aya->rot_y = 0x400 + round;
            Port_QuickSave(2);
            Frames(2);
            int x = aya->pos_x;
            Port_QuickLoad(2);
            Frames(2);
            g_GameStateFlags &= ~0x2000u;
            g_GameState.flags = 0;
            aya->pos_x = door; aya->pos_z = -(200 << 16); aya->rot_y = 0;
            PE_HOOK(PE_HOOK_SCENE_START, NULL);
            Frames(5);
            Check(round ? "her newer place is back" : "her place is back", aya->pos_x == x && aya->rot_y == 0x400 + round);
            Frames(160);
        }
        // From the title a room fades in, and its script can place her late, more than once.
        aya->pos_x = deep; aya->pos_z = 400 << 16; aya->rot_y = 0x700;
        Port_QuickSave(2);
        Frames(2);
        Port_QuickLoad(2);
        Frames(2);
        g_GameStateFlags &= ~0x2000u;
        g_GameState.flags = 0;
        aya->pos_x = door; aya->pos_z = -(200 << 16);
        PE_HOOK(PE_HOOK_SCENE_START, NULL);
        Frames(40);
        aya->pos_x = door; aya->pos_z = -(200 << 16);
        Frames(40);
        Check("a late script does not win", aya->pos_x == deep);
        for (int i = 0; i < 100; i++) { aya->pos_x -= 14 << 16; Frames(1); } // she walks back herself
        Check("walking to the door is left alone", aya->pos_x == door);
        aya->pos_z = 0;
        aya->pos_x = 2000 << 16; // nowhere she could stand
        Port_QuickSave(2);
        Frames(2);
        Port_QuickLoad(2);
        Frames(2);
        g_GameStateFlags &= ~0x2000u;
        g_GameState.flags = 0;
        aya->pos_x = door;
        PE_HOOK(PE_HOOK_SCENE_START, NULL);
        Frames(5);
        Check("a place off the floor is refused", aya->pos_x == door);
        g_RegionHeightTable = regions;
        g_CollisionDb->regionCount = 0;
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
#ifdef SHOWCASE // plays the part of the game for the showcase script
    int figure = 150, fight = 0, menu = 0, frames = 1 << 30;
    u32 before = 0;
    g_SceneDispatchCur = g_SceneDispatchToken = 0xA9400048;
#else
    int frames = 90;
    Port_Log("3D test: %s", Gpu3ds_SetEyes(1) ? "on" : "NOT on");
#endif
    for (int i = 0; i < 2; i++) {
        SetDefDrawEnv(&draw[i], 0, i * 224, 320, 224);
        SetDefDispEnv(&disp[i], 0, (1 - i) * 224, 320, 224);
        draw[i].isbg = 1;
    }
    Psyz_GpuClearInterpolationPackets();
    for (int i = 0; i < 400; i++) Psyz_GpuRegisterInterpolationPair(shapes[0][i].w, shapes[1][i].w);
    int s = 0;
    u64 t0 = Port_Us();
    for (int f = 0; f < frames; f++) {
#ifdef SHOWCASE
        const u32 room = 1 << 17 | 6 << 12 | 8 << 7, reset = 0x90F, pad = Port_TouchPad();
        bool on, title = (u32)g_SceneDispatchCur == 0xA9400048u;
        int loaded = 0;
        if (title) PE_HOOK(PE_HOOK_TITLE_FRAME, &loaded);
        else Frames(1);
        if (title && loaded) { g_SceneDispatchCur = g_SceneDispatchToken = room; g_GameState.flags = 0; g_GameStateFlags = 0; }
        if (!title && (pad & reset) == reset) { g_SceneDispatchCur = g_SceneDispatchToken = 0xA9400048; g_GameStateFlags = 0; }
        if (!title && (pad & reset) != reset) {
            if (pad & 0x2000) figure += 3;
            if (pad & 0x8000) figure -= 3;
            if (pad & 0x10 && !(before & 0x10) && !menu) menu = 150;
            if (menu) { menu--; __wrap_Mouse_NoteDialogueChoice(0, 0, 0, 0); }
            if (!strcmp(Port_ExtraValue(9, &on), "At every chance")) fight++;
            g_GameStateFlags = fight > 200 && fight < 500 ? 2 : 0;
        }
        before = pad;
#else
        int figure = 150 + f % 10 * 4;
#endif
        Port_FrameStart();
        ClearOTagR(ot[s], 4096);
        for (int i = 0; i < 400; i++) Psyz_GpuEnsureInterpolationPair(shapes[0][i].w, shapes[1][i].w); // as the game does
        int n = 0;
#define ADD(place, len, ...) do { Shape *q = &shapes[s][n++]; u32 w[] = {__VA_ARGS__}; memcpy(q->w, w, sizeof w); q->tag.length = len; \
            q->tag.address = ot[s][place].address; ot[s][place].address = (uintptr_t)q; } while (0)
        for (int y = 0; y < 14; y++)
            for (int x = 0; x < 20; x++) // the painted room, at the back of the list; a hole where the pillar's own layer is
                if (!(x == 13 && y >= 4 && y < 9)) ADD(4000, 3, 0x60000000 | ((x ^ y) & 1 ? 0x506070 : 0x405060) + (y < 5 ? 0x200000 : 0), PLACE(x * 16, y * 16), PLACE(16, 16));
        for (int y = 4; y < 9; y++) ADD(700 / 4, 3, 0x6030A030, PLACE(13 * 16, y * 16), PLACE(16, 16)); // a pillar nearer than the figure
        ADD(900 / 4, 5, 0x283030E0, PLACE(figure, 70), PLACE(figure + 20, 70), PLACE(figure, 140), PLACE(figure + 20, 140)); // the figure, walking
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
    Gpu3ds_ReadMid(0, 256, 320, 224, half_right);
    Raw("sdmc:/parasite-eve/halfright.raw", half_right, 320 * 224);
    Port_Log("3D test: halfway, side of figure %d, gauge %d dots", EdgeShift(half_left, half_right, 100, left[100 * 320 + 190]),
             EdgeShift(half_left, half_right, 204, left[204 * 320 + 50]));
    Port_Log("3D test: halfway pictures shown %d, stalls %d", (int)g_port.mids, (int)g_port.stalls);
    Gpu3ds_SetEyes(0);
    Port_LoadOptions();
    Port_TestSlider(true);
}


// Camera mode on a made-up room, twice as wide as the screen, and a figure of two
// blocks, by way of the game's own drawing. Pictures go to the folder "camera".
#include <math.h>
#include "pe1/render_object.h"
#include "pe1/render_camera.h"
#include "pe1/render_lighting.h"
#include "pe1/render_prim.h"
#include "pe1/render_shadow.h"
#include "pe1/entity_frame_update.h"
extern void (*test_tick)(void);
extern int test_touch, test_x, test_y;
extern uint32_t port_test_keys;
const u16 *TestPanel(void);
extern u32 g_EntityRenderScratch[9];
extern u32 g_GlobalFrameCounter[1];
void Draw_RenderFrame(void);
#define CAM "sdmc:/parasite-eve/camera/"
static int cam_question, man_x, steady_x;
static int cam_t, cam_frames, cam_seen, cam_bad;
static u16 cam_ref[320 * 224], cam_now[320 * 224];
static void CamCheck(const char *what, int ok) { Port_Log("camera test: %-40s %s", what, ok ? "ok" : "FAILED"); cam_bad += !ok; }
static void ShotTop(const char *name) {
    static u16 px[640 * 448];
    char path[80];
    int s = Gpu3ds_GetWide() ? 2 : 1, y = g_RenderDrawEnvArray[g_ActiveDrawSlot ^ 1].clip.y;
    Gpu3ds_ReadSharp(0, y, 320, 224, px);
    snprintf(path, sizeof path, CAM "%s.png", name);
    Port_WritePng(path, px, 320 * s, 224 * s);
}
static void ShotPanel(const char *name) {
    static u16 px[320 * 240];
    char path[80];
    const u16 *p = TestPanel();
    for (int i = 0; i < 320 * 240; i++) px[i] = (u16)(p[i] >> 11 | (p[i] >> 6 & 31) << 5 | (p[i] & 31) << 10);
    snprintf(path, sizeof path, CAM "%s.png", name);
    Port_WritePng(path, px, 320, 240);
}
static void ReadNow(u16 *out) { Gpu3ds_Read(0, g_RenderDrawEnvArray[g_ActiveDrawSlot ^ 1].clip.y, 320, 224, out); }
static int Differ(const u16 *a, const u16 *b) { int n = 0; for (int i = 0; i < 320 * 224; i++) n += (a[i] ^ b[i]) & 0x7FFF ? 1 : 0; return n; }
static void Tap(int x, int y) { test_touch = 1; test_x = x; test_y = y; }

static u16 cam_clut[16];
static void Colours(bool other) { // of the painting, as rooms with moving lights do
    static u16 c[16];
    for (int i = 0; i < 16; i++) c[i] = other && i ? cam_clut[i] ^ 0x7FFF : cam_clut[i];
    LoadImage(&(RECT){704, 256, 16, 1}, (u_long *)c);
}
static void CamScript(void) {
    int t = cam_t++;
    static u32 seen;
    if (test_touch == 1 && t % 10 == 8) test_touch = -1;
    port_test_keys = 0;
    switch (t) {
    case 40: ReadNow(cam_ref); ShotTop("0-game"); ShotPanel("p-field"); break;
    case 50: Tap(270, 200); break; // Camera
    case 90: CamCheck("it opens from the touch screen", Port_CameraOn()); seen = cam_frames; ReadNow(cam_now); ShotTop("1-same"); ShotPanel("p-camera");
        Port_Log("camera test: %d dots differ from the game's own picture", Differ(cam_ref, cam_now)); break;
    case 120: CamCheck("the game stands still", cam_frames == (int)seen); Port_CameraTurn(50, 0); break;
    case 130: ShotTop("2-turn50"); Port_CameraTurn(100, 0); break;
    case 140: ShotTop("3-turn150"); Port_CameraReset(); Port_CameraTurn(0, 40); break;
    case 150: ShotTop("4-up40"); Port_CameraReset(); Port_CameraTurn(0, -90); break;
    case 160: ShotTop("5-low"); Port_CameraReset(); Port_CameraZoomBy(3); break;
    case 170: ShotTop("6-zoom3"); Port_CameraTurn(-40, 10); break;
    case 180: ShotTop("7-zoom3-turn"); Port_CameraReset(); Port_CameraMove(400, 0); break;
    case 190: ShotTop("8-moved-right"); Port_CameraMove(-2000, 0); break;
    case 200: ShotTop("9-moved-left"); Port_CameraReset(); break;
    case 210: Port_CameraText(); break;
    case 220: ShotTop("a-no-text"); ShotPanel("p-camera-hidden"); Port_CameraText(); break;
    case 230: seen = cam_frames; port_test_keys = 1; break; // A
    case 250: Port_Log("camera test: %d pictures for one step", cam_frames - (int)seen); CamCheck("one step is one picture", cam_frames - (int)seen == 1 && Port_CameraOn()); break;
    case 260: port_test_keys = 1 << 11; break; // Y
    case 300: { char p[80]; snprintf(p, sizeof p, "sdmc:/parasite-eve/pictures/picture-001.png"); CamCheck("a picture is saved", access(p, F_OK) == 0); ShotPanel("p-camera-message"); break; }
    case 310: test_touch = 1; test_x = 40; test_y = 60; break; // slide to turn
    case 312: case 313: case 314: case 315: test_x += 12; break;
    case 330: ShotTop("b-slid"); Port_CameraReset(); Port_CameraTurn(30, 0); Port_LoadOptions(); break;
    case 340: Port_TestSlider(false); Gpu3ds_SetEyes(1); break;
    case 360: { static u16 e[320 * 224]; Gpu3ds_ReadEye(0, g_RenderDrawEnvArray[g_ActiveDrawSlot ^ 1].clip.y, 320, 224, e); Port_WritePng(CAM "c-right-eye.png", e, 320, 224); ShotTop("c-left-eye"); Gpu3ds_SetEyes(0); Port_LoadOptions(); break; }
    case 380: seen = cam_frames; port_test_keys = 2; break; // B
    case 400: CamCheck("it closes and the game goes on", !Port_CameraOn() && cam_frames > (int)seen); ReadNow(cam_now); ShotTop("d-after");
        Port_Log("camera test: %d dots differ after closing", Differ(cam_ref, cam_now)); break;
    case 410: Tap(200, 14); break; // the map, nearer
    case 420: Tap(200, 14); break;
    case 440: ShotPanel("p-map-near"); test_touch = 1; test_x = 100; test_y = 100; break;
    case 442: case 443: case 444: case 445: case 446: test_x += 10; test_y -= 6; break;
    case 460: ShotPanel("p-map-panned"); Tap(100, 100); break; // back to Aya
    case 480: ShotPanel("p-map-back"); Tap(100, 100); break; // the room instead
    case 500: ShotPanel("p-room-near"); test_touch = 1; test_x = 100; test_y = 100; break;
    case 502: case 503: case 504: case 505: case 506: test_x += 14; test_y += 8; break;
    case 520: ShotPanel("p-room-panned"); man_x = 260; break; // she walks off: the map follows again
    case 540: ShotPanel("p-room-walked"); Tap(160, 14); break;
    case 550: Tap(160, 14); break;
    case 560: ShotPanel("p-room"); Tap(270, 174); break; // Save, load
    case 570: Tap(218, 22); break; // slot 1 is empty: saved at once
    case 590: ShotPanel("p-saved"); Tap(270, 174); break;
    case 600: ShotPanel("p-saves"); Tap(218, 22); break;
    case 604: ShotPanel("p-saves-pushed"); break;
    case 620: ShotPanel("p-saves-sure"); Tap(270, 220); break;
    case 640: g_GameStateFlags |= 2; break;
    case 960: ShotPanel("p-fight"); Tap(265, 180); break; // Camera, in a fight
    case 990: CamCheck("it opens in a fight", Port_CameraOn()); Port_CameraTurn(60, 0); break;
    case 1000: ShotTop("e-fight"); Port_CameraClose(); break;
    case 1020: g_GameStateFlags &= ~2u; cam_question = 1; break;
    case 1040: ShotPanel("p-question"); Tap(135, 232); break;
    case 1050: {
        g_FieldMoveLock |= 1;
        bool held = Port_CanSave();
        g_FieldMoveLock &= ~1;
        g_GameStateFlagsWord |= 0x2000;
        bool scene = Port_CanSave();
        g_GameStateFlagsWord &= ~0x2000;
        CamCheck("no saving during a scene", !held && !scene);
        break;
    }
    case 1070: CamCheck("it opens during a question", Port_CameraOn()); Port_CameraClose(); break;
    case 1090: cam_question = 0; Port_TestSlider(false); Gpu3ds_SetEyes(1); break;
    case 1130: ReadNow(cam_ref); Port_Log("colours: %lu copies so far", (unsigned long)g_port.fast_copies); Colours(true); break;
    case 1150: ReadNow(cam_now); CamCheck("new colours show at once", Differ(cam_ref, cam_now) > 50000); Colours(false); break;
    case 1156: ReadNow(cam_now); if (access("sdmc:/parasite-eve/hd/hd-0.bin", F_OK)) CamCheck("and the old ones again", Differ(cam_ref, cam_now) == 0); break;
    case 1160: case 1164: case 1168: case 1172: case 1176: case 1180: case 1184: case 1188: Colours(t / 4 & 1); break;
    case 1189: Colours(false); break;
    case 1200: ReadNow(cam_now); if (access("sdmc:/parasite-eve/hd/hd-0.bin", F_OK)) CamCheck("also after many quick changes", Differ(cam_ref, cam_now) == 0); Port_Log("colours: %lu copies", (unsigned long)g_port.fast_copies); break;
    case 1280: ReadNow(cam_now); CamCheck("and the same picture in the end", Differ(cam_ref, cam_now) == 0); break;
    case 1110: { static u16 e[320 * 224]; Gpu3ds_ReadEye(0, g_RenderDrawEnvArray[g_ActiveDrawSlot ^ 1].clip.y, 320, 224, e); Port_WritePng(CAM "f-game-right-eye.png", e, 320, 224); Gpu3ds_SetEyes(0); Port_LoadOptions(); break; }
    }
    cam_seen = t;
}
// Moves the figure in steps of a fifth of a dot and looks how evenly its left edge follows.
static float LeftEdge(void) {
    static u16 px[640 * 448];
    int y = g_RenderDrawEnvArray[g_ActiveDrawSlot ^ 1].clip.y, sum = 0, rows = 0, s = Gpu3ds_GetWide() ? 2 : 1;
    Gpu3ds_ReadSharp(0, y, 320, 224, px);
    for (int r = 80 * s; r < 150 * s; r++)
        for (int x = 0; x < 320 * s; x++) {
            int c = px[r * 320 * s + x];
            if ((c >> 10 & 31) < 6 && (c >> 5 & 31) < 8 && (c & 31) > 7) { sum += x; rows++; break; } // the front of the body
        }
    return rows ? (float)sum / rows / s : -1;
}
static void SteadyScript(void) {
    static float worst[2], last, first;
    int t = cam_t++, round = t / 160, k = t % 160;
    if (k == 0) { Port_FineOff(round == 0); steady_x = 0; }
    if (k >= 20 && k < 140 && k % 4 == 0) {
        float e = LeftEdge();
        if (k == 20) first = last = e;
        float jump = e - last;
        if (k > 28 && jump > 0.1f && fabsf(jump - 0.72f) > worst[round]) worst[round] = fabsf(jump - 0.72f); // two units a step
        last = e;
        if (k < 60) Port_Log("steady test %d: %.2f", round, e);
    }
    if (k % 4 == 1) steady_x += 65536;
    if (k == 159) Port_Log("steady test: %s, edge moved %.2f dots, most uneven step %.2f", round ? "fine" : "whole dots", last - first, worst[round]);
    if (t == 319) {
        CamCheck("characters move more evenly than before", worst[1] < worst[0] * 0.6f);
        Port_FineOff(false);
        steady_x = 0;
        cam_t = 0;
        test_tick = CamScript;
    }
}
static void CameraTest(void) {
    static FieldActor man;
    static RenderShadowQuad shadow[2];
    static u32 model[600], packets[4000];
    static RenderNativeTag ot[2][4096];
    enum { COLS = 40, ROWS = 14, TILES = COLS * ROWS };
    static RenderTilePacket tiles[2 * TILES];
    static RenderTexturePagePacket pages[2 * TILES];
    static struct { GeomState g; GeomEntry e; CameraViewport v; u32 at[TILES]; } room;
    static struct { RenderNativeTag tag; u32 w[6]; } glow[2], text[2], sign[2];
    static u16 deep[32 * 64], deep_colours[256];
    static u16 page[64 * 256], clut[16], round[16 * 64];
    mkdir(CAM, 0777);
    remove("sdmc:/parasite-eve/pictures/picture-001.png");
    // The painting: numbered-looking tiles, so that a mistake of one dot shows.
    for (int i = 0; i < 16; i++) clut[i] = (u16)(i ? (i * 2) | (i + 8) << 5 | (31 - i) << 10 : 0);
    for (int y = 0; y < 256; y++) for (int x = 0; x < 256; x++) {
        int c = 1 + (x / 16 + y / 16 * 3) % 7 * 2;
        if (x % 16 == 0 || y % 16 == 0) c = 15;
        else if ((x % 16 - 8) * (x % 16 - 8) + (y % 16 - 8) * (y % 16 - 8) < 4 + (x / 16) * 2) c = 1;
        page[y * 64 + x / 4] |= c << (x & 3) * 4;
    }
    LoadImage(&(RECT){704, 0, 64, 256}, (u_long *)page);
    LoadImage(&(RECT){704, 256, 16, 1}, (u_long *)clut);
    memcpy(cam_clut, clut, sizeof clut);
    for (int y = 0; y < 64; y++) for (int x = 0; x < 64; x++) deep[y * 32 + x / 2] |= (3 + (x + y * 3) % 200) << (x & 1) * 8;
    for (int i = 0; i < 256; i++) deep_colours[i] = (u16)((i * 131 & 0x7FFF) | 1);
    LoadImage(&(RECT){768, 16, 32, 64}, (u_long *)deep);
    LoadImage(&(RECT){704, 257, 256, 1}, (u_long *)deep_colours);
    // The shadow's own round spot: page 0xCB, corner 0,64, colours 0x7210.
    memset(round, 0, sizeof round);
    for (int i = 0; i < TILES; i++) {
        int x = i % COLS, y = i / COLS;
        room.at[i] = (u32)(x * 16) << 22 | (u32)(y * 16) << 12 | 0xF00;
        for (int k = 0; k < 2; k++) {
            RenderTilePacket *t = &tiles[k * TILES + i];
            t->length = 7;
            t->r = t->g = t->b = 0x80; t->code = 0x7C;
            t->u = (x % 16) * 16; t->v = (y % 16) * 16; t->clut = 256 << 6 | 704 >> 4;
            RenderTexturePagePacket *g = &pages[k * TILES + i];
            ((RenderNativeTag *)g)->length = 1;
            g->command = 0xE1000400 | 704 >> 6;
        }
    }
    room.g.entry_count06 = 1;
    room.g.entry_offset = (s32)((u8 *)&room.e - (u8 *)&room.g);
    room.g.entry_offset_1C = (s32)((u8 *)&room.v - (u8 *)&room.g);
    room.e.head.b.flags = 2;
    room.e.prim_count = TILES;
    room.e.u28.pos_ptr = (s32)((u8 *)room.at - (u8 *)&room.e);
    room.e.u30.prim = tiles;
    room.e.u34.pagePackets = pages;
    room.v.width = COLS * 16; room.v.height = ROWS * 16;
    room.v.minX = 160; room.v.maxX = COLS * 16 - 160; room.v.minY = room.v.maxY = 112;
    g_GeomState = &room.g;
    Render_InitViewState(g_EntityRenderScratch, g_EntityRenderScratch + 8);
    GteMatrix *view = (GteMatrix *)g_EntityRenderScratch;
    *view = (GteMatrix){0};
    view->m[0][0] = 4096; view->m[1][1] = 3547; view->m[1][2] = -2048; view->m[2][1] = 2048; view->m[2][2] = 3547;
    view->t[2] = 1400;
    g_EntityRenderScratch[8] = 500;
    SetGeomScreen(500);
    GeomScrollCoordinates *g = &g_GeomScroll.state.position;
    g->x = 260; g->y = 112; g->screenOffsetX = 160; g->screenOffsetY = 150;
    g_GeomScroll.state.flags = 0;

    // The figure: a body and, on it, a head, each a block with six sides of their own colour.
    RenderObjectHeader *h = (RenderObjectHeader *)model;
    h->part_count = 2; h->vertex_count = 48; h->packet24_count = 12; h->matrix_command_bytes = 4;
    RenderObjectPart *part = (RenderObjectPart *)(h + 1);
    part[0] = (RenderObjectPart){0, 24, 1}; part[1] = (RenderObjectPart){24, 24, 1}; part[1].translation_z = 0;
    RenderVec3s *v = (RenderVec3s *)(part + 2);
    u32 *colour = (u32 *)(v + 48);
    RenderPrimitiveDescriptor *d = (RenderPrimitiveDescriptor *)(colour + 48);
    static const u8 side[6][4] = {{0, 1, 2, 3}, {5, 4, 7, 6}, {4, 0, 6, 2}, {1, 5, 3, 7}, {4, 5, 0, 1}, {2, 3, 6, 7}};
    static const u32 paint[6] = {0x203040F0, 0x2040F040, 0x20F06040, 0x2040E0F0, 0x20F0F0F0, 0x20F040F0};
    for (int b = 0; b < 2; b++)
        for (int f = 0; f < 6; f++) {
            for (int k = 0; k < 4; k++) {
                int c = side[f][k], i = b * 24 + f * 4 + k, r = b ? 45 : 70;
                v[i] = (RenderVec3s){(s16)(c & 1 ? r : -r), (s16)((b ? c & 2 ? -300 : -400 : c & 2 ? 0 : -290)), (s16)(c & 4 ? r / 2 : -r / 2 - (b && f == 0 ? 25 : 0)), (s16)(f * 30)};
                colour[i] = paint[f] ^ (b ? 0x303030 : 0);
                d[b * 6 + f].lookup_indices[k] = (u16)i;
            }
            d[b * 6 + f].kind = 0x14;
        }
    RenderVec3s *more = (RenderVec3s *)(d + 12);
    memset(more, 0, 7 * sizeof *more);
    s8 *command = (s8 *)(more + 7), *rest;
    command[0] = -1; command[1] = 0; command[2] = -2; command[3] = 1;
    RenderObjectEntity *o = &man.render_object;
    g_ActiveDrawSlot = 0;
    Render_SetupEntityPrims(o, h, (u8 *)packets, 0, 0, 0, 0, 0, &rest, 1);
    h->shadow_radius = 130;
    o->flags_9C = 1;
    o->shade = 0x60; o->lightPositiveY = 0x40; o->lightNegativeY = 0x10;
    man.shadow_quads = shadow; man.shadow_intensity = 0x80; man.shadow_matrix_index = 0;
    man.move_speed = 4096;
    man.model_state.model_header = h;
    man.rot_y = 300;
    g_FieldActorListHead = g_PlayerEntity = &man;
    // Two more that the game does not draw. They still hold what an earlier character left behind:
    // another model, whose packets lay where the figure's are now. The camera must leave them alone.
    static FieldActor ghost[2];
    static RenderObjectHeader old[2];
    for (int i = 0; i < 2; i++) {
        old[i] = *h;
        old[i].packet24_count = 0; old[i].packet28_count = 11 + i;
        ghost[i].render_object = *o;
        ghost[i].render_object.header = &old[i];
        ghost[i].flags = 0x40;
        ghost[i].model_state.model_header = i ? h : NULL; // one says so, one does not
    }
    ghost[0].next = &ghost[1]; ghost[1].next = &man; // newer ones come first
    g_FieldActorListHead = &ghost[0];
    g_OtBufferTable[0] = (void *)ot[0]; g_OtBufferTable[1] = (void *)ot[1];
    for (int i = 0; i < 2; i++) {
        SetDefDrawEnv(&g_RenderDrawEnvArray[i], 0, i * 224, 320, 224);
        SetDefDispEnv(&g_RenderDispEnvArray[i], 0, (1 - i) * 224, 320, 224);
        g_RenderDispEnvArray[i].screen.y = 8; g_RenderDispEnvArray[i].screen.h = 224;
        g_RenderDrawEnvArray[i].isbg = 1;
        ClearOTagR(ot[i], 4096);
    }
    g_GlobalFrameCounter[0] = 0;
    g_GameState.flags = 0; g_GameStateFlags = 0;
    g_SceneDispatchCur = g_SceneDispatchToken = 1 << 17 | 6 << 12 | 8 << 7;
    PE_HOOK(PE_HOOK_SCENE_START, NULL);
    cam_t = cam_frames = 0;
    test_tick = SteadyScript;
#ifdef SHOWCASE // plays the part of the game for the showcase script
    int fight = 0, menu = 0;
    u32 before = 0;
    test_tick = NULL;
    Port_QuickSave(0);
    PE_HOOK(PE_HOOK_FRAME, NULL);
    PE_HOOK(PE_HOOK_FRAME_DRAWN, NULL);
    g_SceneDispatchCur = g_SceneDispatchToken = 0xA9400048;
#endif
    while (cam_seen < 1290) {
#ifdef SHOWCASE
        const u32 room_id = 1 << 17 | 6 << 12 | 8 << 7, reset = 0x90F, pad = Port_TouchPad();
        bool on, title = (u32)g_SceneDispatchCur == 0xA9400048u;
        int loaded = 0;
        if (title) PE_HOOK(PE_HOOK_TITLE_FRAME, &loaded);
        if (title && loaded) { g_SceneDispatchCur = g_SceneDispatchToken = room_id; g_GameState.flags = 0; g_GameStateFlags = 0; g_GlobalFrameCounter[0] = 0; }
        if (!title && (pad & reset) == reset) { g_SceneDispatchCur = g_SceneDispatchToken = 0xA9400048; g_GameStateFlags = 0; }
        if (!title && (pad & reset) != reset) {
            man_x += pad & 0x2000 ? 6 : pad & 0x8000 ? -6 : 0;
            if (pad & 0x10 && !(before & 0x10) && !menu) menu = 150;
            if (menu) { menu--; __wrap_Mouse_NoteDialogueChoice(0, 0, 0, 0); }
            if (!strcmp(Port_ExtraValue(9, &on), "At every chance")) fight++;
            g_GameStateFlags = fight > 200 && fight < 500 ? 2 : 0;
        }
        before = pad;
        if (title) { ClearImage(&(RECT){0, 0, 320, 448}, 0, 0, 60); DrawSync(0); VSync(2); continue; }
#endif
        Port_FrameStart();
        Field_HandleStateTransition();
        PE_HOOK(PE_HOOK_FRAME, NULL);
        int s = g_ActiveDrawSlot;
        cam_frames++;
        man.pos_x = (man_x << 16) + steady_x;
        if (cam_question) __wrap_Mouse_NoteDialogueChoice(0, 0, 0, 0);
        ClearOTagR(ot[s], 4096);
        GteMatrix *m = (GteMatrix *)&o->model_matrix;
        o->table_value2c = o->table_value30 = 0; o->table_value2e = man.rot_y;
        RotMatrix((GteShortVector *)&o->table_value2c, m);
        m->t[0] = man.pos_x >> 16; m->t[1] = man.pos_y >> 16; m->t[2] = man.pos_z >> 16;
        Render_SetGteScreenOffset();
        SetGeomScreen(g_EntityRenderScratch[8]);
        Render_InitRoomPrimState(o);
        Render_TransformVertices(o);
        Render_TransformMorphVertices(o, g_EntityRenderScratch);
        Render_DrawEntity(o, g_EntityRenderScratch);
        Render_DrawActorShadow((RenderShadowActor *)&man);
        Render_ResetGteScreenOffset();
        // An effect 150 to her right, as far away as she is, and a line of text.
        u32 w[6] = {0x2A40F0F0, PLACE(205, 60), PLACE(235, 60), PLACE(205, 90), PLACE(235, 90)};
        memcpy(glow[s].w, w, sizeof w); glow[s].tag.length = 5;
        glow[s].tag.address = ot[s][350].address; ot[s][350].address = (uintptr_t)&glow[s];
        u32 q[3] = {0x60F0F0F0, PLACE(20, 200), PLACE(120, 10)};
        memcpy(text[s].w, q, sizeof q); text[s].tag.length = 3;
        text[s].tag.address = ot[s][1].address; ot[s][1].address = (uintptr_t)&text[s];
        // A sign with 256 colours, 64 dots wide, from line 16 of its page.
        u32 b[5] = {0xE1000400 | 1 << 7 | 12, 0x65808080, PLACE(250, 10), 0 | 16 << 8 | (u32)(257 << 6 | 704 >> 4) << 16, PLACE(64, 64)};
        memcpy(sign[s].w, b, sizeof b); sign[s].tag.length = 5;
        sign[s].tag.address = ot[s][2].address; ot[s][2].address = (uintptr_t)&sign[s];
        Render_BuildMeshList();
        Draw_RenderFrame();
        g_GlobalFrameCounter[0]++;
    }
    test_tick = NULL;
    test_touch = 0;
    Port_Log("camera test: %d failed", cam_bad);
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
    g_ActiveActor = &core;
    ExtrasTest();
#ifdef SHOWCASE
    MadeUpArt();
    Draw_BlendColor(0x404040);
#endif
    if (access("sdmc:/parasite-eve/camera-test.txt", F_OK) == 0) { MadeUpArt(); Draw_BlendColor(0x404040); CameraTest(); return; }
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
    pe_toast("Quick save failed: the previous checkpoint was kept"); // a long one, to look at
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
