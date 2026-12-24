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

/* Regression test for i#8405: DynamoRIO detach under RLIMIT_SIGPENDING exhaustion.
 * On Linux, when RLIMIT_SIGPENDING is saturated, SYS_rt_tgsigqueueinfo() for a
 * legacy signal (< SIGRTMIN, such as DR's SIGILL suspend signal) drops the
 * siginfo payload and returns 0, causing the kernel to deliver a synthetic
 * siginfo (si_code == SI_USER, si_errno == 0, si_pid == 0); for RT signals it
 * returns -EAGAIN.  Uses a native helper child process (sharing the UID's
 * kernel sigpending counter without DR virtualizing its signal queue) to
 * saturate RLIMIT_SIGPENDING while the parent detaches, then drains the queued
 * signals after 60 ms.  Verifies that handle_suspend_signal() recognizes the
 * stripped suspend signal (and send_suspend_signal() retries -EAGAIN) so detach
 * completes cleanly instead of deadlocking on all_threads_lock.
 */

/* XXX: We undef this b/c it's easier than getting rid of from CMake with the
 * global cflags config where all the other tests want this set.
 */
#undef DR_REG_ENUM_COMPATIBILITY

#include "configure.h"
#include "dr_api.h"
#include "tools.h"

#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef LINUX
#    error Linux-only test
#endif

#define CHECK(cond)                                                                    \
    do {                                                                               \
        if (!(cond)) {                                                                 \
            fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            abort();                                                                   \
        }                                                                              \
    } while (0)

#define NUM_WORKERS 4

static volatile int stop_workers = 0;
static volatile int workers_ready = 0;

static void *
worker_fn(void *arg)
{
    (void)arg;
    __atomic_fetch_add(&workers_ready, 1, __ATOMIC_RELEASE);
    volatile uint64_t sum = 0;
    while (!__atomic_load_n(&stop_workers, __ATOMIC_ACQUIRE)) {
        for (int i = 0; i < 10000; i++) {
            sum += (uint64_t)i;
        }
        sched_yield();
    }
    return NULL;
}

static bool
read_current_sigpending(uint64_t *cur_out)
{
    FILE *f = fopen("/proc/self/status", "r");
    if (f == NULL)
        return false;
    char line[256];
    bool found = false;
    while (fgets(line, sizeof(line), f) != NULL) {
        unsigned long long cur = 0, max = 0;
        if (sscanf(line, "SigQ:\t%llu/%llu", &cur, &max) == 2) {
            *cur_out = (uint64_t)cur;
            found = true;
            break;
        }
    }
    fclose(f);
    return found;
}

static void
run_helper_child(int req_fd, int ack_fd)
{
    /* Keep SIGRTMIN blocked at the kernel level so queued signals stay in the
     * UID's kernel sigpending queue until we explicitly drain them.
     */
    sigset_t rtset;
    sigemptyset(&rtset);
    sigaddset(&rtset, SIGRTMIN);
    CHECK(sigprocmask(SIG_BLOCK, &rtset, NULL) == 0);

    uint64_t target_pending = 0;
    while (read(req_fd, &target_pending, sizeof(target_pending)) ==
           (ssize_t)sizeof(target_pending)) {
        if (target_pending == 0)
            break;

        union sigval sv;
        sv.sival_int = 1;
        int queued = 0;
        uint64_t cur = 0;
        while (read_current_sigpending(&cur) && cur < target_pending && queued < 1024) {
            if (sigqueue(getpid(), SIGRTMIN, sv) != 0) {
                if (errno == EAGAIN)
                    break;
                _exit(3);
            }
            queued++;
        }

        /* Tell parent that kernel sigpending >= target_pending. */
        char ready = 'R';
        if (write(ack_fd, &ready, 1) != 1)
            _exit(4);

        /* Hold the signals long enough for parent's suspend signal to hit
         * RLIMIT_SIGPENDING overflow / -EAGAIN retry, then drain them.
         */
        usleep(60000);
        struct timespec zero_ts = { 0, 0 };
        siginfo_t si;
        int drained = 0;
        while (sigtimedwait(&rtset, &si, &zero_ts) > 0) {
            drained++;
        }
        if (drained != queued)
            _exit(5);

        char done = 'D';
        if (write(ack_fd, &done, 1) != 1)
            _exit(6);
    }
    _exit(0);
}

int
main(void)
{
    int req_pipe[2], ack_pipe[2];
    CHECK(pipe(req_pipe) == 0);
    CHECK(pipe(ack_pipe) == 0);

    pid_t child = fork();
    CHECK(child >= 0);
    if (child == 0) {
        close(req_pipe[1]);
        close(ack_pipe[0]);
        run_helper_child(req_pipe[0], ack_pipe[1]);
    }
    close(req_pipe[0]);
    close(ack_pipe[1]);

    struct rlimit orig_rl;
    CHECK(getrlimit(RLIMIT_SIGPENDING, &orig_rl) == 0);

    pthread_t workers[NUM_WORKERS];
    for (int i = 0; i < NUM_WORKERS; i++) {
        CHECK(pthread_create(&workers[i], NULL, worker_fn, NULL) == 0);
    }
    while (__atomic_load_n(&workers_ready, __ATOMIC_ACQUIRE) < NUM_WORKERS) {
        usleep(1000);
    }

    for (int iter = 0; iter < 5; iter++) {
        CHECK(dr_app_setup() == 0);
        dr_app_start();
        usleep(10000);

        uint64_t cur_pending = 0;
        CHECK(read_current_sigpending(&cur_pending));
        uint64_t parent_limit = cur_pending + 8;
        if (parent_limit > (uint64_t)orig_rl.rlim_max) {
            parent_limit = (uint64_t)orig_rl.rlim_max;
        }
        uint64_t child_target = parent_limit + 16;
        if (child_target > (uint64_t)orig_rl.rlim_max) {
            child_target = (uint64_t)orig_rl.rlim_max;
        }

        CHECK(write(req_pipe[1], &child_target, sizeof(child_target)) ==
              (ssize_t)sizeof(child_target));
        char ch = 0;
        CHECK(read(ack_pipe[0], &ch, 1) == 1 && ch == 'R');

        /* Ensure kernel sigpending is at/above our soft limit before detaching. */
        uint64_t now_pending = 0;
        CHECK(read_current_sigpending(&now_pending));
        if (now_pending < parent_limit && now_pending > 0) {
            parent_limit = now_pending;
        }
        struct rlimit tight_rl = orig_rl;
        tight_rl.rlim_cur = (rlim_t)parent_limit;
        CHECK(setrlimit(RLIMIT_SIGPENDING, &tight_rl) == 0);

        /* Detach while RLIMIT_SIGPENDING is saturated. */
        dr_app_stop_and_cleanup();

        CHECK(setrlimit(RLIMIT_SIGPENDING, &orig_rl) == 0);
        CHECK(read(ack_pipe[0], &ch, 1) == 1 && ch == 'D');
    }

    uint64_t zero = 0;
    CHECK(write(req_pipe[1], &zero, sizeof(zero)) == (ssize_t)sizeof(zero));
    close(req_pipe[1]);
    close(ack_pipe[0]);

    int status = 0;
    CHECK(waitpid(child, &status, 0) == child);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);

    __atomic_store_n(&stop_workers, 1, __ATOMIC_RELEASE);
    for (int i = 0; i < NUM_WORKERS; i++) {
        pthread_join(workers[i], NULL);
    }
    print("All done\n");
    return 0;
}
