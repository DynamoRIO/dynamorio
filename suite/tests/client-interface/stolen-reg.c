/* **********************************************************
 * Copyright (c) 2020-2021 Google, Inc.  All rights reserved.
 * **********************************************************/

/*
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *
 * * Redistributions of source code must retain the above copyright notice,
 *   this list of conditions and the following disclaimer.
 *
 * * Redistributions in binary form must reproduce the above copyright notice,
 *   this list of conditions and the following disclaimer in the documentation
 *   and/or other materials provided with the distribution.
 *
 * * Neither the name of Google, Inc. nor the names of its contributors may be
 *   used to endorse or promote products derived from this software without
 *   specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED. IN NO EVENT SHALL VMWARE, INC. OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
 * SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
 * CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH
 * DAMAGE.
 */

/*
 * API regression test for stolen register translation.
 */

#include "tools.h"
#include "thread.h"
#include <stdatomic.h>
#include <stdio.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h> /* uintptr_t */
#include <ucontext.h>

#define STOLEN_REG_SENTINEL 42

/* RISC-V ADDI instruction can only move up to 12-bit sign-extended immediate values into
 * a register. To simplify things, we set the bad value to 0x123. */
#define BAD_VALUE 0x123

/* We assume a single thread when these are used. */
static SIGJMP_BUF mark;
static int sigsegv_count;

static atomic_bool thread_finished;
static atomic_bool ready_for_thread;

static uintptr_t
get_stolen_reg_val(void)
{
    uintptr_t val = 0;
#if defined(AARCH64)
    __asm__ __volatile__("str x28, %0\n\t" : "=m"(val) : :);
#elif defined(ARM)
    __asm__ __volatile__("str r10, %0\n\t" : "=m"(val) : :);
#elif defined(RISCV64)
    __asm__ __volatile__("mv %0, s11\n\t" : "=r"(val) : :);
#else
#    error Unsupported arch
#endif
    return val;
}

/* This can't be a regular function since the stolen reg is callee-saved. */
#if defined(AARCH64)
#    define SET_STOLEN_REG_TO_SENTINEL() \
        __asm__ __volatile__("mov x28, #" STRINGIFY(STOLEN_REG_SENTINEL) : : : "x28")
#elif defined(ARM)
#    define SET_STOLEN_REG_TO_SENTINEL() \
        __asm__ __volatile__("mov r10, #" STRINGIFY(STOLEN_REG_SENTINEL) : : : "r10")
#elif defined(RISCV64)
#    define SET_STOLEN_REG_TO_SENTINEL() \
        __asm__ __volatile__("li s11, " STRINGIFY(STOLEN_REG_SENTINEL) : : : "s11")
#else
#    error Unsupported arch
#endif

static void
signal_handler(int sig, siginfo_t *siginfo, ucontext_t *ucxt)
{
    if (sig != SIGSEGV)
        return;
    print("Got SIGSEGV\n");
    uintptr_t val = get_stolen_reg_val();
    if (val != STOLEN_REG_SENTINEL) {
        print("ERROR: Stolen register %d not preserved on handler entry: %d\n",
              STOLEN_REG_SENTINEL, val);
    }
    sigcontext_t *sc = SIGCXT_FROM_UCXT(ucxt);
    if (sc->IF_ARM_ELSE(SC_R10, IF_AARCH64_ELSE(SC_R28, SC_S11)) != STOLEN_REG_SENTINEL) {
        print("ERROR: Stolen register %d not preserved in signal context: %d\n",
              STOLEN_REG_SENTINEL,
              sc->IF_ARM_ELSE(SC_R10, IF_AARCH64_ELSE(SC_R28, SC_S11)));
    }
    if (sigsegv_count == 0) {
        /* Allow re-execution to no longer fault. */
#if defined(AARCHXX)
        sc->SC_R0 = sc->SC_XSP;
#elif defined(RISCV64)
        sc->SC_A0 = sc->SC_XSP;
#else
#    error Unsupported arch
#endif
    } else {
        SIGLONGJMP(mark, 1);
    }
}

static uintptr_t
cause_sigsegv(void)
{
    uintptr_t val = 0;
    /* Generate SIGSEGV with a sentinel in the stolen reg.
     * This precise instruction sequence is matched by the stolen-reg.dll.c client.
     */
#if defined(AARCH64)
    __asm__ __volatile__("mov x28, #" STRINGIFY(STOLEN_REG_SENTINEL) "\n\t"
                                                                     "mov x0, #0\n\t"
                                                                     "ldr x1, [x0]\n\t"
                                                                     "str x28, %0\n\t"
                         : "=m"(val)
                         :
                         : "x0", "x1", "x28");
#elif defined(ARM)
    __asm__ __volatile__("mov r10, #" STRINGIFY(STOLEN_REG_SENTINEL) "\n\t"
                                                                     "mov r0, #0\n\t"
                                                                     "ldr r1, [r0]\n\t"
                                                                     "str r10, %0\n\t"
                         : "=m"(val)
                         :
                         : "r0", "r1", "r10");
#elif defined(RISCV64)
    __asm__ __volatile__("li s11, " STRINGIFY(STOLEN_REG_SENTINEL) "\n\t"
                                                                   "li a0, 0\n\t"
                                                                   "ld a1, (a0)\n\t"
                                                                   "mv %0, s11\n\t"
                         : "=r"(val)
                         :
                         : "a0", "a1", "s11");
#else
#    error Unsupported arch
#endif
    return val;
}

#ifdef AARCH64
/* The stolen register mangling can optimise some move instructions into a direct load
 * from/store to TLS. Test these instructions work correctly.
 */
static bool
test_optimised_moves(void)
{
#    define CHECK_INSTR(instr, readback, expected)                                \
        do {                                                                      \
            uint64_t result;                                                      \
            __asm__ __volatile__("movn x28, #0\n\t" instr "\n\t" readback         \
                                 : [result] "=r"(result)                          \
                                 : [input] "r"(input)                             \
                                 : "x28");                                        \
            if (result != (expected)) {                                           \
                print("ERROR: Incorrect stolen register result for %s\n", instr); \
                return false;                                                     \
            }                                                                     \
        } while (0)

    const uint64_t input = 0x123456789abcdef0ULL;
    const uint64_t input32 = input & 0xffffffff;

    /* Move x28 to result register without using a mov instruction to avoid using
     * optimised instructions for the readback.
     */
#    define READBACK_FROM_X28 "add %x[result], x28, #0"

    /* "mov" is an alias of other instructions (mostly "orr" for scalar instructions).
     * We use the underlying instruction so we can be explicit about which encodings to
     * use and so we can try operands in different positions.
     */

    /* mov x28, input */
    CHECK_INSTR("orr x28, xzr, %[input]", READBACK_FROM_X28, input);
    CHECK_INSTR("orr x28, %[input], xzr", READBACK_FROM_X28, input);

    /* mov w28, input */
    CHECK_INSTR("orr w28, wzr, %w[input]", READBACK_FROM_X28, input32);
    CHECK_INSTR("orr w28, %w[input], wzr", READBACK_FROM_X28, input32);

    /* mov result, x28 */
    CHECK_INSTR("orr %[result], xzr, x28", "", UINT64_MAX);
    CHECK_INSTR("orr %[result], x28, xzr", "", UINT64_MAX);

    /* mov result, w28 */
    CHECK_INSTR("orr %w[result], wzr, w28", "", UINT32_MAX);
    CHECK_INSTR("orr %w[result], w28, wzr", "", UINT32_MAX);

    /* mov x28, x28 */
    CHECK_INSTR("orr x28, xzr, x28", READBACK_FROM_X28, UINT64_MAX);
    CHECK_INSTR("orr x28, x28, xzr", READBACK_FROM_X28, UINT64_MAX);

    /* mov w28, w28 */
    CHECK_INSTR("orr w28, wzr, w28", READBACK_FROM_X28, UINT32_MAX);
    CHECK_INSTR("orr w28, w28, wzr", READBACK_FROM_X28, UINT32_MAX);

    /* mov x28, #0 */
    CHECK_INSTR("orr x28, xzr, xzr", READBACK_FROM_X28, 0);
    CHECK_INSTR("movz x28, #0", READBACK_FROM_X28, 0);

    /* mov w28, #0 */
    CHECK_INSTR("orr w28, wzr, wzr", READBACK_FROM_X28, 0);
    CHECK_INSTR("movz w28, #0", READBACK_FROM_X28, 0);

    /* Make sure the optimiser only detects reg -> reg moves with a zero shift. */
    CHECK_INSTR("orr x28, xzr, %[input], lsl #1", READBACK_FROM_X28, input << 1);
    CHECK_INSTR("orr w28, wzr, %w[input], lsl #1", READBACK_FROM_X28,
                (input << 1) & 0xffffffff);

#    undef CHECK_INSTR
#    undef READBACK_FROM_X28
    return true;
}
#endif

THREAD_FUNC_RETURN_TYPE
thread_func(void *arg)
{
    while (!atomic_load_explicit(&ready_for_thread, memory_order_acquire)) {
        /* We can't use cond var helpers b/c the main thread can't make calls.
         * Thus we just spin for simplicity, but we use release-acquire ordering
         * to ensure no load-store reordering.
         */
    }
    /* The stolen-reg.dll.c client looks for this exact sequence of instructions. */
#if defined(AARCH64)
    __asm__ __volatile__("mov x28, #" STRINGIFY(STOLEN_REG_SENTINEL) "\n\t"
                                                                     "nop\n\t"
                                                                     "nop\n\t"
                         :
                         :
                         : "x28");
#elif defined(ARM)
    __asm__ __volatile__("mov r10, #" STRINGIFY(STOLEN_REG_SENTINEL) "\n\t"
                                                                     "nop\n\t"
                                                                     "nop\n\t"
                         :
                         :
                         : "r10");
#elif defined(RISCV64)
    __asm__ __volatile__("li s11, " STRINGIFY(STOLEN_REG_SENTINEL) "\n\t"
                                                                   "nop\n\t"
                                                                   "nop\n\t"
                         :
                         :
                         : "s11");
#else
#    error Unsupported arch
#endif
    atomic_store_explicit(&thread_finished, true, memory_order_release);
    return THREAD_FUNC_RETURN_ZERO;
}

int
main(int argc, char **argv)
{
#ifdef AARCH64
    if (!test_optimised_moves())
        return 1;
#endif
    intercept_signal(SIGSEGV, signal_handler, false);

    /* First, raise SIGSEGV and continue at the same context. */
    uintptr_t val = cause_sigsegv();
    if (val != STOLEN_REG_SENTINEL) {
        print("ERROR: Stolen register %d not preserved past handler: %d\n",
              STOLEN_REG_SENTINEL, val);
    }
    /* Now, raise SIGSEGV and longjmp from the handler. */
    ++sigsegv_count;
    /* We assume the stolen register doesn't change between our inlined asm and
     * later C code.  If necessary we could put the whole thing in asm but that
     * does not seem needed.
     */
    SET_STOLEN_REG_TO_SENTINEL();
    if (SIGSETJMP(mark) == 0) {
        cause_sigsegv();
    }
    val = get_stolen_reg_val();
    if (val != STOLEN_REG_SENTINEL) {
        print("ERROR: Stolen register %d not preserved past longjmp: %d\n",
              STOLEN_REG_SENTINEL, val);
    }

    /* Now test synchall from another thread (the initiating thread does not
     * hit the i#4495 issue).
     */
    thread_t thread = create_thread(thread_func, NULL);
    /* The stolen-reg.dll.c client looks for this exact sequence of instructions. */
#if defined(AARCH64)
    __asm__ __volatile__("mov x28, #" STRINGIFY(STOLEN_REG_SENTINEL) "\n\t"
                                                                     "mov x0, #0\n\t"
                                                                     "nop\n\t"
                         :
                         :
                         : "x0", "x28");
#elif defined(ARM)
    __asm__ __volatile__("mov r10, #" STRINGIFY(STOLEN_REG_SENTINEL) "\n\t"
                                                                     "mov r0, #0\n\t"
                                                                     "nop\n\t"
                         :
                         :
                         : "r0", "r10");
#elif defined(RISCV64)
    __asm__ __volatile__("li s11, " STRINGIFY(STOLEN_REG_SENTINEL) "\n\t"
                                                                   "li a0, 0\n\t"
                                                                   "nop\n\t"
                         :
                         :
                         : "a0", "s11");

#else
#    error Unsupported arch
#endif
    /* Avoid making calls or anything that might save+restore the stolen reg between
     * the asm and this loop; else we risk test failure (i#4671). Thus we
     * use atomics for inlined release-acquire to ensure no load-store reordering.
     */
    atomic_store_explicit(&ready_for_thread, true, memory_order_release);
    while (!atomic_load_explicit(&thread_finished, memory_order_acquire)) {
        /* We need to ensure we're *translated* which won't always happen if we're sitting
         * at a syscall.  So we deliberately spin.
         */
    }

    join_thread(thread);

    /* TODO i#3544: Add synchall support to RISC-V. */
#ifndef RISCV64
    val = get_stolen_reg_val();
    if (val != STOLEN_REG_SENTINEL) {
        print("ERROR: Stolen register %d not preserved past synchall: %d\n",
              STOLEN_REG_SENTINEL, val);
    }
#endif

    // Checking for this sequence in stolen-reg.dll.c
#if defined(AARCH64)
    __asm__ __volatile__("mov x28, #" STRINGIFY(BAD_VALUE) : : : "x28");
#elif defined(ARM)
    __asm__ __volatile__("movw r10, #" STRINGIFY(BAD_VALUE) : : : "r10");
#elif defined(RISCV64)
    __asm__ __volatile__("li s11, " STRINGIFY(BAD_VALUE) : : : "s11");
#else
#    error Unsupported arch
#endif

    print("Done\n");
}
