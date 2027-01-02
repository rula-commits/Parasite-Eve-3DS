// Clocks, threads, sound output, buttons, log and bottom screen for PsyZ on the 3DS.
#include <sys/stat.h>
#include <errno.h>
#include <dirent.h>
#include <3ds.h>
#include <sys/iosupport.h>
#include <malloc.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <psyz.h>
#include <psyz/audio.h>
#include <psyz/gpu.h>
#include <psyz/spu.h>
#include <psyz/system.h>
#include <psyz/video.h>
#include <libetc.h>
#include "internal.h"
#include "../src/psyz/os.h"
#include "port_3ds.h"

u32 __stacksize__ = 0x80000;
u32 __ctru_heap_size = 12 * 1024 * 1024; // all the rest is for graphics, not just the usual 32 MB

static u64 NowUs(void) {
    static u64 base;
    u64 t = svcGetSystemTick();
    if (!base) base = t;
    return (t - base) / (SYSCLOCK_ARM11 / 1000000.0);
}

uint64_t Port_Us(void) { return NowUs(); }

// ---------------------------------------------------------------- log
// The game only fills a buffer; a separate thread does the slow card writes.
static char log_ring[2][16384];
static int log_len[2], log_cur;
static LightLock log_lock;
static LightEvent log_wake;
static Thread log_thread;
static FILE* log_file;
static volatile bool log_stop;

__attribute__((weak)) void Port_GameState(char* out, int n) { *out = 0; (void)n; }
static u32 *stack_top; // of the game's thread
// Lists the calls the game's thread is inside: words on its stack that point just
// after a call instruction. Old ones can be among them.
static void WriteCalls(FILE* f) {
    MemInfo mem;
    PageInfo page;
    u32 code = 0x00100000, code_end = 0, low = 0;
    if (R_SUCCEEDED(svcQueryMemory(&mem, &page, (u32)WriteCalls))) code = mem.base_addr, code_end = mem.base_addr + mem.size;
    if (R_SUCCEEDED(svcQueryMemory(&mem, &page, (u32)stack_top - 4))) low = mem.base_addr;
    if (!code_end || !low) return;
    u32* end = stack_top - 6000 > (u32*)low ? stack_top - 6000 : (u32*)low;
    int n = 0;
    fprintf(f, "calls (code at %08lx):", (unsigned long)code);
    for (u32* p = stack_top - 1; p >= end && n < 220; p--) {
        u32 v = *p;
        if (v & 3 || v < code + 4 || v >= code_end) continue;
        u32 before = *(u32*)(v - 4);
        if ((before & 0x0F000000) != 0x0B000000 && (before & 0xFE000000) != 0xFA000000 && (before & 0x0FFFFFF0) != 0x012FFF30) continue;
        fprintf(f, "%s%05x:%lx", n++ % 8 ? " " : "\n", (unsigned)((stack_top - p) * 4), (unsigned long)(v - code));
    }
    fprintf(f, "\n");
}

static bool IsCall(u32 v, u32 code, u32 code_end) { // does v point just after a call?
    if (v & 3 || v < code + 4 || v >= code_end) return false;
    u32 before = *(u32*)(v - 4);
    return (before & 0x0F000000) == 0x0B000000 || (before & 0xFE000000) == 0xFA000000 || (before & 0x0FFFFFF0) == 0x012FFF30;
}

// Everything known when the program ends by a fault or by its own decision.
static char messages[8192]; // what the game prints for a developer
static FILE* message_file;
void Port_CrashReport(const char* why, const uint32_t* r) { // r: r0-r12, sp, lr, pc, cpsr, or NULL
    static volatile bool once;
    if (once) return;
    once = true;
    if (message_file) fflush(message_file);
    FILE* f = fopen("sdmc:/parasite-eve/crash.txt", "a");
    if (!f) return;
    char state[200];
    Port_GameState(state, sizeof state);
    fprintf(f, "\n%s [%lu ms] %s\nwhile: %s\n%s\nsharp %d smooth %d, stalls %lu, %lu KB graphics memory free\n", PORT_NAME,
            (unsigned long)(NowUs() / 1000), why, g_where, state, Gpu3ds_GetWide(), Gpu3ds_GetSmooth(),
            (unsigned long)g_port.stalls, (unsigned long)linearSpaceFree() / 1024);
    if (r) {
        for (int i = 0; i < 17; i++) fprintf(f, "%s%08lx", i % 6 ? " " : i ? "\n" : "registers\n", (unsigned long)r[i]);
        fprintf(f, "\n");
    }
    fflush(f);
    MemInfo mem;
    PageInfo page;
    u32 sp = r ? r[13] : (u32)__builtin_frame_address(0), code = 0x100000, code_end = 0;
    if (R_SUCCEEDED(svcQueryMemory(&mem, &page, (u32)WriteCalls))) code = mem.base_addr, code_end = mem.base_addr + mem.size;
    if (code_end && R_SUCCEEDED(svcQueryMemory(&mem, &page, sp)) && mem.state != MEMSTATE_FREE) {
        int n = 0;
        fprintf(f, "calls (code at %08lx):", (unsigned long)code);
        for (u32 at = sp & ~3u; at < mem.base_addr + mem.size && n < 80; at += 4)
            if (IsCall(*(u32*)at, code, code_end))
                fprintf(f, "%s%05x:%lx", n++ % 8 ? " " : "\n", (unsigned)((at - sp) & 0xFFFFF), (unsigned long)(*(u32*)at - code));
        fprintf(f, "\n");
    }
    for (int k = 0; k < 2; k++) fwrite(log_ring[k], 1, log_len[k], f); // log lines still waiting
    fclose(f);
}

static u8 fault_stack[0x8000] __attribute__((aligned(8)));
static ERRF_ExceptionData fault_data;
static void __attribute__((noreturn)) OnFault(ERRF_ExceptionInfo* e, CpuRegisters* c) {
    static const char* const kinds[] = {"fault: bad jump", "fault: bad address", "fault: bad instruction", "fault: arithmetic"};
    u32 r[17];
    memcpy(r, c->r, 13 * 4);
    r[13] = c->sp; r[14] = c->lr; r[15] = c->pc; r[16] = c->cpsr;
    char why[96];
    snprintf(why, sizeof why, "%s, address %08lx, status %08lx", kinds[e->type & 3], (unsigned long)e->far, (unsigned long)e->fsr);
    Port_CrashReport(why, r);
    svcExitProcess();
    for (;;) ;
}
void Port_TestFault(void) { // tests: emulators do not hand faults to the program
    ERRF_ExceptionInfo e = {.type = ERRF_EXCEPTION_DATA_ABORT, .fsr = 5, .far = 8};
    CpuRegisters c = {.sp = (u32)__builtin_frame_address(0), .lr = 0x100100, .pc = (u32)Port_TestFault, .cpsr = 0x10};
    OnFault(&e, &c);
}

static Thread watch_thread;
static volatile bool watch_stop;
static void WatchThread(void* arg);
static void LogThread(void* arg) {
    (void)arg;
    for (;;) {
        LightEvent_WaitTimeout(&log_wake, 1000000000LL);
        LightLock_Lock(&log_lock);
        int b = log_cur, n = log_len[b];
        log_cur ^= 1;
        log_len[log_cur] = 0;
        LightLock_Unlock(&log_lock);
        if (n) { fwrite(log_ring[b], 1, n, log_file); fflush(log_file); }
        if (log_stop && !n) return;
    }
}

static void LogV(const char* fmt, va_list ap) {
    char line[400];
    int n = snprintf(line, sizeof line, "[%7lu ms] ", (unsigned long)(NowUs() / 1000));
    n += vsnprintf(line + n, sizeof line - n - 1, fmt, ap);
    if (n > (int)sizeof line - 2) n = sizeof line - 2;
    if (n && line[n - 1] != '\n') line[n++] = '\n';
    if (!log_file) return;
    LightLock_Lock(&log_lock);
    if (log_len[log_cur] + n <= (int)sizeof log_ring[0]) {
        memcpy(log_ring[log_cur] + log_len[log_cur], line, n);
        log_len[log_cur] += n;
    }
    LightLock_Unlock(&log_lock);
}
void Port_Log(const char* fmt, ...) { va_list ap; va_start(ap, fmt); LogV(fmt, ap); va_end(ap); }

// ------------------------------------------------------------ replacing files
// The console refuses to rename a file onto one that is there, and the C library
// here does not make up for it. Every save, card and settings file is replaced by
// a rename, so the old file steps aside first and comes back if that fails.
int __real_rename(const char*, const char*);
#define ASIDE ".old~"
int __wrap_rename(const char* from, const char* to) {
    struct stat a, b;
    char aside[300];
    if (stat(from, &a) || !S_ISREG(a.st_mode) || stat(to, &b) || !S_ISREG(b.st_mode) || !strcmp(from, to) ||
        snprintf(aside, sizeof aside, "%s" ASIDE, to) >= (int)sizeof aside) return __real_rename(from, to);
    remove(aside);
    int r = __real_rename(to, aside);
    if (!r && (r = __real_rename(from, to))) {
        int why = errno;
        __real_rename(aside, to);
        errno = why;
    }
    if (r) Port_Log("cannot replace %s: error %08x", to, errno);
    else remove(aside);
    return r;
}
// After a crash or an empty battery in the middle of that: put old files back
// where the new one is missing, and clear unfinished ones away.
void Port_RecoverFiles(const char* folder) {
    static char name[64][96];
    int n = 0;
    DIR* d = opendir(folder);
    if (!d) return;
    for (struct dirent* e; n < 64 && (e = readdir(d));) {
        size_t len = strlen(e->d_name), end = sizeof ASIDE - 1;
        bool old = len > end && !strcmp(e->d_name + len - end, ASIDE);
        bool part = (!strncmp(e->d_name, "quicksave_", 10) && strstr(e->d_name, ".tmp.")) ||
                    ((!strncmp(e->d_name, "pe_mods.ini.", 12) || !strncmp(e->d_name, ".pe-save-", 9)) && len > 4 && !strcmp(e->d_name + len - 4, ".tmp"));
        if ((old || part) && len < sizeof name[0]) strcpy(name[n++], e->d_name);
    }
    closedir(d);
    for (int i = 0; i < n; i++) {
        char path[300], to[300];
        struct stat s;
        snprintf(path, sizeof path, "%s/%s", folder, name[i]);
        size_t len = strlen(path) - (sizeof ASIDE - 1);
        bool old = !strcmp(path + len, ASIDE);
        snprintf(to, sizeof to, "%.*s", (int)len, path);
        if (old && stat(to, &s)) Port_Log("%s was put back: %d", to, __real_rename(path, to));
        else remove(path);
    }
}

int Port_SameFile(const char* path, const void* bytes, unsigned size) {
    unsigned at = 0;
    char b[1024];
    FILE* f = fopen(path, "rb");
    for (size_t n; f && (n = fread(b, 1, sizeof b, f)) > 0; at += n)
        if (at + n > size || memcmp(b, (const char*)bytes + at, n)) { at = ~0u; break; }
    if (f) fclose(f);
    if (at != size) Port_Log("%s reads back wrong", path);
    return at == size;
}

void Port_LogStart(const char* path) {
    LightLock_Init(&log_lock);
    LightEvent_Init(&log_wake, RESET_ONESHOT);
    stack_top = (u32*)__builtin_frame_address(0) + 32;
    threadOnException(OnFault, fault_stack + sizeof fault_stack, &fault_data);
    remove("sdmc:/parasite-eve/log-2.txt"); // keep the last three runs
    rename("sdmc:/parasite-eve/log-1.txt", "sdmc:/parasite-eve/log-2.txt");
    rename(path, "sdmc:/parasite-eve/log-1.txt");
    message_file = freopen("sdmc:/parasite-eve/messages.txt", "w", stderr);
    if (message_file) setvbuf(message_file, messages, _IOFBF, sizeof messages);
    log_file = fopen(path, "w");
    if (log_file) log_thread = threadCreate(LogThread, NULL, 0x4000, 0x3F, 0, false);
    watch_thread = threadCreate(WatchThread, NULL, 0x4000, 0x19, 0, false); // above the game
}
void Port_LogStop(void) {
    watch_stop = true;
    if (watch_thread) threadJoin(watch_thread, 2000000000ULL);
    watch_thread = NULL;
    if (!log_thread) return;
    log_stop = true;
    LightEvent_Signal(&log_wake);
    threadJoin(log_thread, 3000000000ULL);
    log_thread = NULL;
    fclose(log_file);
    log_file = NULL;
}

// Notices when the game's thread has stopped and writes down where, in its own
// file, because the thread that writes the log may not get a turn any more.
static void WatchThread(void* arg) {
    (void)arg;
    u32 steps = 0;
    int still = 0;
    while (!watch_stop) {
        svcSleepThread(500000000LL);
        if (g_port.steps != steps || !steps || !aptIsActive()) { steps = g_port.steps; still = 0; continue; }
        if (++still != 12) continue; // six seconds
        FILE* f = fopen("sdmc:/parasite-eve/stuck.txt", "a");
        if (!f) continue;
        char state[200];
        Port_GameState(state, sizeof state);
        fprintf(f, "[%lu ms] stopped while: %s\n%s\nsharp %d smooth %d halfway pending %d, pictures %lu, lost %lu, list %.0f%%\n",
                (unsigned long)(NowUs() / 1000), g_where, state, Gpu3ds_GetWide(), Gpu3ds_GetSmooth(), Gpu3ds_MidReady(),
                (unsigned long)g_port.shown, (unsigned long)g_port.lost, g_port.list_peak * 100);
        fflush(f);
        WriteCalls(f);
        LightLock_Lock(&log_lock); // and the log lines that were still waiting
        for (int k = 0; k < 2; k++) fwrite(log_ring[k], 1, log_len[k], f);
        LightLock_Unlock(&log_lock);
        fclose(f);
    }
}

void psyz_log(unsigned level, const char* file, unsigned line, const char* func, const char* fmt, ...) {
    (void)file;
    static int count;
    if (level < 1 || count > 400) return; // a repeated warning must not flood the card
    if (level >= 2) count++;
    char text[300];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    Port_Log("%s %s:%u %s", level >= 3 ? "ERROR" : level == 2 ? "warn" : "info", func, line, text);
}

// ---------------------------------------------------------------- kernel services
uint64_t Psyz_OsNowUs(void) { return NowUs(); }
uintptr_t Psyz_OsThreadSelf(void) { return (uintptr_t)getThreadLocalStorage(); }
void* Psyz_OsLockCreate(void) { LightLock* l = malloc(sizeof *l); if (l) LightLock_Init(l); return l; }
// PsyZ's own thread has no end. It must be gone before the program closes, because
// the system then takes back the memory its stack is in: it leaves at its next wait.
static Thread os_thread;
static void* volatile os_bell;
static volatile bool os_stop;
static bool OnOsThread(void) { return os_thread && threadGetCurrent() == os_thread; }
void Psyz_OsLock(void* l) {
    if (!OnOsThread()) { LightLock_Lock(l); return; }
    while (LightLock_TryLock(l)) {
        if (os_stop) threadExit(0);
        svcSleepThread(200000);
    }
}
void Psyz_OsUnlock(void* l) { LightLock_Unlock(l); }
void* Psyz_OsBellCreate(void) { LightEvent* e = malloc(sizeof *e); if (e) LightEvent_Init(e, RESET_ONESHOT); return e; }
void Psyz_OsBellRing(void* b) { LightEvent_Signal(b); }
void Psyz_OsBellWait(void* b, uint32_t us) {
    bool os = OnOsThread();
    if (os) os_bell = b;
    if (os && os_stop) threadExit(0);
    if (us == PSYZ_OS_FOREVER) LightEvent_Wait(b);
    else LightEvent_WaitTimeout(b, (s64)us * 1000);
    if (os && os_stop) threadExit(0);
}
static void OsEntry(void* fn) { ((void (*)(void))fn)(); }
int Psyz_OsThreadStart(void (*fn)(void), const char* name) {
    s32 prio = 0x30;
    svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
    Thread t = threadCreate(OsEntry, (void*)fn, 0x10000, prio - 1, 0, false); // above the game
    if (t) os_thread = t;
    Port_Log("thread %s: %s", name, t ? "started" : "FAILED");
    return t ? 0 : -1;
}

static bool StopOsThread(void) {
    if (!os_thread) return true;
    os_stop = true;
    for (int i = 0; i < 100; i++) {
        if (os_bell) LightEvent_Signal(os_bell);
        if (R_SUCCEEDED(threadJoin(os_thread, 20000000LL)) && threadGetExitCode(os_thread) == 0) { os_thread = NULL; return true; }
    }
    return false;
}

// ---------------------------------------------------------------- sound
#define BLOCK 512
#define BLOCKS 4
static RecursiveLock audio_lock;
static Thread audio_thread;
static volatile bool audio_stop, audio_paused;
static bool audio_ready, dsp_ready;
static s16* audio_mem;
static ndspWaveBuf waves[BLOCKS];
static LightEvent audio_wake;
static PsyzAudioCaptureCallback capture;
static void* capture_data;
static int audio_core = -1;

static void DspFrame(void* a) { (void)a; LightEvent_Signal(&audio_wake); }

static void AudioThread(void* arg) {
    (void)arg;
    u64 next = NowUs();
    int cur = 0;
    while (!audio_stop) {
        s16* out = audio_mem + cur * BLOCK * 2;
        if (dsp_ready) {
            while (!audio_stop && (waves[cur].status == NDSP_WBUF_QUEUED || waves[cur].status == NDSP_WBUF_PLAYING))
                LightEvent_WaitTimeout(&audio_wake, 20000000LL);
        } else { // no sound firmware: keep the game's music clock running, silently
            next += BLOCK * 1000000ULL / PSYZ_SPU_SAMPLE_RATE;
            s64 wait = (s64)(next - NowUs());
            if (wait > 0) svcSleepThread(wait * 1000);
            else if (wait < -200000) next = NowUs();
        }
        if (audio_stop) break;
        u64 t0 = svcGetSystemTick();
        RecursiveLock_Lock(&audio_lock);
        if (audio_paused) memset(out, 0, BLOCK * 4);
        else {
            Psyz_SpuPullSamples(out, BLOCK);
            if (capture) capture(out, BLOCK, capture_data);
        }
        RecursiveLock_Unlock(&audio_lock);
        u64 us = (svcGetSystemTick() - t0) * 1000 / CPU_TICKS_PER_MSEC;
        g_port.audio_us += us;
        g_port.audio_blocks++;
        if (us > BLOCK * 1000000ULL / PSYZ_SPU_SAMPLE_RATE) g_port.audio_late++;
        if (dsp_ready) {
            DSP_FlushDataCache(out, BLOCK * 4);
            waves[cur].data_pcm16 = out;
            waves[cur].nsamples = BLOCK;
            ndspChnWaveBufAdd(0, &waves[cur]);
        }
        cur = (cur + 1) % BLOCKS;
    }
}

int Psyz_AudioInit(void) {
    if (audio_ready) return 0;
    RecursiveLock_Init(&audio_lock);
    LightEvent_Init(&audio_wake, RESET_ONESHOT);
    audio_ready = true;
    Psyz_SpuInit();
    audio_mem = linearAlloc(BLOCK * BLOCKS * 4);
    if (!audio_mem) return -1;
    memset(audio_mem, 0, BLOCK * BLOCKS * 4);
    Result rc = ndspInit();
    dsp_ready = R_SUCCEEDED(rc);
    if (dsp_ready) {
        ndspSetOutputMode(NDSP_OUTPUT_STEREO);
        ndspChnReset(0);
        ndspChnSetInterp(0, NDSP_INTERP_LINEAR);
        ndspChnSetRate(0, PSYZ_SPU_SAMPLE_RATE);
        ndspChnSetFormat(0, NDSP_FORMAT_STEREO_PCM16);
        float mix[12] = {1, 1};
        ndspChnSetMix(0, mix);
        ndspSetCallback(DspFrame, NULL);
    } else {
        Port_Log("no sound: ndspInit %08lx. Needs sdmc:/3ds/dspfirm.cdc (made by the DSP1 app)", rc);
    }
    // Sound chip emulation is heavy: use the New 3DS's extra core when it is allowed.
    static const int cores[3] = {2, 1, 0};
    for (int i = 0; i < 3 && !audio_thread; i++) {
        if (cores[i] == 1) APT_SetAppCpuTimeLimit(60);
        audio_thread = threadCreate(AudioThread, NULL, 0x8000, cores[i] ? 0x18 : 0x2F, cores[i], false);
        audio_core = cores[i];
    }
    Port_Log("sound: %s, on core %d", dsp_ready ? "on" : "silent", audio_thread ? audio_core : -1);
    return audio_thread ? 0 : -1;
}
void Psyz_AudioDestroy(void) {
    if (!audio_ready) return;
    audio_stop = true;
    LightEvent_Signal(&audio_wake);
    if (audio_thread) { threadJoin(audio_thread, 2000000000ULL); threadFree(audio_thread); }
    audio_thread = NULL;
    if (dsp_ready) ndspExit();
    dsp_ready = audio_ready = false;
}
void Psyz_AudioLock(void) { if (audio_ready) RecursiveLock_Lock(&audio_lock); }
void Psyz_AudioUnlock(void) { if (audio_ready) RecursiveLock_Unlock(&audio_lock); }
void Psyz_AudioPause(void) { audio_paused = true; }
void Psyz_AudioUnpause(void) { audio_paused = false; }
int Psyz_AudioIsPaused(void) { return audio_paused || !audio_ready; }
int Psyz_AudioWaitForTimer(void) { return 0; }
int Psyz_AudioSetOutputVolume(unsigned p) { (void)p; return 0; }
unsigned Psyz_AudioGetOutputVolume(void) { return 100; }
void Psyz_AudioSetCaptureCallback(PsyzAudioCaptureCallback cb, void* d) {
    Psyz_AudioLock(); capture = cb; capture_data = d; Psyz_AudioUnlock();
}

// ---------------------------------------------------------------- buttons
// PlayStation positions: B is Cross, A is Circle, Y is Square, X is Triangle.
static volatile bool quit; // acted on by the game's own thread, in VSync
static bool touch_on;
__attribute__((weak)) void Port_TouchFrame(bool down, int x, int y) { (void)down; (void)x; (void)y; }
__attribute__((weak)) uint32_t Port_TouchPad(void) { return 0; }
__attribute__((weak)) bool Port_TouchPanel(void) { return false; }
__attribute__((weak)) void Port_TouchClose(void) {}
bool Port_WantsQuit(void) { return quit; }
void Port_Quit(void) { Port_Log("Quit button"); quit = true; }
int Psyz_QuitRequested(void) { return 0; } // the game asks on its interrupt thread, too early to stop there
void MyPadInit(int mode) { (void)mode; }

__attribute__((weak)) bool Port_CameraOn(void) { return false; }
__attribute__((weak)) bool Port_CameraBusy(void) { return false; }
__attribute__((weak)) bool Port_CameraHold(void) { return false; }
__attribute__((weak)) void Port_CameraTick(void) {}
__attribute__((weak)) void Port_CameraOpen(void) {}
__attribute__((weak)) void Port_CameraClose(void) {}
__attribute__((weak)) void Port_CameraTurn(float a, float b) { (void)a; (void)b; }
__attribute__((weak)) void Port_CameraMove(float a, float b) { (void)a; (void)b; }
__attribute__((weak)) void Port_CameraZoomBy(float a) { (void)a; }
__attribute__((weak)) void Port_CameraReset(void) {}
__attribute__((weak)) void Port_CameraNext(void) {}
__attribute__((weak)) void Port_CameraText(void) {}
__attribute__((weak)) void Port_CameraStep(void) {}
__attribute__((weak)) void Port_CameraPicture(void) {}
static volatile bool pads_wait;
void Port_ReleasePads(void) { pads_wait = true; }
uint32_t port_test_keys; // tests: these buttons count as held
static float Tilt(int v, int most) { // -1 to 1, with a dead middle, finer near it
    float t = (abs(v) - 20) / (float)(most - 20);
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    return v < 0 ? -t * t : t * t;
}
// Once a refresh: the camera's own buttons, or the C-Stick that opens it.
static void CameraKeys(void) {
    static u32 was;
    static int pushed, again;
    static u64 last;
    u32 keys = hidKeysHeld() | port_test_keys, down = keys & ~was;
    u64 now = NowUs();
    float t = (now - last) / 1e6f;
    last = now;
    was = keys;
    if (t > 0.05f) t = 0.05f;
    circlePosition c = {0, 0}, s = {0, 0};
    hidCircleRead(&c);
    irrstCstickRead(&s);
    if (!Port_CameraOn()) {
        if (touch_on && down & KEY_B && Port_TouchPanel()) { Port_TouchClose(); Port_ReleasePads(); }
        pushed = touch_on && !Port_CameraBusy() && abs(s.dx) + abs(s.dy) > 60 ? pushed + 1 : 0;
        if (pushed == 20) Port_CameraOpen(); // a third of a second, so that a touch does not do it
        return;
    }
    int right = !!(keys & KEY_DRIGHT) - !!(keys & KEY_DLEFT), below = !!(keys & KEY_DDOWN) - !!(keys & KEY_DUP);
    Port_CameraTurn(Tilt(c.dx, 150) * 130 * t, Tilt(c.dy, 150) * 90 * t);
    Port_CameraMove((Tilt(s.dx, 140) + right) * 170 * t, (below - Tilt(s.dy, 140)) * 170 * t);
    int in = !!(keys & (KEY_R | KEY_ZR)) - !!(keys & (KEY_L | KEY_ZL));
    if (in) Port_CameraZoomBy(1 + in * 1.3f * t);
    again = keys & KEY_A ? again + 1 : 0;
    if (down & KEY_A || (again > 30 && again % 6 == 0)) Port_CameraStep();
    if (down & KEY_X) Port_CameraText();
    if (down & KEY_Y) Port_CameraPicture();
    if (down & KEY_SELECT) Port_CameraNext();
    if (down & KEY_START) Port_CameraReset();
    if (down & KEY_B) Port_CameraClose();
}

void Psyz_PadsPoll(void) {
    static const struct { u32 key; u32 pad; } map[] = {
        {KEY_X, PADRup}, {KEY_B, PADRdown}, {KEY_Y, PADRleft}, {KEY_A, PADRright},
        {KEY_DUP, PADLup}, {KEY_DDOWN, PADLdown}, {KEY_DLEFT, PADLleft}, {KEY_DRIGHT, PADLright},
        {KEY_L, PADL1}, {KEY_R, PADR1}, {KEY_ZL, PADL2}, {KEY_ZR, PADR2},
        {KEY_START, PADstart}, {KEY_SELECT, PADselect}};
    hidScanInput();
    u32 keys = hidKeysHeld(), pressed = 0;
    if (touch_on && Port_TouchPanel()) keys &= ~KEY_B; // closes the panel: not for the game
    pressed |= touch_on ? Port_TouchPad() : 0;
    for (unsigned i = 0; i < sizeof map / sizeof *map; i++)
        if (keys & map[i].key) pressed |= map[i].pad;
    circlePosition c = {0, 0};
    hidCircleRead(&c);
    if (pads_wait && !Port_CameraOn() && !pressed && abs(c.dx) < 40 && abs(c.dy) < 40) pads_wait = false;
    if (Port_CameraOn() || pads_wait) pressed = 0, c.dx = c.dy = 0;
    int lx = 128 + c.dx * 127 / 150, ly = 128 - c.dy * 127 / 150;
    lx = CLAMP(lx, 0, 255);
    ly = CLAMP(ly, 0, 255);
    char f[PSYZ_PAD_BUF_LEN];
    memset(f, 0, sizeof f);
    PsyzControllerKind kind = Psyz_PadsSetKind(0, 0, PSYZ_CTRL_QUERY_KIND);
    f[1] = (char)kind;
    f[2] = (char)~(pressed >> 8);
    f[3] = (char)~pressed;
    if (kind == PSYZ_CTRL_ANALOG_PAD || kind == PSYZ_CTRL_ANALOG_STICK) {
        f[4] = f[5] = (char)0x80;
        f[6] = (char)lx;
        f[7] = (char)ly;
    }
    Psyz_PadsSet(0, f, sizeof f);
    memset(f, 0xFF, sizeof f);
    Psyz_PadsSet(1, f, sizeof f);
}

// ---------------------------------------------------------------- time and picture
static volatile u32 vblanks;
static volatile u64 blank_time;
static void OnVBlank(void* a) { (void)a; vblanks++; blank_time = NowUs(); }
static bool video_up;
static const char* video_error = "";
static u64 last_vsync;
static PrintConsole console;

static bool VideoUp(void) {
    if (video_up) return true;
    if (!Gpu3ds_Init()) { video_error = "graphics memory ran out"; Port_Log("graphics start failed"); return false; }
    gspSetEventCallback(GSPGPU_EVENT_VBlank0, OnVBlank, NULL, false);
    video_up = true;
    last_vsync = NowUs();
    return true;
}
const char* Psyz_VideoInitError(void) { return video_error; }

static char info_text[9][44];
void Port_InfoLines(char lines[][44], int n) { memcpy(lines, info_text, 44 * (n < 9 ? n : 9)); }
const unsigned char* Port_Font(void) { return consoleGetDefault()->font.gfx; }

// The bottom screen belongs to the graphics chip while the game runs, so text
// printed by the game must not be drawn over it.
static ssize_t Swallow(struct _reent* r, void* fd, const char* p, size_t n) { (void)r; (void)fd; (void)p; return n; }
static const devoptab_t quiet = {.name = "quiet", .write_r = Swallow};
static const devoptab_t* shown_out;
void Port_TouchStart(void) {
    fflush(stdout);
    shown_out = devoptab_list[STD_OUT];
    devoptab_list[STD_OUT] = &quiet;
    Gpu3ds_BottomStart();
    touch_on = true;
}
void Port_TouchStop(void) {
    if (!touch_on) return;
    touch_on = false;
    Gpu3ds_BottomStop();
    fflush(stdout);
    devoptab_list[STD_OUT] = shown_out;
    consoleInit(GFX_BOTTOM, &console);
}

void Port_Hud(void) {
    static PortStats old;
    static u64 last;
    static int lines;
    u64 now = NowUs();
    if (now - last < 1000000) return;
    PortStats s = *(PortStats*)&g_port;
    float sec = (now - last) / 1e6f;
    last = now;
#define D(f) ((double)(s.f - old.f))
    double shown = D(shown) > 0 ? D(shown) : 1, blocks = D(audio_blocks) > 0 ? D(audio_blocks) : 1;
#define LINE(n, ...) snprintf(info_text[n], sizeof info_text[n], __VA_ARGS__)
    LINE(0, "%5.1f pictures a second", D(shown) / sec);
    LINE(1, "%5.1f ms game, per picture", D(busy_us) / 1000 / shown);
    LINE(2, "%5.1f ms graphics chip", D(gpu_us) / 1000 / shown);
    LINE(3, "%5.1f ms sound, of 11.6", D(audio_us) / 1000 / blocks);
    LINE(4, "%5.0f shapes, %.0f groups", D(prims) / shown, D(batches) / shown);
    LINE(5, "%5.1f ms textures, %.0f waits", D(decode_us) / 1000 / shown, D(readbacks));
    LINE(6, "%5lu KB graphics memory free", (unsigned long)linearSpaceFree() / 1024);
    LINE(8, "%5.1f ms movie, %.1f ms SD card", D(mdec_us) / 1000 / shown, D(disc_us) / 1000 / shown);
    LINE(7, "%5.1f of them halfway pictures", D(mids) / sec);
#undef LINE
    if (++lines % 5 == 0) {
        char state[200];
        Port_GameState(state, sizeof state);
        if (*state) Port_Log("%s", state);
        Gpu3ds_HdLog();
    }
    if (lines % 5 == 0)
        Port_Log("pics %.1f waits %.1f | ms/pic: game %.1f chip %.1f submit %.1f textures %.1f | "
                 "sound %.2f ms/block late %.0f | prims %.0f groups %.0f verts %.0f cells %.0f readbacks %.0f | "
                 "tex %d linear %lu KB heap %d KB | movie %.1f disc %.1f ms/pic | halfway %.1f sharp %d 3D %d | uploads %.1f same %.1f lost %.0f list %.0f%% | video memory %.0f%% of dots, %.1f copies/s",
                 D(shown) / sec, D(steps) / sec, D(busy_us) / 1000 / shown, D(gpu_us) / 1000 / shown,
                 D(submit_us) / 1000 / shown, D(decode_us) / 1000 / shown, D(audio_us) / 1000 / blocks,
                 D(audio_late), D(prims) / shown, D(batches) / shown, D(verts) / shown, D(cells) / shown,
                 D(readbacks), Gpu3ds_TexturesInUse(), (unsigned long)linearSpaceFree() / 1024, mallinfo().arena / 1024,
                 D(mdec_us) / 1000 / shown, D(disc_us) / 1000 / shown, D(mids) / sec, Gpu3ds_GetWide(), Gpu3ds_GetEyes(),
                 D(uploads) / shown, D(same_uploads) / shown, D(lost), s.list_peak * 100,
                 D(drawn_dots) > 0 ? 100 * D(fast_dots) / D(drawn_dots) : 0, D(fast_copies) / sec);
#undef D
    old = s;
}

// 60 pictures a second: the finished picture goes out as soon as the game has
// drawn it, the halfway one in the refresh after that.
static int mid_top = -1;
static u32 shown_at;
void Psyz_GpuPrepareInterpolatedPresent(int y) { mid_top = y; }
static void Show(void) {
    Gpu3ds_Submit(true);
    g_port.shown++;
    shown_at = vblanks;
}
void Port_FrameStart(void) { // called by the game's loop, after it has drawn a picture
    if (video_up && Gpu3ds_GetSmooth() && Gpu3ds_Dirty() && !Port_CameraHold()) Show();
}
static bool use_slider = true, eyes_failed;
void Port_TestSlider(bool on) { use_slider = on; }
static int want_sharp = 1, want_smooth = 1; // the player's options
// After the chip has stopped answering, go on without the extras, in steps.
static void AfterStall(void) {
    static u32 seen;
    if (g_port.stalls == seen) return;
    seen = g_port.stalls;
    if (Gpu3ds_GetEyes()) { eyes_failed = true; Gpu3ds_SetEyes(0); Port_Log("3D switched off"); }
    else if (Gpu3ds_GetSmooth()) { Gpu3ds_SetSmooth(false); want_smooth = 0; Port_Log("60 pictures switched off"); }
    else if (Gpu3ds_GetWide()) { Gpu3ds_SetWide(false); want_sharp = 0; Port_Log("sharp picture switched off"); }
}
// The 3D slider: up shows depth, down the sharp picture (if it is switched on).
static void Slider(void) {
    static int steady;
    float at = osGet3DSliderState();
    bool want = at > (Gpu3ds_GetEyes() ? 0.03f : 0.08f) && !eyes_failed;
    if (want == Gpu3ds_GetEyes()) {
        steady = 0;
        if (want) Gpu3ds_SetEyes(at);
        return;
    }
    if (++steady < 12) return; // wait for the finger to stop
    steady = 0;
    bool on = Gpu3ds_SetEyes(want ? at : 0);
    if (want && !on) eyes_failed = true;
    if (!on) Gpu3ds_SetWide(want_sharp);
    Port_Log("3D %s", on ? "on" : want ? "is not possible: graphics memory" : "off");
}
static void ShowHalfway(void) {
    if (mid_top < 0 || !Gpu3ds_MidReady() || vblanks == shown_at) return;
    float used = (NowUs() - blank_time) / 1000.0f;
    if (used + Gpu3ds_DrawMs() > 15.5f) return; // it would come too late and delay the next one
    Gpu3ds_SubmitMid(mid_top);
    g_port.shown++;
}

// Options, kept in a small file; both start switched on.
#define OPTIONS "sdmc:/parasite-eve/options.txt"
void Port_SetOptions(bool sharp, bool smooth) {
    if (!Gpu3ds_GetEyes()) Gpu3ds_SetWide(want_sharp = sharp); // 3D leaves it as the player had it
    want_smooth = Gpu3ds_SetSmooth(smooth);
    FILE* f = fopen(OPTIONS, "w");
    if (!f) return;
    fprintf(f, "sharp %d\nsmooth %d\n", want_sharp, want_smooth);
    fclose(f);
}
void Port_LoadOptions(void) {
    FILE* f = fopen(OPTIONS, "r");
    if (f) {
        if (fscanf(f, "sharp %d smooth %d", &want_sharp, &want_smooth) != 2) want_sharp = want_smooth = 1;
        fclose(f);
    }
    if (!VideoUp()) return;
    Gpu3ds_SetWide(want_sharp);
    bool on = Gpu3ds_SetSmooth(want_smooth);
    Port_Log("sharp picture %s, 60 pictures %s", want_sharp ? "on" : "off", on ? "on" : "off");
}

// Called around the loading of a room.
void Port_SceneLoad(int start) {
    static u64 t0, disc0;
    if (start) { t0 = NowUs(); disc0 = g_port.disc_us; return; }
    Port_Log("room loaded in %lu ms, %lu of them on the SD card", (unsigned long)((NowUs() - t0) / 1000),
             (unsigned long)((g_port.disc_us - disc0) / 1000));
    if (want_sharp && !Gpu3ds_GetWide()) Gpu3ds_SetWide(true); // a wider picture may have switched it off
}
// The black fades around doors, at twice the speed. Long ones belong to the story.
int Port_FadeFrames(int n) { return n > 2 && n <= 30 ? (n + 1) / 2 : n; }

// Faster scenes: most refreshes are counted without being waited for. Sound keeps its own time.
static int speed = 1, speed_phase;
static u32 skipped;
void Port_SetSpeed(int factor) { speed = CLAMP(factor, 1, 3); speed_phase = 0; }

int Psyz_VideoVSync(int mode) {
    if (!VideoUp()) return 0;
    if (mode < 0) return (int)(vblanks + skipped);
    u64 now = NowUs();
    int lines = (int)(((now - last_vsync) >> 6) & 0xFFFF);
    if (mode) return lines;
    g_where = "showing a picture";
    g_port.busy_us += now - last_vsync;
    g_port.steps++;
    if (touch_on) {
        touchPosition t;
        hidScanInput();
        bool down = hidKeysHeld() & KEY_TOUCH;
        hidTouchRead(&t);
        Port_TouchFrame(down, t.px, t.py);
        CameraKeys();
        Port_CameraTick();
    }
    AfterStall();
    if (use_slider) Slider();
    if (Port_CameraHold()) Gpu3ds_Submit(false); // drawn, but the screen keeps the last view
    else if (Gpu3ds_Dirty()) Show();
    else if (speed == 1 && Gpu3ds_MidReady()) ShowHalfway();
    else if (Gpu3ds_BottomDirty()) Gpu3ds_Submit(true);
    if (!quit && !aptMainLoop()) { quit = true; Port_Log("closed from the HOME menu"); }
    if (quit) exit(0);
    if (!Port_CameraOn() && ++speed_phase % speed) skipped++;
    else gspWaitForVBlank0();
    last_vsync = NowUs();
    Port_Hud();
    g_where = "the game";
    return lines;
}

void Port_ScreenStart(void) {
    osSetSpeedupEnable(true);
    gfxInit(GSP_RGB565_OES, GSP_RGB565_OES, false);
    consoleInit(GFX_BOTTOM, &console);
}

// ---------------------------------------------------------------- options the 3DS does not have
#define OPTION(name) \
    int Psyz_VideoSet##name(int on) { (void)on; return -1; } \
    int Psyz_VideoGet##name(void) { return 0; }
OPTION(GeometryCorrection) OPTION(Antialiasing) OPTION(ModelFiltering)
OPTION(DynamicLighting) OPTION(EffectGeometryCorrection) OPTION(Widescreen)
void Psyz_SetTitle(const char* s) { (void)s; }
int Psyz_VideoSetInternalResolution(unsigned m) { return m == 1 ? 0 : -1; }
unsigned Psyz_VideoGetInternalResolution(void) { return 1; }
PsyzAspectMode Psyz_VideoGetAspectMode(void) { return PSYZ_ASPECT_DISPLAY; }
int Psyz_VideoSetAspectMode(PsyzAspectMode m) { (void)m; return 0; }
void Psyz_VideoSetWidescreenPicture(int y, int l, int r) { (void)y; (void)l; (void)r; }
void Psyz_VideoSetWidescreenPictureShifted(int y, int l, int r, float dx, float dy, int c) { (void)y; (void)l; (void)r; (void)dx; (void)dy; (void)c; }
void Psyz_VideoSetWidescreenCentred(int e) { (void)e; }
void Psyz_VideoSetWidescreenField(int e) { (void)e; }
int Psyz_VideoSetRgb24Backdrop(const char* f, const unsigned char* r, int w, int h, int t, int b) { (void)f; (void)r; (void)w; (void)h; (void)t; (void)b; return -1; }
int Psyz_VideoSetMovieFrame(int y, const char* f) { (void)y; (void)f; return -1; }
int Psyz_VideoPrefetchMovieFrame(const char* f) { (void)f; return -1; }
unsigned char* Psyz_VideoAllocRenderedFrame(int* w, int* h) { if (w) *w = 0; if (h) *h = 0; return NULL; }
int Psyz_GpuGetSpriteAtlasesEnabled(void) { return 0; }
int Psyz_GpuLoadSpriteAtlas(uint64_t k, const char* f) { (void)k; (void)f; return -1; }
void Psyz_GpuResetSpriteAtlases(void) {}
void Psyz_GpuSelectSpriteAtlas(uint64_t k, unsigned c) { (void)k; (void)c; }

void Port_WaitStart(void) {
    while (aptMainLoop()) {
        hidScanInput();
        if (hidKeysDown() & KEY_START) break;
        gfxFlushBuffers();
        gfxSwapBuffersGpu(); // the same picture again: emulators skip one that was not handed over
        gspWaitForVBlank();
    }
}
static bool finish_ok;
void Port_FinishOk(void) { finish_ok = true; }
void Port_Finish(void) {
    if (!quit && !finish_ok) Port_CrashReport("the game ended itself (exit)", NULL);
    Port_Log("leaving");
    bool clean = StopOsThread();
    Port_Log("threads %s", clean ? "stopped" : "NOT stopped");
    Psyz_AudioDestroy();
    Port_DiscStop();
    Port_MovieStop();
    gspSetEventCallback(GSPGPU_EVENT_VBlank0, NULL, NULL, false);
    Gpu3ds_Exit();
    if (message_file) fflush(message_file);
    Port_LogStop();
    if (!clean) svcExitProcess(); // rather than pull the memory from under a thread
    gfxExit();
}
