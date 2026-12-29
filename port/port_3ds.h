// Shared by the 3DS files of the port.
#ifndef PORT_3DS_H
#define PORT_3DS_H
#include <stdint.h>
#include <stdbool.h>

typedef struct {
    uint32_t shown;        // new pictures shown
    uint32_t steps;        // blocking VSync calls
    uint32_t prims, batches, verts;
    uint32_t cells;        // texture cells decoded
    uint32_t readbacks;    // times the chip had to be waited for
    uint64_t busy_us;      // game time between waits
    uint64_t submit_us;    // time handing work to the graphics chip
    uint64_t decode_us;    // texture decoding
    uint64_t gpu_us;       // graphics chip time
    uint64_t audio_us;     // sound chip emulation
    uint64_t mdec_us;      // movie pictures
    uint64_t disc_us;      // waiting for the SD card, all threads
    uint32_t mids;         // halfway pictures shown
    uint32_t uploads, same_uploads, lost; // lost: could not be handed over
    uint32_t stalls;       // times the chip stopped answering
    float list_peak;       // fullest list so far, 1 = no room left
    uint32_t audio_blocks, audio_late;
} PortStats;
extern volatile PortStats g_port;
extern const char* volatile g_where; // what the game's thread is busy with, for the log

uint64_t Port_Us(void);
void Port_DiscStop(void);
void Port_MovieStop(void);

bool Gpu3ds_Init(void);
void Gpu3ds_Exit(void);
// Sends everything recorded; present: also draw the display area on the top screen.
void Gpu3ds_Submit(bool present);
bool Gpu3ds_Dirty(void);
void Gpu3ds_SetWide(bool on);
bool Gpu3ds_GetWide(void);  // wide means the sharp mode
bool Gpu3ds_SetSmooth(bool on); // 60 pictures a second
bool Gpu3ds_GetSmooth(void);
bool Gpu3ds_MidReady(void);
// The 3D screen: 0 is off, 1 is the slider at the top. Not together with the sharp mode.
bool Gpu3ds_SetEyes(float strength);
bool Gpu3ds_GetEyes(void);
void Gpu3ds_ReadEye(int x, int y, int w, int h, uint16_t* out); // tests
typedef struct {
    int layer;          // place in the game's sorted list, -1: not in it
    float aya;          // her distance, 0: not in a room
    float ix, iy, i0;   // 1 / distance of the floor seen at x, y
} PortDepth;
extern volatile PortDepth g_depth;
void Gpu3ds_SubmitMid(int top);
void Gpu3ds_ReadMid(int x, int y, int w, int h, uint16_t* out);
float Gpu3ds_DrawMs(void);
// Copies a VRAM rectangle as 16-bit pixels (tests and captures).
void Gpu3ds_Read(int x, int y, int w, int h, uint16_t* out);
int Gpu3ds_TexturesInUse(void);

// Bottom screen: a 320x240 picture, with the game's picture over it when mirrored.
void Gpu3ds_BottomStart(void);
void Gpu3ds_BottomStop(void);
void Gpu3ds_Panel(const uint16_t* rgb565, int x0, int y0, int x1, int y1);
void Gpu3ds_MirrorBottom(bool on);
bool Gpu3ds_BottomDirty(void);
const unsigned char* Port_Font(void); // 8x8, one bit a dot
void Port_InfoLines(char lines[][44], int n);
void Port_TouchFrame(bool down, int x, int y);
uint32_t Port_TouchPad(void);
#define PORT_NAME "Parasite Eve 3DS, test 12"
void Port_CrashReport(const char* why, const uint32_t* registers);
void Port_Quit(void);
void Port_FinishOk(void); // leaving now is no accident
void Port_SetOptions(bool sharp, bool smooth); // and remember them
void Port_LoadOptions(void);
void Port_SetSpeed(int factor); // scenes only: 1 is normal

// The optional features and their switches.
void Port_ExtrasStart(void);
void Port_ExtrasSave(void);
int Port_ExtraCount(void);
const char* Port_ExtraName(int i);
const char* Port_ExtraValue(int i, bool* on);
void Port_ExtraStep(int i);
bool Port_GameLoaded(void);
bool Port_SlotInfo(int slot, char lines[2][40]); // false: empty
void Port_QuickSave(int slot);
void Port_QuickLoad(int slot);
const uint8_t* Port_AreaMap(int* w, int* h, uint32_t* version); // RGBA, or NULL where there is none
void Port_TouchMessage(const char* text);
void Port_FrameStart(void);

void Port_Log(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void Port_LogStart(const char* path);
void Port_LogStop(void);
void Port_Hud(void);       // refresh the bottom screen
bool Port_WantsQuit(void);
void Port_StopThreads(void);
#endif
