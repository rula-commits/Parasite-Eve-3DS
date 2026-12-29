// Disc image reads through a small cache with read-ahead. Movies read picture
// and sound from two places of one file, a sector at a time; the C library
// would fetch a whole buffer from the SD card again for each jump.
#include <3ds.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "port_3ds.h"

#define BLOCK 0x10000
#define SLOTS 16
enum { EMPTY, LOADING, READY };
typedef struct { int fd; u32 block, used; int state, bytes; } Slot;

static Slot slots[SLOTS];
static u8 data[SLOTS][BLOCK] __attribute__((aligned(64)));
static LightLock lock, io;
static CondVar loaded;
static LightEvent wake;
static u32 tick;
static bool started;
static volatile bool stop;
static Thread helper;
static struct { int fd; u32 block; } wanted;

static Slot* Find(int fd, u32 block) {
    for (int i = 0; i < SLOTS; i++)
        if (slots[i].state != EMPTY && slots[i].fd == fd && slots[i].block == block) return &slots[i];
    return NULL;
}
static Slot* Take(int fd, u32 block) { // oldest slot nobody is filling
    Slot* best = NULL;
    for (int i = 0; i < SLOTS; i++) {
        if (slots[i].state == LOADING) continue;
        if (!best || slots[i].state == EMPTY || (best->state != EMPTY && slots[i].used < best->used)) best = &slots[i];
        if (best->state == EMPTY) break;
    }
    if (best) *best = (Slot){fd, block, ++tick, LOADING, 0};
    return best;
}
static void Load(Slot* s) { // called without `lock`; s is LOADING, so it is ours
    u8* to = data[s - slots];
    int got = 0;
    LightLock_Lock(&io);
    for (int tries = 0; tries < 3 && got <= 0; tries++)
        if (lseek(s->fd, (off_t)s->block * BLOCK, SEEK_SET) >= 0) got = read(s->fd, to, BLOCK);
    LightLock_Unlock(&io);
    LightLock_Lock(&lock);
    s->bytes = got > 0 ? got : 0;
    s->state = got > 0 ? READY : EMPTY;
    CondVar_Broadcast(&loaded);
    LightLock_Unlock(&lock);
}

static void Helper(void* a) {
    (void)a;
    while (!stop) {
        LightEvent_Wait(&wake);
        LightLock_Lock(&lock);
        Slot* s = !stop && wanted.fd >= 0 && !Find(wanted.fd, wanted.block) ? Take(wanted.fd, wanted.block) : NULL;
        LightLock_Unlock(&lock);
        if (s) Load(s);
    }
}

static void Start(void) {
    LightLock_Init(&lock);
    LightLock_Init(&io);
    CondVar_Init(&loaded);
    LightEvent_Init(&wake, RESET_ONESHOT);
    started = true;
    helper = threadCreate(Helper, NULL, 0x4000, 0x2E, 0, false); // nearly always asleep, waiting for the card
}

int Port_DiscRead(FILE* f, uint64_t offset, void* out, size_t size) {
    u64 t0 = Port_Us();
    int fd = fileno(f), ok = 1;
    u8* to = out;
    const char* was = g_where;
    if (was && !strcmp(was, "the game")) g_where = "reading the disc"; else was = NULL;
    if (!started) Start(); // first read: no other thread uses the disc yet
    LightLock_Lock(&lock);
    while (size) {
        u32 block = (u32)(offset / BLOCK), at = (u32)(offset % BLOCK);
        Slot* s = Find(fd, block);
        if (!s) {
            s = Take(fd, block);
            if (!s) { CondVar_Wait(&loaded, &lock); continue; }
            LightLock_Unlock(&lock);
            Load(s);
            LightLock_Lock(&lock);
            if (s->fd != fd || s->block != block || s->state != READY) {
                if (s->state == EMPTY) { ok = 0; break; }
                continue;
            }
        } else if (s->state == LOADING) {
            CondVar_Wait(&loaded, &lock);
            continue;
        }
        if (at >= (u32)s->bytes) { ok = 0; break; }
        size_t n = s->bytes - at;
        if (n > size) n = size;
        s->used = ++tick;
        memcpy(to, data[s - slots] + at, n);
        to += n;
        offset += n;
        size -= n;
        if (at + n > BLOCK / 4 && s->bytes == BLOCK && helper && !Find(fd, block + 1)) {
            wanted.fd = fd;
            wanted.block = block + 1;
            LightEvent_Signal(&wake);
        }
    }
    LightLock_Unlock(&lock);
    if (was) g_where = was;
    g_port.disc_us += Port_Us() - t0;
    return ok;
}

// The next file opened can get the same number, so forget this one's blocks.
void Port_DiscForget(FILE* f) {
    if (!started) return;
    int fd = fileno(f);
    LightLock_Lock(&lock);
    if (wanted.fd == fd) wanted.fd = -1;
    for (int i = 0; i < SLOTS; i++) {
        if (slots[i].fd != fd) continue;
        while (slots[i].state == LOADING) CondVar_Wait(&loaded, &lock);
        slots[i].state = EMPTY;
    }
    LightLock_Unlock(&lock);
}

void Port_DiscStop(void) {
    if (!helper) return;
    stop = true;
    LightEvent_Signal(&wake);
    threadJoin(helper, 2000000000ULL);
    helper = NULL;
}
