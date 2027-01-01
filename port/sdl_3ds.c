// The few functions of SDL 3 that the game calls on a 3DS: files, clock, memory, and a handful that have nothing to
// do here (windows, mouse pointer, keyboard). With them, the SDL library need not be built: only its headers are used.
// They behave as SDL's own do on this console, because the game's saves go through them.
#include <3ds.h>
#include <SDL3/SDL.h>
#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

// ---------------------------------------------------------------- errors and messages
static char error_text[256];
static bool Fail(const char* what, const char* why) {
    snprintf(error_text, sizeof error_text, why ? "%s: %s" : "%s", what, why);
    return false;
}
const char* SDL_GetError(void) { return error_text; }
void SDL_Log(const char* format, ...) {
    va_list a;
    va_start(a, format);
    vfprintf(stderr, format, a);
    va_end(a);
    fputc('\n', stderr);
}

// ---------------------------------------------------------------- memory and text
void* SDL_malloc(size_t size) { return malloc(size ? size : 1); }
void* SDL_calloc(size_t n, size_t size) { return n && size ? calloc(n, size) : calloc(1, 1); }
void SDL_free(void* p) { free(p); }
void SDL_qsort(void* base, size_t n, size_t size, SDL_CompareCallback compare) { qsort(base, n, size, compare); }
size_t SDL_strlcpy(char* to, const char* from, size_t size) {
    size_t n = strlen(from);
    if (size) {
        size_t part = n < size - 1 ? n : size - 1;
        memcpy(to, from, part);
        to[part] = 0;
    }
    return n;
}
const char* SDL_getenv(const char* name) { return name && *name ? getenv(name) : NULL; }
SDL_Environment* SDL_GetEnvironment(void) {
    static int one; // only ever passed on
    return (SDL_Environment*)&one;
}
const char* SDL_GetEnvironmentVariable(SDL_Environment* env, const char* name) { (void)env; return SDL_getenv(name); }

// ---------------------------------------------------------------- files
struct SDL_IOStream { FILE* f; };

SDL_IOStream* SDL_IOFromFile(const char* path, const char* mode) {
    if (!path || !*path || !mode || !*mode) { Fail("No file name or mode", NULL); return NULL; }
    SDL_IOStream* s = malloc(sizeof *s);
    if (!s) { Fail("Out of memory", NULL); return NULL; }
    s->f = fopen(path, mode);
    if (!s->f) {
        Fail("Couldn't open file", strerror(errno));
        free(s);
        return NULL;
    }
    return s;
}
bool SDL_CloseIO(SDL_IOStream* s) {
    if (!s) return true;
    bool ok = !fclose(s->f);
    if (!ok) Fail("Error closing datastream", strerror(errno));
    free(s);
    return ok;
}
size_t SDL_ReadIO(SDL_IOStream* s, void* to, size_t size) {
    if (!s || !size) return 0;
    size_t n = fread(to, 1, size, s->f);
    if (n < size && ferror(s->f)) Fail("Error reading from datastream", strerror(errno));
    return n;
}
size_t SDL_WriteIO(SDL_IOStream* s, const void* from, size_t size) {
    if (!s || !size) return 0;
    size_t n = fwrite(from, 1, size, s->f);
    if (n < size) Fail("Error writing to datastream", strerror(errno));
    return n;
}
bool SDL_FlushIO(SDL_IOStream* s) { // all the way to the card
    int fdatasync(int);
    if (!s) return Fail("No stream", NULL);
    if (fflush(s->f)) return Fail("Error flushing datastream", strerror(errno));
    int r;
    do r = fdatasync(fileno(s->f)); while (r < 0 && errno == EINTR);
    return r < 0 ? Fail("Error flushing datastream", strerror(errno)) : true;
}
Sint64 SDL_GetIOSize(SDL_IOStream* s) {
    if (!s) return -1;
    off_t at = ftello(s->f);
    if (at < 0 || fseeko(s->f, 0, SEEK_END)) { Fail("Error seeking in datastream", strerror(errno)); return -1; }
    off_t size = ftello(s->f);
    fseeko(s->f, at, SEEK_SET);
    return size;
}
void* SDL_LoadFile(const char* path, size_t* size) { // with a zero after it
    if (size) *size = 0;
    SDL_IOStream* s = SDL_IOFromFile(path, "rb");
    if (!s) return NULL;
    Sint64 all = SDL_GetIOSize(s);
    char* data = all < 0 ? NULL : malloc((size_t)all + 1);
    if (data) {
        size_t n = 0, got;
        while (n < (size_t)all && (got = SDL_ReadIO(s, data + n, (size_t)all - n))) n += got;
        data[n] = 0;
        if (size) *size = n;
    }
    SDL_CloseIO(s);
    return data;
}
bool SDL_SaveFile(const char* path, const void* data, size_t size) {
    SDL_IOStream* s = SDL_IOFromFile(path, "wb");
    if (!s) return false;
    bool ok = SDL_WriteIO(s, data, size) == size;
    return SDL_CloseIO(s) && ok;
}
bool SDL_RemovePath(const char* path) { // already gone is fine
    if (!path) return Fail("No path", NULL);
    return !remove(path) || errno == ENOENT || Fail("Can't remove path", strerror(errno));
}
bool SDL_RenamePath(const char* from, const char* to) {
    if (!from || !to) return Fail("No path", NULL);
    return !rename(from, to) || Fail("Can't rename path", strerror(errno));
}
static bool MakeFolder(const char* path) { // already there is fine
    struct stat s;
    if (!mkdir(path, 0770)) return true;
    int why = errno;
    return (why == EEXIST && !stat(path, &s) && S_ISDIR(s.st_mode)) || Fail("Can't create directory", strerror(why));
}
bool SDL_CreateDirectory(const char* path) { // and the folders that it is in
    if (!path) return Fail("No path", NULL);
    if (MakeFolder(path)) return true;
    size_t n = strlen(path);
    if (!n) return false;
    char* part = strdup(path);
    if (!part) return Fail("Out of memory", NULL);
    if (part[n - 1] == '/') part[n - 1] = 0;
    for (char* p = part; *p; p++) {
        if (*p != '/' || p == part || p[-1] == ':') continue; // not "/" or "sdmc:" itself
        *p = 0;
        bool ok = MakeFolder(part);
        *p = '/';
        if (!ok) break;
    }
    bool ok = MakeFolder(part);
    free(part);
    return ok;
}
bool SDL_GetPathInfo(const char* path, SDL_PathInfo* info) {
    SDL_PathInfo none;
    struct stat s;
    if (!info) info = &none;
    memset(info, 0, sizeof *info);
    if (!path) return Fail("No path", NULL);
    if (stat(path, &s) < 0) return Fail("Can't stat", strerror(errno));
    info->type = S_ISREG(s.st_mode) ? SDL_PATHTYPE_FILE : S_ISDIR(s.st_mode) ? SDL_PATHTYPE_DIRECTORY : SDL_PATHTYPE_OTHER;
    info->size = S_ISDIR(s.st_mode) ? 0 : (Uint64)s.st_size;
    info->create_time = SDL_SECONDS_TO_NS((SDL_Time)s.st_ctime);
    info->modify_time = SDL_SECONDS_TO_NS((SDL_Time)s.st_mtime);
    info->access_time = SDL_SECONDS_TO_NS((SDL_Time)s.st_atime);
    return true;
}
bool SDL_EnumerateDirectory(const char* path, SDL_EnumerateDirectoryCallback each, void* data) {
    if (!path || !each) return Fail("No path", NULL);
    size_t n = strlen(path);
    char* folder = malloc(n + 2); // the callback gets it with one "/" at the end
    if (!folder) return Fail("Out of memory", NULL);
    memcpy(folder, path, n + 1);
    while (n > 1 && folder[n - 1] == '/') n--;
    if (n && folder[n - 1] != '/') folder[n++] = '/';
    folder[n] = 0;
    DIR* d = opendir(folder);
    if (!d) {
        Fail("Can't open directory", strerror(errno));
        free(folder);
        return false;
    }
    SDL_EnumerationResult r = SDL_ENUM_CONTINUE;
    for (struct dirent* e; r == SDL_ENUM_CONTINUE && (e = readdir(d));)
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) r = each(data, folder, e->d_name);
    closedir(d);
    free(folder);
    return r != SDL_ENUM_FAILURE;
}

// ---------------------------------------------------------------- clock
Uint64 SDL_GetPerformanceCounter(void) { return svcGetSystemTick(); }
Uint64 SDL_GetPerformanceFrequency(void) { return SYSCLOCK_ARM11; }
Uint64 SDL_GetTicksNS(void) {
    static u64 start;
    u64 now = svcGetSystemTick();
    if (!start) start = now;
    now -= start;
    return now / SYSCLOCK_ARM11 * 1000000000ull + now % SYSCLOCK_ARM11 * 1000000000ull / SYSCLOCK_ARM11;
}
bool SDL_GetCurrentTime(SDL_Time* t) { // the 3DS counts from 1900, and knows no time zone
    if (!t) return Fail("No time", NULL);
    *t = SDL_MS_TO_NS((Sint64)osGetTime() - 2208988800000ll);
    return true;
}
// Days since 1 January 1970, after Howard Hinnant's date algorithms.
static Sint64 DaysOf(int y, int m, int d) {
    y -= m <= 2;
    Sint64 era = (y >= 0 ? y : y - 399) / 400;
    int of_era = (int)(y - era * 400), day = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    return era * 146097 + of_era * 365 + of_era / 4 - of_era / 100 + day - 719468;
}
bool SDL_TimeToDateTime(SDL_Time t, SDL_DateTime* to, bool local) {
    (void)local;
    if (!to) return Fail("No date", NULL);
    Sint64 second = t / SDL_NS_PER_SECOND, rest = t % SDL_NS_PER_SECOND;
    if (rest < 0) { rest += SDL_NS_PER_SECOND; second--; }
    Sint64 day = second / 86400;
    int in_day = (int)(second % 86400);
    if (in_day < 0) { in_day += 86400; day--; }
    Sint64 z = day + 719468, era = (z >= 0 ? z : z - 146096) / 146097;
    int of_era = (int)(z - era * 146097), year = (of_era - of_era / 1460 + of_era / 36524 - of_era / 146096) / 365;
    int of_year = of_era - (365 * year + year / 4 - year / 100), m = (5 * of_year + 2) / 153;
    to->day = of_year - (153 * m + 2) / 5 + 1;
    to->month = m < 10 ? m + 3 : m - 9;
    to->year = (int)(year + era * 400) + (to->month <= 2);
    to->hour = in_day / 3600;
    to->minute = in_day / 60 % 60;
    to->second = in_day % 60;
    to->nanosecond = (int)rest;
    to->day_of_week = (int)(((day + 4) % 7 + 7) % 7); // 1 January 1970 was a Thursday
    to->utc_offset = 0;
    return true;
}
bool SDL_DateTimeToTime(const SDL_DateTime* d, SDL_Time* t) {
    static const unsigned char days[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (!d || !t) return Fail("No date", NULL);
    if (d->month < 1 || d->month > 12 || d->day < 1
        || d->day > days[d->month - 1] + (d->month == 2 && !(d->year % 4) && (d->year % 100 || !(d->year % 400)))
        || d->hour < 0 || d->hour > 23 || d->minute < 0 || d->minute > 59 || d->second < 0 || d->second > 60
        || d->nanosecond < 0 || d->nanosecond >= SDL_NS_PER_SECOND) return Fail("Malformed SDL_DateTime", NULL);
    const Sint64 most = SDL_MAX_TIME / SDL_NS_PER_SECOND - 1, least = SDL_MIN_TIME / SDL_NS_PER_SECOND + 1;
    Sint64 s = DaysOf(d->year, d->month, d->day) * 86400 + (d->hour * 60 + d->minute) * 60 + d->second - d->utc_offset;
    bool fits = s >= least && s <= most;
    if (!fits) s = s < least ? least : most;
    *t = s * SDL_NS_PER_SECOND + d->nanosecond;
    return fits || Fail("Date out of range", NULL);
}

// ---------------------------------------------------------------- nothing to do here
int SDL_SetAtomicInt(SDL_AtomicInt* a, int v) { return __atomic_exchange_n(&a->value, v, __ATOMIC_SEQ_CST); }
bool SDL_RunOnMainThread(SDL_MainThreadCallback f, void* data, bool wait) { (void)wait; f(data); return true; } // only called there
bool SDL_AddEventWatch(SDL_EventFilter f, void* data) { (void)f; (void)data; return true; }
void SDL_RemoveEventWatch(SDL_EventFilter f, void* data) { (void)f; (void)data; }
SDL_Window* SDL_GetWindowFromID(SDL_WindowID id) { (void)id; return NULL; }
bool SDL_GetWindowSizeInPixels(SDL_Window* w, int* x, int* y) { (void)w; if (x) *x = 0; if (y) *y = 0; return false; }
float SDL_GetWindowPixelDensity(SDL_Window* w) { (void)w; return 0; }
bool SDL_ShowCursor(void) { return true; }
bool SDL_HideCursor(void) { return true; }
bool SDL_SetClipboardText(const char* text) { (void)text; return Fail("No clipboard", NULL); }
char* SDL_GetClipboardText(void) { return calloc(1, 1); }
const bool* SDL_GetKeyboardState(int* n) {
    static const bool keys[SDL_SCANCODE_COUNT];
    if (n) *n = SDL_SCANCODE_COUNT;
    return keys;
}
