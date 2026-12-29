// Movie picture decoder (the PS1's MDEC). Replaces PsyZ's libpress.c, which
// favours clarity over speed, and gives the same output bit for bit: only
// coefficients that are present are multiplied, all in 32 bits.
#include <psyz.h>
#include <libpress.h>
#include <psyz/log.h>
#include <stdlib.h>
#include <string.h>
#include "internal.h"
#include "../../decomp/src/libpress/libpress_private.h"
#ifdef __3DS__
#include <3ds.h>
#include "port_3ds.h"
#define TIMED(field, work) do { uint64_t t0 = Port_Us(); work; g_port.field += Port_Us() - t0; } while (0)
#else
#define TIMED(field, work) do { work; } while (0)
#endif

static struct {
    DECDCTENV env;
    int d[64]; // DCT matrix divided by eight
    u8* output;
    size_t capacity, length, cursor;
    u32 command;
    int error;
} mdec;

static const u8 scan[64] = {
    0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,
    12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6,  7,  14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

static inline int Clamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static inline int Byte(int v) { // 0..255
#ifdef __3DS__
    int r;
    __asm__("usat %0, #8, %1" : "=r"(r) : "r"(v));
    return r;
#else
    return Clamp(v, 0, 255);
#endif
}
static inline int Low10(unsigned v) { return (int)(v << 22) >> 22; }
static inline u32 Read16(const u8* p) { u16 v; memcpy(&v, p, 2); return v; }
static inline u32 Read32(const u8* p) { u32 v; memcpy(&v, p, 4); return v; }

static void PrepareMatrix(void) {
    for (int i = 0; i < 64; i++) mdec.d[i] = mdec.env.dct[i] >> 3;
}

// out[x + y*8] = sum over z of in[y + z*8] * d[x + z*8], for the z's listed.
static inline void Row(int* out, const int* in, const u8* list, int n) {
    const int* d = mdec.d;
    if (n == 1) {
        int a = in[list[0] * 8];
        d += list[0] * 8;
        for (int x = 0; x < 8; x++) out[x] = (a * d[x] + 0xfff) >> 13;
        return;
    }
    int s0 = 0xfff, s1 = 0xfff, s2 = 0xfff, s3 = 0xfff, s4 = 0xfff, s5 = 0xfff, s6 = 0xfff, s7 = 0xfff;
    for (int i = 0; i < n; i++) {
        int a = in[list[i] * 8];
        const int* e = d + list[i] * 8;
        s0 += a * e[0]; s1 += a * e[1]; s2 += a * e[2]; s3 += a * e[3];
        s4 += a * e[4]; s5 += a * e[5]; s6 += a * e[6]; s7 += a * e[7];
    }
    out[0] = s0 >> 13; out[1] = s1 >> 13; out[2] = s2 >> 13; out[3] = s3 >> 13;
    out[4] = s4 >> 13; out[5] = s5 >> 13; out[6] = s6 >> 13; out[7] = s7 >> 13;
}

// used[column] has a bit for each row that holds a coefficient.
static void Transform(int block[64], const u8 used[8]) {
    int work[64];
    u8 columns[8];
    int nc = 0;
    for (int y = 0; y < 8; y++) {
        if (!used[y]) continue;
        u8 rows[8];
        int nr = 0;
        for (int z = 0; z < 8; z++)
            if (used[y] >> z & 1) rows[nr++] = (u8)z;
        Row(work + y * 8, block + y, rows, nr);
        columns[nc++] = (u8)y;
    }
    if (!nc) { memset(block, 0, 64 * sizeof(int)); return; }
    for (int y = 0; y < 8; y++) Row(block + y * 8, work + y, columns, nc);
    for (int i = 0; i < 64; i++) block[i] = (int)((unsigned)block[i] << 23) >> 23;
}

// 1 = block, 0 = padding or end of input, -1 = incomplete block
static int Block(const u8** source, const u8* end, int block[64], const u8 quant[64]) {
    const u8* p = *source;
    unsigned code;
    u8 used[8] = {0};
    do {
        if (p == end) { *source = p; return 0; }
        code = Read16(p);
        p += 2;
    } while (code == 0xfe00);
    memset(block, 0, 64 * sizeof(int));
    unsigned scale = code >> 10, index = 0;
    int value = Low10(code) * quant[0];
    for (;;) {
        if (!scale) value = Low10(code) * 2;
        value = Clamp(value, -1024, 1023);
        if (value) {
            unsigned at = scale ? scan[index] : index;
            block[at] = value;
            used[at & 7] |= 1 << (at >> 3);
        }
        if (index == 63) break;
        if (p == end) { *source = p; return -1; }
        code = Read16(p);
        p += 2;
        index += (code >> 10) + 1;
        if (index >= 64) break;
        value = (Low10(code) * (int)(quant[index] * scale) + 4) >> 3;
    }
    Transform(block, used);
    *source = p;
    return 1;
}

static int Reserve(size_t bytes) {
    if (bytes <= mdec.capacity - mdec.length) return 1;
    size_t capacity = mdec.capacity ? mdec.capacity * 2 : 0x40000;
    if (capacity < mdec.length + bytes) capacity = mdec.length + bytes;
    void* grown = realloc(mdec.output, capacity);
    if (!grown) return 0;
    mdec.output = grown;
    mdec.capacity = capacity;
    return 1;
}

static void Macroblock(u8* out, int b[6][64], int depth) {
    int flip = mdec.command & (1u << 26) ? 0x80 : 0;
    unsigned mask = (mdec.command >> 10) & 0x8000;
    for (int y = 0; y < 16; y += 2)
        for (int x = 0; x < 16; x += 2) {
            int c = x / 2 + y / 2 * 8, cr = b[0][c], cb = b[1][c];
            int r = ((359 * cr + 128) >> 8) + 128;
            int g = ((-88 * cb - 183 * cr + 128) >> 8) + 128;
            int l = ((454 * cb + 128) >> 8) + 128;
            const int* lum = b[2 + (x >> 3) + (y >> 3) * 2] + (x & 7) + (y & 7) * 8;
            for (int k = 0; k < 4; k++) { // the four dots that share these colours
                int v = lum[(k & 1) + (k >> 1) * 8];
                int pr = Byte(v + r), pg = Byte(v + g), pb = Byte(v + l);
                int at = x + (k & 1) + (y + (k >> 1)) * 16;
                if (depth == 2) {
                    u8* o = out + at * 3;
                    o[0] = (u8)(pr ^ flip); o[1] = (u8)(pg ^ flip); o[2] = (u8)(pb ^ flip);
                } else {
                    int s = flip ? 16 : 0;
                    pr = (pr + 4) >> 3; pg = (pg + 4) >> 3; pb = (pb + 4) >> 3;
                    pr = (pr > 31 ? 31 : pr) ^ s; pg = (pg > 31 ? 31 : pg) ^ s; pb = (pb > 31 ? 31 : pb) ^ s;
                    u16 packed = (u16)(pr | pg << 5 | pb << 10 | mask);
                    memcpy(out + at * 2, &packed, 2);
                }
            }
        }
}

// Colour pictures: find where the macroblock halfway down starts, so that two
// processor cores can each do half. Returns the number of whole macroblocks.
static int Split(const u8* p, const u8* end, const u8** middle, int* first) {
    int blocks = 0, seen = 1024;
    static const u8* starts[1024];
    for (;;) {
        while (p != end && Read16(p) == 0xfe00) p += 2;
        if (p == end) break;
        if (blocks % 6 == 0) {
            if (blocks / 6 == seen) return 0;
            starts[blocks / 6] = p;
        }
        p += 2;
        unsigned index = 0;
        while (index < 63) {
            if (p == end) return 0; // damaged: let the ordinary path report it
            index += (Read16(p) >> 10) + 1;
            p += 2;
        }
        blocks++;
    }
    if (blocks % 6 || blocks < 12) return 0;
    *first = blocks / 12;
    *middle = starts[*first];
    return blocks / 6;
}

static void Run(const u8* source, const u8* end, u8* out, int count) {
    int b[6][64], depth = (mdec.command >> 27) & 3;
    while (count--) {
        for (int i = 0; i < 6; i++) Block(&source, end, b[i], i < 2 ? mdec.env.iq_c : mdec.env.iq_y);
        Macroblock(out, b, depth);
        out += depth == 2 ? 768 : 512;
    }
}

#ifdef __3DS__
static struct { const u8 *source, *end; u8* out; int count; } job;
static LightEvent go, done;
static Thread helper_thread;
static volatile bool stop;
static int helper; // 0 not tried, 1 running, -1 not available
static void Helper(void* a) {
    (void)a;
    for (;;) {
        LightEvent_Wait(&go);
        if (stop) return;
        Run(job.source, job.end, job.out, job.count);
        LightEvent_Signal(&done);
    }
}
static int HaveHelper(void) {
    if (!helper) {
        LightEvent_Init(&go, RESET_ONESHOT);
        LightEvent_Init(&done, RESET_ONESHOT);
        // Below the sound thread, which shares this core.
        helper_thread = threadCreate(Helper, NULL, 0x4000, 0x30, 2, false);
        helper = helper_thread ? 1 : -1;
    }
    return helper > 0;
}
void Port_MovieStop(void) {
    if (helper <= 0) return;
    stop = true;
    LightEvent_Signal(&go);
    threadJoin(helper_thread, 2000000000ULL);
    helper = -1;
}
#endif

static void Decode(const u8* source, const u8* end) {
    unsigned depth = (mdec.command >> 27) & 3;
    static int b[6][64];
#ifdef __3DS__
    const u8* middle;
    int first, count = depth >= 2 && HaveHelper() ? Split(source, end, &middle, &first) : 0;
    if (count) {
        int size = depth == 2 ? 768 : 512;
        if (!Reserve(count * size)) { mdec.error = -1; return; }
        u8* out = mdec.output + mdec.length;
        job.source = middle; job.end = end; job.out = out + first * size; job.count = count - first;
        LightEvent_Signal(&go);
        Run(source, middle, out, first);
        LightEvent_Wait(&done);
        mdec.length += count * size;
        return;
    }
#endif
    static const u16 sizes[4] = {32, 64, 768, 512};
    for (;;) {
        int got = Block(&source, end, b[0], depth < 2 ? mdec.env.iq_y : mdec.env.iq_c);
        if (!got) return;
        for (unsigned i = 1; got > 0 && depth >= 2 && i < 6; i++)
            if (Block(&source, end, b[i], i == 1 ? mdec.env.iq_c : mdec.env.iq_y) != 1) got = -1;
        if (got < 0 || !Reserve(sizes[depth])) { mdec.error = -1; return; }
        u8* out = mdec.output + mdec.length;
        if (depth >= 2) {
            Macroblock(out, b, depth);
        } else {
            int flip = mdec.command & (1u << 26) ? 0 : 128;
            for (int i = 0; i < 64; i++) {
                unsigned v = (u8)Clamp(b[0][i], -128, 127) ^ flip;
                if (depth) out[i] = (u8)v;
                else if (!(i & 1)) out[i / 2] = (u8)(v >> 4);
                else out[i / 2] |= (u8)(v & 0xf0);
            }
        }
        mdec.length += sizes[depth];
    }
}

void MDEC_reset(int mode) {
    if (mode != 0 && mode != 1) { mdec.error = -1; return; }
    mdec.length = mdec.cursor = 0;
    mdec.command = 0;
    mdec.error = 0;
    if (!mode) { DecDCTGetEnv(&mdec.env); PrepareMatrix(); }
}

void MDEC_in(void* buf, int size) {
    mdec.error = 0;
    if (!buf || size < 0) { mdec.error = -1; return; }
    const u8* data = buf;
    mdec.command = Read32(data);
    data += 4;
    switch (mdec.command >> 29) {
    case 1: {
        mdec.length = mdec.cursor = 0;
        unsigned words = mdec.command & 0xffff;
        if ((unsigned)size < words) { mdec.error = -1; break; }
        TIMED(mdec_us, Decode(data, data + words * 4));
        break;
    }
    case 2: {
        unsigned bytes = mdec.command & 1 ? 128 : 64;
        if ((unsigned)size < bytes / 4) { mdec.error = -1; break; }
        memcpy(mdec.env.iq_y, data, 64);
        if (bytes == 128) memcpy(mdec.env.iq_c, data + 64, 64);
        break;
    }
    case 3:
        if (size < 32) { mdec.error = -1; break; }
        for (int i = 0; i < 64; i++) mdec.env.dct[i] = (s16)Read16(data + i * 2);
        PrepareMatrix();
        break;
    default: break;
    }
    if (!mdec.error) Psyz_DmaComplete(0);
}

void MDEC_out(void* buf, int size) {
    if (!size) return;
    if (!buf || size < 0 || mdec.error || (size_t)size > (mdec.length - mdec.cursor) / 4) { mdec.error = -1; return; }
    memcpy(buf, mdec.output + mdec.cursor, (size_t)size * 4);
    mdec.cursor += (size_t)size * 4;
    Psyz_DmaComplete(1);
}
int MDEC_in_sync(void) { return mdec.error; }
int MDEC_out_sync(void) { return mdec.error; }
u_long MDEC_status(void) {
    u32 status = 0x0004ffffu | ((mdec.command >> 2) & 0x07800000u);
    return status | (mdec.cursor == mdec.length ? 0x80000000u : 0x28000000u);
}
int DecDCTvlc(u_long* bs, u_long* buf) { (void)bs; (void)buf; return -1; }
