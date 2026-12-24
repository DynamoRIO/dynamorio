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

/* Regression test for i#8404: process-wide signals rerouted off a thread that
 * has blocked them (and non-interruptible SYS_rseq) must never cause DR's
 * do_syscall interruption handling to return a spurious -EINTR.
 */

#include "configure.h"
#ifndef LINUX
#    error Linux-only test
#endif
#include "tools.h"
#include "../../core/unix/include/syscall.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CHECK(cond)                                                             \
    do {                                                                        \
        if (!(cond)) {                                                          \
            fprintf(stderr, "CHECK failed at %s:%d: %s (errno=%d)\n", __FILE__, \
                    __LINE__, #cond, errno);                                    \
            abort();                                                            \
        }                                                                       \
    } while (0)

#define NUM_WORKERS 4

static volatile int stop_flag = 0;
static volatile int sigusr1_count = 0;
static volatile int workers_ready = 0;
static volatile int workers_done = 0;

static void
sigusr1_handler(int sig)
{
    (void)sig;
    __atomic_fetch_add(&sigusr1_count, 1, __ATOMIC_RELAXED);
}

static void *
sender_fn(void *arg)
{
    (void)arg;
    /* Block SIGUSR1 on sender so the main thread is the unmasked target. */
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGUSR1);
    CHECK(pthread_sigmask(SIG_BLOCK, &mask, NULL) == 0);

    pid_t pid = getpid();
    while (!__atomic_load_n(&stop_flag, __ATOMIC_ACQUIRE)) {
        kill(pid, SIGUSR1);
        usleep(50);
    }
    return NULL;
}

static void *
worker_fn(void *arg)
{
    (void)arg;
    /* Block SIGUSR1 on worker threads while executing non-ignorable syscalls. */
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGUSR1);
    CHECK(pthread_sigmask(SIG_BLOCK, &mask, NULL) == 0);

    __atomic_fetch_add(&workers_ready, 1, __ATOMIC_RELEASE);

    /* Repeatedly invoke non-ignorable syscalls (SYS_rseq and SYS_close) while
     * SIGUSR1 is blocked on this thread and unblocked on main.  Neither syscall
     * may ever fail with EINTR.
     */
    char dummy_rseq[32] __attribute__((aligned(32)));
    memset(dummy_rseq, 0, sizeof(dummy_rseq));

    for (int i = 0; i < 20000; i++) {
#ifdef SYS_rseq
        errno = 0;
        long rc = syscall(SYS_rseq, dummy_rseq, sizeof(dummy_rseq),
                          /*RSEQ_FLAG_UNREGISTER=*/1, 0);
        if (rc != 0) {
            CHECK(errno != EINTR);
        }
#endif
        int fd = open("/dev/null", O_RDONLY);
        CHECK(fd >= 0);
        errno = 0;
        int close_rc = close(fd);
        CHECK(close_rc == 0 && errno != EINTR);
    }

    __atomic_fetch_add(&workers_done, 1, __ATOMIC_RELEASE);
    return NULL;
}

int
main(void)
{
    /* Install SIGUSR1 handler WITHOUT SA_RESTART (worst case for spurious
     * -EINTR on rerouted signals) and keep SIGUSR1 unblocked on main.
     */
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = sigusr1_handler;
    sa.sa_flags = 0; /* Deliberately omit SA_RESTART. */
    CHECK(sigaction(SIGUSR1, &sa, NULL) == 0);

    sigset_t unblock;
    sigemptyset(&unblock);
    sigaddset(&unblock, SIGUSR1);
    CHECK(pthread_sigmask(SIG_UNBLOCK, &unblock, NULL) == 0);

    pthread_t workers[NUM_WORKERS];
    for (int i = 0; i < NUM_WORKERS; i++) {
        CHECK(pthread_create(&workers[i], NULL, worker_fn, NULL) == 0);
    }
    while (__atomic_load_n(&workers_ready, __ATOMIC_ACQUIRE) < NUM_WORKERS) {
        usleep(1000);
    }

    pthread_t sender;
    CHECK(pthread_create(&sender, NULL, sender_fn, NULL) == 0);

    while (__atomic_load_n(&workers_done, __ATOMIC_ACQUIRE) < NUM_WORKERS) {
        usleep(5000);
    }

    __atomic_store_n(&stop_flag, 1, __ATOMIC_RELEASE);
    pthread_join(sender, NULL);
    for (int i = 0; i < NUM_WORKERS; i++) {
        pthread_join(workers[i], NULL);
    }

    int delivered = __atomic_load_n(&sigusr1_count, __ATOMIC_ACQUIRE);
    CHECK(delivered > 0);
    print("All done\n");
    return 0;
}
