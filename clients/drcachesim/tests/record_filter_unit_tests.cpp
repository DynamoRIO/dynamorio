/* **********************************************************
 * Copyright (c) 2022-2026 Google, Inc.  All rights reserved.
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

/* Unit tests for the record_filter analyzer. */

#include "analyzer.h"
#include "archive_ostream.h"
#include "dr_api.h"
#include "droption.h"
#include "tools/basic_counts.h"
#include "tools/filter/null_filter.h"
#include "tools/filter/cache_filter.h"
#include "tools/filter/kernel_filter.h"
#include "tools/filter/record_filter.h"
#include "tools/filter/trim_filter.h"
#include "tools/filter/type_filter.h"
#include "tools/filter/encodings2regdeps_filter.h"
#include "tools/filter/func_id_filter.h"
#include "tools/filter/modify_marker_value_filter.h"
#include "trace_entry.h"
#include "zipfile_ostream.h"
#ifdef HAS_ZSTD
#    include "zstd_file_reader.h"
#    include "zstd_istream.h"
#    include "zstd_ostream.h"
#endif

#include <cstdint>
#include <cstdio>
#include <inttypes.h>
#include <fstream>
#include <iterator>
#include <set>
#include <sstream>
#include <vector>

namespace dynamorio {
namespace drmemtrace {

using record_filter_func_t =
    ::dynamorio::drmemtrace::record_filter_t::record_filter_func_t;
using ::dynamorio::droption::droption_parser_t;
using ::dynamorio::droption::DROPTION_SCOPE_ALL;
using ::dynamorio::droption::DROPTION_SCOPE_FRONTEND;
using ::dynamorio::droption::droption_t;

#define FATAL_ERROR(msg, ...)                               \
    do {                                                    \
        fprintf(stderr, "ERROR: " msg "\n", ##__VA_ARGS__); \
        fflush(stderr);                                     \
        exit(1);                                            \
    } while (0)

#define CHECK(cond, msg, ...)             \
    do {                                  \
        if (!(cond)) {                    \
            fprintf(stderr, "%s\n", msg); \
            return false;                 \
        }                                 \
    } while (0)

static droption_t<std::string>
    op_trace_dir(DROPTION_SCOPE_FRONTEND, "trace_dir", "",
                 "[Required] Trace input directory",
                 "Specifies the directory containing the trace files to be filtered.");

static droption_t<std::string> op_tmp_output_dir(
    DROPTION_SCOPE_FRONTEND, "tmp_output_dir", "",
    "[Required] Output directory for the filtered trace",
    "Specifies the directory where the filtered trace will be written.");

class test_record_filter_t : public dynamorio::drmemtrace::record_filter_t {
public:
    test_record_filter_t(std::vector<std::unique_ptr<record_filter_func_t>> filters,
                         uint64_t last_timestamp, bool write_archive = false)
        : record_filter_t("", std::move(filters), last_timestamp,
                          /*verbose=*/0)
        , write_archive_(write_archive)
    {
    }
    std::vector<trace_entry_t>
    get_output_entries()
    {
        return output_;
    }

protected:
    bool
    write_trace_entry(dynamorio::drmemtrace::record_filter_t::per_shard_t *shard,
                      const trace_entry_t &entry) override
    {
        output_.push_back(entry);
        shard->cur_refs += shard->memref_counter.entry_memref_count(&entry);
        shard->last_written_record = entry;
        return true;
    }
    std::string
    get_writer(per_shard_t *per_shard, memtrace_stream_t *shard_stream) override
    {
        if (write_archive_) {
            per_shard->archive_writer =
                std::unique_ptr<archive_ostream_t>(new zipfile_ostream_t("/dev/null"));
            per_shard->writer = per_shard->archive_writer.get();
            return open_new_chunk(per_shard);
        }
        per_shard->file_writer =
            std::unique_ptr<std::ostream>(new std::ofstream("/dev/null"));
        per_shard->writer = per_shard->file_writer.get();
        return "";
    }
    std::string
    remove_output_file(per_shard_t *per_shard) override
    {
        output_.clear();
        return "";
    }

private:
    std::vector<trace_entry_t> output_;
    bool write_archive_ = false;
};

class local_stream_t : public default_memtrace_stream_t {
public:
    uint64_t
    get_last_timestamp() const override
    {
        return last_timestamp_;
    }
    void
    set_last_timestamp(uint64_t last_timestamp)
    {
        last_timestamp_ = last_timestamp;
    }
    int64_t
    get_input_id() const override
    {
        // Just one input for our tests.
        return 0;
    }

private:
    uint64_t last_timestamp_;
};

struct test_case_t {
    trace_entry_t entry;
    // Specifies whether the entry should be processed by the record_filter
    // as an input. Some entries are added only to show the expected output
    // and shouldn't be used as input to the record_filter.
    bool input;
    // Specifies whether the entry should be expected in the result of the
    // record filter. This is an array of size equal to the number of test
    // cases.
    std::vector<bool> output;
};

static bool
local_create_dir(const char *dir)
{
    if (dr_directory_exists(dir))
        return true;
    return dr_create_dir(dir);
}

basic_counts_t::counters_t
get_basic_counts(const std::string &trace_dir)
{
    auto basic_counts_tool =
        std::unique_ptr<basic_counts_t>(new basic_counts_t(/*verbose=*/0));
    std::vector<analysis_tool_t *> tools;
    tools.push_back(basic_counts_tool.get());
    analyzer_t analyzer(trace_dir, &tools[0], static_cast<int>(tools.size()));
    if (!analyzer) {
        FATAL_ERROR("failed to initialize analyzer: %s",
                    analyzer.get_error_string().c_str());
    }
    if (!analyzer.run()) {
        FATAL_ERROR("failed to run analyzer: %s", analyzer.get_error_string().c_str());
    }
    basic_counts_t::counters_t counts = basic_counts_tool->get_total_counts();
    return counts;
}

static std::string
entry_as_string(trace_entry_t entry)
{
    std::ostringstream entry_string;
    entry_string << trace_type_names[entry.type] << ":" << entry.size << ":" << std::hex
                 << entry.addr << std::dec;
    return entry_string.str();
}

static std::string
process_entries_and_check_result(test_record_filter_t *record_filter,
                                 const std::vector<test_case_t> &entries, int index)
{
    std::ostringstream error_string;
    record_filter->initialize_stream(nullptr);
    auto stream = std::unique_ptr<local_stream_t>(new local_stream_t());
    void *shard_data =
        record_filter->parallel_shard_init_stream(0, nullptr, stream.get());
    if (!*record_filter) {
        error_string << "Filtering init failed: " << record_filter->get_error_string();
        fprintf(stderr, "%s\n", error_string.str().c_str());
        return error_string.str();
    }
    // Process each trace entry.
    for (int i = 0; i < static_cast<int>(entries.size()); ++i) {
        // We need to emulate the stream for the tool.
        if (entries[i].entry.type == TRACE_TYPE_MARKER &&
            entries[i].entry.size == TRACE_MARKER_TYPE_TIMESTAMP)
            stream->set_last_timestamp(entries[i].entry.addr);
        if (entries[i].input &&
            !record_filter->parallel_shard_memref(shard_data, entries[i].entry)) {
            error_string << "Filtering failed on entry " << i << ": "
                         << record_filter->parallel_shard_error(shard_data);
            fprintf(stderr, "%s\n", error_string.str().c_str());
            return error_string.str();
        }
    }
    if (!record_filter->parallel_shard_exit(shard_data) || !*record_filter) {
        error_string << "Filtering exit failed";
        fprintf(stderr, "%s\n", error_string.str().c_str());
        return error_string.str();
    }
    if (!record_filter->print_results()) {
        error_string << "Filtering results failed";
        fprintf(stderr, "%s\n", error_string.str().c_str());
        return error_string.str();
    }

    std::vector<trace_entry_t> filtered = record_filter->get_output_entries();
    // Verbose output for easier debugging.
    fprintf(stderr, "Input:\n");
    for (int i = 0; i < static_cast<int>(entries.size()); ++i) {
        if (!entries[i].input)
            continue;
        fprintf(stderr, "  %d: %s\n", i, entry_as_string(entries[i].entry).c_str());
    }
    fprintf(stderr, "Output:\n");
    for (int i = 0; i < static_cast<int>(filtered.size()); ++i) {
        fprintf(stderr, "  %d: %s\n", i, entry_as_string(filtered[i]).c_str());
    }
    // Check filtered output entries.
    int j = 0;
    for (int i = 0; i < static_cast<int>(entries.size()); ++i) {
        if (!entries[i].output[index])
            continue;
        if (j >= static_cast<int>(filtered.size())) {
            error_string << "Too few entries in filtered output (iter=" << index
                         << "). Expected: " << entry_as_string(entries[i].entry);
            fprintf(stderr, "%s\n", error_string.str().c_str());
            return error_string.str();
        }
        if (memcmp(&filtered[j], &entries[i].entry, sizeof(trace_entry_t)) != 0) {
            error_string << "Wrong filter result for iter=" << index << ", at pos=" << i
                         << ". Expected: " << entry_as_string(entries[i].entry)
                         << ", got: " << entry_as_string(filtered[j]);
            fprintf(stderr, "%s\n", error_string.str().c_str());
            return error_string.str();
        }
        ++j;
    }
    if (j < static_cast<int>(filtered.size())) {
        error_string << "Got " << (static_cast<int>(filtered.size()) - j)
                     << " extra entries in filtered output (iter=" << index
                     << "). Next one: " << entry_as_string(filtered[j]);
        fprintf(stderr, "%s\n", error_string.str().c_str());
        return error_string.str();
    }
    return "";
}

/* Test changes in instruction encodings.
 */
static bool
test_encodings2regdeps_filter()
{
    constexpr addr_t PC = 0x7f6fdd3ec360;
    constexpr addr_t PC2 = 0x7f6fdd3eb1f7;
    constexpr addr_t PC3 = 0x7f6fdd3eb21a;
    constexpr addr_t ENCODING_REAL_ISA = 0xe78948;
    constexpr addr_t ENCODING_REAL_ISA_2_PART1 = 0x841f0f66;
    constexpr addr_t ENCODING_REAL_ISA_2_PART2 = 0x0;
    constexpr addr_t ENCODING_REAL_ISA_3 = 0xab48f3;
    constexpr addr_t ENCODING_REGDEPS_ISA = 0x0006090600010011;
    constexpr addr_t ENCODING_REGDEPS_ISA_2 = 0x0000020400080010;
    constexpr addr_t ENCODING_REGDEPS_ISA_3_PART1 = 0x0209030600001042;
    constexpr addr_t ENCODING_REGDEPS_ISA_3_PART2 = 0x0000000000220903;
    std::vector<test_case_t> entries = {
        /* Trace shard header.
         */
        { { TRACE_TYPE_HEADER, 0, { 0x1 } }, true, { true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION, { 0x2 } }, true, { true } },
        /* File type, modified by record_filter encodings2regdeps to add
         * OFFLINE_FILE_TYPE_ARCH_REGDEPS.
         */
        { { TRACE_TYPE_MARKER,
            TRACE_MARKER_TYPE_FILETYPE,
            { OFFLINE_FILE_TYPE_ARCH_X86_64 | OFFLINE_FILE_TYPE_ENCODINGS |
              OFFLINE_FILE_TYPE_SYSCALL_NUMBERS | OFFLINE_FILE_TYPE_BLOCKING_SYSCALLS } },
          true,
          { false } },
        { { TRACE_TYPE_MARKER,
            TRACE_MARKER_TYPE_FILETYPE,
            { OFFLINE_FILE_TYPE_ARCH_REGDEPS | OFFLINE_FILE_TYPE_ENCODINGS |
              OFFLINE_FILE_TYPE_SYSCALL_NUMBERS | OFFLINE_FILE_TYPE_BLOCKING_SYSCALLS } },
          false,
          { true } },
        { { TRACE_TYPE_THREAD, 0, { 0x4 } }, true, { true } },
        { { TRACE_TYPE_PID, 0, { 0x5 } }, true, { true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE, { 0x6 } },
          true,
          { true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT, { 0x3 } },
          true,
          { true } },

        /* Chunk 1.
         */
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 0x7 } }, true, { true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0x8 } }, true, { true } },
        /* Encoding, modified by the record_filter encodings2regdeps.
         * encoding real ISA size == encoding regdeps ISA size
         * (in terms of trace_entry_t).
         */
        { { TRACE_TYPE_ENCODING, 3, { ENCODING_REAL_ISA } }, true, { false } },
        { { TRACE_TYPE_ENCODING, 8, { ENCODING_REGDEPS_ISA } }, false, { true } },
        { { TRACE_TYPE_INSTR, 3, { PC } }, true, { true } },
        { { TRACE_TYPE_INSTR, 3, { PC } }, true, { true } },
        { { TRACE_TYPE_INSTR, 3, { PC } }, true, { true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_FOOTER, { 0 } }, true, { true } },

        /* Chunk 2.
         */
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RECORD_ORDINAL, { 0xa } },
          true,
          { true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 0x7 } }, true, { true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0x8 } }, true, { true } },
        /* Duplicated encoding across chunk boundary.
         */
        { { TRACE_TYPE_ENCODING, 3, { ENCODING_REAL_ISA } }, true, { false } },
        { { TRACE_TYPE_ENCODING, 8, { ENCODING_REGDEPS_ISA } }, false, { true } },
        { { TRACE_TYPE_INSTR, 3, { PC } }, true, { true } },
        { { TRACE_TYPE_INSTR, 3, { PC } }, true, { true } },
        { { TRACE_TYPE_INSTR, 3, { PC } }, true, { true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_FOOTER, { 1 } }, true, { true } },

        /* Chunk 3.
         */
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RECORD_ORDINAL, { 0xe } },
          true,
          { true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 0x7 } }, true, { true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0x8 } }, true, { true } },
        /* encoding real ISA size > encoding regdeps ISA size
         */
        { { TRACE_TYPE_ENCODING, 8, { ENCODING_REAL_ISA_2_PART1 } }, true, { false } },
        { { TRACE_TYPE_ENCODING, 1, { ENCODING_REAL_ISA_2_PART2 } }, true, { false } },
        { { TRACE_TYPE_ENCODING, 8, { ENCODING_REGDEPS_ISA_2 } }, false, { true } },
        { { TRACE_TYPE_INSTR, 9, { PC2 } }, true, { true } },
        { { TRACE_TYPE_INSTR, 9, { PC2 } }, true, { true } },
        { { TRACE_TYPE_INSTR, 9, { PC2 } }, true, { true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_FOOTER, { 2 } }, true, { true } },

        /* Chunk 4.
         */
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RECORD_ORDINAL, { 0x12 } },
          true,
          { true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 0x7 } }, true, { true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0x8 } }, true, { true } },
        /* encoding real ISA size < encoding regdeps ISA size
         */
        { { TRACE_TYPE_ENCODING, 3, { ENCODING_REAL_ISA_3 } }, true, { false } },
        { { TRACE_TYPE_ENCODING, 8, { ENCODING_REGDEPS_ISA_3_PART1 } }, false, { true } },
        { { TRACE_TYPE_ENCODING, 4, { ENCODING_REGDEPS_ISA_3_PART2 } }, false, { true } },
        { { TRACE_TYPE_INSTR, 3, { PC3 } }, true, { true } },
        { { TRACE_TYPE_INSTR, 3, { PC3 } }, true, { true } },

        /* Trace shard footer.
         */
        { { TRACE_TYPE_FOOTER, 0, { 0x0 } }, true, { true } },
    };

    /* Construct encodings2regdeps_filter_t.
     */
    std::vector<std::unique_ptr<record_filter_func_t>> filters;
    auto encodings2regdeps_filter = std::unique_ptr<record_filter_func_t>(
        new dynamorio::drmemtrace::encodings2regdeps_filter_t());
    if (!encodings2regdeps_filter->get_error_string().empty()) {
        fprintf(stderr, "Couldn't construct a encodings2regdeps_filter %s",
                encodings2regdeps_filter->get_error_string().c_str());
        return false;
    }
    filters.push_back(std::move(encodings2regdeps_filter));

    /* Construct record_filter_t.
     */
    auto record_filter = std::unique_ptr<test_record_filter_t>(
        new test_record_filter_t(std::move(filters), 0, /*write_archive=*/true));

    /* Run the test.
     */
    if (!process_entries_and_check_result(record_filter.get(), entries, 0).empty())
        return false;

    fprintf(stderr, "test_encodings2regdeps_filter passed\n");
    return true;
}

/* Test preservation of function-related markers (TRACE_MARKER_TYPE_FUNC_[ID | RETADDR |
 * ARG | RETVAL) based on function ID (marker value of TRACE_MARKER_TYPE_FUNC_ID).
 */
static bool
test_func_id_filter()
{

    constexpr addr_t SYS_FUTEX = 202;
    constexpr addr_t SYS_FSYNC = 74;
    constexpr addr_t SYSCALL_BASE =
        static_cast<addr_t>(func_trace_t::TRACE_FUNC_ID_SYSCALL_BASE);
    constexpr addr_t SYSCALL_FUTEX_ID = SYS_FUTEX + SYSCALL_BASE;
    constexpr addr_t SYSCALL_FSYNC_ID = SYS_FSYNC + SYSCALL_BASE;
    constexpr addr_t FUNC_ID_TO_KEEP = 7;
    constexpr addr_t FUNC_ID_TO_REMOVE = 8;
    constexpr addr_t PC = 0x7f6fdd3ec360;
    constexpr addr_t ENCODING = 0xe78948;
    std::vector<test_case_t> entries = {
        /* Trace shard header.
         */
        { { TRACE_TYPE_HEADER, 0, { 0x1 } }, true, { true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION, { 0x2 } }, true, { true } },
        { { TRACE_TYPE_MARKER,
            TRACE_MARKER_TYPE_FILETYPE,
            { OFFLINE_FILE_TYPE_ARCH_X86_64 | OFFLINE_FILE_TYPE_ENCODINGS |
              OFFLINE_FILE_TYPE_SYSCALL_NUMBERS | OFFLINE_FILE_TYPE_BLOCKING_SYSCALLS } },
          true,
          { true } },
        { { TRACE_TYPE_THREAD, 0, { 0x4 } }, true, { true } },
        { { TRACE_TYPE_PID, 0, { 0x5 } }, true, { true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE, { 0x6 } },
          true,
          { true } },

        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 0x7 } }, true, { true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0x8 } }, true, { true } },
        /* We need at least one instruction with encodings to make record_filter output
         * the trace.
         */
        { { TRACE_TYPE_ENCODING, 3, { ENCODING } }, true, { true } },
        { { TRACE_TYPE_INSTR, 3, { PC } }, true, { true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_ID, { SYSCALL_FUTEX_ID } },
          true,
          { true } },
        /* We don't care about the arg values, we just care that they are preserved.
         * We use some non-zero values to make sure we're not creating new, uninitialized
         * markers.
         * Note: SYS_futex has 6 args.
         */
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_ARG, { 0x1 } }, true, { true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_ARG, { 0x2 } }, true, { true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_ARG, { 0x3 } }, true, { true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_ARG, { 0x4 } }, true, { true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_ARG, { 0x5 } }, true, { true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_ARG, { 0x6 } }, true, { true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_ID, { SYSCALL_FUTEX_ID } },
          true,
          { true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_RETVAL, { 0x789 } },
          true,
          { true } },
        /* Test that func_id_filter_t doesn't output any
         * TRACE_MARKER_TYPE_FUNC_ for functions that are not SYS_futex.
         * We use SYS_fsync in this test.
         */
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_ID, { SYSCALL_FSYNC_ID } },
          true,
          { false } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_ARG, { 0x1 } }, true, { false } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_ID, { SYSCALL_FSYNC_ID } },
          true,
          { false } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_RETVAL, { 0x234 } },
          true,
          { false } },

        /* Nested functions. Keep outer, remove inner.
         */
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_ID, { FUNC_ID_TO_KEEP } },
          true,
          { true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_RETADDR, { 0xbeef } },
          true,
          { true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_ARG, { 0x1 } }, true, { true } },

        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_ID, { FUNC_ID_TO_REMOVE } },
          true,
          { false } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_RETADDR, { 0xdead } },
          true,
          { false } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_ARG, { 0x1 } }, true, { false } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_ID, { FUNC_ID_TO_REMOVE } },
          true,
          { false } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_RETVAL, { 0x234 } },
          true,
          { false } },

        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_ID, { FUNC_ID_TO_KEEP } },
          true,
          { true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_RETVAL, { 0x234 } },
          true,
          { true } },

        /* Nested functions. Remove outer, keep inner.
         */
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_ID, { FUNC_ID_TO_REMOVE } },
          true,
          { false } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_RETADDR, { 0xdead } },
          true,
          { false } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_ARG, { 0x1 } }, true, { false } },

        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_ID, { FUNC_ID_TO_KEEP } },
          true,
          { true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_RETADDR, { 0xbeef } },
          true,
          { true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_ARG, { 0x1 } }, true, { true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_ID, { FUNC_ID_TO_KEEP } },
          true,
          { true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_RETVAL, { 0x234 } },
          true,
          { true } },

        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_ID, { FUNC_ID_TO_REMOVE } },
          true,
          { false } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_RETVAL, { 0x234 } },
          true,
          { false } },

        { { TRACE_TYPE_FOOTER, 0, { 0x0 } }, true, { true } },
    };

    /* Construct func_id_filter_t.
     */
    std::vector<uint64_t> func_ids_to_keep = { static_cast<uint64_t>(SYSCALL_FUTEX_ID),
                                               static_cast<uint64_t>(FUNC_ID_TO_KEEP) };
    std::vector<std::unique_ptr<record_filter_func_t>> filters;
    auto func_id_filter = std::unique_ptr<record_filter_func_t>(
        new dynamorio::drmemtrace::func_id_filter_t(func_ids_to_keep));
    if (!func_id_filter->get_error_string().empty()) {
        fprintf(stderr, "Couldn't construct a func_id_filter %s",
                func_id_filter->get_error_string().c_str());
        return false;
    }
    filters.push_back(std::move(func_id_filter));

    /* Construct record_filter_t.
     */
    auto record_filter = std::unique_ptr<test_record_filter_t>(
        new test_record_filter_t(std::move(filters), 0, /*write_archive=*/true));

    /* Run the test.
     */
    if (!process_entries_and_check_result(record_filter.get(), entries, 0).empty())
        return false;

    fprintf(stderr, "test_func_id_filter passed\n");
    return true;
}

static bool
test_modify_marker_value_filter()
{
    constexpr addr_t PC = 0x7f6fdd3ec360;
    constexpr addr_t ENCODING = 0xe78948;
    {
        // Test modifying the page size marker.
        constexpr uint64_t NEW_PAGE_SIZE_MARKER_VALUE = 0x800; // 2k pages.
        std::vector<test_case_t> entries = {
            // Trace shard header.
            { { TRACE_TYPE_HEADER, 0, { 0x1 } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION, { 0x2 } }, true, { true } },
            { { TRACE_TYPE_MARKER,
                TRACE_MARKER_TYPE_FILETYPE,
                { OFFLINE_FILE_TYPE_ARCH_X86_64 | OFFLINE_FILE_TYPE_ENCODINGS |
                  OFFLINE_FILE_TYPE_SYSCALL_NUMBERS |
                  OFFLINE_FILE_TYPE_BLOCKING_SYSCALLS } },
              true,
              { true } },
            { { TRACE_TYPE_THREAD, 0, { 0x4 } }, true, { true } },
            { { TRACE_TYPE_PID, 0, { 0x5 } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE, { 0x6 } },
              true,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PAGE_SIZE, { 0x1000 } }, // 4k pages.
              true,
              { false } },
            // Overwrite the value of TRACE_MARKER_TYPE_PAGE_SIZE with 0x800 == 2048 == 2k
            // page size.
            { { TRACE_TYPE_MARKER,
                TRACE_MARKER_TYPE_PAGE_SIZE,
                { NEW_PAGE_SIZE_MARKER_VALUE } },
              false,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 0x7 } },
              true,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0x8 } }, true, { false } },
            // Overwrite the value of TRACE_MARKER_TYPE_CPU_ID with ((uintptr_t)-1).
            { { TRACE_TYPE_MARKER,
                TRACE_MARKER_TYPE_CPU_ID,
                { INVALID_CPU_MARKER_VALUE } },
              false,
              { true } },
            // We need at least one instruction with encodings to make record_filter
            // output
            // the trace.
            { { TRACE_TYPE_ENCODING, 3, { ENCODING } }, true, { true } },
            { { TRACE_TYPE_INSTR, 3, { PC } }, true, { true } },

            { { TRACE_TYPE_FOOTER, 0, { 0x0 } }, true, { true } },
        };

        // Construct modify_marker_value_filter_t. We change TRACE_MARKER_TYPE_CPU_ID
        // values with INVALID_CPU_MARKER_VALUE == ((uintptr_t)-1) and
        // TRACE_MARKER_TYPE_PAGE_SIZE with 2k.
        std::vector<uint64_t> modify_marker_value_pairs_list = {
            TRACE_MARKER_TYPE_CPU_ID, INVALID_CPU_MARKER_VALUE,
            TRACE_MARKER_TYPE_PAGE_SIZE, NEW_PAGE_SIZE_MARKER_VALUE
        };
        std::vector<std::unique_ptr<record_filter_func_t>> filters;
        auto modify_marker_value_filter = std::unique_ptr<record_filter_func_t>(
            new dynamorio::drmemtrace::modify_marker_value_filter_t(
                modify_marker_value_pairs_list));
        if (!modify_marker_value_filter->get_error_string().empty()) {
            fprintf(stderr, "Couldn't construct a modify_marker_value_filter %s",
                    modify_marker_value_filter->get_error_string().c_str());
            return false;
        }
        filters.push_back(std::move(modify_marker_value_filter));

        // Construct record_filter_t.
        test_record_filter_t record_filter(std::move(filters), 0, /*write_archive=*/true);

        // Run the test.
        if (!process_entries_and_check_result(&record_filter, entries, 0).empty())
            return false;
    }
    {
        // Test modifying the version marker, which should also change the header.
        constexpr uint64_t OLD_VERSION = 7;
        constexpr uint64_t NEW_VERSION = 8;
        std::vector<test_case_t> entries = {
            // Trace shard header, which should be updated.
            { { TRACE_TYPE_HEADER, 0, { OLD_VERSION } }, true, { false } },
            { { TRACE_TYPE_HEADER, 0, { NEW_VERSION } }, false, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION, { OLD_VERSION } },
              true,
              { false } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION, { NEW_VERSION } },
              false,
              { true } },
            { { TRACE_TYPE_MARKER,
                TRACE_MARKER_TYPE_FILETYPE,
                { OFFLINE_FILE_TYPE_ARCH_X86_64 | OFFLINE_FILE_TYPE_ENCODINGS |
                  OFFLINE_FILE_TYPE_SYSCALL_NUMBERS |
                  OFFLINE_FILE_TYPE_BLOCKING_SYSCALLS } },
              true,
              { true } },
            { { TRACE_TYPE_THREAD, 0, { 0x4 } }, true, { true } },
            { { TRACE_TYPE_PID, 0, { 0x5 } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE, { 0x6 } },
              true,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PAGE_SIZE, { 0x1000 } },
              true,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 0x7 } },
              true,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0x8 } }, true, { true } },
            // We need at least one instruction with encodings to make record_filter
            // output
            // the trace.
            { { TRACE_TYPE_ENCODING, 3, { ENCODING } }, true, { true } },
            { { TRACE_TYPE_INSTR, 3, { PC } }, true, { true } },

            { { TRACE_TYPE_FOOTER, 0, { 0x0 } }, true, { true } },
        };

        // Construct modify_marker_value_filter_t.
        std::vector<uint64_t> modify_marker_value_pairs_list = {
            TRACE_MARKER_TYPE_VERSION, NEW_VERSION
        };
        std::vector<std::unique_ptr<record_filter_func_t>> filters;
        auto modify_marker_value_filter = std::unique_ptr<record_filter_func_t>(
            new dynamorio::drmemtrace::modify_marker_value_filter_t(
                modify_marker_value_pairs_list));
        if (!modify_marker_value_filter->get_error_string().empty()) {
            fprintf(stderr, "Couldn't construct a modify_marker_value_filter %s",
                    modify_marker_value_filter->get_error_string().c_str());
            return false;
        }
        filters.push_back(std::move(modify_marker_value_filter));

        // Construct record_filter_t.
        test_record_filter_t record_filter(std::move(filters), 0, /*write_archive=*/true);

        // Run the test.
        if (!process_entries_and_check_result(&record_filter, entries, 0).empty())
            return false;
    }

    fprintf(stderr, "test_modify_marker_value_filter passed\n");
    return true;
}

static bool
test_cache_and_type_filter()
{
    // We test two configurations:
    // 1. filter data address stream using a cache, and filter function markers
    //    and encoding entries, without any stop timestamp.
    // 2. filter data and instruction address stream using a cache, with a
    //    stop timestamp.
    std::vector<test_case_t> entries = {
        // Trace shard header.
        { { TRACE_TYPE_HEADER, 0, { 0x1 } }, true, { true, true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION, { 0x2 } },
          true,
          { true, true } },
        // File type, also modified by the record_filter based on the filtering
        // done by the filter functions.
        { { TRACE_TYPE_MARKER,
            TRACE_MARKER_TYPE_FILETYPE,
            { OFFLINE_FILE_TYPE_NO_OPTIMIZATIONS | OFFLINE_FILE_TYPE_ENCODINGS } },
          true,
          { false, false } },
        { { TRACE_TYPE_MARKER,
            TRACE_MARKER_TYPE_FILETYPE,
            { OFFLINE_FILE_TYPE_NO_OPTIMIZATIONS | OFFLINE_FILE_TYPE_DFILTERED } },
          false,
          { true, false } },
        { { TRACE_TYPE_MARKER,
            TRACE_MARKER_TYPE_FILETYPE,
            { OFFLINE_FILE_TYPE_NO_OPTIMIZATIONS | OFFLINE_FILE_TYPE_ENCODINGS |
              OFFLINE_FILE_TYPE_DFILTERED | OFFLINE_FILE_TYPE_IFILTERED |
              OFFLINE_FILE_TYPE_BIMODAL_FILTERED_WARMUP } },
          false,
          { false, true } },
        { { TRACE_TYPE_THREAD, 0, { 0x4 } }, true, { true, true } },
        { { TRACE_TYPE_PID, 0, { 0x5 } }, true, { true, true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE, { 0x6 } },
          true,
          { true, true } },

        // Unit header.
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 0x7 } },
          true,
          { true, true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0x8 } },
          true,
          { true, true } },
        { { TRACE_TYPE_ENCODING, 4, { 0xf00d } }, true, { false, true } },
        { { TRACE_TYPE_INSTR, 4, { 0xaa00 } }, true, { true, true } },
        { { TRACE_TYPE_WRITE, 4, { 0xaa80 } }, true, { true, true } },

        // Unit header.
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 0x9 } },
          true,
          { true, true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0xa } },
          true,
          { true, true } },
        // Filtered out by cache_filter.
        { { TRACE_TYPE_WRITE, 4, { 0xaa90 } }, true, { false, false } },
        // For the 1st test: filtered out by type_filter.
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_ID, { 0xb } },
          true,
          { false, true } },

        // Unit header.
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 0xc } },
          true,
          { true, true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0xd } },
          true,
          { true, true } },
        // For the 1st test: All function markers are filtered out
        // by type filter.
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_ID, { 0xe } },
          true,
          { false, true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_ARG, { 0xf } },
          true,
          { false, true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_RETADDR, { 0xa0 } },
          true,
          { false, true } },
        // For the 1st test, these encoding entries are filtered out by
        // the type_filter.
        // For the 2nd test, these encoding entries are delayed since the
        // following instruction at PC 0xaa80 is filtered out by the
        // cache_filter.
        { { TRACE_TYPE_ENCODING, 4, { 0x8bad } }, true, { false, false } },
        { { TRACE_TYPE_ENCODING, 2, { 0xf00d } }, true, { false, false } },
        { { TRACE_TYPE_INSTR, 6, { 0xaa80 } }, true, { true, false } },
        // Filtered out by the cache_filter.
        { { TRACE_TYPE_READ, 4, { 0xaaa0 } }, true, { false, false } },

        // Filter endpoint marker. Only added in the 2nd test where
        // we specify a stop_timestamp.
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILTER_ENDPOINT, { 0 } },
          false,
          { false, true } },

        // Unit header.
        // For the 2nd test: Since this timestamp is greater than the
        // last_timestamp set below, all later entries will be output
        // regardless of the configured filter.
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 0xabcdef } },
          true,
          { true, true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0xa0 } },
          true,
          { true, true } },
        // For the 1st test: Filtered out by type_filter.
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_ID, { 0xa1 } },
          true,
          { false, true } },
        // For the 1st test: encoding entries are filtered out by type_filter.
        { { TRACE_TYPE_ENCODING, 4, { 0xdead } }, true, { false, true } },
        { { TRACE_TYPE_ENCODING, 2, { 0xbeef } }, true, { false, true } },
        { { TRACE_TYPE_INSTR, 6, { 0xab80 } }, true, { true, true } },
        // For the 2nd test: Delayed encodings from the previous instance
        // of the instruction at PC 0xaa80 that was filtered out.
        { { TRACE_TYPE_ENCODING, 4, { 0x8bad } }, false, { false, true } },
        { { TRACE_TYPE_ENCODING, 2, { 0xf00d } }, false, { false, true } },
        { { TRACE_TYPE_INSTR, 6, { 0xaa80 } }, true, { true, true } },
        // Trace shard footer.
        { { TRACE_TYPE_FOOTER, 0, { 0xa2 } }, true, { true, true } }
    };

    for (int k = 0; k < 2; ++k) {
        // Construct record_filter_func_ts.
        std::vector<std::unique_ptr<record_filter_func_t>> filters;
        auto cache_filter = std::unique_ptr<record_filter_func_t>(
            new dynamorio::drmemtrace::cache_filter_t(
                /*cache_associativity=*/1, /*cache_line_size=*/64, /*cache_size=*/128,
                /*filter_data=*/true, /*filter_instrs=*/k == 1));
        if (cache_filter->get_error_string() != "") {
            fprintf(stderr, "Couldn't construct a cache_filter %s",
                    cache_filter->get_error_string().c_str());
            return false;
        }
        filters.push_back(std::move(cache_filter));

        if (k == 0) {
            auto type_filter = std::unique_ptr<record_filter_func_t>(
                new dynamorio::drmemtrace::type_filter_t({ TRACE_TYPE_ENCODING },
                                                         { TRACE_MARKER_TYPE_FUNC_ID,
                                                           TRACE_MARKER_TYPE_FUNC_RETADDR,
                                                           TRACE_MARKER_TYPE_FUNC_ARG }));
            if (type_filter->get_error_string() != "") {
                fprintf(stderr, "Couldn't construct a type_filter %s",
                        type_filter->get_error_string().c_str());
                return false;
            }
            filters.push_back(std::move(type_filter));
        }

        // Construct record_filter_t.
        uint64_t stop_timestamp = k == 0 ? 0 : 0xabcdee;
        auto record_filter = std::unique_ptr<test_record_filter_t>(
            new test_record_filter_t(std::move(filters), stop_timestamp));
        if (!process_entries_and_check_result(record_filter.get(), entries, k).empty())
            return false;
    }
    fprintf(stderr, "test_cache_and_type_filter passed\n");
    return true;
}

static bool
test_chunk_update()
{
    {
        // Test that the ordinal marker is updated on removing records.
        // From Chunk 1 we remove 3 visible records (the _FUNC_ ones); the encodings
        // are also removed but are not visible in the record count.
        std::vector<test_case_t> entries = {
            // Header.
            { { TRACE_TYPE_HEADER, 0, { 0x1 } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION, { 0x2 } }, true, { true } },
            { { TRACE_TYPE_MARKER,
                TRACE_MARKER_TYPE_FILETYPE,
                { OFFLINE_FILE_TYPE_ENCODINGS } },
              true,
              { false } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE, { 0 } }, false, { true } },
            { { TRACE_TYPE_THREAD, 0, { 0x4 } }, true, { true } },
            { { TRACE_TYPE_PID, 0, { 0x5 } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE, { 0x6 } },
              true,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT, { 0x2 } },
              true,
              { true } },
            // Chunk 1.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 0x7 } },
              true,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0x8 } }, true, { true } },
            { { TRACE_TYPE_ENCODING, 2, { 0xf00d } }, true, { false } },
            { { TRACE_TYPE_INSTR, 2, { 0x1234 } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_ID, { 0 } }, true, { false } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_RETADDR, { 0 } },
              true,
              { false } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_ARG, { 0 } }, true, { false } },
            { { TRACE_TYPE_ENCODING, 2, { 0xf00d } }, true, { false } },
            { { TRACE_TYPE_INSTR, 2, { 0x1235 } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_FOOTER, { 0 } },
              true,
              { true } },
            // Chunk 2.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RECORD_ORDINAL, { 12 } },
              true,
              { false } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RECORD_ORDINAL, { 9 } },
              false,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 0x7 } },
              true,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0x8 } }, true, { true } },
            { { TRACE_TYPE_ENCODING, 2, { 0xf00d } }, true, { false } },
            { { TRACE_TYPE_INSTR, 2, { 0x1236 } }, true, { true } },
            { { TRACE_TYPE_FOOTER, 0, { 0xa2 } }, true, { true } },
        };
        std::vector<std::unique_ptr<record_filter_func_t>> filters;
        auto filter = std::unique_ptr<record_filter_func_t>(
            new dynamorio::drmemtrace::type_filter_t({ TRACE_TYPE_ENCODING },
                                                     { TRACE_MARKER_TYPE_FUNC_ID,
                                                       TRACE_MARKER_TYPE_FUNC_RETADDR,
                                                       TRACE_MARKER_TYPE_FUNC_ARG }));
        if (!filter->get_error_string().empty()) {
            fprintf(stderr, "Couldn't construct a type_filter %s",
                    filter->get_error_string().c_str());
            return false;
        }
        filters.push_back(std::move(filter));
        auto record_filter = std::unique_ptr<test_record_filter_t>(
            new test_record_filter_t(std::move(filters), 0, /*write_archive=*/true));
        if (!process_entries_and_check_result(record_filter.get(), entries, 0).empty())
            return false;
    }
    {
        // Test that a filtered-out instr doesn't have new-chunk encodings added.
        class ordinal_filter_t : public record_filter_t::record_filter_func_t {
        public:
            ordinal_filter_t(std::set<int> ordinals)
                : ordinals_(ordinals)
            {
            }
            void *
            parallel_shard_init(memtrace_stream_t *shard_stream,
                                bool partial_trace_filter) override
            {
                return nullptr;
            }
            bool
            parallel_shard_filter(
                trace_entry_t &entry, void *shard_data,
                record_filter_t::record_filter_info_t &record_filter_info) override
            {
                bool res = true;
                if (type_is_instr(static_cast<trace_type_t>(entry.type))) {
                    if (ordinals_.find(cur_ord_) != ordinals_.end())
                        res = false;
                    ++cur_ord_;
                }
                return res;
            }
            bool
            parallel_shard_exit(void *shard_data) override
            {
                return true;
            }

        private:
            // Our test class supports only a single small shard.
            std::set<int> ordinals_;
            int cur_ord_ = 0;
        };
        constexpr addr_t PC_A = 0x1234;
        constexpr addr_t PC_B = 0x5678;
        constexpr addr_t ENCODING_A = 0x4321;
        constexpr addr_t ENCODING_B = 0x8765;
        // We have the following where "e" means encoding and | divides chunks and
        // x means we removed it:
        //   "eA A A | eB B eA" => "eA A x eB | x eA"
        // We check to ensure the 2nd B, now removed, has no encoding added.
        std::vector<test_case_t> entries = {
            // Header.
            { { TRACE_TYPE_HEADER, 0, { 0x1 } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION, { 0x2 } }, true, { true } },
            { { TRACE_TYPE_MARKER,
                TRACE_MARKER_TYPE_FILETYPE,
                { OFFLINE_FILE_TYPE_ENCODINGS } },
              true,
              { true } },
            { { TRACE_TYPE_THREAD, 0, { 0x4 } }, true, { true } },
            { { TRACE_TYPE_PID, 0, { 0x5 } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE, { 0x6 } },
              true,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT, { 0x3 } },
              true,
              { true } },
            // Chunk 1.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 0x7 } },
              true,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0x8 } }, true, { true } },
            { { TRACE_TYPE_ENCODING, 2, { ENCODING_A } }, true, { true } },
            { { TRACE_TYPE_INSTR, 2, { PC_A } }, true, { true } },
            { { TRACE_TYPE_INSTR, 2, { PC_A } }, true, { true } },
            { { TRACE_TYPE_INSTR, 2, { PC_A } }, true, { false } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_FOOTER, { 0 } },
              true,
              { false } },
            // Chunk 2.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RECORD_ORDINAL, { 10 } },
              true,
              { false } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 0x8 } },
              true,
              { false } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0x8 } }, true, { false } },
            { { TRACE_TYPE_ENCODING, 2, { ENCODING_B } }, true, { true } },
            { { TRACE_TYPE_INSTR, 2, { PC_B } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_FOOTER, { 0 } },
              false,
              { true } },
            // New chunk 2.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RECORD_ORDINAL, { 10 } },
              false,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 0x8 } },
              false,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0x8 } }, false, { true } },
            // This is the heart of this test: there should be no inserted new-chunk
            // encoding for this filtered-out instruction.
            { { TRACE_TYPE_INSTR, 2, { PC_B } }, true, { false } },
            { { TRACE_TYPE_ENCODING, 2, { ENCODING_A } }, true, { true } },
            { { TRACE_TYPE_INSTR, 2, { PC_A } }, true, { true } },
            { { TRACE_TYPE_FOOTER, 0, { 0xa2 } }, true, { true } },
        };
        std::vector<std::unique_ptr<record_filter_func_t>> filters;
        auto filter =
            std::unique_ptr<record_filter_func_t>(new ordinal_filter_t({ 2, 4 }));
        if (!filter->get_error_string().empty()) {
            fprintf(stderr, "Couldn't construct a pc_filter %s",
                    filter->get_error_string().c_str());
            return false;
        }
        filters.push_back(std::move(filter));
        auto record_filter = std::unique_ptr<test_record_filter_t>(
            new test_record_filter_t(std::move(filters), 0, /*write_archive=*/true));
        if (!process_entries_and_check_result(record_filter.get(), entries, 0).empty())
            return false;
    }
    fprintf(stderr, "test_chunk_update passed\n");
    return true;
}

static bool
test_trim_filter()
{
    constexpr addr_t TID = 5;
    constexpr addr_t PC_A = 0x1234;
    constexpr addr_t ENCODING_A = 0x4321;
    constexpr addr_t PC_B = 0x5678;
    constexpr addr_t ENCODING_B = 0x8765;
    constexpr addr_t WINDOW_ID_0 = 0x0;
    constexpr addr_t WINDOW_ID_1 = 0x1;
    {
        // Test invalid parameters: trim_before_timestamp > trim_after_timestamp.
        constexpr uint64_t TRIM_BEFORE_TIMESTAMP = 150;
        constexpr uint64_t TRIM_AFTER_TIMESTAMP = 149;
        auto filter = std::unique_ptr<record_filter_func_t>(
            new dynamorio::drmemtrace::trim_filter_t(TRIM_BEFORE_TIMESTAMP,
                                                     TRIM_AFTER_TIMESTAMP));
        std::string expected_error_string =
            "trim_before_timestamp = " + std::to_string(TRIM_BEFORE_TIMESTAMP) +
            " must be less than trim_after_timestamp = " +
            std::to_string(TRIM_AFTER_TIMESTAMP) + ". ";
        if (filter->get_error_string() != expected_error_string) {
            fprintf(stderr, "Failed to return an error on invalid params");
            return false;
        }
    }
    {
        // Test invalid parameters: trim_before_timestamp == trim_after_timestamp.
        constexpr uint64_t TRIM_BEFORE_TIMESTAMP = 150;
        constexpr uint64_t TRIM_AFTER_TIMESTAMP = 150;
        auto filter = std::unique_ptr<record_filter_func_t>(
            new dynamorio::drmemtrace::trim_filter_t(TRIM_BEFORE_TIMESTAMP,
                                                     TRIM_AFTER_TIMESTAMP));
        std::string expected_error_string =
            "trim_before_timestamp = " + std::to_string(TRIM_BEFORE_TIMESTAMP) +
            " must be less than trim_after_timestamp = " +
            std::to_string(TRIM_AFTER_TIMESTAMP) + ". ";
        if (filter->get_error_string() != expected_error_string) {
            fprintf(stderr, "Failed to return an error on invalid params");
            return false;
        }
    }
    {
        // Test invalid parameters: trim_before_instr > trim_after_instr.
        constexpr uint64_t TRIM_BEFORE_INSTR = 250;
        constexpr uint64_t TRIM_AFTER_INSTR = 249;
        auto filter = std::unique_ptr<record_filter_func_t>(
            new dynamorio::drmemtrace::trim_filter_t(0, 0, TRIM_BEFORE_INSTR,
                                                     TRIM_AFTER_INSTR));
        std::string expected_error_string =
            "trim_before_instr = " + std::to_string(TRIM_BEFORE_INSTR) +
            " must be less than trim_after_instr = " + std::to_string(TRIM_AFTER_INSTR) +
            ".";
        if (filter->get_error_string() != expected_error_string) {
            fprintf(stderr, "Failed to return an error on invalid params");
            return false;
        }
    }
    {
        // Test invalid parameters: trimming by timestamp and instruction ordinal at the
        // same time.
        constexpr uint64_t TRIM_BEFORE_TIMESTAMP = 150;
        constexpr uint64_t TRIM_AFTER_TIMESTAMP = 149;
        constexpr uint64_t TRIM_BEFORE_INSTR = 250;
        constexpr uint64_t TRIM_AFTER_INSTR = 249;
        auto filter = std::unique_ptr<record_filter_func_t>(
            new dynamorio::drmemtrace::trim_filter_t(
                TRIM_BEFORE_TIMESTAMP, TRIM_AFTER_TIMESTAMP, TRIM_BEFORE_INSTR,
                TRIM_AFTER_INSTR));
        std::string expected_error_string =
            "trim_[before | after]_timestamp and trim_[before | after]_instr cannot be "
            "used at the same time";
        if (filter->get_error_string() != expected_error_string) {
            fprintf(stderr, "Failed to return an error on invalid params");
            return false;
        }
    }
    {
        constexpr uint64_t TRIM_BEFORE_INSTR = 1;
        constexpr uint64_t TRIM_AFTER_INSTR = 3;
        // Test trimming of a trace using instruction ordinals.
        std::vector<test_case_t> entries = {
            // Header.
            { { TRACE_TYPE_HEADER, 0, { 0x1 } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION, { 0x2 } }, true, { true } },
            { { TRACE_TYPE_MARKER,
                TRACE_MARKER_TYPE_FILETYPE,
                { OFFLINE_FILE_TYPE_ENCODINGS } },
              true,
              { true } },
            { { TRACE_TYPE_THREAD, 0, { TID } }, true, { true } },
            { { TRACE_TYPE_PID, 0, { 0x5 } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE, { 0x6 } },
              true,
              { true } },
            // Chunk 1.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT, { 5 } },
              true,
              { true } },
            // Removal of trim_before_instr = 1 starts here.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 1 } },
              true,
              { false } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0 } }, true, { false } },
            { { TRACE_TYPE_ENCODING, 2, { ENCODING_A } }, true, { false } },
            // instruction ordinal = 1 (removed).
            { { TRACE_TYPE_INSTR, 2, { PC_A } }, true, { false } },
            // Removal of trim_before_instr = 1 ends here.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 2 } }, true, { true } },
            { { TRACE_TYPE_ENCODING, 2, { ENCODING_A } }, false, { true } },
            // instruction ordinal = 2.
            { { TRACE_TYPE_INSTR, 2, { PC_A } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 3 } }, true, { true } },
            // instruction ordinal = 3.
            { { TRACE_TYPE_INSTR, 2, { PC_A } }, true, { true } },
            // Removal of trim_after_instr_instr = 3 starts here.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 4 } },
              true,
              { false } },
            // instruction ordinal = 4 (removed).
            { { TRACE_TYPE_INSTR, 2, { PC_A } }, true, { false } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 5 } },
              true,
              { false } },
            // instruction ordinal = 5 (removed).
            { { TRACE_TYPE_INSTR, 2, { PC_A } }, true, { false } },
            // Removal of trim_after_instr_instr = 3 ends here.
            // These footer records should remain.
            { { TRACE_TYPE_THREAD_EXIT, 0, { TID } }, true, { true } },
            { { TRACE_TYPE_FOOTER, 0, { 0xa2 } }, true, { true } },
        };
        std::vector<std::unique_ptr<record_filter_func_t>> filters;
        auto filter = std::unique_ptr<record_filter_func_t>(
            new dynamorio::drmemtrace::trim_filter_t(0, 0, TRIM_BEFORE_INSTR,
                                                     TRIM_AFTER_INSTR));
        if (!filter->get_error_string().empty()) {
            fprintf(stderr, "Couldn't construct a trim_filter %s",
                    filter->get_error_string().c_str());
            return false;
        }
        filters.push_back(std::move(filter));
        auto record_filter = std::unique_ptr<test_record_filter_t>(
            new test_record_filter_t(std::move(filters), 0, /*write_archive=*/true));
        if (!process_entries_and_check_result(record_filter.get(), entries, 0).empty())
            return false;
    }
    {
        // Test trimming of a multi windows trace.
        std::vector<test_case_t> entries = {
            // Header.
            { { TRACE_TYPE_HEADER, 0, { 0x1 } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION, { 0x2 } }, true, { true } },
            { { TRACE_TYPE_MARKER,
                TRACE_MARKER_TYPE_FILETYPE,
                { OFFLINE_FILE_TYPE_ENCODINGS } },
              true,
              { true } },
            { { TRACE_TYPE_THREAD, 0, { TID } }, true, { true } },
            { { TRACE_TYPE_PID, 0, { 0x5 } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE, { 0x6 } },
              true,
              { true } },
            // Chunk 1.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT, { 2 } },
              true,
              { true } },
            // Removal before timestamp starts here.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 40 } },
              true,
              { false } },
            // This is a window-trace. Even though we already started trimming, we always
            // emit the first window marker.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_WINDOW_ID, { WINDOW_ID_0 } },
              true,
              { true } },
            // Error: we cannot have multiple windows in the same trace when trimming.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_WINDOW_ID, { WINDOW_ID_1 } },
              true,
              { false } },
            // Removal before timestamp ends here.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 100 } },
              true,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0 } }, true, { true } },
            { { TRACE_TYPE_ENCODING, 2, { ENCODING_A } }, true, { true } },
            { { TRACE_TYPE_INSTR, 2, { PC_A } }, true, { true } },
            // Removal after timestamp starts here.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 200 } },
              true,
              { false } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0 } }, true, { false } },
            { { TRACE_TYPE_ENCODING, 2, { ENCODING_B } }, true, { false } },
            { { TRACE_TYPE_INSTR, 2, { PC_B } }, true, { false } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_FOOTER, { 0 } },
              true,
              { false } },
            // Chunk 2.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RECORD_ORDINAL, { 12 } },
              true,
              { false } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 200 } },
              true,
              { false } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0 } }, true, { false } },
            { { TRACE_TYPE_ENCODING, 2, { ENCODING_B } }, true, { false } },
            // Removal after timestamp ends here.
            { { TRACE_TYPE_INSTR, 2, { PC_B } }, true, { false } },
            // These footer records should remain.
            { { TRACE_TYPE_THREAD_EXIT, 0, { TID } }, true, { true } },
            { { TRACE_TYPE_FOOTER, 0, { 0xa2 } }, true, { true } },
        };
        std::vector<std::unique_ptr<record_filter_func_t>> filters;
        auto filter = std::unique_ptr<record_filter_func_t>(
            new dynamorio::drmemtrace::trim_filter_t(50, 150));
        if (!filter->get_error_string().empty()) {
            fprintf(stderr, "Couldn't construct a trim_filter %s",
                    filter->get_error_string().c_str());
            return false;
        }
        filters.push_back(std::move(filter));
        auto record_filter = std::unique_ptr<test_record_filter_t>(
            new test_record_filter_t(std::move(filters), 0, /*write_archive=*/true));
        std::string error_string =
            process_entries_and_check_result(record_filter.get(), entries, 0);
        // The trimming should fail, as the trace contains multiple windows with different
        // IDs.
        if (error_string.empty())
            return false;
        std::ostringstream expected_error_string;
        expected_error_string << "Filtering failed on entry 9: Filter error: "
                                 "Trimming a trace with multiple windows is not "
                                 "supported. Previous window_id = "
                              << WINDOW_ID_0 << ", current window_id = " << WINDOW_ID_1;
        if (error_string != expected_error_string.str())
            return false;
    }
    {
        // Test trimming of a single window trace.
        std::vector<test_case_t> entries = {
            // Header.
            { { TRACE_TYPE_HEADER, 0, { 0x1 } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION, { 0x2 } }, true, { true } },
            { { TRACE_TYPE_MARKER,
                TRACE_MARKER_TYPE_FILETYPE,
                { OFFLINE_FILE_TYPE_ENCODINGS } },
              true,
              { true } },
            { { TRACE_TYPE_THREAD, 0, { TID } }, true, { true } },
            { { TRACE_TYPE_PID, 0, { 0x5 } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE, { 0x6 } },
              true,
              { true } },
            // Chunk 1.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT, { 2 } },
              true,
              { true } },
            // Removal before timestamp starts here.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 40 } },
              true,
              { false } },
            // This is a window-trace. Even though we already started trimming, we always
            // emit the first window marker.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_WINDOW_ID, { WINDOW_ID_0 } },
              true,
              { true } },
            // We won't emit following window markers because we are in a removed region
            // of the trace.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_WINDOW_ID, { WINDOW_ID_0 } },
              true,
              { false } },
            // Removal before timestamp ends here.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 100 } },
              true,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0 } }, true, { true } },
            { { TRACE_TYPE_ENCODING, 2, { ENCODING_A } }, true, { true } },
            { { TRACE_TYPE_INSTR, 2, { PC_A } }, true, { true } },
            // Removal after timestamp starts here.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 200 } },
              true,
              { false } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0 } }, true, { false } },
            { { TRACE_TYPE_ENCODING, 2, { ENCODING_B } }, true, { false } },
            { { TRACE_TYPE_INSTR, 2, { PC_B } }, true, { false } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_FOOTER, { 0 } },
              true,
              { false } },
            // Chunk 2.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RECORD_ORDINAL, { 12 } },
              true,
              { false } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 200 } },
              true,
              { false } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0 } }, true, { false } },
            { { TRACE_TYPE_ENCODING, 2, { ENCODING_B } }, true, { false } },
            // Removal after timestamp ends here.
            { { TRACE_TYPE_INSTR, 2, { PC_B } }, true, { false } },
            // These footer records should remain.
            { { TRACE_TYPE_THREAD_EXIT, 0, { TID } }, true, { true } },
            { { TRACE_TYPE_FOOTER, 0, { 0xa2 } }, true, { true } },
        };
        std::vector<std::unique_ptr<record_filter_func_t>> filters;
        auto filter = std::unique_ptr<record_filter_func_t>(
            new dynamorio::drmemtrace::trim_filter_t(50, 150));
        if (!filter->get_error_string().empty()) {
            fprintf(stderr, "Couldn't construct a trim_filter %s",
                    filter->get_error_string().c_str());
            return false;
        }
        filters.push_back(std::move(filter));
        auto record_filter = std::unique_ptr<test_record_filter_t>(
            new test_record_filter_t(std::move(filters), 0, /*write_archive=*/true));
        if (!process_entries_and_check_result(record_filter.get(), entries, 0).empty())
            return false;
    }
    {
        // Test removing from mid-way in the 1st chunk to the very end.
        std::vector<test_case_t> entries = {
            // Header.
            { { TRACE_TYPE_HEADER, 0, { 0x1 } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION, { 0x2 } }, true, { true } },
            { { TRACE_TYPE_MARKER,
                TRACE_MARKER_TYPE_FILETYPE,
                { OFFLINE_FILE_TYPE_ENCODINGS } },
              true,
              { true } },
            { { TRACE_TYPE_THREAD, 0, { TID } }, true, { true } },
            { { TRACE_TYPE_PID, 0, { 0x5 } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE, { 0x6 } },
              true,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT, { 2 } },
              true,
              { true } },
            // Chunk 1.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 100 } },
              true,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0 } }, true, { true } },
            { { TRACE_TYPE_ENCODING, 2, { ENCODING_A } }, true, { true } },
            { { TRACE_TYPE_INSTR, 2, { PC_A } }, true, { true } },
            // Removal starts here.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 200 } },
              true,
              { false } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0 } }, true, { false } },
            { { TRACE_TYPE_ENCODING, 2, { ENCODING_B } }, true, { false } },
            { { TRACE_TYPE_INSTR, 2, { PC_B } }, true, { false } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_FOOTER, { 0 } },
              true,
              { false } },
            // Chunk 2.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RECORD_ORDINAL, { 12 } },
              true,
              { false } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 200 } },
              true,
              { false } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0 } }, true, { false } },
            { { TRACE_TYPE_ENCODING, 2, { ENCODING_B } }, true, { false } },
            { { TRACE_TYPE_INSTR, 2, { PC_B } }, true, { false } },
            // These footer records should remain.
            { { TRACE_TYPE_THREAD_EXIT, 0, { TID } }, true, { true } },
            { { TRACE_TYPE_FOOTER, 0, { 0xa2 } }, true, { true } },
        };
        std::vector<std::unique_ptr<record_filter_func_t>> filters;
        auto filter = std::unique_ptr<record_filter_func_t>(
            new dynamorio::drmemtrace::trim_filter_t(50, 150));
        if (!filter->get_error_string().empty()) {
            fprintf(stderr, "Couldn't construct a trim_filter %s",
                    filter->get_error_string().c_str());
            return false;
        }
        filters.push_back(std::move(filter));
        auto record_filter = std::unique_ptr<test_record_filter_t>(
            new test_record_filter_t(std::move(filters), 0, /*write_archive=*/true));
        if (!process_entries_and_check_result(record_filter.get(), entries, 0).empty())
            return false;
    }
    {
        // Test removing from the start to mid-way in the 1st chunk.
        // This requires repeating encodings in the new chunks.
        std::vector<test_case_t> entries = {
            // Header.
            { { TRACE_TYPE_HEADER, 0, { 0x1 } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION, { 0x2 } }, true, { true } },
            { { TRACE_TYPE_MARKER,
                TRACE_MARKER_TYPE_FILETYPE,
                { OFFLINE_FILE_TYPE_ENCODINGS } },
              true,
              { true } },
            { { TRACE_TYPE_THREAD, 0, { TID } }, true, { true } },
            { { TRACE_TYPE_PID, 0, { 0x5 } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE, { 0x6 } },
              true,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT, { 2 } },
              true,
              { true } },
            // Original chunk 1.
            // Removal starts here.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 100 } },
              true,
              { false } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0 } }, true, { false } },
            { { TRACE_TYPE_ENCODING, 2, { ENCODING_B } }, true, { false } },
            { { TRACE_TYPE_INSTR, 2, { PC_B } }, true, { false } },
            // Removal ends here.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 200 } },
              true,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0 } }, true, { true } },
            { { TRACE_TYPE_ENCODING, 2, { ENCODING_B } }, false, { true } },
            { { TRACE_TYPE_INSTR, 2, { PC_B } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_FOOTER, { 0 } },
              true,
              { false } },
            // Original chunk 2.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RECORD_ORDINAL, { 12 } },
              true,
              { false } },
            // Dup timestamp;cpuid should be removed.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 200 } },
              true,
              { false } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0 } }, true, { false } },
            // This encoding is not repeated b/c this is now in the same chunk as
            // the prior instance of this same instr.
            { { TRACE_TYPE_ENCODING, 2, { ENCODING_B } }, true, { false } },
            { { TRACE_TYPE_INSTR, 2, { PC_B } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_FOOTER, { 0 } },
              false,
              { true } },
            // New chunk 2.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RECORD_ORDINAL, { 9 } },
              false,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 200 } },
              false,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0 } }, false, { true } },
            // This encoding is added since it is the first instance in a new chunk.
            { { TRACE_TYPE_ENCODING, 2, { ENCODING_B } }, false, { true } },
            { { TRACE_TYPE_INSTR, 2, { PC_B } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_FOOTER, { 0 } },
              true,
              { false } },
            // Original chunk 3.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RECORD_ORDINAL, { 12 } },
              true,
              { false } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 200 } },
              true,
              { false } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0 } }, true, { false } },
            { { TRACE_TYPE_ENCODING, 2, { ENCODING_B } }, true, { false } },
            { { TRACE_TYPE_INSTR, 2, { PC_B } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_FOOTER, { 1 } },
              false,
              { true } },
            // New chunk 3.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RECORD_ORDINAL, { 12 } },
              false,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 200 } },
              false,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0 } }, false, { true } },
            { { TRACE_TYPE_THREAD_EXIT, 0, { TID } }, true, { true } },
            { { TRACE_TYPE_FOOTER, 0, { 0xa2 } }, true, { true } },
        };
        std::vector<std::unique_ptr<record_filter_func_t>> filters;
        auto filter = std::unique_ptr<record_filter_func_t>(
            new dynamorio::drmemtrace::trim_filter_t(150, 600));
        if (!filter->get_error_string().empty()) {
            fprintf(stderr, "Couldn't construct a trim_filter %s",
                    filter->get_error_string().c_str());
            return false;
        }
        filters.push_back(std::move(filter));
        auto record_filter = std::unique_ptr<test_record_filter_t>(
            new test_record_filter_t(std::move(filters), 0, /*write_archive=*/true));
        if (!process_entries_and_check_result(record_filter.get(), entries, 0).empty())
            return false;
    }
    {
        // Test removing a zero-instruction thread.
        std::vector<test_case_t> entries = {
            // Header.
            { { TRACE_TYPE_HEADER, 0, { 0x1 } }, true, { false } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION, { 0x2 } },
              true,
              { false } },
            { { TRACE_TYPE_MARKER,
                TRACE_MARKER_TYPE_FILETYPE,
                { OFFLINE_FILE_TYPE_ENCODINGS } },
              true,
              { false } },
            { { TRACE_TYPE_THREAD, 0, { TID } }, true, { false } },
            { { TRACE_TYPE_PID, 0, { 0x5 } }, true, { false } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE, { 0x6 } },
              true,
              { false } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT, { 2 } },
              true,
              { false } },
            // Original chunk 1.
            // Removal starts here.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 100 } },
              true,
              { false } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0 } }, true, { false } },
            { { TRACE_TYPE_ENCODING, 2, { ENCODING_B } }, true, { false } },
            { { TRACE_TYPE_INSTR, 2, { PC_B } }, true, { false } },
            // Removal ends here.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 200 } },
              true,
              { false } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0 } }, true, { false } },
            { { TRACE_TYPE_THREAD_EXIT, 0, { TID } }, true, { false } },
            { { TRACE_TYPE_FOOTER, 0, { 0xa2 } }, true, { false } },
        };
        std::vector<std::unique_ptr<record_filter_func_t>> filters;
        auto filter = std::unique_ptr<record_filter_func_t>(
            new dynamorio::drmemtrace::trim_filter_t(150, 600));
        if (!filter->get_error_string().empty()) {
            fprintf(stderr, "Couldn't construct a trim_filter %s",
                    filter->get_error_string().c_str());
            return false;
        }
        filters.push_back(std::move(filter));
        auto record_filter = std::unique_ptr<test_record_filter_t>(
            new test_record_filter_t(std::move(filters), 0, /*write_archive=*/true));
        if (!process_entries_and_check_result(record_filter.get(), entries, 0).empty())
            return false;
    }
    {
        // Test removing from the start to mid-way in the 1st chunk while also
        // removing all encodings.
        std::vector<test_case_t> entries = {
            // Header.
            { { TRACE_TYPE_HEADER, 0, { 0x1 } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION, { 0x2 } }, true, { true } },
            { { TRACE_TYPE_MARKER,
                TRACE_MARKER_TYPE_FILETYPE,
                { OFFLINE_FILE_TYPE_ENCODINGS } },
              true,
              { false } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE, { 0 } }, false, { true } },
            { { TRACE_TYPE_THREAD, 0, { TID } }, true, { true } },
            { { TRACE_TYPE_PID, 0, { 0x5 } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE, { 0x6 } },
              true,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT, { 2 } },
              true,
              { true } },
            // Original chunk 1.
            // Removal starts here.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 100 } },
              true,
              { false } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0 } }, true, { false } },
            { { TRACE_TYPE_ENCODING, 2, { ENCODING_B } }, true, { false } },
            { { TRACE_TYPE_INSTR, 2, { PC_B } }, true, { false } },
            // Removal ends here.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 200 } },
              true,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0 } }, true, { true } },
            { { TRACE_TYPE_ENCODING, 2, { ENCODING_B } }, false, { false } },
            { { TRACE_TYPE_INSTR, 2, { PC_B } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_FOOTER, { 0 } },
              true,
              { false } },
            // Original chunk 2.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RECORD_ORDINAL, { 12 } },
              true,
              { false } },
            // Dup timestamp;cpuid should be removed.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 200 } },
              true,
              { false } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0 } }, true, { false } },
            { { TRACE_TYPE_ENCODING, 2, { ENCODING_B } }, true, { false } },
            { { TRACE_TYPE_INSTR, 2, { PC_B } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_FOOTER, { 0 } },
              false,
              { true } },
            // New chunk 2.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RECORD_ORDINAL, { 9 } },
              false,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 200 } },
              false,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0 } }, false, { true } },
            // An encoding would be added here, but we want it removed.
            { { TRACE_TYPE_ENCODING, 2, { ENCODING_B } }, false, { false } },
            { { TRACE_TYPE_INSTR, 2, { PC_B } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_FOOTER, { 0 } },
              true,
              { false } },
            // Original chunk 3.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RECORD_ORDINAL, { 12 } },
              true,
              { false } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 200 } },
              true,
              { false } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0 } }, true, { false } },
            { { TRACE_TYPE_ENCODING, 2, { ENCODING_B } }, true, { false } },
            { { TRACE_TYPE_INSTR, 2, { PC_B } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_FOOTER, { 1 } },
              false,
              { true } },
            // New chunk 3.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RECORD_ORDINAL, { 12 } },
              false,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 200 } },
              false,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0 } }, false, { true } },
            { { TRACE_TYPE_THREAD_EXIT, 0, { TID } }, true, { true } },
            { { TRACE_TYPE_FOOTER, 0, { 0xa2 } }, true, { true } },
        };
        std::vector<std::unique_ptr<record_filter_func_t>> filters;
        auto filter = std::unique_ptr<record_filter_func_t>(
            new dynamorio::drmemtrace::trim_filter_t(150, 600));
        if (!filter->get_error_string().empty()) {
            fprintf(stderr, "Couldn't construct a trim_filter %s",
                    filter->get_error_string().c_str());
            return false;
        }
        filters.push_back(std::move(filter));
        auto type_filter = std::unique_ptr<record_filter_func_t>(
            new dynamorio::drmemtrace::type_filter_t({ TRACE_TYPE_ENCODING }, {}));
        if (type_filter->get_error_string() != "") {
            fprintf(stderr, "Couldn't construct a type_filter %s",
                    type_filter->get_error_string().c_str());
            return false;
        }
        filters.push_back(std::move(type_filter));
        auto record_filter = std::unique_ptr<test_record_filter_t>(
            new test_record_filter_t(std::move(filters), 0, /*write_archive=*/true));
        if (!process_entries_and_check_result(record_filter.get(), entries, 0).empty())
            return false;
    }
    fprintf(stderr, "test_trim_filter passed\n");
    return true;
}

// Tests I/O for the record_filter on a legacy trace.
// We also have the tool.record_filter test which tests on a freshly generated
// zipfile trace.
static bool
test_null_filter()
{
    std::string output_dir = op_tmp_output_dir.get_value() + DIRSEP + "null_filter";
    if (!local_create_dir(output_dir.c_str())) {
        FATAL_ERROR("Failed to create filtered trace output dir %s", output_dir.c_str());
    }
    {
        // New scope so the record_filter_t destructor flushes schedule files.
        auto null_filter = std::unique_ptr<record_filter_func_t>(
            new dynamorio::drmemtrace::null_filter_t());
        std::vector<std::unique_ptr<record_filter_func_t>> filter_funcs;
        filter_funcs.push_back(std::move(null_filter));
        // We use a very small stop_timestamp for the record filter. This is to verify
        // that we emit the TRACE_MARKER_TYPE_FILTER_ENDPOINT marker for each thread even
        // if it starts after the given stop_timestamp. Since the stop_timestamp is so
        // small, all other entries are expected to stay.
        static constexpr uint64_t stop_timestamp_us = 1;
        auto record_filter = std::unique_ptr<dynamorio::drmemtrace::record_filter_t>(
            new dynamorio::drmemtrace::record_filter_t(
                output_dir, std::move(filter_funcs), stop_timestamp_us,
                /*verbosity=*/0));
        std::vector<record_analysis_tool_t *> tools;
        tools.push_back(record_filter.get());
        record_analyzer_t record_analyzer(op_trace_dir.get_value(), &tools[0],
                                          static_cast<int>(tools.size()));
        if (!record_analyzer) {
            FATAL_ERROR("Failed to initialize record filter: %s",
                        record_analyzer.get_error_string().c_str());
        }
        if (!record_analyzer.run()) {
            FATAL_ERROR("Failed to run record filter: %s",
                        record_analyzer.get_error_string().c_str());
        }
        if (!record_analyzer.print_stats()) {
            FATAL_ERROR("Failed to print record filter stats: %s",
                        record_analyzer.get_error_string().c_str());
        }
    }

    // Ensure schedule files were written out.  We leave validating their contents
    // to the end-to-end tests which run invariant_checker.
    std::string serial_path = output_dir + DIRSEP + DRMEMTRACE_SERIAL_SCHEDULE_FILENAME;
#ifdef HAS_ZLIB
    serial_path += ".gz";
#endif
    CHECK(dr_file_exists(serial_path.c_str()), "Serial schedule file missing\n");
    file_t fd = dr_open_file(serial_path.c_str(), DR_FILE_READ);
    CHECK(fd != INVALID_FILE, "Cannot open serial schedule file");
    uint64 file_size;
    CHECK(dr_file_size(fd, &file_size) && file_size > 0, "Serial schedule file empty");
    dr_close_file(fd);
#ifdef HAS_ZIP
    std::string cpu_path = output_dir + DIRSEP + DRMEMTRACE_CPU_SCHEDULE_FILENAME;
    CHECK(dr_file_exists(cpu_path.c_str()), "Cpu schedule file missing\n");
    fd = dr_open_file(cpu_path.c_str(), DR_FILE_READ);
    CHECK(fd != INVALID_FILE, "Cannot open cpu schedule file");
    CHECK(dr_file_size(fd, &file_size) && file_size > 0, "Cpu schedule file empty");
    dr_close_file(fd);
#endif

    basic_counts_t::counters_t c1 = get_basic_counts(op_trace_dir.get_value());
    // We expect one extra marker (TRACE_MARKER_TYPE_FILTER_ENDPOINT) for each thread.
    c1.other_markers += c1.shard_count;
    basic_counts_t::counters_t c2 = get_basic_counts(output_dir);
    CHECK(c1.instrs != 0, "Bad input trace\n");
    CHECK(c1 == c2, "Null filter returned different counts\n");
    fprintf(stderr, "test_null_filter passed\n");
    return true;
}

static bool
test_wait_filter()
{
    // Test that wait records (artificial timing during replay) are not preserved.
    constexpr addr_t TID = 5;
    constexpr addr_t PC_A = 0x1234;
    constexpr addr_t ENCODING_A = 0x4321;
    std::vector<test_case_t> entries = {
        { { TRACE_TYPE_HEADER, 0, { 0x1 } }, true, { true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION, { 0x2 } }, true, { true } },
        { { TRACE_TYPE_MARKER,
            TRACE_MARKER_TYPE_FILETYPE,
            { OFFLINE_FILE_TYPE_ENCODINGS } },
          true,
          { true } },
        { { TRACE_TYPE_THREAD, 0, { TID } }, true, { true } },
        { { TRACE_TYPE_PID, 0, { 0x5 } }, true, { true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE, { 0x6 } },
          true,
          { true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 100 } }, true, { true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0 } }, true, { true } },
        { { TRACE_TYPE_ENCODING, 2, { ENCODING_A } }, true, { true } },
        { { TRACE_TYPE_INSTR, 2, { PC_A } }, true, { true } },
        // Test wait and idle records.
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CORE_WAIT, { 0 } }, true, { false } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CORE_WAIT, { 0 } }, true, { false } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CORE_IDLE, { 0 } }, true, { true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CORE_WAIT, { 0 } }, true, { false } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CORE_IDLE, { 0 } }, true, { true } },
        { { TRACE_TYPE_THREAD_EXIT, 0, { TID } }, true, { true } },
        { { TRACE_TYPE_FOOTER, 0, { 0xa2 } }, true, { true } },
    };
    std::vector<std::unique_ptr<record_filter_func_t>> filters;
    auto record_filter = std::unique_ptr<test_record_filter_t>(
        new test_record_filter_t(std::move(filters), 0, /*write_archive=*/true));
    if (!process_entries_and_check_result(record_filter.get(), entries, 0).empty())
        return false;
    fprintf(stderr, "test_wait_filter passed\n");
    return true;
}

static bool
test_kernel_filter()
{
    // Test removal of kernel system call and context switch trace content.
    constexpr addr_t TID = 5;
    constexpr addr_t PC_A = 0x1234;
    constexpr addr_t ENCODING_A = 0x4321;
    constexpr addr_t PC_B = 0xabcd;
    constexpr addr_t ENCODING_B = 0xdbca;
    std::vector<test_case_t> entries = {
        { { TRACE_TYPE_HEADER, 0, { 0x1 } }, true, { true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION, { 0x2 } }, true, { true } },
        { { TRACE_TYPE_MARKER,
            TRACE_MARKER_TYPE_FILETYPE,
            { OFFLINE_FILE_TYPE_ARCH_X86_64 | OFFLINE_FILE_TYPE_ENCODINGS |
              OFFLINE_FILE_TYPE_KERNEL_SYSCALLS } },
          true,
          { false } },
        { { TRACE_TYPE_MARKER,
            TRACE_MARKER_TYPE_FILETYPE,
            { OFFLINE_FILE_TYPE_ARCH_X86_64 | OFFLINE_FILE_TYPE_ENCODINGS } },
          false,
          { true } },
        { { TRACE_TYPE_THREAD, 0, { TID } }, true, { true } },
        { { TRACE_TYPE_PID, 0, { 0x5 } }, true, { true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE, { 0x6 } },
          true,
          { true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 100 } }, true, { true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0 } }, true, { true } },
        { { TRACE_TYPE_ENCODING, 2, { ENCODING_A } }, true, { true } },
        { { TRACE_TYPE_INSTR, 2, { PC_A } }, true, { true } },

        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_SYSCALL, { 1 } }, true, { true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_SYSCALL_TRACE_START, { 1 } },
          true,
          { false } },
        { { TRACE_TYPE_ENCODING, 2, { ENCODING_B } }, true, { false } },
        { { TRACE_TYPE_INSTR, 2, { PC_B } }, true, { false } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_SYSCALL_TRACE_END, { 1 } },
          true,
          { false } },

        { { TRACE_TYPE_INSTR, 2, { PC_A } }, true, { true } },

        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CONTEXT_SWITCH_START, { 1 } },
          true,
          { false } },
        { { TRACE_TYPE_ENCODING, 2, { ENCODING_B } }, true, { false } },
        { { TRACE_TYPE_INSTR, 2, { PC_B } }, true, { false } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CONTEXT_SWITCH_END, { 1 } },
          true,
          { false } },
        { { TRACE_TYPE_INSTR, 2, { PC_A } }, true, { true } },

        // Kernel trace between hardware_event and hardware_context_return markers.
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_HARDWARE_EVENT, { 1 } },
          true,
          { false } },
        { { TRACE_TYPE_ENCODING, 2, { ENCODING_B } }, true, { false } },
        { { TRACE_TYPE_INSTR, 2, { PC_B } }, true, { false } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_HARDWARE_CONTEXT_RETURN, { 1 } },
          true,
          { false } },

        { { TRACE_TYPE_INSTR, 2, { PC_A } }, true, { true } },

        // Kernel trace between syscall markers and nested hardware_event markers.
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_SYSCALL_TRACE_START, { 1 } },
          true,
          { false } },
        { { TRACE_TYPE_INSTR, 2, { PC_B } }, true, { false } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_HARDWARE_EVENT, { 1 } },
          true,
          { false } },
        { { TRACE_TYPE_INSTR, 2, { PC_B } }, true, { false } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_HARDWARE_CONTEXT_RETURN, { 1 } },
          true,
          { false } },
        { { TRACE_TYPE_INSTR, 2, { PC_B } }, true, { false } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_SYSCALL_TRACE_END, { 1 } },
          true,
          { false } },

        { { TRACE_TYPE_INSTR, 2, { PC_A } }, true, { true } },
        { { TRACE_TYPE_THREAD_EXIT, 0, { TID } }, true, { true } },
        { { TRACE_TYPE_FOOTER, 0, { 0xa2 } }, true, { true } },
    };
    std::vector<std::unique_ptr<record_filter_func_t>> filters;
    auto kernel_filter = std::unique_ptr<record_filter_func_t>(
        new dynamorio::drmemtrace::kernel_filter_t());
    filters.push_back(std::move(kernel_filter));
    auto record_filter = std::unique_ptr<test_record_filter_t>(
        new test_record_filter_t(std::move(filters), 0, /*write_archive=*/true));
    if (!process_entries_and_check_result(record_filter.get(), entries, 0).empty())
        return false;
    fprintf(stderr, "test_kernel_filter passed\n");
    return true;
}

static bool
test_kernel_filter_except_syscalls()
{
    // Test keeping syscall content while removing other kernel content.
    constexpr addr_t TID = 5;
    constexpr addr_t PC_A = 0x1234;
    constexpr addr_t ENCODING_A = 0x4321;
    constexpr addr_t PC_B = 0xabcd;
    constexpr addr_t ENCODING_B = 0xdbca;
    std::vector<test_case_t> entries = {
        { { TRACE_TYPE_HEADER, 0, { 0x1 } }, true, { true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION, { 0x2 } }, true, { true } },
        { { TRACE_TYPE_MARKER,
            TRACE_MARKER_TYPE_FILETYPE,
            { OFFLINE_FILE_TYPE_ARCH_X86_64 | OFFLINE_FILE_TYPE_ENCODINGS |
              OFFLINE_FILE_TYPE_KERNEL_SYSCALLS } },
          true,
          { true } },
        { { TRACE_TYPE_THREAD, 0, { TID } }, true, { true } },
        { { TRACE_TYPE_PID, 0, { 0x5 } }, true, { true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE, { 0x6 } },
          true,
          { true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 100 } }, true, { true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0 } }, true, { true } },
        { { TRACE_TYPE_ENCODING, 2, { ENCODING_A } }, true, { true } },
        { { TRACE_TYPE_INSTR, 2, { PC_A } }, true, { true } },

        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_SYSCALL, { 1 } }, true, { true } },
        // Syscall trace - preserved.
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_SYSCALL_TRACE_START, { 1 } },
          true,
          { true } },
        { { TRACE_TYPE_ENCODING, 2, { ENCODING_B } }, true, { true } },
        { { TRACE_TYPE_INSTR, 2, { PC_B } }, true, { true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_SYSCALL_TRACE_END, { 1 } },
          true,
          { true } },

        { { TRACE_TYPE_INSTR, 2, { PC_A } }, true, { true } },

        // Context switch trace - removed.
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CONTEXT_SWITCH_START, { 1 } },
          true,
          { false } },
        { { TRACE_TYPE_ENCODING, 2, { ENCODING_B } }, true, { false } },
        { { TRACE_TYPE_INSTR, 2, { PC_B } }, true, { false } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CONTEXT_SWITCH_END, { 1 } },
          true,
          { false } },
        { { TRACE_TYPE_INSTR, 2, { PC_A } }, true, { true } },

        // Kernel trace between hardware_event and hardware_context_return markers -
        // removed.
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_HARDWARE_EVENT, { 1 } },
          true,
          { false } },
        { { TRACE_TYPE_ENCODING, 2, { ENCODING_B } }, true, { false } },
        { { TRACE_TYPE_INSTR, 2, { PC_B } }, true, { false } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_HARDWARE_CONTEXT_RETURN, { 1 } },
          true,
          { false } },

        { { TRACE_TYPE_INSTR, 2, { PC_A } }, true, { true } },

        // Kernel trace between syscall markers and nested hardware_event markers -
        // preserved.
        // This is the only nesting of kernel trace marker pairs that's currently
        // expected.
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_SYSCALL_TRACE_START, { 1 } },
          true,
          { true } },
        { { TRACE_TYPE_INSTR, 2, { PC_B } }, true, { true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_HARDWARE_EVENT, { 1 } },
          true,
          { true } },
        { { TRACE_TYPE_INSTR, 2, { PC_B } }, true, { true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_HARDWARE_CONTEXT_RETURN, { 1 } },
          true,
          { true } },
        { { TRACE_TYPE_INSTR, 2, { PC_B } }, true, { true } },
        { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_SYSCALL_TRACE_END, { 1 } },
          true,
          { true } },

        { { TRACE_TYPE_INSTR, 2, { PC_A } }, true, { true } },
        { { TRACE_TYPE_THREAD_EXIT, 0, { TID } }, true, { true } },
        { { TRACE_TYPE_FOOTER, 0, { 0xa2 } }, true, { true } },
    };
    std::vector<std::unique_ptr<record_filter_func_t>> filters;
    auto kernel_filter = std::unique_ptr<record_filter_func_t>(
        new dynamorio::drmemtrace::kernel_filter_t(/*keep_syscalls=*/true));
    filters.push_back(std::move(kernel_filter));
    auto record_filter = std::unique_ptr<test_record_filter_t>(
        new test_record_filter_t(std::move(filters), 0, /*write_archive=*/true));
    if (!process_entries_and_check_result(record_filter.get(), entries, 0).empty())
        return false;
    fprintf(stderr, "test_kernel_filter_except_syscalls passed\n");
    return true;
}

#ifdef HAS_ZSTD
class core_sharded_record_analyzer_t : public record_analyzer_t {
public:
    core_sharded_record_analyzer_t(const std::string &path,
                                   record_analysis_tool_t **tools)
    {
        num_tools_ = 1;
        tools_ = tools;
        worker_count_ = 1;
        shard_type_ = SHARD_BY_CORE;
        success_ = init_scheduler(
            { path }, {}, {}, /*output_limit=*/0, /*verbosity=*/0,
            sched_type_t::scheduler_options_t(sched_type_t::MAP_TO_ANY_OUTPUT,
                                              sched_type_t::DEPENDENCY_IGNORE));
    }
};

static std::vector<trace_entry_t>
make_sample_zstd_entries()
{
    return {
        { TRACE_TYPE_HEADER, 0, { 1 } },
        { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION, { 2 } },
        { TRACE_TYPE_MARKER,
          TRACE_MARKER_TYPE_FILETYPE,
          { OFFLINE_FILE_TYPE_ARCH_X86_64 | OFFLINE_FILE_TYPE_ENCODINGS } },
        { TRACE_TYPE_THREAD, 0, { 5 } },
        { TRACE_TYPE_PID, 0, { 5 } },
        { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE, { 64 } },
        { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 100 } },
        { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0 } },
        { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_ARG, { 0x41424344 } },
        { TRACE_TYPE_ENCODING, 2, { 0x4321 } },
        { TRACE_TYPE_INSTR, 2, { 0x1234 } },
        { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_RETVAL, { 0x45464748 } },
        { TRACE_TYPE_THREAD_EXIT, 0, { 5 } },
        { TRACE_TYPE_FOOTER, 0, { 0 } },
    };
}

static bool
compress_zstd_frame(const std::string &tmp_path, const char *data, size_t len,
                    std::string &out_bytes)
{
    {
        zstd_ostream_t out(tmp_path);
        if (len > 0)
            out.write(data, static_cast<std::streamsize>(len));
        CHECK(out.good(), "Failed to write zstd frame");
    }
    {
        std::ifstream in(tmp_path, std::ios::binary);
        CHECK(in.good(), "Failed to open written zstd frame");
        out_bytes.assign((std::istreambuf_iterator<char>(in)),
                         std::istreambuf_iterator<char>());
    }
    std::remove(tmp_path.c_str());
    CHECK(!out_bytes.empty(), "Written zstd frame is unexpectedly empty");
    return true;
}

// Verifies that record_filter reads and writes .trace.zst traces.
static bool
test_zstd_type_filter()
{
    const std::string input_dir = op_tmp_output_dir.get_value() + DIRSEP + "zstd_input";
    const std::string output_dir = op_tmp_output_dir.get_value() + DIRSEP + "zstd_output";
    CHECK(local_create_dir(input_dir.c_str()), "Failed to create zstd input dir");
    CHECK(local_create_dir(output_dir.c_str()), "Failed to create zstd output dir");

    const std::string basename = "drmemtrace.test.0001.trace.zst";
    const std::string input_path = input_dir + DIRSEP + basename;
    const std::string output_path = output_dir + DIRSEP + basename;
    std::remove(output_path.c_str());
    const std::vector<trace_entry_t> entries = make_sample_zstd_entries();
    const size_t raw_bytes = entries.size() * sizeof(entries[0]);
    {
        zstd_ostream_t out(input_path);
        out.write(reinterpret_cast<const char *>(entries.data()),
                  static_cast<std::streamsize>(raw_bytes));
        CHECK(out.good(), "Failed to write zstd input trace");
    }

    {
        std::vector<trace_marker_type_t> marker_types = {
            TRACE_MARKER_TYPE_FUNC_ARG,
            TRACE_MARKER_TYPE_FUNC_RETVAL,
        };
        std::vector<std::unique_ptr<record_filter_func_t>> filter_funcs;
        filter_funcs.emplace_back(new dynamorio::drmemtrace::type_filter_t(
            std::vector<trace_type_t>(), marker_types));
        record_filter_t record_filter(output_dir, std::move(filter_funcs),
                                      /*stop_timestamp=*/0, /*verbosity=*/0);
        record_analysis_tool_t *tools[] = { &record_filter };
        record_analyzer_t analyzer(input_dir, tools, 1);
        CHECK(analyzer, "Failed to initialize record filter on zstd input");
        CHECK(analyzer.run(), "Failed to run record filter on zstd input");
        CHECK(analyzer.print_stats(), "Failed to print zstd record filter stats");
    }

    {
        zstd_istream_t in(output_path);
        trace_entry_t entry;
        size_t output_records = 0;
        while (in.read(reinterpret_cast<char *>(&entry), sizeof(entry))) {
            CHECK(entry.type != TRACE_TYPE_MARKER ||
                      (entry.size != TRACE_MARKER_TYPE_FUNC_ARG &&
                       entry.size != TRACE_MARKER_TYPE_FUNC_RETVAL),
                  "zstd output retained a filtered function marker");
            ++output_records;
        }
        CHECK(in.eof() && in.gcount() == 0 && !in.has_error(),
              "Failed while reading filtered zstd output");
        CHECK(output_records == entries.size() - 2,
              "Filtered zstd output has an unexpected record count");
    }

    // Missing file fails init cleanly.
    zstd_record_file_reader_t missing(input_dir + DIRSEP + "missing.trace.zst");
    CHECK(!missing.init(), "Opening a missing zstd file succeeded");

    // Concatenated multi-frame .trace.zst round-trip.
    const std::string concat_in = op_tmp_output_dir.get_value() + DIRSEP + "zstd_cat_in";
    const std::string concat_out =
        op_tmp_output_dir.get_value() + DIRSEP + "zstd_cat_out";
    CHECK(local_create_dir(concat_in.c_str()), "Failed to create zstd concat input dir");
    CHECK(local_create_dir(concat_out.c_str()),
          "Failed to create zstd concat output dir");
    const std::string concat_out_path = concat_out + DIRSEP + basename;
    std::remove(concat_out_path.c_str());
    const char *raw_entries = reinterpret_cast<const char *>(entries.data());
    const size_t split = (entries.size() / 2) * sizeof(entries[0]);
    std::string frame1, frame2;
    if (!compress_zstd_frame(op_tmp_output_dir.get_value() + DIRSEP + "tmp_f1.zst",
                             raw_entries, split, frame1) ||
        !compress_zstd_frame(op_tmp_output_dir.get_value() + DIRSEP + "tmp_f2.zst",
                             raw_entries + split, raw_bytes - split, frame2))
        return false;
    {
        std::ofstream f(concat_in + DIRSEP + basename, std::ios::binary);
        const std::string combined = frame1 + frame2;
        f.write(combined.data(), static_cast<std::streamsize>(combined.size()));
        CHECK(f.good(), "Failed to write concatenated zstd trace");
    }
    {
        std::vector<std::unique_ptr<record_filter_func_t>> no_filters;
        record_filter_t rf(concat_out, std::move(no_filters), /*stop_timestamp=*/0,
                           /*verbosity=*/0);
        record_analysis_tool_t *tools[] = { &rf };
        record_analyzer_t analyzer(concat_in, tools, 1);
        CHECK(!!analyzer && analyzer.run(), "Concatenated zstd record filter failed");
    }
    {
        zstd_istream_t verify_in(concat_out_path);
        trace_entry_t rec = {}, last = {};
        size_t count = 0;
        size_t instr_count = 0;
        while (verify_in.read(reinterpret_cast<char *>(&rec), sizeof(rec))) {
            if (rec.type == TRACE_TYPE_INSTR && rec.addr == 0x1234)
                ++instr_count;
            last = rec;
            ++count;
        }
        CHECK(verify_in.eof() && verify_in.gcount() == 0 && !verify_in.has_error() &&
                  count == entries.size() && instr_count == 1 &&
                  last.type == TRACE_TYPE_FOOTER,
              "Concatenated zstd trace lost or corrupted records");
    }

    // Core-sharded .trace.zst round-trip.
    const std::string core_out = op_tmp_output_dir.get_value() + DIRSEP + "zstd_core_out";
    CHECK(local_create_dir(core_out.c_str()), "Failed to create zstd core output dir");
    const std::string core_out_path =
        core_out + DIRSEP + "drmemtrace.core.000000.trace.zst";
    std::remove(core_out_path.c_str());
    {
        std::vector<std::unique_ptr<record_filter_func_t>> no_filters;
        record_filter_t rf(core_out, std::move(no_filters), /*stop_timestamp=*/0,
                           /*verbosity=*/0);
        record_analysis_tool_t *tools[] = { &rf };
        core_sharded_record_analyzer_t analyzer(input_dir, tools);
        CHECK(!!analyzer && analyzer.run(), "Core-sharded zstd record filter failed");
    }
    {
        zstd_istream_t core_in(core_out_path);
        CHECK(core_in.good(), "Core-sharded filter did not write .trace.zst");
        trace_entry_t rec = {}, last = {};
        size_t count = 0;
        size_t instr_count = 0;
        while (core_in.read(reinterpret_cast<char *>(&rec), sizeof(rec))) {
            if (rec.type == TRACE_TYPE_INSTR && rec.addr == 0x1234)
                ++instr_count;
            last = rec;
            ++count;
        }
        CHECK(core_in.eof() && core_in.gcount() == 0 && !core_in.has_error() &&
                  count >= entries.size() && instr_count == 1 &&
                  last.type == TRACE_TYPE_FOOTER,
              "Core-sharded zstd output was truncated or missing payload records");
    }

    fprintf(stderr, "test_zstd_type_filter passed\n");
    return true;
}
#endif

static bool
test_v2p()
{
    constexpr addr_t PAGE_SZ = 4096;
    constexpr addr_t TID = 5;
    constexpr addr_t VA_PC = 0x10100;
    constexpr addr_t PA_PC = 0xa0100;
    constexpr addr_t VA_LOAD = 0x20200;
    constexpr addr_t PA_LOAD = 0xb0200;
    constexpr addr_t PA_LOAD2 = 0xc0200;
    constexpr addr_t VA_UNAVAIL = 0x30300;
    constexpr addr_t VA_DROP = 0x40400;
    constexpr addr_t PA_DROP = 0xd0400;
    constexpr addr_t VA_NEW = 0x50500;
    constexpr addr_t PA_NEW = 0xe0500;
    constexpr addr_t ENC_A = 0x1234;
    constexpr addr_t ENC_B = 0x5678;
    constexpr addr_t ENC_C = 0x9abc;
    constexpr addr_t ENC_DROP = 0xdef0;
    constexpr addr_t TARGET = 0x10106;

    // 1. Archive chunk repeating with encodings, branch target, unavailable marker,
    // filtered-out instruction, new markers in a later chunk, and remapping.
    {
        class instr_ordinal_filter_t : public record_filter_t::record_filter_func_t {
        public:
            explicit instr_ordinal_filter_t(std::set<int> drop)
                : drop_(std::move(drop))
            {
            }
            void *
            parallel_shard_init(memtrace_stream_t *shard_stream,
                                bool partial_trace_filter) override
            {
                return nullptr;
            }
            bool
            parallel_shard_filter(
                trace_entry_t &entry, void *shard_data,
                record_filter_t::record_filter_info_t &record_filter_info) override
            {
                if (type_is_instr(static_cast<trace_type_t>(entry.type)))
                    return drop_.find(ord_++) == drop_.end();
                return true;
            }
            bool
            parallel_shard_exit(void *shard_data) override
            {
                return true;
            }

        private:
            std::set<int> drop_;
            int ord_ = 0;
        };

        std::vector<test_case_t> entries = {
            // Header (visible ref count: 5 markers).
            { { TRACE_TYPE_HEADER, 0, { 0x1 } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION, { 0x2 } }, true, { true } },
            { { TRACE_TYPE_MARKER,
                TRACE_MARKER_TYPE_FILETYPE,
                { OFFLINE_FILE_TYPE_ENCODINGS } },
              true,
              { true } },
            { { TRACE_TYPE_THREAD, 0, { TID } }, true, { true } },
            { { TRACE_TYPE_PID, 0, { 0x6 } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE, { 64 } },
              true,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT, { 2 } },
              true,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PAGE_SIZE, { PAGE_SZ } },
              true,
              { true } },
            // Chunk 0 (2 time/cpu + 7 v2p + 2 instr + 1 read + 1 footer = 13 -> 18).
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 100 } },
              true,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0 } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PHYSICAL_ADDRESS, { PA_PC } },
              true,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VIRTUAL_ADDRESS, { VA_PC } },
              true,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PHYSICAL_ADDRESS, { PA_LOAD } },
              true,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VIRTUAL_ADDRESS, { VA_LOAD } },
              true,
              { true } },
            { { TRACE_TYPE_MARKER,
                TRACE_MARKER_TYPE_PHYSICAL_ADDRESS_NOT_AVAILABLE,
                { VA_UNAVAIL } },
              true,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PHYSICAL_ADDRESS, { PA_DROP } },
              true,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VIRTUAL_ADDRESS, { VA_DROP } },
              true,
              { true } },
            { { TRACE_TYPE_ENCODING, 2, { ENC_A } }, true, { true } },
            { { TRACE_TYPE_INSTR, 2, { VA_PC } }, true, { true } },
            { { TRACE_TYPE_READ, 4, { VA_LOAD } }, true, { true } },
            // Same page as VA_PC: no duplicate v2p markers.
            { { TRACE_TYPE_ENCODING, 2, { ENC_A } }, true, { true } },
            { { TRACE_TYPE_INSTR, 2, { VA_PC + 2 } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_FOOTER, { 0 } },
              false,
              { true } },
            // Chunk 1: triggered by indirect branch after delayed encoding+branch target.
            // Ordinal = 18; chunk 1 adds 2(VA_PC+4) + 1(instr) + 1(UNAVAIL+8) + 1(read) +
            // 1(instr) + 2(remap) + 1(footer) = 9 -> 27.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RECORD_ORDINAL, { 18 } },
              false,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 100 } },
              false,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0 } }, false, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PHYSICAL_ADDRESS, { PA_PC + 4 } },
              false,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VIRTUAL_ADDRESS, { VA_PC + 4 } },
              false,
              { true } },
            { { TRACE_TYPE_ENCODING, 2, { ENC_B } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_BRANCH_TARGET, { TARGET } },
              true,
              { true } },
            { { TRACE_TYPE_INSTR_INDIRECT_JUMP, 2, { VA_PC + 4 } }, true, { true } },
            { { TRACE_TYPE_MARKER,
                TRACE_MARKER_TYPE_PHYSICAL_ADDRESS_NOT_AVAILABLE,
                { VA_UNAVAIL + 8 } },
              false,
              { true } },
            { { TRACE_TYPE_READ, 4, { VA_UNAVAIL + 8 } }, true, { true } },
            // Filtered-out instruction (ordinal 3): must not emit v2p or encoding.
            { { TRACE_TYPE_ENCODING, 2, { ENC_DROP } }, true, { false } },
            { { TRACE_TYPE_INSTR, 2, { VA_DROP } }, true, { false } },
            // Same page as VA_PC+4: no duplicate v2p markers.
            { { TRACE_TYPE_ENCODING, 2, { ENC_C } }, true, { true } },
            { { TRACE_TYPE_INSTR, 2, { VA_PC + 6 } }, true, { true } },
            // Remap VA_LOAD to PA_LOAD2 before chunk 2 opens (stays at end of chunk 1).
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PHYSICAL_ADDRESS, { PA_LOAD2 } },
              true,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VIRTUAL_ADDRESS, { VA_LOAD } },
              true,
              { true } },
            // Chunk 2 triggered by timestamp so pre-existing markers land in chunk 2.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_FOOTER, { 1 } },
              false,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RECORD_ORDINAL, { 27 } },
              false,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 100 } },
              false,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0 } }, false, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 200 } },
              true,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0 } }, true, { true } },
            // Pre-existing new markers in chunk 2 must not be duplicated.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PHYSICAL_ADDRESS, { PA_NEW } },
              true,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VIRTUAL_ADDRESS, { VA_NEW } },
              true,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PHYSICAL_ADDRESS, { PA_PC } },
              false,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VIRTUAL_ADDRESS, { VA_PC } },
              false,
              { true } },
            { { TRACE_TYPE_ENCODING, 2, { ENC_A } }, false, { true } },
            { { TRACE_TYPE_INSTR, 2, { VA_PC } }, true, { true } },
            { { TRACE_TYPE_READ, 4, { VA_NEW } }, true, { true } },
            // Must repeat the updated PA_LOAD2 mapping, not PA_LOAD.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PHYSICAL_ADDRESS, { PA_LOAD2 } },
              false,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VIRTUAL_ADDRESS, { VA_LOAD } },
              false,
              { true } },
            { { TRACE_TYPE_READ, 4, { VA_LOAD } }, true, { true } },
            { { TRACE_TYPE_THREAD_EXIT, 0, { TID } }, true, { true } },
            { { TRACE_TYPE_FOOTER, 0, { 0xa2 } }, true, { true } },
        };
        std::vector<std::unique_ptr<record_filter_func_t>> filters;
        filters.emplace_back(new instr_ordinal_filter_t({ 3 }));
        auto record_filter = std::unique_ptr<test_record_filter_t>(
            new test_record_filter_t(std::move(filters), 0, /*write_archive=*/true));
        if (!process_entries_and_check_result(record_filter.get(), entries, 0).empty())
            return false;
    }

    // 2. trim_filter removing a prefix containing all initial v2p markers within
    // chunk 0 (no new chunk opened): trimmed markers (including a remap and an
    // unavailable page) are re-emitted on their first kept reference.
    {
        std::vector<test_case_t> entries = {
            { { TRACE_TYPE_HEADER, 0, { 0x1 } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION, { 0x2 } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE, { 0 } }, true, { true } },
            { { TRACE_TYPE_THREAD, 0, { TID } }, true, { true } },
            { { TRACE_TYPE_PID, 0, { 0x6 } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE, { 64 } },
              true,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT, { 10 } },
              true,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PAGE_SIZE, { PAGE_SZ } },
              true,
              { true } },
            // Trimmed prefix (timestamp 100 < 200).
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 100 } },
              true,
              { false } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0 } }, true, { false } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PHYSICAL_ADDRESS, { PA_PC } },
              true,
              { false } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VIRTUAL_ADDRESS, { VA_PC } },
              true,
              { false } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PHYSICAL_ADDRESS, { PA_LOAD } },
              true,
              { false } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VIRTUAL_ADDRESS, { VA_LOAD } },
              true,
              { false } },
            // Remap VA_LOAD -> PA_LOAD2 inside trimmed prefix.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PHYSICAL_ADDRESS, { PA_LOAD2 } },
              true,
              { false } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VIRTUAL_ADDRESS, { VA_LOAD } },
              true,
              { false } },
            { { TRACE_TYPE_MARKER,
                TRACE_MARKER_TYPE_PHYSICAL_ADDRESS_NOT_AVAILABLE,
                { VA_UNAVAIL } },
              true,
              { false } },
            { { TRACE_TYPE_INSTR, 2, { VA_PC } }, true, { false } },
            // Kept region (timestamp 200 >= 200), still in chunk 0.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 200 } },
              true,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0 } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PHYSICAL_ADDRESS, { PA_PC + 2 } },
              false,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VIRTUAL_ADDRESS, { VA_PC + 2 } },
              false,
              { true } },
            { { TRACE_TYPE_INSTR, 2, { VA_PC + 2 } }, true, { true } },
            // VA_LOAD was remapped while trimmed: must emit PA_LOAD2.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PHYSICAL_ADDRESS, { PA_LOAD2 } },
              false,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VIRTUAL_ADDRESS, { VA_LOAD } },
              false,
              { true } },
            { { TRACE_TYPE_READ, 4, { VA_LOAD } }, true, { true } },
            { { TRACE_TYPE_MARKER,
                TRACE_MARKER_TYPE_PHYSICAL_ADDRESS_NOT_AVAILABLE,
                { VA_UNAVAIL } },
              false,
              { true } },
            { { TRACE_TYPE_READ, 4, { VA_UNAVAIL } }, true, { true } },
            // Second access to VA_PC page: no duplicate.
            { { TRACE_TYPE_INSTR, 2, { VA_PC + 4 } }, true, { true } },
            { { TRACE_TYPE_THREAD_EXIT, 0, { TID } }, true, { true } },
            { { TRACE_TYPE_FOOTER, 0, { 0xa2 } }, true, { true } },
        };
        std::vector<std::unique_ptr<record_filter_func_t>> filters;
        filters.emplace_back(new trim_filter_t(/*trim_before_timestamp=*/200));
        auto record_filter = std::unique_ptr<test_record_filter_t>(
            new test_record_filter_t(std::move(filters), 0, /*write_archive=*/true));
        if (!process_entries_and_check_result(record_filter.get(), entries, 0).empty())
            return false;
    }

    // 3. kernel_filter removing a mid-chunk region after earlier v2p markers were
    // already emitted: unchanged filtered duplicate is not re-emitted; remapped and
    // never-emitted pages are re-emitted on their next kept reference.
    {
        std::vector<test_case_t> entries = {
            { { TRACE_TYPE_HEADER, 0, { 0x1 } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION, { 0x2 } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE, { 0 } }, true, { true } },
            { { TRACE_TYPE_THREAD, 0, { TID } }, true, { true } },
            { { TRACE_TYPE_PID, 0, { 0x6 } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE, { 64 } },
              true,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT, { 10 } },
              true,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PAGE_SIZE, { PAGE_SZ } },
              true,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 100 } },
              true,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0 } }, true, { true } },
            // Initial kept user-space v2p markers and accesses.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PHYSICAL_ADDRESS, { PA_PC } },
              true,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VIRTUAL_ADDRESS, { VA_PC } },
              true,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PHYSICAL_ADDRESS, { PA_LOAD } },
              true,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VIRTUAL_ADDRESS, { VA_LOAD } },
              true,
              { true } },
            { { TRACE_TYPE_INSTR, 2, { VA_PC } }, true, { true } },
            { { TRACE_TYPE_READ, 4, { VA_LOAD } }, true, { true } },
            // Filtered kernel region in the same chunk.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CONTEXT_SWITCH_START, { 1 } },
              true,
              { false } },
            // Unchanged duplicate of VA_PC -> PA_PC.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PHYSICAL_ADDRESS, { PA_PC } },
              true,
              { false } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VIRTUAL_ADDRESS, { VA_PC } },
              true,
              { false } },
            // Remap VA_LOAD -> PA_LOAD2 inside filtered region.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PHYSICAL_ADDRESS, { PA_LOAD2 } },
              true,
              { false } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VIRTUAL_ADDRESS, { VA_LOAD } },
              true,
              { false } },
            // First-seen VA_NEW and VA_UNAVAIL inside filtered region.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PHYSICAL_ADDRESS, { PA_NEW } },
              true,
              { false } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VIRTUAL_ADDRESS, { VA_NEW } },
              true,
              { false } },
            { { TRACE_TYPE_MARKER,
                TRACE_MARKER_TYPE_PHYSICAL_ADDRESS_NOT_AVAILABLE,
                { VA_UNAVAIL } },
              true,
              { false } },
            { { TRACE_TYPE_INSTR, 2, { VA_NEW } }, true, { false } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CONTEXT_SWITCH_END, { 1 } },
              true,
              { false } },
            // Back to kept user space, still in chunk 0.
            // VA_PC already marked with unchanged mapping in this chunk: no repeat.
            { { TRACE_TYPE_INSTR, 2, { VA_PC + 2 } }, true, { true } },
            // VA_LOAD was remapped while filtered: must emit PA_LOAD2.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PHYSICAL_ADDRESS, { PA_LOAD2 } },
              false,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VIRTUAL_ADDRESS, { VA_LOAD } },
              false,
              { true } },
            { { TRACE_TYPE_READ, 4, { VA_LOAD } }, true, { true } },
            // VA_NEW and VA_UNAVAIL were never emitted: must emit now.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PHYSICAL_ADDRESS, { PA_NEW } },
              false,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VIRTUAL_ADDRESS, { VA_NEW } },
              false,
              { true } },
            { { TRACE_TYPE_READ, 4, { VA_NEW } }, true, { true } },
            { { TRACE_TYPE_MARKER,
                TRACE_MARKER_TYPE_PHYSICAL_ADDRESS_NOT_AVAILABLE,
                { VA_UNAVAIL } },
              false,
              { true } },
            { { TRACE_TYPE_READ, 4, { VA_UNAVAIL } }, true, { true } },
            // Second access to VA_NEW page: no duplicate.
            { { TRACE_TYPE_READ, 4, { VA_NEW + 4 } }, true, { true } },
            { { TRACE_TYPE_THREAD_EXIT, 0, { TID } }, true, { true } },
            { { TRACE_TYPE_FOOTER, 0, { 0xa2 } }, true, { true } },
        };
        std::vector<std::unique_ptr<record_filter_func_t>> filters;
        filters.emplace_back(new kernel_filter_t());
        auto record_filter = std::unique_ptr<test_record_filter_t>(
            new test_record_filter_t(std::move(filters), 0, /*write_archive=*/true));
        if (!process_entries_and_check_result(record_filter.get(), entries, 0).empty())
            return false;
    }

    // 4. type_filter explicitly removing all v2p marker types from archive output:
    // succeeds without re-emitting them.
    {
        std::vector<test_case_t> entries = {
            { { TRACE_TYPE_HEADER, 0, { 0x1 } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION, { 0x2 } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE, { 0 } }, true, { true } },
            { { TRACE_TYPE_THREAD, 0, { TID } }, true, { true } },
            { { TRACE_TYPE_PID, 0, { 0x6 } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE, { 64 } },
              true,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT, { 1 } },
              true,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PAGE_SIZE, { PAGE_SZ } },
              true,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 100 } },
              true,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0 } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PHYSICAL_ADDRESS, { PA_PC } },
              true,
              { false } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VIRTUAL_ADDRESS, { VA_PC } },
              true,
              { false } },
            { { TRACE_TYPE_MARKER,
                TRACE_MARKER_TYPE_PHYSICAL_ADDRESS_NOT_AVAILABLE,
                { VA_UNAVAIL } },
              true,
              { false } },
            { { TRACE_TYPE_INSTR, 2, { VA_PC } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_FOOTER, { 0 } },
              false,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RECORD_ORDINAL, { 9 } },
              false,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 100 } },
              false,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0 } }, false, { true } },
            { { TRACE_TYPE_INSTR, 2, { VA_PC + 2 } }, true, { true } },
            { { TRACE_TYPE_READ, 4, { VA_UNAVAIL } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_FOOTER, { 1 } },
              false,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RECORD_ORDINAL, { 12 } },
              false,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 100 } },
              false,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0 } }, false, { true } },
            { { TRACE_TYPE_FOOTER, 0, { 0xa2 } }, true, { true } },
        };
        std::vector<std::unique_ptr<record_filter_func_t>> filters;
        filters.emplace_back(
            new type_filter_t({},
                              { TRACE_MARKER_TYPE_PHYSICAL_ADDRESS,
                                TRACE_MARKER_TYPE_PHYSICAL_ADDRESS_NOT_AVAILABLE,
                                TRACE_MARKER_TYPE_VIRTUAL_ADDRESS }));
        auto record_filter = std::unique_ptr<test_record_filter_t>(
            new test_record_filter_t(std::move(filters), 0, /*write_archive=*/true));
        if (!process_entries_and_check_result(record_filter.get(), entries, 0).empty())
            return false;
    }

    // 5. type_filter removing v2p markers with stop_timestamp != 0: markers must not
    // be re-emitted before stop_timestamp, and mappings seen during warmup must be
    // emitted on first use after FILTER_ENDPOINT (and across subsequent chunks).
    {
        std::vector<test_case_t> entries = {
            { { TRACE_TYPE_HEADER, 0, { 0x1 } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION, { 0x2 } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE, { 0 } }, true, { false } },
            { { TRACE_TYPE_MARKER,
                TRACE_MARKER_TYPE_FILETYPE,
                { OFFLINE_FILE_TYPE_BIMODAL_FILTERED_WARMUP } },
              false,
              { true } },
            { { TRACE_TYPE_THREAD, 0, { TID } }, true, { true } },
            { { TRACE_TYPE_PID, 0, { 0x6 } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE, { 64 } },
              true,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT, { 2 } },
              true,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PAGE_SIZE, { PAGE_SZ } },
              true,
              { true } },
            // Before stop_timestamp (200): v2p markers are stripped and not re-emitted.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 100 } },
              true,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0 } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PHYSICAL_ADDRESS, { PA_PC } },
              true,
              { false } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VIRTUAL_ADDRESS, { VA_PC } },
              true,
              { false } },
            { { TRACE_TYPE_MARKER,
                TRACE_MARKER_TYPE_PHYSICAL_ADDRESS_NOT_AVAILABLE,
                { VA_UNAVAIL } },
              true,
              { false } },
            { { TRACE_TYPE_INSTR, 2, { VA_PC } }, true, { true } },
            { { TRACE_TYPE_READ, 4, { VA_UNAVAIL } }, true, { true } },
            // At stop_timestamp (200): filtering stops; remembered mappings are emitted
            // on first reference after FILTER_ENDPOINT.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILTER_ENDPOINT, { 0 } },
              false,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 200 } },
              true,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0 } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PHYSICAL_ADDRESS, { PA_PC + 4 } },
              false,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VIRTUAL_ADDRESS, { VA_PC + 4 } },
              false,
              { true } },
            { { TRACE_TYPE_INSTR, 2, { VA_PC + 4 } }, true, { true } },
            // Chunk 1: repeats v2p markers normally after stop_timestamp.
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_FOOTER, { 0 } },
              false,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RECORD_ORDINAL, { 16 } },
              false,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 200 } },
              false,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0 } }, false, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PHYSICAL_ADDRESS, { PA_PC + 6 } },
              false,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VIRTUAL_ADDRESS, { VA_PC + 6 } },
              false,
              { true } },
            { { TRACE_TYPE_INSTR, 2, { VA_PC + 6 } }, true, { true } },
            { { TRACE_TYPE_MARKER,
                TRACE_MARKER_TYPE_PHYSICAL_ADDRESS_NOT_AVAILABLE,
                { VA_UNAVAIL } },
              false,
              { true } },
            { { TRACE_TYPE_READ, 4, { VA_UNAVAIL } }, true, { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PHYSICAL_ADDRESS, { PA_NEW } },
              true,
              { true } },
            { { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VIRTUAL_ADDRESS, { VA_NEW } },
              true,
              { true } },
            { { TRACE_TYPE_READ, 4, { VA_NEW } }, true, { true } },
            { { TRACE_TYPE_FOOTER, 0, { 0xa2 } }, true, { true } },
        };
        std::vector<std::unique_ptr<record_filter_func_t>> filters;
        filters.emplace_back(
            new type_filter_t({},
                              { TRACE_MARKER_TYPE_PHYSICAL_ADDRESS,
                                TRACE_MARKER_TYPE_PHYSICAL_ADDRESS_NOT_AVAILABLE,
                                TRACE_MARKER_TYPE_VIRTUAL_ADDRESS }));
        auto record_filter = std::unique_ptr<test_record_filter_t>(
            new test_record_filter_t(std::move(filters), /*last_timestamp=*/200,
                                     /*write_archive=*/true));
        if (!process_entries_and_check_result(record_filter.get(), entries, 0).empty())
            return false;
    }

    // 6. Core-sharded migration of an input across two shards repeats v2p markers
    // on the destination shard.
    {
        class multi_shard_stream_t : public local_stream_t {
        public:
            explicit multi_shard_stream_t(int shard_idx)
                : shard_idx_(shard_idx)
            {
            }
            int
            get_shard_index() const override
            {
                return shard_idx_;
            }
            std::string
            get_stream_name() const override
            {
                return "input.trace";
            }
            uint64_t
            get_version() const override
            {
                return TRACE_ENTRY_VERSION;
            }

        private:
            int shard_idx_;
        };
        class multi_shard_filter_t : public record_filter_t {
        public:
            multi_shard_filter_t()
                : record_filter_t("", {}, 0, /*verbose=*/0)
            {
            }
            std::vector<trace_entry_t> &
            get_shard_output(void *shard)
            {
                return outputs_[reinterpret_cast<per_shard_t *>(shard)];
            }

        protected:
            bool
            write_trace_entry(per_shard_t *shard, const trace_entry_t &entry) override
            {
                outputs_[shard].push_back(entry);
                shard->cur_refs += shard->memref_counter.entry_memref_count(&entry);
                shard->last_written_record = entry;
                return true;
            }
            std::string
            get_writer(per_shard_t *per_shard, memtrace_stream_t *shard_stream) override
            {
                per_shard->file_writer =
                    std::unique_ptr<std::ostream>(new std::ofstream("/dev/null"));
                per_shard->writer = per_shard->file_writer.get();
                return "";
            }
            std::string
            remove_output_file(per_shard_t *per_shard) override
            {
                return "";
            }

        private:
            std::unordered_map<per_shard_t *, std::vector<trace_entry_t>> outputs_;
        };

        multi_shard_filter_t filter;
        CHECK(filter.initialize_shard_type(SHARD_BY_CORE).empty(),
              "Failed to set SHARD_BY_CORE");
        filter.initialize_stream(nullptr);
        multi_shard_stream_t stream0(0);
        multi_shard_stream_t stream1(1);
        void *shard0 = filter.parallel_shard_init_stream(0, nullptr, &stream0);
        void *shard1 = filter.parallel_shard_init_stream(1, nullptr, &stream1);
        CHECK(!!filter, "Failed to init core shards");
        std::vector<trace_entry_t> core0_in = {
            { TRACE_TYPE_HEADER, 0, { TRACE_ENTRY_VERSION } },
            { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION, { TRACE_ENTRY_VERSION } },
            { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE, { 0 } },
            { TRACE_TYPE_THREAD, 0, { TID } },
            { TRACE_TYPE_PID, 0, { 0x6 } },
            { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PAGE_SIZE, { PAGE_SZ } },
            { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 100 } },
            { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 0 } },
            { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PHYSICAL_ADDRESS, { PA_PC } },
            { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VIRTUAL_ADDRESS, { VA_PC } },
            { TRACE_TYPE_INSTR, 2, { VA_PC } },
        };
        for (const auto &e : core0_in)
            CHECK(filter.parallel_shard_memref(shard0, e), "shard0 memref failed");
        std::vector<trace_entry_t> core1_in = {
            { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, { 200 } },
            { TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID, { 1 } },
            { TRACE_TYPE_INSTR, 2, { VA_PC + 4 } },
        };
        for (const auto &e : core1_in)
            CHECK(filter.parallel_shard_memref(shard1, e), "shard1 memref failed");
        CHECK(filter.parallel_shard_exit(shard0), "shard0 exit failed");
        CHECK(filter.parallel_shard_exit(shard1), "shard1 exit failed");
        const auto &out1 = filter.get_shard_output(shard1);
        // Expect timestamp, cpuid, repeated PA_PC+4, VA_PC+4, instr VA_PC+4, footer.
        CHECK(out1.size() == 6, "Unexpected core1 output size");
        CHECK(out1[2].type == TRACE_TYPE_MARKER &&
                  out1[2].size == TRACE_MARKER_TYPE_PHYSICAL_ADDRESS &&
                  out1[2].addr == PA_PC + 4,
              "Missing repeated physical address marker on migrated core shard");
        CHECK(out1[3].type == TRACE_TYPE_MARKER &&
                  out1[3].size == TRACE_MARKER_TYPE_VIRTUAL_ADDRESS &&
                  out1[3].addr == VA_PC + 4,
              "Missing repeated virtual address marker on migrated core shard");
        CHECK(out1[4].type == TRACE_TYPE_INSTR && out1[4].addr == VA_PC + 4,
              "Missing instruction after repeated v2p markers on migrated core shard");
    }

    fprintf(stderr, "test_v2p passed\n");
    return true;
}

int
test_main(int argc, const char *argv[])
{
    std::string parse_err;
    if (!droption_parser_t::parse_argv(DROPTION_SCOPE_FRONTEND, argc, (const char **)argv,
                                       &parse_err, NULL) ||
        op_trace_dir.get_value().empty() || op_tmp_output_dir.get_value().empty()) {
        FATAL_ERROR("Usage error: %s\nUsage:\n%s", parse_err.c_str(),
                    droption_parser_t::usage_short(DROPTION_SCOPE_ALL).c_str());
    }
    dr_standalone_init();
    if (!test_cache_and_type_filter() || !test_chunk_update() || !test_trim_filter() ||
        !test_null_filter() || !test_wait_filter() || !test_encodings2regdeps_filter() ||
        !test_func_id_filter() || !test_modify_marker_value_filter() ||
        !test_kernel_filter() || !test_kernel_filter_except_syscalls() || !test_v2p())
        return 1;
#ifdef HAS_ZSTD
    if (!test_zstd_type_filter())
        return 1;
#endif
    fprintf(stderr, "All done!\n");
    dr_standalone_exit();
    return 0;
}

} // namespace drmemtrace
} // namespace dynamorio
