/* Support definitions for building MGS against PSY-Z instead of the PSY-Q SDK.
 * Kept in one translation unit so nothing here depends on engine headers. */

#include <psyz.h>
#include <libgte.h>

/* The PSX's 1 KiB scratchpad at 0x1f800000. The engine addresses it through
 * SCRPAD_ADDR (see source/include/psxdefs.h), so relocating it is just this
 * array. Aligned generously: the engine casts it to several structs. */
unsigned long psyz_scratchpad[256] __attribute__((aligned(16)));

/* PSY-Q's CompMatrix multiplies three matrices; PSY-Z declares a different
 * signature under the same name, so MGS reaches this wrapper instead.
 *
 * m2 = m0 o m1, which for the translation means m0's ROTATION applied to m1's
 * offset, then m0's own offset added. Getting that rotation is the whole point:
 * this is what walks a skeleton down its chain, so if the offset is added
 * unrotated every bone still spins correctly about a joint that never moves --
 * limbs detach from the torso and knees bend the wrong way, while the pose
 * looks perfect the moment every angle is zero.
 *
 * That is exactly what happened here. The first version wrote the translation
 * through a (VECTOR*) cast onto MATRIX::t, which is a strict-aliasing
 * violation; at -O2 GCC is entitled to assume those stores cannot be read back
 * through the long[3] member, and it deleted the rotation outright. The
 * disassembly showed a CompMatrix with no multiply anywhere in it. Keep the
 * arithmetic here in plain longs with no type punning so it cannot happen
 * again. The accumulator is 64-bit to mirror the GTE's 44-bit MACs -- a world
 * offset of 100k units times 4096, summed three times, does not fit in 32.
 */
MATRIX* CompMatrix(MATRIX* m0, MATRIX* m1, MATRIX* m2)
{
    MATRIX    tmp;
    long long x = m1->t[0], y = m1->t[1], z = m1->t[2];

    MulMatrix0(m0, m1, &tmp);

    tmp.t[0] = (long)(((m0->m[0][0] * x + m0->m[0][1] * y + m0->m[0][2] * z) >>
                       12) + m0->t[0]);
    tmp.t[1] = (long)(((m0->m[1][0] * x + m0->m[1][1] * y + m0->m[1][2] * z) >>
                       12) + m0->t[1]);
    tmp.t[2] = (long)(((m0->m[2][0] * x + m0->m[2][1] * y + m0->m[2][2] * z) >>
                       12) + m0->t[2]);

    *m2 = tmp;
    return m2;
}

/* Long-vector form of ApplyMatrix: absent from PSY-Z. */
VECTOR* ApplyMatrixLV(MATRIX* m, VECTOR* v0, VECTOR* v1)
{
    long x = v0->vx, y = v0->vy, z = v0->vz;
    v1->vx = (m->m[0][0] * x + m->m[0][1] * y + m->m[0][2] * z) >> 12;
    v1->vy = (m->m[1][0] * x + m->m[1][1] * y + m->m[1][2] * z) >> 12;
    v1->vz = (m->m[2][0] * x + m->m[2][1] * y + m->m[2][2] * z) >> 12;
    return v1;
}

/* PC* host-file stubs moved to psyq_compat.c */

/* --------------------------------------------------------------------------
 * The 804 KB of PSX main RAM the game lays its heaps out in.
 *
 * A plain array rather than a heap block, because RESIDENT_BOTTOM is used as a
 * static initializer in libgv/resident.c -- the address has to be a link-time
 * constant. EXT_RAM_BSS_ATTR puts it in PSRAM, which is right for the biggest
 * single reservation in the port: internal RAM is what the thread stacks need,
 * and this block is only ever data, never code and never a stack.
 * ------------------------------------------------------------------------ */

#include "esp_attr.h"
#include "esp_memory_utils.h"

/* Is p somewhere game data can legitimately live: external RAM (the heaps,
 * the PSX RAM image) or internal DRAM statics? The windows differ per chip
 * (ESP32-S3: 0x3C000000 / 0x3FC80000, ESP32-P4: 0x48000000 / 0x4FF00000), so
 * ask the SoC layer rather than compare address bits. Used by the defensive
 * walks that must not follow a stale pointer into unmapped space. */
int mgs_ptr_in_ram(const void* p)
{
    return esp_ptr_external_ram(p) || esp_ptr_in_dram(p);
}

/* mgs_main_ram: port/esp32_arena.c (the PSX's RAM image, in the arena) */

/* Skeleton measurement switches, read by libdg/screen.c's DG_ApplyRots.
 * mgs_dbg_bindpose: force every joint angle to zero so the assembled pose is
 * a pure sum of the model's own offsets, checkable against the retail data.
 * mgs_dbg_skel:     how many skeletal objects still to dump. */
/* M1 answered: with the pose frozen, all sixteen joints landed exactly where
 * the retail data says, det was 4096 everywhere and every joint sat exactly
 * its own bone-length from its parent. The assembly chain is proven correct on
 * this board, so the deformation has to come from the ANGLES. M2 asks the same
 * three questions with the real animation running. */
int mgs_dbg_bindpose = 0;
int mgs_dbg_skel = 0;

/* Turntable angle, in the GTE's 4096-per-revolution units. Advanced once per
 * frame by libdg/display.c and read by libdg/screen.c when MGS_TURNTABLE is
 * defined; inert otherwise. */
int mgs_dbg_spin = 0;

/* How many level triggers have actually been crossed. Counted at the hit site
 * in libhzd/trap.c: the first version printed a local that nothing ever
 * incremented, so it reported zero all session and read as hard evidence that
 * the trigger system was dead. A statistic nobody increments is worse than no
 * statistic -- it invents a finding. */
int mgs_dbg_trap_hits = 0;

/* Somewhere for the codec's face group to live.
 *
 * The Colonel's calls draw from FACE.DAT, and the group the game asks for is
 * 417792 bytes -- measured on the board, and nearly three times what the
 * decompiled code's own comment suggests. GV_PACKET_MEMORY0 cannot find that,
 * so the allocation returned NULL, the loader read over a null pointer and the
 * parser dereferenced it: that crash is the whole reason the codec screen was
 * switched off and no conversation was ever seen.
 *
 * The PSX had no other pool to offer. This board does: 8 MB of PSRAM, of which
 * the game's own heaps use about 1.2. Half a megabyte reserved here is cheap,
 * and unlike a heap block it cannot fail at the worst moment. It is data the
 * renderer only reads, so PSRAM latency is the right trade.
 *
 * radiomes.c uses this as the fallback when the pool says no, and must not
 * hand it back to GV_FreeMemory -- freeing a static buffer would corrupt the
 * allocator's free list far away from here and long after. */
/* mgs_face_group, mgs_face_group_size: port/esp32_arena.c */

/* Who last blanked the screen. libdg/display.c prints it when DG_SwapFrame
 * takes its skip branch; the four sites that park DG_UnDrawFrameCount at
 * 0x7fff0000 stamp it. Guessing which one it was cost two flashes. */
const char *mgs_dbg_undraw_src = "(none)";

/* Where the sound task last got to.
 *
 * SOUND_INT spins and never yields, and its own printfs cannot say where it is
 * because the console drops them once the buffer fills. This is read and
 * printed by the vblank tick instead, whose one line per 3000 ticks does get
 * through -- a breadcrumb that survives a saturated console. */
const char *mgs_where = "(nada)";

#ifdef MGS_BOARD_XIAO
/* See port/mgs_printf.h for why this exists. Kept here rather than in a file
 * of its own because it must NOT have the printf macro applied to itself. */
#undef printf
#include <stdarg.h>
#include "driver/usb_serial_jtag.h"

int Mgs_Vprintf(const char* fmt, va_list ap) {
    /* One shared buffer, and that is deliberate: this is called from several
     * mts tasks, but they are cooperative and run one at a time on core 0, so
     * they cannot interleave inside it. A per-call stack buffer would be
     * 512 bytes of the mts stacks, which are the scarcest memory here. */
    static char line[512];
    int n = vsnprintf(line, sizeof line, fmt, ap);
    if (n <= 0) return n;
    if (n > (int)sizeof line - 1) n = (int)sizeof line - 1;
    /* Zero timeout: write what fits, drop the rest, never wait. */
    usb_serial_jtag_write_bytes(line, n, 0);
    return n;
}

int Mgs_Printf(const char* fmt, ...) {
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = Mgs_Vprintf(fmt, ap);
    va_end(ap);
    return n;
}
#elif defined(ESP_PLATFORM)
/* The other boards keep stdio (a terminal is attached during bring-up and
 * nothing may be dropped), wrapped so the tick knows when a thread is inside
 * the stdio lock -- see port/mgs_printf.h. Atomic: the tick preempts the
 * game threads on the same core. */
#undef printf
#include <stdarg.h>
#include <stdio.h>
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
volatile int mgs_in_printf;
extern int Mgs_IsTickTask(void); /* esp32_vblank.c */
#include "freertos/queue.h"
#include "freertos/idf_additions.h"
#include "esp_heap_caps.h"
static QueueHandle_t log_queue;
static TaskHandle_t log_task_handle;
#include "mgs_snapshot.h"
void Mgs_PrintfSnapshotSetup(void) {
    Mgs_SnapshotPreserve(&log_queue, sizeof log_queue);
    Mgs_SnapshotPreserve(&log_task_handle, sizeof log_task_handle);
}
void Mgs_PrintfAfterRestore(void) {
    extern volatile int mgs_in_file; /* platform_headless.c */
    mgs_in_printf = 0;
    mgs_in_file = 0;
}
static volatile int log_quit;
/* Runs on while a save state is loaded, when this file's statics are another
 * start's for a while: the queue is its argument, the line on its stack. */
static void log_task(void* arg) {
    QueueHandle_t const queue = (QueueHandle_t)arg;
    char line[512];
    for (;;) {
        if (xQueueReceive(queue, line, portMAX_DELAY) == pdTRUE) {
            if (log_quit) {
                vTaskSuspend(NULL); /* the shutdown deletes it from here */
            }
            fputs(line, stdout);
        }
    }
}
/* at the start, before the tick and the game's threads: the queue and its task */
void Mgs_LogStart(void) {
    if (log_queue) {
        return;
    }
    log_queue = xQueueCreate(64, 512); /* (a line each: a report's 20 fit) */
    if (log_queue && xTaskCreatePinnedToCoreWithCaps(log_task, "mgs_log", 4096, log_queue, 1, &log_task_handle, 1,
                                                     MALLOC_CAP_SPIRAM) != pdPASS) {
        vQueueDelete(log_queue);
        log_queue = NULL;
        log_task_handle = NULL;
    }
}
/* at cart shutdown (nothing prints through the queue any more): park the
 * logger, delete it with its memory, drop the queue */
void Mgs_LogShutdown(void) {
    if (!log_queue) {
        return;
    }
    if (log_task_handle) {
        static const char nudge[512] = "";
        int waited = 0;
        log_quit = 1;
        /* (over the rasterizer: its line goes out now) */
        vTaskPrioritySet(log_task_handle, 7);
        xQueueSend(log_queue, nudge, pdMS_TO_TICKS(50));
        while (eTaskGetState(log_task_handle) != eSuspended && waited < 1000) {
            vTaskDelay(pdMS_TO_TICKS(5));
            waited += 5;
        }
        if (eTaskGetState(log_task_handle) == eSuspended) {
            vTaskDeleteWithCaps(log_task_handle);
            log_task_handle = NULL;
        } else {
            printf("[log] logger task never parked; leaked\n");
        }
        log_quit = 0;
    }
    if (!log_task_handle) {
        vQueueDelete(log_queue);
        log_queue = NULL;
    }
}

/* Does this task hold stdout's (or stderr's) stream lock right now? The
 * counter above covers prints that go through this file; this covers the
 * rest, straight from the lock itself (ESP-IDF stores the FreeRTOS mutex
 * handle in the FILE's _lock field, created lazily on first use). */
int Mgs_TaskInStdio(void* task) {
    FILE* streams[2] = { stdout, stderr };
    int i;
    for (i = 0; i < 2; i++) {
        SemaphoreHandle_t h = (SemaphoreHandle_t)streams[i]->lock; /* picolibc: struct __file.lock */
        if (h && xSemaphoreGetMutexHolder(h) == (TaskHandle_t)task) {
            return 1;
        }
    }
    return 0;
}

int Mgs_Vprintf(const char* fmt, va_list ap) {
    int n;
    if (Mgs_IsTickTask()) {
        /* The tick preempts the game threads and may have stopped one inside
         * stdio's lock (ChangeThFromISR suspends a thread where it stands).
         * Taking that lock here would then wait for a thread only the tick
         * can wake: a deadlock seen twice as "tick stalled in 'dump'". The
         * ROM printf writes straight to the console with no lock. Only the
         * tick uses this buffer, so no two callers can overlap in it. */
        static char line[512];
        n = vsnprintf(line, sizeof line, fmt, ap);
        if (n > 0) {
            /* Not straight to the console either: the ROM printf feeds the
             * UART a byte at a time and a 250-character report held the
             * tick -- and so the audio mixer below it -- for 20 ms; the DAC
             * ran dry and replayed its last buffer. Hand the line to a
             * low-priority logger task instead; drop it if that is behind.
             * (In an emulator-SDK core the ROM's is the firmware's printf,
             * with stdio's lock: suspended in there, by the menu's pause, the
             * tick would keep it.) */
            if (log_queue) {
                xQueueSend(log_queue, line, 0);
            }
        }
        return n;
    }
#ifdef EMU_SDK_CORE_BUILD
    /* The game's threads, too: the console goes out on a UART as well, 87 us a
     * character, and the report every 120 frames held the game's thread for
     * some 80 ms. Behind by 64 lines (at the start), they wait a little. */
    if (log_queue) {
        char line[512];
        n = vsnprintf(line, sizeof line, fmt, ap);
        if (n > 0) {
            /* (the mixer and the rasterizer do not wait: a line is lost) */
            int tries = uxTaskPriorityGet(NULL) == 5 ? 50 : 1;
            while (tries-- > 0) {
                /* (counted, for as long as it takes: not to be stopped with the
                 * queue half done; the tick delivers nothing meanwhile) */
                int sent;
                __atomic_fetch_add(&mgs_in_printf, 1, __ATOMIC_RELAXED);
                sent = xQueueSend(log_queue, line, 0) == pdTRUE;
                __atomic_fetch_sub(&mgs_in_printf, 1, __ATOMIC_RELAXED);
                if (sent) {
                    break;
                }
                if (tries > 0) {
                    vTaskDelay(1);
                }
            }
        }
        return n;
    }
#endif
    __atomic_fetch_add(&mgs_in_printf, 1, __ATOMIC_RELAXED);
    n = vprintf(fmt, ap);
    __atomic_fetch_sub(&mgs_in_printf, 1, __ATOMIC_RELAXED);
    return n;
}

int Mgs_Printf(const char* fmt, ...) {
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = Mgs_Vprintf(fmt, ap);
    va_end(ap);
    return n;
}
#endif
