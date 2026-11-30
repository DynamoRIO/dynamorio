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

/* v2p_tracker: Tracefs virtual-to-physical (V2P) page-table tracker.
 *
 * Captures initial /proc/<pid>/pagemap state and live kernel page-table updates
 * into raw/v2p.bin during drmemtrace -offline collection (Linux 5.4+, CAP_SYS_ADMIN).
 */

#ifndef _V2P_TRACKER_H_
#define _V2P_TRACKER_H_

// XXX i#8289: 64-bit RISC-V Linux is not yet enabled because it is untested and non-NUMA
// RISC-V kernels can lay out struct page metadata differently (FLATMEM), affecting our
// struct page pointer to PFN conversion.
#ifndef HAS_V2P_TRACEFS
#    error v2p_tracker.h is only supported when HAS_V2P_TRACEFS is defined
#endif

#include <sys/types.h>
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

#include "dr_api.h"
#include "drmemtrace.h"
#include "hashtable.h"
#include "trace_entry.h"

namespace dynamorio {
namespace drmemtrace {

// Manages the isolated kernel tracefs instance and background trace_pipe reader,
// snapshots /proc/<pid>/pagemap, maintains the live page table, and emits
// timestamped v2p_tracefs_event_t entries to raw/v2p.bin.
class v2p_tracker_t {
public:
    v2p_tracker_t() = default;

    ~v2p_tracker_t()
    {
        stop();
        destroy_page_table();
    }

    // Enables an isolated tracefs instance for pid, calibrates kernel clock and
    // vmemmap constants, snapshots resident pages from /proc/<pid>/pagemap, and
    // starts the background reader thread writing v2p_tracefs_event_t entries to
    // output_path through the replaceable drmemtrace file callbacks.
    static constexpr uint32_t DEFAULT_BUFFER_SIZE_KB = 16384;
    static constexpr uint64_t DEFAULT_TEST_PAGE_SIZE = 4096;

    bool
    start(pid_t pid, const std::string &output_path,
          uint32_t buffer_size_kb = DEFAULT_BUFFER_SIZE_KB,
          drmemtrace_open_file_func_t open_file_func = dr_open_file,
          drmemtrace_write_file_func_t write_file_func = dr_write_file,
          drmemtrace_close_file_func_t close_file_func = dr_close_file);

    // Stops kernel tracing, drains buffered trace lines, writes V2P_TRACEFS_EVENT_END,
    // and removes the isolated tracefs instance and registered kprobes.
    void
    stop();

    // Offline unit-test helpers for replaying synthetic trace_pipe lines into
    // output_path (or custom file callbacks) without root privileges or a mounted
    // tracefs filesystem.
    bool
    init_for_testing(pid_t pid, const std::string &output_path, uint64_t vmemmap_base,
                     uint64_t tracked_mm,
                     drmemtrace_open_file_func_t open_file_func = nullptr,
                     drmemtrace_write_file_func_t write_file_func = nullptr,
                     drmemtrace_close_file_func_t close_file_func = nullptr,
                     uint64_t page_size = DEFAULT_TEST_PAGE_SIZE);
    void
    feed_trace_line_for_testing(const std::string &line)
    {
        process_trace_line(line.c_str());
    }
    void
    finish_for_testing()
    {
        stop();
    }

private:
    void
    destroy_page_table();
    bool
    tracefs_setup_failed();
    bool
    register_probe(const std::string &kprobe_events_path, const std::string &suffix,
                   const std::string &base, const std::string &def);
    bool
    calibrate_vmemmap_base();
    void
    snapshot_pagemap();
    void
    cleanup_kernel_tracing();
    void
    record_page_mapping(uint64_t timestamp_us, uint64_t aligned_vaddr,
                        uint64_t aligned_paddr, uint64_t page_count);
    void
    emit_event(uint64_t ts, uint64_t va, uint64_t pa, uint64_t pages,
               v2p_tracefs_event_type_t type);
    void
    flush_out_buf();
    static void
    reader_thread_entry(void *arg);
    void
    drain_pipe();
    void
    process_trace_line(const char *line);

    static constexpr size_t OUT_BUF_CAP = 128;
    static constexpr size_t PIPE_REMAINDER_CAP = 16384;
    static constexpr uint PAGE_TABLE_INIT_BITS = 12;

    pid_t target_pid_ = 0;
    uint64_t page_size_ = 0;
    uint64_t pmd_pages_ = 0;
    uint64_t pmd_size_ = 0;
    std::atomic<pid_t> reader_tid_ { 0 };
    std::string tracefs_root_;
    std::string instance_dir_;
    std::string notrace_pid_path_;

    // Pre-allocated buffer for the reader thread to store any partial lines that may
    // arrive from the tracefs subsystem.
    char pipe_remainder_[PIPE_REMAINDER_CAP] = { };
    size_t pipe_remainder_len_ = 0;

    std::vector<std::string> registered_probes_;
    bool use_folio_anon_ = true;
    bool kernel_tracing_active_ = false;
    // Offset added to tracefs clock microseconds to match DR's UTC/FILETIME epoch.
    uint64_t clock_offset_us_ = 0;
    // KASLR-randomized base of the kernel's 64-byte struct page array (vmemmap).
    uint64_t vmemmap_base_ = 0;
    // Kernel mm_struct * address-space pointer of target_pid_.
    uint64_t tracked_mm_ = 0;
    file_t out_file_ = INVALID_FILE;
    drmemtrace_open_file_func_t open_file_func_ = nullptr;
    drmemtrace_write_file_func_t write_file_func_ = nullptr;
    drmemtrace_close_file_func_t close_file_func_ = nullptr;
    v2p_tracefs_event_t out_buf_[OUT_BUF_CAP] = { };
    size_t out_buf_count_ = 0;
    int trace_pipe_fd_ = -1;
    int kpageflags_fd_ = -1;
    std::atomic<bool> running_ { false };
    std::atomic<bool> stop_requested_ { false };
    std::atomic<bool> thread_running_ { false };
    std::atomic<bool> thread_drained_ { false };

    // Hashtable used to map virtual page to physical page and deduplicate unchanged
    // mappings.
    hashtable_t current_page_table_ = { };
    bool page_table_initialized_ = false;
};

} // namespace drmemtrace
} // namespace dynamorio

#endif /* _V2P_TRACKER_H_ */
