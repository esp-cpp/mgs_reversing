/* A thread's registers, noted and taken up again (mgs_snapshot.h). On RISC-V by
 * a setjmp and longjmp of the port's own, whose layout a save state can hold; gp
 * and tp are the firmware's and the task's, and stay. On Xtensa by the C
 * library's. */
#include <stddef.h>
#include "mgs_snapshot.h"

#if defined(__riscv) && defined(__riscv_float_abi_single)
_Static_assert(offsetof(MgsContext, sp) == 4 && offsetof(MgsContext, s) == 8 && offsetof(MgsContext, fs) == 56 &&
                   offsetof(MgsContext, fcsr) == 104,
               "the offsets below");

__attribute__((naked, noinline)) int Mgs_ContextSave(MgsContext* c) {
    __asm__(
        "sw ra, 0(a0)\n"
        "sw sp, 4(a0)\n"
        "sw s0, 8(a0)\n"
        "sw s1, 12(a0)\n"
        "sw s2, 16(a0)\n"
        "sw s3, 20(a0)\n"
        "sw s4, 24(a0)\n"
        "sw s5, 28(a0)\n"
        "sw s6, 32(a0)\n"
        "sw s7, 36(a0)\n"
        "sw s8, 40(a0)\n"
        "sw s9, 44(a0)\n"
        "sw s10, 48(a0)\n"
        "sw s11, 52(a0)\n"
        "fsw fs0, 56(a0)\n"
        "fsw fs1, 60(a0)\n"
        "fsw fs2, 64(a0)\n"
        "fsw fs3, 68(a0)\n"
        "fsw fs4, 72(a0)\n"
        "fsw fs5, 76(a0)\n"
        "fsw fs6, 80(a0)\n"
        "fsw fs7, 84(a0)\n"
        "fsw fs8, 88(a0)\n"
        "fsw fs9, 92(a0)\n"
        "fsw fs10, 96(a0)\n"
        "fsw fs11, 100(a0)\n"
        "frcsr t0\n"
        "sw t0, 104(a0)\n"
        "li a0, 0\n"
        "ret\n");
}

__attribute__((naked, noinline)) void Mgs_ContextGo(const MgsContext* c) {
    __asm__(
        "lw t0, 104(a0)\n"
        "fscsr t0\n"
        "lw ra, 0(a0)\n"
        "lw sp, 4(a0)\n"
        "lw s0, 8(a0)\n"
        "lw s1, 12(a0)\n"
        "lw s2, 16(a0)\n"
        "lw s3, 20(a0)\n"
        "lw s4, 24(a0)\n"
        "lw s5, 28(a0)\n"
        "lw s6, 32(a0)\n"
        "lw s7, 36(a0)\n"
        "lw s8, 40(a0)\n"
        "lw s9, 44(a0)\n"
        "lw s10, 48(a0)\n"
        "lw s11, 52(a0)\n"
        "flw fs0, 56(a0)\n"
        "flw fs1, 60(a0)\n"
        "flw fs2, 64(a0)\n"
        "flw fs3, 68(a0)\n"
        "flw fs4, 72(a0)\n"
        "flw fs5, 76(a0)\n"
        "flw fs6, 80(a0)\n"
        "flw fs7, 84(a0)\n"
        "flw fs8, 88(a0)\n"
        "flw fs9, 92(a0)\n"
        "flw fs10, 96(a0)\n"
        "flw fs11, 100(a0)\n"
        "li a0, 1\n"
        "ret\n");
}

__attribute__((naked, noinline)) void Mgs_ContextCall(void (*fn)(void*), void* arg, void* sp) {
    __asm__(
        "andi sp, a2, -16\n"
        "mv t0, a0\n"
        "mv a0, a1\n"
        "li ra, 0\n"
        "li s0, 0\n"
        "jr t0\n");
}
#elif defined(__XTENSA__)
/* (the C library's; an emulator-SDK core's is the SDK's own, which no interrupt
 * can disturb) */
void Mgs_Longjmp(const unsigned* regs, int value) __asm__("longjmp") __attribute__((noreturn));

__attribute__((noinline)) void Mgs_ContextGo(const MgsContext* c) { Mgs_Longjmp(c->regs, 1); }

__attribute__((noinline)) void Mgs_ContextCall(void (*fn)(void*), void* arg, void* sp) {
    register void* first __asm__("a10") = arg;
    /* (movsp: this function's caller's registers, saved below the stack pointer,
     * come along) */
    __asm__ volatile("movsp a1, %0\n\tcallx8 %1" : : "a"((uintptr_t)sp & ~(uintptr_t)15), "a"(fn), "a"(first) : "memory");
    __builtin_unreachable();
}
#endif
