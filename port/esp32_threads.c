/* The PSX kernel's thread primitives, on FreeRTOS.
 *
 * MGS's mts layer is a cooperative scheduler: it decides which task should run
 * and calls ChangeTh() to switch to it. On the PSX ChangeTh does not return --
 * execution resumes inside the target thread, and control comes back only when
 * somebody switches back.
 *
 * That maps onto FreeRTOS exactly: one task per PSX thread, created suspended,
 * and ChangeTh becomes "resume the target, suspend myself". The cooperative
 * semantics are preserved because at most one of these tasks is ever runnable.
 *
 * What is deliberately NOT preserved: the stack pointer MGS passes to OpenTh.
 * It allocates its own stacks out of the game heap, which FreeRTOS cannot adopt
 * -- each task gets its own instead, sized from the largest MGS asks for.
 */

#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdlib.h>
#include "esp_heap_caps.h"
#include "esp_attr.h"
#include "mgs_snapshot.h"

#define MGS_MAX_THREADS 8
/* MGS declares 2 KB stacks (GAME_STACK_SIZE in main.c) because the PSX's libc
 * was tiny. Ours is not: one newlib printf can eat a couple of KB on its own,
 * and Main()'s call chain goes several frames deep before the first output. An
 * overflow here is silent -- the task just stops -- so be generous. */
/* 20480 was a guess made before anything could be measured. The high-water
 * marks from a long session say what it actually needs:
 *
 *     t0=2100  t1=1944  t2=3164  t3=14484  t4=2080  t5=2124
 *
 * One task uses its stack; the other five never pass 3.2 KB of their 20. These
 * live in internal SRAM -- they have to, because a task whose stack is in PSRAM
 * loses access to it the instant the flash driver disables the cache, and the
 * chip resets before it can even print. So this number is spent from the
 * scarcest memory on the board, and it is the same memory the rasterizer wants
 * for hot texture pages.
 *
 * 16 KB keeps 1.9 KB over the worst mark observed and returns 24 KB. Deliberately
 * conservative: the mark is an observation of one session, not a proof, and a
 * stack overflow here would corrupt a neighbour rather than fault cleanly. The
 * real prize is per-task sizing -- five of these could run on 4 KB and free
 * ~80 KB -- but that needs the slot-to-thread mapping to be known at creation
 * time, which it is not yet. */
#if defined(__riscv)
#define MGS_THREAD_STACK (16384 + 1024) /* (the last of it is the firmware's: MGS_STACK_TOP) */
#else
#define MGS_THREAD_STACK 16384
#endif

typedef struct {
    TaskHandle_t handle;
    void (*entry)(void);
    void* stack;         /* PSRAM */
    StaticTask_t* tcb;   /* must stay in internal RAM */
    int in_use;
    /* The PSX kept the interrupt mask in each task's SR register, restored on
     * every context switch: a task that transfers away inside a critical
     * section does NOT mask interrupts for whoever runs next. A single global
     * flag wedged the whole system the moment that happened; so the flag is
     * per-thread, swapped on every switch. */
    int crit;
    /* stopped by the tick in the middle of its code (ChangeThFromISR), so it
     * is not parked on its notification and must be vTaskResume'd instead */
    volatile int forced;
    /* OpenTh's (or a restore's) task, ours to delete; 0: the caller's, adopted.
     * This run's, as the handle: `entry` is the state's after a load, also after
     * one that failed half way. */
    int made;
    /* For save states: where the thread goes on, while it waits (WAITS: for its
     * turn, in thread_park; SLEEPS: for ever, in Mgs_TaskSleepForever) */
    MgsContext at;
    volatile int waits;
} MgsThread;
enum { WAITS = 1, SLEEPS = 2 };

extern volatile int psyz_critical_depth;   /* psyz libapi.c: the running task's "SR" */

static MgsThread threads[MGS_MAX_THREADS];
static int current_thread = -1;
/* The stacks, at fixed addresses: a save state holds the threads' saved
 * contexts, and those embed stack addresses, so the stacks must be where
 * they were. PSRAM, as the heap ones were (MGS_THREAD_STACK_CAPS). */
static unsigned char (*stack_pool)[MGS_THREAD_STACK]; /* in the arena (port/esp32_arena.c) */
size_t Mgs_ThreadsStackBytes(void) { return (size_t)MGS_MAX_THREADS * MGS_THREAD_STACK; }
void Mgs_ThreadsBindStacks(void* p) { stack_pool = (unsigned char(*)[MGS_THREAD_STACK])p; }

/* The PSX's ChangeTh was a syscall and ran with interrupts masked; nothing
 * could observe it half-done. Here the vblank tick preempts at any instruction
 * and once read current_thread mid-update -- it then resumed a task that was
 * not parked and left two mts tasks runnable, which wedges the cooperative
 * scheduler without ever crashing. While a cooperative switch is in flight the
 * tick DEFERS its preemption to the next frame instead (ChangeThFromISR
 * returns 0 and mts reverts its bookkeeping). */
static volatile int change_in_flight;

/* How a PSX thread parks and is woken.
 *
 * Not vTaskSuspend / vTaskResume: a resume that lands before the target has
 * suspended itself is silently dropped, and the target then sleeps forever.
 * That is a real window here -- a freshly opened thread is resumed by
 * ChangeTh before its trampoline has reached its park, and a thread that
 * switches away is woken back by its target before it has parked -- and it
 * showed as the game stalling at the sound task's start on a relaunch until
 * the pause menu happened to vTaskResume the right task. Task notifications
 * are latched: a wake given early is consumed by the next park. The one
 * exception is a thread the tick stopped mid-code (ChangeThFromISR): that one
 * is not parked and is resumed the FreeRTOS way, see MgsThread::forced. */
static __attribute__((noinline)) void thread_park(MgsThread* t) {
#if defined(__riscv)
    /* (a restored thread goes on here, too: it waits for its turn, then
     * returns to who called this in the state) */
    Mgs_ContextSave(&t->at);
    t->waits = WAITS;
#endif
    /* a suspend/resume by the menu around a parked task makes the take return
     * 0 without a notification: wait again */
    while (ulTaskNotifyTake(pdTRUE, portMAX_DELAY) == 0) {
    }
    t->waits = 0;
}

static void thread_wake(int i) {
    if (threads[i].forced) {
        threads[i].forced = 0;
        vTaskResume(threads[i].handle);
    } else {
        xTaskNotifyGive(threads[i].handle);
    }
}

static void thread_body(void* arg) {
    MgsThread* t = (MgsThread*)arg;
    /* Park BEFORE running anything. Creating the task and then suspending it
     * from the creator is a race: on a dual-core chip FreeRTOS can start it on
     * the other core immediately, so the PSX thread would run before the code
     * that created it had finished filling in its task control block. */
    thread_park(t);
    if (t->entry) {
        t->entry();
    }
    /* a PSX thread that returns simply stops being scheduled */
    t->in_use = 0;
    for (;;) {
        vTaskSuspend(NULL);
    }
}

/* the firmware takes more of a stack than MGS_STACK_TOP leaves it: no states */
static int no_states;
void Mgs_ThreadStart(void (*fn)(void*), void* arg, void* base, size_t size) {
#if defined(__riscv)
    unsigned char* top = MGS_STACK_TOP(base, size);
    if ((unsigned char*)__builtin_frame_address(0) >= top + 64) {
        Mgs_ContextCall(fn, arg, top);
    }
    no_states = 1;
    printf("[thread] this firmware needs more of a stack: no save states\n");
#endif
    fn(arg);
}

static void thread_trampoline(void* arg) {
    Mgs_ThreadStart(thread_body, arg, ((MgsThread*)arg)->stack, MGS_THREAD_STACK);
}

/* A thread's task is made and deleted here: who does it must not be stopped in
 * the middle, or a task is left that nobody knows, on a control block that the
 * next one gets, too. (A pause waits for it, as for a file: src/mgs.cpp.) */
extern volatile int mgs_in_file; /* platform_headless.c */
static unsigned long open_thread(unsigned long (*func)(), unsigned long sp, unsigned long gp);
unsigned long OpenTh(unsigned long (*func)(), unsigned long sp, unsigned long gp) {
    unsigned long r;
    __atomic_fetch_add(&mgs_in_file, 1, __ATOMIC_RELAXED);
    r = open_thread(func, sp, gp);
    __atomic_fetch_sub(&mgs_in_file, 1, __ATOMIC_RELAXED);
    return r;
}
static unsigned long open_thread(unsigned long (*func)(), unsigned long sp,
                                 unsigned long gp) {
    int i;
    (void)sp; /* MGS's own stack; FreeRTOS supplies ours */
    (void)gp;
    for (i = 0; i < MGS_MAX_THREADS; i++) {
        if (!threads[i].in_use) {
            break;
        }
    }
    if (i == MGS_MAX_THREADS) {
        printf("[thread] OpenTh: out of slots (max %d)\n", MGS_MAX_THREADS);
        return (unsigned long)-1;
    }
    printf("[thread] OpenTh slot %d func %p\n", i, (void*)func);
    if (threads[i].handle && threads[i].made) {
        vTaskDelete(threads[i].handle); /* (one whose function returned) */
        threads[i].handle = 0;
    }
    threads[i].entry = (void (*)(void))func;
    threads[i].in_use = 1;
    threads[i].forced = 0;
    threads[i].waits = 0;

    /* Stacks go to PSRAM. FreeRTOS takes them from internal RAM by default,
     * and internal RAM is this chip's scarce resource -- with three tasks
     * already up, the fourth xTaskCreate() failed, OpenTh returned -1, and
     * every later ChangeTh() to that task was rejected. That is what stalled
     * the boot: not a scheduling deadlock, just no room.
     *
     * The task control block itself must stay internal (FreeRTOS touches it
     * from contexts where PSRAM may be unreachable); only the stack moves. */
    /* ...but they cannot LIVE there. PSRAM is reached through the same cache
     * the flash driver switches off while it reads, so the moment a task with a
     * PSRAM stack calls fopen() the CPU loses access to its own stack and the
     * chip resets instantly -- too early even to print a panic. That is exactly
     * what happened at the first CD read. Internal RAM it is; the stacks are
     * smaller to make them fit, which is affordable because MGS itself only
     * asked for 2 KB. PSRAM stays as a fallback for tasks that never touch
     * files, rather than failing the OpenTh outright. */
    /* Which memory the stacks come from is the platform's call: internal
     * RAM on the S3 boards (see above); a board whose data never comes off
     * flash and whose internal RAM is the scarcer resource chooses PSRAM. */
#ifndef MGS_THREAD_STACK_CAPS
#define MGS_THREAD_STACK_CAPS MALLOC_CAP_INTERNAL
#endif
    threads[i].stack = stack_pool[i];
    if (!threads[i].tcb) {
        threads[i].tcb = heap_caps_malloc(sizeof(StaticTask_t), MALLOC_CAP_INTERNAL);
    }
    if (!threads[i].tcb) {
        printf("[thread] OpenTh: no memory for slot %d's control block\n", i);
        threads[i].stack = NULL;
        threads[i].in_use = 0;
        return (unsigned long)-1;
    }
    /* Pinned to core 0, without exception. The vblank tick preempts the game
     * on this same core (esp32_vblank.c); letting FreeRTOS float an mts task
     * to core 1 re-creates the cross-core race where ChangeThFromISR reads a
     * stale current_thread and resumes a task parked mid-ChangeTh -- which is
     * how a second copy of Main() once started running interleaved with the
     * first. */
    threads[i].handle = xTaskCreateStaticPinnedToCore(
        thread_trampoline, "mgs_th", MGS_THREAD_STACK, &threads[i], 5,
        (StackType_t*)threads[i].stack, threads[i].tcb, 0);
    if (!threads[i].handle) {
        printf("[thread] OpenTh: xTaskCreateStatic failed for slot %d\n", i);
        threads[i].in_use = 0;
        return (unsigned long)-1;
    }
    threads[i].made = 1;
    /* the task parks itself on entry (see thread_trampoline); nothing to do
     * here but hand back the slot as the PSX thread id */
    return (unsigned long)i;
}

/* Called from the tick every ~48 s. uxTaskGetStackHighWaterMark reports the
 * smallest free margin a task has ever had, in words, so the deepest the game
 * has actually gone is MGS_THREAD_STACK minus that -- the number the stack
 * size should be sized from, plus headroom for a path not exercised yet. */
void Mgs_ReportThreadStacks(void) {
    int i;
    unsigned total_free = 0;
    printf("[stack] used of %d B:", MGS_THREAD_STACK);
    for (i = 0; i < MGS_MAX_THREADS; i++) {
        if (threads[i].in_use && threads[i].handle) {
            unsigned free_b =
                (unsigned)uxTaskGetStackHighWaterMark(threads[i].handle) *
                sizeof(StackType_t);
            printf(" t%d=%u", i, (unsigned)MGS_THREAD_STACK - free_b);
            total_free += free_b;
        }
    }
    printf(" | reclaimable %u B\n", total_free);
}

long CloseTh(unsigned long thread) {
    int i = (int)thread;
    if (i < 0 || i >= MGS_MAX_THREADS || !threads[i].in_use) {
        return 0;
    }
    __atomic_fetch_add(&mgs_in_file, 1, __ATOMIC_RELAXED); /* (as OpenTh) */
    threads[i].in_use = 0;
    if (threads[i].handle) {
        TaskHandle_t task = threads[i].handle;
        threads[i].handle = 0;
        if (task == xTaskGetCurrentTaskHandle()) { /* (does not return) */
            __atomic_fetch_sub(&mgs_in_file, 1, __ATOMIC_RELAXED);
        }
        vTaskDelete(task);
    }
    __atomic_fetch_sub(&mgs_in_file, 1, __ATOMIC_RELAXED);
    return 1;
}

long ChangeTh(unsigned long thread) {
    int target = (int)thread;
    int self;

    /* FIRST, before anything -- even the validation and its printf. Any window
     * where the tick can preempt while this function has read current_thread
     * but not finished the switch lets the vblank act on half-truth: it once
     * fired inside the printf below, saw the OLD current, "resumed" the very
     * task that was mid-switch, and the mts bookkeeping skewed one task over
     * -- the ready bit of the woken task was consumed by the wrong task and
     * the whole scheduler starved without crashing. */
    change_in_flight = 1;
    self = current_thread;

    if (target < 0 || target >= MGS_MAX_THREADS || !threads[target].in_use) {
        change_in_flight = 0;
        printf("[thread] ChangeTh: bad tid %d\n", target);
        return 0;
    }
    if (target == self) {
        change_in_flight = 0;
        return 1;
    }

    /* ChangeTh must NEVER return to its caller until somebody switches back:
     * mts_receive() sets up its wait and then yields through here, so a
     * ChangeTh that returns early makes the receive look like it completed
     * with no sender -- which is exactly the "RECV ?? SRC -2" loop.
     *
     * The very first call comes from whatever task bootstrapped the game
     * (app_main's), which is not yet one of ours. Adopt it into a slot so it
     * can be parked and resumed like any other. */
    if (self < 0) {
        int i;
        for (i = 0; i < MGS_MAX_THREADS; i++) {
            if (!threads[i].in_use) {
                break;
            }
        }
        if (i < MGS_MAX_THREADS) {
            threads[i].handle = xTaskGetCurrentTaskHandle();
            threads[i].entry = 0;
            threads[i].in_use = 1;
            threads[i].made = 0;
            self = i;
        }
    }

#ifdef MGS_TRACE_CHANGETH /* once per frame in steady state: console noise */
    printf("[thread] ChangeTh %d -> %d\n", self, target);
#endif
    if (self >= 0 && self < MGS_MAX_THREADS) {
        threads[self].crit = psyz_critical_depth;
    }
    psyz_critical_depth = threads[target].crit;
    current_thread = target;
    thread_wake(target);

    if (self >= 0 && self < MGS_MAX_THREADS && threads[self].handle) {
        /* cleared just before parking: from here on current_thread is
         * consistent and the tick may preempt again */
        change_in_flight = 0;
        thread_park(&threads[self]);
    } else {
        change_in_flight = 0;
        /* nothing to park: spin the scheduler so the target actually runs */
        vTaskDelay(1);
    }
    return 1;
}

/* the scheduler asks who is running */
int Mgs_CurrentThread(void) { return current_thread; }

/* For the hang detector: where a PSX thread's task last stopped. A preempted
 * or parked task has its full register frame on its own stack and the TCB's
 * first word points at it (pxTopOfStack); the frame starts mepc, ra, sp.
 * Returns the FreeRTOS task state, or -1 when the slot is empty. */
int Mgs_ThreadSample(int i, unsigned* pc, unsigned* ra, unsigned* sp) {
    if (i < 0 || i >= MGS_MAX_THREADS || !threads[i].in_use || !threads[i].handle) {
        return -1;
    }
    {
        unsigned* top = *(unsigned**)threads[i].handle;
        *pc = top[0];
        *ra = top[1];
        *sp = top[2];
    }
    return (int)eTaskGetState(threads[i].handle);
}

/* Words above a thread's saved stack pointer that look like code addresses:
 * a return-address scan standing in for a backtrace (no frame pointers). */
int Mgs_ThreadStackScan(int i, unsigned* out, int max) {
    unsigned *top, *p;
    int n = 0, k;
    if (i < 0 || i >= MGS_MAX_THREADS || !threads[i].in_use || !threads[i].handle) {
        return 0;
    }
    top = *(unsigned**)threads[i].handle;
    for (p = top, k = 0; k < 1536 && n < max; k++, p++) {
        unsigned v = *p;
        if ((v >= 0x48000000u && v < 0x4C000000u) || (v >= 0x4FF00000u && v < 0x4FFC0000u)) {
            out[n++] = v;
        }
    }
    return n;
}
/* is a cooperative switch half-done? (the tick must not deliver then) */
int Mgs_ChangeInFlight(void) { return change_in_flight; }

/* Resume a PSX thread WITHOUT parking the caller.
 *
 * On the console, waking a task from the vblank interrupt was a side effect of
 * writing the new TCB into the kernel header: the interrupt return then landed
 * in the woken task. There is no equivalent here, and plain ChangeTh() is wrong
 * because it suspends whoever calls it -- and the caller is the vblank tick,
 * which must keep running. So: make the target runnable and return. The next
 * cooperative ChangeTh() from game code will settle who actually holds the CPU.
 */
long ChangeThFromISR(unsigned long thread) {
    int target = (int)thread;
    static int noisy = 12;
    extern int Mgs_TaskInStdio(void* task);
    extern unsigned mgs_spu_defer_stdio;
    if (change_in_flight || mgs_in_printf != 0) {
        return 0;
    }
    if (current_thread >= 0 && current_thread < MGS_MAX_THREADS &&
        threads[current_thread].handle &&
        Mgs_TaskInStdio(threads[current_thread].handle)) {
        mgs_spu_defer_stdio++;
        /* a cooperative ChangeTh is mid-update; preempting on a half-written
         * current_thread is how two tasks once ended up runnable. Skip this
         * frame; the caller reverts its bookkeeping and the next vblank
         * retries.
         *
         * Likewise when a thread is inside printf: it holds stdio's lock, and
         * suspending it there leaves every later printf -- the sound task's,
         * the game's -- waiting on a thread nothing will resume. That was the
         * black screen at the first codec call. */
        return 0;
    }
    if (target < 0 || target >= MGS_MAX_THREADS || !threads[target].in_use) {
        if (noisy > 0) {
            noisy--;
            printf("[isr] ChangeThFromISR: bad tid %d\n", target);
        }
        return 0;
    }
    if (noisy > 0) {
        noisy--;
        printf("[isr] resume tid %d (was %d)\n", target, current_thread);
    }
    /* mts is cooperative: exactly one of its tasks may be runnable. Resuming
     * the target without parking the outgoing one leaves two of them runnable
     * on a preemptive RTOS, they trample each other's scheduler state, and
     * nothing progresses. The vblank tick is not an mts task, so it is free to
     * suspend the outgoing one on their behalf. */
    if (current_thread >= 0 && current_thread < MGS_MAX_THREADS &&
        current_thread != target && threads[current_thread].handle) {
        vTaskSuspend(threads[current_thread].handle);
        threads[current_thread].forced = 1;
        /* swap the per-task interrupt mask exactly like ChangeTh does */
        threads[current_thread].crit = psyz_critical_depth;
    }
    psyz_critical_depth = threads[target].crit;
    current_thread = target;
    thread_wake(target);
    return 1;
}

/* mts's idle task (mts_new.c): on the console it read the serial port, here it
 * spun, above the rasterizer's helper on this core, which drew next to nothing.
 * Asleep, it leaves the CPU to the helper; the tick stops it as before
 * (ChangeThFromISR) when a task is to run. */
void Mgs_TaskSleepForever(void) {
#if defined(__riscv)
    if (current_thread >= 0) {
        MgsThread* t = &threads[current_thread];
        Mgs_ContextSave(&t->at);
        t->waits = SLEEPS;
    }
#endif
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

/* Pause / resume / stop, for a platform with a pause menu and a game list.
 *
 * mts is cooperative, so exactly one PSX thread is live at any moment (the
 * others park themselves in ChangeTh): that is the one to suspend and resume.
 * Stop deletes every task OpenTh created and forgets the slots; the task that
 * bootstrapped the game (adopted in ChangeTh, entry == 0) belongs to the
 * caller and is left alone. Both must be called with the vblank tick held
 * (esp32_vblank.c), so nothing wakes an mts thread meanwhile. */
static int paused_thread = -1;

void Mgs_ThreadsPause(void) {
    paused_thread = current_thread;
    if (paused_thread >= 0 && paused_thread < MGS_MAX_THREADS &&
        threads[paused_thread].handle) {
        vTaskSuspend(threads[paused_thread].handle);
    }
}

void Mgs_ThreadsResume(void) {
    if (paused_thread >= 0 && paused_thread < MGS_MAX_THREADS &&
        threads[paused_thread].handle && threads[paused_thread].in_use) {
        vTaskResume(threads[paused_thread].handle);
    }
    paused_thread = -1;
}

void Mgs_ThreadsStopAll(void) {
    int i;
    for (i = 0; i < MGS_MAX_THREADS; i++) {
        if (threads[i].handle && threads[i].made) {
            vTaskDelete(threads[i].handle);
        }
        /* the stacks are the fixed pool; the control blocks are freed by
         * Mgs_ThreadsFreeTcbs once the scheduler has retired the tasks */
        threads[i].handle = 0;
        threads[i].stack = NULL;
        threads[i].entry = 0;
        threads[i].made = 0;
        threads[i].in_use = 0;
        threads[i].crit = 0;
        threads[i].forced = 0;
    }
    current_thread = -1;
    change_in_flight = 0;
    paused_thread = -1;
}

/* after Mgs_ThreadsStopAll and a scheduler round (the idle task has
 * unlinked the deleted tasks): the control blocks go back to internal RAM */
void Mgs_ThreadsFreeTcbs(void) {
    int i;
    for (i = 0; i < MGS_MAX_THREADS; i++) {
        if (threads[i].tcb) {
            heap_caps_free(threads[i].tcb);
            threads[i].tcb = NULL;
        }
    }
}

/* ---------------------------------------------------------------------------
 * Save states (see mgs_snapshot.h)
 * ------------------------------------------------------------------------ */

void Mgs_ThreadsSnapshotSetup(void) {
    int i;
    for (i = 0; i < MGS_MAX_THREADS; i++) {
        Mgs_SnapshotPreserve(&threads[i].handle, sizeof threads[i].handle);
        Mgs_SnapshotPreserve(&threads[i].tcb, sizeof threads[i].tcb);
        Mgs_SnapshotPreserve(&threads[i].made, sizeof threads[i].made);
    }
}

int Mgs_ThreadStackRegion(int i, void** base, size_t* size) {
    if (i < 0 || i >= MGS_MAX_THREADS || !threads[i].in_use) {
        return 0;
    }
    if (threads[i].entry) {
        *base = stack_pool[i];
        *size = MGS_THREAD_STACK;
    } else {
        Mgs_MainTaskStack(base, size);
    }
    return *base != NULL;
}

#if defined(__riscv)
/* The room under a waiting thread's registers that its wait takes, in the
 * firmware (and an interrupt's frame): a restore needs it, too. */
#define WAIT_ROOM 1024

/* Must run paused. The idle thread has the turn then, and all others wait for
 * theirs (one that was just given it looks as if it waited, too, but its wake
 * would be lost). The thread that made way last may still be on its way to its
 * wait: it gets a moment. */
int Mgs_ThreadsSettled(void) {
    int tries, i;
    for (tries = 0; tries < 20 && !no_states; tries++) {
        int n = 0, bad = change_in_flight != 0;
        for (i = 0; i < MGS_MAX_THREADS; i++) {
            const MgsThread* t = &threads[i];
            eTaskState st;
            if (!t->in_use) {
                continue;
            }
            n++;
            if (!t->handle || t->forced || t->waits != (i == current_thread ? SLEEPS : WAITS)) {
                bad = 1;
                continue;
            }
            st = eTaskGetState(t->handle);
            /* (the current one is suspended: Mgs_ThreadsPause) */
            if (st != eBlocked && !(st == eSuspended && i == paused_thread)) {
                bad = 1;
            }
        }
        if (n > 0 && !bad && current_thread >= 0) {
            return 1;
        }
        vTaskDelay(1);
    }
    return 0;
}

int Mgs_ThreadsSnapshot(MgsThreadSnap* out, int n) {
    int i, count = 0;
    for (i = 0; i < n && i < MGS_MAX_THREADS; i++) {
        MgsThreadSnap* t = &out[i];
        memset(t, 0, sizeof *t);
        if (!threads[i].in_use || !threads[i].handle) {
            continue;
        }
        t->in_use = 1;
        t->is_main = threads[i].entry == 0;
        t->at = threads[i].at;
        count++;
    }
    return count;
}

/* thread i's stack in a state (which may have other threads than there are) */
static void snap_stack(const MgsThreadSnap* t, int i, unsigned char** base, size_t* size) {
    void* p = stack_pool ? stack_pool[i] : NULL;
    *size = MGS_THREAD_STACK;
    if (t->is_main) {
        Mgs_MainTaskStack(&p, size);
    }
    *base = (unsigned char*)p;
}

int Mgs_ThreadsValid(const MgsThreadSnap* in, int n) {
    int i, count = 0, mains = 0;
    for (i = 0; i < n && i < MGS_MAX_THREADS; i++) {
        unsigned char *base, *sp = (unsigned char*)(uintptr_t)in[i].at.sp;
        size_t size;
        if (!in[i].in_use) {
            continue;
        }
        snap_stack(&in[i], i, &base, &size);
        if (!base || sp < base + WAIT_ROOM + 256 || sp > MGS_STACK_TOP(base, size) || ((uintptr_t)sp & 15)) {
            return 0;
        }
        count++;
        mains += in[i].is_main != 0;
    }
    return count > 0 && mains <= 1;
}

size_t Mgs_ThreadsKeepBytes(void) {
    void* p;
    size_t size;
    Mgs_MainTaskStack(&p, &size);
    return size > MGS_THREAD_STACK ? size : MGS_THREAD_STACK;
}

/* Before the memory is replaced: a task's end reads its stack. */
void Mgs_ThreadsRemove(void) {
    int i;
    for (i = 0; i < MGS_MAX_THREADS; i++) {
        if (threads[i].handle && threads[i].made) {
            vTaskDelete(threads[i].handle);
        }
        threads[i].handle = 0;
        threads[i].made = 0;
    }
    Mgs_MainTaskRemove();
}

/* A restored thread's task waits here, on its own stack but below what the
 * state has there, until that is in place. */
static volatile int restore_at;
static void restored_body(void* arg) {
    MgsThread* t = (MgsThread*)arg;
    restore_at = 1;
    while (ulTaskNotifyTake(pdTRUE, portMAX_DELAY) == 0) {
    }
    Mgs_ContextGo(&t->at);
}
static void restored_trampoline(void* arg) {
    Mgs_ContextCall(restored_body, arg, (void*)(uintptr_t)(((MgsThread*)arg)->at.sp - 64));
}
static int wait_blocked(TaskHandle_t task, volatile int* flag, int value) {
    int k;
    for (k = 0; k < 1000; k++) {
        if (*flag == value && eTaskGetState(task) == eBlocked) {
            return 1;
        }
        vTaskDelay(1);
    }
    return 0;
}

/* After the memory restore: threads[] is the state's but for the handles, which
 * Mgs_ThreadsRemove() has cleared. Making a task fills its stack with a pattern
 * and puts the firmware's things at its ends: the game's part of it is kept
 * aside and put back once the task waits below it. */
int Mgs_ThreadsRestore(const MgsThreadSnap* in, int n, void* keep) {
    int i;
    for (i = 0; i < MGS_MAX_THREADS; i++) {
        MgsThread* t = &threads[i];
        unsigned char *base, *sp;
        size_t size, used;
        const int waits = t->waits;
        if (i >= n || !in[i].in_use) {
            t->in_use = 0;
            t->stack = NULL;
            continue;
        }
        t->at = in[i].at;
        snap_stack(&in[i], i, &base, &size);
        sp = (unsigned char*)(uintptr_t)t->at.sp;
        used = (size_t)(MGS_STACK_TOP(base, size) - sp);
        memcpy(keep, sp, used);
        restore_at = 0;
        if (in[i].is_main) {
            t->handle = (TaskHandle_t)Mgs_MainTaskMake(restored_trampoline, t);
        } else {
            t->stack = base;
            if (!t->tcb) {
                t->tcb = heap_caps_malloc(sizeof(StaticTask_t), MALLOC_CAP_INTERNAL);
            }
            t->handle = !t->tcb ? NULL
                                : xTaskCreateStaticPinnedToCore(restored_trampoline, "mgs_th", MGS_THREAD_STACK, t, 5,
                                                                (StackType_t*)t->stack, t->tcb, 0);
            t->made = t->handle != NULL;
        }
        if (!t->handle || !wait_blocked(t->handle, &restore_at, 1)) {
            printf("[snapshot] slot %d: its task could not be made\n", i);
            return 0;
        }
        memcpy(sp, keep, used);
        /* it goes on, to its wait */
        t->waits = 0;
        xTaskNotifyGive(t->handle);
        if (!wait_blocked(t->handle, &t->waits, waits)) {
            printf("[snapshot] slot %d: its task did not get to its wait\n", i);
            return 0;
        }
        t->forced = 0;
        if (i == paused_thread) {
            vTaskSuspend(t->handle); /* as Mgs_ThreadsPause leaves it */
        }
    }
    return 1;
}
#else /* (no board of these has save states) */
int Mgs_ThreadsSettled(void) { return 0; }
int Mgs_ThreadsSnapshot(MgsThreadSnap* out, int n) { (void)out; (void)n; return 0; }
int Mgs_ThreadsValid(const MgsThreadSnap* in, int n) { (void)in; (void)n; return 0; }
size_t Mgs_ThreadsKeepBytes(void) { return 0; }
void Mgs_ThreadsRemove(void) {}
int Mgs_ThreadsRestore(const MgsThreadSnap* in, int n, void* keep) { (void)in; (void)n; (void)keep; return 0; }
#endif

/* for the save-state diagnostics: every slot's FreeRTOS state */
void Mgs_ThreadsReport(const char* when) {
    int i;
    printf("[threads] %s: current %d paused %d in-flight %d |", when, current_thread,
           paused_thread, change_in_flight);
    for (i = 0; i < MGS_MAX_THREADS; i++) {
        if (threads[i].in_use && threads[i].handle) {
            printf(" t%d:st%d%s%s", i, (int)eTaskGetState(threads[i].handle),
                   threads[i].forced ? "F" : "", threads[i].entry ? "" : "(main)");
        }
    }
    printf("\n");
}
