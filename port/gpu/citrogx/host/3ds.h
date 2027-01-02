/* The part of libctru that the engine and its examples use, for a computer.
 * The names and the behavior are those of libctru. The code is new. */
#ifndef CITROGX_HOST_3DS_H
#define CITROGX_HOST_3DS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
/* The console type is long long. The same type keeps one printf format on all systems. */
typedef unsigned long long u64;
typedef int8_t s8;
typedef int16_t s16;
typedef int32_t s32;
typedef long long s64;

typedef s32 Result;
#define R_SUCCEEDED(result) ((result) >= 0)
#define R_FAILED(result) ((result) < 0)
#define BIT(n) (1U << (n))
#define U64_MAX UINT64_MAX

/* Threads and synchronization. A lock with the value 1 is open. */
typedef s32 LightLock;
typedef enum { RESET_ONESHOT, RESET_STICKY } ResetType;
typedef struct {
    s32 signaled;
    ResetType reset;
} LightEvent;
typedef struct {
    s32 count, most;
} LightSemaphore;
typedef void (*ThreadFunc)(void*);
typedef struct Thread_tag* Thread;

void LightLock_Init(LightLock* lock);
void LightLock_Lock(LightLock* lock);
void LightLock_Unlock(LightLock* lock);
void LightEvent_Init(LightEvent* event, ResetType reset);
void LightEvent_Signal(LightEvent* event);
void LightEvent_Wait(LightEvent* event);
void LightSemaphore_Init(LightSemaphore* semaphore, s16 count, s16 most);
void LightSemaphore_Acquire(LightSemaphore* semaphore, s32 count);
void LightSemaphore_Release(LightSemaphore* semaphore, s32 count);
/* The computer selects the stack, the priority and the core. */
Thread threadCreate(ThreadFunc entry, void* argument, size_t stack, int priority, int core,
                    bool detached);
Result threadJoin(Thread thread, u64 nanoseconds);
void threadFree(Thread thread);

#define SYSCLOCK_ARM11 268111856
u64 svcGetSystemTick(void); /* SYSCLOCK_ARM11 ticks for each second. */
void svcSleepThread(s64 nanoseconds);

/* One host block holds VRAM and then linear memory, so that an offset between them fits in 32 bits. */
typedef enum { VRAM_ALLOC_A = 1, VRAM_ALLOC_B = 2, VRAM_ALLOC_ANY = 3 } vramAllocPos;
void* vramAlloc(size_t size);
void* vramAllocAt(size_t size, vramAllocPos bank); /* Two banks of 3 MiB. A block stays inside one. */
void* vramMemAlign(size_t size, size_t alignment);
void vramFree(void* memory);
void* linearAlloc(size_t size);
void* linearMemAlign(size_t size, size_t alignment);
void linearFree(void* memory);
u32 vramSpaceFree(void);
u32 linearSpaceFree(void);
u32 osConvertVirtToPhys(const void* p); /* The console address. Zero outside both memories. */
Result GSPGPU_FlushDataCache(const void* p, u32 size); /* No effect on a computer. */

/* Vertex programs. */
typedef struct {
    u32 codeSize, *codeData;
    u32 opdescSize, *opcdescData; /* Two words for each descriptor. The hardware uses the first one. */
} DVLP_s;
typedef struct {
    u16 type, id; /* 0: bool, 1: four bytes, 2: four float24. */
    u32 data[4];
} DVLE_constEntry_s;
typedef struct {
    u16 type, regID;
    u8 mask, unused[3];
} DVLE_outEntry_s;
typedef struct {
    DVLP_s* dvlp;
    u32 mainOffset, endmainOffset;
    u32 constTableSize;
    DVLE_constEntry_s* constTableData;
    u32 outTableSize;
    DVLE_outEntry_s* outTableData;
} DVLE_s;
typedef struct {
    u32 numDVLE;
    DVLP_s DVLP;
    DVLE_s* DVLE;
} DVLB_s;
typedef struct {
    DVLE_s* vertexShader;
} shaderProgram_s;

DVLB_s* DVLB_ParseFile(u32* file, u32 size);
void DVLB_Free(DVLB_s* file);
Result shaderProgramInit(shaderProgram_s* program);
Result shaderProgramSetVsh(shaderProgram_s* program, DVLE_s* entry);
Result shaderProgramUse(shaderProgram_s* program); /* Write the upload to the command buffer. */
Result shaderProgramFree(shaderProgram_s* program);
void GPUCMD_SetBuffer(u32* words, u32 size, u32 offset);
void GPUCMD_GetBuffer(u32** words, u32* size, u32* offset);

/* The frame of an application. */
typedef enum { GSP_BGR8_OES = 1, GSP_RGB565_OES = 2 } GSPGPU_FramebufferFormat;
typedef enum { GFX_TOP, GFX_BOTTOM } gfxScreen_t;
typedef struct PrintConsole PrintConsole;
enum {
    KEY_A = BIT(0),
    KEY_B = BIT(1),
    KEY_SELECT = BIT(2),
    KEY_START = BIT(3),
    KEY_DRIGHT = BIT(4),
    KEY_DLEFT = BIT(5),
    KEY_DUP = BIT(6),
    KEY_DDOWN = BIT(7),
    KEY_R = BIT(8),
    KEY_L = BIT(9),
    KEY_X = BIT(10),
    KEY_Y = BIT(11)
};
typedef struct {
    s16 dx, dy;
} circlePosition;

void gfxInit(GSPGPU_FramebufferFormat top, GSPGPU_FramebufferFormat bottom, bool video);
void gfxExit(void);
PrintConsole* consoleInit(gfxScreen_t screen, PrintConsole* console); /* Text goes to stdout. */
void gspWaitForVBlank(void);
void hidScanInput(void);
u32 hidKeysDown(void);
void hidCircleRead(circlePosition* position); /* Always at the middle. */
bool aptMainLoop(void);                       /* False after the number of calls in hostFrames(). */

/* A computer has no HOME menu. It never calls a hook. */
typedef enum {
    APTHOOK_ONSUSPEND,
    APTHOOK_ONRESTORE,
    APTHOOK_ONSLEEP,
    APTHOOK_ONWAKEUP,
    APTHOOK_ONEXIT
} APT_HookType;
typedef void (*aptHookFn)(APT_HookType hook, void* argument);
typedef struct {
    aptHookFn callback;
} aptHookCookie;
void aptHook(aptHookCookie* cookie, aptHookFn callback, void* argument);
void aptUnhook(aptHookCookie* cookie);

/* Extra calls for the computer. */
void hostFrames(unsigned count);
void hostKeys(unsigned frame, u32 keys); /* Press keys at one call of hidScanInput(). */
bool hostLinear(size_t bytes);           /* Set the size of linear memory before its first use. */
u8* hostMemory(void);                    /* VRAM, then linear memory. */
size_t hostLinearSize(void);

#ifdef __cplusplus
}
#endif

#endif /* CITROGX_HOST_3DS_H */
