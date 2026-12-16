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

#include "dr_api.h"
#include "drhashtable.h"
#include "drmemtrace.h"
#include "trace_entry.h"

namespace dynamorio {
namespace drmemtrace {

// Manages the isolated kernel tracefs instance and background trace_pipe reader,
// snapshots /proc/<pid>/pagemap, maintains the live page table, and writes
// timestamped v2p_tracefs_event_t entries to raw/v2p.bin.
class v2p_tracker_t {
public:
    v2p_tracker_t() = default;

    ~v2p_tracker_t()
    {
        stop();
    }

    // Flushes any remaining events and writes the trailing V2P_TRACEFS_EVENT_END
    // sentinel when stopping an active capture, then releases the v2p table and open
    // descriptors.
    void
    stop();

private:
    void
    destroy_v2p_table();
    void
    record_page_mapping(uint64_t timestamp_us, uint64_t aligned_vaddr,
                        uint64_t aligned_paddr, uint64_t page_count);
    void
    emit_event(uint64_t timestamp, uint64_t va, uint64_t pa, uint64_t pages,
               v2p_tracefs_event_type_t type);
    void
    flush_out_buf();
    void
    process_trace_line(const char *line);

    static constexpr size_t OUT_BUF_CAP = 128;

    pid_t target_pid_ = 0;
    uint64_t page_size_ = 0;
    uint64_t page_shift_ = 0;
    // Page Middle Directory (PMD) huge-page span: base pages and bytes per PMD entry.
    uint64_t pmd_pages_ = 0;
    uint64_t pmd_size_ = 0;
    std::atomic<pid_t> reader_tid_ { 0 };
    bool use_folio_anon_ = true;
    // Offset added to tracefs clock microseconds to match DR's UTC/FILETIME epoch.
    uint64_t clock_offset_us_ = 0;
    // Base of the kernel's 64-byte struct page array (vmemmap), may be randomized by
    // KASLR.
    uint64_t vmemmap_base_ = 0;
    // Kernel mm_struct * address-space pointer of target_pid_.
    uint64_t tracked_mm_ = 0;
    file_t out_file_ = INVALID_FILE;
    drmemtrace_write_file_func_t write_file_func_ = nullptr;
    drmemtrace_close_file_func_t close_file_func_ = nullptr;
    v2p_tracefs_event_t out_buf_[OUT_BUF_CAP] = {};
    size_t out_buf_count_ = 0;
    bool write_failed_ = false;
    int kpageflags_fd_ = -1;
    std::atomic<bool> running_ { false };

    // Hashtable used to map virtual page number (vaddr >> page_shift_) to physical page
    // and deduplicate unchanged mappings. Stored physical page addresses have bit 0 set
    // so physical address 0 is distinct from a lookup miss.
    hashtable_t v2p_table_ = {};
    bool v2p_table_initialized_ = false;
};

} // namespace drmemtrace
} // namespace dynamorio

#endif /* _V2P_TRACKER_H_ */
