// PS1 graphics chip on the 3DS's PICA200, for PsyZ.
//
// The 1024x512 PS1 video memory exists twice: a CPU copy (`vram`, uploads and
// texture source) and a picture in the graphics chip's memory (`target`, where
// primitives are drawn). A 64x32 grid remembers which copy is current, so
// copies between them only happen when a game reads back what it drew.
//
// Primitives are only recorded here. Gpu3ds_Submit hands them over in one go,
// so the graphics chip draws the last picture while the game prepares the next.
//
// Sharp mode draws everything at twice the size both ways and shrinks it to the
// screen, which smooths edges. For 60 pictures a second, the same list is drawn
// once more into `mid_tex`, with each known shape halfway to its new place.
#include <3ds.h>
#include <citro3d.h>
#include <malloc.h>
#include <stdlib.h>
#include <string.h>
#include <psyz.h>
#include <libgpu.h>
#include "draw.h"
#include "port_3ds.h"
#include "ps1_shbin.h"
#include <stdio.h>

#define VW 1024
#define VH 512
#define GRID_X 16 // 64-pixel columns
#define GRID_Y 16 // 32-pixel rows
#define MAX_VERTS 49152
#define MAX_BATCHES 3072
#define TW 1024 // size of the chip's copy: 1024x512 plain, 512x512 doubled in sharp mode
#define TH 1024
#define MAX_TEX 224
#define HASH 1024
#define STAGES 6
#define SUB 16 // positions and texture coordinates are in 1/16 units

typedef struct { s16 x, y, u, v; u8 r, g, b, a; } Vtx;

enum { B_OPAQUE, B_HALF, B_ADD, B_SUB, B_QUARTER, B_RAW };
enum { V_PLAIN, V_CUT_OPAQUE, V_CUT_BLEND };

typedef struct {
    C3D_Tex* tex; // NULL: plain colour
    s16 x0, y0, x1, y1;
    u32 first, count;
    u8 blend;
    u16 tw, th, ox, oy; // the texture's size and place, in the game's dots
    u8 hd; // 1: an HD texture, 2: one that is taken dot by dot
} Batch;

typedef struct {
    C3D_Tex tex;
    u64 cells;      // 32x32 cells already decoded
    u32 key, twin;
    u32 last_frame; // submit number that last used it
    s16 next;       // hash chain
    u8 depth;
    bool live, has_mem;
    u16 hd;
    u8 hd_state; // hd: 1 + its place among the HD textures; 1: looked for already
    u32 changed;    // submit number of its last change
    u8 fast;        // 1 + its place in video memory, 0: none
    float busy;     // dots drawn with it a picture, lately
    u8 stp;         // palette holds 1: opaque colours, 2: see-through colours
    bool stp_known;
    u8 art;         // menu labels and numbers: 0 not looked at yet, 1 none, else 2 + a bit for each area
    u8 letters;     // the game's Latin letters: 0 not looked at yet, 1 no, 2 yes
} TexEntry;

typedef struct { C3D_Tex tex; u32 last_frame; bool has_mem; } Stage;

volatile PortStats g_port;
const char* volatile g_where = "starting";

static u16 vram[VH][VW] __attribute__((aligned(16)));
static u8 cpu_ok[GRID_Y][GRID_X], gpu_ok[GRID_Y][GRID_X];

static bool ready;
static C3D_Tex vram_tex, mid_tex, eye_tex; // eye: the first 512x512 dots as the right eye sees them
static C3D_RenderTarget *vram_target, *mid_target, *eye_target, *top_target, *top_right_target, *top_wide_target;
static bool eyes;
static float eye_strength;
static bool rocking; // both eyes get the moving view
static bool eye_ok[16]; // rows of 32 lines in which eye_tex is up to date
static u32 eye_begun;   // the picture whose drawing has started there
static DVLB_s* dvlb;
static shaderProgram_s program;
static int u_rowx, u_rowy, u_uvs;
static u32* scratch;
static u16* readback; // linear copy of the target, in the chip's tiled order

static Vtx *vbuf[2], *mbuf[2], *qbuf; // shapes, the same halfway, picture corners
static int vcur;
static u32 nverts, nbatches;
static Batch batch_lists[2][MAX_BATCHES];
#define cur_batches (batch_lists[vcur])
static u32 frame_no = 2; // work recorded now carries this number
static u32 gpu_done;     // every submit up to this number has finished
#define NONE 0xFFFFFFFFu
static u32 held = NONE;  // submit whose textures the halfway picture still needs
static bool mid_ready, mid_sent; // halfway picture: can be drawn, being drawn
static int mid_buf;
static u32 mid_batches;
static float draw_ms;    // chip time of the last whole picture

static TexEntry entries[MAX_TEX];
static s16 hash_head[HASH];
// The busiest textures have a copy in the chip's own memory, which it reads two to
// three times as fast (measured by the CitroGX project). There is room for few.
#define FAST 6
typedef struct { C3D_Tex tex; TexEntry* of; u32 last_frame; bool stale; } Fast;
static Fast fast[FAST];
static int fasts = -1; // -1: not asked for yet
static Stage stages[STAGES];

static int sx = 1; // 2: sharp mode, the game's picture drawn at 640x448

// drawing state
static u16 cur_tpage;
static u32 twin; // and_x | and_y<<8 | or_x<<16 | or_y<<24
#define TWIN_NONE 0x0000FFFFu
static int ofs_x, ofs_y;
static int ax0, ay0, ax1 = VW - 1, ay1 = VH - 1;
static bool area_ready; // the area is current on the chip and marked as drawn
static unsigned grid_src = 1, grid_dst = 1;

// display state
static bool disp_on = true, disp_rgb24, disp_double;
static int disp_x, disp_y, disp_w = 320, disp_vert = 240;
static bool dirty = true;

static u8 morton[8][8];

static inline u16 ToPica(u16 c, u16 a) {
    return (u16)(((c & 0x1F) << 11) | ((c & 0x3E0) << 1) | ((c >> 9) & 0x3E) | a);
}
static inline u16 FromPica(u16 c) {
    // Drawn pixels read back with the mask bit clear, as most PS1 drawing leaves it.
    return (u16)((c >> 11) | ((c >> 1) & 0x3E0) | ((c & 0x3E) << 9));
}
static inline int Min(int a, int b) { return a < b ? a : b; }
static inline int Max(int a, int b) { return a > b ? a : b; }
static u64 Us(u64 ticks) { return ticks * 1000 / CPU_TICKS_PER_MSEC; }

// ---------------------------------------------------------------- set-up

bool Gpu3ds_Init(void) {
    if (ready) return true;
    if (!C3D_Init(0x300000)) return false; // room for MAX_BATCHES groups
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 8; x++)
            morton[y][x] = (u8)((x & 1) | (y & 1) << 1 | (x & 2) << 1 | (y & 2) << 2 |
                                (x & 4) << 2 | (y & 4) << 3);
    if (!C3D_TexInitVRAM(&vram_tex, TW, TH, GPU_RGBA5551)) return false;
    C3D_TexSetFilter(&vram_tex, GPU_NEAREST, GPU_NEAREST);
    vram_target = C3D_RenderTargetCreateFromTex(&vram_tex, GPU_TEXFACE_2D, 0, -1);
    if (C3D_TexInitVRAM(&mid_tex, 1024, 512, GPU_RGBA5551)) {
        C3D_TexSetFilter(&mid_tex, GPU_LINEAR, GPU_LINEAR);
        mid_target = C3D_RenderTargetCreateFromTex(&mid_tex, GPU_TEXFACE_2D, 0, -1);
    }
    top_target = C3D_RenderTargetCreate(240, 400, GPU_RB_RGBA8, -1);
    top_wide_target = C3D_RenderTargetCreate(240, 800, GPU_RB_RGBA8, -1);
    top_right_target = C3D_RenderTargetCreate(240, 400, GPU_RB_RGBA8, -1);
    if (top_right_target && C3D_TexInitVRAM(&eye_tex, 512, 512, GPU_RGBA5551)) {
        C3D_TexSetFilter(&eye_tex, GPU_LINEAR, GPU_LINEAR);
        eye_target = C3D_RenderTargetCreateFromTex(&eye_tex, GPU_TEXFACE_2D, 0, -1);
    }
    if (!vram_target || !top_target || !top_wide_target) return false;
    readback = linearAlloc(TW * TH * 2);
    if (mid_target)
        for (int i = 0; i < 2; i++) mbuf[i] = linearAlloc((MAX_VERTS + 24) * sizeof(Vtx));
    qbuf = linearAlloc(32 * sizeof(Vtx));
    vbuf[0] = linearAlloc((MAX_VERTS + 24) * sizeof(Vtx));
    vbuf[1] = linearAlloc((MAX_VERTS + 24) * sizeof(Vtx));
    scratch = linearAlloc(128);
    for (int i = 0; i < STAGES; i++) { // taken now, before textures fill the memory
        if (!C3D_TexInit(&stages[i].tex, 512, 256, GPU_RGBA5551)) return false;
        C3D_TexSetFilter(&stages[i].tex, GPU_NEAREST, GPU_NEAREST);
        stages[i].has_mem = true;
    }
    if (!scratch || !readback || !qbuf || !vbuf[0] || !vbuf[1]) return false;

    dvlb = DVLB_ParseFile((u32*)ps1_shbin, ps1_shbin_size);
    shaderProgramInit(&program);
    shaderProgramSetVsh(&program, &dvlb->DVLE[0]);
    u_rowx = shaderInstanceGetUniformLocation(program.vertexShader, "rowx");
    u_rowy = shaderInstanceGetUniformLocation(program.vertexShader, "rowy");
    u_uvs = shaderInstanceGetUniformLocation(program.vertexShader, "uvs");

    memset(hash_head, -1, sizeof hash_head);
    memset(cpu_ok, 1, sizeof cpu_ok);
    memset(gpu_ok, 0, sizeof gpu_ok);
    twin = TWIN_NONE;
    C3D_RenderTargetSetOutput(
        top_target, GFX_TOP, GFX_LEFT,
        GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGBA8) | GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB565));
    // Start black, not with what the last program left there.
    C3D_SyncMemoryFill(vram_tex.data, 0, (u32*)((u8*)vram_tex.data + TW * TH * 2), BIT(0) | GX_FILL_16BIT_DEPTH, NULL, 0, NULL, 0);
    ready = true;
    return true;
}

void Gpu3ds_Exit(void) {
    if (!ready) return;
    Gpu3ds_Submit(false);
    ready = false;
    C3D_Fini();
}

// ---------------------------------------------------------------- batches

static bool interp_on;
static s16 move_x[6], move_y[6]; // from a shape's place to halfway from the last picture
static bool moving;

static u16 pick[4]; // what the texture for the next shape covers of its page: size and place
static u8 pick_hd;
static bool flat_shape; // a rectangle in the sharp picture: one dot of an HD texture for each dot of the screen
static void Record(C3D_Tex* tex, int tw, int th, int blend, int x0, int y0, int x1, int y1,
                   const Vtx* v, int n) {
    if (nverts + n > MAX_VERTS || nbatches >= MAX_BATCHES - 1) Gpu3ds_Submit(false);
    Batch* b = nbatches ? &cur_batches[nbatches - 1] : NULL;
    if (!b || b->tex != tex || b->blend != blend || b->hd != (tex ? pick_hd : 0) || b->x0 != x0 || b->y0 != y0 || b->x1 != x1 ||
        b->y1 != y1) {
        b = &cur_batches[nbatches++];
        *b = (Batch){tex, (s16)x0, (s16)y0, (s16)x1, (s16)y1, nverts, 0, (u8)blend, (u16)tw, (u16)th, tex ? pick[2] : 0, tex ? pick[3] : 0, tex ? pick_hd : 0};
    }
    memcpy(&vbuf[vcur][nverts], v, n * sizeof(Vtx));
    if (interp_on) {
        Vtx* m = &mbuf[vcur][nverts];
        memcpy(m, v, n * sizeof(Vtx));
        if (moving)
            for (int i = 0; i < n; i++) m[i].x += move_x[i], m[i].y += move_y[i];
    }
    nverts += n;
    b->count += n;
}

static void Quad(Vtx q[6], int x0, int y0, int x1, int y1, int u0, int v0, int u1, int v1,
                 u8 r, u8 g, u8 b) {
    Vtx a = {(s16)(x0 * SUB), (s16)(y0 * SUB), (s16)(u0 * SUB), (s16)(v0 * SUB), r, g, b, 128};
    Vtx c = {(s16)(x1 * SUB), (s16)(y1 * SUB), (s16)(u1 * SUB), (s16)(v1 * SUB), r, g, b, 128};
    // x1*16 and y1*16 stay below 32768 up to 2047, and VRAM ends at 1024.
    q[0] = a;
    q[1] = a; q[1].x = c.x; q[1].u = c.u;
    q[2] = a; q[2].y = c.y; q[2].v = c.v;
    q[3] = q[1];
    q[4] = c;
    q[5] = q[2];
}

// Waits until the chip has finished everything handed over so far.
// ---------------------------------------------------------------- waiting for the chip
typedef struct { const Batch* list; const Vtx* verts; u32 n, nv; int top, lines, cols, target_h, scale; } LastList;
static LastList last_list; // what the chip was given last
void gxCmdQueueInterrupt(GSPGPU_Event irq); // libctru's own: "a job of the queue has ended"

static void ChipReport(void) { // everything needed to repeat the drawing elsewhere
    static const u32 regs[] = {0x40001C, 0x40002C, 0x400034, 0x400C18, 0x4018E0, 0x4018E8, 0x4018F0};
    char line[160];
    int at = 0;
    for (int i = 0; i < 7; i++) {
        u32 v = 0xDEADBEEF;
        GSPGPU_ReadHWRegs(regs[i], &v, 4);
        at += snprintf(line + at, sizeof line - at, " %05lx=%08lx", (unsigned long)(regs[i] & 0xFFFFF), (unsigned long)v);
    }
    Port_Log("chip stopped answering, number %d, while: %s, sharp %d smooth %d, batches %lu;%s", (int)g_port.stalls, g_where,
             sx == 2, interp_on, (unsigned long)last_list.n, line);
    if (g_port.stalls > 1 || !last_list.list) return;
    FILE* f = fopen("sdmc:/parasite-eve/chip.bin", "wb");
    if (!f) return;
    u32 used = 0;
    for (u32 i = 0; i < last_list.n; i++)
        if (last_list.list[i].first + last_list.list[i].count > used) used = last_list.list[i].first + last_list.list[i].count;
    s32 head[8] = {0x50494843, last_list.n, used, last_list.top, last_list.lines, last_list.cols, last_list.target_h, last_list.scale};
    fwrite(head, 1, sizeof head, f);
    for (u32 i = 0; i < last_list.n; i++) {
        const Batch* b = &last_list.list[i];
        s32 row[9] = {b->first, b->count, b->x0, b->y0, b->x1, b->y1, b->blend, b->tex ? (s32)b->tex->data : 0, (s32)b->tw};
        fwrite(row, 1, sizeof row, f);
    }
    fwrite(last_list.verts, sizeof(Vtx), used, f);
    fclose(f);
}

// Waits until the chip has finished its jobs, but not for ever: after a second
// and a half the missing answers are given in its place, and the extras that
// load it most are switched off.
static void ChipIdle(void) {
    u64 t0 = svcGetSystemTick();
    while (!gxCmdQueueWait(NULL, 0)) {
        gspWaitForAnyEvent();
        if (Us(svcGetSystemTick() - t0) < 1500000) continue;
        g_port.stalls++;
        ChipReport();
        if (g_port.stalls > 1) GSPGPU_ResetGpuCore();
        for (int i = 0; i < 40 && !gxCmdQueueWait(NULL, 0); i++) {
            gxCmdQueueInterrupt(GSPGPU_EVENT_P3D);
            svcSleepThread(2000000);
        }
        t0 = svcGetSystemTick();
    }
}

void Gpu3ds_TestReport(void) { g_port.stalls = 1; ChipReport(); g_port.stalls = 0; } // tests

static void WaitChip(void) {
    const char* was = g_where;
    g_where = "waiting for the graphics chip";
    ChipIdle();
    C3D_SyncTextureCopy((u32*)vram_tex.data, 0, (u32*)scratch, 0, 128, 8);
    g_where = was;
    gpu_done = frame_no - 1;
    if (mid_sent) mid_sent = false, held = NONE;
}
static void DropMid(void) {
    mid_ready = false;
    if (!mid_sent) held = NONE;
}

static bool Finished(u32 used) { return used <= gpu_done && used != held; }

// ---------------------------------------------------------------- CPU copy -> chip

static Stage* GetStage(void) {
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < STAGES; i++) {
            Stage* s = &stages[i];
            if (!Finished(s->last_frame)) continue;
            s->last_frame = frame_no;
            return s;
        }
        DropMid();
        Gpu3ds_Submit(false);
        WaitChip();
    }
    g_port.lost++;
    return NULL;
}

static void FillStage(Stage* s, const u16* src, int stride, int w, int h) {
    u16* base = s->tex.data;
    for (int y = 0; y < h; y++) {
        const u16* row = src + y * stride;
        const u8* m = morton[y & 7];
        u16* line = base + (y >> 3) * 512 * 8;
        for (int x = 0; x < w; x++) line[(x >> 3) * 64 + m[x & 7]] = ToPica(row[x], 1);
    }
}

// Draws a rectangle of 16-bit pixels into the chip's copy of video memory.
static void BlitToChip(int x, int y, int w, int h, const u16* src, int stride) {
    for (int by = 0; by < h; by += 256)
        for (int bx = 0; bx < w; bx += 512) {
            int bw = Min(512, w - bx), bh = Min(256, h - by);
            Stage* s = GetStage();
            if (!s) return;
            FillStage(s, src + by * stride + bx, stride, bw, bh);
            Vtx q[6];
            Quad(q, x + bx, y + by, x + bx + bw, y + by + bh, 0, 0, bw, bh, 128, 128, 128);
            pick[2] = pick[3] = 0; pick_hd = 0;
            Record(&s->tex, 512, 256, B_RAW, x + bx, y + by, x + bx + bw, y + by + bh, q, 6);
            s->last_frame = frame_no; // Record may have started a new list
        }
}

static void EnsureChip(int x0, int y0, int x1, int y1) {
    for (int gy = y0 >> 5; gy <= (y1 - 1) >> 5; gy++)
        for (int gx = x0 >> 6; gx <= (x1 - 1) >> 6; gx++)
            if (!gpu_ok[gy][gx]) {
                int end = gx + 1;
                while (end <= (x1 - 1) >> 6 && !gpu_ok[gy][end]) end++;
                BlitToChip(gx * 64, gy * 32, (end - gx) * 64, 32, &vram[gy * 32][gx * 64], VW);
                for (; gx < end; gx++) gpu_ok[gy][gx] = 1;
                gx--;
            }
}

// ---------------------------------------------------------------- chip -> CPU copy

static void InvalidateTextures(int x, int y, int w, int h);
static void HdUploaded(int x, int y, int w, int h);
static void HdSame(int x, int y, int w, int h);
static void HdForget(int x, int y, int w, int h);

static void EnsureCpu(int x0, int y0, int x1, int y1) {
    bool need = false;
    for (int gy = y0 >> 5; gy <= (y1 - 1) >> 5 && !need; gy++)
        for (int gx = x0 >> 6; gx <= (x1 - 1) >> 6; gx++)
            if (!cpu_ok[gy][gx]) { need = true; break; }
    if (!need) return;
    g_port.readbacks++;
    Gpu3ds_Submit(false);
    int r0 = (y0 >> 5) * 32, r1 = (((y1 - 1) >> 5) + 1) * 32;
    u32 row = TW * 2, bytes = (r1 - r0) * sx * row;
    u16* chip = (u16*)vram_tex.data + r0 * sx * TW;
    u16* mem = readback + r0 * sx * TW;
    GSPGPU_InvalidateDataCache(mem, bytes);
    const char* was = g_where;
    g_where = "reading back from the graphics chip";
    ChipIdle();
    C3D_SyncTextureCopy((u32*)chip, 0, (u32*)mem, 0, bytes, 8);
    // That wait can end early, on the signal of an older transfer. A second small
    // copy cannot start before the first one is really done.
    ChipIdle();
    C3D_SyncTextureCopy((u32*)vram_tex.data, 0, (u32*)scratch, 0, 128, 8);
    g_where = was;
    GSPGPU_InvalidateDataCache(mem, bytes);
    gpu_done = frame_no - 1;
    if (mid_sent) mid_sent = false, held = NONE;
    for (int gy = y0 >> 5; gy <= (y1 - 1) >> 5; gy++)
        for (int gx = x0 >> 6; gx <= (x1 - 1) >> 6; gx++) {
            if (cpu_ok[gy][gx]) continue;
            for (int y = gy * 32; y < gy * 32 + 32; y++) {
                int py = y * sx;
                const u16* line = readback + (py >> 3) * TW * 8;
                const u8* m = morton[py & 7];
                for (int x = gx * 64; x < gx * 64 + 64; x++) {
                    int px = x * sx;
                    vram[y][x] = FromPica(line[(px >> 3) * 64 + m[px & 7]]);
                }
            }
            cpu_ok[gy][gx] = 1;
        }
}

// ---------------------------------------------------------------- textures
static void NoHd(TexEntry* e);
static void NoFast(TexEntry* e) {
    if (e->fast) fast[e->fast - 1].of = NULL;
    e->fast = 0;
}
#define PICK_ALL (pick[0] = pick[1] = 256, pick[2] = pick[3] = 0, pick_hd = 0)
static C3D_Tex* HdOf(TexEntry* e, const Vtx* v, int n);
static bool Gpu3ds_HasHd(void);
static C3D_Tex* LettersOf(TexEntry* e, const Vtx* v, int n);
static C3D_Tex* ArtOf(TexEntry* e, Vtx* v, int n);
static C3D_Tex* Fastest(TexEntry* e, Vtx* v, int n) { // which copy to draw from
    PICK_ALL;
    float dots = 0;
    for (int i = 0; i + 2 < n; i += 3) {
        float a = (float)(v[i + 1].x - v[i].x) * (v[i + 2].y - v[i].y) - (float)(v[i + 2].x - v[i].x) * (v[i + 1].y - v[i].y);
        dots += (a < 0 ? -a : a) / (2 * SUB * SUB);
    }
    if (dots > 71680) dots = 71680;
    e->busy += dots * 0.125f;
    g_port.drawn_dots += (u32)dots;
    if (sx == 2 && e->depth == 0) {
        C3D_Tex* t = LettersOf(e, v, n);
        if (!t) t = ArtOf(e, v, n);
        if (t) return t;
    }
    if (e->hd) { C3D_Tex* t = HdOf(e, v, n); if (t) return t; }
    if (!e->fast || fast[e->fast - 1].stale) return &e->tex;
    g_port.fast_dots += (u32)dots;
    fast[e->fast - 1].last_frame = frame_no;
    return &fast[e->fast - 1].tex;
}
// At most one copy a picture, while the chip has nothing to do.
static void MakeFast(void) {
    if (fasts < 0) { // after everything else has its place
        fasts = 0;
        while (fasts < FAST && vramSpaceFree() > 192 * 1024 && C3D_TexInitVRAM(&fast[fasts].tex, 256, 256, GPU_RGBA5551)) {
            C3D_TexSetFilter(&fast[fasts].tex, GPU_NEAREST, GPU_NEAREST);
            C3D_TexSetWrap(&fast[fasts].tex, GPU_REPEAT, GPU_REPEAT);
            fasts++;
        }
        Port_Log("room for %d textures in video memory, %lu KB left", fasts, (unsigned long)vramSpaceFree() / 1024);
    }
    int best = -1, to = -1;
    for (int i = 0; i < fasts; i++)
        if (fast[i].of && fast[i].stale && fast[i].last_frame != frame_no) best = (int)(fast[i].of - entries), to = i;
    if (best < 0) {
        for (int i = 0; i < MAX_TEX; i++)
            if (entries[i].live && !entries[i].fast && entries[i].busy > 3000 && (best < 0 || entries[i].busy > entries[best].busy)) best = i;
        for (int i = 0; best >= 0 && i < fasts; i++) {
            if (fast[i].last_frame == frame_no) continue; // the list that is about to go uses it
            if (!fast[i].of) { to = i; break; }
            if (fast[i].of->busy * 1.5f < entries[best].busy && (to < 0 || fast[i].of->busy < fast[to].of->busy)) to = i;
        }
    }
    for (int i = 0; i < MAX_TEX; i++) entries[i].busy *= 0.875f;
    if (best < 0 || to < 0) return;
    TexEntry* e = &entries[best];
    if (fast[to].of && fast[to].of != e) fast[to].of->fast = 0;
    fast[to].of = e;
    fast[to].stale = false;
    e->fast = (u8)(to + 1);
    GSPGPU_FlushDataCache(e->tex.data, e->tex.size);
    C3D_SyncTextureCopy((u32*)e->tex.data, 0, (u32*)fast[to].tex.data, 0, e->tex.size, 8);
    g_port.fast_copies++;
}

static u32 HashKey(u32 key, u32 tw) { return (key * 2654435761u ^ tw * 40503u) >> 22; }

static void Unlink(int i) {
    TexEntry* e = &entries[i];
    s16* p = &hash_head[HashKey(e->key, e->twin)];
    while (*p >= 0 && *p != i) p = &entries[*p].next;
    if (*p == i) *p = e->next;
    e->live = false;
    NoFast(e);
    NoHd(e);
    e->busy = 0;
}

static void PageRect(const TexEntry* e, int* x, int* y, int* w) {
    *x = (e->key & 0xF) * 64;
    *y = (e->key & 0x10) ? 256 : 0;
    *w = 64 << e->depth;
}

static void InvalidateTextures(int x, int y, int w, int h) {
    if (eyes && x < 512) for (int row = y >> 5; row <= (y + h - 1) >> 5 && row < 16; row++) eye_ok[row] = false;
    for (int i = 0; i < MAX_TEX; i++) {
        TexEntry* e = &entries[i];
        if (!e->live) continue;
        u64 hit = 0;
        if (e->depth < 2) {
            u32 clut = (e->key >> 16) & 0x7FFF;
            int cx = (clut & 0x3F) * 16, cy = clut >> 6, cw = e->depth ? 256 : 16;
            if (y <= cy && y + h > cy && x < cx + cw && x + w > cx) hit = ~0ull;
        }
        if (!hit) {
            int px, py, pw;
            PageRect(e, &px, &py, &pw);
            if (y < py + 256 && y + h > py) {
                // A page at the right edge goes on at the left one, so its last columns may lie in the picture itself.
                if (e->twin != TWIN_NONE) hit = ~0ull;
                else for (; px + pw > 0; px -= VW) {
                    if (x >= px + pw || x + w <= px) continue;
                    int per = 32 >> (2 - e->depth); // halfwords across one cell
                    int c0 = (Max(x, px) - px) / per, c1 = (Min(x + w, px + pw) - px - 1) / per;
                    int r0 = (Max(y, py) - py) >> 5, r1 = (Min(y + h, py + 256) - py - 1) >> 5;
                    for (int r = r0; r <= r1; r++)
                        for (int c = c0; c <= c1; c++) hit |= 1ull << (r * 8 + c);
                }
            }
        }
        if (hit) e->letters = e->art = 0;
        if (hit && !e->hd) e->hd_state = 0, e->changed = frame_no; // perhaps an HD piece fits now
        if (!(hit & e->cells)) continue;
        if (Finished(e->last_frame)) {
            NoHd(e);
            e->cells &= ~hit; // nothing queued uses it: decode again in place
            e->stp_known = false;
        } else {
            Unlink(i); // still needed by queued drawing: leave it, start a new one
        }
    }
}

static TexEntry* NewEntry(void) {
    for (int tries = 0; tries < 2; tries++) {
        int best = -1;
        for (int i = 0; i < MAX_TEX; i++) {
            TexEntry* e = &entries[i];
            if (e->has_mem && !Finished(e->last_frame)) continue;
            if (!e->live) {
                if (e->has_mem) { best = i; break; }
                if (best < 0 || entries[best].live) best = i;
            } else if (best < 0 || (entries[best].live && e->last_frame < entries[best].last_frame)) {
                best = i;
            }
        }
        if (best >= 0) {
            TexEntry* e = &entries[best];
            if (!e->has_mem && C3D_TexInit(&e->tex, 256, 256, GPU_RGBA5551)) {
                C3D_TexSetFilter(&e->tex, GPU_NEAREST, GPU_NEAREST);
                C3D_TexSetWrap(&e->tex, GPU_REPEAT, GPU_REPEAT);
                e->has_mem = true;
            }
            if (!e->has_mem) { // out of graphics memory: take the oldest one that has some
                int old = -1;
                for (int i = 0; i < MAX_TEX; i++)
                    if (entries[i].has_mem && Finished(entries[i].last_frame) &&
                        (old < 0 || entries[i].last_frame < entries[old].last_frame))
                        old = i;
                e = old >= 0 ? &entries[old] : NULL;
            }
            if (e) {
                if (e->live) Unlink((int)(e - entries));
                return e;
            }
        }
        DropMid();
        Gpu3ds_Submit(false);
        WaitChip();
    }
    return NULL;
}

static inline u16 Alpha(u16 c, int variant) {
    if (!c) return 0;
    if (variant == V_PLAIN) return 1;
    return (c >> 15) == (variant == V_CUT_BLEND);
}

static u16 SampleWindow(const TexEntry* e, int u, int v) {
    u = ((u & e->twin) | (e->twin >> 16)) & 0xFF;
    v = ((v & (e->twin >> 8)) | (e->twin >> 24)) & 0xFF;
    int px, py, pw;
    PageRect(e, &px, &py, &pw);
    const u16* row = vram[py + v];
    if (e->depth == 2) return row[(px + u) & (VW - 1)];
    u32 clut = (e->key >> 16) & 0x7FFF;
    int idx = e->depth ? (row[(px + (u >> 1)) & (VW - 1)] >> ((u & 1) * 8)) & 0xFF
                       : (row[(px + (u >> 2)) & (VW - 1)] >> ((u & 3) * 4)) & 0xF;
    return vram[clut >> 6][((clut & 0x3F) * 16 + idx) & (VW - 1)];
}

static void DecodeCells(TexEntry* e, u64 want) {
    int variant = (e->key >> 7) & 3, px, py, pw;
    PageRect(e, &px, &py, &pw);
    u16 lut[256];
    if (e->depth < 2) {
        u32 clut = (e->key >> 16) & 0x7FFF;
        int n = e->depth ? 256 : 16;
        const u16* row = vram[clut >> 6];
        for (int i = 0; i < n; i++) {
            u16 c = row[((clut & 0x3F) * 16 + i) & (VW - 1)];
            lut[i] = ToPica(c, Alpha(c, variant));
        }
    }
    bool plain = e->twin == TWIN_NONE && px + pw <= VW;
    u16* out = e->tex.data;
    for (int cell = 0; cell < 64; cell++) {
        if (!(want >> cell & 1)) continue;
        g_port.cells++;
        int cx = (cell & 7) * 32, cy = (cell >> 3) * 32;
        for (int y = cy; y < cy + 32; y++) {
            const u8* m = morton[y & 7];
            u16* line = out + (y >> 3) * 256 * 8 + (cx >> 3) * 64;
            if (!plain) {
                for (int x = 0; x < 32; x++) {
                    u16 c = SampleWindow(e, cx + x, y);
                    line[(x >> 3) * 64 + m[x & 7]] = ToPica(c, Alpha(c, variant));
                }
            } else if (e->depth == 0) {
                const u16* s = &vram[py + y][px + cx / 4];
                for (int t = 0; t < 4; t++, line += 64, s += 2) {
                    u32 w = s[0] | (u32)s[1] << 16;
                    for (int x = 0; x < 8; x++, w >>= 4) line[m[x]] = lut[w & 15];
                }
            } else if (e->depth == 1) {
                const u8* s = (const u8*)&vram[py + y][px + cx / 2];
                for (int t = 0; t < 4; t++, line += 64, s += 8)
                    for (int x = 0; x < 8; x++) line[m[x]] = lut[s[x]];
            } else {
                const u16* s = &vram[py + y][px + cx];
                for (int t = 0; t < 4; t++, line += 64, s += 8)
                    for (int x = 0; x < 8; x++) line[m[x]] = ToPica(s[x], Alpha(s[x], variant));
            }
        }
    }
    e->cells |= want;
    if (e->fast) fast[e->fast - 1].stale = true;
    if (!e->hd) e->changed = frame_no;
}

static u64 CellMask(int u0, int v0, int u1, int v1) { // inclusive texel range, may wrap
    if (u1 - u0 >= 255) { u0 = 0; u1 = 255; }
    if (v1 - v0 >= 255) { v0 = 0; v1 = 255; }
    u32 cols = 0;
    for (int c = u0 >> 5; c <= u1 >> 5; c++) cols |= 1u << (c & 7);
    u64 mask = 0;
    for (int r = v0 >> 5; r <= v1 >> 5; r++) mask |= (u64)cols << ((r & 7) * 8);
    return mask;
}

static void EnsureTextureSource(int depth, u16 tpage, u16 clut) {
    int px = (tpage & 0xF) * 64, py = (tpage & 0x10) ? 256 : 0;
    EnsureCpu(px, py, Min(px + (64 << depth), VW), py + 256);
    if (depth < 2) {
        int cx = (clut & 0x3F) * 16, cy = (clut >> 6) & 0x1FF;
        EnsureCpu(cx, cy, Min(cx + (depth ? 256 : 16), VW), cy + 1);
    }
}

static TexEntry* last_tex;

static TexEntry* GetTexture(u16 tpage, u16 clut, int variant, u64 want) {
    int depth = Min((tpage >> 7) & 3, 2);
    u32 key = (tpage & 0x1F) | (u32)depth << 5 | (u32)variant << 7;
    if (depth < 2) key |= (u32)(clut & 0x7FFF) << 16;
    TexEntry* e = last_tex;
    if (!e || !e->live || e->key != key || e->twin != twin) {
        e = NULL;
        for (int i = hash_head[HashKey(key, twin)]; i >= 0; i = entries[i].next)
            if (entries[i].key == key && entries[i].twin == twin) { e = &entries[i]; break; }
    }
    if (!e || (want & ~e->cells)) {
        EnsureTextureSource(depth, tpage, clut); // may drop e
        u64 t0 = svcGetSystemTick();
        if (!e || !e->live) {
            e = NewEntry();
            if (!e) return NULL;
            e->key = key;
            e->twin = twin;
            e->depth = (u8)depth;
            e->cells = 0;
            e->stp_known = false;
            e->letters = e->art = 0;
            e->live = true;
            e->changed = frame_no;
            e->hd_state = 0;
            s16* head = &hash_head[HashKey(key, twin)];
            e->next = *head;
            *head = (s16)(e - entries);
        }
        DecodeCells(e, want & ~e->cells);
        g_port.decode_us += Us(svcGetSystemTick() - t0);
    }
    e->last_frame = frame_no;
    last_tex = e;
    return e;
}

#include "hd_3ds.inc"
static C3D_Tex* HdOf(TexEntry* e, const Vtx* v, int n) {
    HdTex* h = HdFor(e, v, n);
    if (!h) return NULL;
    h->last_frame = frame_no;
    pick[0] = (u16)(h->tex.width / 2); pick[1] = (u16)(h->tex.height / 2);
    pick[2] = (u16)h->x; pick[3] = (u16)h->y;
    pick_hd = flat_shape ? 2 : 1;
    return &h->tex;
}

// ---------------------------------------------------------------- finer letters for the sharp picture
#include "letters_3ds.inc"
#define LETTER_SETS 8 // one for each pair of colours: the letter and its shadow
static struct { C3D_Tex tex; u32 colours, last_frame; bool has_mem; } letter_sets[LETTER_SETS];

static C3D_Tex* LetterSet(u16 ink, u16 shadow) {
    u32 colours = ink | (u32)shadow << 16;
    int best = -1;
    for (int i = 0; i < LETTER_SETS; i++) {
        if (letter_sets[i].has_mem && letter_sets[i].colours == colours) { letter_sets[i].last_frame = frame_no; return &letter_sets[i].tex; }
        if (letter_sets[i].has_mem && !Finished(letter_sets[i].last_frame)) continue;
        if (best < 0 || (letter_sets[best].has_mem && (!letter_sets[i].has_mem || letter_sets[i].last_frame < letter_sets[best].last_frame))) best = i;
    }
    if (best < 0) return NULL;
    C3D_Tex* t = &letter_sets[best].tex;
    if (!letter_sets[best].has_mem) {
        if (!C3D_TexInit(t, 512, 128, GPU_RGBA5551)) return NULL;
        letter_sets[best].has_mem = true;
        C3D_TexSetFilter(t, GPU_NEAREST, GPU_NEAREST);
        C3D_TexSetWrap(t, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
        memset(t->data, 0, t->size);
    }
    letter_sets[best].colours = colours;
    letter_sets[best].last_frame = frame_no;
    // Dots are drawn or not, nothing between. So the soft edge of a letter lies on its shadow colour.
    u16 mix[16];
    for (int a = 0; a < 16; a++) {
        mix[a] = shadow & 1 ? 1 : ink;
        for (int k = 1; shadow & 1 && k < 16; k += 5) mix[a] |= (u16)((((ink >> k & 31) * a + (shadow >> k & 31) * (15 - a) + 7) / 15) << k);
    }
    for (int y = 0; y < 96; y++) {
        const char *row = hd_letters[y], *above = y % 24 >= 2 ? hd_letters[y - 2] : NULL;
        u16* line = (u16*)t->data + (y >> 3) * 512 * 8;
        for (int x = 0; x < 512; x++) {
            int c = row[x], a = c > '9' ? c - 'a' + 10 : c - '0', b = above && x % 24 >= 2 ? above[x - 2] : '0';
            u16 dot = shadow & 1 ? (a || b > '6' ? mix[a] : 0) : (a > 6 ? ink : 0);
            line[(x >> 3) * 64 + morton[y & 7][x & 7]] = dot;
        }
    }
    GSPGPU_FlushDataCache(t->data, t->size);
    return t;
}
static C3D_Tex* LettersOf(TexEntry* e, const Vtx* v, int n) {
    if (e->letters == 1 || e->twin != TWIN_NONE) return NULL;
    int gx = e->key & 15, gy = e->key & 16 ? 8 : 0, clut = e->key >> 16 & 0x7FFF;
    if (!e->letters) {
        if (!cpu_ok[gy][gx] || !cpu_ok[gy + 1][gx]) return NULL;
        e->letters = HdHash(gx * 64, gy * 32, 64, 49) == LETTERS_HASH ? 2 : 1; // English ones only
        if (e->letters == 1) return NULL;
    }
    for (int i = 0; i < n; i++) if (v[i].v > 49 * SUB || v[i].u > 256 * SUB) return NULL;
    if (!cpu_ok[clut >> 11][(clut & 63) >> 2]) return NULL;
    const u16* row = &vram[clut >> 6][(clut & 63) * 16];
    int variant = e->key >> 7 & 3;
    C3D_Tex* t = LetterSet(ToPica(row[1], Alpha(row[1], variant)), ToPica(row[2], Alpha(row[2], variant)));
    if (!t) return NULL;
    pick[0] = 256; pick[1] = 64; pick[2] = pick[3] = 0;
    pick_hd = flat_shape ? 2 : 1;
    return t;
}

// ---------------------------------------------------------------- the same for menu labels and numbers
#include "art_3ds.inc"
#define ART_SETS 8 // each an area of a page in one set of colours
static const struct { u8 page, x, y, w, h; u16 tw, th; } art_area[3] = {
    {7, 0, 116, 255, 98, 512, 256},      // the yellow labels
    {7, 128, 164, 127, 8, 256, 16},      // counts
    {4 | 16, 0, 224, 255, 32, 512, 64}}; // the fight's numbers
static struct { C3D_Tex tex; u64 colours; u32 last_frame; u8 area; bool has_mem; } art_sets[ART_SETS];

static u16 Between(u16 a, u16 b, int part) { // part: 0 all a, 15 all b
    u16 c = 1;
    for (int k = 1; k < 16; k += 5) c |= (u16)((((a >> k & 31) * (15 - part) + (b >> k & 31) * part + 7) / 15) << k);
    return c;
}
static int ArtDot(int gx, int gy, int u, int v) { return u < 0 || u > 255 ? 0 : vram[gy * 32 + v][gx * 64 + (u >> 2)] >> (u & 3) * 4 & 15; }
// The coloured stripe behind a label. The old letters are baked into it: there its top line tells the colour.
static int ArtStripe(const Art* a, int gx, int gy, int u, int v) {
    if (u < a->x || u >= a->x + a->w || v < a->y || v >= a->y + a->h) return 0;
    int d = ArtDot(gx, gy, u, v);
    if (d < 12) return d;
    bool on = false; // does the stripe go on to the right of the letters?
    for (int x = u + 1; x < a->x + a->w && !on; x++) { int q = ArtDot(gx, gy, x, v); on = q && q < 12; }
    if (!on) return 0;
    for (int y = a->y; y < v; y++) { int q = ArtDot(gx, gy, u, y); if (q && q < 12) return q; }
    return 0;
}
static void ArtDraw(const Art* a, C3D_Tex* t, int area, int gx, int gy, const u16* lut) {
    static const u8 ink[4] = {15, 8, 0, 14}, edge[4] = {12, 1, 0, 1};
    static u8 stripe[14][74];
    if (a->kind == 0) for (int y = 0; y < a->h + 2; y++) for (int x = 0; x < a->w + 2; x++) stripe[y][x] = (u8)ArtStripe(a, gx, gy, a->x + x - 1, a->y + y - 1);
    int ox = (a->x - art_area[area].x) * 2, oy = (a->y - art_area[area].y) * 2;
    for (int y = 0; y < a->h * 2; y++)
        for (int x = 0; x < a->w * 2; x++) {
            char ch = a->dots[y * a->w * 2 + x];
            int c = ch == '.' ? -1 : ch > '9' ? ch - 'a' + 10 : ch - '0';
            u16 dot = 0;
            if (c >= 0) {
                u16 e = lut[edge[a->kind]];
                dot = e & 1 ? Between(e, lut[ink[a->kind]], c) : c > 6 ? lut[ink[a->kind]] : 0;
            } else if (a->kind == 0) { // twice as fine: blend with the neighbours, and round the slanted end
                const u8 *m = &stripe[y / 2 + 1][x / 2 + 1], *side = m + (x & 1 ? 1 : -1), *up = m + (y & 1 ? 74 : -74);
                if (!*m) dot = *side && *up ? lut[*side] : 0;
                else if (*side || *up || !(x & 1)) dot = Between(lut[*m], lut[*side ? *side : *m], *side ? 5 : 0);
            }
            HD_AT((u16*)t->data, art_area[area].tw, ox + x, oy + y) = dot;
        }
}
static C3D_Tex* ArtOf(TexEntry* e, Vtx* v, int n) {
    int page = e->key & 31, gx = page & 15, gy = page & 16 ? 8 : 0, clut = e->key >> 16 & 0x7FFF;
    if ((page != art_area[0].page && page != art_area[2].page) || e->art == 1 || e->twin != TWIN_NONE) return NULL;
    if (!e->art) {
        // Only the blocks that hold them: fights draw in others of the same page.
        for (int i = gy ? 7 : 3; i < (gy ? 8 : 7); i++) if (!cpu_ok[gy + i][gx]) return NULL;
        e->art = 1;
        for (int k = 0; k < 3; k++) {
            if (art_area[k].page != page) continue;
            static XXH3_state_t state;
            XXH3_64bits_reset(&state);
            int px = gx * 64, py = gy * 32;
            if (k == 0) {
                for (int y = 116; y < 214; y++) XXH3_64bits_update(&state, &vram[py + y][px + 16], 96);
                for (int y = 128; y < 152; y++) XXH3_64bits_update(&state, &vram[py + y][px], 32);
            } else for (int y = k == 1 ? 164 : 224; y < (k == 1 ? 171 : 248); y++) XXH3_64bits_update(&state, &vram[py + y][px + (k == 1 ? 32 : 0)], k == 1 ? 64 : 52);
            if (XXH3_64bits_digest(&state) == hd_art_dots[k]) e->art = (e->art == 1 ? 2 : e->art) | 4 << k;
        }
        if (e->art == 1) return NULL;
    }
    int x0 = v[0].u, x1 = x0, y0 = v[0].v, y1 = y0, area = -1;
    for (int i = 1; i < n; i++) { x0 = Min(x0, v[i].u); x1 = Max(x1, v[i].u); y0 = Min(y0, v[i].v); y1 = Max(y1, v[i].v); }
    // Shapes with four corners point at the middle of a dot, which would be the second half of it here.
    int half = (x0 & SUB - 1) == SUB / 2 && (y0 & SUB - 1) == SUB / 2 ? SUB / 2 : 0;
    x0 -= half; x1 -= half; y0 -= half; y1 -= half;
    for (int i = 0; i < (int)(sizeof hd_art / sizeof *hd_art) && area < 0; i++) {
        const Art* a = &hd_art[i];
        if (art_area[a->area].page == page && x0 >= a->x * SUB && x1 <= (a->x + a->w) * SUB && y0 >= a->y * SUB && y1 <= (a->y + a->h) * SUB) area = a->area;
    }
    if (area < 0 || !(e->art & 4 << area) || !cpu_ok[clut >> 11][(clut & 63) >> 2]) return NULL;
    u16 lut[16];
    const u16* row = &vram[clut >> 6][(clut & 63) * 16];
    for (int i = 0; i < 16; i++) lut[i] = ToPica(row[i], Alpha(row[i], e->key >> 7 & 3));
    u64 colours = XXH3_64bits(lut, sizeof lut);
    int best = -1;
    for (int i = 0; i < ART_SETS; i++) {
        if (art_sets[i].has_mem && art_sets[i].area == area && art_sets[i].colours == colours) { best = i; goto found; }
        if (art_sets[i].has_mem && !Finished(art_sets[i].last_frame)) continue;
        if (best < 0 || (art_sets[best].has_mem && (!art_sets[i].has_mem || art_sets[i].last_frame < art_sets[best].last_frame))) best = i;
    }
    if (best < 0) return NULL;
    if (art_sets[best].has_mem) { C3D_TexDelete(&art_sets[best].tex); art_sets[best].has_mem = false; }
    C3D_Tex* t = &art_sets[best].tex;
    if (!C3D_TexInit(t, art_area[area].tw, art_area[area].th, GPU_RGBA5551)) return NULL;
    C3D_TexSetFilter(t, GPU_NEAREST, GPU_NEAREST);
    C3D_TexSetWrap(t, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
    memset(t->data, 0, t->size);
    art_sets[best].has_mem = true;
    art_sets[best].area = (u8)area;
    art_sets[best].colours = colours;
    for (int i = 0; i < (int)(sizeof hd_art / sizeof *hd_art); i++) if (hd_art[i].area == area) ArtDraw(&hd_art[i], t, area, gx, gy, lut);
    GSPGPU_FlushDataCache(t->data, t->size);
found:
    art_sets[best].last_frame = frame_no;
    if (half) for (int i = 0; i < n; i++) v[i].u -= half, v[i].v -= half;
    pick[0] = art_area[area].tw / 2; pick[1] = art_area[area].th / 2; pick[2] = art_area[area].x; pick[3] = art_area[area].y;
    pick_hd = flat_shape ? 2 : 1;
    return &art_sets[best].tex;
}
static bool Gpu3ds_HasHd(void) { return hd_count + hd_sents > 0 && hd_file[0]; }
static void HdUsed(TexEntry* e) { for (int i = e->hd; i; i = hd[i - 1].next) if (hd[i - 1].last_frame + 1 >= frame_no) hd[i - 1].last_frame = frame_no; }

int Gpu3ds_TexturesInUse(void) {
    int n = 0;
    for (int i = 0; i < MAX_TEX; i++) n += entries[i].has_mem;
    return n;
}

// 1: the palette has opaque colours, 2: it has see-through ones
static int PaletteKinds(u16 tpage, u16 clut) {
    int depth = (tpage >> 7) & 3;
    if (depth >= 2) return 3;
    int cx = (clut & 0x3F) * 16, cy = (clut >> 6) & 0x1FF, n = depth ? 256 : 16, kinds = 0;
    EnsureCpu(cx, cy, Min(cx + n, VW), cy + 1);
    const u16* row = vram[cy];
    for (int i = 0; i < n && kinds != 3; i++) {
        u16 c = row[(cx + i) & (VW - 1)];
        if (c) kinds |= c & 0x8000 ? 2 : 1;
    }
    return kinds;
}

// ---------------------------------------------------------------- primitives

static void PrepareArea(void) {
    if (area_ready) return;
    int x0 = Max(ax0, 0), y0 = Max(ay0, 0), x1 = Min(ax1 + 1, VW), y1 = Min(ay1 + 1, VH);
    if (x0 >= x1 || y0 >= y1) return;
    if (sx == 2 && x1 > 512) { // this picture lies outside what the wide layout can hold
        Port_Log("sharp picture switched off: drawing reaches x=%d", x1);
        Gpu3ds_SetWide(false);
    }
    EnsureChip(x0, y0, x1, y1);
    for (int gy = y0 >> 5; gy <= (y1 - 1) >> 5; gy++)
        for (int gx = x0 >> 6; gx <= (x1 - 1) >> 6; gx++) cpu_ok[gy][gx] = 0;
    InvalidateTextures(x0, y0, x1 - x0, y1 - y0);
    area_ready = true;
}

static bool pending_move;
static void Emit(Vtx* v, int n, bool textured, bool semi, u16 tpage, u16 clut, u64 want) {
    int x0 = Max(ax0, 0), y0 = Max(ay0, 0), x1 = Min(ax1 + 1, VW), y1 = Min(ay1 + 1, VH);
    if (x0 >= x1 || y0 >= y1) return;
    dirty = true;
    g_port.prims++;
    int abr = (tpage >> 5) & 3;
    static const u8 modes[4] = {B_HALF, B_ADD, B_SUB, B_QUARTER};
    if (!textured) {
        PrepareArea();
        if (semi && abr == 3)
            for (int i = 0; i < n; i++) // whole PS1 colour steps, as the PS1 rounds them
                v[i].r = v[i].r >> 5 << 3, v[i].g = v[i].g >> 5 << 3, v[i].b = v[i].b >> 5 << 3;
        moving = pending_move;
        Record(NULL, 0, 0, semi ? modes[abr] : B_OPAQUE, x0, y0, x1, y1, v, n);
        moving = false;
        return;
    }
    int kinds = semi ? PaletteKinds(tpage, clut) : 1;
    if (!kinds) return;
    if (kinds & 1) {
        TexEntry* e = GetTexture(tpage, clut, kinds == 3 ? V_CUT_OPAQUE : V_PLAIN, want);
        if (e) {
            PrepareArea();
            e->last_frame = frame_no;
            moving = pending_move;
            C3D_Tex* t = Fastest(e, v, n);
            Record(t, pick[0], pick[1], B_OPAQUE, x0, y0, x1, y1, v, n);
            moving = false;
            e->last_frame = frame_no;
            if (e->fast) fast[e->fast - 1].last_frame = frame_no; // Record may have started a new list
            if (e->hd) HdUsed(e);
        }
    }
    if (kinds & 2) {
        TexEntry* e = GetTexture(tpage, clut, kinds == 3 ? V_CUT_BLEND : V_PLAIN, want);
        if (e) {
            PrepareArea();
            if (abr == 3)
                for (int i = 0; i < n; i++) v[i].r >>= 2, v[i].g >>= 2, v[i].b >>= 2;
            moving = pending_move;
            C3D_Tex* t = Fastest(e, v, n);
            Record(t, pick[0], pick[1], modes[abr], x0, y0, x1, y1, v, n);
            moving = false;
            e->last_frame = frame_no;
            if (e->fast) fast[e->fast - 1].last_frame = frame_no; // Record may have started a new list
            if (e->hd) HdUsed(e);
        }
    }
}

// ---------------------------------------------------------------- halfway pictures
// The game tells which packets are the same shape in its two draw buffers. Each
// such pair remembers its last place, so the next one can be drawn halfway too.
#define PAIRS 16384
#define MAP 32768
typedef struct { const void* address; u32 serial; } PairAddress;
typedef struct {
    u32 serial, frame, id, uv;
    s16 x[4], y[4];
    u8 count;
    bool background;
} Pair;
static PairAddress pair_map[MAP];
static Pair pairs[PAIRS];
static u32 pair_serial, pair_frame = 1, pair_matches;
static bool pair_whole; // nothing was handed over since this picture's drawing began
static u32 camera_frame;
static int camera_x, camera_y, camera_dx, camera_dy;
static bool camera_known;

static u32 PairHash(const void* p) { u32 n = (u32)(uintptr_t)p; return (n >> 2 ^ n >> 16) & (MAP - 1); }
static PairAddress* PairFind(const void* p) {
    u32 h = PairHash(p);
    for (int i = 0; i < 4; i++)
        if (pair_map[(h + i) & (MAP - 1)].address == p) return &pair_map[(h + i) & (MAP - 1)];
    return NULL;
}
static Pair* PairOf(const PairAddress* e) {
    Pair* p = e && e->serial ? &pairs[e->serial & (PAIRS - 1)] : NULL;
    return p && p->serial == e->serial ? p : NULL;
}
static void PairMap(const void* p) {
    PairAddress* e = PairFind(p);
    for (int i = 0; i < 4 && !e; i++)
        if (!pair_map[(PairHash(p) + i) & (MAP - 1)].address) e = &pair_map[(PairHash(p) + i) & (MAP - 1)];
    if (!e) e = &pair_map[PairHash(p)];
    *e = (PairAddress){p, pair_serial};
}
static void Pairing(const void* a, const void* b, bool background, bool renew) {
    if (!interp_on || !a || !b) return;
    if (!renew) {
        PairAddress *x = PairFind(a), *y = PairFind(b);
        if (x && y && x->serial == y->serial && PairOf(x)) return;
    }
    if (!++pair_serial) pair_serial = 1;
    pairs[pair_serial & (PAIRS - 1)] = (Pair){.serial = pair_serial, .background = background};
    PairMap(a);
    PairMap(b);
}
void Psyz_GpuRegisterInterpolationPair(const void* a, const void* b) { Pairing(a, b, false, true); }
void Psyz_GpuRegisterInterpolationBackgroundPair(const void* a, const void* b) { Pairing(a, b, true, true); }
void Psyz_GpuEnsureInterpolationPair(const void* a, const void* b) { Pairing(a, b, false, false); }
void Psyz_GpuEnsureInterpolationBackgroundPair(const void* a, const void* b) { Pairing(a, b, true, false); }
void Psyz_GpuCopyInterpolationPacket(const void* a, const void* b) { (void)a; (void)b; }
int Psyz_GpuGetFrameInterpolation(void) { return interp_on; }
void Psyz_GpuResetInterpolation(void) {
    pair_frame += 2; // no pair was drawn in the picture before this one any more
    pair_matches = 0;
    camera_known = false;
    camera_dx = camera_dy = 0;
    DropMid();
}
void Psyz_GpuClearInterpolationPackets(void) {
    Psyz_GpuResetInterpolation();
    memset(pair_map, 0, sizeof pair_map);
    memset(pairs, 0, sizeof pairs);
}
void Psyz_GpuBeginInterpolationFrame(void) {
    pair_frame++;
    pair_matches = 0;
    pair_whole = true;
}
void Psyz_GpuSetInterpolationCamera(int x, int y) {
    camera_known = camera_frame + 1 == pair_frame;
    camera_dx = camera_known ? x - camera_x : 0;
    camera_dy = camera_known ? y - camera_y : 0;
    if (abs(camera_dx) > 32 || abs(camera_dy) > 32) Psyz_GpuResetInterpolation();
    camera_x = x;
    camera_y = y;
    camera_frame = pair_frame;
}
bool Gpu3ds_SetSmooth(bool on) {
    on = on && mid_target && mbuf[0] && mbuf[1];
    if (on != interp_on) {
        Gpu3ds_Submit(false);
        interp_on = on;
        Psyz_GpuClearInterpolationPackets();
    }
    return interp_on;
}
bool Gpu3ds_GetSmooth(void) { return interp_on; }

static u32 UvSum(const int* u, const int* v, int n) {
    u32 sum = 0;
    for (int i = 0; i < n; i++) sum = (sum ^ (u32)(u[i] | v[i] << 8)) * 16777619u;
    return sum;
}

// Finds how far a shape's corners are from halfway between its last place and this one, all in sixteenths of a dot.
static bool Halfway(const void* packet, const int* x, const int* y, int n, u32 id, u32 uv, int* dx, int* dy) {
    Pair* p = PairOf(PairFind(packet));
    if (!p) return false;
    bool same = p->frame && p->frame + 1 == pair_frame && p->count == n && p->id == id && p->uv == uv;
    for (int i = 0; i < n && same; i++) same = abs(x[i] - p->x[i]) <= 32 * SUB && abs(y[i] - p->y[i]) <= 32 * SUB;
    bool camera = !same && p->background && camera_known;
    for (int i = 0; i < n; i++) {
        dx[i] = same ? (p->x[i] - x[i]) / 2 : camera_dx * SUB / 2;
        dy[i] = same ? (p->y[i] - y[i]) / 2 : camera_dy * SUB / 2;
        p->x[i] = (s16)x[i];
        p->y[i] = (s16)y[i];
    }
    p->frame = pair_frame;
    p->count = (u8)n;
    p->id = id;
    p->uv = uv;
    pair_matches += same || camera;
    return same || camera;
}

// ---------------------------------------------------------------- the right eye
// How many sixteenths of a dot the right eye sees a thing to the side, at full
// strength. Aya is a little behind the screen, the far end of a room well behind
// it, and gauges and text just in front.
#define SIDE_TEXT (-1.5f * SUB)
#define SIDE_NEAR (-1.0f * SUB)
#define SIDE_AYA (1.5f * SUB)
#define SIDE_ROOM (5.0f * SUB)
static inline u8 SideOf(float inverse) { // inverse: 1 / distance
    float side = SIDE_AYA + SIDE_ROOM * (1 - g_depth.aya * inverse);
    return (u8)(128.5f + (side < SIDE_NEAR ? SIDE_NEAR : side));
}
static u8 SideFlat(void) {
    int layer = g_depth.layer;
    if (!eyes || layer < 0) return 128;
    if (layer < 8) return (u8)(128 + SIDE_TEXT);
    return g_depth.aya > 0 ? SideOf(0.25f / layer) : 128;
}
static u8 SidePainted(int x, int y) { // its own distance, or the floor's where that is nearer
    float own = 0.25f / g_depth.layer, floor = g_depth.ix * x + g_depth.iy * y + g_depth.i0;
    return SideOf(floor > own ? floor : own);
}

// ---------------------------------------------------------------- camera mode
// Everything but text and gauges is drawn `view_zoom` times as large around a
// point, before it becomes sixteenths of a dot, so that close-ups stay sharp.
static bool view_on;
static float view_zoom, view_x, view_y;
static struct { const void *from, *to; } view_fine[80];
static int view_fines;
void Gpu3ds_View(bool on, float zoom, float cx, float cy) {
    view_on = on; view_zoom = zoom; view_x = cx; view_y = cy;
    view_fines = 0;
}
void Gpu3ds_ViewFine(const void* from, const void* to) {
    if (view_fines < 80) view_fine[view_fines].from = from, view_fine[view_fines++].to = to;
}
static bool ViewFine(const void* p) {
    for (int i = 0; i < view_fines; i++) if (p >= view_fine[i].from && p < view_fine[i].to) return true;
    return false;
}
static bool ViewMoves(void) { return g_depth.layer >= 8; }
// A corner in sixteenths of a dot. Bits 11 to 15 repeat the sign, or hold a fraction (fine_3ds.c).
static inline int Sixteenths(u32 half) {
    int i = (int)((half & 0x7FF) ^ 0x400) - 0x400, extra = (int)(half >> 11 & 31) ^ (i < 0 ? 31 : 0);
    return extra >= 8 && extra < 24 ? i * SUB + extra - 16 : i * SUB;
}
// Corners in dots, from the packet's own numbers. false: nothing of it is in the picture.
static bool ViewCorners(const void* words, const u32* xy, int n, float* x, float* y) {
    bool fine = ViewFine(words);
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    for (int i = 0; i < n; i++) {
        x[i] = fine ? (s16)xy[i] / 8.0f : Sixteenths(xy[i] & 0xFFFF) / 16.0f;
        y[i] = fine ? (s16)(xy[i] >> 16) / 8.0f : Sixteenths(xy[i] >> 16) / 16.0f;
        x0 = x[i] < x0 ? x[i] : x0; x1 = x[i] > x1 ? x[i] : x1;
        y0 = y[i] < y0 ? y[i] : y0; y1 = y[i] > y1 ? y[i] : y1;
    }
    if (!ViewMoves() || (x0 <= 0 && x1 >= 319 && y0 <= 0 && y1 >= 200)) return true; // a flash covers the picture as it is
    for (int i = 0; i < n; i++) {
        x[i] = (x[i] - view_x) * view_zoom + 160;
        y[i] = (y[i] - view_y) * view_zoom + 112;
        x[i] = x[i] < -1000 ? -1000 : x[i] > 1400 ? 1400 : x[i];
        y[i] = y[i] < -1000 ? -1000 : y[i] > 1400 ? 1400 : y[i];
    }
    x0 = (x0 - view_x) * view_zoom + 160; x1 = (x1 - view_x) * view_zoom + 160;
    y0 = (y0 - view_y) * view_zoom + 112; y1 = (y1 - view_y) * view_zoom + 112;
    return x1 > -2 && x0 < 322 && y1 > -2 && y0 < 242;
}
static s16 Unit(float v) { return (s16)(v * SUB + (v < 0 ? -0.5f : 0.5f)); }

static inline int S11(int v) { return ((v & 0x7FF) ^ 0x400) - 0x400; }

static int GridX(int x) { return grid_src == grid_dst ? x : x * (int)grid_dst / (int)grid_src; }

int Draw_PushPrim(u_long* words, int max_len) {
    u32 code = (words[0] >> 24) & 0xFF, colour = words[0];
    bool semi = code & 2;
    int at = 1;
    if (!ready) return 1;
    if (code < 0x40) { // triangles and quads
        bool textured = code & 4, gouraud = code & 0x10, raw = textured && (code & 1);
        int count = code & 8 ? 4 : 3;
        int need = 1 + count * (1 + textured) + (count - 1) * gouraud;
        if (max_len < need) return max_len;
        Vtx v[4];
        int px[4], py[4], tu[4], tv[4];
        u16 clut = 0, tpage = cur_tpage;
        // PS1 pixels are sampled at whole coordinates and 3DS ones at their middle.
        int shx = sx == 2 ? 3 : 7, shy = shx;
        u8 side = SideFlat();
        u32 raw_xy[4];
        int fx16[4], fy16[4];
        for (int i = 0; i < count; i++) {
            u32 xy = raw_xy[i] = words[at++];
            px[i] = GridX(S11(xy)) + ofs_x;
            py[i] = S11(xy >> 16) + ofs_y;
            fx16[i] = grid_src == grid_dst ? Sixteenths(xy & 0xFFFF) : (px[i] - ofs_x) * SUB;
            fy16[i] = Sixteenths(xy >> 16);
            v[i].x = (s16)(fx16[i] + ofs_x * SUB + shx);
            v[i].y = (s16)(fy16[i] + ofs_y * SUB + shy);
            if (raw) v[i].r = v[i].g = v[i].b = 128;
            else v[i].r = colour, v[i].g = colour >> 8, v[i].b = colour >> 16;
            v[i].a = side;
            v[i].u = v[i].v = 0;
            if (textured) {
                u32 uv = words[at++];
                tu[i] = uv & 0xFF;
                tv[i] = (uv >> 8) & 0xFF;
                v[i].u = (s16)(tu[i] * SUB + SUB / 2);
                v[i].v = (s16)(tv[i] * SUB + SUB / 2);
                if (i == 0) clut = uv >> 16;
                if (i == 1) tpage = (uv >> 16) & 0x1FF;
            }
            if (gouraud && i + 1 < count) colour = words[at++];
        }
        if (view_on) {
            float fx[4], fy[4];
            if (!ViewCorners(words, raw_xy, count, fx, fy)) return at;
            for (int i = 0; i < count; i++) {
                px[i] = (int)fx[i] + ofs_x;
                py[i] = (int)fy[i] + ofs_y;
                v[i].x = (s16)(Unit(fx[i]) + ofs_x * SUB + shx);
                v[i].y = (s16)(Unit(fy[i]) + ofs_y * SUB + shy);
            }
        }
        if (side != 128 && Min(Min(px[0], px[1]), px[2]) <= ofs_x && Max(Max(px[0], px[1]), px[2]) >= ofs_x + 319)
            for (int i = 0; i < count; i++) v[i].a = 128; // fades and the like cover the whole picture
        int dx[4], dy[4];
        bool moves = interp_on && !view_on && Halfway(words, fx16, fy16, count, textured ? (u32)tpage << 16 | clut : 0x8000u,
                                          textured ? UvSum(tu, tv, count) : 0, dx, dy);
        Vtx out[6];
        int n = 0, u0 = 255, v0 = 255, u1 = 0, v1 = 0;
        for (int t = 0; t < count - 2; t++) {
            int a = t ? 1 : 0, b = t ? 3 : 1, c = 2;
            int w = Max(px[a], Max(px[b], px[c])) - Min(px[a], Min(px[b], px[c]));
            int h = Max(py[a], Max(py[b], py[c])) - Min(py[a], Min(py[b], py[c]));
            if (!view_on && (w > 1023 || h > 511)) continue;
            if (moves) {
                move_x[n] = dx[a]; move_x[n + 1] = dx[b]; move_x[n + 2] = dx[c];
                move_y[n] = dy[a]; move_y[n + 1] = dy[b]; move_y[n + 2] = dy[c];
            }
            out[n++] = v[a]; out[n++] = v[b]; out[n++] = v[c];
        }
        if (!n) return at;
        if (textured)
            for (int i = 0; i < count; i++) {
                u0 = Min(u0, tu[i]); u1 = Max(u1, tu[i]);
                v0 = Min(v0, tv[i]); v1 = Max(v1, tv[i]);
            }
        pending_move = moves;
        Emit(out, n, textured, semi, tpage, clut, textured ? CellMask(u0, v0, u1, v1) : 0);
        pending_move = false;
        return at;
    }
    if (code < 0x60) { // lines
        int points = ((code >> 2) & 3) + 1;
        bool padding = points != 1, gouraud = code & 0x10;
        if (points == 1) points = 2;
        int need = 1 + points + (points - 1) * gouraud + padding;
        if (max_len < need) return max_len;
        int lx = 0, ly = 0;
        u32 lc = 0;
        for (int i = 0; i < points; i++) {
            u32 xy = words[at++];
            int x = GridX(S11(xy)) + ofs_x, y = S11(xy >> 16) + ofs_y;
            if (view_on) {
                float fx, fy;
                ViewCorners(words, &xy, 1, &fx, &fy);
                x = (int)(fx + 1000.5f) - 1000 + ofs_x;
                y = (int)(fy + 1000.5f) - 1000 + ofs_y;
            }
            if (i) {
                int dx = abs(x - lx), dy = abs(y - ly);
                int xa = lx, ya = ly, xb = x, yb = y, ox = 0, oy = 0;
                if (dx >= dy) { oy = 1; if (x >= lx) xb++; else xa++; }
                else { ox = 1; if (y >= ly) yb++; else ya++; }
                u8 side = SideFlat();
                Vtx a = {(s16)(xa * SUB), (s16)(ya * SUB), 0, 0, lc, lc >> 8, lc >> 16, side};
                Vtx b = {(s16)(xb * SUB), (s16)(yb * SUB), 0, 0, colour, colour >> 8, colour >> 16, side};
                Vtx c = b, d = a;
                c.x += ox * SUB; c.y += oy * SUB; d.x += ox * SUB; d.y += oy * SUB;
                Vtx q[6] = {a, b, c, a, c, d};
                if (dx < 1024 && dy < 512) Emit(q, 6, false, semi, cur_tpage, 0, 0);
            }
            lx = x; ly = y; lc = colour;
            if (gouraud && i + 1 < points) colour = words[at++];
        }
        return at + padding;
    }
    // rectangles
    bool textured = code & 4, raw = textured && (code & 1);
    int need = 2 + textured + ((code & 0x18) == 0);
    if (max_len < need) return max_len;
    u32 xy = words[at++];
    int x = GridX(S11(xy)) + ofs_x, y = S11(xy >> 16) + ofs_y, u = 0, tv = 0, w, h;
    u16 clut = 0;
    if (textured) {
        u32 uv = words[at++];
        u = uv & 0xFF;
        tv = (uv >> 8) & 0xFF;
        clut = uv >> 16;
    }
    switch (code & 0x18) {
    case 0x00: w = words[at] & 0x3FF; h = (words[at] >> 16) & 0x1FF; at++; break;
    case 0x08: w = h = 1; break;
    case 0x10: w = h = 8; break;
    default: w = h = 16; break;
    }
    if (!w || !h) return at;
    int dw = GridX(w);
    Vtx q[6];
    u8 r = raw ? 128 : colour, g = raw ? 128 : colour >> 8, b = raw ? 128 : colour >> 16;
    Quad(q, x, y, x + dw, y + h, u, tv, u + w, tv + h, r, g, b);
    int gx = x - ofs_x, gy = y - ofs_y, dx, dy;
    if (view_on) { // both corners by themselves, so that neighbouring tiles share an edge
        bool fine = ViewFine(words);
        u32 to = fine ? (u16)((s16)xy + w * 8) | (u32)(u16)((s16)(xy >> 16) + h * 8) << 16 : ((xy & 0x7FF) + w & 0x7FF) | ((xy >> 16 & 0x7FF) + h & 0x7FF) << 16;
        u32 corners[2] = {xy, to};
        float fx[2], fy[2];
        if (!ViewCorners(words, corners, 2, fx, fy)) return at;
        s16 x0 = (s16)(Unit(fx[0]) + ofs_x * SUB), x1 = (s16)(Unit(fx[1]) + ofs_x * SUB), y0 = (s16)(Unit(fy[0]) + ofs_y * SUB), y1 = (s16)(Unit(fy[1]) + ofs_y * SUB);
        q[0].x = q[2].x = q[5].x = x0; q[1].x = q[3].x = q[4].x = x1;
        q[0].y = q[1].y = q[3].y = y0; q[2].y = q[4].y = q[5].y = y1;
        int hair = view_zoom > 1.01f && Gpu3ds_HasHd() ? SUB / 4 : 1; // smoothing takes from half a dot further
        for (int i = 0; textured && i < 6; i++) { // a hair inside, so that no dot is taken from the next tile
            q[i].u += i == 0 || i == 2 || i == 5 ? hair : -hair;
            q[i].v += i == 0 || i == 1 || i == 3 ? hair : -hair;
        }
        if (fine) gx = (s16)xy / 8, gy = (s16)(xy >> 16) / 8;
    }
    if (eyes && g_depth.layer >= 0 && (gx > 0 || gx + dw < 320)) {
        if (g_depth.layer < 8 || g_depth.aya <= 0) {
            u8 side = SideFlat();
            for (int i = 0; i < 6; i++) q[i].a = side;
        } else { // each corner by itself, so that the floor's tiles stay together
            q[0].a = SidePainted(gx, gy);
            q[1].a = q[3].a = SidePainted(gx + dw, gy);
            q[2].a = q[5].a = SidePainted(gx, gy + h);
            q[4].a = SidePainted(gx + dw, gy + h);
        }
    }
    int wx = gx * SUB, wy = gy * SUB;
    if (interp_on && !view_on && Halfway(words, &wx, &wy, 1, (u32)cur_tpage << 16 | clut, u | tv << 8 | w << 16 | h << 24, &dx, &dy)) {
        // Half a dot would put the middle of a dot on the very edge of a tile, and its first row or column
        // could come from the next tile in the texture: thin lines while the picture scrolls. So a hair less.
        if ((dx & SUB - 1) == SUB / 2) dx--;
        if ((dy & SUB - 1) == SUB / 2) dy--;
        for (int i = 0; i < 6; i++) move_x[i] = dx, move_y[i] = dy;
        pending_move = true;
    }
    flat_shape = sx == 2 && !(view_on && view_zoom > 1.01f);
    Emit(q, 6, textured, semi, cur_tpage, clut, textured ? CellMask(u, tv, u + w - 1, tv + h - 1) : 0);
    flat_shape = false;
    pending_move = false;
    return at;
}

// ---------------------------------------------------------------- state

void Draw_SetTexpageMode(ParamDrawTexpageMode* p) { cur_tpage = *(u16*)p & 0x1FF; }
void Draw_SetTextureWindow(unsigned mx, unsigned my, unsigned ox, unsigned oy) {
    mx &= 31; my &= 31;
    twin = (u8)~(mx * 8) | (u32)(u8)~(my * 8) << 8 | (u32)((ox & mx) * 8) << 16 |
           (u32)((oy & my) * 8) << 24;
}
void Draw_SetAreaStart(int x, int y) { if (x != ax0 || y != ay0) { ax0 = x; ay0 = y; area_ready = false; } }
void Draw_SetAreaEnd(int x, int y) { if (x != ax1 || y != ay1) { ax1 = x; ay1 = y; area_ready = false; } }
void Draw_SetOffset(int x, int y) { ofs_x = S11(x); ofs_y = S11(y); }
int Draw_SetHorizontalGrid(unsigned src, unsigned dst) {
    if (!src || !dst) return -1;
    grid_src = src;
    grid_dst = dst;
    return 0;
}
void Draw_SetMask(int set, int check) { (void)set; (void)check; }
void Draw_ResetBuffer(void) {}
void Draw_FlushBuffer(void) {}
int Draw_ExequeSync(void) { return 0; }
void Draw_PutDispEnv(DISPENV* d) { (void)d; }

void Draw_Reset(void) {
    if (!ready && !Gpu3ds_Init()) return;
    cur_tpage = 0;
    twin = TWIN_NONE;
    ofs_x = ofs_y = 0;
    ax0 = ay0 = 0;
    ax1 = VW - 1;
    ay1 = VH - 1;
    area_ready = false;
}

void Draw_DisplayEnable(unsigned on) { if (disp_on != !!on) { disp_on = on; dirty = true; } }
void Draw_DisplayArea(unsigned x, unsigned y) {
    if (disp_x != (int)x || disp_y != (int)y) { disp_x = x; disp_y = y; dirty = true; }
}
void Draw_DisplayHorizontalRange(unsigned a, unsigned b) { (void)a; (void)b; }
void Draw_DisplayVerticalRange(unsigned a, unsigned b) {
    if (b > a && b - a <= VH && disp_vert != (int)(b - a)) { disp_vert = b - a; dirty = true; }
}
void Draw_SetDisplayMode(DisplayMode* m) {
    static const u16 widths[4] = {256, 320, 512, 640};
    int w = m->horizontal_resolution_368 ? 368 : widths[m->horizontal_resolution];
    if (w != disp_w || disp_rgb24 != m->rgb24 || disp_double != m->vertical_resolution) dirty = true;
    disp_w = w;
    disp_rgb24 = m->rgb24;
    disp_double = m->vertical_resolution;
}

// ---------------------------------------------------------------- pictures in video memory

static bool Clip(const RECT* r, int* x, int* y, int* w, int* h) {
    *x = r->x & (VW - 1);
    *y = r->y & (VH - 1);
    *w = Min(r->w, VW - *x);
    *h = Min(r->h, VH - *y);
    return *w > 0 && *h > 0;
}

static bool AnyChipOnly(int x, int y, int w, int h) {
    for (int gy = y >> 5; gy <= (y + h - 1) >> 5; gy++)
        for (int gx = x >> 6; gx <= (x + w - 1) >> 6; gx++)
            if (!cpu_ok[gy][gx]) return true;
    return false;
}

void Draw_ClearImage(RECT* rect, u_char r, u_char g, u_char b) {
    int x, y, w, h;
    if (!ready || !Clip(rect, &x, &y, &w, &h)) return;
    bool overlaps_area = x <= ax1 && x + w > ax0 && y <= ay1 && y + h > ay0;
    u16 c = (u16)((r >> 3) | (g >> 3) << 5 | (b >> 3) << 10);
    if (disp_rgb24 && AnyChipOnly(x, y, w, h)) EnsureCpu(x, y, x + w, y + h);
    for (int j = y; j < y + h; j++)
        for (int i = x; i < x + w; i++) vram[j][i] = c;
    HdForget(x, y, w, h);
    InvalidateTextures(x, y, w, h);
    bool on_chip = (overlaps_area && !disp_rgb24) || AnyChipOnly(x, y, w, h);
    if (sx == 2 && x + w > 512 && !AnyChipOnly(x, y, w, h)) on_chip = false;
    if (on_chip) {
        Vtx q[6];
        Quad(q, x, y, x + w, y + h, 0, 0, 0, 0, r & 0xF8, g & 0xF8, b & 0xF8);
        Record(NULL, 0, 0, B_RAW, x, y, x + w, y + h, q, 6);
    }
    for (int gy = y >> 5; gy <= (y + h - 1) >> 5; gy++)
        for (int gx = x >> 6; gx <= (x + w - 1) >> 6; gx++) {
            bool whole = x <= gx * 64 && x + w >= gx * 64 + 64 && y <= gy * 32 && y + h >= gy * 32 + 32;
            if (whole) cpu_ok[gy][gx] = 1, gpu_ok[gy][gx] = on_chip;
            else if (!on_chip) gpu_ok[gy][gx] = 0;
        }
    area_ready = false;
    dirty = true;
}

static void WriteVram(int x, int y, int w, int h, const u16* src, int stride) {
    // Movies arrive in narrow strips and are shown from the CPU copy, so fetch
    // what was drawn there once instead of handing every strip to the chip.
    if (disp_rgb24 && AnyChipOnly(x, y, w, h)) EnsureCpu(x, y, x + w, y + h);
    if (!disp_rgb24 && !AnyChipOnly(x, y, w, h)) { // often the same colours again: nothing to do
        int j = 0;
        while (j < h && !memcmp(&vram[y + j][x], src + j * stride, w * 2)) j++;
        if (j == h) { g_port.same_uploads++; HdSame(x, y, w, h); return; }
    }
    g_port.uploads++;
    HdUploaded(x, y, w, h);
    for (int j = 0; j < h; j++) memcpy(&vram[y + j][x], src + j * stride, w * 2);
    InvalidateTextures(x, y, w, h);
    if (AnyChipOnly(x, y, w, h)) { // drawn there before: keep the chip's copy going
        BlitToChip(x, y, w, h, &vram[y][x], VW);
        for (int gy = y >> 5; gy <= (y + h - 1) >> 5; gy++)
            for (int gx = x >> 6; gx <= (x + w - 1) >> 6; gx++)
                if (x <= gx * 64 && x + w >= gx * 64 + 64 && y <= gy * 32 && y + h >= gy * 32 + 32)
                    cpu_ok[gy][gx] = gpu_ok[gy][gx] = 1;
    } else {
        for (int gy = y >> 5; gy <= (y + h - 1) >> 5; gy++)
            for (int gx = x >> 6; gx <= (x + w - 1) >> 6; gx++) gpu_ok[gy][gx] = 0;
    }
    area_ready = false;
    if (x < disp_x + disp_w * (disp_rgb24 ? 3 : 2) / 2 && x + w > disp_x &&
        y < disp_y + disp_vert * (disp_double ? 2 : 1) && y + h > disp_y) dirty = true;
}

void Draw_LoadImage(RECT* rect, u_long* p) {
    int x, y, w, h;
    if (ready && Clip(rect, &x, &y, &w, &h)) WriteVram(x, y, w, h, (const u16*)p, rect->w);
}

void Draw_StoreImage(RECT* rect, u_long* p) {
    int x, y, w, h;
    if (!ready || !Clip(rect, &x, &y, &w, &h)) return;
    EnsureCpu(x, y, x + w, y + h);
    for (int j = 0; j < h; j++) memcpy((u16*)p + j * rect->w, &vram[y + j][x], w * 2);
}

void Draw_MoveImage(RECT* rect, unsigned dx, unsigned dy) {
    int x, y, w, h;
    if (!ready || !Clip(rect, &x, &y, &w, &h)) return;
    dx &= VW - 1;
    dy &= VH - 1;
    w = Min(w, VW - (int)dx);
    h = Min(h, VH - (int)dy);
    EnsureCpu(x, y, x + w, y + h);
    u16* tmp = malloc(w * h * 2);
    if (!tmp) return;
    for (int j = 0; j < h; j++) memcpy(tmp + j * w, &vram[y + j][x], w * 2);
    WriteVram(dx, dy, w, h, tmp, w);
    free(tmp);
}

void Gpu3ds_Read(int x, int y, int w, int h, u16* out) {
    EnsureCpu(x, y, x + w, y + h);
    for (int j = 0; j < h; j++) memcpy(out + j * w, &vram[y + j][x], w * 2);
}

void Gpu3ds_ReadSharp(int x, int y, int w, int h, u16* out) {
    Gpu3ds_Submit(false);
    WaitChip();
    int r0 = y * sx & ~7, r1 = ((y + h) * sx + 7) & ~7;
    u32 bytes = (r1 - r0) * TW * 2;
    u16* mem = readback + r0 * TW;
    GSPGPU_InvalidateDataCache(mem, bytes);
    ChipIdle();
    C3D_SyncTextureCopy((u32*)((u16*)vram_tex.data + r0 * TW), 0, (u32*)mem, 0, bytes, 8);
    WaitChip(); // as in EnsureCpu: that wait can end early
    GSPGPU_InvalidateDataCache(mem, bytes);
    for (int py = y * sx; py < (y + h) * sx; py++) {
        const u16* line = readback + (py >> 3) * TW * 8;
        const u8* m = morton[py & 7];
        for (int px = x * sx; px < (x + w) * sx; px++) *out++ = FromPica(line[(px >> 3) * 64 + m[px & 7]]);
    }
}

// ---------------------------------------------------------------- hand-over to the chip

// w, h: units across the whole target; top: first line shown in it
static void SetSpace(float w, float h, float top, bool screen) {
    if (screen) { // the screens are mounted on their side
        C3D_FVUnifSet(GPU_VERTEX_SHADER, u_rowx, 0, -2.0f / (h * SUB), 0, 1);
        C3D_FVUnifSet(GPU_VERTEX_SHADER, u_rowy, -2.0f / (w * SUB), 0, 0, 1);
    } else {
        C3D_FVUnifSet(GPU_VERTEX_SHADER, u_rowx, 2.0f / (w * SUB), 0, 0, -1);
        C3D_FVUnifSet(GPU_VERTEX_SHADER, u_rowy, 0, -2.0f / (h * SUB), 0, 1 + 2 * top / h);
    }
}

static void SetPlace(const Batch* b, int hd_was) { // a texture that holds a part of the page only
    if (b->tex && (b->ox || b->oy)) C3D_FVUnifSet(GPU_VERTEX_SHADER, u_uvs, 1.0f / (b->tw * SUB), -1.0f / (b->th * SUB), -(float)b->ox / b->tw, 1 + (float)b->oy / b->th);
    // The picture has 5 bits a colour, and the chip cuts off the rest. Smoothed dots lie in between, so dark
    // places would become darker and take on a tint. This rounds them: 8 times the 5 bits, and half a step.
    if (!b->hd && !hd_was) return;
    C3D_TexEnv* env = C3D_GetTexEnv(1);
    C3D_TexEnvInit(env);
    if (b->hd != 1 || b->blend != B_OPAQUE) return;
    C3D_TexEnvSrc(env, C3D_RGB, GPU_PREVIOUS, GPU_CONSTANT, GPU_CONSTANT);
    C3D_TexEnvOpRgb(env, GPU_TEVOP_RGB_SRC_COLOR, GPU_TEVOP_RGB_SRC_COLOR, GPU_TEVOP_RGB_SRC_ALPHA);
    C3D_TexEnvFunc(env, C3D_RGB, GPU_MULTIPLY_ADD);
    C3D_TexEnvColor(env, 0x04F8F8F8);
}
static void SetTexture(C3D_Tex* tex, float tw, float th) {
    C3D_TexEnv* env = C3D_GetTexEnv(0);
    C3D_TexEnvInit(env);
    if (tex) {
        C3D_TexBind(0, tex);
        C3D_TexEnvSrc(env, C3D_RGB, GPU_TEXTURE0, GPU_PRIMARY_COLOR, 0);
        C3D_TexEnvFunc(env, C3D_RGB, GPU_MODULATE);
        C3D_TexEnvScale(env, C3D_RGB, GPU_TEVSCALE_2);
        C3D_TexEnvSrc(env, C3D_Alpha, GPU_TEXTURE0, 0, 0);
        C3D_TexEnvFunc(env, C3D_Alpha, GPU_REPLACE);
        C3D_FVUnifSet(GPU_VERTEX_SHADER, u_uvs, 1 / (tw * SUB), -1 / (th * SUB), 0, 1);
    } else {
        C3D_TexEnvSrc(env, C3D_Both, GPU_PRIMARY_COLOR, 0, 0);
        C3D_TexEnvFunc(env, C3D_Both, GPU_REPLACE);
    }
}

static void SetBlend(int mode) {
    C3D_AlphaTest(mode != B_RAW, GPU_GREATER, 0);
    switch (mode) {
    case B_HALF:
        C3D_BlendingColor(0x80000000);
        C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_CONSTANT_ALPHA, GPU_ONE_MINUS_CONSTANT_ALPHA, GPU_ONE, GPU_ZERO);
        break;
    case B_ADD:
    case B_QUARTER: // the colour was divided by four when it was recorded
        C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ONE, GPU_ONE, GPU_ZERO);
        break;
    case B_SUB:
        C3D_AlphaBlend(GPU_BLEND_REVERSE_SUBTRACT, GPU_BLEND_ADD, GPU_ONE, GPU_ONE, GPU_ONE, GPU_ZERO);
        break;
    default:
        C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
    }
}

static void SetCommon(void) {
    C3D_BindProgram(&program);
    C3D_AttrInfo* attr = C3D_GetAttrInfo();
    AttrInfo_Init(attr);
    AttrInfo_AddLoader(attr, 0, GPU_SHORT, 2);
    AttrInfo_AddLoader(attr, 1, GPU_SHORT, 2);
    AttrInfo_AddLoader(attr, 2, GPU_UNSIGNED_BYTE, 4);
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
    C3D_CullFace(GPU_CULL_NONE);
    for (int i = 1; i < 6; i++) C3D_TexEnvInit(C3D_GetTexEnv(i));
}

static Stage* movie_stage;
// The touch screen's picture, twice: the chip may still be drawing from one while
// the other is painted. A half-painted one would stay up while a save is written.
static C3D_Tex panel_tex[2];
static int panel_cur;
static bool panel_sent;
static struct { s16 x0, y0, x1, y1; } panel_old[2]; // what each still has to be given
static C3D_RenderTarget* bottom_target;
static bool bottom_on, bottom_mirror, bottom_dirty;

// 24-bit pictures (movies) come straight from the CPU copy.
static void PrepareMovie(int w, int h) {
    movie_stage = GetStage();
    if (!movie_stage) return;
    u16* base = movie_stage->tex.data;
    w = Min(w, 512);
    for (int y = 0; y < h; y++) {
        const u8* s = (const u8*)&vram[(disp_y + y) & (VH - 1)][disp_x];
        const u8* m = morton[y & 7];
        u16* line = base + (y >> 3) * 512 * 8;
        for (int x = 0; x < w; x++, s += 3)
            line[(x >> 3) * 64 + m[x & 7]] =
                (u16)((s[0] >> 3) << 11 | (s[1] >> 3) << 6 | (s[2] >> 3) << 1 | 1);
    }
}

bool Gpu3ds_Dirty(void) { return dirty; }

// A rectangle showing w x h dots of a picture that starts at u0, v0. Smoothed
// ones stop half a dot short of the sides, where the next picture begins.
static void PictureQuad(Vtx* q, float x, float y, float dw, float dh, int u0, int v0, int w, int h, bool smooth) {
    static const u8 right[6] = {0, 1, 0, 1, 1, 0}, low[6] = {0, 0, 1, 0, 1, 1};
    int in = smooth ? SUB / 2 : 0;
    for (int i = 0; i < 6; i++)
        q[i] = (Vtx){(s16)((x + right[i] * dw) * SUB), (s16)((y + low[i] * dh) * SUB),
                     (s16)((u0 + right[i] * w) * SUB + (right[i] ? -in : in)),
                     (s16)((v0 + low[i] * h) * SUB + (low[i] ? -in : in)), 128, 128, 128, 255};
}

void Gpu3ds_BottomStart(void) {
    if (!bottom_target) {
        for (int i = 0; i < 2; i++) {
            if (!C3D_TexInit(&panel_tex[i], 512, 256, GPU_RGB565)) return;
            memset(panel_tex[i].data, 0, panel_tex[i].size);
            C3D_TexSetFilter(&panel_tex[i], GPU_NEAREST, GPU_NEAREST);
            panel_old[i].x0 = panel_old[i].y0 = 512;
        }
        bottom_target = C3D_RenderTargetCreate(240, 320, GPU_RB_RGBA8, -1);
        if (!bottom_target) return;
    }
    C3D_RenderTargetSetOutput(
        bottom_target, GFX_BOTTOM, GFX_LEFT,
        GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGBA8) | GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB565));
    bottom_on = bottom_dirty = true;
}
void Gpu3ds_BottomStop(void) {
    if (!bottom_on) return;
    bottom_on = false;
    WaitChip();
    C3D_RenderTargetDetachOutput(bottom_target);
}
void Gpu3ds_MirrorBottom(bool on) { bottom_mirror = on; bottom_dirty = true; }
bool Gpu3ds_BottomDirty(void) { return bottom_on && bottom_dirty; }
void Gpu3ds_Panel(const u16* src, int x0, int y0, int x1, int y1) {
    if (!bottom_on) return;
    for (int i = 0; i < 2; i++) {
        panel_old[i].x0 = Min(panel_old[i].x0, x0); panel_old[i].y0 = Min(panel_old[i].y0, y0);
        panel_old[i].x1 = Max(panel_old[i].x1, x1); panel_old[i].y1 = Max(panel_old[i].y1, y1);
    }
    if (panel_sent) panel_cur ^= 1, panel_sent = false;
    x0 = panel_old[panel_cur].x0; y0 = panel_old[panel_cur].y0; x1 = panel_old[panel_cur].x1; y1 = panel_old[panel_cur].y1;
    panel_old[panel_cur].x0 = panel_old[panel_cur].y0 = 512;
    panel_old[panel_cur].x1 = panel_old[panel_cur].y1 = 0;
    u16* base = panel_tex[panel_cur].data;
    for (int y = y0; y < y1; y++) {
        const u16* row = src + y * 320;
        const u8* m = morton[y & 7];
        u16* line = base + (y >> 3) * 512 * 8;
        for (int x = x0; x < x1; x++) line[(x >> 3) * 64 + m[x & 7]] = row[x];
    }
    bottom_dirty = true;
}

static void UseShapes(Vtx* v) {
    C3D_BufInfo* buf = C3D_GetBufInfo();
    BufInfo_Init(buf);
    BufInfo_Add(buf, v, sizeof(Vtx), 3, 0x210);
}

// Draws a list of batches; top and lines: the part of video memory the target holds.
// The console's chip fails in the last rows of a 1024-line target (they stay
// unpainted, and it can stop for good), which emulators do not show. So nothing
// is drawn there: the chip is given a 512-line window on the big copy, moved to
// where each batch is, and its viewport is the batch's own rectangle, so shapes
// that reach far outside the picture are cut at the picture's edge.
// Viewports also stay below 512 dots across and up: the chip's position field may
// be a signed one of 10 bits, and emulators would not show that either.
// down: lines from the top of the target to where the picture starts.
#define WINDOW 512
static void DrawBatches(const Batch* list, u32 n, int top, int lines, int cols, bool windowed, int down, float eye) {
    C3D_Tex* tex = (C3D_Tex*)-1;
    int hd_was = 0, blend = -1, ox0 = -1, ox1 = -1, or0 = -1, or1 = -1, base = windowed ? -1 : 0;
    for (u32 i = 0; i < n; i++) {
        const Batch* b = &list[i];
        int x0 = b->x0 * sx, x1 = Min(b->x1, cols) * sx;
        int r0 = Max(b->y0 - top, 0) * sx, last = Min(b->y1 - top, lines) * sx;
        if (x0 >= x1 || r0 >= last) continue;
        if (eye != 0 && b->blend == B_RAW && !b->tex) continue; // it would wipe what shows through at the edges
        if (b->tex != tex || b->hd != hd_was || (b->hd && b->blend != blend)) {
            if (b->hd) C3D_TexSetFilter(b->tex, b->hd == 2 ? GPU_NEAREST : GPU_LINEAR, b->hd == 2 ? GPU_NEAREST : GPU_LINEAR);
            SetTexture(tex = b->tex, b->tw, b->th);
            SetPlace(b, hd_was);
            hd_was = b->hd;
        }
        if (b->blend != blend) SetBlend(blend = b->blend);
        for (int r1; r0 < last; r0 = r1) {
            if (windowed && (base < 0 || r0 < base || last > base + WINDOW)) {
                int at = Min(r0 & ~7, TH - WINDOW);
                if (at != base) {
                    C3D_FrameBuf fb = vram_target->frameBuf;
                    fb.colorBuf = (u16*)fb.colorBuf + at * TW;
                    fb.height = WINDOW;
                    C3D_SetFrameBuf(&fb);
                    base = at;
                    ox0 = -1;
                }
            }
            r1 = Min(last, base + WINDOW);
            if (x0 != ox0 || x1 != ox1 || r0 != or0 || r1 != or1) {
                float w = x1 - x0, h = r1 - r0;
                int y0 = WINDOW - (r1 - base) - down;
                float unit = 2.0f * sx / (w * SUB);
                C3D_SetViewport(x0, y0, x1 - x0, r1 - r0);
                C3D_SetScissor(GPU_SCISSOR_NORMAL, x0, y0, x1, y0 + r1 - r0);
                C3D_FVUnifSet(GPU_VERTEX_SHADER, u_rowx, unit, 0, unit * eye, -1 - 2 * x0 / w - 128 * unit * eye);
                C3D_FVUnifSet(GPU_VERTEX_SHADER, u_rowy, 0, -2.0f * sx / (h * SUB), 0, 1 + 2 * (top * sx + r0) / h);
                ox0 = x0; ox1 = x1; or0 = r0; or1 = r1;
            }
            C3D_DrawArrays(GPU_TRIANGLES, b->first, b->count);
        }
    }
    if (hd_was) C3D_TexEnvInit(C3D_GetTexEnv(1));
}

// The PS1 picture at its right shape (4:3 for 240 lines), as tall as the screen.
static void Place(int w, int h, int screen_w, float* x, float* y, float* dw, float* dh) {
    int lines = disp_double ? h / 2 : h;
    float zoom = lines >= 200 ? 240.0f / lines : 1;
    (void)w; // every width fills the same 4:3 picture
    *dw = 320 * zoom * screen_w / 400;
    *dh = lines * zoom;
    *x = (screen_w - *dw) / 2;
    *y = (240 - *dh) / 2;
}

static void DrawTop(C3D_RenderTarget* t, C3D_Tex* tex, float tw, float th, int first) {
    if (!t) t = sx == 2 ? top_wide_target : top_target;
    C3D_RenderTargetClear(t, C3D_CLEAR_COLOR, 0, 0);
    C3D_FrameDrawOn(t);
    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
    if (!tex) return;
    SetSpace(sx == 2 ? 800 : 400, 240, 0, true);
    C3D_TexSetFilter(tex, GPU_LINEAR, GPU_LINEAR);
    SetTexture(tex, tw, th);
    SetBlend(B_RAW);
    C3D_DrawArrays(GPU_TRIANGLES, first, 6);
    if (tex != &mid_tex && tex != &eye_tex) C3D_TexSetFilter(tex, GPU_NEAREST, GPU_NEAREST);
}

// Draws the list once more, for the right eye. Where that uncovers something
// which was never painted, the left eye's picture shows through.
static void DrawEye(u32 behind) {
    int x0 = 512, y0 = 512, x1 = 0, y1 = 0;
    for (u32 i = 0; i < nbatches; i++) {
        const Batch* b = &cur_batches[i];
        if (b->x1 > 512 || b->y1 > 512) continue;
        x0 = Min(x0, b->x0); x1 = Max(x1, b->x1); y0 = Min(y0, b->y0); y1 = Max(y1, b->y1);
    }
    if (x0 >= x1 || y0 >= y1) return;
    C3D_FrameDrawOn(eye_target);
    if (eye_begun != pair_frame) {
        eye_begun = pair_frame;
        Quad(vbuf[vcur] + behind, x0, y0, x1, y1, x0, y0, x1, y1, 128, 128, 128);
        C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
        SetSpace(512, 512, 0, false);
        SetBlend(B_RAW);
        SetTexture(&vram_tex, TW, TH);
        C3D_DrawArrays(GPU_TRIANGLES, behind, 6);
    }
    DrawBatches(cur_batches, nbatches, 0, 512, 512, false, 0, eye_strength);
    for (int row = y0 >> 5; row <= (y1 - 1) >> 5; row++) eye_ok[row] = true;
}

static void Begun(void) {
    gpu_done = frame_no - 1;
    if (mid_sent) mid_sent = false, held = NONE;
    g_port.gpu_us += (u64)(C3D_GetDrawingTime() * 1000.0f);
}

void Gpu3ds_Submit(bool present) {
    if (!ready || (!present && !nbatches)) return;
    static bool inside;
    if (inside) return;
    int h = Min(disp_vert * (disp_double ? 2 : 1), 480), w = disp_w;
    bool show = present && disp_on;
    if (show) {
        if (disp_rgb24) {
            int bytes_w = Min(w * 3 / 2, VW - disp_x);
            EnsureCpu(disp_x, disp_y, disp_x + bytes_w, Min(disp_y + Min(h, 256), VH));
            PrepareMovie(w, Min(h, 256));
        } else {
            EnsureChip(disp_x, disp_y, Min(disp_x + w, VW), Min(disp_y + h, VH));
        }
    }
    inside = true;
    u64 t0 = svcGetSystemTick();
    DropMid(); // its list is about to be written over
    bool whole = present && nbatches && interp_on && pair_whole && pair_matches && !disp_rgb24 && disp_on;
    pair_whole = false;
    Vtx* v = vbuf[vcur];
    u32 pfirst = nverts;
    if (show) {
        float x, y, dw, dh;
        Place(w, h, sx == 2 ? 800 : 400, &x, &y, &dw, &dh);
        if (disp_rgb24) PictureQuad(v + nverts, x, y, dw, dh, 0, 0, w, Min(h, 256), true);
        else PictureQuad(v + nverts, x, y, dw, dh, disp_x * sx, disp_y * sx, w * sx, h * sx, true);
        nverts += 6;
    }
    u32 ufirst = nverts; // what lies behind the right eye's picture
    nverts += 6;
    bool bottom = present && bottom_on;
    u32 bfirst = nverts;
    if (bottom) {
        Quad(v + nverts, 0, 0, 320, 240, 0, 0, 320, 240, 128, 128, 128);
        nverts += 6;
        int shown = Min(h, h > 256 ? h : 224);
        PictureQuad(v + nverts, 0, 0, 320, Min(h, 224), disp_x * sx, disp_y * sx, w * sx, shown * sx, false);
        // In the sharp mode each dot is two by two; take one of them, so that small letters stay crisp.
        if (sx == 2) for (int i = 0; i < 6; i++) v[nverts + i].u -= SUB / 2, v[nverts + i].v -= SUB / 2;
        nverts += 6;
    }

    const char* was = g_where;
    g_where = present ? "handing over a picture" : "handing over drawing";
    ChipIdle();
    if (bottom) MakeFast(), HdWork();
    C3D_FrameBegin(0); // waits until the last list is done
    g_where = "writing the chip's list";
    Begun();
    SetCommon();
    UseShapes(v);

    if (nbatches) {
        C3D_FrameDrawOn(vram_target);
        last_list = (LastList){cur_batches, v, nbatches, nverts, 0, VH, VW / sx, TH, sx};
        DrawBatches(cur_batches, nbatches, 0, VH, VW / sx, true, 0, 0);
        if (eyes) DrawEye(ufirst);
    }
    if (present) {
        bool both = eyes && show && !disp_rgb24 && disp_x + w <= 512 && disp_y + h <= 512;
        for (int row = disp_y >> 5; both && row <= (disp_y + h - 1) >> 5; row++) both = eye_ok[row];
        for (int e = 0; e <= eyes; e++) {
            C3D_RenderTarget* t = e ? top_right_target : NULL;
            if (show && disp_rgb24) DrawTop(t, movie_stage ? &movie_stage->tex : NULL, 512, 256, pfirst);
            else if ((e || rocking) && both) DrawTop(t, &eye_tex, 512, 512, pfirst);
            else DrawTop(t, show ? &vram_tex : NULL, TW, TH, pfirst);
        }
    }
    if (bottom) {
        C3D_FrameDrawOn(bottom_target);
        C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
        SetSpace(320, 240, 0, true);
        SetBlend(B_RAW);
        SetTexture(&panel_tex[panel_cur], 512, 256);
        panel_sent = true;
        C3D_DrawArrays(GPU_TRIANGLES, bfirst, 6);
        if (bottom_mirror && show && !disp_rgb24) {
            SetTexture(&vram_tex, TW, TH);
            C3D_DrawArrays(GPU_TRIANGLES, bfirst + 6, 6);
        }
        bottom_dirty = false;
    }
    C3D_FrameEnd(0);
    g_where = was;
    float usage = C3D_GetCmdBufUsage();
    if (usage > g_port.list_peak) g_port.list_peak = usage;
    g_port.batches += nbatches;
    g_port.verts += nverts;
    if (present) dirty = false;
    if (whole) {
        mid_ready = true;
        mid_buf = vcur;
        mid_batches = nbatches;
        held = frame_no;
    }
    vcur ^= 1;
    nverts = nbatches = 0;
    frame_no++;
    inside = false;
    g_port.submit_us += Us(svcGetSystemTick() - t0);
}

bool Gpu3ds_MidReady(void) { return mid_ready; }

// Draws and shows the picture between the one on screen and the one that was
// just drawn at line `top` of video memory.
void Gpu3ds_SubmitMid(int top) {
    if (!mid_ready || disp_rgb24 || !disp_on || top < 0) return;
    int h = Min(disp_vert * (disp_double ? 2 : 1), 256), w = disp_w;
    u64 t0 = svcGetSystemTick();
    const char* was = g_where;
    g_where = "handing over a halfway picture";
    ChipIdle();
    C3D_FrameBegin(0);
    Begun();
    draw_ms = C3D_GetDrawingTime();
    held = frame_no - 1; // the list's textures: kept until this one is done as well
    mid_ready = false;
    mid_sent = true;
    float x, y, dw, dh;
    Place(w, h, sx == 2 ? 800 : 400, &x, &y, &dw, &dh);
    w = Min(w, 512);
    Quad(qbuf, 0, top, w, top + h, 0, top * sx, w * sx, (top + h) * sx, 128, 128, 128);
    PictureQuad(qbuf + 6, x, y, dw, dh, 0, 0, w * sx, h * sx, true);
    SetCommon();
    C3D_FrameDrawOn(mid_target);
    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
    // Start from the finished picture, for anything the list does not cover.
    UseShapes(qbuf);
    SetSpace((float)TW / sx, 512.0f / sx, top, false);
    SetBlend(B_RAW);
    SetTexture(&vram_tex, TW, TH);
    C3D_DrawArrays(GPU_TRIANGLES, 0, 6);
    UseShapes(mbuf[mid_buf]);
    last_list = (LastList){batch_lists[mid_buf], mbuf[mid_buf], mid_batches, MAX_VERTS, top, h, w, 512, sx};
    DrawBatches(batch_lists[mid_buf], mid_batches, top, h, w, false, 0, 0);
    if (eyes) { // the same for the right eye, below it
        Quad(qbuf + 12, 0, top + 256, w, top + 256 + h, 0, top, w, top + h, 128, 128, 128);
        PictureQuad(qbuf + 18, x, y, dw, dh, 0, 256, w, h, true);
        UseShapes(qbuf);
        C3D_SetViewport(0, 0, 1024, 512);
        C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
        SetSpace(1024, 512, top, false);
        SetBlend(B_RAW);
        SetTexture(&vram_tex, TW, TH);
        C3D_DrawArrays(GPU_TRIANGLES, 12, 6);
        UseShapes(mbuf[mid_buf]);
        DrawBatches(batch_lists[mid_buf], mid_batches, top, h, w, false, 256, eye_strength);
    }
    UseShapes(qbuf);
    DrawTop(NULL, &mid_tex, 1024, 512, eyes && rocking ? 18 : 6);
    if (eyes) DrawTop(top_right_target, &mid_tex, 1024, 512, 18);
    C3D_FrameEnd(0);
    g_where = was;
    float usage = C3D_GetCmdBufUsage();
    if (usage > g_port.list_peak) g_port.list_peak = usage;
    frame_no++;
    g_port.mids++;
    g_port.submit_us += Us(svcGetSystemTick() - t0);
}
float Gpu3ds_DrawMs(void) { return C3D_GetDrawingTime(); }

void Gpu3ds_ReadMid(int x, int y, int w, int h, u16* out) { // tests
    WaitChip();
    GSPGPU_InvalidateDataCache(readback, 1024 * 1024);
    ChipIdle();
    C3D_SyncTextureCopy((u32*)mid_tex.data, 0, (u32*)readback, 0, 1024 * 1024, 8);
    WaitChip();
    GSPGPU_InvalidateDataCache(readback, 1024 * 1024);
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) {
            int px = (x + i) * sx, py = (y + j) * sx;
            out[j * w + i] = FromPica(readback[(py >> 3) * 1024 * 8 + (px >> 3) * 64 + morton[py & 7][px & 7]]);
        }
}

void Gpu3ds_ReadEye(int x, int y, int w, int h, u16* out) { // tests
    WaitChip();
    GSPGPU_InvalidateDataCache(readback, 512 * 1024);
    ChipIdle();
    C3D_SyncTextureCopy((u32*)eye_tex.data, 0, (u32*)readback, 0, 512 * 1024, 8);
    WaitChip();
    GSPGPU_InvalidateDataCache(readback, 512 * 1024);
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) {
            int px = x + i, py = y + j;
            out[j * w + i] = FromPica(readback[(py >> 3) * 512 * 8 + (px >> 3) * 64 + morton[py & 7][px & 7]]);
        }
}

void Gpu3ds_Poison(void) { // tests: graphics memory keeps what the last program left there
    WaitChip();
    for (int i = 0; i < TW * TH; i++) readback[i] = (u16)((i * 2654435761u >> 16) | 1);
    GSPGPU_FlushDataCache(readback, TW * TH * 2);
    ChipIdle();
    C3D_SyncTextureCopy((u32*)readback, 0, (u32*)vram_tex.data, 0, TW * TH * 2, 8);
    WaitChip();
}

bool Gpu3ds_GetWide(void) { return sx == 2; }

void Gpu3ds_SetWide(bool on) {
    if (!ready || on == (sx == 2) || (on && eyes)) return;
    EnsureCpu(0, 0, VW, VH); // everything drawn so far, at the old size
    Gpu3ds_Submit(false);
    DropMid();
    memset(gpu_ok, 0, sizeof gpu_ok);
    C3D_RenderTarget *from = sx == 2 ? top_wide_target : top_target,
                     *to = on ? top_wide_target : top_target;
    C3D_RenderTargetDetachOutput(from);
    gfxSetWide(on);
    sx = on ? 2 : 1;
    C3D_RenderTargetSetOutput(
        to, GFX_TOP, GFX_LEFT,
        GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGBA8) | GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB565));
    area_ready = false;
    dirty = true;
}

// ---------------------------------------------------------------- the 3D screen
bool Gpu3ds_GetEyes(void) { return eyes; }
void Gpu3ds_Rock(float side) {
    rocking = eyes;
    eye_strength = side > -0.01f && side < 0.01f ? 0.01f : side;
}
bool Gpu3ds_SetEyes(float strength) {
    rocking = false;
    bool on = strength > 0 && eye_target;
    eye_strength = strength > 1 ? 1 : strength;
    if (!ready || on == eyes) return eyes;
    Gpu3ds_SetWide(false); // the screen has one or the other
    Gpu3ds_Submit(false);
    DropMid();
    WaitChip();
    memset(eye_ok, 0, sizeof eye_ok);
    eye_begun = 0;
    if (on) {
        gfxSet3D(true);
        C3D_RenderTargetSetOutput(
            top_right_target, GFX_TOP, GFX_RIGHT,
            GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGBA8) | GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB565));
    } else {
        C3D_RenderTargetDetachOutput(top_right_target);
        gfxSet3D(false);
    }
    eyes = on;
    dirty = true;
    return eyes;
}
