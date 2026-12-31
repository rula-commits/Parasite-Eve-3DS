// The port's own optional features (its mods folder), cut down to the ones that
// have a switch on the touch screen. With every switch off, which is how it
// starts, the game plays as the original.
#include <stdio.h>
#include <string.h>
#include "pe_mod_host.h"
#include "pe_mod_menu.h"
#include "pe_pages.h"
#include "pe_inventory.h"
#include "pe_speed.h"
#include "pe_game.h"
#include "pe_hooks.h"
#include "pe_scene.h"
#include "pe1/game_state.h"
#include "pe1/scene_dispatch.h"
#include "ui/pe_ui.h"
#include "port_3ds.h"
#include "pe1/battle_saved_state.h"

#define FOLDER "sdmc:/parasite-eve/"

// ------------------------------------------------------------ which parts run
void pe_move_register(const char *);
void pe_encounters_register(const char *);
void pe_battle_frequency_register(const char *);
void pe_dialogue_skip_register(const char *);
void pe_scene_forward_register(const char *);
void pe_minimap_register(const char *);
void pe_minimap_shutdown(void);
void pe_hidden_sparkles_register(const char *);

static int Start(void) {
    static const char id[] = "pe_qol"; // the port's name for them: it is in the save files
    pe_move_register(id);
    pe_key_items_register(id);
    pe_key_menu_register(id);
    pe_bag_sort_register(id);
    pe_inventory_menu_register(id);
    pe_minimap_register(id);
    pe_encounters_register(id);
    pe_battle_frequency_register(id);
    pe_dialogue_skip_register(id);
    pe_scene_forward_register(id);
    pe_hidden_sparkles_register(id);
    Port_PlaceRegister(id);
    Port_CameraRegister(id);
    return 0;
}
static void End(void) {
    pe_minimap_shutdown();
    pe_inventory_menu_shutdown();
}
static const PeMod parts = {"pe_qol", "PE Enhancements: quality of life", PE_ENHANCEMENTS_VERSION, NULL, Start, End};
extern const PeMod pe_mod_pe_stacks, pe_mod_pe_quicksave;
const PeMod *const g_pe_mods[] = {&parts, &pe_mod_pe_stacks, &pe_mod_pe_quicksave, NULL};

// ------------------------------------------------------------ the switches
enum { X_RUN, X_SPEED, X_SKIP, X_SCENES, X_MAPS, X_SPARKLES, X_STACKS, X_KEYS, X_SORT, X_FIGHTS, X_COUNT };
static const char *const names[X_COUNT] = {"Always run", "Walk and run speed", "Skip talking", "Speed up scenes", "Sewer, Chrysler maps",
                                           "Hidden item sparkles", "Stacks up to 99", "Key items apart", "Keep the bag sorted", "Random fights"};
static bool changed;

static PeMenuRow *Row(const char *label) {
    for (int i = 0; i < pe_menu_row_count(); i++) {
        PeMenuRow *r = pe_menu_row(i);
        if (r && r->label && !strcmp(r->label, label)) return r;
    }
    return NULL;
}
static int Get(const char *label) {
    PeMenuRow *r = Row(label);
    return !r ? 0 : r->get ? r->get() : *r->value;
}
static void Set(const char *label, int v) {
    PeMenuRow *r = Row(label);
    if (!r) Port_Log("extras: \"%s\" is not in this version of the port", label);
    else if (r->set) r->set(v);
    else *r->value = v;
}
static int Next(int v, const int *steps, int n) {
    for (int i = 0; i < n; i++) if (steps[i] == v) return steps[(i + 1) % n];
    return steps[0];
}

int Port_ExtraCount(void) { return X_COUNT; }
const char *Port_ExtraName(int i) { return names[i]; }

const char *Port_ExtraValue(int i, bool *on) {
    static const char *const onoff[] = {"Off", "On"}, *const speed[] = {"Normal", "1.25x", "1.5x", "1.75x", "2x", "2.25x", "2.5x", "3x"},
                      *const skip[] = {"Off", "Hold Y", "Hold R", "Hold L"}, *const scenes[] = {"Off", "2x while skipping", "3x while skipping"},
                      *const fights[] = {"Normal", "Twice as many", "Four times as many", "At every chance"};
    int v = 0;
    const char *s;
    switch (i) {
    case X_RUN: s = onoff[v = Get("Always run") != 0]; break;
    case X_SPEED: s = speed[(v = Get("Run speed")) & 7]; break;
    case X_SKIP: s = skip[(v = Get("Hold to skip dialogue")) & 3]; break;
    case X_SCENES: s = scenes[v = Get("Fast-forward scenes") > 2 ? 2 : Get("Fast-forward scenes")]; break;
    case X_MAPS: s = onoff[v = Get("Minimap") != 0]; break;
    case X_SPARKLES: s = onoff[v = Get("Hidden Item Sparkles") != 0]; break;
    case X_STACKS: s = onoff[v = Get("Stacked items") != 0]; break;
    case X_KEYS: s = onoff[v = Get("Key item pocket") != 0]; break;
    case X_SORT: s = !Port_GameLoaded() ? "Load a game first" : onoff[v = Get("Bag sort") != 0]; break;
    default:
        v = Get("No random battles") ? 4 : Get("Battle frequency") & 3;
        s = v == 4 ? "None" : fights[v];
    }
    *on = v != 0;
    return s;
}

void Port_ExtraStep(int i) {
    static const int speeds[] = {0, 2, 3, 4, 6};
    int v;
    switch (i) {
    case X_RUN: Set("Always run", !Get("Always run")); break;
    case X_SPEED: Set("Run speed", v = Next(Get("Run speed"), speeds, 5)); Set("Walk speed", v); break;
    case X_SKIP:
        Set("Hold to skip dialogue", v = (Get("Hold to skip dialogue") + 1) & 3);
        if (!v) Set("Fast-forward scenes", 0); // it goes by the same button
        break;
    case X_SCENES:
        Set("Fast-forward scenes", v = (Get("Fast-forward scenes") + 1) % 3);
        if (v && !Get("Hold to skip dialogue")) Set("Hold to skip dialogue", 1);
        break;
    case X_MAPS: Set("Minimap", !Get("Minimap")); break;
    case X_SPARKLES: v = !Get("Hidden Item Sparkles"); Set("Hidden Item Sparkles", v); Set("Secret Entrance Shine", v); break;
    case X_STACKS: Set("Stacked items", !Get("Stacked items")); break;
    case X_KEYS: Set("Key item pocket", !Get("Key item pocket")); break;
    case X_SORT: if (Port_GameLoaded()) Set("Bag sort", !Get("Bag sort")); break;
    default: // "None" is a switch of its own, kept in the saved game
        v = Get("No random battles") ? 0 : (Get("Battle frequency") & 3) + 1;
        if (v == 4 && !Port_GameLoaded()) v = 0;
        Set("No random battles", v == 4);
        Set("Battle frequency", v == 4 ? 0 : v);
    }
    changed = true;
}
void Port_ExtrasSave(void) { // when the page closes, not at every tap
    if (!changed) return;
    changed = false;
#ifdef SHOWCASE
    return;
#endif
    pe_menu_save_settings();
    char line[120];
    int n = 0;
    bool on;
    for (int i = 0; i < X_COUNT && n < 100; i++) { Port_ExtraValue(i, &on); n += snprintf(line + n, sizeof line - n, "%d", on); }
    Port_Log("extras: %s", line);
}

// ------------------------------------------------------------ saving anywhere
// Each slot is a file with the game's own save in it, which starts 32 bytes in.
#define SLOTFILE FOLDER "quicksave_%d.pec"
bool Port_SlotInfo(int slot, char lines[2][40]) {
    char path[80];
    uint8_t b[32 + 0x100 + 0x40];
    snprintf(path, sizeof path, SLOTFILE, slot);
    snprintf(lines[0], 40, "Slot %d", slot + 1);
    snprintf(lines[1], 40, "Empty");
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    size_t n = fread(b, 1, sizeof b, f);
    fclose(f);
    if (n != sizeof b || memcmp(b, "PECP", 4)) return false;
    const uint8_t *s = b + 32 + 0x100, *aya = s + 0x20;
    unsigned t = s[8] | s[9] << 8 | s[10] << 16;
    snprintf(lines[0], 40, "Slot %d   %02u:%02u:%02u", slot + 1, t / 3600, t / 60 % 60, t % 60);
    snprintf(lines[1], 40, "Level %d   HP %d/%d", aya[10] + 1, aya[8] | aya[9] << 8, aya[6] | aya[7] << 8);
    return true;
}
static void Quick(int slot, const char *what) { // the port does it in the game's next frame
    PeMenuRow *r = Row(what);
    Set("Slot", slot);
    if (r && r->action) r->action();
}
// A story scene marks its progress when it starts, but a save does not hold the scene itself. Loaded later,
// the people in it are gone, and the story cannot go on. So a save waits for the end of the scene.
bool Port_CanSave(void) {
    return Port_GameLoaded() && pe_free_field() && !(g_FieldMoveLock & 1) && pe_scene_state() == PE_SCENE_NONE &&
           pe_dialogue_state() == PE_DIALOGUE_NONE && g_SceneDispatchCur == g_SceneDispatchToken;
}
static int save_slot = -1;
void Port_QuickSave(int slot) { save_slot = slot; }
static int SaveNow(void *ctx, void *user) { // in the same frame as the save, so that no scene starts in between
    (void)ctx; (void)user;
    if (save_slot < 0) return 0;
    int slot = save_slot;
    save_slot = -1;
    if (Port_CanSave()) { Quick(slot, "Save"); return 0; }
    Port_Log("slot %d: not saved, flags %08x %08x, held %x, talk %d", slot + 1, (unsigned)g_GameStateFlags, (unsigned)g_GameStateFlagsWord,
             (unsigned)g_FieldMoveLock, (int)pe_dialogue_state());
    pe_toast("Not saved: a scene is running. Try again when you can walk.");
    return 0;
}
void Port_QuickLoad(int slot) { Quick(slot, "Load"); }
// A save also holds which of Aya's bodies (coat or dress) and which moves were in memory. The moves go by the
// kind of weapon she holds, though the game's source calls that number the story day. From the title the game
// forgets both itself, and takes the kind from the save. A quick load inside the game must not believe the
// save: with the body of one and the moves of the other, she was torn apart. The kind is still needed until the
// room loads, so it is only forgotten there. Test 27 forgot it at once, and then wrote saves without it: for
// those it is taken from the weapon in the save.
int __real_Save_DeserializeTail(void);
int __real_Scene_SetStoryDay(s32 kind);
static bool other_moves;
int __wrap_Save_DeserializeTail(void) {
    int body = g_GameState.loaded_entity_bank, r = __real_Save_DeserializeTail();
    if (r) return r;
    int kind = g_AyaBattleState.action ? g_AyaBattleState.action->words[1] >> 16 & 0xFF : 0;
    if ((u32)g_GameState.pending_story_day - 1 >= 8) {
        Port_Log("the save has no moves, weapon kind %d", kind);
        g_GameState.pending_story_day = g_GameState.current_story_day = (s8)((u32)kind - 1 < 8 ? kind : 1);
    }
    Port_Log("body %d in memory, %d in the save: loaded again", body, g_GameState.loaded_entity_bank);
    g_GameState.loaded_entity_bank = 0;
    other_moves = true;
    return 0;
}
int __wrap_Scene_SetStoryDay(s32 kind) { // -1: from the title, "the one in the save"
    if (other_moves && kind != -1) g_GameState.pending_story_day = 0;
    other_moves = false;
    return __real_Scene_SetStoryDay(kind);
}

static void SpeedChanged(void) { Port_SetSpeed((int)pe_speed_wanted()); }

void Port_ExtrasStart(void) {
    void pe_mod_bind_native(void);
    FILE *f = fopen(FOLDER "pe_mods.ini", "r");
    bool first = !f;
    if (f) fclose(f);
    else if ((f = fopen(FOLDER "pe_mods.ini", "w"))) { fputs(PE_MENU_MANAGE "/All mods=1\n", f); fclose(f); }
    pe_mod_bind_native();
    pe_speed_bind(SpeedChanged, 3); // the most a New 3DS can keep up with
    PE_HOOK(PE_HOOK_INIT, (&(PeHookInit){1, FOLDER "options.txt"}));
    pe_hook_add(PE_HOOK_FRAME, SaveNow, NULL, PE_PRIORITY_NORMAL, "port");
    if (first) {
        static const char *const off[] = {"Always run", "Run speed", "Walk speed", "Combat speed", "Battle start speed", "Repeat interact",
            "Hold to skip dialogue", "Fast-forward scenes", "Minimap", "Hidden Item Sparkles", "Secret Entrance Shine", "Stacked items",
            "Hotkeys", "Key item pocket", "Inventory tips", "Battle frequency"};
        for (unsigned i = 0; i < sizeof off / sizeof *off; i++) Set(off[i], 0);
        changed = true;
    }
    Port_ExtrasSave();
    Port_Log("extras: %s, %d rows", pe_mod_active("pe_qol") && pe_mod_active("pe_stacks") ? "running" : "NOT running", pe_menu_row_count());
}

// ------------------------------------------------------------ the maps go to the touch screen
static const uint8_t *map_pixels;
static int map_w, map_h;
static uint32_t map_version;
int pe_ui_gpu_show_hud(const uint8_t *rgba, int w, int h, float aspect) {
    (void)aspect;
    map_pixels = rgba; map_w = w; map_h = h;
    map_version++;
    return 1;
}
int pe_ui_gpu_hud_visible(void) { return map_pixels != NULL; }
void pe_ui_gpu_hide_hud(void) { map_pixels = NULL; }
const uint8_t *Port_AreaMap(int *w, int *h, uint32_t *version) { *w = map_w; *h = map_h; *version = map_version; return map_pixels; }

void pe_toast(const char *text) {
    int slot, at = 0; // the port counts its slots from 0
    char own[40];
    if (sscanf(text, "Quick saved to slot %d", &slot) == 1) snprintf(own, sizeof own, "Saved in slot %d", slot + 1), text = own, Port_PlaceSaved(slot);
    else if (sscanf(text, "Quick loaded slot %d", &slot) == 1) snprintf(own, sizeof own, "Loaded slot %d", slot + 1), text = own, Port_PlaceLoaded(slot);
    else if (sscanf(text, "Slot %d is %n", &slot, &at) == 1 && at) snprintf(own, sizeof own, "Slot %d is %s", slot + 1, text + at), text = own;
    else if (strstr(text, "previous checkpoint was kept")) text = "Not saved: the SD card refused. The older save is still there.";
    else if (strstr(text, "can't be saved right now")) text = "You can't save at this moment.";
    Port_Log("message: %s", text);
    Port_TouchMessage(text);
}

// ------------------------------------------------------------ parts of the host that a 3DS has no use for
void pe_panel_install(void) {}
void pe_mod_panel_close(void) {}
void pe_preview_gpu_install(void) {}
void pe_debug_control_install(void) {}
void pe_debug_json_string(FILE *f, const char *text) { (void)f; (void)text; }
void pe_kit_pe1_publish(void) {}
void pe_tex_host_pe1_install(void) {}
void pe_tex_host_pe1_shutdown(void) {}
void pe_speed_label(unsigned speed) { (void)speed; }
const PeMod *const *pe_plugins_mods(const PeMod *const *builtin) { return builtin; }
void __wrap_pe_log(const char *tag, const char *fmt, ...) { (void)tag; (void)fmt; } // a line on the SD card each time
