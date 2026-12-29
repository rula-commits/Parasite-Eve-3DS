#include <unistd.h>
// Draws made-up scenes with the 3DS renderer and with PsyZ's software one, and
// compares them. Needs no game data. Results: sdmc:/parasite-eve/selftest.txt
#include <3ds.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <psyz.h>
#define PS1_RECT RECT
#include "platform/rasterizer.h"
#include <libgpu.h>
#include <psyz/video.h>
#include "port_3ds.h"
void Port_ScreenStart(void);
PsyzDitherMode Psyz_VideoGetDitheringMode(void) { return PSYZ_DITHER_OFF; }
void Psyz_SpuInit(void) {}
void Psyz_SpuPullSamples(short* o, int n) { (void)o; (void)n; }
void Psyz_PadsSet(int p, const char* b, int n) { (void)p; (void)b; (void)n; }
PsyzControllerKind Psyz_PadsSetKind(int a, int b, PsyzControllerKind k) { (void)a; (void)b; return k; }

#undef MAX
#define MAX(a, b) ((a) > (b) ? (a) : (b))
static u32 seed = 12345;
static u32 Rnd(u32 n) { seed = seed * 1103515245 + 12345; return (seed >> 12) % n; }
#define BOTH(hw, sw) do { hw; sw; } while (0)

static void Load(int x, int y, int w, int h, u16* d) {
    RECT r = {x, y, w, h};
    BOTH(Draw_LoadImage(&r, (u_long*)d), software_rasterizer.load_image(&r, (u_long*)d));
}
static void Clear(int x, int y, int w, int h, int r, int g, int b) {
    RECT q = {x, y, w, h};
    BOTH(Draw_ClearImage(&q, r, g, b), software_rasterizer.clear_image(&q, r, g, b));
}
static void Area(int x0, int y0, int x1, int y1) {
    BOTH((Draw_SetAreaStart(x0, y0), Draw_SetAreaEnd(x1, y1), Draw_SetOffset(x0, y0)),
         (software_rasterizer.area_start(x0, y0), software_rasterizer.area_end(x1, y1), software_rasterizer.offset(x0, y0)));
}
static void Page(u32 m) { u32 a = m; BOTH(Draw_SetTexpageMode((void*)&a), software_rasterizer.texpage_mode((void*)&a)); }
static void Prim(u32* w, int n) { BOTH(Draw_PushPrim((u_long*)w, n), software_rasterizer.push_prim((u_long*)w, n)); }
static u32 XY(int x, int y) { return (x & 0xFFFF) | (u32)y << 16; }
static u32 Col(void) { return Rnd(1 << 24); }

static u16 a[320 * 240], *b;
static FILE* out;
static int failed;

static void Compare(const char* name, int y0, double limit) {
    Gpu3ds_Read(0, y0, 320, 240, a);
    const u16* v = SoftwareRasterizer_GetVram();
    int far = 0, any = 0, worst = 0;
    for (int y = 0; y < 240; y++)
        for (int x = 0; x < 320; x++) {
            u16 p = a[y * 320 + x], q = v[(y + y0) * 1024 + x];
            int d = 0;
            for (int s = 0; s < 15; s += 5) d = MAX(d, abs((p >> s & 31) - (q >> s & 31)));
            any += d > 0;
            far += d > 2;
            worst = MAX(worst, d);
        }
    double pct = far * 100.0 / (320 * 240);
    bool ok = pct <= limit;
    failed += !ok;
    fprintf(out, "%s %-22s different %.2f%%, clearly different %.3f%% (limit %.2f%%), worst %d\n",
            ok ? "PASS" : "FAIL", name, any * 100.0 / (320 * 240), pct, limit, worst);
    printf("%s %s %.3f%%\n", ok ? "PASS" : "FAIL", name, pct);
    char path[100];
    for (int k = 0; k < 2 && !ok; k++) {
        snprintf(path, sizeof path, "sdmc:/parasite-eve/%s-%s.raw", name, k ? "reference" : "3ds");
        FILE* f = fopen(path, "wb");
        for (int y = 0; y < 240 && f; y++) fwrite(k ? &v[(y + y0) * 1024] : &a[y * 320], 2, 320, f);
        if (f) fclose(f);
    }
}
static void Begin(int y0) {
    Area(0, y0, 319, y0 + 239);
    Clear(0, y0, 320, 240, 24, 40, 64);
}

static void Scenes(int y0, const char* tag) {
    char n[40];
#define NAME(s) (snprintf(n, sizeof n, "%s%s", s, tag), n)
    Begin(y0);
    for (int i = 0; i < 60; i++) {
        u32 w[8] = {0x20000000 | Col(), XY(Rnd(320), Rnd(240)), XY(Rnd(320), Rnd(240)), XY(Rnd(320), Rnd(240))};
        Prim(w, 4);
        u32 g[8] = {0x38000000 | Col(), XY(Rnd(360) - 20, Rnd(240)), Col(), XY(Rnd(320), Rnd(240)), Col(), XY(Rnd(320), Rnd(240)), Col(), XY(Rnd(320), Rnd(240))};
        Prim(g, 8);
    }
    Compare(NAME("shapes"), y0, 1.5);

    Begin(y0);
    for (int i = 0; i < 300; i++) { // 16x16 background tiles, 4-bit and 8-bit
        int deep = i & 1;
        Page(0xE1000000 | (deep ? 0x8C : 0x0A));
        u32 w[3] = {0x7C808080, XY((i % 20) * 16, i / 20 * 16), (Rnd(16) * 16) | (Rnd(16) * 16) << 8 | (u32)((deep ? 480 + Rnd(4) : 490 + Rnd(4)) << 6 | (deep ? 0 : Rnd(8))) << 16};
        Prim(w, 3);
    }
    Compare(NAME("tiles"), y0, 0.0);

    for (int abr = 0; abr < 4; abr++) {
        Begin(y0);
        for (int i = 0; i < 40; i++) {
            u32 r[3] = {0x60000000 | Col(), XY(Rnd(300), Rnd(220)), XY(20 + Rnd(60), 20 + Rnd(60))};
            Prim(r, 3);
        }
        Page(0xE100000A | abr << 5);
        for (int i = 0; i < 30; i++) {
            u32 r[3] = {0x62000000 | Col(), XY(Rnd(300), Rnd(220)), XY(20 + Rnd(60), 20 + Rnd(60))};
            Prim(r, 3);
            u32 t[4] = {0x66000000 | (Col() & 0x7F7F7F), XY(Rnd(300), Rnd(220)), (u32)((490 + Rnd(4)) << 6 | Rnd(8)) << 16 | Rnd(128) | Rnd(128) << 8, XY(16 + Rnd(64), 16 + Rnd(64))};
            Prim(t, 4);
        }
        char k[20];
        snprintf(k, sizeof k, "blend%d", abr);
        Compare(NAME(k), y0, abr == 3 ? 2.5 : 1.0); // the chip rounds quarters differently
    }

    Begin(y0);
    for (int i = 0; i < 40; i++) { // textured quads, some mirrored
        int x = Rnd(260), y = Rnd(180), s = 32 + Rnd(60), u = Rnd(128), v = Rnd(128), flip = Rnd(2);
        u32 cl = (490 + Rnd(4)) << 6 | Rnd(8), tp = 0x0A;
        int ua = flip ? u + 63 : u, ub = flip ? u : u + 63;
        u32 w[9] = {0x2C808080, XY(x, y), ua | v << 8 | cl << 16, XY(x + s, y + Rnd(9)), ub | v << 8 | tp << 16, XY(x + Rnd(9), y + s), ua | (v + 63) << 8, XY(x + s, y + s), ub | (v + 63) << 8};
        Prim(w, 9);
    }
    Compare(NAME("quads"), y0, 9.0); // noise texture: an edge one pixel over counts as different

    Begin(y0); // textures replaced between two draws in the same picture
    static u16 tmp[64 * 64];
    for (int k = 0; k < 6; k++) {
        for (int i = 0; i < 64 * 64; i++) tmp[i] = Rnd(65536);
        Load(896, 0, 64, 64, tmp);
        Page(0xE100010E);
        u32 t[4] = {0x65808080, XY(k * 50, 20 + k * 20), 0, XY(64, 64)};
        Prim(t, 4);
    }
    Compare(NAME("replaced"), y0, 0.0);

    Begin(y0); // read back what was drawn and use it as a texture
    u32 g[8] = {0x38FF2010, XY(0, 0), 0x10FF20, XY(200, 0), 0x2010FF, XY(0, 200), 0xFFFFFF, XY(200, 200)};
    Prim(g, 8);
    RECT mv = {16, y0 + 16, 128, 128};
    BOTH(Draw_MoveImage(&mv, 768, 256), software_rasterizer.move_image(&mv, 768, 256));
    Page(0xE100011C);
    u32 t[4] = {0x65808080, XY(180, 100), 0, XY(128, 128)};
    Prim(t, 4);
    Compare(NAME("readback"), y0, 1.0);
}

// ---- movies: decoder against the original one, strips on screen, disc cache
#include <libpress.h>
#include <math.h>
void MDEC_reset(int); void MDEC_in(void*, int); void MDEC_out(void*, int);
void ref_MDEC_reset(int); void ref_MDEC_in(void*, int); void ref_MDEC_out(void*, int);
int Port_DiscRead(FILE*, uint64_t, void*, size_t);
void Port_DiscForget(FILE*);
void Psyz_DmaComplete(unsigned channel) { (void)channel; }
static short dct[64];
DECDCTENV* DecDCTGetEnv(DECDCTENV* e) {
    for (int i = 0; i < 64; i++) e->iq_y[i] = e->iq_c[i] = 2 + i / 2;
    memcpy(e->dct, dct, sizeof dct);
    return e;
}
static void Report(const char* name, bool ok) {
    failed += !ok;
    fprintf(out, "%-14s %s\n", name, ok ? "ok" : "FAIL");
}
static void MovieDecoder(void) {
    enum { MB = 300, BYTES = MB * 768 };
    for (int z = 0; z < 8; z++)
        for (int x = 0; x < 8; x++) dct[x + z * 8] = (short)lrint((z ? cos((2 * x + 1) * z * M_PI / 16) : sqrt(.5)) * 32767);
    u16* in = malloc(400000);
    u8 *a = malloc(BYTES), *b = malloc(BYTES);
    int n = 2;
    for (int m = 0; m < MB * 6; m++) {
        in[n++] = 8 << 10 | (Rnd(600) - 300 & 1023);
        for (int at = Rnd(3) + 1, k = 0; at < 64 && k < 12; k++) {
            int run = Rnd(5);
            in[n++] = run << 10 | (Rnd(24) - 12 & 1023);
            at += run + 1;
        }
        in[n++] = 0xFE00;
    }
    if (n & 1) in[n++] = 0xFE00;
    *(u32*)in = 1u << 29 | 2u << 27 | (n - 2) / 2;
    MDEC_reset(0); ref_MDEC_reset(0);
    u64 t0 = Port_Us(); ref_MDEC_in(in, n / 2);
    u64 t1 = Port_Us(); MDEC_in(in, n / 2);
    u64 t2 = Port_Us();
    MDEC_out(a, BYTES / 4); ref_MDEC_out(b, BYTES / 4);
    Report("movie-decoder", !memcmp(a, b, BYTES));
    fprintf(out, "  one picture: %.1f ms before, %.1f ms now\n", (t1 - t0) / 1000.0, (t2 - t1) / 1000.0);
    free(in); free(a); free(b);
}
static u8 film[480 * 2 * 240];
static void MovieStrips(bool on) { // 24-bit picture in strips over an area the chip drew
    Area(0, 0, 639, 511);
    u32 q[5] = {0x280000FF, XY(0, 0), XY(640, 0), XY(0, 511), XY(640, 511)};
    Draw_PushPrim((u_long*)q, 5);
    DisplayMode m = {.horizontal_resolution = 1, .rgb24 = on};
    Draw_SetDisplayMode(&m);
    u32 batches = g_port.batches;
    u64 t0 = Port_Us();
    static u16 strip[24 * 240];
    for (int f = 0; f < 30; f++) {
        for (int y = 0; y < 240; y++)
            for (int x = 0; x < 320; x++) {
                u8* p = film + y * 960 + x * 3;
                p[0] = x * 255 / 319; p[1] = y; p[2] = (x + f * 4 & 32) ? 200 : 0;
            }
        for (int x = 0; x < 480; x += 24) {
            for (int y = 0; y < 240; y++) memcpy(strip + y * 24, film + y * 960 + x * 2, 48);
            RECT r = {x, f % 2 * 240, 24, 240};
            Draw_LoadImage(&r, (u_long*)strip);
        }
        Draw_DisplayArea(0, f % 2 * 240);
        Psyz_VideoVSync(0);
    }
    u64 t1 = Port_Us();
    static u16 back[480 * 240];
    RECT r = {0, 240, 480, 240};
    Draw_StoreImage(&r, (u_long*)back);
    bool same = true;
    for (int y = 0; y < 240; y++) same &= !memcmp(back + y * 480, film + y * 960, 960);
    Report("movie-strips", same);
    fprintf(out, "  %.1f ms a picture, %lu groups in 30\n", (t1 - t0) / 30000.0, (unsigned long)(g_port.batches - batches));
}
static volatile bool other_ok = true;
static FILE* disc;
static u8 DiscByte(u32 at) { return (u8)(at ^ at >> 8 ^ at >> 16); }
static bool DiscSame(u32 at, u32 n, u8* buf) {
    if (!Port_DiscRead(disc, at, buf, n)) return false;
    for (u32 i = 0; i < n; i++) if (buf[i] != DiscByte(at + i)) return false;
    return true;
}
static void OtherReader(void* a) {
    (void)a;
    static u8 buf[2352];
    for (int i = 0; i < 800; i++) other_ok &= DiscSame(3000000 + i * 2352, 2352, buf);
}
static void DiscCache(void) {
    enum { SIZE = 5000000 };
    const char* path = "sdmc:/parasite-eve/selftest.tmp";
    static u8 buf[200000];
    FILE* f = fopen(path, "wb");
    for (u32 at = 0; at < SIZE; at += 100000) {
        for (u32 i = 0; i < 100000; i++) buf[i] = DiscByte(at + i);
        fwrite(buf, 1, 100000, f);
    }
    fclose(f);
    disc = fopen(path, "rb");
    Thread t = threadCreate(OtherReader, NULL, 0x4000, 0x2F, 0, false);
    bool ok = true;
    for (int i = 0; i < 800; i++) ok &= DiscSame(i * 2352, 2352, buf);
    for (int i = 0; i < 60; i++) { u32 at = Rnd(65536) * 73; ok &= DiscSame(at, 1 + Rnd(65536) * 3, buf); }
    threadJoin(t, U64_MAX);
    ok &= DiscSame(SIZE - 10, 10, buf) && !Port_DiscRead(disc, SIZE - 5, buf, 10);
    Report("disc-reads", ok && other_ok);
    Port_DiscForget(disc);
    fclose(disc);
    f = fopen(path, "wb");
    memset(buf, 0x5A, 1000);
    fwrite(buf, 1, 1000, f);
    fclose(f);
    disc = fopen(path, "rb");
    Report("disc-change", Port_DiscRead(disc, 100, buf + 5000, 100) && !memcmp(buf, buf + 5000, 100));
    Port_DiscForget(disc);
    fclose(disc);
    remove(path);
}

// The same shape in two draw buffers, moved: the halfway picture must show it in between.
int Gpu3ds_Count(const u16* p, int n, u16 c) { int k = 0; for (int i = 0; i < n; i++) k += p[i] == c; return k; }
static void Halfway(void) {
    static u32 packet[2][5], back[2][5], still[2][3];
    static u16 got[320 * 224];
    DisplayMode m = {.horizontal_resolution = 1};
    Draw_SetDisplayMode(&m);
    Draw_DisplayVerticalRange(16, 240);
    Report("60-available", Gpu3ds_SetSmooth(true));
    Psyz_GpuClearInterpolationPackets();
    Psyz_GpuRegisterInterpolationPair(packet[0], packet[1]);
    for (int f = 0; f < 6; f++) {
        int b = f & 1, x = 40 + f * 20, top = b * 224;
        Draw_SetAreaStart(0, top);
        Draw_SetAreaEnd(319, top + 223);
        Draw_SetOffset(0, top);
        Psyz_GpuBeginInterpolationFrame();
        Psyz_GpuSetInterpolationCamera(0, 0);
        u32 q[5] = {0x28000000, XY(0, 0), XY(320, 0), XY(0, 224), XY(320, 224)};
        memcpy(back[b], q, sizeof q);
        Draw_PushPrim((u_long*)back[b], 5);
        u32 r[5] = {0x280000FF, XY(x, 50), XY(x + 40, 50), XY(x, 90), XY(x + 40, 90)};
        memcpy(packet[b], r, sizeof r);
        Draw_PushPrim((u_long*)packet[b], 5);
        still[b][0] = 0x6000FF00; still[b][1] = XY(10, 150); still[b][2] = XY(30, 30);
        Draw_PushPrim((u_long*)still[b], 3);
        Draw_DisplayArea(0, (1 - b) * 224);
        Gpu3ds_Submit(true);
        gspWaitForVBlank0();
        if (f == 0) Report("60-first", !Gpu3ds_MidReady());
        if (f == 5) {
            Report("60-ready", Gpu3ds_MidReady());
            Gpu3ds_SubmitMid(top);
            Gpu3ds_ReadMid(0, 0, 320, 224, got);
            int mid = 40 + 4 * 20 + 10, red = got[70 * 320 + mid + 20] & 31;
            bool place = red > 28 && !(got[70 * 320 + mid - 2] & 31) && !(got[70 * 320 + mid + 42] & 31) &&
                         (got[70 * 320 + mid + 1] & 31) && (got[70 * 320 + mid + 38] & 31);
            Report("60-halfway", place && got[160 * 320 + 20] >> 5 == 31 && !(got[160 * 320 + 45] >> 5));
        } else if (Gpu3ds_MidReady()) Gpu3ds_SubmitMid(top);
    }
    static u16 whole[320 * 224];
    Gpu3ds_Read(0, 224, 320, 224, whole);
    Report("60-whole", (whole[70 * 320 + 141] & 31) > 28 && !(whole[70 * 320 + 138] & 31));
    Gpu3ds_SetSmooth(false);
    Draw_SetOffset(0, 0);
    Draw_DisplayVerticalRange(16, 256);
    Draw_DisplayArea(0, 0);
}

// Thousands of pictures of random drawing, uploads and copies in the game's order.
void Gpu3ds_Poison(void);
static void Stress(int frames) {
    static u32 shapes[2][400][13];
    static u16 bits[128 * 64];
    Gpu3ds_SetSmooth(true);
    Psyz_GpuClearInterpolationPackets();
    for (int i = 0; i < 400; i++) Psyz_GpuRegisterInterpolationBackgroundPair(shapes[0][i], shapes[1][i]);
    int slowest = 0;
    for (int f = 0; f < frames; f++) {
        int b = f & 1, top = b * 224, n = Rnd(3) ? 60 + Rnd(300) : 400;
        u64 t0 = Port_Us();
        if (f % 200 == 199) Gpu3ds_SetWide(!Gpu3ds_GetWide());
        if (Gpu3ds_Dirty()) Gpu3ds_Submit(true);
        for (int k = Rnd(4); k > 0; k--) { // uploads: textures, palettes, and into the pictures
            for (int i = 0; i < 128 * 64; i += 1 + Rnd(3)) bits[i] = Rnd(65536);
            int w = 1 + Rnd(128), h = 1 + Rnd(64);
            Load(Rnd(8) ? 640 + Rnd(256) : Rnd(190), Rnd(8) ? Rnd(190) : 224 + Rnd(150), w, h, bits);
        }
        Psyz_VideoVSync(0);
        if (Gpu3ds_MidReady() && Rnd(8)) Gpu3ds_SubmitMid((1 - b) * 224);
        Psyz_VideoVSync(0);
        Draw_DisplayArea(0, (1 - b) * 224);
        Draw_SetAreaStart(0, top);
        Draw_SetAreaEnd(319, top + 223);
        Draw_SetOffset(0, top);
        RECT all = {0, top, 320, 224};
        if (Rnd(4)) Draw_ClearImage(&all, 9, 9, 9);
        Psyz_GpuBeginInterpolationFrame();
        Psyz_GpuSetInterpolationCamera(f % 20, 0);
        for (int i = 0; i < n; i++) {
            u32* w = shapes[b][i];
            u32 tex = 10 + Rnd(3), depth = Rnd(9) ? Rnd(2) : 2, clut = Rnd(2) ? 480 << 6 | Rnd(8) : (490 + Rnd(4)) << 6 | Rnd(8);
            int x = Rnd(700) - 200, y = Rnd(500) - 140;
            if (depth) clut = 480 << 6;
            if (Rnd(2)) {
                w[0] = (Rnd(2) ? 0x2C : 0x2E) << 24 | 0x808080;
                w[1] = XY(x, y); w[2] = clut << 16 | Rnd(65536);
                w[3] = XY(x + Rnd(90), y); w[4] = (tex | Rnd(4) << 5 | depth << 7) << 16 | Rnd(65536);
                w[5] = XY(x, y + Rnd(90)); w[6] = Rnd(65536);
                w[7] = XY(x + Rnd(90), y + Rnd(90)); w[8] = Rnd(65536);
                Draw_PushPrim((u_long*)w, 9);
            } else {
                w[0] = (Rnd(2) ? 0x64 : 0x66) << 24 | 0x808080;
                w[1] = XY(x, y); w[2] = clut << 16 | Rnd(65536); w[3] = XY(Rnd(120), Rnd(120));
                Draw_PushPrim((u_long*)w, 4);
            }
            if (!Rnd(700)) { // a copy of the picture, as the start of a fight takes
                RECT r = {Rnd(100), top + Rnd(60), 1 + Rnd(150), 1 + Rnd(100)};
                Draw_MoveImage(&r, 640 + Rnd(100), 256);
            }
        }
        int took = (int)(Port_Us() - t0);
        if (took > slowest) slowest = took;
        if (f % 500 == 0) Port_Log("stress %d", f);
    }
    fprintf(out, "  slowest picture %d ms, fullest list %.0f%%, lost %lu\n", slowest / 1000, g_port.list_peak * 100, (unsigned long)g_port.lost);
    Report("stress", !g_port.lost && g_port.list_peak < 0.9f);
    Gpu3ds_SetSmooth(false);
    Gpu3ds_SetWide(true);
}

int main(void) {
    Port_ScreenStart();
    mkdir("sdmc:/parasite-eve", 0777);
    out = fopen("sdmc:/parasite-eve/selftest.txt", "w");
    Port_LogStart("sdmc:/parasite-eve/selftest-log.txt");
    SoftwareRasterizer_Reset();
    Draw_Reset();
    Gpu3ds_Poison();
    Psyz_VideoVSync(0);
    u16* t = malloc(64 * 256 * 2);
    for (int page = 0; page < 2; page++) {
        for (int y = 0; y < 256; y++)
            for (int x = 0; x < 64; x++) t[y * 64 + x] = ((x >> 1) ^ (y >> 3)) * 0x1111 + Rnd(65536) % 0x333;
        Load(640 + page * 128, 0, 64, 256, t);
    }
    for (int i = 0; i < 256 * 4; i++) t[i] = i % 256 ? (Rnd(0x8000) | (i & 256 ? 0x8000 : 0)) : 0;
    Load(0, 480, 256, 4, t);
    for (int r = 0; r < 4; r++)
        for (int i = 0; i < 128; i++) t[r * 128 + i] = i % 16 ? Rnd(0x8000) | (r == 1 ? 0x8000 : r == 2 ? Rnd(2) << 15 : 0) : 0;
    Load(0, 490, 128, 4, t);
    DisplayMode m = {.horizontal_resolution = 1};
    Draw_SetDisplayMode(&m);
    Draw_DisplayArea(0, 0);
    Scenes(0, "");
    Scenes(240, "-low");
    Gpu3ds_SetWide(true);
    Scenes(0, "-wide");
    Draw_DisplayArea(0, 0);
    Halfway();
    Gpu3ds_SetWide(false);
    Halfway();
    Gpu3ds_SetWide(true);
    Stress(900);
    void Gpu3ds_TestReport(void);
    Gpu3ds_TestReport();
    Report("chip-report", access("sdmc:/parasite-eve/chip.bin", F_OK) == 0);
    fflush(out);
    MovieDecoder();
    DiscCache();
    MovieStrips(true);
    fprintf(out, "%s, %d failed\n", failed ? "FAILED" : "ALL PASSED", failed);
    fclose(out);
    printf("%s\n", failed ? "FAILED" : "ALL PASSED");
    u32 bench = 0;
    while (aptMainLoop() && bench++ < 600) { Psyz_VideoVSync(0); }
    void Port_Finish(void);
    Port_Finish();
    return 0;
}
volatile PortDepth g_depth = {.layer = -1};
