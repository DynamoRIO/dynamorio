/* **********************************************************
 * Copyright (c) 2026 DynamoRIO contributors. All rights reserved.
 * **********************************************************/

/*
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *
 * * Redistributions of source code must retain the above copyright notice,
 *   this list of conditions and the following disclaimer.
 * * Redistributions in binary form must reproduce the above copyright notice,
 *   this list of conditions and the following disclaimer in the documentation
 *   and/or other materials provided with the distribution.
 * * Neither the name of the copyright holder nor the names of its contributors
 *   may be used to endorse or promote products derived from this software
 *   without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
 * LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 * POSSIBILITY OF SUCH DAMAGE.
 */

#include "tools.h"

#include <asm/hwcap.h>
#include <pthread.h>
#include <sys/auxv.h>
#include <sys/syscall.h>
#include <time.h>

#define RVV_CONTEXT_MAGIC 0x53465457
#define RVV_NUM_REGS 32
#define RVV_VCSR_TEST_VALUE 5
#define QUEUED_WAIT_STEPS 5000

/* The libc ucontext exposes the fixed part of the Linux signal frame.
 * Some versions of the Linux headers lack definitions for the RVV record.
 */
struct context_header {
    uint32_t magic;
    uint32_t size;
};

struct rvv_context {
    unsigned long vstart;
    unsigned long vl;
    unsigned long vtype;
    unsigned long vcsr;
    unsigned long vlenb;
    unsigned char *datap;
} __attribute__((aligned(16)));

static size_t page_size_bytes;
static unsigned char *guard_page;
static unsigned long vlenb;
static volatile sig_atomic_t fault_count;
static volatile sig_atomic_t nested_count;
static unsigned char *altstack_base;
static size_t altstack_size;
static bool client_mode;
/* Updated by the client after its kernel-transfer checks finish. */
EXPORT volatile sig_atomic_t rvv_callback_stage;
/* A signal handler may redirect the kernel to an out-of-line register image. */
static unsigned char *queued_registers;
static bool queued_read_only_tail;
static int gate_ready;
static int gate_release;

/* The client looks up the instruction by its exported ELF symbol. */
extern void
rvv_signal_fault_pc(void);
extern void
rvv_queued_resume_pc(void);

static void
fail_signal(const char *message)
{
    ssize_t written = write(STDERR_FILENO, message, strlen(message));
    (void)written;
    _exit(1);
}

static bool
in_altstack(const void *address, size_t size)
{
    uintptr_t base = (uintptr_t)altstack_base;
    uintptr_t addr = (uintptr_t)address;
    return addr >= base && size <= altstack_size && addr - base <= altstack_size - size;
}

static void
read_rvv_context(ucontext_t *uc, struct rvv_context *vector)
{
    /* The first extension header occupies the final eight bytes of the FP union. */
    unsigned char *fp_end = (unsigned char *)(&uc->uc_mcontext.__fpregs + 1);
    struct context_header header;

    memcpy(&header, fp_end - sizeof(header), sizeof(header));
    if (header.magic != RVV_CONTEXT_MAGIC ||
        header.size != sizeof(header) + sizeof(*vector) + RVV_NUM_REGS * vlenb)
        fail_signal("Missing or invalid RVV signal record\n");

    /* The bytes past the fixed part include the RVV state and the next header. */
    if (altstack_base != NULL &&
        (!in_altstack(&header, sizeof(header)) || !in_altstack(uc, sizeof(*uc)) ||
         !in_altstack(fp_end, header.size)))
        fail_signal("RVV handler or signal frame outside the alternate stack\n");

    memcpy(vector, fp_end, sizeof(*vector));
    if (vector->datap != fp_end + sizeof(*vector))
        fail_signal("RVV payload does not belong to the delivered frame\n");
}

static void
handle_nested(int sig, siginfo_t *info, void *context)
{
    struct rvv_context vector;
    read_rvv_context((ucontext_t *)context, &vector);
    if (sig != SIGUSR2 || !in_altstack(&vector, sizeof(vector)))
        fail_signal("Nested signal escaped the alternate stack\n");
    ++nested_count;
}

static void
handle_fault(int sig, siginfo_t *info, void *context)
{
    ucontext_t *uc = (ucontext_t *)context;
    struct rvv_context vector;

    if (client_mode && rvv_callback_stage != 1)
        fail_signal("Missing immediate RVV delivery callback\n");
    if (fault_count != 0)
        fail_signal("Repeated RVV fault after sigreturn\n");
    fault_count = 1;

    if (sig != SIGSEGV || info->si_code != SEGV_ACCERR || info->si_addr != guard_page ||
        uc->uc_mcontext.__gregs[REG_PC] != (uintptr_t)rvv_signal_fault_pc)
        fail_signal("Unexpected RVV fault signal, address, or PC\n");

    read_rvv_context(uc, &vector);
    if (vector.vstart != 2 || vector.vl != 4 || vector.vtype != 0 ||
        vector.vcsr != RVV_VCSR_TEST_VALUE || vector.vlenb != vlenb)
        fail_signal("Incorrect RVV control state in signal frame\n");

    unsigned char *v8 = vector.datap + 8 * vlenb;
    unsigned char *v31 = vector.datap + 31 * vlenb;
    if (v8[0] != 11 || v8[1] != 22 || v31[0] != 0xf9 || v31[3] != 0xf9)
        fail_signal("Incorrect RVV register data in signal frame\n");
    if (v31[1] != (client_mode ? 0x6a : 0xf9))
        fail_signal("Incorrect RVV callback marker in signal frame\n");

    if (altstack_base != NULL) {
        size_t used = (unsigned char *)(vector.datap + RVV_NUM_REGS * vlenb) +
            sizeof(struct context_header) - (unsigned char *)info;
        uintptr_t top = (uintptr_t)altstack_base + altstack_size;
        uintptr_t expected = (top - ((used + 15) & ~(size_t)15)) & ~(uintptr_t)15;
        if ((uintptr_t)info != expected)
            fail_signal("Incorrect RVV frame placement on alternate stack\n");
    }
    if (altstack_base != NULL && (raise(SIGUSR2) != 0 || nested_count != 1))
        fail_signal("Missing nested signal on the alternate stack\n");

    /* Edit the saved lane and its backing memory so replaying it is observable. */
    v8[0] = 55;
    if (mprotect(guard_page, page_size_bytes, PROT_READ | PROT_WRITE) != 0)
        fail_signal("Unable to make RVV test page accessible\n");
    guard_page[-2] = 66;
    guard_page[-1] = 77;
    guard_page[0] = 33;
    guard_page[1] = 44;
}

/* Keep one copy of the exported assembly label. */
__attribute__((noinline)) static int
test_fault(void)
{
    const unsigned char expected[] = { 55, 22, 33, 44 };
    unsigned char output[sizeof(expected)] = { 0 };
    unsigned char v31[sizeof(expected)];
    unsigned long vstart;

    unsigned char *pages = mmap(NULL, 2 * page_size_bytes, PROT_READ | PROT_WRITE,
                                MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (pages == MAP_FAILED) {
        perror("mmap");
        return 1;
    }
    guard_page = pages + page_size_bytes;
    guard_page[-2] = 11;
    guard_page[-1] = 22;
    if (mprotect(guard_page, page_size_bytes, PROT_NONE) != 0) {
        perror("mprotect");
        return 1;
    }
    fault_count = 0;
    rvv_callback_stage = 0;

    __asm__ __volatile__(".option push\n\t"
                         ".option arch, +v\n\t"
                         "csrr t0, vlenb\n\t"
                         "sd t0, %[vlenb]\n\t"
                         "vsetivli zero, 4, e8, m1, tu, mu\n\t"
                         "csrwi vcsr, %[vcsr]\n\t"
                         "vmv.v.i v31, -7\n\t"
                         ".globl rvv_signal_fault_pc\n\t"
                         ".type rvv_signal_fault_pc, @function\n\t"
                         "rvv_signal_fault_pc:\n\t"
                         "vle8.v v8, (%[input])\n\t"
                         ".size rvv_signal_fault_pc, . - rvv_signal_fault_pc\n\t"
                         "csrr %[vstart], vstart\n\t"
                         "vse8.v v8, (%[output])\n\t"
                         "vse8.v v31, (%[v31])\n\t"
                         ".option pop"
                         : [vlenb] "=m"(vlenb), [vstart] "=&r"(vstart)
                         : [input] "r"(guard_page - 2), [output] "r"(output),
                           [v31] "r"(v31), [vcsr] "i"(RVV_VCSR_TEST_VALUE)
                         : "t0", "v8", "v31", "memory");

    munmap(pages, 2 * page_size_bytes);
    if (v31[2] != (client_mode ? 0x4d : 0xf9)) {
        print("Incorrect resumed v31 byte after RVV signal: 0x%x\n", v31[2]);
        return 1;
    }
    if (fault_count != 1 || memcmp(output, expected, sizeof(output)) != 0 ||
        vstart != 0) {
        print("Unexpected resumed RVV load: %u %u %u %u, vstart=%lu, faults=%d\n",
              output[0], output[1], output[2], output[3], vstart, fault_count);
        return 1;
    }
    return 0;
}

struct signal_target {
    pthread_t thread;
    long tid;
};

/* Return whether SIGUSR1 is still pending for this thread in the kernel. */
static int
signal_pending(const char *path)
{
    FILE *status = fopen(path, "r");
    if (status == NULL)
        return -1;

    char line[128];
    int pending = -1;
    unsigned long long mask;
    while (fgets(line, sizeof(line), status) != NULL) {
        if (sscanf(line, "SigPnd: %llx", &mask) == 1) {
            pending = (mask & (1ULL << (SIGUSR1 - 1))) != 0;
            break;
        }
    }
    fclose(status);
    return pending;
}

static void *
send_queued_signal(void *arg)
{
    struct signal_target *target = (struct signal_target *)arg;
    const struct timespec interval = { .tv_nsec = 1000000 };
    bool dequeued = false;

    for (int i = 0;
         i < QUEUED_WAIT_STEPS && __atomic_load_n(&gate_ready, __ATOMIC_ACQUIRE) == 0;
         ++i)
        nanosleep(&interval, NULL);

    if (__atomic_load_n(&gate_ready, __ATOMIC_ACQUIRE) != 0 &&
        pthread_kill(target->thread, SIGUSR1) == 0) {
        char path[80];
        snprintf(path, sizeof(path), "/proc/self/task/%ld/status", target->tid);
        for (int i = 0; i < QUEUED_WAIT_STEPS; ++i) {
            int pending = signal_pending(path);
            if (pending <= 0) {
                dequeued = pending == 0;
                break;
            }
            nanosleep(&interval, NULL);
        }
    }
    /* The interrupted thread can exit the gate only after DR's signal handler
     * has returned to it. All syscalls above run on this sender thread.
     */
    __atomic_store_n(&gate_release, dequeued ? 1 : -1, __ATOMIC_RELEASE);
    return NULL;
}

static void
handle_queued_signal(int sig, siginfo_t *info, void *context)
{
    ucontext_t *uc = (ucontext_t *)context;
    struct rvv_context vector;
    if (rvv_callback_stage != 2)
        fail_signal("Missing queued RVV delivery callback\n");
    if (sig != SIGUSR1 || fault_count != 0 ||
        uc->uc_mcontext.__gregs[REG_PC] != (uintptr_t)rvv_queued_resume_pc)
        fail_signal("RVV queued signal delivered at the wrong instruction\n");

    read_rvv_context(uc, &vector);
    if (vector.vlenb != vlenb || vector.vl != 4 || vector.vtype != 0 ||
        vector.vstart != 0 || vector.datap[31 * vlenb] != 9)
        fail_signal("Stale RVV state in queued signal frame\n");
    if (vlenb > page_size_bytes / RVV_NUM_REGS)
        fail_signal("Unexpected vector length in queued signal\n");
    memcpy(queued_registers, vector.datap, RVV_NUM_REGS * vlenb);
    queued_registers[31 * vlenb] = 11;
    if (queued_read_only_tail &&
        mprotect(queued_registers + 16, page_size_bytes, PROT_READ) != 0)
        fail_signal("Unable to protect queued register image\n");
    vector.datap = queued_registers;
    unsigned char *fp_end = (unsigned char *)(&uc->uc_mcontext.__fpregs + 1);
    memcpy(fp_end, &vector, sizeof(vector));
    fault_count = 1;
}

static int
test_queued_signal(bool read_only_tail)
{
    struct signal_target target = { pthread_self(), syscall(SYS_gettid) };
    pthread_t sender;
    struct sigaction action = { 0 };
    unsigned char output[4] = { 0 };
    unsigned char *pages = mmap(NULL, 2 * page_size_bytes, PROT_READ | PROT_WRITE,
                                MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (pages == MAP_FAILED) {
        perror("mmap");
        return 1;
    }
    /* Exercise a register image spanning two writable pages. */
    queued_registers = pages + page_size_bytes - 16;
    queued_read_only_tail = read_only_tail;
    gate_ready = gate_release = 0;
    fault_count = 0;
    rvv_callback_stage = 0;
    sigemptyset(&action.sa_mask);
    action.sa_flags = SA_SIGINFO | SA_ONSTACK;
    action.sa_sigaction = handle_queued_signal;
    if (sigaction(SIGUSR1, &action, NULL) != 0) {
        perror("sigaction");
        return 1;
    }
    if (pthread_create(&sender, NULL, send_queued_signal, &target) != 0) {
        print("Unable to start RVV signal sender\n");
        return 1;
    }

    /* The client inserts a clean call just before the nop. The first and second
     * marker writes are in the same app block, before the branch to dispatch.
     */
    __asm__ __volatile__(
        ".option push\n\t"
        ".option arch, +v\n\t"
        "csrr t0, vlenb\n\t"
        "sd t0, %[vlenb]\n\t"
        "mv a3, %[ready]\n\t"
        "mv a4, %[release]\n\t"
        "vsetivli zero, 4, e8, m1, tu, mu\n\t"
        "vmv.v.i v31, 7\n\t"
        ".globl rvv_queued_gate_pc\n\t"
        ".type rvv_queued_gate_pc, @function\n\t"
        "rvv_queued_gate_pc:\n\t"
        "nop\n\t"
        ".size rvv_queued_gate_pc, . - rvv_queued_gate_pc\n\t"
        "vmv.v.i v31, 9\n\t"
        "li t0, 1\n\t"
        "bnez t0, rvv_queued_resume_pc\n\t"
        "unimp\n\t"
        ".globl rvv_queued_resume_pc\n\t"
        ".type rvv_queued_resume_pc, @function\n\t"
        "rvv_queued_resume_pc:\n\t"
        "vse8.v v31, (%[output])\n\t"
        ".size rvv_queued_resume_pc, . - rvv_queued_resume_pc\n\t"
        ".option pop"
        : [vlenb] "=m"(vlenb)
        : [output] "r"(output), [ready] "r"(&gate_ready), [release] "r"(&gate_release)
        : "a3", "a4", "t0", "v31", "memory");

    if (pthread_join(sender, NULL) != 0 ||
        __atomic_load_n(&gate_release, __ATOMIC_ACQUIRE) != 1 || fault_count != 1 ||
        rvv_callback_stage != 3 || output[0] != (read_only_tail ? 11 : 10)) {
        print("RVV queued signal did not complete or restore its marker\n");
        return 1;
    }
    munmap(pages, 2 * page_size_bytes);
    return 0;
}

int
main(int argc, char *argv[])
{
    client_mode = argc == 2 && strcmp(argv[1], "--client") == 0;
    if ((getauxval(AT_HWCAP) & COMPAT_HWCAP_ISA_V) == 0) {
        print("RVV signal test skipped: V extension unavailable\n");
        return 0;
    }
    long page_bytes = sysconf(_SC_PAGESIZE);
    if (page_bytes <= 0) {
        perror("sysconf");
        return 1;
    }
    page_size_bytes = (size_t)page_bytes;
    if (argc == 2 && strcmp(argv[1], "--queued") == 0) {
        /* Put the RVV metadata at a page boundary so protecting it leaves
         * the fixed FP state and the external register image writable.
         */
        __asm__ __volatile__("csrr %0, 0xc22" : "=r"(vlenb));
        size_t tail = sizeof(struct rvv_context) + RVV_NUM_REGS * vlenb +
            sizeof(struct context_header);
        altstack_size = 8 * page_size_bytes + ((tail + 15) & ~(size_t)15);
        altstack_base = mmap(NULL, altstack_size, PROT_READ | PROT_WRITE,
                             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (altstack_base == MAP_FAILED) {
            perror("mmap");
            return 1;
        }
        stack_t stack = { .ss_sp = altstack_base, .ss_size = altstack_size };
        if (sigaltstack(&stack, NULL) != 0) {
            perror("sigaltstack");
            return 1;
        }
        if (test_queued_signal(true) != 0 || test_queued_signal(false) != 0)
            return 1;
        stack.ss_flags = SS_DISABLE;
        if (sigaltstack(&stack, NULL) != 0 || munmap(altstack_base, altstack_size) != 0)
            return 1;
        print("RVV queued signal context preserved\n");
        return 0;
    }

    /* SA_ONSTACK uses the regular stack when no alternate stack is installed. */
    struct sigaction action = { 0 };
    sigemptyset(&action.sa_mask);
    action.sa_flags = SA_SIGINFO | SA_ONSTACK;
    action.sa_sigaction = handle_fault;
    if (sigaction(SIGSEGV, &action, NULL) != 0) {
        perror("sigaction");
        return 1;
    }
    if (test_fault() != 0)
        return 1;

    /* The inner action deliberately does not request SA_ONSTACK. */
    action.sa_flags = SA_SIGINFO;
    action.sa_sigaction = handle_nested;
    if (sigaction(SIGUSR2, &action, NULL) != 0)
        return 1;
    altstack_size = 8 * page_size_bytes;
    size_t mapping_size = altstack_size + 2 * page_size_bytes;
    unsigned char *stack_map =
        mmap(NULL, mapping_size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (stack_map == MAP_FAILED) {
        perror("mmap");
        return 1;
    }
    /* Protect both ends so an incorrect frame extent cannot write past the stack. */
    altstack_base = stack_map + page_size_bytes;
    if (mprotect(altstack_base, altstack_size, PROT_READ | PROT_WRITE) != 0) {
        perror("mprotect");
        return 1;
    }
    altstack_size -= 8; /* Linux accepts an unaligned top of stack. */
    stack_t stack = { .ss_sp = altstack_base, .ss_size = altstack_size };
    if (sigaltstack(&stack, NULL) != 0) {
        perror("sigaltstack");
        return 1;
    }
    if (test_fault() != 0)
        return 1;

    stack.ss_flags = SS_DISABLE;
    if (sigaltstack(&stack, NULL) != 0) {
        perror("sigaltstack");
        return 1;
    }
    munmap(stack_map, mapping_size);
    print("RVV signal context preserved on regular and alternate stacks\n");
    return 0;
}
