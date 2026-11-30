/* **********************************************************
 * Copyright (c) 2024-2026 Google, LLC  All rights reserved.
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
 * * Neither the name of Google, LLC nor the names of its contributors may be
 *   used to endorse or promote products derived from this software without
 *   specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED. IN NO EVENT SHALL GOOGLE, LLC OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
 * SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
 * CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH
 * DAMAGE.
 */

#include "v2p_reader_unit_test.h"

#include <cerrno>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sys/stat.h>
#include <vector>

#include "reader/v2p_reader.h"
#ifdef HAS_V2P_TRACEFS
#    include <unistd.h>
#    include "tracer/v2p_tracefs/v2p_tracker.h"
#endif

namespace dynamorio {
namespace drmemtrace {

static void
check_v2p_info(const v2p_info_t &v2p_info)
{
    // Change NUM_ENTRIES if clients/drcachesim/tests/v2p_example.textproto is updated.
    // Must be equal to the number of "address_mapping {...}" blocks in the textproto.
    constexpr size_t NUM_ENTRIES = 4;
    if (v2p_info.v2p_map.size() != NUM_ENTRIES) {
        std::cerr << "v2p_map incorrect number of entries. Expected " << NUM_ENTRIES
                  << " got " << v2p_info.v2p_map.size() << ".\n";
        exit(1);
    }

    // Virtual and physical addresses must be aligned with
    // clients/drcachesim/tests/v2p_example.textproto.
    const std::vector<addr_t> virtual_addresses = { 0x123, 0x456, 0x0, 0x789 };
    const std::vector<addr_t> physical_addresses = { 0x3, 0x4, 0x6, 0x5 };
    for (size_t i = 0; i < virtual_addresses.size(); ++i) {
        auto key_val = v2p_info.v2p_map.find(virtual_addresses[i]);
        if (key_val != v2p_info.v2p_map.end()) {
            if (key_val->second != physical_addresses[i]) {
                std::cerr << "v2p_map incorrect physical address. Expected "
                          << physical_addresses[i] << " got " << key_val->second << ".\n";
                exit(1);
            }
        } else {
            std::cerr << "v2p_map incorrect virtual address. Expected "
                      << virtual_addresses[i] << " not found.\n";
            exit(1);
        }
    }

    // Check page_size.
    constexpr uint64_t EXPECTED_PAGE_SIZE = 0x200000;
    if (v2p_info.page_size != EXPECTED_PAGE_SIZE) {
        std::cerr << "Incorrect page size. Expected " << EXPECTED_PAGE_SIZE << " got "
                  << v2p_info.page_size << ".\n";
        exit(1);
    }

    // Check page_count.
    constexpr uint64_t PAGE_COUNT = 0x1;
    if (v2p_info.page_count != PAGE_COUNT) {
        std::cerr << "Incorrect page count. Expected " << PAGE_COUNT << " got "
                  << v2p_info.page_count << ".\n";
        exit(1);
    }

    // Check number of bytes_mapped.
    constexpr uint64_t BYTES_MAPPED = 0x18;
    if (v2p_info.bytes_mapped != BYTES_MAPPED) {
        std::cerr << "Incorrect number of bytes mapped. Expected " << BYTES_MAPPED
                  << " got " << v2p_info.bytes_mapped << ".\n";
        exit(1);
    }
}

#ifdef HAS_V2P_TRACEFS

namespace {

// Fails the unit test immediately when cond is false.
void
require_cond(bool cond, const std::string &msg)
{
    if (!cond) {
        std::cerr << "v2p_tracefs unit test failure: " << msg << "\n";
        exit(1);
    }
}

constexpr uint64_t TEST_VMEMMAP_BASE = 0xfffffdffc0000840ULL;
constexpr uint64_t TEST_TARGET_MM = 0xffff888012340000ULL;
constexpr uint64_t TEST_STRUCT_PAGE_SHIFT = 6;
constexpr file_t CUSTOM_V2P_FILE_HANDLE = static_cast<file_t>(77);
constexpr size_t CUSTOM_WRITE_CHUNK_BYTES = 16;

// Replays synthetic trace_pipe lines covering 4 KB and 64 KB base-page faults, CoW
// overwrites, duplicate-mapping suppression, non-matching mm filtering, background
// khugepaged PMD THP collapses (anon_pmd and anon_ptes), and replaceable drmemtrace
// file callbacks without touching disk.
std::vector<char> custom_io_bytes;
bool custom_io_closed = false;

file_t
custom_open_v2p_file(const char *fname, uint mode_flags)
{
    require_cond(fname != nullptr && std::string(fname) == "virtual://v2p.bin",
                 "unexpected custom open fname");
    require_cond(TESTANY(DR_FILE_WRITE_OVERWRITE, mode_flags),
                 "expected DR_FILE_WRITE_OVERWRITE");
    custom_io_bytes.clear();
    custom_io_closed = false;
    return CUSTOM_V2P_FILE_HANDLE;
}

ssize_t
custom_write_v2p_file(file_t file, const void *buf, size_t count)
{
    require_cond(file == CUSTOM_V2P_FILE_HANDLE && !custom_io_closed,
                 "unexpected file handle in custom_write_v2p_file");
    require_cond(errno == EAGAIN, "expected incoming errno to be preserved");
    // Exercise partial writes (16 bytes at a time) and verify `v2p_tracker_t` retries
    // until all fixed-stride records are written without clobbering `errno`.
    size_t step = count > CUSTOM_WRITE_CHUNK_BYTES ? CUSTOM_WRITE_CHUNK_BYTES : count;
    const char *p = static_cast<const char *>(buf);
    custom_io_bytes.insert(custom_io_bytes.end(), p, p + step);
    errno = ENOENT;
    return static_cast<ssize_t>(step);
}

void
custom_close_v2p_file(file_t file)
{
    require_cond(file == CUSTOM_V2P_FILE_HANDLE && !custom_io_closed,
                 "unexpected file handle in custom_close_v2p_file");
    custom_io_closed = true;
}

std::string
format_page_ptr_hex(uint64_t pfn)
{
    char buf[32];
    snprintf(buf, sizeof(buf), "0x%" PRIx64,
             TEST_VMEMMAP_BASE + (pfn << TEST_STRUCT_PAGE_SHIFT));
    return std::string(buf);
}

void
feed_synthetic_v2p_events(v2p_tracker_t &tracker)
{
    // 1. 4 KB first-touch demand fault on virtual page 0x20000 -> PFN 0x100.
    tracker.feed_trace_line_for_testing(
        " app-1000 [000] ....     1.000010: anon_new_1000: (0x0) page=" +
        format_page_ptr_hex(0x100) + " mm=0xffff888012340000 vaddr=0x20123");
    // 2. Copy-on-Write overwrite remapping virtual page 0x20000 -> PFN 0x200.
    tracker.feed_trace_line_for_testing(
        " app-1000 [000] ....     1.000020: anon_new_1000: (0x0) page=" +
        format_page_ptr_hex(0x200) + " mm=0xffff888012340000 vaddr=0x20123");
    // 3. Duplicate mapping to the same PFN 0x200 (suppressed, no event emitted).
    tracker.feed_trace_line_for_testing(
        " app-1000 [000] ....     1.000021: anon_new_1000: (0x0) page=" +
        format_page_ptr_hex(0x200) + " mm=0xffff888012340000 vaddr=0x20123");
    // 4. Event from a foreign process mm (filtered out, no event emitted).
    tracker.feed_trace_line_for_testing(
        " other-2000 [001] ....   1.000025: anon_new_1000: (0x0) page=" +
        format_page_ptr_hex(0x999) + " mm=0xffff888099990000 vaddr=0x20000");
    // 5. Background khugepaged PMD THP collapse on khugepaged PID 55 (512 pages).
    tracker.feed_trace_line_for_testing(
        " khugepaged-55 [002] .... 2.000030: anon_pmd_1000: (0x0) page=" +
        format_page_ptr_hex(0x1000) + " mm=0xffff888012340000 vaddr=0x200000");
    // 6. Batched anonymous PTE mapping covering 4 contiguous pages (nr=4).
    tracker.feed_trace_line_for_testing(
        " app-1000 [000] ....     2.000040: anon_ptes_1000: (0x0) page=" +
        format_page_ptr_hex(0x300) + " mm=0xffff888012340000 vaddr=0x400000 nr=4");
}

void
verify_synthetic_v2p_events(const std::vector<v2p_tracefs_event_t> &evs)
{
    require_cond(evs.size() == 5,
                 "expected 5 v2p events, got " + std::to_string(evs.size()));
    require_cond(
        evs[0].timestamp_us == 1000010 && evs[0].vaddr == 0x20000 &&
            evs[0].paddr == 0x100000 && evs[0].page_count == 1 &&
            evs[0].type == V2P_TRACEFS_EVENT_MAP && evs[1].timestamp_us == 1000020 &&
            evs[1].vaddr == 0x20000 && evs[1].paddr == 0x200000 &&
            evs[1].page_count == 1 && evs[1].type == V2P_TRACEFS_EVENT_MAP &&
            evs[2].timestamp_us == 2000030 && evs[2].vaddr == 0x200000 &&
            evs[2].paddr == 0x1000000 && evs[2].page_count == 512 &&
            evs[2].type == V2P_TRACEFS_EVENT_MAP && evs[3].timestamp_us == 2000040 &&
            evs[3].vaddr == 0x400000 && evs[3].paddr == 0x300000 &&
            evs[3].page_count == 4 && evs[3].type == V2P_TRACEFS_EVENT_MAP &&
            evs[4].timestamp_us == 0 && evs[4].vaddr == 0 && evs[4].paddr == 0 &&
            evs[4].page_count == 0 && evs[4].type == V2P_TRACEFS_EVENT_END,
        "unexpected THP or anon_rmap event contents");
}

void
unit_test_v2p_tracefs_thp(const std::string &v2p_bin_path)
{
    // Case A: Default local file output.
    v2p_tracker_t tracker;
    require_cond(tracker.init_for_testing(/*pid=*/1000, v2p_bin_path, TEST_VMEMMAP_BASE,
                                          TEST_TARGET_MM),
                 "init_for_testing failed");
    feed_synthetic_v2p_events(tracker);
    tracker.finish_for_testing();

    std::ifstream in(v2p_bin_path, std::ios::binary);
    std::vector<v2p_tracefs_event_t> evs;
    for (v2p_tracefs_event_t r = { }; in.read(reinterpret_cast<char *>(&r), sizeof(r));)
        evs.push_back(r);
    in.close();
    std::remove(v2p_bin_path.c_str());
    verify_synthetic_v2p_events(evs);

    // Case B: Replaceable file callbacks redirecting output into memory without touching
    // local disk (preserving `errno` across partial writes).
    require_cond(tracker.init_for_testing(
                     /*pid=*/1000, "virtual://v2p.bin", TEST_VMEMMAP_BASE, TEST_TARGET_MM,
                     custom_open_v2p_file, custom_write_v2p_file, custom_close_v2p_file),
                 "init_for_testing with custom file ops failed");
    errno = EAGAIN;
    feed_synthetic_v2p_events(tracker);
    tracker.finish_for_testing();
    require_cond(errno == EAGAIN && custom_io_closed &&
                     custom_io_bytes.size() == 5 * sizeof(v2p_tracefs_event_t),
                 "custom file ops failed to preserve errno or event count");
    std::vector<v2p_tracefs_event_t> custom_evs(5);
    std::memcpy(custom_evs.data(), custom_io_bytes.data(), custom_io_bytes.size());
    verify_synthetic_v2p_events(custom_evs);

    // Case C: 64 KB base page size (ARM64 server configuration, where 1 PMD THP spans
    // `65536 / 8 = 8192` pages = 512 MB).
    constexpr uint64_t PAGE_SIZE_64K = 65536;
    custom_io_bytes.clear();
    require_cond(tracker.init_for_testing(/*pid=*/1000, "virtual://v2p.bin",
                                          TEST_VMEMMAP_BASE, TEST_TARGET_MM,
                                          custom_open_v2p_file, custom_write_v2p_file,
                                          custom_close_v2p_file, PAGE_SIZE_64K),
                 "init_for_testing with 64 KB page size failed");
    errno = EAGAIN;
    tracker.feed_trace_line_for_testing(
        " app-1000 [000] ....     1.000010: anon_new_1000: (0x0) page=" +
        format_page_ptr_hex(0x10) + " mm=0xffff888012340000 vaddr=0x20123");
    tracker.feed_trace_line_for_testing(
        " khugepaged-55 [002] .... 2.000030: anon_pmd_1000: (0x0) page=" +
        format_page_ptr_hex(0x2000) + " mm=0xffff888012340000 vaddr=0x20001234");
    tracker.finish_for_testing();
    require_cond(errno == EAGAIN && custom_io_closed &&
                     custom_io_bytes.size() == 3 * sizeof(v2p_tracefs_event_t),
                 "64 KB page-size test produced unexpected event count");
    std::vector<v2p_tracefs_event_t> evs_64k(3);
    std::memcpy(evs_64k.data(), custom_io_bytes.data(), custom_io_bytes.size());
    require_cond(
        evs_64k[0].timestamp_us == 1000010 && evs_64k[0].vaddr == 0x20000 &&
            evs_64k[0].paddr == 0x100000 && evs_64k[0].page_count == 1 &&
            evs_64k[0].type == V2P_TRACEFS_EVENT_MAP &&
            evs_64k[1].timestamp_us == 2000030 && evs_64k[1].vaddr == 0x20000000 &&
            evs_64k[1].paddr == 0x20000000 && evs_64k[1].page_count == 8192 &&
            evs_64k[1].type == V2P_TRACEFS_EVENT_MAP && evs_64k[2].timestamp_us == 0 &&
            evs_64k[2].vaddr == 0 && evs_64k[2].paddr == 0 &&
            evs_64k[2].page_count == 0 && evs_64k[2].type == V2P_TRACEFS_EVENT_END,
        "unexpected 64 KB THP or anon_rmap event contents");
}

} // namespace
#endif /* HAS_V2P_TRACEFS */

void
unit_test_v2p_reader(const std::string &testdir)
{
    std::string v2p_file_path = testdir + "/v2p_example.textproto";
    v2p_info_t v2p_info;
    v2p_reader_t v2p_reader;
    std::ifstream fin;
    fin.open(v2p_file_path);
    if (!fin.is_open()) {
        std::cerr << "Failed to open the v2p file '" << v2p_file_path << "'\n";
        exit(1);
    }
    std::string error_str = v2p_reader.create_v2p_info_from_file(fin, v2p_info);
    fin.close();
    if (!error_str.empty()) {
        std::cerr << "v2p_reader failed with: " << error_str << "\n";
        exit(1);
    }

    check_v2p_info(v2p_info);

#ifdef HAS_V2P_TRACEFS
    // Initialize standalone DR for v2p_tracker_t's DR hashtable.
    dr_standalone_init();
    unit_test_v2p_tracefs_thp("v2p_thp_unit.bin");
    dr_standalone_exit();
#endif /* HAS_V2P_TRACEFS */
}

} // namespace drmemtrace
} // namespace dynamorio
