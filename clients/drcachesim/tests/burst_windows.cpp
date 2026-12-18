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
 * ARE DISCLAIMED. IN NO EVENT SHALL GOOGLE, INC. OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
 * SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
 * CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH
 * DAMAGE.
 */

/* Regression test for multi-threaded tracing window boundary callbacks.  Verifies
 * that when one thread triggers the end of a tracing window but another thread
 * then reaches the start the next window before the old window's end callback has
 * been called, the start callback of the new window waits for the end callback of
 * the old window.
 *
 * The two threads in this test, the "main" thread and the "counter" thread,
 * are coordinated as follows:
 *
 * Main thread: runs do_some_work() while a window is active so it is the thread that
 * hits -trace_for_instrs and ends the window. Its replaced local_close_file() hook
 * (called after DR switches to counting mode, before window_end()) wakes the counter
 * thread and sleeps, giving the counter thread time to hit -retrace_every_instrs
 * while window_end() has not yet run.
 *
 * Counter thread: sleeps during tracing windows, then spins in a tight loop when
 * woken so it hits -retrace_every_instrs and tries to start the next window (which
 * must block until the main thread finishes window_end()).
 *
 * window_start() / window_end(): check that the callbacks fire in order, the output
 * path matches the current window, and drmemtrace_get_bytes_written() keeps
 * increasing. window_end() also sleeps to make sure the next window_start() waits
 * for it to finish.
 */

#include "test_helpers.h"
/* We deliberately do not include configure.h here to simulate what an
 * actual app will look like.  configure_DynamoRIO_static sets DR_APP_EXPORTS
 * for us.
 */
#include "dr_api.h"
#include "drmemtrace/drmemtrace.h"
#include "../../../suite/tests/condvar.h"
#include <assert.h>
#include <atomic>
#include <chrono>
#include <iostream>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <thread>
#ifdef UNIX
#    include <pthread.h>
#else
#    include <process.h>
#endif

namespace dynamorio {
namespace drmemtrace {

#define MAGIC_VALUE ((void *)(ptr_uint_t)0xdeadbeefUL)
#define PROCESS_FILENO ((file_t)(ptr_int_t)1)
#define THREAD_FILENO_BASE ((ptr_int_t)100)

static constexpr int TARGET_WINDOWS = 5;
static constexpr int MAX_WINDOWS = TARGET_WINDOWS * 10;

static void *counter_started;

static std::atomic<ptr_int_t> next_thread_fd(THREAD_FILENO_BASE);

static std::atomic<bool> in_window(false);
static std::atomic<ptr_int_t> expected_window(0);
static std::atomic<int> windows_started(0);
static std::atomic<int> windows_ended(0);
static std::atomic<int> race_attempts(0);
static std::atomic<bool> counter_should_run(false);
static std::atomic<bool> counter_running(false);
static std::atomic<bool> counter_in_count_loop(false);
static std::atomic<bool> detaching(false);
static std::atomic<bool> finished(false);
static std::atomic<thread_id_t> main_tid(0);

static char cur_window_dir[MAXIMUM_PATH];
static uint64 last_bytes_written = 0;

static bool
my_setenv(const char *var, const char *value)
{
#ifdef UNIX
    return setenv(var, value, 1 /*override*/) == 0;
#else
    return SetEnvironmentVariable(var, value) == TRUE;
#endif
}

static int
do_some_work()
{
    volatile int sum = 0;
    // Keep each call well below -retrace_every_instrs (4K) so main promptly
    // yields to the counter thread after a window ends.
    for (int i = 0; i < 100; ++i) {
        sum += i;
    }
    return sum;
}

static file_t
local_open_file(const char *fname, uint mode_flags, thread_id_t thread_id,
                int64 window_id)
{
    if (window_id < 0)
        return PROCESS_FILENO;
    // Return a unique handle per open: when a thread bypasses a window,
    // set_local_window() opens an empty file for the bypassed window while the
    // prior window's file is still open, and open_new_thread_file() checks
    // new_file != data->file.
    return (file_t)next_thread_fd.fetch_add(1, std::memory_order_relaxed);
}

static ssize_t
local_read_file(file_t file, void *data, size_t count)
{
    return 0; /* not used */
}

static ssize_t
local_write_file(file_t file, const void *data, size_t size)
{
    return size;
}

static void
local_close_file(file_t file)
{
    /* This is called within the DR context, so we use DR
     * functions for transparency.
     *
     * At the end of a tracing window, the thread that hit -trace_for_instrs has
     * already incremented tracing_window and switched tracing_mode to
     * BBDUP_MODE_COUNT, and now calls set_local_window() -> close_thread_file()
     * BEFORE invoking ended_tracing_func().  Delaying here while waking the
     * counter thread reliably reproduces the race where the counter thread
     * reaches -retrace_every_instrs and attempts to invoke started_tracing_func()
     * for the next window before ended_tracing_func() for the old window is called.
     */
    if ((ptr_int_t)file < THREAD_FILENO_BASE ||
        detaching.load(std::memory_order_acquire) ||
        !in_window.load(std::memory_order_acquire))
        return;
    thread_id_t tid = dr_get_thread_id(dr_get_current_drcontext());
    if (tid != main_tid.load(std::memory_order_acquire))
        return;

    counter_running.store(false, std::memory_order_release);
    counter_should_run.store(true, std::memory_order_release);
    // Wait (with a bounded timeout) for the counter thread to wake up and begin
    // executing instructions in counting mode.
    for (int i = 0; i < 2000 && !counter_running.load(std::memory_order_acquire); ++i) {
        dr_sleep(1);
    }
    if (counter_running.load(std::memory_order_acquire)) {
        race_attempts.fetch_add(1, std::memory_order_release);
    }
    // Give the counter thread ample time to hit -retrace_every_instrs and enter
    // hit_instr_count_threshold() while we have not yet called window_end().
    dr_sleep(50);
}

static bool
local_create_dir(const char *dir)
{
    return true;
}

static void
window_start(int64 window_index, void *user_data)
{
    assert(user_data == MAGIC_VALUE);
    if (in_window.load(std::memory_order_acquire)) {
        dr_fprintf(STDERR,
                   "ERROR: window_start(" INT64_FORMAT_STRING
                   ") called before prior window_end completed (expected "
                   "window " INT64_FORMAT_STRING ")\n",
                   window_index,
                   static_cast<int64>(expected_window.load(std::memory_order_acquire)));
        dr_abort();
    }
    int64 expected = static_cast<int64>(expected_window.load(std::memory_order_acquire));
    if (window_index != expected) {
        dr_fprintf(STDERR,
                   "ERROR: window_start(" INT64_FORMAT_STRING
                   ") expected " INT64_FORMAT_STRING "\n",
                   window_index, expected);
        dr_abort();
    }
    const char *raw_dir;
    drmemtrace_status_t mem_res = drmemtrace_get_output_path(&raw_dir);
    assert(mem_res == DRMEMTRACE_SUCCESS);
    char expected_suffix[32];
    dr_snprintf(expected_suffix, BUFFER_SIZE_ELEMENTS(expected_suffix),
                "window.%04" INT64_FORMAT_CODE, window_index);
    NULL_TERMINATE_BUFFER(expected_suffix);
    size_t dir_len = strlen(raw_dir);
    size_t suffix_len = strlen(expected_suffix);
    if (dir_len < suffix_len ||
        strcmp(raw_dir + dir_len - suffix_len, expected_suffix) != 0) {
        dr_fprintf(STDERR, "ERROR: window_start path %s does not end with %s\n", raw_dir,
                   expected_suffix);
        dr_abort();
    }
    dr_snprintf(cur_window_dir, BUFFER_SIZE_ELEMENTS(cur_window_dir), "%s", raw_dir);
    NULL_TERMINATE_BUFFER(cur_window_dir);

    if (window_index == 0) {
        main_tid.store(dr_get_thread_id(dr_get_current_drcontext()),
                       std::memory_order_release);
    }
    // Keep the counter thread quiet during tracing mode so the main thread
    // triggers the end of the window.
    counter_should_run.store(false, std::memory_order_release);
    in_window.store(true, std::memory_order_release);
    windows_started.fetch_add(1, std::memory_order_release);
}

static void
window_end(void *user_data)
{
    assert(user_data == MAGIC_VALUE);
    if (!in_window.load(std::memory_order_acquire)) {
        dr_fprintf(STDERR, "ERROR: window_end called when not in a window\n");
        dr_abort();
    }
    const char *raw_dir;
    drmemtrace_status_t mem_res = drmemtrace_get_output_path(&raw_dir);
    assert(mem_res == DRMEMTRACE_SUCCESS);
    if (strcmp(raw_dir, cur_window_dir) != 0) {
        dr_fprintf(STDERR,
                   "ERROR: window_end path %s does not match window_start path %s\n",
                   raw_dir, cur_window_dir);
        dr_abort();
    }
    bool is_detaching = detaching.load(std::memory_order_acquire);
    if (!is_detaching) {
        uint64 cur_bytes = drmemtrace_get_bytes_written();
        if (cur_bytes <= last_bytes_written) {
            dr_fprintf(STDERR,
                       "ERROR: bytes_written (" UINT64_FORMAT_STRING
                       ") did not advance past " UINT64_FORMAT_STRING "\n",
                       cur_bytes, last_bytes_written);
            dr_abort();
        }
        last_bytes_written = cur_bytes;
        // Also delay inside window_end() itself to verify that the next window's
        // start callback waits for window_end() to finish, not just to begin.
        dr_sleep(20);
        mem_res = drmemtrace_get_output_path(&raw_dir);
        assert(mem_res == DRMEMTRACE_SUCCESS);
        if (strcmp(raw_dir, cur_window_dir) != 0 ||
            !in_window.load(std::memory_order_acquire)) {
            dr_fprintf(STDERR,
                       "ERROR: next window started while window_end was still running\n");
            dr_abort();
        }
    }
    expected_window.fetch_add(1, std::memory_order_release);
    in_window.store(false, std::memory_order_release);
    windows_ended.fetch_add(1, std::memory_order_release);
}

#ifdef WINDOWS
unsigned int __stdcall
#else
void *
#endif
counter_thread_func(void *arg)
{
    // Warm up sleep_for before DR attaches to avoid lazy PLT resolution in the
    // first tracing window.
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
    signal_cond_var(counter_started);
    volatile int work = 0;
    while (!finished.load(std::memory_order_acquire)) {
        if (counter_should_run.load(std::memory_order_acquire)) {
            counter_in_count_loop.store(true, std::memory_order_release);
            // Check counter_should_run frequently so that as soon as a window
            // starts (which clears counter_should_run), this thread stops
            // executing instructions in tracing mode and lets main end the window.
            while (counter_should_run.load(std::memory_order_acquire) &&
                   !finished.load(std::memory_order_acquire)) {
                counter_running.store(true, std::memory_order_release);
                ++work;
            }
            counter_in_count_loop.store(false, std::memory_order_release);
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    return 0;
}

static void
exit_window_start(int64 window_index, void *user_data)
{
    assert(user_data == MAGIC_VALUE);
    assert(!in_window.load(std::memory_order_acquire));
    assert(window_index == 0);
    in_window.store(true, std::memory_order_release);
    windows_started.fetch_add(1, std::memory_order_release);
}

static void
exit_window_end(void *user_data)
{
    assert(user_data == MAGIC_VALUE);
    assert(in_window.load(std::memory_order_acquire));
    in_window.store(false, std::memory_order_release);
    windows_ended.fetch_add(1, std::memory_order_release);
}

/* Regression test for i#8369: ensure that hitting -trace_for_instrs during the
 * final buffer flush in exit_thread_io() does not emit a duplicate
 * OFFLINE_EXT_TYPE_FOOTER in split-window mode.
 */
static int
test_exit_at_window_end()
{
    // Use a large buffer (-main_buf_records 64K) and a small window limit
    // (-trace_for_instrs 100) so do_some_work() exceeds the window limit without
    // filling/flushing the buffer before dr_app_stop_and_cleanup() invokes
    // exit_thread_io().
    if (!my_setenv(
            "DYNAMORIO_OPTIONS",
            "-stderr_mask 0xc -client_lib ';;-offline -raw_compress none "
            "-main_buf_records 64K -trace_for_instrs 100 "
            "-retrace_every_instrs 100M -no_align_endpoints "
            // Use a smaller -subdir_prefix to stay under the Windows max path limit.
            "-subdir_prefix burst_window_exit'"))
        std::cerr << "failed to set env var!\n";

    drmemtrace_status_t res =
        drmemtrace_boundary_events(exit_window_start, exit_window_end, MAGIC_VALUE);
    assert(res == DRMEMTRACE_SUCCESS);

    dr_app_setup();
    assert(!dr_app_running_under_dynamorio());

    dr_app_start();
    assert(dr_app_running_under_dynamorio());

    int work_res = do_some_work();
    bool ended_before_detach = (windows_ended.load(std::memory_order_acquire) != 0);

    dr_app_stop_and_cleanup();
    assert(!dr_app_running_under_dynamorio());

    assert(work_res > 0);
    assert(!ended_before_detach);
    assert(!in_window.load(std::memory_order_acquire));
    assert(windows_started.load(std::memory_order_acquire) == 1);
    assert(windows_ended.load(std::memory_order_acquire) == 1);

    std::cerr << "all done\n";
    return 0;
}

int
test_main(int argc, const char *argv[])
{
    /*
     * When passed "-exit_at_window_end", runs a separate regression test (i#8369) where
     * a single-threaded burst hits -trace_for_instrs inside the final buffer flushed by
     * exit_thread_io(), verifying that split-window mode emits only one thread-exit
     * footer and that raw2trace + invariant_checker succeed.
     */
    if (argc > 1 && strcmp(argv[1], "-exit_at_window_end") == 0)
        return test_exit_at_window_end();

    assert(in_window.is_lock_free());
    assert(expected_window.is_lock_free());
    assert(counter_should_run.is_lock_free());
    assert(counter_running.is_lock_free());
    assert(counter_in_count_loop.is_lock_free());
    assert(detaching.is_lock_free());

    counter_started = create_cond_var();

#ifdef UNIX
    pthread_t thread;
    int pt_res = pthread_create(&thread, NULL, counter_thread_func, NULL);
    assert(pt_res == 0);
#else
    uintptr_t thread = _beginthreadex(NULL, 0, counter_thread_func, NULL, 0, NULL);
    assert(thread != 0);
#endif
    wait_cond_var(counter_started);
    // Warm up sleep_for on the main thread too before attaching DR.
    std::this_thread::sleep_for(std::chrono::milliseconds(1));

    if (!my_setenv("DYNAMORIO_OPTIONS",
                   "-stderr_mask 0xc -client_lib ';;-offline -main_buf_records 4K "
                   "-trace_for_instrs 10K -retrace_every_instrs 4K "
                   "-no_align_endpoints'"))
        std::cerr << "failed to set env var!\n";

    drmemtrace_replace_file_ops_t ops = {
        sizeof(ops),
    };
    ops.open_file_ex_func = local_open_file;
    ops.read_file_func = local_read_file;
    ops.write_file_func = local_write_file;
    ops.close_file_func = local_close_file;
    ops.create_dir_func = local_create_dir;
    drmemtrace_status_t res = drmemtrace_replace_file_ops_ex(&ops);
    assert(res == DRMEMTRACE_SUCCESS);

    res = drmemtrace_boundary_events(window_start, window_end, MAGIC_VALUE);
    assert(res == DRMEMTRACE_SUCCESS);

    dr_app_setup();
    assert(!dr_app_running_under_dynamorio());

    dr_app_start();
    assert(dr_app_running_under_dynamorio());

    while ((windows_ended.load(std::memory_order_acquire) < TARGET_WINDOWS ||
            race_attempts.load(std::memory_order_acquire) < TARGET_WINDOWS) &&
           windows_ended.load(std::memory_order_acquire) < MAX_WINDOWS) {
        if (in_window.load(std::memory_order_acquire) &&
            !counter_in_count_loop.load(std::memory_order_acquire)) {
            if (do_some_work() < 0)
                std::cerr << "error in computation\n";
        } else {
            // Wait for the counter thread to start the next window and exit its
            // counting loop before main traces the next window.
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    detaching.store(true, std::memory_order_release);
    counter_should_run.store(false, std::memory_order_release);
    // Wait for the counter thread to exit its counting loop before detaching.
    while (counter_in_count_loop.load(std::memory_order_acquire)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    dr_app_stop_and_cleanup();
    assert(!dr_app_running_under_dynamorio());

    finished.store(true, std::memory_order_release);
#ifdef UNIX
    pthread_join(thread, NULL);
#else
    WaitForSingleObject((HANDLE)thread, INFINITE);
#endif
    destroy_cond_var(counter_started);

    if (in_window.load(std::memory_order_acquire) ||
        windows_ended.load(std::memory_order_acquire) < TARGET_WINDOWS ||
        windows_started.load(std::memory_order_acquire) !=
            windows_ended.load(std::memory_order_acquire) ||
        race_attempts.load(std::memory_order_acquire) < TARGET_WINDOWS) {
        std::cerr << "FAIL: in_window=" << in_window.load(std::memory_order_acquire)
                  << " windows_started="
                  << windows_started.load(std::memory_order_acquire)
                  << " windows_ended=" << windows_ended.load(std::memory_order_acquire)
                  << " race_attempts=" << race_attempts.load(std::memory_order_acquire)
                  << "\n";
    }
    assert(!in_window.load(std::memory_order_acquire));
    assert(windows_ended.load(std::memory_order_acquire) >= TARGET_WINDOWS);
    assert(windows_started.load(std::memory_order_acquire) ==
           windows_ended.load(std::memory_order_acquire));
    assert(race_attempts.load(std::memory_order_acquire) >= TARGET_WINDOWS);

    std::cerr << "all done\n";
    return 0;
}

} // namespace drmemtrace
} // namespace dynamorio
