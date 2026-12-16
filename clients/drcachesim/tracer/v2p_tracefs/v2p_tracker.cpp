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

#include "v2p_tracker.h"

#include <ctype.h>
#include <errno.h>
#include <string.h>
#include <unistd.h>

namespace dynamorio {
namespace drmemtrace {
namespace {

/***************************************************************************
 * Trace-Line Parsing Helpers
 */

// log2(sizeof(struct page)) for Linux's standard 64-byte struct page descriptor.
constexpr uint64_t STRUCT_PAGE_SHIFT = 6;

constexpr uint64_t KPF_THP_BIT = 1ULL << 22;

// Parses an unsigned 64-bit integer value following whitespace-bounded key in line.
bool
extract_u64_field(const char *line, const char *key, uint64_t &out, int base,
                  const char *search_start)
{
    const size_t key_len = strlen(key);
    for (const char *pos = search_start; (pos = strstr(pos, key)) != nullptr; ++pos) {
        if (pos > line && *(pos - 1) != ' ' && *(pos - 1) != '\t')
            continue;
        const char *start = pos + key_len;
        const bool has_hex_prefix =
            start[0] == '0' && (start[1] == 'x' || start[1] == 'X');
        const bool is_hex = (base == 16) || (base == 0 && has_hex_prefix);
        if (is_hex && has_hex_prefix)
            start += 2;
        const unsigned char first = static_cast<unsigned char>(start[0]);
        if (is_hex ? !isxdigit(first) : !isdigit(first))
            return false;
        unsigned long long val = 0;
        if (dr_sscanf(start, is_hex ? "%llx" : "%llu", &val) != 1)
            return false;
        out = static_cast<uint64_t>(val);
        return true;
    }
    return false;
}

} // namespace

/***************************************************************************
 * Tracker Lifecycle, Trace-Line Parsing & Event Output
 */

void
v2p_tracker_t::destroy_v2p_table()
{
    if (v2p_table_initialized_) {
        drhashtable_delete(&v2p_table_);
        v2p_table_initialized_ = false;
    }
}

// Updates v2p_table_ for [aligned_vaddr, +page_count * page_size_) and writes a
// V2P_TRACEFS_EVENT_MAP event whenever at least one covered base page changed physical
// frame.
void
v2p_tracker_t::record_page_mapping(uint64_t timestamp_us, uint64_t aligned_vaddr,
                                   uint64_t aligned_paddr, uint64_t page_count)
{
    if (page_count == 0 || page_size_ == 0 || !v2p_table_initialized_)
        return;
    bool changed = false;
    for (uint64_t i = 0; i < page_count; ++i) {
        uint64_t va = aligned_vaddr + i * page_size_;
        uint64_t pa = aligned_paddr + i * page_size_;
        // Set bit 0 so physical address 0 is distinct from a lookup miss (NULL); all
        // physical page addresses are page-aligned so bit 0 is always free.
        void *encoded_pa = reinterpret_cast<void *>(pa | 1);
        void *prev = drhashtable_add_replace(
            &v2p_table_, reinterpret_cast<void *>(va >> page_shift_), encoded_pa);
        if (prev != encoded_pa)
            changed = true;
    }
    if (changed) {
        emit_event(timestamp_us, aligned_vaddr, aligned_paddr, page_count,
                   V2P_TRACEFS_EVENT_MAP);
    }
}

// Appends a v2p_tracefs_event_t entry to out_buf_, flushing to out_file_ when the
// batch buffer fills.
void
v2p_tracker_t::emit_event(uint64_t timestamp, uint64_t va, uint64_t pa, uint64_t pages,
                          v2p_tracefs_event_type_t type)
{
    if (out_file_ == INVALID_FILE || write_failed_)
        return;
    out_buf_[out_buf_count_++] = { timestamp, va, pa, pages, type };
    if (out_buf_count_ == OUT_BUF_CAP)
        flush_out_buf();
}

// Flushes buffered v2p_tracefs_event_t entries through write_file_func_, retrying on
// EINTR or short writes so fixed-stride binary events are never misaligned.
void
v2p_tracker_t::flush_out_buf()
{
    if (out_file_ == INVALID_FILE || write_file_func_ == nullptr || write_failed_ ||
        out_buf_count_ == 0) {
        out_buf_count_ = 0;
        return;
    }
    const char *ptr = reinterpret_cast<const char *>(out_buf_);
    size_t rem = out_buf_count_ * sizeof(v2p_tracefs_event_t);
    out_buf_count_ = 0;
    while (rem > 0) {
        errno = 0;
        ssize_t n = write_file_func_(out_file_, ptr, rem);
        // Direct DR syscalls return -EINTR; custom write callbacks may return -1 with
        // errno set to EINTR.
        if (n == -EINTR || (n < 0 && errno == EINTR))
            continue;
        if (n <= 0) {
            write_failed_ = true;
            dr_fprintf(STDERR,
                       "v2p_tracker: failed to write raw/v2p.bin (ret=%zd, errno=%d); "
                       "stopping further v2p log writes\n",
                       n, errno);
            break;
        }
        ptr += n;
        rem -= static_cast<size_t>(n);
    }
}

// Flushes any remaining events and writes the trailing V2P_TRACEFS_EVENT_END sentinel
// when stopping an active capture, then releases the v2p table and open descriptors.
void
v2p_tracker_t::stop()
{
    const bool was_running = running_.exchange(false, std::memory_order_acq_rel);
    destroy_v2p_table();

    if (out_file_ != INVALID_FILE) {
        if (was_running && !write_failed_) {
            emit_event(0, 0, 0, 0, V2P_TRACEFS_EVENT_END);
            flush_out_buf();
        }
        if (close_file_func_ != nullptr)
            close_file_func_(out_file_);
        out_file_ = INVALID_FILE;
    }
    out_buf_count_ = 0;
    write_failed_ = false;
    if (kpageflags_fd_ >= 0) {
        close(kpageflags_fd_);
        kpageflags_fd_ = -1;
    }
}

// Parses one trace_pipe event line (<comm>-<tid> [<cpu>] <flags> <secs>.<usecs>:
// anon_{new,ptes,pmd}_<pid>: ...), filters by tracked_mm_, converts page= to its
// physical frame via vmemmap_base_, and records any changed translations.
void
v2p_tracker_t::process_trace_line(const char *line)
{
    // Match ": anon_{new,pmd,ptes}_<target_pid>:" to identify which probe fired.
    bool is_new = false, is_pmd = false, is_ptes = false;
    const char *ev = nullptr;
    static constexpr char PROBE_PREFIX[] = ": anon_";
    static constexpr size_t PROBE_PREFIX_LEN = sizeof(PROBE_PREFIX) - 1;
    for (const char *p = line; (p = strstr(p, PROBE_PREFIX)) != nullptr;
         p += PROBE_PREFIX_LEN) {
        const char *rest = p + PROBE_PREFIX_LEN;
        bool matched_new = false, matched_pmd = false, matched_ptes = false;
        if (strncmp(rest, "new_", 4) == 0) {
            matched_new = true;
            rest += 4;
        } else if (strncmp(rest, "pmd_", 4) == 0) {
            matched_pmd = true;
            rest += 4;
        } else if (strncmp(rest, "ptes_", 5) == 0) {
            matched_ptes = true;
            rest += 5;
        } else {
            continue;
        }
        int pid = 0;
        char colon = '\0';
        if (rest[0] >= '0' && rest[0] <= '9' &&
            dr_sscanf(rest, "%d%c", &pid, &colon) == 2 && pid == target_pid_ &&
            colon == ':') {
            ev = p;
            is_new = matched_new;
            is_pmd = matched_pmd;
            is_ptes = matched_ptes;
            break;
        }
    }
    if (ev == nullptr)
        return;

    // Find the whitespace separating the flags from <secs>.<usecs>: and ignore any
    // page faults generated by the reader thread itself (<comm>-<tid> [<cpu>]).
    const char *timestamp_p =
        static_cast<const char *>(memrchr(line, ' ', static_cast<size_t>(ev - line)));
    if (timestamp_p == nullptr)
        return;
    pid_t rtid = reader_tid_.load(std::memory_order_acquire);
    if (rtid > 0) {
        const char *bracket = static_cast<const char *>(
            memrchr(line, '[', static_cast<size_t>(timestamp_p - line)));
        if (bracket != nullptr) {
            const char *dash = static_cast<const char *>(
                memrchr(line, '-', static_cast<size_t>(bracket - line)));
            int line_tid = 0;
            if (dash != nullptr && dash[1] >= '0' && dash[1] <= '9' &&
                dr_sscanf(dash + 1, "%d", &line_tid) == 1 && line_tid == rtid) {
                return;
            }
        }
    }

    // Parse the <secs>.<usecs>: kernel clock timestamp and convert to DR UTC micros.
    unsigned long long secs = 0, usecs = 0;
    char colon = '\0';
    if (dr_sscanf(timestamp_p + 1, "%llu.%llu%c", &secs, &usecs, &colon) != 3 ||
        colon != ':') {
        return;
    }
    uint64_t timestamp_us = secs * 1000000ULL + usecs + clock_offset_us_;

    // Verify mm == tracked_mm_ and translate page= to its physical frame number.
    uint64_t mm = 0, page_ptr = 0, vaddr = 0;
    if (!extract_u64_field(line, "mm=", mm, 16, ev) || mm != tracked_mm_ ||
        !extract_u64_field(line, "page=", page_ptr, 16, ev) || page_ptr < vmemmap_base_ ||
        !extract_u64_field(line, "vaddr=", vaddr, 16, ev)) {
        return;
    }
    uint64_t pfn = (page_ptr - vmemmap_base_) >> STRUCT_PAGE_SHIFT;
    if (page_size_ == 0 || pfn > UINT64_MAX / page_size_)
        return;

    // Determine how many contiguous base pages this event maps. anon_pmd always maps a
    // full PMD-sized anonymous THP (pmd_pages_ pages). On pre-folio kernels, anon_new
    // provides comp= to distinguish a PMD THP from a base page. On folio kernels,
    // anon_ptes provides nr= for batched base pages. Otherwise (folio anon_new and
    // pre-folio anon_ptes), check KPF_THP in /proc/kpageflags for PMD-aligned mappings.
    uint64_t comp = 0, nr = 1;
    bool is_pmd_thp = is_pmd;
    if (!is_pmd_thp && is_new && !use_folio_anon_) {
        is_pmd_thp = extract_u64_field(line, "comp=", comp, 0, ev) && comp != 0;
    } else if (!is_pmd_thp && (!is_ptes || !extract_u64_field(line, "nr=", nr, 0, ev)) &&
               ALIGNED(vaddr, pmd_size_) && ALIGNED(pfn, pmd_pages_) &&
               kpageflags_fd_ >= 0) {
        uint64_t kpf = 0;
        off_t off = static_cast<off_t>(pfn * sizeof(uint64_t));
        is_pmd_thp = pread(kpageflags_fd_, &kpf, sizeof(kpf), off) == sizeof(kpf) &&
            TESTANY(KPF_THP_BIT, kpf);
    }

    if (!is_pmd_thp && (nr == 0 || nr > pmd_pages_))
        return;
    uint64_t align_size = is_pmd_thp ? pmd_size_ : page_size_;
    uint64_t pages = is_pmd_thp ? pmd_pages_ : nr;
    record_page_mapping(timestamp_us, ALIGN_BACKWARD(vaddr, align_size),
                        ALIGN_BACKWARD(pfn * page_size_, align_size), pages);
}

} // namespace drmemtrace
} // namespace dynamorio
