// How far away each shape is, for the 3D screen.
// The game sorts everything by distance before drawing it: 4096 places, one for
// every four units, with gauges and text in the first eight. The painted floor
// has no distance of its own, so it is worked out from the room's camera and the
// height that Aya stands at. Her feet and the floor under them then match.
#include "common.h"
#include "pe1/draw_state.h"
#include "pe1/field_actor.h"
#include "pe1/game_state.h"
#include "pe1/geom_state.h"
#include "pe1/player_entity.h"
#include "pe1/render_buffers.h"
#include "pe1/render_matrix_slot.h"
#include "pe1/render_packets.h"
#include "pe1/scene_dispatch.h"
#include "port_3ds.h"

volatile PortDepth g_depth = {.layer = -1};

static void Camera(void) {
    static float near_far;     // Aya's distance, followed slowly so that the room does not swim
    static int last_group, last_scene;
    const GteMatrix *m = g_ViewMatrixSlot.value;
    const FieldActor *aya = g_PlayerEntity;
    PortDepth d = {.layer = g_depth.layer};
    float h = (float)*g_GeomScroll.state.position.projectionDistance;
    if (m && aya && h > 0) {
        float p[3] = {aya->pos_x / 65536.0f, aya->pos_y / 65536.0f, aya->pos_z / 65536.0f}, v[3], n[3];
        for (int i = 0; i < 3; i++) v[i] = (m->m[i][0] * p[0] + m->m[i][1] * p[1] + m->m[i][2] * p[2]) / 4096.0f + m->t[i];
        // The direction "up" seen by the camera: the middle row of the turned-back matrix.
        for (int i = 0; i < 3; i++) {
            int j = (i + 1) % 3, k = (i + 2) % 3;
            n[i] = ((float)m->m[j][2] * m->m[k][0] - (float)m->m[k][2] * m->m[j][0]) / (4096.0f * 4096.0f);
        }
        float c = n[0] * v[0] + n[1] * v[1] + n[2] * v[2];
        if (v[2] > 32) {
            bool cut = last_group != g_GeomScroll.state.position.groupSelect || last_scene != (int)g_SceneDispatchToken;
            if (cut || near_far <= 0 || v[2] > near_far * 3 || v[2] * 3 < near_far) near_far = v[2];
            else near_far += (v[2] - near_far) * 0.03f;
            last_group = g_GeomScroll.state.position.groupSelect;
            last_scene = (int)g_SceneDispatchToken;
            d.aya = near_far;
            if (c > 1 || c < -1) { // 1 / distance of the floor seen at a dot = ix * x + iy * y + i0
                float ox = g_GeomScroll.state.position.screenOffsetX, oy = g_GeomScroll.state.position.screenOffsetY;
                d.ix = n[0] / (h * c);
                d.iy = n[1] / (h * c);
                d.i0 = n[2] / c - d.ix * ox - d.iy * oy;
            }
        }
    }
    g_depth = d;
}

void Port_ListStart(void) { g_depth.layer = -1; }
void Port_ListPlace(const void *entry) { // an empty packet: one of the 4096 places, or one of a menu's list
    for (int s = 0; s < 2; s++) {
        size_t at = (const char *)entry - (const char *)g_OtBufferTable[s];
        if (at < 4096 * sizeof(RenderNativeTag)) {
            int place = (int)(at / sizeof(RenderNativeTag));
            if (place == 4095 && Gpu3ds_GetEyes()) Camera();
            g_depth.layer = place;
            return;
        }
    }
    g_depth.layer = 0;
}
