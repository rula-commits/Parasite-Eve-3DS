// HD textures from a DuckStation pack (part of gpu_3ds.c). tools/hd-textures.html
// makes the files in sdmc:/parasite-eve/hd/ from the player's own pack.
//
// DuckStation names a picture after two fingerprints (XXH3): of dots in video memory,
// and of the colours they use. "texpage" pictures go by the very rectangle that they
// replace. "texupload" ones go by a whole picture as the game sent it to video
// memory, and by a place in it. The same is worked out here. A texture page with one
// set of colours is mostly unused, so only the parts that have HD pieces get a copy, at
// twice the size; shapes that reach outside of it use the game's own texture. A thread
// on another core does the searching and reading, one page at a time. The main thread
// hands it a page with its colours, and makes room for the copies.
#define XXH_INLINE_ALL
#define XXH_NO_STDLIB_DUMMY
#include "platform/duck_xxhash.h"
#define HD_FOLDER "sdmc:/parasite-eve/hd/"
typedef struct { u64 colours, dots; u32 at; u16 w, h, x, y; u8 mode, lo, hi, file; } HdPiece; // at: in 16 bytes; mode: 0 for 4 bits, 1 for 8
#define HD_TEX 1200
#define HD_PIECES 160
#define HD_PARTS 24 // of one page
#define HD_UPLOADS 1024
#define HD_NEAR 64
#define HD_SPARE (3 * 1024 * 1024) // left for everything else
typedef struct {
    C3D_Tex tex;
    TexEntry* of;
    u32 last_frame;
    s16 x, y, w, h; // the part of the page, in the game's dots
    u16 next;       // 1 + the page's next one
    bool has_mem, ready, filling;
} HdTex;
static HdTex hd[HD_TEX];
static HdPiece *hd_index, *hd_sent; // by rectangle, sorted by colours; by upload, sorted by dots
static int hd_sents;
typedef struct { u8 mode, lo, hi; int from, to; } HdGroup; // the same range of colours
static HdGroup* hd_groups;
static int hd_group_count;
typedef struct { s16 x, y, w, h; } HdUpload;
static HdUpload hd_uploads[HD_UPLOADS];
static int hd_upload_count, hd_no_room, hd_evicted;
static int hd_count = -1; // -1: not looked for yet
static FILE* hd_file[8];
static int hd_pages, hd_known, hd_fit, hd_pieces, hd_lines; // for the log
static u32 hd_bytes, hd_ms;
static u16* hd_dots;
static u32 hd_match_us; // time spent on fitting colours
typedef struct { s16 x0, y0, x1, y1; } HdBox;
enum { HD_IDLE, HD_SEARCH, HD_FILL };
typedef struct { // while "busy" is set, all of it belongs to the thread
    volatile bool busy;
    u32 turn;
    TexEntry* e;
    u32 key, changed;
    int phase, n, parts, uploads, pasted;
    bool known;
    u16 part[HD_PARTS]; // 1 + its place in hd
    HdBox box[HD_PARTS];
    u16 colours[256];
    HdUpload near[HD_NEAR];
    struct { const HdPiece* p; s16 x, y; } list[HD_PIECES];
} HdJob;
#define HD_JOBS 8
static HdJob hd_jobs[HD_JOBS], *work; // work: the one that the thread is at
static u32 hd_turn;
static LightEvent hd_go;
static Thread hd_thread;
static bool hd_old_names = true; // the pack may count colours from the start; false once enough others were found
static int hd_new_found;

void Gpu3ds_HdStats(int* pieces, int* pages) { *pieces = hd_count < 0 ? 0 : hd_count + hd_sents; *pages = hd_fit; }

static void HdOpen(void) {
    hd_count = 0;
    FILE* f = fopen(HD_FOLDER "hd-index.bin", "rb");
    if (!f) return;
    u32 head[4];
    if (fread(head, 4, 4, f) == 4 && head[0] == 0x44484550 && head[1] == 2 && head[2] + head[3] < 200000) {
        int n = (int)(head[2] + head[3]);
        hd_index = malloc(n * sizeof(HdPiece) + 1);
        hd_dots = malloc(512 * 512 * 2);
        if (hd_index && hd_dots && fread(hd_index, sizeof(HdPiece), n, f) == (size_t)n) {
            hd_count = (int)head[2];
            hd_sents = (int)head[3];
            hd_sent = hd_index + hd_count;
            for (int pass = 0; pass < 2; pass++) { // counted, then kept
                int k = -1;
                for (int i = 0; i < hd_count; i++) {
                    const HdPiece *q = &hd_index[i], *o = q - 1;
                    if (!i || q->mode != o->mode || q->lo != o->lo || q->hi != o->hi) {
                        k++;
                        if (pass) hd_groups[k] = (HdGroup){q->mode, q->lo, q->hi, i, i};
                    }
                    if (pass) hd_groups[k].to = i + 1;
                }
                if (!pass && !(hd_groups = malloc((k + 2) * sizeof(HdGroup)))) { hd_count = 0; break; }
                hd_group_count = k + 1;
            }
        }
    } else Port_Log("hd: this hd-index.bin is from another version: make it again");
    fclose(f);
    for (int i = 0; hd_count + hd_sents && i < 8; i++) {
        char path[60];
        snprintf(path, sizeof path, HD_FOLDER "hd-%d.bin", i);
        hd_file[i] = fopen(path, "rb");
        if (!hd_file[i]) break;
        setvbuf(hd_file[i], NULL, _IONBF, 0);
    }
    Port_Log("hd: %d pieces by place in %d groups, %d by upload%s", hd_count, hd_group_count, hd_sents, !hd_file[0] ? ", names only" : "");
}

static void NoHd(TexEntry* e) { // its memory is freed once the chip is done with it
    for (int i = e->hd; i; i = hd[i - 1].next) hd[i - 1].of = NULL;
    e->hd = 0;
    e->hd_state = 0;
    e->changed = frame_no;
}
static HdTex* HdFor(const TexEntry* e, const Vtx* v, int n) { // the part that holds the whole shape
    int x0 = v[0].u, x1 = x0, y0 = v[0].v, y1 = y0;
    for (int i = 1; i < n; i++) {
        x0 = Min(x0, v[i].u); x1 = Max(x1, v[i].u);
        y0 = Min(y0, v[i].v); y1 = Max(y1, v[i].v);
    }
    for (int i = e->hd; i; i = hd[i - 1].next) {
        HdTex* h = &hd[i - 1];
        if (h->ready && x0 >= h->x * SUB && y0 >= h->y * SUB && x1 <= (h->x + h->w) * SUB && y1 <= (h->y + h->h) * SUB) return h;
    }
    return NULL;
}

// Every picture that the game sends to video memory, as DuckStation keeps track of
// them: one that is written over, even in part, is forgotten.
static void HdForget(int x, int y, int w, int h) {
    int n = 0;
    for (int i = 0; i < hd_upload_count; i++) {
        const HdUpload* u = &hd_uploads[i];
        if (x < u->x + u->w && x + w > u->x && y < u->y + u->h && y + h > u->y) continue;
        if (n != i) hd_uploads[n] = *u;
        n++;
    }
    hd_upload_count = n;
}
static void HdUploaded(int x, int y, int w, int h) {
    if (hd_count == 0 && !hd_sents) return; // there is no pack
    HdForget(x, y, w, h);
    int n = hd_upload_count;
    if (h < 2 && w <= 256) return; // colours
    if (n == HD_UPLOADS) { memmove(hd_uploads, hd_uploads + 1, (HD_UPLOADS - 1) * sizeof *hd_uploads); n--; }
    hd_uploads[n] = (HdUpload){(s16)x, (s16)y, (s16)w, (s16)h};
    hd_upload_count = n + 1;
}
static void HdSame(int x, int y, int w, int h) { // the same dots again: only another division of them matters
    for (int i = 0; i < hd_upload_count; i++) {
        const HdUpload* u = &hd_uploads[i];
        if (u->x == x && u->y == y && u->w == w && u->h == h) return;
    }
    HdUploaded(x, y, w, h);
}
static u64 HdHash(int x, int y, int w, int h) { // of a rectangle of video memory, row after row
    static XXH3_state_t state;
    if (w == VW) return XXH3_64bits(&vram[y][0], w * h * 2);
    XXH3_64bits_reset(&state);
    for (int j = 0; j < h; j++) XXH3_64bits_update(&state, &vram[y + j][x], w * 2);
    return XXH3_64bits_digest(&state);
}
static u64 HdDots(const HdPiece* p) {
    int shift = p->mode ? 1 : 2, x = p->x >> shift, w = ((p->x + p->w) >> shift) - x;
    x += (work->key & 15) * 64;
    if (w <= 0 || p->y + p->h > 256 || x + w > VW) return 0;
    return HdHash(x, (work->key & 16 ? 256 : 0) + p->y, w, p->h);
}
static bool HdCurrent(const TexEntry* e) { // the page has not been drawn into
    int gx = e->key & 15, gy = e->key & 16 ? 8 : 0, clut = e->key >> 16 & 0x7FFF;
    if (gx + e->depth > 15 || (e->depth && (clut & 63) > 48)) return false;
    for (int i = 0; i < 8; i++) if (!cpu_ok[gy + i][gx] || !cpu_ok[gy + i][gx + e->depth]) return false;
    for (int i = 0; i <= (e->depth ? 15 : 0); i++) if (!cpu_ok[(clut >> 6) >> 5][((clut & 63) + i) >> 2]) return false;
    return true;
}
static void HdKeep(const HdPiece* p, int x, int y) { // larger ones first; those inside of another are not needed
    int size = p->w * p->h, i;
    if (x >= 256 || y >= 256 || x + p->w <= 0 || y + p->h <= 0) return;
    for (i = 0; i < work->n; i++) {
        const HdPiece* q = work->list[i].p;
        int qx = work->list[i].x, qy = work->list[i].y;
        if (x >= qx && y >= qy && x + p->w <= qx + q->w && y + p->h <= qy + q->h) return;
    }
    for (i = 0; i < work->n && work->list[i].p->w * work->list[i].p->h >= size; i++) ;
    if (i >= HD_PIECES) return;
    int last = work->n < HD_PIECES ? work->n++ : HD_PIECES - 1;
    for (; last > i; last--) work->list[last] = work->list[last - 1];
    work->list[i].p = p; work->list[i].x = (s16)x; work->list[i].y = (s16)y;
}
static int HdBound(const HdPiece* a, int lo, int hi, u64 v, bool dots, bool after) { // first one that is not below v, or above it
    while (lo < hi) {
        int m = (lo + hi) / 2;
        u64 k = dots ? a[m].dots : a[m].colours;
        if (k < v || (after && k == v)) lo = m + 1; else hi = m;
    }
    return lo;
}
static int HdPower(int v) { int p = 8; while (p < v) p *= 2; return p; }
static int HdCost(const HdBox* b) { return HdPower((b->x1 - b->x0) * 2) * HdPower((b->y1 - b->y0) * 2); }
static HdBox HdUnion(const HdBox* a, const HdBox* b) { return (HdBox){(s16)Min(a->x0, b->x0), (s16)Min(a->y0, b->y0), (s16)Max(a->x1, b->x1), (s16)Max(a->y1, b->y1)}; }

// ---------------------------------------------------------------- on the other core
static void HdSearch(void) {
    static HdBox box[HD_PIECES];
    int depth = work->key >> 5 & 3;
    work->n = work->parts = 0;
    work->known = false;
    for (int pass = 0; pass < (hd_old_names ? 2 : 1); pass++) // the second one for older packs, which count colours from the start
        for (int k = 0; k < hd_group_count; k++) {
            const HdGroup* g = &hd_groups[k];
            if (g->mode != depth || (pass && !g->lo) || g->lo == g->hi) continue; // one colour gains nothing, and packs may have another one
            u64 v = XXH3_64bits(work->colours + (pass ? 0 : g->lo), (g->hi - g->lo + 1) * 2), hash = 0;
            int at = HdBound(hd_index, g->from, g->to, v, false, false);
            const HdPiece* o = NULL;
            for (; at < g->to && hd_index[at].colours == v; at++) {
                const HdPiece* p = &hd_index[at];
                work->known = true;
                if (!o || p->x != o->x || p->y != o->y || p->w != o->w || p->h != o->h) hash = HdDots(p);
                o = p;
                if (hash != p->dots) continue;
                HdKeep(p, p->x, p->y);
                if (g->lo && !pass) hd_new_found++;
            }
        }
    if (hd_new_found >= 10) hd_old_names = false;
    int px = (work->key & 15) * 64, py = work->key & 16 ? 256 : 0, per = depth ? 2 : 4;
    for (int i = 0; i < work->uploads; i++) {
        const HdUpload* u = &work->near[i];
        u64 v = HdHash(u->x, u->y, u->w, u->h);
        for (int k = HdBound(hd_sent, 0, hd_sents, v, true, false); k < hd_sents && hd_sent[k].dots == v; k++) {
            const HdPiece* p = &hd_sent[k];
            int count = (p->hi - p->lo + 1) * 2;
            if (p->mode != depth || p->lo == p->hi || (XXH3_64bits(work->colours + p->lo, count) != p->colours && (!p->lo || XXH3_64bits(work->colours, count) != p->colours))) continue;
            work->known = true;
            HdKeep(p, (u->x - px) * per + p->x, u->y - py + p->y);
        }
    }
    // Neighbouring pieces share a texture where that takes no more memory.
    int n = work->n;
    for (int i = 0; i < n; i++) {
        int x = work->list[i].x, y = work->list[i].y;
        box[i] = (HdBox){(s16)Max(x, 0), (s16)Max(y, 0), (s16)Min(x + work->list[i].p->w, 256), (s16)Min(y + work->list[i].p->h, 256)};
    }
    for (;;) {
        int best = 0x7FFFFFFF, a = -1, b = -1;
        for (int i = 0; i < n; i++)
            for (int j = i + 1; j < n; j++) {
                HdBox both = HdUnion(&box[i], &box[j]);
                int more = HdCost(&both) - HdCost(&box[i]) - HdCost(&box[j]);
                if (more < best) best = more, a = i, b = j;
            }
        if (a < 0 || (best > 0 && n <= HD_PARTS)) break;
        box[a] = HdUnion(&box[a], &box[b]);
        box[b] = box[--n];
    }
    for (int i = 0; i < n; i++) // from the edge of a tile of 16 dots, if that is free: then more whole tiles lie inside
        for (int k = 0; k < 2; k++) {
            HdBox wider = box[i];
            if (k) wider.y0 &= ~15; else wider.x0 &= ~15;
            if (HdCost(&wider) == HdCost(&box[i])) box[i] = wider;
        }
    memcpy(work->box, box, n * sizeof *box);
    work->parts = n;
}
#define HD_AT(base, wide, x, y) ((base)[((y) >> 3) * (wide) * 8 + ((x) >> 3) * 64 + morton[(y) & 7][(x) & 7]])
// Where a colour lies between two of the 32 steps, some dots get the one and some the other. These thresholds
// decide which: 32x32, evenly spread but without a pattern. A regular pattern clashes with the scaling to the
// screen, and gives stripes.
static const u8 hd_noise[32 * 32] = {
    192, 164, 97, 42, 219, 83, 139, 185, 243, 125, 224, 57, 211, 18, 71, 247, 164, 28, 89, 179, 211, 102, 19, 213, 244, 120, 84, 204, 68, 232, 182, 82,
    36, 213, 63, 180, 110, 158, 67, 214, 19, 43, 194, 100, 156, 233, 123, 199, 51, 136, 240, 44, 148, 62, 189, 135, 38, 156, 8, 176, 130, 12, 151, 243,
    132, 4, 149, 241, 13, 207, 34, 101, 167, 142, 73, 7, 133, 87, 177, 1, 107, 212, 70, 122, 13, 159, 225, 109, 76, 199, 52, 253, 89, 217, 49, 102,
    75, 224, 90, 123, 50, 188, 134, 237, 86, 220, 175, 251, 204, 42, 61, 227, 144, 20, 168, 202, 236, 86, 49, 3, 170, 230, 105, 148, 33, 117, 172, 199,
    155, 44, 194, 165, 80, 226, 61, 5, 120, 30, 55, 113, 24, 166, 103, 190, 77, 252, 95, 35, 113, 176, 205, 242, 140, 64, 16, 213, 191, 65, 247, 22,
    234, 114, 27, 252, 16, 115, 153, 182, 244, 202, 156, 81, 215, 136, 241, 31, 152, 50, 131, 192, 64, 24, 125, 93, 34, 187, 129, 77, 162, 2, 137, 94,
    170, 211, 66, 138, 177, 91, 210, 40, 77, 131, 9, 232, 181, 65, 12, 118, 208, 180, 5, 218, 146, 249, 74, 157, 219, 109, 245, 46, 226, 112, 207, 52,
    11, 145, 101, 200, 47, 234, 24, 104, 146, 61, 196, 105, 38, 96, 164, 223, 68, 100, 239, 83, 42, 171, 10, 196, 55, 21, 173, 92, 150, 34, 185, 85,
    246, 41, 225, 7, 124, 72, 162, 221, 178, 255, 29, 124, 152, 248, 195, 43, 140, 17, 158, 121, 203, 104, 133, 234, 86, 144, 206, 9, 239, 72, 223, 126,
    64, 177, 81, 160, 249, 195, 119, 0, 48, 91, 163, 209, 58, 3, 85, 110, 231, 174, 59, 26, 226, 62, 179, 32, 118, 255, 66, 131, 107, 172, 21, 154,
    116, 196, 28, 137, 59, 33, 87, 236, 134, 216, 15, 79, 236, 182, 135, 25, 203, 78, 253, 186, 141, 0, 80, 215, 159, 45, 189, 29, 201, 54, 98, 210,
    47, 238, 94, 221, 110, 185, 153, 201, 71, 108, 190, 142, 114, 37, 218, 155, 50, 126, 102, 38, 88, 242, 191, 107, 14, 227, 93, 154, 221, 139, 249, 14,
    143, 161, 5, 172, 22, 241, 53, 13, 173, 40, 229, 25, 170, 71, 95, 244, 184, 6, 149, 216, 164, 119, 47, 147, 74, 171, 120, 2, 76, 37, 176, 81,
    227, 69, 124, 209, 79, 143, 99, 123, 245, 157, 93, 55, 251, 202, 11, 116, 65, 235, 195, 21, 66, 205, 26, 238, 198, 56, 247, 185, 231, 108, 128, 194,
    104, 30, 243, 49, 197, 36, 228, 206, 62, 19, 138, 193, 122, 156, 45, 142, 171, 91, 51, 112, 248, 136, 173, 97, 129, 32, 88, 133, 21, 204, 55, 10,
    214, 187, 90, 155, 111, 177, 3, 82, 186, 108, 217, 74, 17, 103, 230, 212, 31, 130, 228, 158, 82, 4, 60, 224, 12, 209, 151, 45, 162, 72, 252, 146,
    166, 60, 137, 20, 254, 56, 128, 150, 44, 248, 161, 36, 240, 184, 61, 83, 193, 16, 180, 35, 220, 188, 109, 153, 77, 181, 241, 98, 217, 178, 89, 37,
    114, 0, 225, 193, 76, 214, 167, 234, 96, 9, 124, 209, 89, 134, 1, 159, 253, 115, 71, 99, 147, 48, 204, 252, 38, 116, 58, 4, 119, 23, 132, 230,
    74, 179, 96, 126, 35, 103, 18, 69, 175, 199, 63, 151, 49, 174, 215, 106, 47, 141, 208, 242, 14, 132, 90, 18, 172, 140, 221, 186, 153, 239, 51, 201,
    145, 246, 48, 161, 237, 144, 208, 121, 33, 230, 106, 18, 235, 115, 31, 69, 226, 9, 168, 59, 184, 232, 165, 67, 237, 97, 27, 86, 66, 192, 103, 28,
    120, 17, 201, 70, 8, 191, 50, 250, 138, 84, 188, 161, 78, 196, 245, 151, 187, 87, 122, 28, 81, 113, 41, 126, 189, 51, 203, 250, 134, 8, 169, 217,
    160, 87, 222, 115, 174, 80, 98, 163, 2, 54, 218, 37, 131, 7, 93, 127, 22, 207, 246, 157, 198, 223, 1, 215, 147, 11, 112, 160, 39, 228, 78, 54,
    183, 42, 141, 27, 242, 130, 25, 224, 198, 118, 145, 254, 181, 56, 212, 43, 175, 63, 105, 45, 140, 70, 171, 102, 80, 231, 175, 60, 100, 197, 128, 253,
    3, 233, 101, 197, 53, 208, 152, 64, 178, 91, 22, 73, 106, 233, 163, 113, 222, 137, 6, 232, 92, 23, 255, 46, 200, 30, 127, 244, 14, 150, 29, 95,
    123, 154, 67, 168, 90, 7, 247, 110, 30, 239, 205, 169, 13, 139, 70, 25, 251, 79, 192, 167, 214, 114, 184, 130, 158, 72, 207, 85, 183, 222, 69, 203,
    46, 188, 16, 229, 121, 187, 43, 135, 79, 149, 52, 125, 190, 39, 200, 99, 155, 17, 118, 57, 29, 150, 62, 8, 238, 111, 24, 139, 40, 106, 170, 240,
    84, 111, 206, 36, 142, 75, 220, 167, 212, 5, 231, 96, 248, 85, 219, 173, 52, 210, 145, 245, 82, 200, 225, 94, 193, 54, 220, 163, 237, 58, 10, 143,
    26, 249, 60, 159, 236, 105, 20, 58, 191, 108, 162, 27, 63, 149, 2, 127, 235, 94, 40, 186, 129, 15, 165, 41, 141, 176, 15, 92, 129, 195, 117, 218,
    183, 166, 128, 92, 12, 180, 250, 127, 88, 41, 216, 122, 179, 228, 107, 34, 73, 178, 19, 101, 233, 68, 109, 243, 76, 121, 251, 67, 210, 33, 157, 73,
    100, 6, 222, 46, 211, 65, 148, 32, 229, 144, 68, 198, 15, 53, 165, 197, 133, 250, 154, 213, 48, 146, 205, 4, 219, 35, 152, 181, 0, 88, 246, 44,
    229, 147, 75, 189, 116, 168, 97, 206, 174, 10, 254, 95, 138, 240, 83, 216, 11, 57, 117, 75, 169, 32, 183, 132, 98, 194, 56, 104, 223, 169, 135, 202,
    119, 23, 255, 136, 26, 238, 1, 53, 111, 78, 160, 31, 182, 117, 39, 148, 99, 190, 227, 6, 125, 254, 84, 57, 166, 23, 235, 143, 39, 112, 20, 59,
};

// The pack's room pictures were cut to the game's 32 steps a colour without rounding, so they are half a step
// too dark. Dark places take on another colour from that, and stand out from tiles that have no HD piece. The
// game's own dots are known: every quarter of a tile gets their average colour back, blended across the tile,
// while the HD detail stays. Characters (4 bits) get one correction for all.
__attribute__((optimize("O3"))) static void HdMatch(int w, int h, int x0, int y0, int px, int py, int depth, const u16* lut) {
    static struct { s32 was[3], is[3], n; } q[33][33], all;
    static s16 add[33][33][3];
    static u16 part[17]; // 65536 / n: the chip has no division
    static u32 line[4][512]; // four lines of dots, a colour in each ten bits
    enum { ONE = 1 | 1 << 10 | 1 << 20, GUARD = ONE * 32, REST = ONE * 60, OUT = 1u << 31 };
    int gx = x0 >> 3, gy = y0 >> 3, cols = ((x0 + w - 1) >> 3) - gx + 1, rows = ((y0 + h - 1) >> 3) - gy + 1;
    if (cols > 33 || rows > 33) return;
    memset(q, 0, sizeof q);
    memset(&all, 0, sizeof all);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            int u = x0 + x, v = y0 + y;
            if (u < 0 || v < 0 || u > 255 || v > 255) continue;
            const u16 *row = &vram[py + v][px], *d = &hd_dots[y * 2 * w * 2 + x * 2];
            u16 c = lut[depth ? row[u / 2] >> (u & 1) * 8 & 255 : row[u / 4] >> (u & 3) * 4 & 15];
            if (!(c & 1) || !(d[0] & d[1] & d[w * 2] & d[w * 2 + 1] & 1)) continue;
            typeof(all)* a = &q[(v >> 3) - gy][(u >> 3) - gx];
            for (int k = 0; k < 3; k++) {
                int at = 11 - k * 5, was = (c >> at & 31) * 4, is = (d[0] >> at & 31) + (d[1] >> at & 31) + (d[w * 2] >> at & 31) + (d[w * 2 + 1] >> at & 31);
                a->was[k] += was; a->is[k] += is;
                all.was[k] += was; all.is[k] += is;
            }
            a->n++; all.n++;
        }
    int mean[3];
    bool match = all.n >= 16;
    for (int k = 0; k < 3; k++) {
        mean[k] = match ? (all.was[k] - all.is[k]) * 4 / all.n : 0; // in sixteenths of a step
        if (mean[k] > 28 || mean[k] < -28) match = false; // meant to look different
    }
    for (int r = 0; r < rows; r++) for (int c = 0; c < cols; c++) for (int k = 0; k < 3; k++) {
        int v = !match ? 0 : depth && q[r][c].n >= 8 ? (q[r][c].was[k] - q[r][c].is[k]) * 4 / q[r][c].n : mean[k];
        add[r][c][k] = (s16)Max(-32, Min(v, 32));
    }
    for (int n = 1; n < 17; n++) part[n] = Min(65536 / n, 65535);
    // The files hold colours in 32 steps too, mixed in a regular pattern of 4x4 dots. The average of the 4x4 dots
    // around each 2x2, as far as they are no more than a step away, is the colour that was meant.
    int W = w * 2, H = h * 2;
    for (int y = 0; y < H; y += 2) {
        for (int l = y ? y + 1 : 0; l < Min(y + 3, H); l++) {
            const u16* d = &hd_dots[l * W];
            u32* to = line[l & 3];
            for (int x = 0; x < W; x++) to[x] = d[x] & 1 ? (d[x] >> 11) << 20 | (d[x] >> 6 & 31) << 10 | (d[x] >> 1 & 31) : OUT;
        }
        // The correction lies between those of the four quarters of this tile, never of another tile.
        const u8* noise = &hd_noise[((y0 * 2 + y) & 31) * 32];
        static int more[33][3];
        int v = y0 * 2 + y, cy = (v >> 5) * 2, fy = Max(0, Min((v & 31) * 2 + 2 - 16, 32));
        int r0 = Max(0, Min(cy - gy, rows - 1)), r1 = Max(0, Min(cy + 1 - gy, rows - 1)), y_from = Max(y - 1, 0), y_to = Min(y + 2, H - 1);
        for (int c = 0; c < cols; c++) for (int k = 0; k < 3; k++) more[c][k] = add[r0][c][k] * (32 - fy) + add[r1][c][k] * fy;
        for (int x = 0; x < W; x += 2) {
            int x_from = Max(x - 1, 0), x_to = Min(x + 2, W - 1), u = x0 * 2 + x, cx = (u >> 5) * 2, fx = Max(0, Min((u & 31) * 2 + 2 - 16, 32));
            const int *m0 = more[Max(0, Min(cx - gx, cols - 1))], *m1 = more[Max(0, Min(cx + 1 - gx, cols - 1))];
            int plus[3], mix[3] = {0};
            for (int k = 0; k < 3; k++) plus[k] = (m0[k] * (32 - fx) + m1[k] * fx) >> 6;
            u32 last = OUT;
            bool even = false; // all of them are near: the same for the four
            for (int i = 0; i < 4; i++) {
                u32 me = line[(y + (i >> 1)) & 3][x + (i & 1)];
                if (me & OUT) continue;
                if (!even && me != last) {
                    u32 sum = 0, n = 0, all = (y_to - y_from + 1) * (x_to - x_from + 1), from = GUARD + ONE - me;
                    for (int b = y_from; b <= y_to; b++) {
                        const u32 *l = &line[b & 3][x_from], *end = l + (x_to - x_from);
                        do {
                            u32 c = *l, far = (c + from) ^ GUARD; // each colour: 0, 1 or 2 if it is near
                            if (!(c & OUT || far & REST || far & far >> 1 & ONE)) { sum += c; n++; }
                        } while (l++ != end);
                    }
                    even = n == all;
                    last = me;
                    for (int k = 0; k < 3; k++) mix[k] = ((int)((sum >> (20 - k * 10) & 1023) * part[n]) >> 8) + plus[k];
                }
                int t = noise[(i >> 1) * 32 + ((u + (i & 1)) & 31)], out = 1;
                for (int k = 0; k < 3; k++) {
                    int to = (mix[k] + t) >> 8;
                    out |= (to < 0 ? 0 : to > 31 ? 31 : to) << (11 - k * 5);
                }
                hd_dots[(y + (i >> 1)) * W + x + (i & 1)] = (u16)out;
            }
        }
    }
}
static void HdFill(HdTex* h) {
    int px = (work->key & 15) * 64, py = work->key & 16 ? 256 : 0, depth = work->key >> 5 & 3, wide = h->tex.width, high = h->tex.height;
    u16 lut[256], *to = h->tex.data;
    for (int i = 0; i < 256; i++) lut[i] = ToPica(work->colours[i], Alpha(work->colours[i], V_PLAIN));
    for (int y = 0; y < h->h; y++) { // first the game's own dots, each four times
        const u16* row = &vram[py + h->y + y][px];
        for (int x = 0; x < h->w; x++) {
            int u = h->x + x;
            u16 c = lut[depth ? row[u / 2] >> (u & 1) * 8 & 255 : row[u / 4] >> (u & 3) * 4 & 15];
            HD_AT(to, wide, x * 2, y * 2) = HD_AT(to, wide, x * 2 + 1, y * 2) = HD_AT(to, wide, x * 2, y * 2 + 1) = HD_AT(to, wide, x * 2 + 1, y * 2 + 1) = c;
        }
    }
    for (int i = 0; i < work->n; i++) {
        const HdPiece* p = work->list[i].p;
        int ox = (work->list[i].x - h->x) * 2, oy = (work->list[i].y - h->y) * 2, w = p->w * 2, rows = p->h * 2;
        if (ox >= wide || oy >= high || ox + w <= 0 || oy + rows <= 0) continue;
        FILE* f = p->file < 8 ? hd_file[p->file] : NULL;
        if (!f || w > 512 || rows > 512 || fseek(f, (long)p->at * 16, SEEK_SET) || fread(hd_dots, 2, w * rows, f) != (size_t)(w * rows)) continue;
        u64 t0 = svcGetSystemTick();
        HdMatch(p->w, p->h, work->list[i].x, work->list[i].y, px, py, depth, lut);
        hd_match_us += Us(svcGetSystemTick() - t0);
        const u16* s = hd_dots;
        for (int y = oy; y < oy + rows; y++, s += w) {
            if (y < 0 || y >= high) continue;
            for (int x = Max(ox, 0); x < Min(ox + w, wide); x++) HD_AT(to, wide, x, y) = s[x - ox];
        }
        work->pasted++;
    }
    GSPGPU_FlushDataCache(to, h->tex.size);
}
static bool HdDo(void) { // the one that has waited for the longest time
    work = NULL;
    for (int i = 0; i < HD_JOBS; i++) if (hd_jobs[i].busy && (!work || (s32)(hd_jobs[i].turn - work->turn) < 0)) work = &hd_jobs[i];
    if (!work) return false;
    __dmb();
    u64 t0 = svcGetSystemTick();
    if (work->phase == HD_SEARCH) HdSearch();
    else for (int i = 0; i < work->parts; i++) HdFill(&hd[work->part[i] - 1]);
    hd_ms += (u32)(Us(svcGetSystemTick() - t0) / 1000);
    __dmb();
    work->busy = false;
    return true;
}
static void HdThread(void* a) { (void)a; for (;;) { LightEvent_Wait(&hd_go); while (HdDo()) ; } }

// ---------------------------------------------------------------- on the main one
static void HdSend(HdJob* j, int phase) {
    j->phase = phase;
    if (!hd_thread) {
        LightEvent_Init(&hd_go, RESET_ONESHOT);
        // Below the sound thread and the movies on their core; else whenever the game waits.
        hd_thread = threadCreate(HdThread, NULL, 0x4000, 0x38, 2, false);
        if (!hd_thread) hd_thread = threadCreate(HdThread, NULL, 0x4000, 0x3D, 0, false);
    }
    j->turn = ++hd_turn;
    __dmb();
    j->busy = true;
    if (hd_thread) LightEvent_Signal(&hd_go); else HdDo();
}
static bool HdStart(HdJob* j) { // picks a texture that has rested for a moment, the busiest first
    int best = -1;
    for (int i = 0; i < MAX_TEX; i++) {
        TexEntry* e = &entries[i];
        if (!e->live || e->hd_state || e->depth > 1 || e->twin != TWIN_NONE || (e->key >> 7 & 3) != V_PLAIN) continue;
        if ((s32)(frame_no - e->changed) < 4 || frame_no - e->last_frame > 4 || !HdCurrent(e)) continue;
        if (best < 0 || e->busy > entries[best].busy) best = i;
    }
    if (best < 0) return false;
    TexEntry* e = &entries[best];
    j->e = e; j->key = e->key; j->changed = e->changed;
    memset(j->colours, 0, sizeof j->colours);
    memcpy(j->colours, &vram[(e->key >> 16 & 0x7FFF) >> 6][(e->key >> 16 & 63) * 16], (e->depth ? 256 : 16) * 2);
    j->uploads = 0;
    int px = (e->key & 15) * 64, py = e->key & 16 ? 256 : 0;
    for (int i = 0; hd_sents && i < hd_upload_count && j->uploads < HD_NEAR; i++) {
        const HdUpload* u = &hd_uploads[i];
        if (u->x < px + (e->depth ? 128 : 64) && u->x + u->w > px && u->y < py + 256 && u->y + u->h > py) j->near[j->uploads++] = *u;
    }
    e->hd_state = 1;
    hd_pages++;
    HdSend(j, HD_SEARCH);
    return true;
}
static void HdSweep(void) {
    for (int i = 0; i < HD_TEX; i++) {
        HdTex* h = &hd[i];
        if (!h->has_mem || h->of || h->filling || !Finished(h->last_frame)) continue;
        hd_bytes -= h->tex.size;
        C3D_TexDelete(&h->tex);
        h->has_mem = h->ready = false;
    }
}
static bool HdEvict(void) { // the page that has not been seen for the longest time
    TexEntry* old = NULL;
    u32 seen = frame_no;
    for (int i = 0; i < MAX_TEX; i++) {
        TexEntry* e = &entries[i];
        if (!e->hd) continue;
        bool now = false;
        for (int k = 0; k < HD_JOBS; k++) now |= hd_jobs[k].e == e;
        if (now) continue;
        u32 last = 0;
        for (int k = e->hd; k; k = hd[k - 1].next) last = hd[k - 1].last_frame > last ? hd[k - 1].last_frame : last;
        if (frame_no - last < 120 || !Finished(last) || last >= seen) continue;
        old = e; seen = last;
    }
    if (!old) return false;
    NoHd(old);
    hd_evicted++;
    HdSweep();
    return true;
}
static bool HdRoom(HdJob* j, TexEntry* e) {
    for (int k = 0; k < j->parts; k++) {
        const HdBox* b = &j->box[k];
        int w = HdPower((b->x1 - b->x0) * 2), h = HdPower((b->y1 - b->y0) * 2), at = -1;
        do {
            for (int i = 0; i < HD_TEX && at < 0; i++) if (!hd[i].has_mem) at = i;
            if (at >= 0 && linearSpaceFree() > (u32)(w * h * 2) + HD_SPARE && C3D_TexInit(&hd[at].tex, w, h, GPU_RGBA5551)) break;
            at = -1;
        } while (HdEvict());
        if (at < 0) return false;
        HdTex* t = &hd[at];
        C3D_TexSetFilter(&t->tex, GPU_LINEAR, GPU_LINEAR);
        C3D_TexSetWrap(&t->tex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
        t->has_mem = true; t->ready = false; t->filling = true;
        t->last_frame = 0; t->of = e;
        t->x = b->x0; t->y = b->y0; // the rest of the texture holds what lies beside the pieces
        t->w = (s16)Min(w / 2, 256 - t->x); t->h = (s16)Min(h / 2, 256 - t->y);
        t->next = e->hd;
        e->hd = (u16)(at + 1);
        j->part[k] = (u16)(at + 1);
        hd_bytes += t->tex.size;
    }
    return true;
}
static void HdStep(HdJob* j) {
    TexEntry* e = j->e;
    bool same = e->live && e->key == j->key && e->changed == j->changed;
    if (j->phase == HD_FILL) {
        for (int i = 0; i < j->parts; i++) {
            HdTex* h = &hd[j->part[i] - 1];
            h->filling = false;
            same = same && h->of == e;
        }
        for (int i = 0; same && i < j->parts; i++) hd[j->part[i] - 1].ready = true;
        hd_fit += same;
        hd_pieces += j->pasted;
        dirty |= same;
        j->e = NULL;
        return;
    }
    hd_known += j->known;
    if (hd_lines < 60) {
        hd_lines++;
        Port_Log("hd: page %lu,%d, %d bits, colours at %lu,%lu: %s, %d pieces fit, in %d parts", (j->key & 15) * 64, j->key & 16 ? 256 : 0, j->key & 32 ? 8 : 4,
                 (j->key >> 16 & 63) * 16, j->key >> 22 & 511, j->known ? "known" : "not known", j->n, j->parts);
    }
    j->e = NULL;
    if (!same || !j->n) return;
    if (j->list[0].p->at == 0xFFFFFFFF || !hd_file[0]) { // a check of the names: nothing to show
        hd_fit++;
        hd_pieces += j->n;
        for (int i = 0; i < j->parts; i++) hd_bytes += HdCost(&j->box[i]) * 2; // what it would take
        return;
    }
    j->e = e;
    bool room = HdRoom(j, e);
    if (!room) {
        for (int i = e->hd; i; i = hd[i - 1].next) hd[i - 1].filling = false;
        NoHd(e);
        e->changed = frame_no + 300; // later again
        hd_no_room++;
        j->e = NULL;
        return;
    }
    u64 cells = 0; // these are watched for changes
    for (int i = 0; i < j->parts; i++) {
        const HdTex* h = &hd[j->part[i] - 1];
        for (int y = h->y >> 5; y <= (h->y + h->h - 1) >> 5; y++) for (int x = h->x >> 5; x <= (h->x + h->w - 1) >> 5; x++) cells |= 1ull << (y * 8 + x);
    }
    if (cells & ~e->cells) DecodeCells(e, cells & ~e->cells);
    j->changed = e->changed;
    j->pasted = 0;
    HdSend(j, HD_FILL);
}
static void HdWork(void) { // once a picture; hardly takes any time
    if (hd_count < 0) HdOpen();
    if (!hd_count && !hd_sents) return;
    HdSweep();
    bool more = true;
    for (int i = 0; i < HD_JOBS; i++) {
        HdJob* j = &hd_jobs[i];
        if (j->busy) continue;
        __dmb();
        if (j->e) HdStep(j);
        if (!j->e && more) more = HdStart(j);
    }
}
void Gpu3ds_HdLog(void) {
    if (hd_count + hd_sents > 0)
        Port_Log("hd: %d textures looked at, %d with known colours, %d replaced with %d pieces, %lu KB used, no room %d, taken back %d, %lu ms of work (%lu on colours) | %lu KB free",
                 hd_pages, hd_known, hd_fit, hd_pieces, (unsigned long)hd_bytes / 1024, hd_no_room, hd_evicted, (unsigned long)hd_ms, (unsigned long)hd_match_us / 1000, (unsigned long)linearSpaceFree() / 1024);
}
