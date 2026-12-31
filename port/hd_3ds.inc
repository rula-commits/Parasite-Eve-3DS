// HD textures from a DuckStation pack (part of gpu_3ds.c). tools/hd-textures.html
// makes the files in sdmc:/parasite-eve/hd/ from the player's own pack.
//
// DuckStation names a picture after two fingerprints (XXH3): of dots in video memory,
// and of the colours they use. "texpage" pictures go by the very rectangle that they
// replace. "texupload" ones go by a whole picture as the game sent it to video
// memory, and by a place in it. The same is worked out here. Where both fit, a
// copy of the texture page is made at twice its size, with the pieces in their
// places. All of it is done bit by bit between pictures; until it is ready, and for
// everything that does not fit, the game's own texture is drawn.
#define XXH_INLINE_ALL
#define XXH_NO_STDLIB_DUMMY
#include "platform/duck_xxhash.h"
#define HD_FOLDER "sdmc:/parasite-eve/hd/"
typedef struct { u64 colours, dots; u32 at; u16 w, h, x, y; u8 mode, lo, hi, file; } HdPiece; // at: in 16 bytes; mode: 0 for 4 bits, 1 for 8
#define HD_TEX 28
#define HD_PIECES 160
#define HD_UPLOADS 1024
typedef struct { C3D_Tex tex; TexEntry* of; u32 last_frame; bool has_mem, ready; } HdTex;
static HdTex hd[HD_TEX];
static HdPiece *hd_index, *hd_sent; // by rectangle, sorted by colours; by upload, sorted by dots
static int hd_sents;
typedef struct { u8 mode, lo, hi; int from, to; } HdGroup; // the same range of colours
static HdGroup* hd_groups;
static int hd_group_count;
typedef struct { s16 x, y, w, h; int from, to; bool known; } HdUpload; // known: from and to are worked out
static HdUpload hd_uploads[HD_UPLOADS];
static int hd_upload_count, hd_uploads_known, hd_uploads_seen, hd_no_room;
static int hd_count = -1; // -1: not looked for yet
static FILE* hd_file[8];
static int hd_pages, hd_known, hd_fit, hd_pieces, hd_lines; // for the log
static u16* hd_dots;
static struct {
    TexEntry* e;
    u32 key, changed;
    int at, end, n, step, group, upload;
    bool known, again;
    int x, y, w, h;
    u64 hash;
    HdTex* to;
    struct { const HdPiece* p; s16 x, y; } list[HD_PIECES];
} hd_job;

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

static void NoHd(TexEntry* e) {
    if (e->hd) hd[e->hd - 1].of = NULL;
    e->hd = 0;
    e->hd_state = 0;
    e->changed = frame_no;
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
    hd_uploads[n] = (HdUpload){(s16)x, (s16)y, (s16)w, (s16)h, 0, 0, false};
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
static u64 HdDots(const TexEntry* e, const HdPiece* p) {
    int shift = e->depth ? 1 : 2, x = p->x >> shift, w = ((p->x + p->w) >> shift) - x;
    x += (e->key & 15) * 64;
    if (w <= 0 || p->y + p->h > 256 || x + w > VW) return 0;
    return HdHash(x, (e->key & 16 ? 256 : 0) + p->y, w, p->h);
}
static const u16* HdColours(const TexEntry* e) { return &vram[(e->key >> 16 & 0x7FFF) >> 6][(e->key >> 16 & 63) * 16]; }
static bool HdColoursFit(const TexEntry* e, const HdPiece* p) {
    static u64 last;
    static const TexEntry* of;
    static u32 at;
    static int lo = -1, hi;
    if (of != e || at != frame_no || lo != p->lo || hi != p->hi) {
        of = e; at = frame_no; lo = p->lo; hi = p->hi;
        last = XXH3_64bits(HdColours(e) + lo, (hi - lo + 1) * 2);
    }
    return last == p->colours || (p->lo && XXH3_64bits(HdColours(e), (p->hi - p->lo + 1) * 2) == p->colours); // older packs counted from the start
}
static bool HdCurrent(const TexEntry* e) { // the page has not been drawn into
    int gx = e->key & 15, gy = e->key & 16 ? 8 : 0, clut = e->key >> 16 & 0x7FFF;
    if (gx + e->depth > 15 || (e->depth && (clut & 63) > 48)) return false;
    for (int i = 0; i < 8; i++) if (!cpu_ok[gy + i][gx] || !cpu_ok[gy + i][gx + e->depth]) return false;
    for (int i = 0; i <= (e->depth ? 15 : 0); i++) if (!cpu_ok[(clut >> 6) >> 5][((clut & 63) + i) >> 2]) return false;
    return true;
}
static bool HdStart(void) { // picks a texture that has rested for a moment, the busiest first
    int best = -1;
    for (int i = 0; i < MAX_TEX; i++) {
        TexEntry* e = &entries[i];
        if (!e->live || e->hd_state || e->depth > 1 || e->twin != TWIN_NONE || (e->key >> 7 & 3) != V_PLAIN) continue;
        if (frame_no - e->changed < 12 || frame_no - e->last_frame > 4 || !HdCurrent(e)) continue;
        if (best < 0 || e->busy > entries[best].busy) best = i;
    }
    if (best < 0) return false;
    TexEntry* e = &entries[best];
    hd_job.e = e; hd_job.key = e->key; hd_job.changed = e->changed;
    hd_job.at = hd_job.end = hd_job.n = hd_job.step = hd_job.group = hd_job.upload = 0;
    hd_job.w = 0; hd_job.to = NULL; hd_job.known = hd_job.again = false;
    e->hd_state = 1;
    hd_pages++;
    return true;
}
static void HdKeep(const HdPiece* p, int x, int y) { // larger ones first; those inside of another are not needed
    int size = p->w * p->h, i;
    if (x >= 256 || y >= 256 || x + p->w <= 0 || y + p->h <= 0) return;
    for (i = 0; i < hd_job.n; i++) {
        const HdPiece* q = hd_job.list[i].p;
        int qx = hd_job.list[i].x, qy = hd_job.list[i].y;
        if (x >= qx && y >= qy && x + p->w <= qx + q->w && y + p->h <= qy + q->h) return;
    }
    for (i = 0; i < hd_job.n && hd_job.list[i].p->w * hd_job.list[i].p->h >= size; i++) ;
    if (i >= HD_PIECES) return;
    int last = hd_job.n < HD_PIECES ? hd_job.n++ : HD_PIECES - 1;
    for (; last > i; last--) hd_job.list[last] = hd_job.list[last - 1];
    hd_job.list[i].p = p; hd_job.list[i].x = (s16)x; hd_job.list[i].y = (s16)y;
}
static int HdBound(const HdPiece* a, int lo, int hi, u64 v, bool dots, bool after) { // first one that is not below v, or above it
    while (lo < hi) {
        int m = (lo + hi) / 2;
        u64 k = dots ? a[m].dots : a[m].colours;
        if (k < v || (after && k == v)) lo = m + 1; else hi = m;
    }
    return lo;
}
// Looks for pieces, for two milliseconds at a time. true: all were looked at.
static bool HdSearch(TexEntry* e, u64 t0) {
    for (;;) {
        while (hd_job.at < hd_job.end) {
            const HdPiece* p = &hd_index[hd_job.at++];
            if (p->x != hd_job.x || p->y != hd_job.y || p->w != hd_job.w || p->h != hd_job.h) {
                hd_job.x = p->x; hd_job.y = p->y; hd_job.w = p->w; hd_job.h = p->h;
                hd_job.hash = HdDots(e, p);
            }
            if (hd_job.hash == p->dots) HdKeep(p, p->x, p->y);
            if (Us(svcGetSystemTick() - t0) > 2000) return false;
        }
        if (hd_job.group < hd_group_count) { // the next range of colours; twice for older packs, which counted from the start
            const HdGroup* g = &hd_groups[hd_job.group];
            if (g->mode == e->depth) {
                u64 v = XXH3_64bits(HdColours(e) + (hd_job.again ? 0 : g->lo), (g->hi - g->lo + 1) * 2);
                hd_job.at = HdBound(hd_index, g->from, g->to, v, false, false);
                hd_job.end = HdBound(hd_index, hd_job.at, g->to, v, false, true);
                hd_job.known |= hd_job.end > hd_job.at;
            }
            hd_job.again = !hd_job.again && g->lo && g->mode == e->depth;
            if (!hd_job.again) hd_job.group++;
            if (Us(svcGetSystemTick() - t0) > 2000) return false;
            continue;
        }
        if (hd_job.upload >= hd_upload_count) return true;
        HdUpload* u = &hd_uploads[hd_job.upload++];
        int px = (e->key & 15) * 64, py = e->key & 16 ? 256 : 0, per = e->depth ? 2 : 4;
        if (u->x >= px + 256 / per || u->x + u->w <= px || u->y >= py + 256 || u->y + u->h <= py) continue;
        if (!u->known) {
            u64 v = HdHash(u->x, u->y, u->w, u->h);
            u->from = HdBound(hd_sent, 0, hd_sents, v, true, false);
            u->to = HdBound(hd_sent, u->from, hd_sents, v, true, true);
            u->known = true;
            hd_uploads_seen++;
            hd_uploads_known += u->to > u->from;
            if (hd_lines < 200) {
                hd_lines++;
                Port_Log("hd: upload %d,%d %dx%d %08lX%08lX: %d pieces", u->x, u->y, u->w, u->h, (unsigned long)(v >> 32), (unsigned long)v, u->to - u->from);
            }
        }
        for (int i = u->from; i < u->to; i++) {
            const HdPiece* p = &hd_sent[i];
            if (p->mode != e->depth || !HdColoursFit(e, p)) continue;
            hd_job.known = true;
            HdKeep(p, (u->x - px) * per + p->x, u->y - py + p->y);
        }
        if (Us(svcGetSystemTick() - t0) > 2000) return false;
    }
}
static HdTex* HdRoom(void) {
    HdTex* old = NULL;
    for (int i = 0; i < HD_TEX; i++) {
        HdTex* h = &hd[i];
        if (!h->has_mem) {
            if (linearSpaceFree() < 6 * 1024 * 1024 || !C3D_TexInit(&h->tex, 512, 512, GPU_RGBA5551)) break;
            C3D_TexSetFilter(&h->tex, GPU_LINEAR, GPU_LINEAR);
            C3D_TexSetWrap(&h->tex, GPU_REPEAT, GPU_REPEAT);
            h->has_mem = true;
        }
        if (!Finished(h->last_frame) || (h->of && frame_no - h->last_frame < 240)) continue;
        if (!h->of) return h;
        if (!old || h->last_frame < old->last_frame) old = h;
    }
    if (old) { old->of->hd = 0; old->of->hd_state = 0; old->of->changed = frame_no; }
    return old;
}
#define HD_AT(base, x, y) ((base)[((y) >> 3) * 512 * 8 + ((x) >> 3) * 64 + morton[(y) & 7][(x) & 7]])
static void HdPlain(const TexEntry* e, u16* to, int y0, int y1) { // the game's own page, each dot four times
    int px = (e->key & 15) * 64, py = e->key & 16 ? 256 : 0, clut = e->key >> 16 & 0x7FFF;
    u16 lut[256];
    for (int i = 0; i < (e->depth ? 256 : 16); i++) { u16 c = vram[clut >> 6][((clut & 63) * 16 + i) & (VW - 1)]; lut[i] = ToPica(c, Alpha(c, V_PLAIN)); }
    for (int y = y0; y < y1; y++)
        for (int x = 0; x < 256; x++) {
            u16 c = lut[e->depth ? vram[py + y][px + x / 2] >> (x & 1) * 8 & 255 : vram[py + y][px + x / 4] >> (x & 3) * 4 & 15];
            HD_AT(to, x * 2, y * 2) = HD_AT(to, x * 2 + 1, y * 2) = HD_AT(to, x * 2, y * 2 + 1) = HD_AT(to, x * 2 + 1, y * 2 + 1) = c;
        }
}
static bool HdPaste(const HdPiece* p, int at_x, int at_y, u16* to) {
    FILE* f = p->file < 8 ? hd_file[p->file] : NULL;
    int w = p->w * 2, h = p->h * 2;
    if (!f || w > 512 || h > 512 || fseek(f, (long)p->at * 16, SEEK_SET) || fread(hd_dots, 2, w * h, f) != (size_t)(w * h)) return false;
    const u16* s = hd_dots;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++, s++)
{
            int tx = at_x * 2 + x, ty = at_y * 2 + y;
            if (tx >= 0 && tx < 512 && ty >= 0 && ty < 512) HD_AT(to, tx, ty) = *s;
        }
    return true;
}
static void HdWork(void) { // a few milliseconds a picture at most
    if (hd_count < 0) HdOpen();
    if (!hd_count && !hd_sents) return;
    u64 t0 = svcGetSystemTick();
    TexEntry* e = hd_job.e;
    if (e && (!e->live || e->key != hd_job.key || e->changed != hd_job.changed)) { // the texture is another one now
        if (hd_job.to) hd_job.to->of = NULL;
        hd_job.e = e = NULL;
    }
    if (!e && !HdStart()) return;
    e = hd_job.e;
    if (!hd_job.to && !hd_job.step) {
        if (!HdSearch(e, t0)) return;
        hd_job.step = 1;
        hd_known += hd_job.known;
        if (hd_lines < 200) {
            hd_lines++;
            Port_Log("hd: page %lu,%d, %d bits, colours at %lu,%lu: %s, %d pieces fit", (e->key & 15) * 64, e->key & 16 ? 256 : 0, e->depth ? 8 : 4,
                     (e->key >> 16 & 63) * 16, e->key >> 22 & 511, hd_job.known ? "known" : "not known", hd_job.n);
        }
    }
    if (!hd_job.n) { hd_job.e = NULL; return; }
    if (hd_job.list[0].p->at == 0xFFFFFFFF || !hd_file[0]) { // a check of the names: nothing to show
        hd_fit++;
        hd_pieces += hd_job.n;
        hd_job.e = NULL;
        return;
    }
    if (!hd_job.to) {
        HdTex* h = HdRoom();
        if (!h) { hd_no_room++; e->hd_state = 0; e->changed = frame_no; hd_job.e = NULL; return; }
        h->of = e;
        h->ready = false;
        h->last_frame = 0;
        e->hd = (u8)(h - hd + 1);
        hd_job.to = h;
        if (~e->cells) { DecodeCells(e, ~e->cells); hd_job.changed = e->changed; } // so that every later change of the page is noticed
        hd_job.step = 0;
        return;
    }
    u16* to = hd_job.to->tex.data;
    for (; hd_job.step < 8 + hd_job.n; ) {
        int s = hd_job.step++;
        if (s < 8) HdPlain(e, to, s * 32, s * 32 + 32);
        else if (HdPaste(hd_job.list[s - 8].p, hd_job.list[s - 8].x, hd_job.list[s - 8].y, to)) hd_pieces++;
        if (Us(svcGetSystemTick() - t0) > 1500) break;
    }
    if (hd_job.step < 8 + hd_job.n) return;
    hd_job.to->ready = true;
    hd_fit++;
    if (hd_fit <= 60) Port_Log("hd: page %lu,%d is ready with %d pieces", (e->key & 15) * 64, e->key & 16 ? 256 : 0, hd_job.n);
    hd_job.e = NULL;
    dirty = true;
}
void Gpu3ds_HdLog(void) {
    if (hd_count + hd_sents > 0)
        Port_Log("hd: %d textures looked at, %d with known colours, %d replaced with %d pieces, no room %d times | uploads: %d looked at, %d known | %lu KB free",
                 hd_pages, hd_known, hd_fit, hd_pieces, hd_no_room, hd_uploads_seen, hd_uploads_known, (unsigned long)linearSpaceFree() / 1024);
}
