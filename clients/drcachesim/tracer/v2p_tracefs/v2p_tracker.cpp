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

#include <algorithm>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string_view>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

namespace dynamorio {
namespace drmemtrace {
namespace {

/***************************************************************************
 * Pagemap, Tracefs Control & Output Record Helpers
 */

// `log2(sizeof(struct page))` for Linux's standard 64-byte `struct page` descriptor.
constexpr uint64_t STRUCT_PAGE_SHIFT = 6;
constexpr uint64_t STRUCT_PAGE_SIZE = 1ULL << STRUCT_PAGE_SHIFT;

// Offset between Unix epoch (1970) and Windows FILETIME epoch (1601) used by DR
// raw trace timestamps (`instru_t::get_timestamp()`).
constexpr uint64_t DR_UTC_TO_EPOCH_MICROS = 11644473600ULL * 1000000ULL;

// `/proc/<pid>/pagemap` entry bits, `/proc/kpageflags` (`KPF_THP`) bit mask, and
// canonical kernel address / physical-address bounds.
constexpr uint64_t PAGEMAP_PRESENT_BIT = 1ULL << 63;
constexpr uint64_t PAGEMAP_PFN_MASK = (1ULL << 55) - 1;
constexpr uint64_t KPF_THP_BIT = 1ULL << 22;
constexpr uint64_t KERNEL_ADDR_SIGN_BIT = 1ULL << 63;
constexpr uint64_t MAX_VALID_PFN = 1ULL << 52;
constexpr long MAX_SYSCALL_ERRNO = 4095L;

// Buffer sizes and polling intervals for calibration, `/proc/<pid>/smaps` parsing, and
// `trace_pipe` draining.
constexpr size_t CALIBRATION_READ_CHUNK_BYTES = 4096;
constexpr size_t SMAPS_LINE_BUF_BYTES = 512;
constexpr size_t TID_BUF_BYTES = 32;
constexpr int PIPE_POLL_TIMEOUT_MS = 10;

// Writes `val` to a tracefs control file at `path` (truncating or appending).
bool
write_tracefs_file(const std::string &path, std::string_view val, bool append = false)
{
    int fd = open(path.c_str(), O_WRONLY | (append ? O_APPEND : O_TRUNC) | O_CLOEXEC);
    if (fd < 0)
        return false;
    ssize_t n = write(fd, val.data(), val.size());
    close(fd);
    return n == static_cast<ssize_t>(val.size());
}

// Default POSIX file callbacks used by standalone unit tests (`init_for_testing`) where
// DynamoRIO's internal file-descriptor table is not initialized.
file_t
posix_open_file(const char *fname, uint mode_flags)
{
    int flags = O_WRONLY | O_CREAT | O_CLOEXEC;
    flags |= TESTANY(DR_FILE_WRITE_REQUIRE_NEW, mode_flags) ? O_EXCL : O_TRUNC;
    return open(fname, flags, 0644);
}

ssize_t
posix_write_file(file_t f, const void *buf, size_t count)
{
    return write(f, buf, count);
}

void
posix_close_file(file_t f)
{
    close(f);
}

// Allocates one temporary anonymous page via raw `SYS_mmap` (bypassing DR's heap
// and syscall wrappers); returns `nullptr` on raw kernel `-errno` (`-4095..-1`).
void *
mmap_temp_page(uint64_t page_size, int prot)
{
    long ret =
        syscall(SYS_mmap, nullptr, page_size, prot, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return (ret <= 0 && ret >= -MAX_SYSCALL_ERRNO) ? nullptr
                                                   : reinterpret_cast<void *>(ret);
}

// Reads `/proc/<pid>/pagemap` for `vaddr` and returns its resident PFN, or 0 if absent.
uint64_t
lookup_pagemap_pfn(pid_t pid, uint64_t vaddr, uint64_t page_size)
{
    int fd =
        open(("/proc/" + std::to_string(pid) + "/pagemap").c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return 0;
    uint64_t entry = 0;
    off_t off = static_cast<off_t>((vaddr / page_size) * sizeof(uint64_t));
    bool ok = pread(fd, &entry, sizeof(entry), off) == sizeof(entry) &&
        TESTANY(PAGEMAP_PRESENT_BIT, entry);
    close(fd);
    return ok ? (entry & PAGEMAP_PFN_MASK) : 0;
}

// Parses an unsigned 64-bit integer value following whitespace-bounded `key` in `line`.
bool
extract_u64_field(const char *line, const char *key, uint64_t &out, int base,
                  const char *search_start)
{
    const size_t key_len = strlen(key);
    for (const char *pos = search_start; (pos = strstr(pos, key)) != nullptr; ++pos) {
        if (pos > line && *(pos - 1) != ' ' && *(pos - 1) != '\t')
            continue;
        const char *start = pos + key_len;
        const char *fmt =
            (base == 16 ||
             (base == 0 && start[0] == '0' && (start[1] == 'x' || start[1] == 'X')))
            ? "%llx"
            : "%llu";
        unsigned long long val = 0;
        if (dr_sscanf(start, fmt, &val) != 1)
            return false;
        out = static_cast<uint64_t>(val);
        return true;
    }
    return false;
}

} // namespace

/***************************************************************************
 * Tracker Lifecycle & Tracefs Instance Setup
 */

void
v2p_tracker_t::destroy_page_table()
{
    if (page_table_initialized_) {
        drhashtable_delete(&current_page_table_);
        page_table_initialized_ = false;
    }
}

bool
v2p_tracker_t::tracefs_setup_failed()
{
    cleanup_kernel_tracing();
    destroy_page_table();
    out_buf_count_ = 0;
    if (out_file_ != INVALID_FILE) {
        close_file_func_(out_file_);
        out_file_ = INVALID_FILE;
    }
    return false;
}

bool
v2p_tracker_t::register_probe(const std::string &kprobe_events_path,
                              const std::string &suffix, const std::string &base,
                              const std::string &def)
{
    std::string name = base + suffix;
    if (!write_tracefs_file(kprobe_events_path, "p:kprobes/" + name + " " + def + "\n",
                            /*append=*/true)) {
        return false;
    }
    registered_probes_.push_back(name);
    return true;
}

bool
v2p_tracker_t::start(pid_t pid, const std::string &output_path, uint32_t buffer_size_kb,
                     drmemtrace_open_file_func_t open_file_func,
                     drmemtrace_write_file_func_t write_file_func,
                     drmemtrace_close_file_func_t close_file_func)
{
    stop();
    destroy_page_table();
    target_pid_ = pid;
    vmemmap_base_ = 0;
    tracked_mm_ = 0;
    out_buf_count_ = 0;
    open_file_func_ = open_file_func;
    write_file_func_ = write_file_func;
    close_file_func_ = close_file_func;
    pipe_remainder_len_ = 0;

    if (open_file_func_ == nullptr || write_file_func_ == nullptr ||
        close_file_func_ == nullptr) {
        return false;
    }

    // Query the dynamic OS base page size (e.g., 4 KB or 64 KB on ARM64) and PMD THP
    // span (`page_size / 8` PTE entries per PMD page table = 2 MB on 4 KB, 512 MB on
    // 64 KB), and require at least Linux version 5.4.
    page_size_ = dr_page_size();
    if (page_size_ < sizeof(uint64_t) || !IS_POWER_OF_2(page_size_))
        return false;
    pmd_pages_ = page_size_ / sizeof(uint64_t);
    pmd_size_ = pmd_pages_ * page_size_;
    int kmaj = 0, kmin = 0;
    struct utsname uts = {};
    if (uname(&uts) != 0 || sscanf(uts.release, "%d.%d", &kmaj, &kmin) != 2 ||
        (kmaj < 5 || (kmaj == 5 && kmin < 4))) {
        return false;
    }

    // Locate the mounted tracefs root directory (`instances` support required).
    struct stat st = {};
    if (stat("/sys/kernel/tracing/instances", &st) == 0)
        tracefs_root_ = "/sys/kernel/tracing";
    else if (stat("/sys/kernel/debug/tracing/instances", &st) == 0)
        tracefs_root_ = "/sys/kernel/debug/tracing";
    else
        return false;

    // Open `raw/v2p.bin` through the replaceable `drmemtrace` file callback so custom
    // storage backends receive the binary mapping stream.
    out_file_ = open_file_func_(output_path.c_str(),
                                DR_FILE_WRITE_OVERWRITE IF_UNIX(| DR_FILE_CLOSE_ON_FORK));
    if (out_file_ == INVALID_FILE)
        return false;

    // Pre-clean any leftover instance or kprobes from a recycled PID killed via
    // `SIGKILL`, then create a fresh isolated tracefs instance directory.
    const std::string sfx = "_" + std::to_string(pid);
    instance_dir_ = tracefs_root_ + "/instances/drmemtrace_v2p" + sfx;
    notrace_pid_path_ = instance_dir_ + "/set_event_notrace_pid";
    registered_probes_ = { "anon_new" + sfx, "anon_ptes" + sfx, "anon_pmd" + sfx };
    kernel_tracing_active_ = true;
    cleanup_kernel_tracing();
    kernel_tracing_active_ = true;
    if (mkdir(instance_dir_.c_str(), 0755) != 0 && errno != EEXIST)
        return tracefs_setup_failed();

    // Configure the instance ring buffer: use `CLOCK_TAI` on Linux 5.19+ (unaffected by
    // NTP slew) or `CLOCK_MONOTONIC`, and track child threads via `event-fork`.
    // Scope events by matching the traced process's kernel address space (`mm_struct *`)
    // on each probe rather than `set_event_pid`: `set_event_pid` misses background
    // `khugepaged` kernel-thread collapses because `khugepaged` runs under its own PID,
    // whereas matching `mm == tracked_mm_` records `khugepaged` activity on our process
    // while still ignoring all other processes.
    const bool use_tai = kmaj > 5 || (kmaj == 5 && kmin >= 19);
    if (!write_tracefs_file(instance_dir_ + "/trace_clock", use_tai ? "tai" : "mono") ||
        (buffer_size_kb > 0 &&
         !write_tracefs_file(instance_dir_ + "/buffer_size_kb",
                             std::to_string(buffer_size_kb))) ||
        !write_tracefs_file(instance_dir_ + "/options/event-fork", "1")) {
        return tracefs_setup_failed();
    }

    // Measure the offset from tracefs timestamps to DR's UTC/FILETIME microsecond clock.
    struct timespec clk_ts = {}, real_ts = {};
    if (clock_gettime(use_tai ? CLOCK_TAI : CLOCK_MONOTONIC, &clk_ts) != 0 ||
        clock_gettime(CLOCK_REALTIME, &real_ts) != 0) {
        return tracefs_setup_failed();
    }
    clock_offset_us_ = (real_ts.tv_sec * 1000000ULL + real_ts.tv_nsec / 1000ULL +
                        DR_UTC_TO_EPOCH_MICROS) -
        (clk_ts.tv_sec * 1000000ULL + clk_ts.tv_nsec / 1000ULL);

    // Register kprobes for all anonymous page-table installations:
    //   - anon_new (folio_add_new_anon_rmap, or legacy page_add_new_anon_rmap):
    //     newly allocated anonymous memory, covering base-page and PMD THP first-touch
    //     demand faults, Copy-on-Write allocations, and background khugepaged (or
    //     MADV_COLLAPSE) PMD THP collapses. There is no separate khugepaged probe
    //     because khugepaged allocates a fresh PMD huge page, copies the constituent
    //     base pages into it, and registers it through this same entry point from the
    //     khugepaged kernel thread (captured via the mm == tracked_mm_ filter below).
    //   - anon_ptes (folio_add_anon_rmap_ptes, or legacy page_add_anon_rmap) and
    //     anon_pmd (folio_add_anon_rmap_pmd): already-allocated anonymous base pages
    //     or PMD THPs being mapped into the page table (such as swap-in, KSM
    //     deduplication, or remapping an existing PMD THP across fork or migration).
    // On Linux 6.1+ (Maple Tree VMA layout), `vm_area_struct::vm_mm` is at `+16`; on
    // Linux 5.4-5.19 (rbtree VMA layout), `vm_area_struct::vm_mm` is at `+64`.
    const std::string mm_off = (kmaj > 6 || (kmaj == 6 && kmin >= 1)) ? "+16" : "+64";
    const std::string kp = tracefs_root_ + "/kprobe_events";
    use_folio_anon_ =
        register_probe(kp, sfx, "anon_new",
                       "folio_add_new_anon_rmap page=$arg1:x64 mm=" + mm_off +
                           "($arg2):x64 vaddr=$arg3:x64");
    if (use_folio_anon_) {
        if (!register_probe(kp, sfx, "anon_ptes",
                            "folio_add_anon_rmap_ptes page=$arg2:x64 mm=" + mm_off +
                                "($arg4):x64 vaddr=$arg5:x64 nr=$arg3:u32") ||
            !register_probe(kp, sfx, "anon_pmd",
                            "folio_add_anon_rmap_pmd page=$arg2:x64 mm=" + mm_off +
                                "($arg3):x64 vaddr=$arg4:x64")) {
            return tracefs_setup_failed();
        }
    } else if (!register_probe(kp, sfx, "anon_new",
                               "page_add_new_anon_rmap page=$arg1:x64 mm=" + mm_off +
                                   "($arg2):x64 vaddr=$arg3:x64 comp=$arg4:u8") ||
               !register_probe(kp, sfx, "anon_ptes",
                               "page_add_anon_rmap page=$arg1:x64 mm=" + mm_off +
                                   "($arg2):x64 vaddr=$arg3:x64")) {
        return tracefs_setup_failed();
    }
    kpageflags_fd_ = open("/proc/kpageflags", O_RDONLY | O_CLOEXEC);

    // Open `trace_pipe` for non-blocking reads and calibrate both `vmemmap_base_` and
    // `tracked_mm_` before enabling live collection.
    trace_pipe_fd_ =
        open((instance_dir_ + "/trace_pipe").c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (trace_pipe_fd_ < 0 || !calibrate_vmemmap_base())
        return tracefs_setup_failed();

    // Install kernel-side `mm == tracked_mm_` filters on all registered probes and turn
    // on ring-buffer recording BEFORE scanning `/proc/<pid>/pagemap` so any concurrent
    // page fault or `khugepaged` THP collapse during the scan is captured.
    char mm_flt[64];
    dr_snprintf(mm_flt, BUFFER_SIZE_ELEMENTS(mm_flt), "mm == 0x%" PRIx64, tracked_mm_);
    NULL_TERMINATE_BUFFER(mm_flt);
    for (const std::string &p : registered_probes_) {
        std::string ev = instance_dir_ + "/events/kprobes/" + p;
        if (!write_tracefs_file(ev + "/filter", mm_flt) ||
            !write_tracefs_file(ev + "/enable", "1")) {
            return tracefs_setup_failed();
        }
    }
    if (!write_tracefs_file(instance_dir_ + "/tracing_on", "1"))
        return tracefs_setup_failed();

    drhashtable_init_ex(&current_page_table_, PAGE_TABLE_INIT_BITS, HASH_INTPTR,
                        /*str_dup=*/false, /*synch=*/false, nullptr, nullptr, nullptr);
    page_table_initialized_ = true;
    snapshot_pagemap();

    // Spawn the background client reader thread to drain trace_pipe_fd_ continuously.
    reader_tid_.store(0, std::memory_order_relaxed);
    stop_requested_.store(false, std::memory_order_relaxed);
    thread_drained_.store(false, std::memory_order_relaxed);
    thread_running_.store(true, std::memory_order_release);
    running_.store(true, std::memory_order_release);
    if (!dr_create_client_thread(&v2p_tracker_t::reader_thread_entry, this)) {
        thread_running_.store(false, std::memory_order_release);
        running_.store(false, std::memory_order_release);
        return tracefs_setup_failed();
    }
    return true;
}

// Calibrates `vmemmap_base_` before live tracing starts:
//   - Why `vmemmap_base_` is needed: hooked kernel MM functions never pass physical RAM
//     addresses; they pass a kernel virtual `struct page *` / `struct folio *` pointer
//     into Linux's flat array of 64-byte page descriptors indexed by physical frame
//     number (`page_ptr = vmemmap_base + pfn * 64`). Because KASLR randomizes where that
//     array starts on every boot, we must measure `vmemmap_base_` at runtime to convert
//     any hooked page pointer into a physical address.
//   - How we measure it: fault one temporary base page on this thread to observe both
//     its kernel page= pointer (from anon_new) and its physical frame number (from
//     /proc/self/pagemap), giving vmemmap_base_ = page_ptr - pfn * 64.
bool
v2p_tracker_t::calibrate_vmemmap_base()
{
    const std::string ev_dir = "/events/kprobes/" + registered_probes_.front();
    const std::string tid_flt =
        "common_pid == " + std::to_string(static_cast<long>(syscall(SYS_gettid)));
    if (!write_tracefs_file(instance_dir_ + ev_dir + "/filter", tid_flt) ||
        !write_tracefs_file(instance_dir_ + ev_dir + "/enable", "1") ||
        !write_tracefs_file(instance_dir_ + "/tracing_on", "1")) {
        return false;
    }

    // Trigger a single write fault, freeze `tracing_on` immediately, and look up
    // the resulting PFN in `/proc/self/pagemap` before unmapping the temporary page.
    void *cal_page = mmap_temp_page(page_size_, PROT_READ | PROT_WRITE);
    uint64_t cal_addr = reinterpret_cast<uint64_t>(cal_page);
    uint64_t cal_pfn = 0;
    if (cal_page != nullptr) {
        *static_cast<volatile uint8_t *>(cal_page) = 1;
        write_tracefs_file(instance_dir_ + "/tracing_on", "0");
        cal_pfn = lookup_pagemap_pfn(getpid(), cal_addr, page_size_);
        syscall(SYS_munmap, cal_page, page_size_);
    } else {
        write_tracefs_file(instance_dir_ + "/tracing_on", "0");
    }
    write_tracefs_file(instance_dir_ + ev_dir + "/enable", "0");
    write_tracefs_file(instance_dir_ + ev_dir + "/filter", "0");

    // Drain `trace_pipe` directly so the temporary calibration page is not recorded in
    // `v2p.bin`.
    char chunk[CALIBRATION_READ_CHUNK_BYTES];
    std::string buf;
    for (ssize_t n = 0; (n = read(trace_pipe_fd_, chunk, sizeof(chunk))) > 0;)
        buf.append(chunk, static_cast<size_t>(n));

    const char *buf_cstr = buf.c_str();
    const uint64_t page_offset = cal_pfn << STRUCT_PAGE_SHIFT;
    uint64_t page = 0, mm = 0, va = 0;
    if (cal_pfn != 0 && extract_u64_field(buf_cstr, "vaddr=", va, 16, buf_cstr) &&
        ALIGN_BACKWARD(va, page_size_) == cal_addr &&
        extract_u64_field(buf_cstr, "page=", page, 16, buf_cstr) &&
        extract_u64_field(buf_cstr, "mm=", mm, 16, buf_cstr) &&
        TESTANY(KERNEL_ADDR_SIGN_BIT, mm)) {
        if (page > page_offset) {
            uint64_t base = page - page_offset;
            if (TESTANY(KERNEL_ADDR_SIGN_BIT, base) && ALIGNED(base, STRUCT_PAGE_SIZE)) {
                vmemmap_base_ = base;
                tracked_mm_ = mm;
            }
        }
    }
    return vmemmap_base_ != 0 && tracked_mm_ != 0;
}

// Snapshots already-resident base-page and PMD THP mappings from `/proc/<pid>/smaps` (or
// `maps`), `/proc/<pid>/pagemap`, and `/proc/kpageflags` at timestamp 0.
void
v2p_tracker_t::snapshot_pagemap()
{
    const std::string proc_dir = "/proc/" + std::to_string(target_pid_);
    FILE *maps = fopen((proc_dir + "/smaps").c_str(), "r");
    const bool have_smaps = (maps != nullptr);
    if (!have_smaps)
        maps = fopen((proc_dir + "/maps").c_str(), "r");
    int pm_fd = open((proc_dir + "/pagemap").c_str(), O_RDONLY | O_CLOEXEC);
    int kpf_fd = open("/proc/kpageflags", O_RDONLY | O_CLOEXEC);

    // Step 1: Collect user-space VMAs and note which VMAs have PMD-mapped THPs in
    // `smaps` (falling back to checking every PMD-sized contiguous run when `smaps` is
    // unavailable).
    struct vma_desc_t {
        uint64_t start = 0;
        uint64_t end = 0;
        bool has_pmd_thp = false;
    };
    std::vector<vma_desc_t> vmas;
    char line[SMAPS_LINE_BUF_BYTES];
    while (maps != nullptr && pm_fd >= 0 && fgets(line, sizeof(line), maps) != nullptr) {
        uint64_t s = 0, e = 0, kb = 0;
        if (isxdigit(static_cast<unsigned char>(line[0])) &&
            sscanf(line, "%" SCNx64 "-%" SCNx64, &s, &e) == 2) {
            // Skip kernel-space pseudo-VMAs such as `[vsyscall]` (high-half addresses).
            if (!TESTANY(KERNEL_ADDR_SIGN_BIT, s) && e > s)
                vmas.push_back({ s, e, !have_smaps });
        } else if (!vmas.empty() &&
                   (strncmp(line, "AnonHugePages:", 14) == 0 ||
                    strncmp(line, "ShmemPmdMapped:", 15) == 0 ||
                    strncmp(line, "FilePmdMapped:", 14) == 0) &&
                   sscanf(strchr(line, ':') + 1, "%" SCNu64, &kb) == 1 && kb > 0) {
            vmas.back().has_pmd_thp = true;
        }
    }

    // Step 2: Read `pagemap` in up to PMD-aligned batches across each VMA so pre-
    // existing PMD THP mappings are recorded as contiguous multi-page spans before
    // falling back to per-page PTE mappings.
    std::vector<uint64_t> entries(pmd_pages_);
    for (const vma_desc_t &vma : vmas) {
        for (uint64_t va = vma.start; va < vma.end;) {
            uint64_t batch_end =
                std::min(vma.end, ALIGN_BACKWARD(va + pmd_size_, pmd_size_));
            ssize_t bytes = pread(
                pm_fd, entries.data(), ((batch_end - va) / page_size_) * sizeof(uint64_t),
                static_cast<off_t>((va / page_size_) * sizeof(uint64_t)));
            if (bytes <= 0)
                break;
            size_t n = static_cast<size_t>(bytes) / sizeof(uint64_t);

            // Check whether this batch is a PMD-aligned run of `pmd_pages_` contiguous
            // PFNs backed by a `KPF_THP` compound page.
            uint64_t base_pfn = entries[0] & PAGEMAP_PFN_MASK;
            uint64_t kpf = 0;
            bool is_pmd_contig = n == pmd_pages_ && ALIGNED(va, pmd_size_) &&
                TESTANY(PAGEMAP_PRESENT_BIT, entries[0]) && base_pfn != 0 &&
                ALIGNED(base_pfn, pmd_pages_);
            for (size_t i = 1; is_pmd_contig && i < pmd_pages_; ++i) {
                is_pmd_contig = TESTANY(PAGEMAP_PRESENT_BIT, entries[i]) &&
                    (entries[i] & PAGEMAP_PFN_MASK) == base_pfn + i;
            }
            if (is_pmd_contig && vma.has_pmd_thp && kpf_fd >= 0 &&
                pread(kpf_fd, &kpf, sizeof(kpf),
                      static_cast<off_t>(base_pfn * sizeof(uint64_t))) == sizeof(kpf) &&
                TESTANY(KPF_THP_BIT, kpf)) {
                record_page_mapping(0, va, base_pfn * page_size_, pmd_pages_);
                va += pmd_size_;
                continue;
            }

            // Otherwise record each resident base page in the batch individually.
            for (size_t i = 0; i < n; ++i) {
                uint64_t pfn = entries[i] & PAGEMAP_PFN_MASK;
                if (TESTANY(PAGEMAP_PRESENT_BIT, entries[i]) && pfn != 0)
                    record_page_mapping(0, va + i * page_size_, pfn * page_size_, 1);
            }
            va += n * page_size_;
        }
    }

    if (kpf_fd >= 0)
        close(kpf_fd);
    if (pm_fd >= 0)
        close(pm_fd);
    if (maps != nullptr)
        fclose(maps);
    flush_out_buf();
}

// Updates current_page_table_ for [aligned_vaddr, +page_count * page_size_) and writes
// a V2P_TRACEFS_EVENT_MAP event whenever at least one covered base page changed
// physical frame.
void
v2p_tracker_t::record_page_mapping(uint64_t timestamp_us, uint64_t aligned_vaddr,
                                   uint64_t aligned_paddr, uint64_t page_count)
{
    if (page_count == 0 || !page_table_initialized_)
        return;
    bool changed = false;
    for (uint64_t i = 0; i < page_count; ++i) {
        uint64_t va = aligned_vaddr + i * page_size_;
        uint64_t pa = aligned_paddr + i * page_size_;
        // Set bit 0 so physical address 0 is distinct from a lookup miss (NULL); all
        // physical page addresses are page-aligned so bit 0 is always free.
        void *encoded_pa = reinterpret_cast<void *>(pa | 1);
        void *prev = drhashtable_add_replace(&current_page_table_,
                                             reinterpret_cast<void *>(va), encoded_pa);
        if (prev != encoded_pa)
            changed = true;
    }
    if (changed) {
        emit_event(timestamp_us, aligned_vaddr, aligned_paddr, page_count,
                   V2P_TRACEFS_EVENT_MAP);
    }
}

// Appends a `v2p_tracefs_event_t` entry to `out_buf_`, flushing to `out_file_` when the
// batch buffer fills.
void
v2p_tracker_t::emit_event(uint64_t ts, uint64_t va, uint64_t pa, uint64_t pages,
                          v2p_tracefs_event_type_t type)
{
    if (out_file_ == INVALID_FILE)
        return;
    out_buf_[out_buf_count_++] = { ts, va, pa, pages, type };
    if (out_buf_count_ == OUT_BUF_CAP)
        flush_out_buf();
}

// Flushes buffered `v2p_tracefs_event_t` entries through `write_file_func_`, preserving
// `errno` across replaceable client file callbacks and retrying on `EINTR` or short
// writes so fixed-stride binary events are never misaligned.
void
v2p_tracker_t::flush_out_buf()
{
    if (out_file_ == INVALID_FILE || write_file_func_ == nullptr || out_buf_count_ == 0) {
        out_buf_count_ = 0;
        return;
    }
    const int saved_errno = errno;
    const char *ptr = reinterpret_cast<const char *>(out_buf_);
    size_t rem = out_buf_count_ * sizeof(v2p_tracefs_event_t);
    out_buf_count_ = 0;
    while (rem > 0) {
        errno = saved_errno;
        ssize_t n = write_file_func_(out_file_, ptr, rem);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        ptr += n;
        rem -= static_cast<size_t>(n);
    }
    errno = saved_errno;
}

// Closes `trace_pipe` and `/proc/kpageflags`, disables events in the isolated instance,
// removes the instance directory, and unregisters this session's kprobe.
void
v2p_tracker_t::cleanup_kernel_tracing()
{
    if (trace_pipe_fd_ >= 0) {
        close(trace_pipe_fd_);
        trace_pipe_fd_ = -1;
    }
    if (kpageflags_fd_ >= 0) {
        close(kpageflags_fd_);
        kpageflags_fd_ = -1;
    }
    if (!kernel_tracing_active_)
        return;

    write_tracefs_file(instance_dir_ + "/tracing_on", "0");
    write_tracefs_file(instance_dir_ + "/events/enable", "0");
    rmdir(instance_dir_.c_str());
    for (const std::string &p : registered_probes_) {
        write_tracefs_file(tracefs_root_ + "/kprobe_events", "-:kprobes/" + p + "\n",
                           /*append=*/true);
    }
    registered_probes_.clear();
    kernel_tracing_active_ = false;
}

// Stops tracefs collection, waits for the reader thread to drain all buffered events,
// removes the kernel instance, and appends the trailing V2P_TRACEFS_EVENT_END sentinel.
void
v2p_tracker_t::stop()
{
    if (!running_.exchange(false, std::memory_order_acq_rel))
        return;

    // If inherited across `fork()`, close local kernel fds without touching the
    // parent process's active tracefs instance or output file handle.
    if (kernel_tracing_active_ && target_pid_ != getpid()) {
        if (trace_pipe_fd_ >= 0)
            close(trace_pipe_fd_);
        if (kpageflags_fd_ >= 0)
            close(kpageflags_fd_);
        trace_pipe_fd_ = -1;
        kpageflags_fd_ = -1;
        out_file_ = INVALID_FILE;
        out_buf_count_ = 0;
        registered_probes_.clear();
        kernel_tracing_active_ = false;
        thread_running_.store(false, std::memory_order_release);
        destroy_page_table();
        return;
    }

    // Freeze new ring-buffer writes first so `drain_pipe()` reaches EOF cleanly.
    if (kernel_tracing_active_)
        write_tracefs_file(instance_dir_ + "/tracing_on", "0");

    // Signal the client reader thread to finish its final drain and exit.
    stop_requested_.store(true, std::memory_order_release);
    if (thread_running_.exchange(false, std::memory_order_acq_rel)) {
        while (!thread_drained_.load(std::memory_order_acquire))
            dr_sleep(1);
        reader_tid_.store(0, std::memory_order_release);
    } else if (kernel_tracing_active_) {
        drain_pipe();
    }

    cleanup_kernel_tracing();
    destroy_page_table();

    // Write the end-of-stream sentinel and flush before closing `raw/v2p.bin`.
    if (out_file_ != INVALID_FILE) {
        emit_event(0, 0, 0, 0, V2P_TRACEFS_EVENT_END);
        flush_out_buf();
        if (close_file_func_ != nullptr)
            close_file_func_(out_file_);
        out_file_ = INVALID_FILE;
    }
}

/***************************************************************************
 * Background Trace-Pipe Reader & Event Parsing
 */

// Reads available non-blocking bytes from `trace_pipe_fd_`, reassembling partial lines
// across reads in `pipe_remainder_` and dispatching each complete line.
void
v2p_tracker_t::drain_pipe()
{
    if (trace_pipe_fd_ < 0)
        return;
    for (;;) {
        size_t avail = PIPE_REMAINDER_CAP - 1 - pipe_remainder_len_;
        if (avail == 0) {
            // Discard an unexpectedly oversized unterminated line rather than stalling.
            pipe_remainder_len_ = 0;
            avail = PIPE_REMAINDER_CAP - 1;
        }
        ssize_t n = read(trace_pipe_fd_, pipe_remainder_ + pipe_remainder_len_, avail);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        pipe_remainder_len_ += static_cast<size_t>(n);

        size_t pos = 0;
        while (pos < pipe_remainder_len_) {
            char *nl = static_cast<char *>(
                memchr(pipe_remainder_ + pos, '\n', pipe_remainder_len_ - pos));
            if (nl == nullptr)
                break;
            *nl = '\0';
            process_trace_line(pipe_remainder_ + pos);
            pos = static_cast<size_t>(nl - pipe_remainder_) + 1;
        }
        if (pos > 0) {
            pipe_remainder_len_ -= pos;
            if (pipe_remainder_len_ > 0)
                memmove(pipe_remainder_, pipe_remainder_ + pos, pipe_remainder_len_);
        }
    }
    flush_out_buf();
}

// Initializes offline unit-test state writing v2p_tracefs_event_t output to output_path
// (or custom file callbacks when provided).
bool
v2p_tracker_t::init_for_testing(pid_t pid, const std::string &output_path,
                                uint64_t vmemmap_base, uint64_t tracked_mm,
                                drmemtrace_open_file_func_t open_file_func,
                                drmemtrace_write_file_func_t write_file_func,
                                drmemtrace_close_file_func_t close_file_func,
                                uint64_t page_size)
{
    stop();
    destroy_page_table();
    if (page_size < sizeof(uint64_t) || !IS_POWER_OF_2(page_size))
        return false;
    target_pid_ = pid;
    page_size_ = page_size;
    pmd_pages_ = page_size_ / sizeof(uint64_t);
    pmd_size_ = pmd_pages_ * page_size_;
    vmemmap_base_ = vmemmap_base;
    tracked_mm_ = tracked_mm;
    clock_offset_us_ = 0;
    out_buf_count_ = 0;
    open_file_func_ = open_file_func != nullptr ? open_file_func : posix_open_file;
    write_file_func_ = write_file_func != nullptr ? write_file_func : posix_write_file;
    close_file_func_ = close_file_func != nullptr ? close_file_func : posix_close_file;
    pipe_remainder_len_ = 0;
    out_file_ = open_file_func_(output_path.c_str(),
                                DR_FILE_WRITE_OVERWRITE IF_UNIX(| DR_FILE_CLOSE_ON_FORK));
    if (out_file_ == INVALID_FILE)
        return false;
    drhashtable_init_ex(&current_page_table_, PAGE_TABLE_INIT_BITS, HASH_INTPTR,
                        /*str_dup=*/false, /*synch=*/false, nullptr, nullptr, nullptr);
    page_table_initialized_ = true;
    running_.store(true, std::memory_order_release);
    return true;
}

// Parses one `trace_pipe` event line (`<comm>-<tid> [<cpu>] <flags> <secs>.<usecs>:
// anon_{new,ptes,pmd}_<pid>: ...`), filters by `tracked_mm_`, converts `page=` to its
// physical frame via `vmemmap_base_`, and records the base-page run or PMD THP folio.
void
v2p_tracker_t::process_trace_line(const char *line)
{
    // Match `: anon_{new,pmd,ptes}_<target_pid>:` to identify which probe fired.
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

    // Find the whitespace separating the flags from `<secs>.<usecs>:` and ignore any
    // page faults generated by the reader thread itself (`<comm>-<tid> [<cpu>]`).
    const char *ts_p =
        static_cast<const char *>(memrchr(line, ' ', static_cast<size_t>(ev - line)));
    if (ts_p == nullptr)
        return;
    pid_t rtid = reader_tid_.load(std::memory_order_acquire);
    if (rtid > 0) {
        const char *bracket = static_cast<const char *>(
            memrchr(line, '[', static_cast<size_t>(ts_p - line)));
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

    // Parse the `<secs>.<usecs>:` kernel clock timestamp and convert to DR UTC micros.
    unsigned long long secs = 0, usecs = 0;
    char colon = '\0';
    if (dr_sscanf(ts_p + 1, "%llu.%llu%c", &secs, &usecs, &colon) != 3 || colon != ':') {
        return;
    }
    uint64_t ts_us = secs * 1000000ULL + usecs + clock_offset_us_;

    // Verify `mm == tracked_mm_` and translate `page=` to its physical frame number.
    uint64_t mm = 0, page_ptr = 0, vaddr = 0;
    if (!extract_u64_field(line, "mm=", mm, 16, ev) || mm != tracked_mm_ ||
        !extract_u64_field(line, "page=", page_ptr, 16, ev) || page_ptr < vmemmap_base_ ||
        !extract_u64_field(line, "vaddr=", vaddr, 16, ev)) {
        return;
    }
    uint64_t pfn = (page_ptr - vmemmap_base_) >> STRUCT_PAGE_SHIFT;
    if (pfn >= MAX_VALID_PFN)
        return;

    // Determine page count: `anon_pmd` is always a PMD THP collapse (`pmd_pages_`
    // pages); on `anon_new` and legacy `anon_ptes`, check `comp=`, `nr=`, or `KPF_THP`
    // in `/proc/kpageflags` on PMD-aligned mappings.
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

    uint64_t align_size = is_pmd_thp ? pmd_size_ : page_size_;
    uint64_t pages = is_pmd_thp ? pmd_pages_ : nr;
    record_page_mapping(ts_us, ALIGN_BACKWARD(vaddr, align_size),
                        ALIGN_BACKWARD(pfn * page_size_, align_size), pages);
}

// Entry point for the background client reader thread: marks itself non-suspendable by
// DR synchall during tracing, excludes its own TID from tracefs, and polls trace_pipe
// until stop().
void
v2p_tracker_t::reader_thread_entry(void *arg)
{
    auto *self = static_cast<v2p_tracker_t *>(arg);
    dr_client_thread_set_suspendable(false);
    pid_t tid = static_cast<pid_t>(syscall(SYS_gettid));
    char tid_buf[TID_BUF_BYTES];
    dr_snprintf(tid_buf, BUFFER_SIZE_ELEMENTS(tid_buf), "%d\n", tid);
    NULL_TERMINATE_BUFFER(tid_buf);
    write_tracefs_file(self->notrace_pid_path_, tid_buf, /*append=*/true);
    self->reader_tid_.store(tid, std::memory_order_release);

    while (!self->stop_requested_.load(std::memory_order_acquire)) {
        struct pollfd pfd = { self->trace_pipe_fd_, POLLIN, 0 };
        if (poll(&pfd, 1, PIPE_POLL_TIMEOUT_MS) > 0)
            self->drain_pipe();
    }

    // Perform one final drain after tracing_on was set to 0, re-enable DR suspension,
    // signal stop() to finish closing raw/v2p.bin, and return.
    self->drain_pipe();
    dr_client_thread_set_suspendable(true);
    self->thread_drained_.store(true, std::memory_order_release);
}

} // namespace drmemtrace
} // namespace dynamorio
