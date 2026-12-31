// Where Aya stands. The port's quick save keeps what the game's own save keeps:
// everything but her place in the room, so a load put her back at its door. Each
// slot has a small file of its own with that place, tied to the save it goes with.
#include <stdio.h>
#include <string.h>
#include "pe_game.h"
#include "pe_mod_host.h"
#include "pe1/battle.h"
#include "pe1/field_actor.h"
#include "pe1/field_collision.h"
#include "pe1/game_state.h"
#include "pe1/geom_state.h"
#include "pe1/render_camera.h"
#include "pe1/scene_dispatch.h"
#include "port_3ds.h"

extern FieldActor *g_PlayerEntity;

typedef struct {
    char magic[4];
    uint32_t save;  // checksum in the save's own header
    uint32_t room;
    int32_t x, y, z;
    int16_t turn;
    uint16_t digital, analog; // which way "up" is in this view
    uint8_t view, unused;
} Place;

static Place to;
static bool waiting, started;
static int steady, age, placed, refused, from_title = -1; // from_title: the slot, for one more try
static int last_x, last_z, door_x, door_z;
#define TITLE 0xA9400048u

static bool SaveSum(int slot, uint32_t *sum) {
    char path[80];
    uint8_t b[32];
    snprintf(path, sizeof path, "sdmc:/parasite-eve/quicksave_%d.pec", slot);
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    size_t n = fread(b, 1, sizeof b, f);
    fclose(f);
    memcpy(sum, b + 20, 4);
    return n == sizeof b;
}
static void Path(char *out, size_t size, int slot) { snprintf(out, size, "sdmc:/parasite-eve/quicksave_%d.pos", slot); }

void Port_PlaceSaved(int slot) {
    Place p = {.magic = "PLC1"};
    char path[80];
    Path(path, sizeof path, slot);
    remove(path); // the old place never goes with the new save
    if (!g_PlayerEntity || !SaveSum(slot, &p.save)) return;
    const GeomScrollCoordinates *c = &g_GeomScroll.state.position;
    p.room = (uint32_t)g_SceneDispatchToken;
    p.x = g_PlayerEntity->pos_x; p.y = g_PlayerEntity->pos_y; p.z = g_PlayerEntity->pos_z;
    p.turn = g_PlayerEntity->rot_y;
    p.view = c->groupSelect; p.digital = c->baseAngleDigital; p.analog = c->baseAngleAnalog;
    bool ok = false;
    if (pe_free_field()) { // in a fight or a scene she may stand where she could not walk
        FILE *f = fopen(path, "wb");
        ok = f && fwrite(&p, sizeof p, 1, f) == 1;
        if (f && fclose(f)) ok = false;
        if (!ok) remove(path);
    }
    Port_Log("slot %d: save %08lx, room %08lx, at %ld,%ld view %d, place %s", slot + 1, (unsigned long)p.save, (unsigned long)p.room,
             (long)(p.x >> 16), (long)(p.z >> 16), p.view, ok ? "kept" : "not kept");
}

void Port_PlaceLoaded(int slot) {
    char path[80];
    uint32_t sum = 0;
    bool there = false;
    Path(path, sizeof path, slot);
    FILE *f = fopen(path, "rb");
    if (f) {
        there = fread(&to, sizeof to, 1, f) == 1;
        fclose(f);
    }
    SaveSum(slot, &sum);
    waiting = there && !memcmp(to.magic, "PLC1", 4) && to.save == sum && to.room == (uint32_t)g_SceneDispatchToken;
    started = false;
    steady = age = placed = refused = 0;
    from_title = waiting && (uint32_t)g_SceneDispatchCur == TITLE ? slot : -1;
    Port_Log("slot %d: loading save %08lx, room %08lx, %s", slot + 1, (unsigned long)sum, (unsigned long)g_SceneDispatchToken,
             waiting ? "with her place" : "no place for it");
}

static int SceneStart(void *ctx, void *user) {
    (void)ctx; (void)user;
    if (!waiting) return 0;
    if (to.room == (uint32_t)g_SceneDispatchToken && !started) started = true;
    else waiting = false; // she went elsewhere
    return 0;
}

// The game puts her down like this itself after the crane in room 273.
static bool Put(void) {
    FieldActor *a = g_PlayerEntity;
    int x = a->pos_x, y = a->pos_y, z = a->pos_z;
    void *face = a->collision_face, *mirror = a->collision_face_mirror;
    a->pos_x = to.x; a->pos_y = to.y; a->pos_z = to.z;
    a->collision_face = NULL;
    Entity_FindFloor((struct BattleEntity *)a);
    if (!a->collision_face) { // not on this room's floor
        a->pos_x = x; a->pos_y = y; a->pos_z = z;
        a->collision_face = face; a->collision_face_mirror = mirror;
        Port_Log("her place is not on the floor here: left at the door");
        return false;
    }
    a->rot_y = to.turn;
    a->base_x = a->pos_x; a->base_y = a->pos_y; a->base_z = a->pos_z;
    a->motion_x = a->motion_y = a->motion_z = 0;
    a->accel_x = a->accel_y = a->accel_z = 0;
    GeomScrollCoordinates *c = &g_GeomScroll.state.position;
    if (c->groupSelect != to.view && g_GeomState) {
        Port_Log("view %d to %d", c->groupSelect, to.view);
        Render_LoadGeomState(to.view);
        c->baseAngleDigital = to.digital;
        c->baseAngleAnalog = to.analog;
    }
    g_GeomScroll.state.flags |= 0x80; // the picture jumps to her
    Port_Log("put back at %ld,%ld, frame %d", (long)(to.x >> 16), (long)(to.z >> 16), age);
    return true;
}
static bool Near(int x, int z, int x2, int z2, int units) {
    int dx = (x >> 16) - (x2 >> 16), dz = (z >> 16) - (z2 >> 16);
    return dx * dx + dz * dz <= units * units;
}

// After the title a room fades in, and its script may place her late or twice.
// So for a while after a load, a jump no walk could make is undone.
static int Frame(void *ctx, void *user) {
    FieldActor *a = g_PlayerEntity;
    (void)ctx; (void)user;
    if (!waiting || !started) return 0;
    if (++age > 600 || (g_GameStateFlags & 2)) { // 20 seconds, or a fight
        if (!placed) Port_Log("her place was not used: frame %d, flags %08x %08x", age, (unsigned)g_GameStateFlags, (unsigned)g_GameStateFlagsWord);
        waiting = false;
        return 0;
    }
    steady = pe_free_field() && a ? steady + 1 : 0;
    if (!a) return 0;
    if (placed) {
        bool jumped = !Near(a->pos_x, a->pos_z, last_x, last_z, 160);
        last_x = a->pos_x; last_z = a->pos_z;
        if (jumped && (age < 150 || Near(a->pos_x, a->pos_z, door_x, door_z, 4))) {
            Port_Log("the room moved her to %d,%d, frame %d", a->pos_x >> 16, a->pos_z >> 16, age);
            if (placed > 0 && placed < 5) placed = -placed; // again, once she is free
        }
    }
    if (placed > 0 || steady < 3) return 0; // the room's script places her first
    door_x = a->pos_x; door_z = a->pos_z;
    if (Put()) {
        placed = 1 - placed;
        last_x = a->pos_x; last_z = a->pos_z;
    } else if (++refused < 3) steady = -30;
    else {
        waiting = false;
        if (from_title >= 0) { // the same load once more, by the way that works from a room
            Port_Log("loading slot %d again from here", from_title + 1);
            Port_QuickLoad(from_title);
        }
    }
    return 0;
}

void Port_PlaceRegister(const char *id) {
    pe_hook_add(PE_HOOK_SCENE_START, SceneStart, NULL, PE_PRIORITY_NORMAL, id);
    pe_hook_add(PE_HOOK_FRAME, Frame, NULL, PE_PRIORITY_EARLY, id);
}
