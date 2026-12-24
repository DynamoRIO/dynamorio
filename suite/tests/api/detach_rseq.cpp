/* **********************************************************
 * Copyright (c) 2026 Google, Inc.  All rights reserved.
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

/* Regression test for i#8403: attaching and detaching static DynamoRIO +
 * drmemtrace (with drbbdup) while threads execute a restartable sequence (rseq)
 * loop with a live unwritten scratch register and a segment-relative commit store.
 */

/* XXX: We undef this b/c it's easier than getting rid of from CMake with the
 * global cflags config where all the other tests want this set.
 */
#undef DR_REG_ENUM_COMPATIBILITY

#ifndef _GNU_SOURCE
#    define _GNU_SOURCE
#endif

#include <errno.h>
#include <ftw.h>
#include <linux/rseq.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <unistd.h>

#if defined(__GLIBC__) && (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 35))
#    include <sys/rseq.h>
#    define GLIBC_RSEQ 1
#endif

#include "configure.h"
#include "dr_api.h"
#include "drmemtrace/drmemtrace.h"
#include "tools.h"
#include "../../core/unix/include/syscall.h"

#ifndef LINUX
#    error Only Linux is supported.
#endif
#if !defined(X86) || !defined(X64)
#    error Only x86_64 is supported.
#endif

#ifndef RSEQ_SIG
#    define RSEQ_SIG 0x53053053
#endif

#define EXPANDSTR(x) #x
#define STRINGIFY(x) EXPANDSTR(x)

#define CHECK(cond)                                                                    \
    do {                                                                               \
        if (!(cond)) {                                                                 \
            fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            abort();                                                                   \
        }                                                                              \
    } while (0)

static __thread volatile struct rseq rseq_tls __attribute__((aligned(64)));

struct tls_block {
    uint32_t pad0;
    uint64_t tcmalloc_slabs;
    uint64_t test_word;
};

static __thread struct tls_block my_tls __attribute__((aligned(64)));

static volatile int stop_flag = 0;
static volatile int workers_ready = 0;
static volatile uint64_t bad_rax_val = 0;
static volatile uint64_t expected_rax_val = 0;
static volatile int iter_num = 0;
static volatile uint64_t bad_rseq_cs_val = 0;
static volatile int check_rseq_cs_phase = 0;
static volatile int workers_checked_rseq_cs = 0;

extern "C" {
extern char rseq_cs_detach_test[];
extern char rseq_test_loop_top[];
extern char rseq_test_setup[];
extern char rseq_test_start[];
extern char rseq_test_commit[];
extern char rseq_test_end[];
extern char rseq_test_abort[];
}

static volatile struct rseq *
get_my_rseq(void)
{
#ifdef GLIBC_RSEQ
    if (__rseq_size > 0) {
        return reinterpret_cast<volatile struct rseq *>(
            reinterpret_cast<char *>(__builtin_thread_pointer()) + __rseq_offset);
    }
#endif
    return &rseq_tls;
}

static bool
register_rseq_for_thread(int64_t *rseq_off_out)
{
    uintptr_t fs_base = reinterpret_cast<uintptr_t>(__builtin_thread_pointer());
#ifdef GLIBC_RSEQ
    if (__rseq_size > 0) {
        *rseq_off_out = static_cast<int64_t>(__rseq_offset);
        return true;
    }
#endif
    int rc = syscall(SYS_rseq, const_cast<struct rseq *>(&rseq_tls), sizeof(rseq_tls), 0,
                     RSEQ_SIG);
    if (rc != 0) {
        if (errno == ENOSYS || errno == EPERM)
            return false;
        fprintf(stderr, "SYS_rseq failed: errno=%d\n", errno);
        exit(2);
    }
    *rseq_off_out = static_cast<int64_t>(
        reinterpret_cast<uintptr_t>(const_cast<struct rseq *>(&rseq_tls)) - fs_base);
    return true;
}

__attribute__((noinline)) static void
run_rseq_loop(int64_t slabs_off, int64_t rseq_off, int64_t test_off)
{
    uint64_t rdx_val = 0x8000000000000000ULL;
    uint64_t r14_val = 0x8000123456788000ULL;
    expected_rax_val = static_cast<uint64_t>(slabs_off);

    register int64_t reg_rax __asm__("rax") = slabs_off;
    register int64_t reg_rsi __asm__("rsi") = rseq_off;
    register uint64_t reg_rdx __asm__("rdx") = rdx_val;
    register uint64_t reg_r14 __asm__("r14") = r14_val;
    register uint64_t reg_r12 __asm__("r12") = 0;
    register int64_t reg_r13 __asm__("r13") = slabs_off;
    register int64_t reg_r9 __asm__("r9") = test_off;

    __asm__ __volatile__(
        /* clang-format off */
        // Register the rseq_cs descriptor in the standard ELF sections.
        ".pushsection __rseq_cs, \"aw\"\n\t"
        ".balign 32\n\t"
        ".globl rseq_cs_detach_test\n\t"
        "rseq_cs_detach_test:\n\t"
        ".long 0, 0\n\t" // Version, flags.
        ".quad rseq_test_start, rseq_test_end - rseq_test_start, rseq_test_abort\n\t"
        ".popsection\n\t"
        ".pushsection __rseq_cs_ptr_array, \"aw\"\n\t"
        ".quad rseq_cs_detach_test\n\t"
        ".popsection\n\t"

        ".balign 16\n\t"
        ".globl rseq_test_loop_top\n\t"
        "rseq_test_loop_top:\n\t"
        // Verify %rax still holds slabs_off (matching %r13); trap at 9f if
        // detach/translation corrupted DR's rseq scratch register.
        "cmpq %%r13, %%rax\n\t"
        "jne 9f\n\t"
        "movq %%rdx, %%fs:(%%rax)\n\t"
        // Alternate bit 63 in %fs:(%r9) each iteration so the rseq region
        // exercises both the side-exit branch and the committing store.
        "addq $1, %%r12\n\t"
        "movq %%r12, %%rcx\n\t"
        "shlq $63, %%rcx\n\t"
        "movq %%rcx, %%fs:(%%r9)\n\t"
        "cmpq $500000, %%r12\n\t"
        "jae 8f\n\t"

        // Point this thread's struct rseq.rseq_cs (%fs:8(%rsi)) at our descriptor.
        ".globl rseq_test_setup\n\t"
        "rseq_test_setup:\n\t"
        "leaq rseq_cs_detach_test(%%rip), %%rbx\n\t"
        "movq %%rbx, %%fs:8(%%rsi)\n\t"

        // Restartable sequence: writes %rbx while leaving %rax live and
        // unwritten so mangle_rseq() selects %rax as its scratch register.
        ".globl rseq_test_start\n\t"
        "rseq_test_start:\n\t"
        "xorq %%rbx, %%rbx\n\t"
        // Segment-relative read + conditional side exit (taken when bit 63 == 0).
        "btq $0x3f, %%fs:(%%r9)\n\t"
        "jae rseq_test_end\n\t"
        // Committing store through %fs:(%rax) (uses %rax as base).
        ".globl rseq_test_commit\n\t"
        "rseq_test_commit:\n\t"
        "movl $1, %%ebx\n\t"
        "movq %%r14, %%fs:(%%rax)\n\t"

        // Post-commit: loop back for the next iteration.
        ".globl rseq_test_end\n\t"
        "rseq_test_end:\n\t"
        "testq %%rbx, %%rbx\n\t"
        "je rseq_test_loop_top\n\t"
        "jmp rseq_test_loop_top\n\t"

        // Abort handler preceded by RSEQ_SIG: re-arm rseq_cs and retry.
        ".long " STRINGIFY(RSEQ_SIG) "\n\t"
        ".globl rseq_test_abort\n\t"
        "rseq_test_abort:\n\t"
        "jmp rseq_test_setup\n\t"

        // Scratch-register corruption detected: record bad %rax and trap.
        "9:\n\t"
        "movq %%rax, %[bad_rax]\n\t"
        "ud2\n\t"

        // Loop exit: clear struct rseq.rseq_cs before returning.
        "8:\n\t"
        "movq $0, %%fs:8(%%rsi)\n\t"
        /* clang-format on */
        : "+r"(reg_rax), "+r"(reg_r12), [bad_rax] "=m"(bad_rax_val)
        : "r"(reg_rsi), "r"(reg_rdx), "r"(reg_r14), "r"(reg_r13), "r"(reg_r9)
        : "rbx", "rcx", "cc", "memory");
}

static void *
worker_fn(void *arg)
{
    (void)arg;
    uintptr_t fs_base = reinterpret_cast<uintptr_t>(__builtin_thread_pointer());
    int64_t rseq_off = 0;
    if (!register_rseq_for_thread(&rseq_off)) {
        __atomic_fetch_add(&workers_ready, 1, __ATOMIC_RELEASE);
        return nullptr;
    }
    int64_t slabs_off = static_cast<int64_t>(
        reinterpret_cast<uintptr_t>(&my_tls.tcmalloc_slabs) - fs_base);
    int64_t test_off =
        static_cast<int64_t>(reinterpret_cast<uintptr_t>(&my_tls.test_word) - fs_base);
    __atomic_fetch_add(&workers_ready, 1, __ATOMIC_RELEASE);
    int last_phase = 0;
    volatile struct rseq *my_rseq = get_my_rseq();
    while (!__atomic_load_n(&stop_flag, __ATOMIC_ACQUIRE)) {
        run_rseq_loop(slabs_off, rseq_off, test_off);
        int phase = __atomic_load_n(&check_rseq_cs_phase, __ATOMIC_ACQUIRE);
        if (phase != last_phase) {
            /* Verify rseq_cs was cleared (not left pointing at DR heap). */
            uint64_t rcs = my_rseq->rseq_cs;
            if (rcs != 0 && rcs != reinterpret_cast<uintptr_t>(rseq_cs_detach_test)) {
                bad_rseq_cs_val = rcs;
            }
            last_phase = phase;
            __atomic_fetch_add(&workers_checked_rseq_cs, 1, __ATOMIC_RELEASE);
        }
    }
    return nullptr;
}

static void
sig_handler(int sig, siginfo_t *si, void *uctx)
{
    ucontext_t *uc = reinterpret_cast<ucontext_t *>(uctx);
    fprintf(stderr,
            "CAUGHT SIG=%d si_addr=%p si_code=%d tid=%ld at iter=%d rip=0x%llx "
            "rax=0x%llx (bad_rax=0x%lx expected=0x%lx) rbx=0x%llx rcx=0x%llx "
            "efl=0x%llx rseq_cs=0x%llx\n",
            sig, si->si_addr, si->si_code, static_cast<long>(syscall(SYS_gettid)),
            iter_num, static_cast<unsigned long long>(uc->uc_mcontext.gregs[REG_RIP]),
            static_cast<unsigned long long>(uc->uc_mcontext.gregs[REG_RAX]),
            static_cast<unsigned long>(bad_rax_val),
            static_cast<unsigned long>(expected_rax_val),
            static_cast<unsigned long long>(uc->uc_mcontext.gregs[REG_RBX]),
            static_cast<unsigned long long>(uc->uc_mcontext.gregs[REG_RCX]),
            static_cast<unsigned long long>(uc->uc_mcontext.gregs[REG_EFL]),
            static_cast<unsigned long long>(get_my_rseq()->rseq_cs));
    _exit(99);
}

static void
itimer_cb(void *drcontext, dr_mcontext_t *mc)
{
    void *tag;
    (void)dr_where_am_i(drcontext, mc->pc, &tag);
}

extern "C" DR_EXPORT void
dr_client_main(client_id_t id, int argc, const char *argv[])
{
    dynamorio::drmemtrace::drmemtrace_client_main(id, argc, argv);
    dr_track_where_am_i();
    dr_set_itimer(ITIMER_VIRTUAL, 10, itimer_cb);
}

static int
unlink_cb(const char *fpath, const struct stat *sb, int typeflag, struct FTW *ftwbuf)
{
    (void)sb;
    (void)typeflag;
    (void)ftwbuf;
    return remove(fpath);
}

int
main(void)
{
    int64_t main_rseq_off = 0;
    if (!register_rseq_for_thread(&main_rseq_off)) {
        print("All done\n");
        return 0;
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = sig_handler;
    sa.sa_flags = SA_SIGINFO;
    CHECK(sigaction(SIGILL, &sa, nullptr) == 0);
    CHECK(sigaction(SIGSEGV, &sa, nullptr) == 0);

    char outdir[] = "/tmp/detach_rseq_XXXXXX";
    CHECK(mkdtemp(outdir) != nullptr);

    char opts[1536];
    snprintf(opts, sizeof(opts),
             "-disable_traces -satisfy_w_xor_x -no_reachable_client "
             "-no_enable_reset -max_bb_instrs 125 "
             "-shared_bb_ibt_tables -shared_ibt_table_bb_init 14 -stderr_mask 0xc "
             "-client_lib '#;;-offline -outdir %s -raw_compress none "
             "-no_split_windows'",
             outdir);
    CHECK(setenv("DYNAMORIO_OPTIONS", opts, 1) == 0);

    constexpr int kNumWorkers = 8;
    pthread_t th[kNumWorkers];
    for (int i = 0; i < kNumWorkers; i++) {
        CHECK(pthread_create(&th[i], nullptr, worker_fn, nullptr) == 0);
    }
    while (__atomic_load_n(&workers_ready, __ATOMIC_ACQUIRE) < kNumWorkers) {
        usleep(1000);
    }

    app_pc prepop_tags[] = {
        reinterpret_cast<app_pc>(rseq_test_loop_top),
        reinterpret_cast<app_pc>(rseq_test_setup),
        reinterpret_cast<app_pc>(rseq_test_start),
        reinterpret_cast<app_pc>(rseq_test_commit),
        reinterpret_cast<app_pc>(rseq_test_end),
        reinterpret_cast<app_pc>(rseq_test_abort),
    };

    for (int i = 0; i < 20; i++) {
        iter_num = i;
        int rc = dr_app_setup();
        CHECK(rc == 0);
        bool ok = dr_prepopulate_cache(prepop_tags,
                                       sizeof(prepop_tags) / sizeof(prepop_tags[0]));
        CHECK(ok);
        dr_app_start();
        usleep(20000);
        dr_app_stop_and_cleanup();
        __atomic_store_n(&workers_checked_rseq_cs, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&check_rseq_cs_phase, i + 1, __ATOMIC_RELEASE);
        while (__atomic_load_n(&workers_checked_rseq_cs, __ATOMIC_ACQUIRE) <
               kNumWorkers) {
            usleep(1000);
        }
        CHECK(bad_rseq_cs_val == 0);
    }

    __atomic_store_n(&stop_flag, 1, __ATOMIC_RELEASE);
    for (int i = 0; i < kNumWorkers; i++) {
        pthread_join(th[i], nullptr);
    }

    nftw(outdir, unlink_cb, 64, FTW_DEPTH | FTW_PHYS);
    print("All done\n");
    return 0;
}
