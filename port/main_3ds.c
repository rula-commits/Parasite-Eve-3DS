#include <malloc.h>
// Starts Parasite Eve on the 3DS: finds the discs, then runs the game's own loop.
// main_loop.inc is cut out of the game's boot/main.c by the kit when it builds.
#include "common.h"
#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <psyz/audio.h>
#include <psyz/gpu.h>
#include <psyz/overlay_sdl3.h>
#include <psyz/system.h>
#include <psyz/video.h>
#include "pe1/boot.h"
#include "pe1/battle_runtime.h"
#include "pe1/boot_disc_check.h"
#include "pe1/boot_display.h"
#include "pe1/boot_services.h"
#include "pe1/asset_table.h"
#include "pe1/aya.h"
#include "pe1/cdrom.h"
#include "pe1/game_state_types.h"
#include "pe1/field_bg_load.h"
#include "pe1/game_state.h"
#include "pe1/game_timers.h"
#include "pe1/geom_state.h"
#include "pe1/pad_state.h"
#include "pe1/psyq_gpu.h"
#include "pe1/memcard.h"
#include "pe1/save.h"
#include "pe1/scene_dispatch.h"
#include "pe_hooks.h"
#include "pe1/render_tint.h"
#include "pe1/draw_state.h"
#include "port_3ds.h"

#define ROOT "sdmc:/parasite-eve"
void Port_ScreenStart(void);
void Port_WaitStart(void);
void Port_Finish(void);
void Port_TouchStart(void);
void Port_TouchStop(void);

static PeDisc images[2];
static void Stop(const char *why);

// Keyboard hooks of the desktop version: nothing to bind here.
PsyzOverlayEventCB_SDL3 Psyz_OverlayEvent_SDL3(PsyzOverlayEventCB_SDL3 cb) { (void)cb; return NULL; }
int Psyz_GetKeyboardBinding_SDL3(unsigned b) { (void)b; return 0; }
int Psyz_SetKeyboardBinding_SDL3(unsigned b, SDL_Scancode k) { (void)b; (void)k; return 0; }

static int CardPath(char *dst, const char *src, int cap) {
    if (strncmp(src, "bu", 2) || strlen(src) < 5 || src[4] != ':') return -1;
    const char *name = src[5] == '*' ? "" : src + 5;
    snprintf(dst, cap, ROOT "/memory-cards/%.4s", src);
    mkdir(dst, 0777);
    size_t n = strlen(dst);
    snprintf(dst + n, cap - n, "/%s", name);
    return 0;
}

static int FindDiscs(char paths[2][300]) {
    int n = 0;
    DIR *d = opendir(ROOT);
    if (!d) return 0;
    for (struct dirent *e; n < 2 && (e = readdir(d));) {
        size_t len = strlen(e->d_name);
        if (len > 4 && !strcasecmp(e->d_name + len - 4, ".cue"))
            snprintf(paths[n++], 300, ROOT "/%s", e->d_name);
    }
    closedir(d);
    return n;
}

static int MountDiscs(void) {
    char paths[2][300];
    int found = FindDiscs(paths);
    if (!found) {
        Stop("No discs found.\n\nCopy the .cue and .bin files of your\nUS discs to this SD card folder:\n\n  /parasite-eve/");
        return 0;
    }
    for (int i = 0; i < found; i++) {
        if (!pe_disc_open(&images[i], paths[i])) {
            Port_Log("%s: %s", paths[i], images[i].error);
            Stop("A disc file could not be read.\nSee /parasite-eve/log.txt");
            return 0;
        }
        setvbuf(images[i].stream, NULL, _IOFBF, 0x10000);
        CdRom_BindImage(&images[i], NULL);
        int status = Asset_OpenPeImage();
        unsigned id = g_PeImageMountFlags;
        Port_Log("%s: status %d, disc %u", paths[i], status, id);
        if (status || (id != 1 && id != 2) || g_CdImageVolumes[id - 1]) {
            Stop("This is not a Parasite Eve disc,\nor the same disc is there twice.");
            return 0;
        }
        g_CdImageVolumes[id - 1] = &images[i];
    }
    CdRom_BindImage(g_CdImageVolumes[0] ? g_CdImageVolumes[0] : g_CdImageVolumes[1], NULL);
    return 1;
}

static void RunGame(void) {
    int mode = 0;
    u32 token;
    Pe1GameState *state;
#include "main_loop.inc"
shutdown:
    return;
}

static void Stop(const char *why) {
    Port_TouchStop();
    Port_Log("stopped: %s", why);
    printf("\x1b[2J\x1b[2;1H%s\n\nPress START to leave.\n", why);
    Port_WaitStart();
}

#ifdef TOUCH_TEST
#include "touchtest_3ds.inc"
#endif

// Starts the game's systems without discs for ten seconds (boot-test.txt).
static void BootTest(void) {
    Port_Log("boot test");
    g_BootHostActive = 1;
    Boot_InitSystem();
    for (int i = 0; i < 300; i++) {
        RECT r = {0, 0, 320, 240};
        ClearImage(&r, i, 64, 128);
        DrawSync(0);
        VSync(2);
    }
#ifdef TOUCH_TEST
    extern void Boot_SyncShutdown(void), Boot_InitGameState(void), Boot_InitSubsystems(void), Boot_Shutdown(void);
    for (int n = 0; n < 5; n++) { // what the Title screen button makes the game do, without the disc reads
        Port_Log("restart %d: sound", n);
        Boot_SyncShutdown();
        Port_Log("restart %d: state", n);
        Boot_InitGameState();
        Boot_InitSubsystems();
        int before = g_port.audio_blocks, blanks = VSync(-1);
        for (int i = 0; i < 40; i++) VSync(2);
        Port_Log("restart %d: %d sound blocks, %d blanks, %lu KB free, %lu KB graphics free", n, (int)g_port.audio_blocks - before,
                 VSync(-1) - blanks, (unsigned long)(mallinfo().fordblks / 1024), (unsigned long)(linearSpaceFree() / 1024));
        Boot_Shutdown();
    }
    Boot_SyncShutdown(); Boot_InitGameState(); Boot_InitSubsystems();
    Port_TouchStart();
    TouchTest();
#endif
    Port_Log("boot test done, %d blanks, %d interrupts", VSync(-1), (int)g_BootHostVBlankCount);
}

void Port_GameState(char *out, int n) {
    snprintf(out, n, "scene %08x -> %08x, frame %u, flags %08x %08x, movie %d, fade %02x %d/%d", (unsigned)g_SceneDispatchCur,
             (unsigned)g_SceneDispatchToken, (unsigned)g_GlobalFrameCounter[0], (unsigned)g_GameStateFlags,
             (unsigned)g_GameState.flags, (int)g_GameState.scene_audio.tracks.movie_index, g_ScreenTint.fadeMode,
             g_ScreenTint.frame, g_ScreenTint.duration);
}

// The game gives up here when a script or an effect fails (linked in place of abort).
void __wrap_abort(void) {
    Port_CrashReport("the game gave up (abort)", NULL);
    Port_FinishOk();
    Stop("The game stopped because of an error.\nPlease send these files from\n/parasite-eve/ on the SD card:\n\n  crash.txt  messages.txt  log.txt");
    exit(1);
}

bool Port_WholeDots(void) { // make this file to see the characters as the PlayStation drew them
    static int found = -1;
    if (found < 0) {
        FILE *f = fopen(ROOT "/whole-dots.txt", "r");
        found = f != NULL;
        if (f) fclose(f);
    }
    return found;
}

static void AtExit(void) { Port_Finish(); }

int main(void) {
    Port_ScreenStart();
    mkdir(ROOT, 0777);
    mkdir(ROOT "/memory-cards", 0777);
    Port_LogStart(ROOT "/log.txt");
    Port_RecoverFiles(ROOT);
    Port_RecoverFiles(ROOT "/memory-cards/bu00");
    Port_RecoverFiles(ROOT "/memory-cards/bu10");
    Port_Log(PORT_NAME);
    atexit(AtExit);
    Psyz_AdjustPathCB(CardPath);
    FILE *f = fopen(ROOT "/boot-test.txt", "r");
    if (f) { fclose(f); BootTest(); Port_FinishOk(); return 0; }
    if (!MountDiscs()) { Port_FinishOk(); return 0; }
    f = fopen(ROOT "/show-intro.txt", "r"); // make this file to see the opening movie
    if (f) fclose(f); else g_BootSkipIntro = 1;
    g_BootHostActive = 1;
    Boot_InitSystem();
    if (*Psyz_VideoInitError()) { Stop(Psyz_VideoInitError()); return 0; }
    Port_TouchStart();
    Port_LoadOptions();
    Port_ExtrasStart();
    if (Port_WholeDots()) { Port_FineOff(true); Port_Log("characters on whole dots"); }
    Port_Log("game start");
    RunGame();
    // From story step 600 on, the game reads the other disc. Without it, the loop above ends.
    int need = g_PlayTimeFrameCounter < 600 ? 1 : 2;
    if (!g_CdImageVolumes[need - 1]) {
        Port_Log("disc %d is needed, and not there", need);
        Port_FinishOk();
        Stop(need == 2 ? "The story continues on disc 2.\n\nCopy the .cue and .bin files of disc 2\nto this SD card folder, next to disc 1:\n\n  /parasite-eve/\n\nThen load your last save. Keep both\ndiscs there: the game switches them."
                       : "This part of the story is on disc 1.\n\nCopy the .cue and .bin files of disc 1\nto this SD card folder:\n\n  /parasite-eve/\n\nKeep both discs there: the game switches\nthem by itself.");
        return 0;
    }
    Port_Log("the game loop ended");
    Port_CrashReport("the game loop ended", NULL);
    Port_FinishOk();
    Stop("The game stopped by itself.\nPlease send these files from\n/parasite-eve/ on the SD card:\n\n  crash.txt  messages.txt  log.txt");
    return 0;
}
