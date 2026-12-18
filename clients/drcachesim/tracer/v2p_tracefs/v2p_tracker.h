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
 * Tracks kernel virtual-to-physical page mappings and writes changes to raw/v2p.bin
 * during drmemtrace -offline collection (Linux 6.8+, CAP_SYS_ADMIN). Huge-page status
 * is determined directly from kernel page-table mapping events rather than per-frame
 * flags such as /proc/kpageflags. Per-frame flags like KPF_THP can be set even if the
 * pages are allocated as individual base pages in the page table (e.g., multi-size THPs
 * in Linux 6.8+).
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
// snapshots /proc/<pid>/pagemap, maintains the live v2p table, and writes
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
    enum trace_line_status_t {
        TRACE_LINE_OK,
        TRACE_LINE_FILTERED,
        TRACE_LINE_ERR_MALFORMED_HEADER,
        TRACE_LINE_ERR_INVALID_MM,
        TRACE_LINE_ERR_INVALID_PAGE,
        TRACE_LINE_ERR_UNINITIALIZED_STRUCT_PAGE,
        TRACE_LINE_ERR_PAGE_OUT_OF_RANGE,
        TRACE_LINE_ERR_PAGE_MISALIGNED,
        TRACE_LINE_ERR_INVALID_VADDR,
        TRACE_LINE_ERR_UNINITIALIZED_PAGE_SIZE,
        TRACE_LINE_ERR_INVALID_NR,
        TRACE_LINE_ERR_INVALID_PFLAGS,
        TRACE_LINE_ERR_INVALID_FLAGS1,
        TRACE_LINE_ERR_INVALID_ORDER,
        TRACE_LINE_ERR_PA_OVERFLOW,
        TRACE_LINE_ERR_VA_OVERFLOW,
        TRACE_LINE_STATUS_COUNT,
    };

    static const char *
    trace_line_status_str(trace_line_status_t status);

    void
    destroy_v2p_table();
    bool
    record_page_mapping(uint64_t timestamp_us, uint64_t aligned_vaddr,
                        uint64_t aligned_paddr, uint64_t page_count, bool is_huge);
    void
    emit_event(uint64_t timestamp, uint64_t va, uint64_t pa, uint64_t pages,
               v2p_tracefs_event_type_t type);
    void
    flush_out_buf();
    trace_line_status_t
    process_trace_line(const char *line);
    trace_line_status_t
    record_parse_error(trace_line_status_t status);

    // On 64-bit x86-64 and AArch64, one Page Middle Directory (PMD) huge page covers
    // one full leaf page table of 8-byte entries: page_size_ / 8 base pages (512 for
    // 4 KB base pages, 2048 for 16 KB pages, 8192 for 64 KB pages).
    uint64_t
    pmd_pages() const
    {
        return page_size_ / sizeof(uint64_t);
    }
    uint64_t
    pmd_size() const
    {
        return pmd_pages() * page_size_;
    }
    // Linux tracks contiguous multi-page allocations by their "order", defined as
    // log2(number of base pages) (for example, order 9 = 512 base pages = 2 MB on 4 KB
    // pages). Since each 64-bit page-table entry is 8 bytes (2^3), a PMD covers
    // page_size_ / 8 base pages, giving order = page_shift_ - 3. The >= 3 check guards
    // against unsigned underflow when page_shift_ is still uninitialized (0).
    uint64_t
    pmd_order() const
    {
        return page_shift_ >= 3 ? page_shift_ - 3 : 0;
    }

    static constexpr size_t OUT_BUF_CAP = 128;

    pid_t target_pid_ = 0;
    // Host OS base page size in bytes, detected at startup via dr_page_size(). Kept per
    // instance so unit tests can exercise multiple page sizes on one host.
    uint64_t page_size_ = 0;
    // Base-2 logarithm of page_size_ (for example, 12 for 4 KB pages), derived directly
    // from page_size_ and used to shift away within-page byte offset bits when computing
    // page numbers.
    uint64_t page_shift_ = 0;
    // Kernel TID of the background trace_pipe reader thread (set once by the reader
    // thread on startup and only read on that thread).
    pid_t reader_tid_ = 0;
    // Offset added to tracefs clock microseconds to match DR's UTC/FILETIME epoch
    // (computed at startup).
    uint64_t clock_offset_us_ = 0;
    // Base of the kernel's struct page array (vmemmap), may be randomized by KASLR
    // (detected at startup).
    uint64_t vmemmap_base_ = 0;
    // Byte size of the running kernel's struct page descriptor (detected at startup).
    uint64_t struct_page_size_ = 0;
    // Kernel mm_struct * address-space pointer of target_pid_ (detected at startup).
    uint64_t tracked_mm_ = 0;
    file_t out_file_ = INVALID_FILE;
    drmemtrace_write_file_func_t write_file_func_ = nullptr;
    drmemtrace_close_file_func_t close_file_func_ = nullptr;
    v2p_tracefs_event_t out_buf_[OUT_BUF_CAP] = {};
    size_t out_buf_count_ = 0;
    bool write_failed_ = false;
    uint64_t parse_error_counts_[TRACE_LINE_STATUS_COUNT] = { };
    std::atomic<bool> running_ { false };

    // Tracks the current virtual-to-physical mapping (keyed by vaddr >> page_shift_).
    // Only changes to these mappings are recorded in raw/v2p.bin. Stored physical page
    // addresses set bit 0 so physical address 0 is distinct from a lookup miss. Bit 1
    // records whether the page is currently mapped as a PMD huge page.
    hashtable_t v2p_table_ = {};
    bool v2p_table_initialized_ = false;
};

} // namespace drmemtrace
} // namespace dynamorio

#endif /* _V2P_TRACKER_H_ */
