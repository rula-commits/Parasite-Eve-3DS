// A version of the game that shows itself off, for filming (build.py --showcase).
// It taps the touch screen and walks by itself, starting from the first used save
// slot. It saves once, in an empty slot, and deletes that again. Settings are not
// written. START ends it at any time.
#include <3ds.h>
#include <unistd.h>
static bool demo_wrote; // the empty slot was filled by this script
static int demo_line, demo_from = -1, demo_slot = -1, demo_i, demo_loads;
static unsigned demo_t, tap_at;
static short tap_x, tap_y;
static u32 demo_pad;
static bool demo_rock, demo_over;

static bool AtTitle(void) { return (u32)g_SceneDispatchCur == 0xA9400048u; }
static void Aim(int action, u32 pad) { // a ring appears, then the tap
    for (const Button *b = Buttons(); b->w; b++)
        if (b->action == action && b->pad == pad) {
            tap_x = b->x + b->w / 2;
            tap_y = b->y + b->h / 2;
            tap_at = frame + 24;
            return;
        }
    Port_Log("showcase: no button %d %lx on page %d", action, (unsigned long)pad, screen);
}
static void AimExtra(const char *name) {
    for (int i = 0; i < Port_ExtraCount(); i++) if (!strcmp(Port_ExtraName(i), name)) Aim(A_EXTRA, (u32)i);
}
static void Wander(void) { // small rounds, so that she stays near where she started
    static const u32 way[] = {PADLright, PADLdown, PADLleft, PADLup};
    demo_pad = way[frame / 45 & 3];
}
static void Say(const char *text, int frames) { Port_TouchMessage(text); message_until = frame + (unsigned)frames; Port_Log("showcase: %s", text); }
static bool SlotFile(int slot) { // also true for one that cannot be read: it is the player's
    char path[80];
    snprintf(path, sizeof path, "sdmc:/parasite-eve/quicksave_%d.pec", slot);
    return access(path, F_OK) == 0;
}
static void DemoEnd(void) {
    char path[80];
    if (demo_slot >= 0 && demo_wrote) { snprintf(path, sizeof path, "sdmc:/parasite-eve/quicksave_%d.pec", demo_slot); remove(path); strcpy(strrchr(path, '.'), ".pos"); remove(path); }
    demo_slot = -1;
    demo_over = true;
    Port_Quit();
}

// Captions cover the lowest buttons: SAY waits until the caption is gone.
#define SAY(text) do { Say(text, 110); WAIT(120); } while (0)
#define WAIT(n) do { demo_t = frame; demo_line = __LINE__; return; case __LINE__: if (frame - demo_t < (unsigned)(n)) return; } while (0)
#define UNTIL(what, n) do { demo_t = frame; demo_line = __LINE__; return; case __LINE__: if (!(what) && frame - demo_t < (unsigned)(n)) return; } while (0)
#define TAP(action, pad) do { Aim(action, pad); WAIT(60); } while (0)
#define SWITCH(name) do { AimExtra(name); WAIT(60); } while (0)
#define WALK(n) do { for (demo_t = frame, demo_line = __LINE__;;) { return; case __LINE__: if (frame - demo_t >= (unsigned)(n)) break; Wander(); } demo_pad = 0; } while (0)

static void Script(void) {
    char lines[2][40], text[64];
    switch (demo_line) {
    case 0:
        UNTIL(AtTitle(), 3600);
        WAIT(180);
        for (int i = SLOTS - 1; i >= 0; i--) {
            if (Port_SlotInfo(i, lines)) demo_from = i;
            else if (!SlotFile(i)) demo_slot = i;
        }
        if (demo_from < 0) {
            Say("First save in slot 1 with the normal version.", 480);
            WAIT(480);
            DemoEnd();
            return;
        }
        for (demo_i = 5; demo_i > 0; demo_i--) {
            snprintf(text, sizeof text, "Start filming now: %d", demo_i);
            Say(text, 58);
            WAIT(60);
        }
        SAY("Parasite Eve on a New 3DS");

        SAY("Load a slot from the title screen");
        TAP(A_SAVES, 0);
        WAIT(50);
        TAP(A_LOAD, demo_from);
        UNTIL(screen == S_FIELD, 1200);
        WAIT(150);

        Say("60 pictures a second, with a live room map", 340);
        WALK(360);

        TAP(A_OPTIONS, 0);
        if (Gpu3ds_GetSmooth()) TAP(A_SMOOTH, 0);
        Say("Before: 30 pictures a second", 200);
        WALK(210);
        TAP(A_SMOOTH, 0);
        Say("After: 60 pictures a second", 200);
        WALK(210);
        if (Gpu3ds_GetWide()) TAP(A_SHARP, 0);
        Say("Before: normal picture", 140);
        WAIT(150);
        TAP(A_SHARP, 0);
        Say("After: sharp picture", 170);
        WAIT(180);
        TAP(A_OPTIONS, 0);

        Say("Depth on the 3D screen", 400);
        Port_SetOptions(Gpu3ds_GetWide(), false);
        demo_rock = Gpu3ds_SetEyes(1);
        WAIT(420);
        demo_rock = false;
        Gpu3ds_SetEyes(0);
        Gpu3ds_SetWide(true);
        Port_SetOptions(true, true);
        WAIT(40);

        if (screen == S_FIELD) {
            SAY("Camera mode");
            TAP(A_CAMERA, 0);
            UNTIL(screen == S_CAMERA, 240);
        }
        if (screen == S_CAMERA) {
            Say("Freeze the game and look around", 330);
            for (demo_i = 0; demo_i < 240 && screen == S_CAMERA; demo_i++) { Port_CameraTurn(1.5f, 0); WAIT(1); }
            Say("From above and from below", 230);
            for (demo_i = 0; demo_i < 220 && screen == S_CAMERA; demo_i++) { Port_CameraTurn(0.4f, demo_i < 60 || demo_i >= 180 ? 0.7f : -0.7f); WAIT(1); }
            TAP(A_CAM_RESET, 0);
            TAP(A_CAM_TEXT, 0);
            Say("Closer, without text and gauges", 260);
            for (demo_i = 0; demo_i < 90 && screen == S_CAMERA; demo_i++) { Port_CameraZoomBy(1.0125f); Port_CameraTurn(-0.4f, 0); WAIT(1); }
            for (demo_i = 0; demo_i < 120 && screen == S_CAMERA; demo_i++) { Port_CameraTurn(0.6f, 0); WAIT(1); }
            Say("One frame at a time", 200);
            for (demo_i = 0; demo_i < 4 && screen == S_CAMERA; demo_i++) TAP(A_CAM_STEP, 0);
            if (screen == S_CAMERA) TAP(A_CAMERA, 0);
            UNTIL(screen == S_FIELD, 240);
            WAIT(60);
        }

        if (screen == S_FIELD) {
            Say("Slide the map, or make it larger", 280);
            TAP(A_NEARER, 0);
            for (demo_i = 0; demo_i < 80 && screen == S_FIELD; demo_i++) { PanMap(demo_i < 40 ? 2 : -2, 1); WAIT(1); }
            TAP(A_FARTHER, 0);
            WAIT(40);
        }

        if (screen == S_FIELD) {
            SAY("The game's menus on the touch screen");
            TAP(A_PAD, PADRup);
            UNTIL(screen == S_MENU, 240);
            WAIT(60);
            for (demo_i = 0; demo_i < 3; demo_i++) TAP(A_WHEEL_DOWN, 0);
            for (demo_i = 0; demo_i < 4 && screen == S_MENU; demo_i++) TAP(A_BACK, 0);
            UNTIL(screen == S_FIELD, 240);
            WAIT(40);
        }

        if (demo_slot >= 0 && screen == S_FIELD) {
            SAY("Save anywhere while exploring");
            TAP(A_SAVES, 0);
            WAIT(40);
            demo_wrote = !SlotFile(demo_slot);
            if (demo_wrote) TAP(A_SAVE, demo_slot);
            WAIT(150);
        }
        if (demo_slot >= 0 && !SlotFile(demo_slot)) demo_slot = -1;

        if (screen == S_FIELD) {
            TAP(A_OPTIONS, 0);
            TAP(A_EXTRAS, 0);
            Say("Ten optional extras", 200);
            SWITCH("Always run");
            for (demo_i = 0; demo_i < 3; demo_i++) SWITCH("Walk and run speed");
            SWITCH("Skip talking");
            SWITCH("Sewer, Chrysler maps");
            SWITCH("Stacks up to 99");
            WAIT(60);
            TAP(A_EXTRAS, 0);
            TAP(A_OPTIONS, 0);
            Say("Always run, at twice the speed", 280);
            WALK(300);
            TAP(A_OPTIONS, 0);
            TAP(A_EXTRAS, 0);
            SAY("Choose how often fights start");
            for (demo_i = 0; demo_i < 3; demo_i++) SWITCH("Random fights");
            TAP(A_EXTRAS, 0);
            TAP(A_OPTIONS, 0);
        }

        // A fight, if one starts here.
        for (demo_i = 0; demo_i < 25 && screen == S_FIELD; demo_i++) WALK(60);
        if (screen != S_FIELD) UNTIL(screen == S_FIGHT, 480);
        if (screen == S_FIGHT) {
            Say("Fight on the touch screen", 150);
            for (demo_i = 0; demo_i < 14 && screen == S_FIGHT; demo_i++) {
                WALK(25);
                if (screen == S_FIGHT) TAP(A_PAD, PADRdown);
            }
        } else {
            Port_Log("showcase: no fight started here");
        }

        if (screen == S_FIELD || screen == S_FIGHT) {
            SAY("Back to the title screen at any time");
            TAP(A_OPTIONS, 0);
            TAP(A_TITLE, PADL1 | PADL2 | PADR1 | PADR2 | PADstart | PADselect);
            TAP(A_TITLE, PADL1 | PADL2 | PADR1 | PADR2 | PADstart | PADselect);
        }
        UNTIL(AtTitle(), 900);
        if (AtTitle()) {
            WAIT(200);
            TAP(A_SAVES, 0);
            WAIT(40);
            TAP(A_LOAD, demo_slot >= 0 ? demo_slot : demo_from);
            UNTIL(screen == S_FIELD, 1200);
            WAIT(60);
            Say("And back to where you saved", 180);
            WALK(200);
        }
        Say("You need your own discs", 240);
        WAIT(240);
        Port_Log("showcase: finished");
        DemoEnd();
        return;
    }
}

static void DemoFrame(bool *down, int *x, int *y) {
    if (demo_over) { *down = false; return; }
    if (hidKeysHeld() & KEY_START) { Port_Log("showcase: ended with START"); DemoEnd(); return; }
    static bool prepared;
    if (!prepared) { // the same start every time, whatever the player's settings are
        prepared = true;
        for (int i = 0; i < Port_ExtraCount(); i++) {
            bool on;
            for (int k = 0; k < 8; k++) { Port_ExtraValue(i, &on); if (on) Port_ExtraStep(i); }
        }
        bool on;
        for (int i = 0; i < Port_ExtraCount(); i++) // speeding up scenes had switched this on
            if (!strcmp(Port_ExtraName(i), "Skip talking")) for (int k = 0; k < 4; k++) { Port_ExtraValue(i, &on); if (on) Port_ExtraStep(i); }
        Port_TestSlider(false);
        Gpu3ds_SetEyes(0);
        Gpu3ds_SetWide(true);
        Port_SetOptions(true, true);
    }
    if (demo_rock) Gpu3ds_Rock(sinf(frame * 0.05f));
    Script();
    int since = (int)(frame - tap_at);
    *down = tap_at && since >= 0 && since < 10;
    if (*down) { *x = tap_x; *y = tap_y; }
}

// The ring around the place that is about to be tapped, only on the way to the screen.
static struct { short x, y; u16 c; } ring[400];
static int rings;
static void RingOn(void) {
    int since = (int)(frame - tap_at);
    rings = 0;
    if (!tap_at || since < -20 || since > 18) return;
    Touched(MAX(tap_x - 24, 0), MAX(tap_y - 24, 0), MIN(tap_x + 25, W), MIN(tap_y + 25, H));
    if (since > 16) return; // wipes it
    int r = since < 0 ? 12 - since / 2 : 12;
    for (int y = MAX(tap_y - r, 0); y <= MIN(tap_y + r, H - 1); y++)
        for (int x = MAX(tap_x - r, 0); x <= MIN(tap_x + r, W - 1); x++) {
            int d = (x - tap_x) * (x - tap_x) + (y - tap_y) * (y - tap_y);
            if (d > r * r || d < (r - 2) * (r - 2) || rings >= 400) continue;
            ring[rings].x = x; ring[rings].y = y; ring[rings++].c = px[y][x];
            px[y][x] = AMBER;
        }
}
static void RingOff(void) { while (rings) { rings--; px[ring[rings].y][ring[rings].x] = ring[rings].c; } }
