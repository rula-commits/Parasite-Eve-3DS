// Steadier characters. The PlayStation puts every corner of a model on a whole
// dot, so models wobble as they move. Here the exact place is worked out once
// more, and its sixteenths of a dot travel in bits of the packet that the
// graphics chip of the PlayStation ignores: a corner is 11 bits in a field of 16,
// and the other five repeat its sign. Where they do not, they hold a fraction.
// gpu_3ds.c reads it. The game's own numbers, and what it hides, stay the same.
#include "common.h"
#include <math.h>
#include "pe1/field_actor.h"
#include "pe1/gte.h"
#include "pe1/render_object.h"
#include "pe1/render_shadow.h"
#include "port_3ds.h"

extern u32 g_EntityRenderScratch[9];
static struct { u32 whole, exact; } corner[65536];
static bool off, in_shadow;
static float part[3]; // what the game cuts off an actor's place: less than one unit

void Port_FineOff(bool o) { off = o; }

static u32 Half(float v) { // the PlayStation cuts off, which puts things half a dot to the left and up
    int n = (int)floorf(v * 16 - 7.5f), i = (n + 8) >> 4;
    return (u32)(i & 0x7FF) | (u32)((i & 0x400 ? 31 : 0) ^ (n - i * 16 + 16)) << 11;
}
static u32 Exact(float x, float y, u32 whole) {
    float dx = x - (s16)whole, dy = y - (s16)(whole >> 16);
    if (!(dx > -3 && dx < 4 && dy > -3 && dy < 4) || fabsf(x) > 1020 || fabsf(y) > 1020) return whole; // the game's was cut short: keep it
    return Half(x) | Half(y) << 16;
}

// The rest of an actor's place. A weapon and other attached things go by who carries them.
void Port_FinePart(const RenderObjectEntity *o, float out[3]) {
    out[0] = out[1] = out[2] = 0;
    if (o->animation_state == 5) return; // a reflection
    const RenderObjectEntity *source = o->animation_state && o->animation_source ? o->animation_source : o;
    for (const FieldActor *a = g_FieldActorListHead; a; a = a->next) {
        if (&a->render_object != source) continue;
        if (a->flags & 0x10040) return;
        out[0] = (a->pos_x & 0xFFFF) / 65536.0f;
        out[1] = (a->pos_y & 0xFFFF) / 65536.0f;
        out[2] = (a->pos_z & 0xFFFF) / 65536.0f;
        return;
    }
}

void __real_Render_TransformMorphVertices(RenderObjectEntity *, u32 *);
void __wrap_Render_TransformMorphVertices(RenderObjectEntity *o, u32 *view) {
    __real_Render_TransformMorphVertices(o, view);
    if (off) return;
    const GteMatrix *m = (const GteMatrix *)view;
    float h = (float)(u16)Psyz_GteCtrlRead(26), ox = (s32)Psyz_GteCtrlRead(24) / 65536.0f, oy = (s32)Psyz_GteCtrlRead(25) / 65536.0f, rest[3];
    Port_FinePart(o, rest);
    for (int i = 0; i < o->header->part_count; i++) {
        const RenderObjectPart *p = &o->parts[i];
        const RenderMatrix *b = &o->matrices[i];
        if (p->visible != 1) continue;
        float r[3][3], t[3];
        for (int j = 0; j < 3; j++) {
            t[j] = m->t[j] + (m->m[j][0] * (b->translation[0] + rest[0]) + m->m[j][1] * (b->translation[1] + rest[1]) + m->m[j][2] * (b->translation[2] + rest[2])) / 4096.0f;
            for (int k = 0; k < 3; k++)
                r[j][k] = ((float)m->m[j][0] * b->rotation[0][k] + (float)m->m[j][1] * b->rotation[1][k] + (float)m->m[j][2] * b->rotation[2][k]) / (4096.0f * 4096.0f);
        }
        const RenderVec3s *v = &o->vertices[p->vertex_start];
        for (int j = 0, at = p->vertex_start; j < p->vertex_count && at < 65536; j++, at++, v++) {
            u32 whole = D_800B1644[at], exact = whole;
            float z = r[2][0] * v->x + r[2][1] * v->y + r[2][2] * v->z + t[2];
            if (z * 2 > h && z > 8) {
                float s = h / z;
                exact = Exact(ox + s * (r[0][0] * v->x + r[0][1] * v->y + r[0][2] * v->z + t[0]),
                              oy + s * (r[1][0] * v->x + r[1][1] * v->y + r[1][2] * v->z + t[1]), whole);
            }
            corner[at].whole = whole;
            corner[at].exact = exact;
        }
    }
}

// The game calls this for every corner that it has put into a packet.
void __real_Psyz_GteCopyPgxpSxy(const void *, const void *, unsigned);
void __wrap_Psyz_GteCopyPgxpSxy(const void *from, const void *to, unsigned xy) {
    u32 at = (u32)((const u32 *)from - &D_800B1644[0]);
    if (off || at >= 65536 || corner[at].whole != xy) return;
    *(u32 *)to = corner[at].exact;
}

int __real_Render_DrawActorShadow(RenderShadowActor *);
int __wrap_Render_DrawActorShadow(RenderShadowActor *a) {
    in_shadow = !off;
    if (in_shadow) Port_FinePart(&a->render_object, part);
    int r = __real_Render_DrawActorShadow(a);
    in_shadow = false;
    return r;
}
long __real_RotTransPers(const GteShortVector *, int *, int *, int *);
long __wrap_RotTransPers(const GteShortVector *v, int *xy, int *p, int *flag) {
    long r = __real_RotTransPers(v, xy, p, flag);
    if (!in_shadow) return r;
    u32 c[5];
    for (int i = 0; i < 5; i++) c[i] = Psyz_GteCtrlRead(i);
    const s16 m[9] = {(s16)c[0], (s16)(c[0] >> 16), (s16)c[1], (s16)(c[1] >> 16), (s16)c[2], (s16)(c[2] >> 16), (s16)c[3], (s16)(c[3] >> 16), (s16)c[4]};
    const GteMatrix *view = (const GteMatrix *)g_EntityRenderScratch;
    float e[3];
    for (int i = 0; i < 3; i++)
        e[i] = (s32)Psyz_GteCtrlRead(5 + i) + (m[i * 3] * v->x + m[i * 3 + 1] * v->y + m[i * 3 + 2] * v->z +
                view->m[i][0] * part[0] + view->m[i][1] * part[1] + view->m[i][2] * part[2]) / 4096.0f;
    float h = (float)(u16)Psyz_GteCtrlRead(26);
    if (e[2] * 2 > h && e[2] > 8)
        *xy = (int)Exact((s32)Psyz_GteCtrlRead(24) / 65536.0f + h * e[0] / e[2], (s32)Psyz_GteCtrlRead(25) / 65536.0f + h * e[1] / e[2], (u32)*xy);
    return r;
}
