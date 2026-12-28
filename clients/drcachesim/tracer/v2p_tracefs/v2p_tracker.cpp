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

#include <errno.h>
#include <string.h>

namespace dynamorio {
namespace drmemtrace {
namespace {

/***************************************************************************
 * Trace-Line Parsing Helpers
 */

// On Linux 6.6+, PG_head is fixed at bit 6 of struct folio::flags (offset 0), and for
// head folios the allocation order is stored in the low byte of _flags_1 (at offset
// sizeof(struct page)).
constexpr uint64_t FOLIO_HEAD_BIT = 1ULL << 6;
constexpr uint64_t FOLIO_ORDER_MASK = 0xffULL;

// Encoded tag bits in v2p_table_ physical page values (all physical pages are at least
// 4 KB aligned, so the low 12 bits are always free).
constexpr uint64_t V2P_TABLE_PRESENT_BIT = 1ULL << 0;
constexpr uint64_t V2P_TABLE_HUGE_BIT = 1ULL << 1;

// Parses an unsigned 64-bit integer value following whitespace-bounded key in line,
// rejecting trailing non-whitespace characters and uint64_t overflow.
bool
extract_u64_field(const char *line, const char *key, uint64_t &out, int base,
                  const char *search_start)
{
    const size_t key_len = strlen(key);
    for (const char *pos = search_start; (pos = strstr(pos, key)) != nullptr; ++pos) {
        if (pos > line && *(pos - 1) != ' ' && *(pos - 1) != '\t')
            continue;
        const char *p = pos + key_len;
        const bool has_hex_prefix = p[0] == '0' && (p[1] == 'x' || p[1] == 'X');
        const bool is_hex = (base == 16) || (base == 0 && has_hex_prefix);
        if (is_hex && has_hex_prefix)
            p += 2;
        const uint64_t radix = is_hex ? 16 : 10;
        uint64_t val = 0;
        const char *digits_start = p;
        for (; *p != '\0' && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r'; ++p) {
            uint64_t digit = 0;
            if (*p >= '0' && *p <= '9')
                digit = static_cast<uint64_t>(*p - '0');
            else if (is_hex && *p >= 'a' && *p <= 'f')
                digit = static_cast<uint64_t>(*p - 'a' + 10);
            else if (is_hex && *p >= 'A' && *p <= 'F')
                digit = static_cast<uint64_t>(*p - 'A' + 10);
            else
                return false;
            if (val > (UINT64_MAX - digit) / radix)
                return false;
            val = val * radix + digit;
        }
        if (p == digits_start)
            return false;
        out = val;
        return true;
    }
    return false;
}

// Parses Linux ftrace's default trace_pipe line header:
//   <comm>-<tid> [<cpu>] <flags> <secs>.<usecs>: <event_name>: <args>
// (see Linux Documentation/trace/ftrace.rst). Extracts tid_out (0 if absent),
// timestamp_us_out (kernel clock microseconds), event_name_out/event_len_out, and
// args_out (pointing immediately after "<event_name>:").
bool
parse_ftrace_header(const char *line, pid_t &tid_out, uint64_t &timestamp_us_out,
                    const char *&event_name_out, size_t &event_len_out,
                    const char *&args_out)
{
    for (const char *p = line; (p = strstr(p, ": ")) != nullptr; p += 2) {
        // Check that "<event_name>:" immediately follows ": ".
        const char *event_name = p + 2;
        const char *event_end = event_name;
        while (*event_end != '\0' && *event_end != ':' && *event_end != ' ' &&
               *event_end != '\t') {
            ++event_end;
        }
        if (event_end == event_name || *event_end != ':')
            continue;

        // Check that "<secs>.<usecs>" immediately precedes ": " after whitespace.
        const char *timestamp_space =
            static_cast<const char *>(memrchr(line, ' ', static_cast<size_t>(p - line)));
        if (timestamp_space == nullptr)
            continue;
        const char *timestamp_start = timestamp_space + 1;
        const char *dot = nullptr;
        bool timestamp_valid = (timestamp_start < p);
        for (const char *c = timestamp_start; c < p; ++c) {
            if (*c == '.') {
                if (dot != nullptr) {
                    timestamp_valid = false;
                    break;
                }
                dot = c;
            } else if (*c < '0' || *c > '9') {
                timestamp_valid = false;
                break;
            }
        }
        // Linux ftrace's trace_print_time() always formats microseconds with %06lu.
        if (!timestamp_valid || dot == nullptr || dot == timestamp_start ||
            p - (dot + 1) != 6) {
            continue;
        }

        // Require "[<cpu>]" before the timestamp so a weird <comm> cannot false-match.
        const char *bracket = static_cast<const char *>(
            memrchr(line, '[', static_cast<size_t>(timestamp_space - line)));
        if (bracket == nullptr || bracket[1] < '0' || bracket[1] > '9')
            continue;

        uint64_t secs = 0;
        bool secs_overflow = false;
        for (const char *c = timestamp_start; c < dot; ++c) {
            const uint64_t digit = static_cast<uint64_t>(*c - '0');
            if (secs > (UINT64_MAX - digit) / 10ULL) {
                secs_overflow = true;
                break;
            }
            secs = secs * 10ULL + digit;
        }
        if (secs_overflow)
            continue;
        uint64_t usecs = 0;
        for (const char *c = dot + 1; c < p; ++c)
            usecs = usecs * 10ULL + static_cast<uint64_t>(*c - '0');
        if (secs > (UINT64_MAX - usecs) / 1000000ULL)
            continue;

        // Extract <tid> from "<comm>-<tid> [<cpu>]" if present.
        tid_out = 0;
        const char *dash = static_cast<const char *>(
            memrchr(line, '-', static_cast<size_t>(bracket - line)));
        int parsed_tid = 0;
        if (dash != nullptr && dash[1] >= '0' && dash[1] <= '9' &&
            dr_sscanf(dash + 1, "%d", &parsed_tid) == 1) {
            tid_out = parsed_tid;
        }

        timestamp_us_out = secs * 1000000ULL + usecs;
        event_name_out = event_name;
        event_len_out = static_cast<size_t>(event_end - event_name);
        args_out = event_end + 1;
        return true;
    }
    return false;
}

// Returns true if event_name[0..event_len) (followed by ':') equals
// "<prefix><target_pid>".
bool
matches_pid_probe(const char *event_name, size_t event_len, const char *prefix,
                  pid_t target_pid)
{
    const size_t prefix_len = strlen(prefix);
    if (event_len <= prefix_len || strncmp(event_name, prefix, prefix_len) != 0)
        return false;
    const char *pid_str = event_name + prefix_len;
    if (pid_str[0] < '0' || pid_str[0] > '9')
        return false;
    int pid = 0;
    char colon = '\0';
    return dr_sscanf(pid_str, "%d%c", &pid, &colon) == 2 && pid == target_pid &&
        colon == ':';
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
// V2P_TRACEFS_EVENT_MAP (or V2P_TRACEFS_EVENT_MAP_HUGE when is_huge is set) event
// whenever at least one covered base page changed physical frame or huge-page status.
bool
v2p_tracker_t::record_page_mapping(uint64_t timestamp_us, uint64_t aligned_vaddr,
                                   uint64_t aligned_paddr, uint64_t page_count,
                                   bool is_huge)
{
    if (page_count == 0 || page_size_ == 0 || !v2p_table_initialized_)
        return false;
    const uint64_t max_page_span = UINT64_MAX / page_size_;
    if (page_count - 1 > max_page_span)
        return false;
    const uint64_t span_bytes = (page_count - 1) * page_size_;
    if (aligned_vaddr > UINT64_MAX - span_bytes ||
        aligned_paddr > UINT64_MAX - span_bytes) {
        return false;
    }
    const uint64_t tag_bits = V2P_TABLE_PRESENT_BIT | (is_huge ? V2P_TABLE_HUGE_BIT : 0);
    bool changed = false;
    for (uint64_t i = 0; i < page_count; ++i) {
        uint64_t va = aligned_vaddr + i * page_size_;
        uint64_t pa = aligned_paddr + i * page_size_;
        void *encoded_pa = reinterpret_cast<void *>(pa | tag_bits);
        void *prev = drhashtable_add_replace(
            &v2p_table_, reinterpret_cast<void *>(va >> page_shift_), encoded_pa);
        if (prev != encoded_pa)
            changed = true;
    }
    if (changed) {
        emit_event(timestamp_us, aligned_vaddr, aligned_paddr, page_count,
                   is_huge ? V2P_TRACEFS_EVENT_MAP_HUGE : V2P_TRACEFS_EVENT_MAP);
    }
    return true;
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
    uint64_t total_parse_errors = 0;
    for (int i = TRACE_LINE_ERR_MALFORMED_HEADER; i < TRACE_LINE_STATUS_COUNT; ++i)
        total_parse_errors += parse_error_counts_[i];
    if (total_parse_errors > 0) {
        dr_fprintf(STDERR, "v2p_tracker: %llu trace-line parse error(s)\n",
                   static_cast<unsigned long long>(total_parse_errors));
        for (int i = TRACE_LINE_ERR_MALFORMED_HEADER; i < TRACE_LINE_STATUS_COUNT; ++i) {
            if (parse_error_counts_[i] > 0) {
                const auto status = static_cast<trace_line_status_t>(i);
                dr_fprintf(STDERR, "  %s: %llu\n", trace_line_status_str(status),
                           static_cast<unsigned long long>(parse_error_counts_[i]));
            }
        }
    }
    out_buf_count_ = 0;
    write_failed_ = false;
    memset(parse_error_counts_, 0, sizeof(parse_error_counts_));
}

const char *
v2p_tracker_t::trace_line_status_str(trace_line_status_t status)
{
    switch (status) {
    case TRACE_LINE_OK: return "ok";
    case TRACE_LINE_FILTERED: return "filtered";
    case TRACE_LINE_ERR_MALFORMED_HEADER: return "malformed ftrace header";
    case TRACE_LINE_ERR_INVALID_MM: return "missing or invalid mm field";
    case TRACE_LINE_ERR_INVALID_PAGE: return "missing or invalid page field";
    case TRACE_LINE_ERR_UNINITIALIZED_STRUCT_PAGE:
        return "uninitialized struct_page_size_";
    case TRACE_LINE_ERR_PAGE_OUT_OF_RANGE: return "page pointer below vmemmap_base_";
    case TRACE_LINE_ERR_PAGE_MISALIGNED: return "misaligned page pointer";
    case TRACE_LINE_ERR_INVALID_VADDR: return "missing or invalid vaddr field";
    case TRACE_LINE_ERR_UNINITIALIZED_PAGE_SIZE: return "uninitialized page_size_";
    case TRACE_LINE_ERR_INVALID_NR: return "missing or out-of-range nr field";
    case TRACE_LINE_ERR_INVALID_PFLAGS: return "missing or invalid pflags field";
    case TRACE_LINE_ERR_INVALID_FLAGS1: return "missing or invalid flags1 field";
    case TRACE_LINE_ERR_INVALID_ORDER: return "out-of-range folio order";
    case TRACE_LINE_ERR_PA_OVERFLOW: return "physical address overflow";
    case TRACE_LINE_ERR_VA_OVERFLOW: return "virtual address overflow";
    case TRACE_LINE_STATUS_COUNT: break;
    }
    return "unknown parse error";
}

v2p_tracker_t::trace_line_status_t
v2p_tracker_t::record_parse_error(trace_line_status_t status)
{
    if (status < TRACE_LINE_STATUS_COUNT)
        ++parse_error_counts_[status];
    return status;
}

// Parses one Linux ftrace trace_pipe event line in ftrace's default text format
// (<comm>-<tid> [<cpu>] <flags> <secs>.<usecs>: <event_name>: <key=value ...>; see
// Linux Documentation/trace/ftrace.rst), filters to tracked_mm_, converts page= to its
// physical frame, and records any changed translations.
//
// Currently supported tracefs kprobes and tracepoints (each entry lists the hooked
// kernel function or tracepoint, our probe name, and its expected key=value args):
//   - folio_add_new_anon_rmap (probe name: anon_rmap_new_<pid>)
//       Args: page=<hex> mm=<hex> vaddr=<hex> pflags=<hex> flags1=<hex>
//     Runs on newly allocated, unmapped anonymous folios (demand faults, CoW,
//     khugepaged/MADV_COLLAPSE THP collapses, and fresh sub-PMD multi-size folio
//     faults), capturing folio->flags as pflags= and folio->_flags_1 as flags1=.
//   - folio_add_anon_rmap_ptes (probe name: anon_rmap_ptes_<pid>)
//       Args: page=<hex> mm=<hex> vaddr=<hex> nr=<dec>
//     Linux 6.8+ splits reverse-mapping by page-table level. This function accounts nr
//     RMAP_LEVEL_PTE leaf mappings (swap-in, migration, KSM, remapping existing
//     multi-size folios, and splitting a PMD huge page into base PTEs), so it is never
//     a PMD huge page even when nr == pmd_pages().
//   - folio_add_anon_rmap_pmd (probe name: anon_rmap_pmd_<pid>)
//       Args: page=<hex> mm=<hex> vaddr=<hex>
//     Accounts an RMAP_LEVEL_PMD mapping of HPAGE_PMD_NR pages for existing anonymous
//     PMD folios (such as PMD migration), so the kernel only invokes it when installing
//     a hardware PMD huge page.
v2p_tracker_t::trace_line_status_t
v2p_tracker_t::process_trace_line(const char *line)
{
    pid_t line_tid = 0;
    uint64_t raw_timestamp_us = 0;
    const char *event_name = nullptr;
    size_t event_len = 0;
    const char *args = nullptr;
    if (!parse_ftrace_header(line, line_tid, raw_timestamp_us, event_name, event_len,
                             args)) {
        return record_parse_error(TRACE_LINE_ERR_MALFORMED_HEADER);
    }

    // Ignore any page faults generated by the reader thread itself.
    if (reader_tid_ > 0 && line_tid == reader_tid_)
        return TRACE_LINE_FILTERED;

    // Skip events that do not match one of our probes registered for target_pid_.
    const bool is_pmd =
        matches_pid_probe(event_name, event_len, "anon_rmap_pmd_", target_pid_);
    const bool is_ptes = !is_pmd &&
        matches_pid_probe(event_name, event_len, "anon_rmap_ptes_", target_pid_);
    const bool is_new = !is_pmd && !is_ptes &&
        matches_pid_probe(event_name, event_len, "anon_rmap_new_", target_pid_);
    if (!is_pmd && !is_ptes && !is_new)
        return TRACE_LINE_FILTERED;

    uint64_t timestamp_us = raw_timestamp_us + clock_offset_us_;

    // Filter events to only those affecting tracked_mm_ (kprobes fire system-wide, and
    // khugepaged runs under its own PID).
    uint64_t mm = 0;
    if (!extract_u64_field(line, "mm=", mm, 16, args))
        return record_parse_error(TRACE_LINE_ERR_INVALID_MM);
    if (mm != tracked_mm_)
        return TRACE_LINE_FILTERED;

    uint64_t page_ptr = 0;
    if (!extract_u64_field(line, "page=", page_ptr, 16, args))
        return record_parse_error(TRACE_LINE_ERR_INVALID_PAGE);
    if (struct_page_size_ == 0)
        return record_parse_error(TRACE_LINE_ERR_UNINITIALIZED_STRUCT_PAGE);
    if (page_ptr < vmemmap_base_)
        return record_parse_error(TRACE_LINE_ERR_PAGE_OUT_OF_RANGE);
    if ((page_ptr - vmemmap_base_) % struct_page_size_ != 0)
        return record_parse_error(TRACE_LINE_ERR_PAGE_MISALIGNED);

    uint64_t vaddr = 0;
    if (!extract_u64_field(line, "vaddr=", vaddr, 16, args))
        return record_parse_error(TRACE_LINE_ERR_INVALID_VADDR);

    uint64_t pfn = (page_ptr - vmemmap_base_) / struct_page_size_;
    const uint64_t max_pmd_pages = pmd_pages();
    const uint64_t max_pmd_order = pmd_order();

    // Determine the affected page count and huge-page status from the event.
    bool is_pmd_huge = false;
    uint64_t pages = 1;
    if (is_pmd) {
        if (max_pmd_pages == 0)
            return record_parse_error(TRACE_LINE_ERR_UNINITIALIZED_PAGE_SIZE);
        is_pmd_huge = true;
        pages = max_pmd_pages;
    } else if (is_ptes) {
        uint64_t nr = 0;
        if (!extract_u64_field(line, "nr=", nr, 0, args) || nr == 0 || nr > max_pmd_pages)
            return record_parse_error(TRACE_LINE_ERR_INVALID_NR);
        pages = nr;
    } else {
        uint64_t pflags = 0;
        if (!extract_u64_field(line, "pflags=", pflags, 16, args))
            return record_parse_error(TRACE_LINE_ERR_INVALID_PFLAGS);
        // Order-0 base pages have PG_head clear and keep pages == 1. Only read flags1=
        // when PG_head is set, since on single-page allocations the next descriptor word
        // belongs to an unrelated neighbor page or an unmapped memory hole.
        if (TESTANY(FOLIO_HEAD_BIT, pflags)) {
            uint64_t flags1 = 0;
            if (!extract_u64_field(line, "flags1=", flags1, 16, args))
                return record_parse_error(TRACE_LINE_ERR_INVALID_FLAGS1);
            // Multi-page folios store their log2 order in the low byte of _flags_1.
            uint64_t order = flags1 & FOLIO_ORDER_MASK;
            if (order == 0 || order > max_pmd_order)
                return record_parse_error(TRACE_LINE_ERR_INVALID_ORDER);
            // This branch handles Linux's folio_add_new_anon_rmap(). In this kernel
            // function in particular, any PMD-order folio is guaranteed to be mapped at
            // the PMD level instead of using individual PTEs -- allocations are tested
            // via folio_test_pmd_mappable(). PTE-mapped anonymous memory is allocated
            // via alloc_anon_folio(), which caps orders strictly below PMD_ORDER.
            if (order == max_pmd_order) {
                if (max_pmd_pages == 0)
                    return record_parse_error(TRACE_LINE_ERR_UNINITIALIZED_PAGE_SIZE);
                is_pmd_huge = true;
                pages = max_pmd_pages;
            } else {
                pages = 1ULL << order;
            }
        }
    }

    // Check for malformed or corrupted values before computing addresses.
    uint64_t align_size = is_pmd_huge ? pmd_size() : page_size_;
    if (page_size_ == 0 || align_size == 0)
        return record_parse_error(TRACE_LINE_ERR_UNINITIALIZED_PAGE_SIZE);
    const uint64_t max_pfn = UINT64_MAX / page_size_;
    if (pages - 1 > max_pfn || pfn > max_pfn - (pages - 1))
        return record_parse_error(TRACE_LINE_ERR_PA_OVERFLOW);
    const uint64_t aligned_vaddr = ALIGN_BACKWARD(vaddr, align_size);
    if (aligned_vaddr > UINT64_MAX - (pages - 1) * page_size_)
        return record_parse_error(TRACE_LINE_ERR_VA_OVERFLOW);
    record_page_mapping(timestamp_us, aligned_vaddr,
                        ALIGN_BACKWARD(pfn * page_size_, align_size), pages, is_pmd_huge);
    return TRACE_LINE_OK;
}

} // namespace drmemtrace
} // namespace dynamorio
