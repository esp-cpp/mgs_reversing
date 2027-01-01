/* Save states.
 *
 * A snapshot is the game's memory as the linker lays it out (the PSRAM
 * regions bracketed by the _mgs_* symbols: game, psyz and port statics, and the
 * arena: main RAM, VRAM, SPU RAM and the game threads' stacks), plus where each
 * game thread goes on. It is taken while the game is paused with its scheduler
 * idle, every thread waiting in ChangeTh or asleep (Mgs_ThreadsSettled).
 *
 * A waiting thread is inside the firmware, whose addresses and objects are
 * another start's (or another firmware's) tomorrow. So nothing of that is used:
 * a thread notes its registers in the game's memory before it waits
 * (Mgs_ContextSave), and a restore makes the threads' tasks anew and lets each
 * go on from there.
 *
 * The port's statics hold a few OS resources (task and semaphore handles,
 * file handles, heap pointers) that belong to THIS run, not to the snapshot.
 * Each file registers those addresses here once; the restore copies them out
 * before the memory is replaced and puts them back after. */
#ifndef MGS_SNAPSHOT_H
#define MGS_SNAPSHOT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* keep this range of a game-region static as it is across a restore */
void Mgs_SnapshotPreserve(void* p, size_t n);

/* where a thread goes on: the registers a call keeps (port/esp32_context.c).
 * Mgs_ContextSave returns 0, and 1 when a task goes on from there
 * (Mgs_ContextGo), in the function that called it, which must not have returned. */
#if defined(__XTENSA__)
/* (the registers are in windows: the C library's setjmp has those of all callers
 * written to the stack, and notes its caller's own, with its stack pointer second
 * and the return address last. Floats are nobody's over a call. By its name only:
 * the game's <setjmp.h> is the PSX's. And a macro, as the function that waits
 * must be the one that calls it) */
typedef struct {
    unsigned regs[17];
} MgsContext;
int Mgs_Setjmp(unsigned* regs) __asm__("setjmp") __attribute__((returns_twice));
#define Mgs_ContextSave(c) Mgs_Setjmp((c)->regs)
#define MGS_CONTEXT_SP(c) ((unsigned char*)(uintptr_t)(c)->regs[1])
#else
typedef struct {
    unsigned ra, sp, s[12];
    unsigned fs[12]; /* (floats) */
    unsigned fcsr;
} MgsContext;
int Mgs_ContextSave(MgsContext* c) __attribute__((returns_twice));
#define MGS_CONTEXT_SP(c) ((unsigned char*)(uintptr_t)(c)->sp)
#endif
void Mgs_ContextGo(const MgsContext* c) __attribute__((noreturn));
/* fn(arg), which does not return, with the stack pointer at `sp` */
void Mgs_ContextCall(void (*fn)(void*), void* arg, void* sp) __attribute__((noreturn));
/* what a game thread's task does first, on its stack: fn(arg), which does not
 * return, on the game's part of it (MGS_STACK_TOP) */
void Mgs_ThreadStart(void (*fn)(void*), void* arg, void* base, size_t size);
/* A stack's last bytes are the firmware's (a task's thread-local variables, its
 * first frame): the game's part ends here, whatever the firmware. */
#define MGS_STACK_TOP(base, size) ((unsigned char*)(base) + (size) - 1024)
/* one game thread's saved state (esp32_threads.c) */
typedef struct {
    int in_use;
    int is_main; /* the main game task (its stack is the cart's) */
    MgsContext at;
} MgsThreadSnap;
#define MGS_SNAPSHOT_THREADS 8

void Mgs_ThreadsSnapshotSetup(void);
/* paused: is every thread where a state can hold it? (waits a moment) */
int Mgs_ThreadsSettled(void);
int Mgs_ThreadsSnapshot(MgsThreadSnap* out, int n);
/* could the threads go on from there? (before anything is changed) */
int Mgs_ThreadsValid(const MgsThreadSnap* in, int n);
/* a restore, in two steps: before the memory is replaced, all threads go; after
 * it, those of the state are made. `keep`: a buffer of Mgs_ThreadsKeepBytes() */
size_t Mgs_ThreadsKeepBytes(void);
void Mgs_ThreadsRemove(void);
int Mgs_ThreadsRestore(const MgsThreadSnap* in, int n, void* keep);
/* where thread i keeps its stack (the fixed pool, or the cart's main stack) */
int Mgs_ThreadStackRegion(int i, void** base, size_t* size);
/* provided by the cart glue: the main game task's static stack */
void Mgs_MainTaskStack(void** base, size_t* size);
/* ... delete that task, and make it again, to run fn(arg) */
void Mgs_MainTaskRemove(void);
void* Mgs_MainTaskMake(void (*fn)(void*), void* arg);

void Mgs_CdSnapshotSetup(void);
void Mgs_CdAfterRestore(void);
void Mgs_CdHoldReadAhead(void);
void Mgs_CdReleaseReadAhead(void);
void Mgs_VblankSnapshotSetup(void);
void Mgs_PrintfSnapshotSetup(void);
void Mgs_PrintfAfterRestore(void);
void Psyz_GpuSnapshotSetup(void);
void Psyz_GpuAfterRestore(void);

#ifdef __cplusplus
}
#endif
#endif
