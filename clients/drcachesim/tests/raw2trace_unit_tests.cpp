/* **********************************************************
 * Copyright (c) 2021-2026 Google, Inc.  All rights reserved.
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

/* Unit tests for raw2trace. */

#include "dr_api.h"
#include "memref_gen.h"
#include "mock_reader.h"
#include "tracer/raw2trace.h"
#include "tracer/raw2trace_directory.h"
#include "test_helpers.h"
#include <iostream>
#include <sstream>

namespace dynamorio {
namespace drmemtrace {

#undef ASSERT
#define ASSERT(cond, msg, ...)        \
    do {                              \
        if (!(cond)) {                \
            std::cerr << msg << "\n"; \
            abort();                  \
        }                             \
    } while (0)

#define CHECK(cond, msg, ...)         \
    do {                              \
        if (!(cond)) {                \
            std::cerr << msg << "\n"; \
            return false;             \
        }                             \
    } while (0)

// Module mapper for testing different module bounds but without encodings.
class test_multi_module_mapper_t : public module_mapper_t {
public:
    struct bounds_t {
        bounds_t(addr_t start, addr_t end)
            : start(start)
            , end(end)
        {
        }
        addr_t start;
        addr_t end;
    };
    test_multi_module_mapper_t(const std::vector<bounds_t> &modules)
        : module_mapper_t(nullptr)
        , bounds_(modules)
    {
        // Clear do_module_parsing error; we can't cleanly make virtual b/c it's
        // called from the constructor.
        last_error_ = "";
    }

protected:
    void
    read_and_map_modules() override
    {
        for (size_t i = 0; i < bounds_.size(); i++) {
            modvec_.push_back(module_t("fake_module",
                                       reinterpret_cast<app_pc>(bounds_[i].start),
                                       nullptr, 0, bounds_[i].end - bounds_[i].start,
                                       bounds_[i].end - bounds_[i].start, true));
        }
    }

private:
    std::vector<bounds_t> bounds_;
};

// Subclasses raw2trace_t and replaces the module_mapper_t with our own version.
class raw2trace_test_t : public raw2trace_t {
public:
    raw2trace_test_t(const std::vector<std::istream *> &input,
                     const std::vector<std::ostream *> &output, instrlist_t &instrs,
                     void *drcontext, app_pc mod_base = nullptr)
        : raw2trace_t(nullptr, input, output, {}, INVALID_FILE, nullptr, nullptr,
                      drcontext,
                      /*verbosity=*/0)
    {
        module_mapper_ = std::unique_ptr<module_mapper_t>(
            new test_module_mapper_t(&instrs, drcontext, mod_base));
        set_modmap_(module_mapper_.get());
    }
    raw2trace_test_t(const std::vector<std::istream *> &input,
                     const std::vector<std::ostream *> &output, instrlist_t &instrs,
                     void *drcontext,
                     std::unique_ptr<record_reader_t> syscall_template_file)
        : raw2trace_t(nullptr, input, output, {}, INVALID_FILE, nullptr, nullptr,
                      drcontext,
                      /*verbosity=*/0,
                      // Reusing the default values, as we need to set the
                      // syscall_template_file arg later.
                      /*worker_count=*/-1, /*alt_module_dir=*/"",
                      /*chunk_instr_count=*/10 * 1000 * 1000,
                      /*kthread_files_map=*/ {}, /*kcore_path=*/ {},
                      /*kallsyms_path=*/ {}, std::move(syscall_template_file))
    {
        module_mapper_ = std::unique_ptr<module_mapper_t>(
            new test_module_mapper_t(&instrs, drcontext));
        set_modmap_(module_mapper_.get());
    }
    raw2trace_test_t(const std::vector<std::istream *> &input,
                     const std::vector<archive_ostream_t *> &output, instrlist_t &instrs,
                     void *drcontext, uint64_t chunk_instr_count = 10 * 1000 * 1000,
                     app_pc mod_base = nullptr)
        : raw2trace_t(nullptr, input, {}, output, INVALID_FILE, nullptr, nullptr,
                      drcontext,
                      /*verbosity=*/0, /*worker_count=*/-1,
                      /*alt_module_dir=*/"", chunk_instr_count)
    {
        module_mapper_ = std::unique_ptr<module_mapper_t>(
            new test_module_mapper_t(&instrs, drcontext, mod_base));
        set_modmap_(module_mapper_.get());
    }
    raw2trace_test_t(const std::vector<std::istream *> &input,
                     const std::vector<std::ostream *> &output,
                     const std::vector<test_multi_module_mapper_t::bounds_t> &modules,
                     void *drcontext)
        : raw2trace_t(nullptr, input, output, {}, INVALID_FILE, nullptr, nullptr,
                      drcontext,
                      /*verbosity=*/0)
    {
        module_mapper_ =
            std::unique_ptr<module_mapper_t>(new test_multi_module_mapper_t(modules));
        set_modmap_(module_mapper_.get());
    }
    // The public function to access the raw2trace_t protected function
    // is_maybe_blocking_syscall.
    bool
    is_maybe_blocking_syscall(uintptr_t number) override
    {
        return raw2trace_t::is_maybe_blocking_syscall(number);
    }
};

class archive_ostream_test_t : public archive_ostream_t {
public:
    archive_ostream_test_t()
        : archive_ostream_t(new std::basic_stringbuf<char, std::char_traits<char>>)
    {
    }
    std::string
    open_new_component(const std::string &name) override
    {
        return "";
    }
    std::string
    str()
    {
        return reinterpret_cast<std::basic_stringbuf<char, std::char_traits<char>> *>(
                   rdbuf())
            ->str();
    }
};

offline_entry_t
make_header(int version = OFFLINE_FILE_VERSION, uint64_t additional_file_types = 0)
{
    offline_entry_t entry;
    entry.extended.type = OFFLINE_TYPE_EXTENDED;
    entry.extended.ext = OFFLINE_EXT_TYPE_HEADER;
    entry.extended.valueA = OFFLINE_FILE_TYPE_DEFAULT | OFFLINE_FILE_TYPE_ENCODINGS |
        OFFLINE_FILE_TYPE_SYSCALL_NUMBERS | additional_file_types;
    entry.extended.valueB = version;
    return entry;
}

offline_entry_t
make_pid()
{
    offline_entry_t entry;
    entry.pid.type = OFFLINE_TYPE_PID;
    entry.pid.pid = 1;
    return entry;
}

offline_entry_t
make_tid(memref_tid_t tid = 1)
{
    offline_entry_t entry;
    entry.tid.type = OFFLINE_TYPE_THREAD;
    entry.tid.tid = tid;
    return entry;
}

offline_entry_t
make_line_size()
{
    offline_entry_t entry;
    entry.extended.type = OFFLINE_TYPE_EXTENDED;
    entry.extended.ext = OFFLINE_EXT_TYPE_MARKER;
    entry.extended.valueA = 64;
    entry.extended.valueB = TRACE_MARKER_TYPE_CACHE_LINE_SIZE;
    return entry;
}

offline_entry_t
make_exit()
{
    offline_entry_t entry;
    entry.extended.type = OFFLINE_TYPE_EXTENDED;
    entry.extended.ext = OFFLINE_EXT_TYPE_FOOTER;
    entry.extended.valueA = 0;
    entry.extended.valueB = 0;
    return entry;
}

offline_entry_t
make_block(uint64_t offs, uint64_t instr_count)
{
    offline_entry_t entry;
    entry.pc.type = IF_X64_ELSE(OFFLINE_TYPE_PC_TOP_BIT, OFFLINE_TYPE_PC);
    entry.pc.modidx = 0; // Just one "module" in this test.
    entry.pc.modoffs = offs;
    entry.pc.instr_count = instr_count;
    return entry;
}

offline_entry_t
make_memref(uint64_t addr)
{
    offline_entry_t entry;
    // The type field is included in the address, just like occurs in
    // instrumentation, even with non-canonical addresses which won't
    // have the right type field (which we distinguish using the logic
    // outlined in the offline_type_t comment).
    entry.combined_value = addr;
    return entry;
}

offline_entry_t
make_meminfo(int type, int size)
{
    offline_entry_t entry;
    entry.extended.type = OFFLINE_TYPE_EXTENDED;
    entry.extended.ext = OFFLINE_EXT_TYPE_MEMINFO;
    entry.extended.valueB = type;
    entry.extended.valueA = size;
    return entry;
}

offline_entry_t
make_timestamp(uint64_t value = 0)
{
    static int timecount;
    offline_entry_t entry;
    entry.timestamp.type = OFFLINE_TYPE_TIMESTAMP;
    entry.timestamp.usec = value == 0 ? ++timecount : value;
    return entry;
}

offline_entry_t
make_core()
{
    offline_entry_t entry;
    entry.extended.type = OFFLINE_TYPE_EXTENDED;
    entry.extended.ext = OFFLINE_EXT_TYPE_MARKER;
    entry.extended.valueA = 0;
    entry.extended.valueB = TRACE_MARKER_TYPE_CPU_ID;
    return entry;
}

offline_entry_t
make_window_id(uint64_t id)
{
    offline_entry_t entry;
    entry.extended.type = OFFLINE_TYPE_EXTENDED;
    entry.extended.ext = OFFLINE_EXT_TYPE_MARKER;
    entry.extended.valueA = id;
    entry.extended.valueB = TRACE_MARKER_TYPE_WINDOW_ID;
    return entry;
}

offline_entry_t
make_marker(uint64_t type, int64_t value)
{
    offline_entry_t entry;
    entry.extended.type = OFFLINE_TYPE_EXTENDED;
    entry.extended.ext = OFFLINE_EXT_TYPE_MARKER;
    entry.extended.valueA = value;
    entry.extended.valueB = type;
    return entry;
}

offline_entry_t
make_gather_base(uint64_t addr)
{
    offline_entry_t entry;
    entry.extended.type = OFFLINE_TYPE_EXTENDED;
    entry.extended.ext = OFFLINE_EXT_TYPE_SCATTER_GATHER_BASE;
    entry.extended.valueA = addr;
    entry.extended.valueB = 1;
    return entry;
}

bool
check_entry(std::vector<trace_entry_t> &entries, int &idx, unsigned short expected_type,
            int expected_size, addr_t expected_addr = 0)
{
    if (expected_type != entries[idx].type ||
        (expected_size >= 0 &&
         static_cast<unsigned short>(expected_size) != entries[idx].size) ||
        (expected_addr > 0 && expected_addr != entries[idx].addr)) {
        std::cerr << "Entry " << idx << " has type " << entries[idx].type << " and size "
                  << entries[idx].size << " and addr " << entries[idx].addr
                  << " != expected type " << expected_type << " and expected size "
                  << expected_size << " and expected addr " << expected_addr << "\n";
        return false;
    }
    ++idx;
    return true;
}

void
populate_all_stats(raw2trace_test_t &raw2trace, std::vector<uint64_t> *stats)
{
    if (stats == nullptr)
        return;
    for (int i = 0; i < RAW2TRACE_STAT_MAX; ++i) {
        stats->push_back(raw2trace.get_statistic(
            static_cast<dynamorio::drmemtrace::raw2trace_statistic_t>(i)));
    }
}

// Takes ownership of ilist and destroys it.
// Pass true for verbose to see the output list; we omit by default to shrink
// the regression test log size.
bool
run_raw2trace(void *drcontext, const std::vector<offline_entry_t> raw, instrlist_t *ilist,
              std::vector<trace_entry_t> &entries, std::vector<uint64_t> *stats = nullptr,
              int chunk_instr_count = 0,
              const std::vector<test_multi_module_mapper_t::bounds_t> &modules = {},
              std::unique_ptr<record_reader_t> syscall_tmpl = nullptr,
              bool verbose = false, std::istream *v2p_file = nullptr,
              app_pc mod_base = nullptr)
{
    // We need an istream so we use istringstream.
    std::ostringstream raw_out;
    for (const auto &entry : raw) {
        std::string as_string(reinterpret_cast<const char *>(&entry),
                              reinterpret_cast<const char *>(&entry + 1));
        raw_out << as_string;
    }
    std::istringstream raw_in(raw_out.str());
    std::vector<std::istream *> input;
    input.push_back(&raw_in);

    std::string result;

    if (chunk_instr_count > 0) {
        // We need an archive_ostream to enable chunking.
        archive_ostream_test_t result_stream;
        std::vector<archive_ostream_t *> output;
        output.push_back(&result_stream);

        // Run raw2trace with our subclass supplying our decodings.
        // Pass in our chunk instr count.
        raw2trace_test_t raw2trace(input, output, *ilist, drcontext, chunk_instr_count,
                                   mod_base);
        raw2trace.set_v2p_file(v2p_file);
        std::string error = raw2trace.do_conversion();
        CHECK(error.empty(), error);
        result = result_stream.str();
        populate_all_stats(raw2trace, stats);
    } else if (syscall_tmpl != nullptr) {
        // We need an ostream to capture out.
        std::ostringstream result_stream;
        std::vector<std::ostream *> output;
        output.push_back(&result_stream);

        CHECK(syscall_tmpl->init(), "Failed to init syscall tmpl reader");
        // Run raw2trace with our subclass supplying module bounds.
        raw2trace_test_t raw2trace(input, output, *ilist, drcontext,
                                   std::move(syscall_tmpl));
        raw2trace.set_v2p_file(v2p_file);
        std::string error = raw2trace.do_conversion();
        CHECK(error.empty(), error);
        result = result_stream.str();
        populate_all_stats(raw2trace, stats);
    } else if (modules.empty()) {
        // We need an ostream to capture out.
        std::ostringstream result_stream;
        std::vector<std::ostream *> output;
        output.push_back(&result_stream);

        // Run raw2trace with our subclass supplying our decodings.
        raw2trace_test_t raw2trace(input, output, *ilist, drcontext, mod_base);
        raw2trace.set_v2p_file(v2p_file);
        std::string error = raw2trace.do_conversion();
        CHECK(error.empty(), error);
        result = result_stream.str();
        populate_all_stats(raw2trace, stats);
    } else {
        // We need an ostream to capture out.
        std::ostringstream result_stream;
        std::vector<std::ostream *> output;
        output.push_back(&result_stream);

        // Run raw2trace with our subclass supplying module bounds.
        raw2trace_test_t raw2trace(input, output, modules, drcontext);
        raw2trace.set_v2p_file(v2p_file);
        std::string error = raw2trace.do_conversion();
        CHECK(error.empty(), error);
        result = result_stream.str();
        populate_all_stats(raw2trace, stats);
    }
    if (ilist != nullptr)
        instrlist_clear_and_destroy(drcontext, ilist);

    // Now check the results.
    char *start = &result[0];
    char *end = start + result.size();
    CHECK(result.size() % sizeof(trace_entry_t) == 0,
          "output is not a multiple of trace_entry_t");
    while (start < end) {
        entries.push_back(*reinterpret_cast<trace_entry_t *>(start));
        start += sizeof(trace_entry_t);
    }
    if (verbose) {
        int idx = 0;
        for (const auto &entry : entries) {
            std::cerr << idx << " type: " << entry.type << " size: " << entry.size
                      << " val: " << entry.addr << "\n";
            ++idx;
        }
    }
    return true;
}

// Takes ownership of ilist and destroys it.
// Returns the failure string.
std::string
run_raw2trace_for_error_string(void *drcontext, const std::vector<offline_entry_t> raw,
                               instrlist_t *ilist)
{
    // We need an istream so we use istringstream.
    std::ostringstream raw_out;
    for (const auto &entry : raw) {
        std::string as_string(reinterpret_cast<const char *>(&entry),
                              reinterpret_cast<const char *>(&entry + 1));
        raw_out << as_string;
    }
    std::istringstream raw_in(raw_out.str());
    std::vector<std::istream *> input;
    input.push_back(&raw_in);

    // We need an ostream to capture out.
    std::ostringstream result_stream;
    std::vector<std::ostream *> output;
    output.push_back(&result_stream);

    // Run raw2trace with our subclass supplying our decodings.
    raw2trace_test_t raw2trace(input, output, *ilist, drcontext);
    return raw2trace.do_conversion();
}

bool
test_branch_delays(void *drcontext)
{
    std::cerr << "\n===============\nTesting branch delays\n";
    // Our synthetic test first constructs a list of instructions to be encoded into
    // a buffer for decoding by raw2trace.
    instrlist_t *ilist = instrlist_create(drcontext);
    // raw2trace doesn't like offsets of 0 so we shift with a nop.
    instr_t *nop = XINST_CREATE_nop(drcontext);
    instr_t *move =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
    instr_t *jmp = XINST_CREATE_jump(drcontext, opnd_create_instr(move));
    instr_t *jcc = XINST_CREATE_jump_cond(drcontext, DR_PRED_EQ, opnd_create_instr(jmp));
    instr_t *jump_reg = XINST_CREATE_jump_reg(drcontext, opnd_create_reg(REG1));
    instr_t *move2 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
    instrlist_append(ilist, nop);
    instrlist_append(ilist, jcc);
    instrlist_append(ilist, jmp);
    instrlist_append(ilist, move);
    instrlist_append(ilist, jump_reg);
    instrlist_append(ilist, move2);
    size_t offs_nop = 0;
    size_t offs_jz = offs_nop + instr_length(drcontext, nop);
    size_t offs_jmp = offs_jz + instr_length(drcontext, jcc);
    size_t offs_mov = offs_jmp + instr_length(drcontext, jmp);
    size_t offs_jump_reg = offs_mov + instr_length(drcontext, move);
    size_t offs_mov2 = offs_jump_reg + instr_length(drcontext, jump_reg);

#ifdef X64
    constexpr uint64_t kernel_event_value = 0x9abc12345678;
#else
    constexpr uint32_t kernel_event_value = 0x12345678;
#endif
    // Now we synthesize our raw trace itself, including a valid header sequence.
    std::vector<offline_entry_t> raw;
    raw.push_back(make_header());
    raw.push_back(make_tid());
    raw.push_back(make_pid());
    raw.push_back(make_line_size());
    raw.push_back(make_block(offs_jz, 1));
    raw.push_back(make_timestamp());
    raw.push_back(make_core());
    raw.push_back(make_block(offs_jmp, 1));
    raw.push_back(make_block(offs_mov, 1));
    raw.push_back(make_block(offs_jump_reg, 1));
#ifdef X64
    raw.push_back(make_marker(TRACE_MARKER_TYPE_SPLIT_VALUE, (kernel_event_value >> 32)));
#endif
    raw.push_back(
        make_marker(TRACE_MARKER_TYPE_KERNEL_EVENT, (kernel_event_value & 0xffffffff)));
    raw.push_back(make_block(offs_mov2, 1));
    raw.push_back(make_exit());

    std::vector<trace_entry_t> entries;
    if (!run_raw2trace(drcontext, raw, ilist, entries))
        return false;
    int idx = 0;
    return (
        check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
        check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER,
                    TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        // Both branches should be delayed until after the timestamp+cpu markers:
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#ifdef X86_32
        // An extra encoding entry is needed.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#endif
        check_entry(entries, idx, TRACE_TYPE_INSTR_TAKEN_JUMP, -1) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#ifdef X86_32
        // An extra encoding entry is needed.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#endif
        check_entry(entries, idx, TRACE_TYPE_INSTR_DIRECT_JUMP, -1) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#ifdef X64
        // TODO i#7470: This is a bug. When looking for the kernel_event marker,
        // raw2trace doesn't look for the ones preceded by the split_value marker
        // because the address was too large for a single marker. Some other marker
        // related logic also needs to expect the split_value marker.
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_BRANCH_TARGET,
                    offs_mov2) &&
#else
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_BRANCH_TARGET,
                    kernel_event_value) &&
#endif
        check_entry(entries, idx, TRACE_TYPE_INSTR_INDIRECT_JUMP, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_KERNEL_EVENT,
                    kernel_event_value) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
        check_entry(entries, idx, TRACE_TYPE_FOOTER, -1));
}

bool
test_marker_placement(void *drcontext)
{
    std::cerr << "\n===============\nTesting marker placement\n";
    // Our synthetic test first constructs a list of instructions to be encoded into
    // a buffer for decoding by raw2trace.
    instrlist_t *ilist = instrlist_create(drcontext);
    // raw2trace doesn't like offsets of 0 so we shift with a nop.
    instr_t *nop = XINST_CREATE_nop(drcontext);
    // We test these scenarios:
    // 1) A block with an implicit instr to ensure the markers are not inserted
    //    between the instrs in the block.
    // 2) A block with an implicit memref for the first instr, to reproduce i#5620
    //    where markers should wait for the memref (and subsequent implicit instrs).
    instr_t *move1 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
    instr_t *move2 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
#ifdef AARCH64
    // XXX i#5628: opnd_create_mem_instr is not supported yet on AArch64.
    instr_t *load1 =
        INSTR_CREATE_ldr(drcontext, opnd_create_reg(REG1),
                         // Our addresses are 0-based so we pick a low value that a
                         // PC-relative offset can reach.
                         OPND_CREATE_ABSMEM(reinterpret_cast<void *>(1024ULL), OPSZ_PTR));
#else
    instr_t *load1 = XINST_CREATE_load(drcontext, opnd_create_reg(REG1),
                                       opnd_create_mem_instr(move1, 0, OPSZ_PTR));
#endif
    instr_t *move3 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
    instrlist_append(ilist, nop);
    // Block 1.
    instrlist_append(ilist, move1);
    instrlist_append(ilist, move2);
    // Block 2.
    instrlist_append(ilist, load1);
    instrlist_append(ilist, move3);
    size_t offs_nop = 0;
    size_t offs_move1 = offs_nop + instr_length(drcontext, nop);
    size_t offs_move2 = offs_move1 + instr_length(drcontext, move1);
    size_t offs_load1 = offs_move2 + instr_length(drcontext, move2);

    // Now we synthesize our raw trace itself, including a valid header sequence.
    std::vector<offline_entry_t> raw;
    raw.push_back(make_header());
    raw.push_back(make_tid());
    raw.push_back(make_pid());
    raw.push_back(make_line_size());
    raw.push_back(make_block(offs_move1, 2));
    raw.push_back(make_marker(TRACE_MARKER_TYPE_FUNC_ID, 0));
    raw.push_back(make_marker(TRACE_MARKER_TYPE_FUNC_RETADDR, 4));
    raw.push_back(make_marker(TRACE_MARKER_TYPE_FUNC_ARG, 2));
    raw.push_back(make_block(offs_load1, 2));
    raw.push_back(make_marker(TRACE_MARKER_TYPE_FUNC_ID, 0));
    raw.push_back(make_marker(TRACE_MARKER_TYPE_FUNC_RETADDR, 4));
    raw.push_back(make_marker(TRACE_MARKER_TYPE_FUNC_ARG, 2));
    raw.push_back(make_exit());

    std::vector<trace_entry_t> entries;
    if (!run_raw2trace(drcontext, raw, ilist, entries))
        return false;
    int idx = 0;
    return (
        check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
        check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER,
                    TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_ID) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_RETADDR) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_ARG) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#ifdef X86_32
        // An extra encoding entry is needed.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#endif
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1) &&
        check_entry(entries, idx, TRACE_TYPE_READ, -1) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_ID) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_RETADDR) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_ARG) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
        check_entry(entries, idx, TRACE_TYPE_FOOTER, -1));
}

bool
test_marker_delays(void *drcontext)
{
    std::cerr << "\n===============\nTesting marker delays\n";
    // Our synthetic test first constructs a list of instructions to be encoded into
    // a buffer for decoding by raw2trace.
    instrlist_t *ilist = instrlist_create(drcontext);
    // raw2trace doesn't like offsets of 0 so we shift with a nop.
    instr_t *nop = XINST_CREATE_nop(drcontext);
    // We test these scenarios:
    // 1) Ensure that markers are delayed along with branches but timestamps and cpu
    //    headers are not delayed along with branches.
    // 2) Ensure that markers are not delayed across timestamp+cpu headers if there is no
    //    branch also being delayed.
    // 3) Ensure that markers along with branches are not delayed across window boundaries
    //    (TRACE_MARKER_TYPE_WINDOW_ID with a new id).
    instr_t *move1 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
    instr_t *jmp1 = XINST_CREATE_jump(drcontext, opnd_create_instr(move1));
    instr_t *move2 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
    instr_t *move3 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
    instr_t *move4 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
    instr_t *move5 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
    instr_t *jmp2 = XINST_CREATE_jump(drcontext, opnd_create_instr(move5));
    instrlist_append(ilist, nop);
    // Block 1.
    instrlist_append(ilist, move1);
    instrlist_append(ilist, jmp1);
    // Block 2.
    instrlist_append(ilist, move2);
    instrlist_append(ilist, move3);
    // Block 3.
    instrlist_append(ilist, move4);
    instrlist_append(ilist, move5);
    instrlist_append(ilist, jmp2);

    size_t offs_nop = 0;
    size_t offs_move1 = offs_nop + instr_length(drcontext, nop);
    size_t offs_jmp1 = offs_move1 + instr_length(drcontext, move1);
    size_t offs_move2 = offs_jmp1 + instr_length(drcontext, jmp1);
    size_t offs_move3 = offs_move2 + instr_length(drcontext, move2);
    size_t offs_move4 = offs_move3 + instr_length(drcontext, move3);

    // Now we synthesize our raw trace itself, including a valid header sequence.
    std::vector<offline_entry_t> raw;
    raw.push_back(make_header());
    raw.push_back(make_tid());
    raw.push_back(make_pid());
    raw.push_back(make_line_size());
    // 1: Branch at the end of this block will be delayed until the next block
    //    is found: but it should cross the timestap+cpu headers below, and carry the 3
    //    func markers with it and not pass over those.
    raw.push_back(make_block(offs_move1, 2));
    raw.push_back(make_timestamp());
    raw.push_back(make_core());
    raw.push_back(make_marker(TRACE_MARKER_TYPE_FUNC_ID, 0));
    raw.push_back(make_marker(TRACE_MARKER_TYPE_FUNC_RETADDR, 4));
    raw.push_back(make_marker(TRACE_MARKER_TYPE_FUNC_ARG, 2));
    // 2: Markers with no branch followed by timestamp+cpu headers are not
    //    delayed if there is no branch also being delayed.
    raw.push_back(make_block(offs_move2, 2));
    raw.push_back(make_marker(TRACE_MARKER_TYPE_FUNC_ID, 0));
    raw.push_back(make_marker(TRACE_MARKER_TYPE_FUNC_RETADDR, 4));
    raw.push_back(make_marker(TRACE_MARKER_TYPE_FUNC_ARG, 2));
    raw.push_back(make_timestamp());
    raw.push_back(make_core());
    // 3: Markers and branches are not delayed across window boundaries.
    raw.push_back(make_block(offs_move4, 3));
    raw.push_back(make_marker(TRACE_MARKER_TYPE_FUNC_ID, 0));
    raw.push_back(make_window_id(1));
    raw.push_back(make_exit());

    std::vector<trace_entry_t> entries;
    if (!run_raw2trace(drcontext, raw, ilist, entries))
        return false;
    int idx = 0;
    return (
        check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
        check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER,
                    TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
        // Case 1.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#ifdef X86_32
        // An extra encoding entry is needed.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#endif
        check_entry(entries, idx, TRACE_TYPE_INSTR_DIRECT_JUMP, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_ID) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_RETADDR) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_ARG) &&
        // Case 2.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_ID) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_RETADDR) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_ARG) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        // Case 3.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#ifdef X86_32
        // An extra encoding entry is needed.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#endif
        check_entry(entries, idx, TRACE_TYPE_INSTR_DIRECT_JUMP, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_ID) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_WINDOW_ID) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
        check_entry(entries, idx, TRACE_TYPE_FOOTER, -1));
}

bool
test_chunk_boundaries(void *drcontext)
{
    std::cerr << "\n===============\nTesting chunk bounds\n";
    instrlist_t *ilist = instrlist_create(drcontext);
    // raw2trace doesn't like offsets of 0 so we shift with a nop.
    instr_t *nop = XINST_CREATE_nop(drcontext);
    // Test i#5724 where a chunk boundary between consecutive branches results
    // in an incorrect count.
    instr_t *move1 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
    instr_t *move2 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
    instr_t *jmp2 = XINST_CREATE_jump(drcontext, opnd_create_instr(move2));
    instr_t *jmp1 = XINST_CREATE_jump(drcontext, opnd_create_instr(jmp2));
    instr_t *ret1 = XINST_CREATE_return(drcontext);
    instr_t *jcc1 =
        XINST_CREATE_jump_cond(drcontext, DR_PRED_EQ, opnd_create_instr(ret1));
    instrlist_append(ilist, nop);
    // Block 1.
    instrlist_append(ilist, move1);
    instrlist_append(ilist, jmp1);
    // Block 2.
    instrlist_append(ilist, jmp2);
    // Block 3.
    instrlist_append(ilist, move2);
    instrlist_append(ilist, ret1);
    instrlist_append(ilist, jcc1);

    size_t offs_nop = 0;
    size_t offs_move1 = offs_nop + instr_length(drcontext, nop);
    size_t offs_jmp1 = offs_move1 + instr_length(drcontext, move1);
    size_t offs_jmp2 = offs_jmp1 + instr_length(drcontext, jmp1);
    size_t offs_move2 = offs_jmp2 + instr_length(drcontext, jmp2);
    size_t offs_ret1 = offs_move2 + instr_length(drcontext, move2);
    size_t offs_jcc1 = offs_ret1 + instr_length(drcontext, ret1);

    // Now we synthesize our raw trace itself, including a valid header sequence.
    std::vector<offline_entry_t> raw;
    raw.push_back(make_header());
    raw.push_back(make_tid());
    raw.push_back(make_pid());
    raw.push_back(make_line_size());
    raw.push_back(make_timestamp());
    raw.push_back(make_core());
    raw.push_back(make_block(offs_move1, 2));
    raw.push_back(make_block(offs_jmp2, 1));
    raw.push_back(make_block(offs_move2, 2));
#ifdef X86
    raw.push_back(make_memref(42)); // ret load.
#endif
    raw.push_back(make_block(offs_jcc1, 1));
    raw.push_back(make_block(offs_ret1, 1));
#ifdef X86
    raw.push_back(make_memref(42)); // ret load.
#endif
    raw.push_back(make_block(offs_move1, 1));
    // TODO i#5724: Add repeats of the same instrs to test re-emitting encodings
    // in new chunks.
    raw.push_back(make_exit());

    std::vector<trace_entry_t> entries;
    // Use a chunk instr count of 2 to split the 2 jumps.
    if (!run_raw2trace(drcontext, raw, ilist, entries, /*stats=*/nullptr, 2))
        return false;
    int idx = 0;
    return (
        check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
        check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER,
                    TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        // Block 1.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#ifdef X86_32
        // An extra encoding entry is needed.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#endif
        check_entry(entries, idx, TRACE_TYPE_INSTR_DIRECT_JUMP, -1) &&
        // Chunk should split the two jumps.
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_FOOTER) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RECORD_ORDINAL) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        // Block 2.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#ifdef X86_32
        // An extra encoding entry is needed.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#endif
        check_entry(entries, idx, TRACE_TYPE_INSTR_DIRECT_JUMP, -1) &&
        // Block 3.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1) &&
        // Second chunk split.
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_FOOTER) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RECORD_ORDINAL) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_BRANCH_TARGET) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR_RETURN, -1) &&
#ifdef X86
        check_entry(entries, idx, TRACE_TYPE_READ, -1) &&
#endif
#ifdef X86_32
        // An extra encoding entry is needed.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#endif
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        // Block 4
        check_entry(entries, idx, TRACE_TYPE_INSTR_TAKEN_JUMP, -1) &&
        // Third chunk split: Ensure the branch_target marker for the return
        // instr does not get abandoned in the prior chunk. This was seen to happen in
        // i#7574 when a return instr at the beginning of a new chunk is written as part
        // of a sequence of delayed branches that happened to cross chunk boundary, and
        // also had an occurence in the prior chunk so there was no encoding entry before
        // it initially (but was added later by raw2trace).
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_FOOTER) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RECORD_ORDINAL) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_BRANCH_TARGET) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        // Block 5.
        check_entry(entries, idx, TRACE_TYPE_INSTR_RETURN, -1) &&
#ifdef X86
        check_entry(entries, idx, TRACE_TYPE_READ, -1) &&
#endif
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        // Block 6.
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_FOOTER) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RECORD_ORDINAL) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
        check_entry(entries, idx, TRACE_TYPE_FOOTER, -1));
}

bool
test_chunk_encodings(void *drcontext)
{
    std::cerr << "\n===============\nTesting chunk encoding\n";
    instrlist_t *ilist = instrlist_create(drcontext);
    // raw2trace doesn't like offsets of 0 so we shift with a nop.
    instr_t *nop = XINST_CREATE_nop(drcontext);
    // Test i#5724 where a chunk boundary between consecutive branches results
    // in a missing encoding entry.
    // Also test i#6303 where a delayed indirect branch with tagalong encoding has its
    // encoding repeated, causing a reader assert as it accumulates the duplicate.
    instr_t *move1 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
    instr_t *move2 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
    instr_t *jmp_move2 = XINST_CREATE_jump(drcontext, opnd_create_instr(move2));
    instr_t *jmp_jmp = XINST_CREATE_jump(drcontext, opnd_create_instr(jmp_move2));
    instr_t *nop_start = XINST_CREATE_nop(drcontext);
    instr_t *jcc_move1 =
        XINST_CREATE_jump_cond(drcontext, DR_PRED_EQ, opnd_create_instr(move1));
    instr_t *ret = XINST_CREATE_return(drcontext);
    instrlist_append(ilist, nop);
    // Block 1.
    instrlist_append(ilist, move1);
    instrlist_append(ilist, jmp_jmp);
    // Block 2.
    instrlist_append(ilist, jmp_move2);
    // Block 3.
    instrlist_append(ilist, move2);
    // Block 4.
    instrlist_append(ilist, nop_start);
    instrlist_append(ilist, XINST_CREATE_nop(drcontext));
    instrlist_append(ilist, XINST_CREATE_nop(drcontext));
    // i#6303 needs a direct branch before an indirect branch.
    instrlist_append(ilist, jcc_move1);
    // We should have a chunk boundary here.
    instrlist_append(ilist, ret);

    size_t offs_nop = 0;
    size_t offs_move1 = offs_nop + instr_length(drcontext, nop);
    size_t offs_jmp_jmp = offs_move1 + instr_length(drcontext, move1);
    size_t offs_jmp_move2 = offs_jmp_jmp + instr_length(drcontext, jmp_jmp);
    size_t offs_move2 = offs_jmp_move2 + instr_length(drcontext, jmp_move2);
    size_t offs_nop_start = offs_move2 + instr_length(drcontext, move2);
    size_t offs_jcc_move1 = offs_nop_start + 3 * instr_length(drcontext, nop_start);
    size_t offs_ret = offs_jcc_move1 + instr_length(drcontext, jcc_move1);

    // Now we synthesize our raw trace itself, including a valid header sequence.
    std::vector<offline_entry_t> raw;
    raw.push_back(make_header());
    raw.push_back(make_tid());
    raw.push_back(make_pid());
    raw.push_back(make_line_size());
    raw.push_back(make_timestamp());
    raw.push_back(make_core());
    raw.push_back(make_block(offs_move1, 2));
    raw.push_back(make_block(offs_jmp_move2, 1));
    raw.push_back(make_block(offs_move2, 1));
    // Repeat the jmp,jmp to test re-emitting encodings in new chunks.
    raw.push_back(make_block(offs_move1, 2));
    raw.push_back(make_block(offs_jmp_move2, 1));
    raw.push_back(make_block(offs_move2, 1));
    // Add a final chunk boundary right between a branch;ret pair.
    raw.push_back(make_block(offs_nop_start, 4));
    raw.push_back(make_block(offs_ret, 1));
#ifdef X86
    raw.push_back(make_memref(42)); // ret load.
#endif
    // Test that we don't get another encoding for a 2nd instance of the ret
    // (yes, nonsensical having the ret target itself: that's ok).
    raw.push_back(make_block(offs_ret, 1));
#ifdef X86
    raw.push_back(make_memref(42)); // ret load.
#endif
    // Re-use move2 for the target of the 2nd ret to it isn't truncated.
    raw.push_back(make_block(offs_move2, 1));
    raw.push_back(make_exit());

    std::vector<trace_entry_t> entries;
    // Use a chunk instr count of 6 to split the 2nd set of 2 jumps.
    if (!run_raw2trace(drcontext, raw, ilist, entries, /*stats=*/nullptr, 6))
        return false;
    int idx = 0;
    return (
        check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
        check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER,
                    TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        // Block 1.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#ifdef X86_32
        // An extra encoding entry is needed.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#endif
        check_entry(entries, idx, TRACE_TYPE_INSTR_DIRECT_JUMP, -1) &&
        // Block 2.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#ifdef X86_32
        // An extra encoding entry is needed.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#endif
        check_entry(entries, idx, TRACE_TYPE_INSTR_DIRECT_JUMP, -1) &&
        // Block 3.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1) &&
        // Now we have repeated instrs which do not need encodings, except in new chunks.
        // Block 1.
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR_DIRECT_JUMP, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_FOOTER) &&
        // Chunk splits pair of jumps.
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RECORD_ORDINAL) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        // Block 2.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#ifdef X86_32
        // An extra encoding entry is needed.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#endif
        check_entry(entries, idx, TRACE_TYPE_INSTR_DIRECT_JUMP, -1) &&
        // Block 3.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1) &&
        // Block 4.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_nop_start) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1) &&
        // The jcc_move1 instr.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#ifdef X86_32
        // An extra encoding entry is needed.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#endif
        check_entry(entries, idx, TRACE_TYPE_INSTR_UNTAKEN_JUMP, -1, offs_jcc_move1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_FOOTER) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RECORD_ORDINAL) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        // There should be just one encoding, before the branch target (i#6303).
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_BRANCH_TARGET) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR_RETURN, -1, offs_ret) &&
#ifdef X86
        check_entry(entries, idx, TRACE_TYPE_READ, -1) &&
#endif
        // There should be no encoding before the 2nd instance.
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_BRANCH_TARGET) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR_RETURN, -1, offs_ret) &&
#ifdef X86
        check_entry(entries, idx, TRACE_TYPE_READ, -1) &&
#endif
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1) &&
        // Footer.
        check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
        check_entry(entries, idx, TRACE_TYPE_FOOTER, -1));
}

bool
test_chunk_v2p(void *drcontext)
{
    std::cerr << "\n===============\nTesting chunk v2p repeating\n";
    instrlist_t *ilist = instrlist_create(drcontext);
    // raw2trace doesn't like offsets of 0 so we shift with a nop.
    instr_t *nop = XINST_CREATE_nop(drcontext);
    instr_t *move =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
    instr_t *load =
        XINST_CREATE_load(drcontext, opnd_create_reg(REG1), OPND_CREATE_MEMPTR(REG2, 0));
    instr_t *move2 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
    instr_t *move3 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
    instr_t *jmp_move3 = XINST_CREATE_jump(drcontext, opnd_create_instr(move3));
    instr_t *jmp_jmp = XINST_CREATE_jump(drcontext, opnd_create_instr(jmp_move3));
    instr_t *jmp_reg = XINST_CREATE_jump_reg(drcontext, opnd_create_reg(REG1));
    instrlist_append(ilist, nop);
    instrlist_append(ilist, move);
    instrlist_append(ilist, load);
    instrlist_append(ilist, move2);
    instrlist_append(ilist, jmp_jmp);
    instrlist_append(ilist, jmp_move3);
    instrlist_append(ilist, move3);
    instrlist_append(ilist, jmp_reg);
    size_t offs_nop = 0;
    size_t offs_move = offs_nop + instr_length(drcontext, nop);
    size_t offs_load = offs_move + instr_length(drcontext, move);
    size_t offs_move2 = offs_load + instr_length(drcontext, load);
    size_t offs_jmp_jmp = offs_move2 + instr_length(drcontext, move2);
    size_t offs_jmp_move3 = offs_jmp_jmp + instr_length(drcontext, jmp_jmp);
    size_t offs_move3 = offs_jmp_move3 + instr_length(drcontext, jmp_move3);
    size_t offs_jmp_reg = offs_move3 + instr_length(drcontext, move3);

    constexpr uintptr_t PAGE_SZ = 4096;
    const uintptr_t VA_PC = offs_move;
    const uintptr_t PA_PC = 0xa000 + (VA_PC % PAGE_SZ);
    constexpr uintptr_t VA_LOAD = 0x789456;
    constexpr uintptr_t PA_LOAD = 0xb000 + (VA_LOAD % PAGE_SZ);
    std::vector<offline_entry_t> raw;
    raw.push_back(make_header());
    raw.push_back(make_tid());
    raw.push_back(make_pid());
    raw.push_back(make_line_size());
    raw.push_back(make_marker(TRACE_MARKER_TYPE_PAGE_SIZE, PAGE_SZ));
    raw.push_back(make_marker(TRACE_MARKER_TYPE_PHYSICAL_ADDRESS, PA_PC));
    raw.push_back(make_marker(TRACE_MARKER_TYPE_VIRTUAL_ADDRESS, VA_PC));
    raw.push_back(make_marker(TRACE_MARKER_TYPE_PHYSICAL_ADDRESS, PA_LOAD));
    raw.push_back(make_marker(TRACE_MARKER_TYPE_VIRTUAL_ADDRESS, VA_LOAD));
    raw.push_back(make_timestamp());
    raw.push_back(make_core());
    raw.push_back(make_block(offs_move, 2));
    raw.push_back(make_memref(VA_LOAD));
    // This will become a 2nd chunk. We test dup v2p being added here.
    raw.push_back(make_block(offs_move, 2));
    raw.push_back(make_memref(VA_LOAD));
    // This will become a 3rd chunk.
    // Test new markers in a later chunk: ensure not repeated in that same chunk.
    raw.push_back(make_marker(TRACE_MARKER_TYPE_PHYSICAL_ADDRESS, PA_LOAD + PAGE_SZ));
    raw.push_back(make_marker(TRACE_MARKER_TYPE_VIRTUAL_ADDRESS, VA_LOAD + PAGE_SZ));
    raw.push_back(make_block(offs_move, 2));
    raw.push_back(make_memref(VA_LOAD + PAGE_SZ));
    // 4th chunk.
    // We have a block with back-to-back jumps at the chunk boundary
    // to test a new chunk being triggered in the middle of the output
    // buffer (we need 2 delayed branches in the same delay buffer).
    const uintptr_t VA_PC_MOVE2 = VA_PC + (offs_move2 - offs_move);
    const uintptr_t PA_PC_MOVE2 = PA_PC + (offs_move2 - offs_move);
    const uintptr_t VA_PC_JMP_MOVE3 = VA_PC + (offs_jmp_move3 - offs_move);
    const uintptr_t PA_PC_JMP_MOVE3 = PA_PC + (offs_jmp_move3 - offs_move);
    const uintptr_t VA_PC_JMP_REG = VA_PC + (offs_jmp_reg - offs_move);
    const uintptr_t PA_PC_JMP_REG = PA_PC + (offs_jmp_reg - offs_move);
    raw.push_back(make_block(offs_move2, 2));
    raw.push_back(make_block(offs_jmp_move3, 1));
    raw.push_back(make_block(offs_move3, 1));
    // Chunks #5 and #6: synthetically queue three copies of the same delayed indirect
    // branch followed by a non-branch so the 3rd copy starts Chunk #6 without an
    // encoding. In real code this can occur via repeated returns through jump thunks or
    // an rseq loop crossing a chunk boundary. This requires raw2trace to re-emit the
    // encoding at the start of Chunk #6, which tests that repeated v2p markers are
    // placed before both the branch target and the encoding (i#8370).
    raw.push_back(make_block(offs_jmp_reg, 1));
    raw.push_back(make_block(offs_jmp_reg, 1));
    raw.push_back(make_block(offs_jmp_reg, 1));
    raw.push_back(make_block(offs_move3, 1));
    raw.push_back(make_exit());

    std::vector<trace_entry_t> entries;
    // Use a chunk instr count of 2.
    if (!run_raw2trace(drcontext, raw, ilist, entries, /*stats=*/nullptr,
                       /*chunk_instr_count=*/2))
        return false;
    int idx = 0;
    return (
        check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
        check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER,
                    TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PAGE_SIZE) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PHYSICAL_ADDRESS,
                    PA_PC) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VIRTUAL_ADDRESS,
                    VA_PC) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PHYSICAL_ADDRESS,
                    PA_LOAD) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VIRTUAL_ADDRESS,
                    VA_LOAD) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        // Chunk #0.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1) &&
        check_entry(entries, idx, TRACE_TYPE_READ, sizeof(void *), VA_LOAD) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_FOOTER) &&
        // Chunk #1.
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RECORD_ORDINAL,
                    // Check the ordinal, which invariant_checker can't see.
                    // The header, thread, pid, and encodings are not visible, so we
                    // have 11 markers + 2 instrs + 1 read + 1 marker = 15.
                    15) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PHYSICAL_ADDRESS,
                    PA_PC) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VIRTUAL_ADDRESS,
                    VA_PC) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1) &&
        // There should not be any v2p markers for the 2nd instr's PC as it's on the
        // same page as the first.
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PHYSICAL_ADDRESS,
                    PA_LOAD) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VIRTUAL_ADDRESS,
                    VA_LOAD) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1) &&
        check_entry(entries, idx, TRACE_TYPE_READ, sizeof(void *), VA_LOAD) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_FOOTER) &&
        // Chunk #2.
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RECORD_ORDINAL,
                    // The repeat time+cpu are invisible, so we have 2 v2p markers +
                    // 2 instrs + 2 more v2p markers + 1 read + 1 marker = 8 more.
                    // This is our test that the added duplicate markers are in fact
                    // counted here.
                    23) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        // There should not be a separate copy of new-in-raw-trace markers.
        // These pre-existing markers occur before markers added for the block.
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PHYSICAL_ADDRESS,
                    PA_LOAD + PAGE_SZ) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VIRTUAL_ADDRESS,
                    VA_LOAD + PAGE_SZ) &&
        // Added repeated markers for PC.
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PHYSICAL_ADDRESS,
                    PA_PC) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VIRTUAL_ADDRESS,
                    VA_PC) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1) &&
        check_entry(entries, idx, TRACE_TYPE_READ, sizeof(void *), VA_LOAD + PAGE_SZ) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_FOOTER) &&
        // Chunk #3.
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RECORD_ORDINAL,
                    // We expect another 8.
                    31) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PHYSICAL_ADDRESS,
                    PA_PC_MOVE2) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VIRTUAL_ADDRESS,
                    VA_PC_MOVE2) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#ifdef X86_32
        // An extra encoding entry is needed.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#endif
        check_entry(entries, idx, TRACE_TYPE_INSTR_DIRECT_JUMP, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_FOOTER) &&
        // Chunk #4, triggered mid-block to ensure we dup v2p in that code path.
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RECORD_ORDINAL,
                    // We expect 5 (just 2 v2p and no read).
                    36) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PHYSICAL_ADDRESS,
                    PA_PC_JMP_MOVE3) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VIRTUAL_ADDRESS,
                    VA_PC_JMP_MOVE3) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#ifdef X86_32
        // An extra encoding entry is needed.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#endif
        check_entry(entries, idx, TRACE_TYPE_INSTR_DIRECT_JUMP, -1) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_FOOTER) &&
        // Chunk #5: two copies of jmp_reg (encoding only on the first).
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RECORD_ORDINAL,
                    // We expect 5 again.
                    41) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PHYSICAL_ADDRESS,
                    PA_PC_JMP_REG) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VIRTUAL_ADDRESS,
                    VA_PC_JMP_REG) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_BRANCH_TARGET,
                    offs_jmp_reg) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR_INDIRECT_JUMP, -1, offs_jmp_reg) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_BRANCH_TARGET,
                    offs_jmp_reg) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR_INDIRECT_JUMP, -1, offs_jmp_reg) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_FOOTER) &&
        // Chunk #6: repeated v2p markers must precede the branch-target marker,
        // re-emitted encoding, and instruction (i#8370).
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RECORD_ORDINAL,
                    46) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PHYSICAL_ADDRESS,
                    PA_PC_JMP_REG) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VIRTUAL_ADDRESS,
                    VA_PC_JMP_REG) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_BRANCH_TARGET,
                    offs_move3) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR_INDIRECT_JUMP, -1, offs_jmp_reg) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_move3) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_FOOTER) &&
        // Empty chunk #7.
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RECORD_ORDINAL,
                    51) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        // Footer.
        check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
        check_entry(entries, idx, TRACE_TYPE_FOOTER, -1));
}

bool
test_duplicate_syscalls(void *drcontext)
{
    std::cerr << "\n===============\nTesting dup syscalls\n";
    // Our synthetic test first constructs a list of instructions to be encoded into
    // a buffer for decoding by raw2trace.
    instrlist_t *ilist = instrlist_create(drcontext);
    // raw2trace doesn't like offsets of 0 so we shift with a nop.
    instr_t *nop = XINST_CREATE_nop(drcontext);
    instr_t *move1 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
    // XXX: Adding an XINST_CREATE_syscall macro will simplify this but there are
    // complexities (xref create_syscall_instr()).
#ifdef X86
    instr_t *sys = INSTR_CREATE_syscall(drcontext);
#elif defined(AARCHXX)
    instr_t *sys = INSTR_CREATE_svc(drcontext, opnd_create_immed_int((sbyte)0x0, OPSZ_1));
#elif defined(RISCV64)
    instr_t *sys = INSTR_CREATE_ecall(drcontext);
#else
#    error Unsupported architecture.
#endif
#ifdef X86_32
    unsigned short expected_syscall_instr_type = TRACE_TYPE_INSTR_SYSENTER;
#else
    unsigned short expected_syscall_instr_type = TRACE_TYPE_INSTR;
#endif
    instr_t *move2 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG2), opnd_create_reg(REG1));
    instrlist_append(ilist, nop);
    instrlist_append(ilist, move1);
    instrlist_append(ilist, sys);
    instrlist_append(ilist, move2);
    size_t offs_nop = 0;
    size_t offs_move1 = offs_nop + instr_length(drcontext, nop);
    size_t offs_sys = offs_move1 + instr_length(drcontext, move1);
    size_t offs_move2 = offs_sys + instr_length(drcontext, sys);

    // Now we synthesize our raw trace itself, including a valid header sequence.
    static constexpr int SYSCALL_NUM = 42; // Doesn't really matter.
    std::vector<offline_entry_t> raw;
    raw.push_back(make_header());
    raw.push_back(make_tid());
    raw.push_back(make_pid());
    raw.push_back(make_line_size());
    raw.push_back(make_timestamp(1));
    raw.push_back(make_core());
    raw.push_back(make_block(offs_move1, 2));
    raw.push_back(make_marker(TRACE_MARKER_TYPE_SYSCALL, SYSCALL_NUM));
    raw.push_back(make_timestamp(2));
    raw.push_back(make_core());
    // Repeat the syscall that was the second instr in the size-2 block above,
    // in its own separate block. This is the signature of the duplicate
    // system call invariant error seen in i#5934.
    raw.push_back(make_block(offs_sys, 1));
    // New traces have a syscall marker, of which we test removal.
    raw.push_back(make_timestamp(3));
    raw.push_back(make_core());
    raw.push_back(make_marker(TRACE_MARKER_TYPE_SYSCALL, SYSCALL_NUM));
    raw.push_back(make_timestamp(4));
    raw.push_back(make_core());
    raw.push_back(make_block(offs_move2, 1));
    raw.push_back(make_exit());

    std::vector<uint64_t> stats;
    std::vector<trace_entry_t> entries;
    if (!run_raw2trace(drcontext, raw, ilist, entries, &stats))
        return false;
    int idx = 0;
    return (
        stats[RAW2TRACE_STAT_DUPLICATE_SYSCALL] == 1 &&
        check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
        check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER,
                    TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, 1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        // The move1 instr.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1) &&
        // The sys instr.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, expected_syscall_instr_type, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_SYSCALL,
                    SYSCALL_NUM) &&
        // Prev block ends.
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, 2) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        // No duplicate sys instr, and the following timestamp==3 and syscall marker
        // are removed.
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, 4) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        // The move2 instr.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
        check_entry(entries, idx, TRACE_TYPE_FOOTER, -1));
}

bool
test_false_syscalls(void *drcontext)
{
#if defined(WINDOWS) && !defined(X64)
    // We do not omit false syscalls for WOW64 today.
    return true;
#else
    std::cerr << "\n===============\nTesting false syscalls\n";
    // Our synthetic test first constructs a list of instructions to be encoded into
    // a buffer for decoding by raw2trace.
    instrlist_t *ilist = instrlist_create(drcontext);
    // raw2trace doesn't like offsets of 0 so we shift with a nop.
    instr_t *nop = XINST_CREATE_nop(drcontext);
    instr_t *move1 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
    // XXX: Adding an XINST_CREATE_syscall macro will simplify this but there are
    // complexities (xref create_syscall_instr()).
#    ifdef X86
    instr_t *sys = INSTR_CREATE_syscall(drcontext);
#    elif defined(AARCHXX)
    instr_t *sys = INSTR_CREATE_svc(drcontext, opnd_create_immed_int((sbyte)0x0, OPSZ_1));
#    elif defined(RISCV64)
    instr_t *sys = INSTR_CREATE_ecall(drcontext);
#    else
#        error Unsupported architecture.
#    endif
#    ifdef X86_32
    unsigned short expected_syscall_instr_type = TRACE_TYPE_INSTR_SYSENTER;
#    else
    unsigned short expected_syscall_instr_type = TRACE_TYPE_INSTR;
#    endif
    instr_t *move2 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG2), opnd_create_reg(REG1));
    instrlist_append(ilist, nop);
    instrlist_append(ilist, move1);
    instrlist_append(ilist, sys);
    instrlist_append(ilist, move2);
    size_t offs_nop = 0;
    size_t offs_move1 = offs_nop + instr_length(drcontext, nop);
    size_t offs_sys = offs_move1 + instr_length(drcontext, move1);
    size_t offs_move2 = offs_sys + instr_length(drcontext, sys);

    // Now we synthesize our raw trace itself, including a valid header sequence.
    static constexpr int SYSCALL_NUM = 42; // Doesn't really matter.
    std::vector<offline_entry_t> raw;
    raw.push_back(make_header());
    raw.push_back(make_tid());
    raw.push_back(make_pid());
    raw.push_back(make_line_size());
    raw.push_back(make_timestamp(1));
    raw.push_back(make_core());
    raw.push_back(make_block(offs_move1, 2));
    // There is no syscall marker here, so the syscall should be removed.
    raw.push_back(make_timestamp(2));
    raw.push_back(make_core());
    // Repeat the syscall but with a marker this time.
    // This should not trigger dup-syscall removal.
    raw.push_back(make_block(offs_sys, 1));
    raw.push_back(make_marker(TRACE_MARKER_TYPE_SYSCALL, SYSCALL_NUM));
    // Test a syscall with a marker across headers.
    raw.push_back(make_block(offs_move1, 2));
    raw.push_back(make_timestamp(3));
    raw.push_back(make_core());
    raw.push_back(make_marker(TRACE_MARKER_TYPE_SYSCALL, SYSCALL_NUM));
    raw.push_back(make_timestamp(4));
    raw.push_back(make_core());
    raw.push_back(make_block(offs_move2, 1));
    raw.push_back(make_exit());

    std::vector<uint64_t> stats;
    std::vector<trace_entry_t> entries;
    if (!run_raw2trace(drcontext, raw, ilist, entries, &stats))
        return false;
    int idx = 0;
    return (
        stats[RAW2TRACE_STAT_FALSE_SYSCALL] == 1 &&
        check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
        check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER,
                    TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, 1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        // The move1 instr.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1) &&
        // The sys instr was removed!
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, 2) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        // A sys instr that was not removed.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, expected_syscall_instr_type, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_SYSCALL,
                    SYSCALL_NUM) &&
        // The move1 instr, with no encoding (2nd occurrence).
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1) &&
        // A sys instr that was not removed, with no encoding (2nd occurrence).
        check_entry(entries, idx, expected_syscall_instr_type, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, 3) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_SYSCALL,
                    SYSCALL_NUM) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, 4) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        // The move2 instr.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
        check_entry(entries, idx, TRACE_TYPE_FOOTER, -1));
#endif
}

bool
test_syscall_with_interleaving_markers(void *drcontext)
{
#if defined(WINDOWS) && !defined(X64)
    // should_omit_syscall() skips WOW64 today
    return true;
#else
    std::cerr << "\n===============\nTesting syscalls with interleaving markers\n";
    // Our synthetic test first constructs a list of instructions to be encoded into
    // a buffer for decoding by raw2trace.
    instrlist_t *ilist = instrlist_create(drcontext);
    // raw2trace doesn't like offsets of 0 so we shift with a nop.
    instr_t *nop = XINST_CREATE_nop(drcontext);
    instr_t *move1 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
    // XXX: Adding an XINST_CREATE_syscall macro will simplify this but there are
    // complexities (xref create_syscall_instr()).
#    ifdef X86
    instr_t *sys = INSTR_CREATE_syscall(drcontext);
#    elif defined(AARCHXX)
    instr_t *sys = INSTR_CREATE_svc(drcontext, opnd_create_immed_int((sbyte)0x0, OPSZ_1));
#    elif defined(RISCV64)
    instr_t *sys = INSTR_CREATE_ecall(drcontext);
#    else
#        error Unsupported architecture.
#    endif
#    ifdef X86_32
    unsigned short expected_syscall_instr_type = TRACE_TYPE_INSTR_SYSENTER;
#    else
    unsigned short expected_syscall_instr_type = TRACE_TYPE_INSTR;
#    endif
    instr_t *move2 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG2), opnd_create_reg(REG1));
    instrlist_append(ilist, nop);
    instrlist_append(ilist, move1);
    instrlist_append(ilist, sys);
    instrlist_append(ilist, move2);
    size_t offs_nop = 0;
    size_t offs_move1 = offs_nop + instr_length(drcontext, nop);
    size_t offs_sys = offs_move1 + instr_length(drcontext, move1);
    size_t offs_move2 = offs_sys + instr_length(drcontext, sys);

#    ifdef X64
    // If the system supports 64 bit syscall number, we use a large syscall number
    // so that there will also be a split_value marker before the syscall marker.
    static constexpr uint64_t SYSCALL_NUM = 0xabc12345678;
#    else
    static constexpr uint32_t SYSCALL_NUM = 0x12345678;
#    endif
    std::vector<offline_entry_t> raw;
    raw.push_back(make_header());
    raw.push_back(make_tid());
    raw.push_back(make_pid());
    raw.push_back(make_line_size());
    raw.push_back(make_timestamp(1));
    raw.push_back(make_core());
    raw.push_back(make_block(offs_move1, 1));
    // Add the syscall with a window_id marker before the syscall marker
    raw.push_back(make_timestamp(2));
    raw.push_back(make_core());
    raw.push_back(make_block(offs_sys, 1));
    raw.push_back(make_timestamp(3));
    raw.push_back(make_core());
    raw.push_back(make_timestamp(4));
    raw.push_back(make_marker(TRACE_MARKER_TYPE_WINDOW_ID, 4));
    raw.push_back(make_core());
#    ifdef X64
    raw.push_back(make_marker(TRACE_MARKER_TYPE_SPLIT_VALUE, (SYSCALL_NUM >> 32)));
#    endif
    raw.push_back(make_marker(TRACE_MARKER_TYPE_SYSCALL, (SYSCALL_NUM & 0xffffffff)));
    raw.push_back(make_timestamp(5));
    raw.push_back(make_core());
    raw.push_back(make_block(offs_move2, 1));
    raw.push_back(make_exit());

    std::vector<trace_entry_t> entries;
    if (!run_raw2trace(drcontext, raw, ilist, entries))
        return false;
    int idx = 0;
    return (
        check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
        check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER,
                    TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, 1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        // The move1 instr
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, 2) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        // The syscall instr should not be removed
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, expected_syscall_instr_type, -1) &&
        // The markers should be preserved
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, 3) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, 4) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_WINDOW_ID) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_SYSCALL,
                    SYSCALL_NUM) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, 5) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        // The move2 instr
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
        check_entry(entries, idx, TRACE_TYPE_FOOTER, -1));
#endif
}

bool
test_rseq_fallthrough(void *drcontext)
{
    std::cerr << "\n===============\nTesting rseq fallthrough\n";
    instrlist_t *ilist = instrlist_create(drcontext);
    // raw2trace doesn't like offsets of 0 so we shift with a nop.
    instr_t *nop = XINST_CREATE_nop(drcontext);
    instr_t *move1 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
    instr_t *store =
        XINST_CREATE_store(drcontext, OPND_CREATE_MEMPTR(REG2, 0), opnd_create_reg(REG1));
    instr_t *move2 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG2), opnd_create_reg(REG1));
    instrlist_append(ilist, nop);
    instrlist_append(ilist, move1);
    instrlist_append(ilist, store);
    instrlist_append(ilist, move2);
    size_t offs_nop = 0;
    size_t offs_move1 = offs_nop + instr_length(drcontext, nop);
    size_t offs_store = offs_move1 + instr_length(drcontext, move1);
    size_t offs_move2 = offs_store + instr_length(drcontext, store);

    std::vector<offline_entry_t> raw;
    raw.push_back(make_header());
    raw.push_back(make_tid());
    raw.push_back(make_pid());
    raw.push_back(make_line_size());
    raw.push_back(make_timestamp());
    raw.push_back(make_core());
    raw.push_back(make_marker(TRACE_MARKER_TYPE_RSEQ_ENTRY, offs_move2));
    // The end of our rseq sequence, ending in a committing store.
    raw.push_back(make_block(offs_move1, 2));
    raw.push_back(make_memref(42));
    // No abort or side exit: we just fall through.
    raw.push_back(make_block(offs_move2, 1));
    raw.push_back(make_exit());

    std::vector<uint64_t> stats;
    std::vector<trace_entry_t> entries;
    if (!run_raw2trace(drcontext, raw, ilist, entries, &stats))
        return false;
    int idx = 0;
    return (
        stats[RAW2TRACE_STAT_RSEQ_SIDE_EXIT] == 0 &&
        check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
        check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER,
                    TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RSEQ_ENTRY) &&
        // The move1 instr.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_move1) &&
        // The committing store.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_store) &&
        check_entry(entries, idx, TRACE_TYPE_WRITE, -1) &&
        // The move2 instr.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_move2) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
        check_entry(entries, idx, TRACE_TYPE_FOOTER, -1));
}

/* Tests rseq rollback without the new entry marker. */
bool
test_rseq_rollback_legacy(void *drcontext)
{
    std::cerr << "\n===============\nTesting legacy rseq rollback\n";
    instrlist_t *ilist = instrlist_create(drcontext);
    // raw2trace doesn't like offsets of 0 so we shift with a nop.
    instr_t *nop = XINST_CREATE_nop(drcontext);
    instr_t *move1 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
    instr_t *store =
        XINST_CREATE_store(drcontext, OPND_CREATE_MEMPTR(REG2, 0), opnd_create_reg(REG1));
    instr_t *move2 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG2), opnd_create_reg(REG1));
    instrlist_append(ilist, nop);
    instrlist_append(ilist, move1);
    instrlist_append(ilist, store);
    instrlist_append(ilist, move2);
    size_t offs_nop = 0;
    size_t offs_move1 = offs_nop + instr_length(drcontext, nop);
    size_t offs_store = offs_move1 + instr_length(drcontext, move1);
    size_t offs_move2 = offs_store + instr_length(drcontext, store);

    std::vector<offline_entry_t> raw;
    raw.push_back(make_header());
    raw.push_back(make_tid());
    raw.push_back(make_pid());
    raw.push_back(make_line_size());
    raw.push_back(make_timestamp());
    raw.push_back(make_core());
    // The end of our rseq sequence, ending in a committing store.
    raw.push_back(make_block(offs_move1, 2));
    raw.push_back(make_memref(42));
    raw.push_back(make_marker(TRACE_MARKER_TYPE_RSEQ_ABORT, offs_store));
    raw.push_back(make_marker(TRACE_MARKER_TYPE_KERNEL_EVENT, offs_store));
    raw.push_back(make_block(offs_move2, 1));
    raw.push_back(make_exit());

    std::vector<uint64_t> stats;
    std::vector<trace_entry_t> entries;
    if (!run_raw2trace(drcontext, raw, ilist, entries, &stats))
        return false;
    int idx = 0;
    return (
        stats[RAW2TRACE_STAT_RSEQ_ABORT] == 1 &&
        check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
        check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER,
                    TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        // The move1 instr.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_move1) &&
        // The committing store should not be here.
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RSEQ_ABORT) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_KERNEL_EVENT) &&
        // The move2 instr.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_move2) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
        check_entry(entries, idx, TRACE_TYPE_FOOTER, -1));
}

bool
test_rseq_rollback(void *drcontext)
{
    std::cerr << "\n===============\nTesting rseq rollback\n";
    instrlist_t *ilist = instrlist_create(drcontext);
    // raw2trace doesn't like offsets of 0 so we shift with a nop.
    instr_t *nop = XINST_CREATE_nop(drcontext);
    instr_t *move1 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
    instr_t *store =
        XINST_CREATE_store(drcontext, OPND_CREATE_MEMPTR(REG2, 0), opnd_create_reg(REG1));
    instr_t *move2 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG2), opnd_create_reg(REG1));
    instrlist_append(ilist, nop);
    instrlist_append(ilist, move1);
    instrlist_append(ilist, store);
    instrlist_append(ilist, move2);
    size_t offs_nop = 0;
    size_t offs_move1 = offs_nop + instr_length(drcontext, nop);
    size_t offs_store = offs_move1 + instr_length(drcontext, move1);
    size_t offs_move2 = offs_store + instr_length(drcontext, store);

    std::vector<offline_entry_t> raw;
    raw.push_back(make_header());
    raw.push_back(make_tid());
    raw.push_back(make_pid());
    raw.push_back(make_line_size());
    raw.push_back(make_timestamp());
    raw.push_back(make_core());
    raw.push_back(make_marker(TRACE_MARKER_TYPE_RSEQ_ENTRY, offs_move2));
    // The end of our rseq sequence, ending in a committing store.
    raw.push_back(make_block(offs_move1, 2));
    raw.push_back(make_memref(42));
    raw.push_back(make_marker(TRACE_MARKER_TYPE_RSEQ_ABORT, offs_move2));
    raw.push_back(make_marker(TRACE_MARKER_TYPE_KERNEL_EVENT, offs_move2));
    raw.push_back(make_block(offs_move2, 1));
    raw.push_back(make_exit());

    std::vector<uint64_t> stats;
    std::vector<trace_entry_t> entries;
    if (!run_raw2trace(drcontext, raw, ilist, entries, &stats))
        return false;
    int idx = 0;
    return (
        stats[RAW2TRACE_STAT_RSEQ_ABORT] == 1 &&
        check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
        check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER,
                    TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RSEQ_ENTRY) &&
        // The move1 instr.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_move1) &&
        // The committing store should not be here.
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RSEQ_ABORT) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_KERNEL_EVENT) &&
        // The move2 instr.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_move2) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
        check_entry(entries, idx, TRACE_TYPE_FOOTER, -1));
}

/* Tests i#5954 where a timestamp precedes the abort marker. */
bool
test_rseq_rollback_with_timestamps(void *drcontext)
{
    std::cerr << "\n===============\nTesting rseq rollback with timestamps\n";
    instrlist_t *ilist = instrlist_create(drcontext);
    // raw2trace doesn't like offsets of 0 so we shift with a nop.
    instr_t *nop = XINST_CREATE_nop(drcontext);
    instr_t *move1 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
    instr_t *store =
        XINST_CREATE_store(drcontext, OPND_CREATE_MEMPTR(REG2, 0), opnd_create_reg(REG1));
    instr_t *move2 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG2), opnd_create_reg(REG1));
    instrlist_append(ilist, nop);
    instrlist_append(ilist, move1);
    instrlist_append(ilist, store);
    instrlist_append(ilist, move2);
    size_t offs_nop = 0;
    size_t offs_move1 = offs_nop + instr_length(drcontext, nop);
    size_t offs_store = offs_move1 + instr_length(drcontext, move1);
    size_t offs_move2 = offs_store + instr_length(drcontext, store);

    std::vector<offline_entry_t> raw;
    raw.push_back(make_header());
    raw.push_back(make_tid());
    raw.push_back(make_pid());
    raw.push_back(make_line_size());
    raw.push_back(make_timestamp());
    raw.push_back(make_core());
    raw.push_back(make_marker(TRACE_MARKER_TYPE_RSEQ_ENTRY, offs_move2));
    // The end of our rseq sequence, ending in a committing store.
    raw.push_back(make_block(offs_move1, 2));
    raw.push_back(make_memref(42));
    raw.push_back(make_timestamp());
    raw.push_back(make_core());
    raw.push_back(make_marker(TRACE_MARKER_TYPE_RSEQ_ABORT, offs_move2));
    raw.push_back(make_marker(TRACE_MARKER_TYPE_KERNEL_EVENT, offs_move2));
    raw.push_back(make_block(offs_move2, 1));
    raw.push_back(make_exit());

    std::vector<uint64_t> stats;
    std::vector<trace_entry_t> entries;
    if (!run_raw2trace(drcontext, raw, ilist, entries, &stats))
        return false;
    int idx = 0;
    return (
        stats[RAW2TRACE_STAT_RSEQ_ABORT] == 1 &&
        check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
        check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER,
                    TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RSEQ_ENTRY) &&
        // The move1 instr.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_move1) &&
        // The committing store should not be here.
        // The timestamp+cpuid also get removed in case the prior instr is a branch.
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RSEQ_ABORT) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_KERNEL_EVENT) &&
        // The move2 instr.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_move2) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
        check_entry(entries, idx, TRACE_TYPE_FOOTER, -1));
}

/* Tests a rollback combined with a signal for the fault that caused the abort. */
bool
test_rseq_rollback_with_signal(void *drcontext)
{
    std::cerr << "\n===============\nTesting rseq rollback with signal\n";
    instrlist_t *ilist = instrlist_create(drcontext);
    // raw2trace doesn't like offsets of 0 so we shift with a nop.
    instr_t *nop = XINST_CREATE_nop(drcontext);
    instr_t *move1 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
    instr_t *store =
        XINST_CREATE_store(drcontext, OPND_CREATE_MEMPTR(REG2, 0), opnd_create_reg(REG1));
    instr_t *move2 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG2), opnd_create_reg(REG1));
    instrlist_append(ilist, nop);
    instrlist_append(ilist, move1);
    instrlist_append(ilist, store);
    instrlist_append(ilist, move2);
    size_t offs_nop = 0;
    size_t offs_move1 = offs_nop + instr_length(drcontext, nop);
    size_t offs_store = offs_move1 + instr_length(drcontext, move1);
    size_t offs_move2 = offs_store + instr_length(drcontext, store);
    size_t offs_end = offs_move2 + instr_length(drcontext, move2);

    std::vector<offline_entry_t> raw;
    raw.push_back(make_header());
    raw.push_back(make_tid());
    raw.push_back(make_pid());
    raw.push_back(make_line_size());
    raw.push_back(make_timestamp());
    raw.push_back(make_core());
    raw.push_back(make_marker(TRACE_MARKER_TYPE_RSEQ_ENTRY, offs_move2));
    // The end of our rseq sequence, ending in a committing store.
    raw.push_back(make_block(offs_move1, 2));
    raw.push_back(make_memref(42));
    // The abort is after the revert-and-re-fix of i#4041 where the marker value
    // is the handler PC and not the committing store.
    raw.push_back(make_marker(TRACE_MARKER_TYPE_RSEQ_ABORT, offs_end));
    raw.push_back(make_marker(TRACE_MARKER_TYPE_KERNEL_EVENT, offs_end));
    raw.push_back(make_timestamp());
    raw.push_back(make_core());
    raw.push_back(make_marker(TRACE_MARKER_TYPE_KERNEL_EVENT, offs_end));
    raw.push_back(make_block(offs_move2, 1));
    raw.push_back(make_exit());

    std::vector<uint64_t> stats;
    std::vector<trace_entry_t> entries;
    if (!run_raw2trace(drcontext, raw, ilist, entries, &stats))
        return false;
    int idx = 0;
    return (
        stats[RAW2TRACE_STAT_RSEQ_ABORT] == 1 &&
        check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
        check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER,
                    TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RSEQ_ENTRY) &&
        // The move1 instr.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_move1) &&
        // The committing store should not be here.
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RSEQ_ABORT) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_KERNEL_EVENT) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_KERNEL_EVENT) &&
        // The move2 instr.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_move2) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
        check_entry(entries, idx, TRACE_TYPE_FOOTER, -1));
}

/* Tests rseq rollback with taken branch right before signal. */
bool
test_rseq_rollback_with_signal_after_branch(void *drcontext)
{
    std::cerr << "\n===============\nTesting rseq rollback with taken branch before "
                 "signal.\n";
    instrlist_t *ilist = instrlist_create(drcontext);
    // raw2trace doesn't like offsets of 0 so we shift with a nop.
    instr_t *nop = XINST_CREATE_nop(drcontext);
    instr_t *move1 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
    instr_t *store =
        XINST_CREATE_store(drcontext, OPND_CREATE_MEMPTR(REG2, 0), opnd_create_reg(REG1));
    instr_t *jcc =
        XINST_CREATE_jump_cond(drcontext, DR_PRED_EQ, opnd_create_instr(store));
    instr_t *move2 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG2), opnd_create_reg(REG1));
    instrlist_append(ilist, nop);
    instrlist_append(ilist, jcc);
    instrlist_append(ilist, move1);
    instrlist_append(ilist, store);
    instrlist_append(ilist, move2);
    size_t offs_nop = 0;
    size_t offs_jcc = offs_nop + instr_length(drcontext, nop);
    size_t offs_move1 = offs_jcc + instr_length(drcontext, jcc);
    size_t offs_store = offs_move1 + instr_length(drcontext, move1);
    size_t offs_move2 = offs_store + instr_length(drcontext, store);

    std::vector<offline_entry_t> raw;
    raw.push_back(make_header());
    raw.push_back(make_tid());
    raw.push_back(make_pid());
    raw.push_back(make_line_size());
    raw.push_back(make_timestamp());
    raw.push_back(make_core());
    raw.push_back(make_marker(TRACE_MARKER_TYPE_RSEQ_ENTRY, offs_move2));
    raw.push_back(make_block(offs_jcc, 1));
    raw.push_back(make_marker(TRACE_MARKER_TYPE_RSEQ_ABORT, offs_store));
    raw.push_back(make_marker(TRACE_MARKER_TYPE_KERNEL_EVENT, offs_store));
    raw.push_back(make_block(offs_move2, 1));
    raw.push_back(make_exit());

    std::vector<uint64_t> stats;
    std::vector<trace_entry_t> entries;
    if (!run_raw2trace(drcontext, raw, ilist, entries, &stats))
        return false;
    int idx = 0;
    return (
        stats[RAW2TRACE_STAT_RSEQ_ABORT] == 1 &&
        check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
        check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER,
                    TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RSEQ_ENTRY) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#ifdef X86_32
        // An extra encoding entry is needed.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#endif
        check_entry(entries, idx, TRACE_TYPE_INSTR_TAKEN_JUMP, -1, offs_jcc) &&
        // The move1 and committing store should not be here.
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RSEQ_ABORT) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_KERNEL_EVENT) &&
        // Normally the handler is called with another kernel event. The
        // trace here is simplified to test rseq abort followed by kernel event.
        // The move2 instr.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_move2) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
        check_entry(entries, idx, TRACE_TYPE_FOOTER, -1));
}

/* Tests rollback i#5954 where a chunk boundary splits an rseq region. */
bool
test_rseq_rollback_with_chunks(void *drcontext)
{
    std::cerr << "\n===============\nTesting rseq rollback with chunks\n";
    instrlist_t *ilist = instrlist_create(drcontext);
    // raw2trace doesn't like offsets of 0 so we shift with a nop.
    instr_t *nop = XINST_CREATE_nop(drcontext);
    instr_t *move1 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
    instr_t *store =
        XINST_CREATE_store(drcontext, OPND_CREATE_MEMPTR(REG2, 0), opnd_create_reg(REG1));
    instr_t *move2 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG2), opnd_create_reg(REG1));
    instrlist_append(ilist, nop);
    instrlist_append(ilist, move1);
    instrlist_append(ilist, store);
    instrlist_append(ilist, move2);
    size_t offs_nop = 0;
    size_t offs_move1 = offs_nop + instr_length(drcontext, nop);
    size_t offs_store = offs_move1 + instr_length(drcontext, move1);
    size_t offs_move2 = offs_store + instr_length(drcontext, store);

    std::vector<offline_entry_t> raw;
    raw.push_back(make_header());
    raw.push_back(make_tid());
    raw.push_back(make_pid());
    raw.push_back(make_line_size());
    raw.push_back(make_timestamp());
    raw.push_back(make_core());
    // One completed rseq region to cache encodings.
    raw.push_back(make_marker(TRACE_MARKER_TYPE_RSEQ_ENTRY, offs_move2));
    raw.push_back(make_block(offs_move1, 2));
    raw.push_back(make_memref(42));
    raw.push_back(make_block(offs_move2, 1));
    // A second one which should not need encodings.
    raw.push_back(make_marker(TRACE_MARKER_TYPE_RSEQ_ENTRY, offs_move2));
    raw.push_back(make_block(offs_move1, 2));
    raw.push_back(make_memref(42));
    raw.push_back(make_block(offs_move2, 1));
    // Now a third split by a chunk boundary.
    raw.push_back(make_marker(TRACE_MARKER_TYPE_RSEQ_ENTRY, offs_move2));
    raw.push_back(make_block(offs_move1, 2));
    raw.push_back(make_memref(42));
    raw.push_back(make_marker(TRACE_MARKER_TYPE_RSEQ_ABORT, offs_move2));
    raw.push_back(make_marker(TRACE_MARKER_TYPE_KERNEL_EVENT, offs_move2));
    raw.push_back(make_block(offs_move2, 1));
    raw.push_back(make_exit());

    std::vector<uint64_t> stats;
    std::vector<trace_entry_t> entries;
    // 6 instrs puts a new chunk at the start of the 3rd region.
    if (!run_raw2trace(drcontext, raw, ilist, entries, &stats, 6))
        return false;
    int idx = 0;
    return (
        stats[RAW2TRACE_STAT_RSEQ_ABORT] == 1 &&
        check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
        check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER,
                    TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        // First sequence, with encodings.
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RSEQ_ENTRY) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_move1) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_store) &&
        check_entry(entries, idx, TRACE_TYPE_WRITE, -1) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_move2) &&
        // Second sequence, without encodings.
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RSEQ_ENTRY) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_move1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_store) &&
        check_entry(entries, idx, TRACE_TYPE_WRITE, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_move2) &&
        // Third aborted sequence in new chunk with encodings.
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_FOOTER) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RECORD_ORDINAL) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RSEQ_ENTRY) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_move1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RSEQ_ABORT) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_KERNEL_EVENT) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_move2) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
        check_entry(entries, idx, TRACE_TYPE_FOOTER, -1));
}

/* Tests a typical rseq side exit (i#5953).
 *
 * XXX: We could test even more variants, like having multiple potential
 * exits.
 */
bool
test_rseq_side_exit(void *drcontext)
{
    std::cerr << "\n===============\nTesting rseq side exit\n";
    instrlist_t *ilist = instrlist_create(drcontext);
    // raw2trace doesn't like offsets of 0 so we shift with a nop.
    instr_t *nop = XINST_CREATE_nop(drcontext);
    instr_t *move3 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG2), opnd_create_reg(REG1));
    instr_t *move1 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
    instr_t *jcc =
        XINST_CREATE_jump_cond(drcontext, DR_PRED_EQ, opnd_create_instr(move3));
    instr_t *store =
        XINST_CREATE_store(drcontext, OPND_CREATE_MEMPTR(REG2, 0), opnd_create_reg(REG1));
    instr_t *move2 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG2), opnd_create_reg(REG1));
    instrlist_append(ilist, nop);
    instrlist_append(ilist, jcc);
    instrlist_append(ilist, move1);
    instrlist_append(ilist, store);
    instrlist_append(ilist, move2);
    instrlist_append(ilist, move3);
    size_t offs_nop = 0;
    size_t offs_jcc = offs_nop + instr_length(drcontext, nop);
    size_t offs_move1 = offs_jcc + instr_length(drcontext, jcc);
    size_t offs_store = offs_move1 + instr_length(drcontext, move1);
    size_t offs_move2 = offs_store + instr_length(drcontext, store);
    size_t offs_move3 = offs_move2 + instr_length(drcontext, move2);

    std::vector<offline_entry_t> raw;
    raw.push_back(make_header());
    raw.push_back(make_tid());
    raw.push_back(make_pid());
    raw.push_back(make_line_size());
    raw.push_back(make_timestamp());
    raw.push_back(make_core());
    raw.push_back(make_marker(TRACE_MARKER_TYPE_RSEQ_ENTRY, offs_move2));
    // Side exit is here; not taken in instrumented execution.
    raw.push_back(make_block(offs_jcc, 1));
    // The end of our rseq sequence, ending in a committing store.
    raw.push_back(make_block(offs_move1, 2));
    raw.push_back(make_memref(42));
    // A discontinuity as we continue with the side exit target.
    raw.push_back(make_block(offs_move3, 1));
    raw.push_back(make_exit());

    std::vector<uint64_t> stats;
    std::vector<trace_entry_t> entries;
    if (!run_raw2trace(drcontext, raw, ilist, entries, &stats))
        return false;
    int idx = 0;
    return (
        stats[RAW2TRACE_STAT_RSEQ_SIDE_EXIT] == 1 &&
        check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
        check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER,
                    TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RSEQ_ENTRY) &&
        // The jcc instr.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#ifdef X86_32
        // An extra encoding entry is needed.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#endif
        check_entry(entries, idx, TRACE_TYPE_INSTR_TAKEN_JUMP, -1, offs_jcc) &&
        // The move2 + committing store should be gone.
        // We should go straight to the move3 instr.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_move3) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
        check_entry(entries, idx, TRACE_TYPE_FOOTER, -1));
}

/* Tests an rseq side exit with an arriving signal (i#5953). */
bool
test_rseq_side_exit_signal(void *drcontext)
{
    std::cerr << "\n===============\nTesting rseq side exit with signal\n";
    instrlist_t *ilist = instrlist_create(drcontext);
    // raw2trace doesn't like offsets of 0 so we shift with a nop.
    instr_t *nop = XINST_CREATE_nop(drcontext);
    instr_t *move3 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG2), opnd_create_reg(REG1));
    instr_t *move1 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
    instr_t *jcc =
        XINST_CREATE_jump_cond(drcontext, DR_PRED_EQ, opnd_create_instr(move3));
    instr_t *store =
        XINST_CREATE_store(drcontext, OPND_CREATE_MEMPTR(REG2, 0), opnd_create_reg(REG1));
    instr_t *move2 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG2), opnd_create_reg(REG1));
    instrlist_append(ilist, nop);
    instrlist_append(ilist, jcc);
    instrlist_append(ilist, move1);
    instrlist_append(ilist, store);
    instrlist_append(ilist, move2);
    instrlist_append(ilist, move3);
    size_t offs_nop = 0;
    size_t offs_jcc = offs_nop + instr_length(drcontext, nop);
    size_t offs_move1 = offs_jcc + instr_length(drcontext, jcc);
    size_t offs_store = offs_move1 + instr_length(drcontext, move1);
    size_t offs_move2 = offs_store + instr_length(drcontext, store);
    size_t offs_move3 = offs_move2 + instr_length(drcontext, move2);

    std::vector<offline_entry_t> raw;
    raw.push_back(make_header());
    raw.push_back(make_tid());
    raw.push_back(make_pid());
    raw.push_back(make_line_size());
    raw.push_back(make_timestamp());
    raw.push_back(make_core());
    raw.push_back(make_marker(TRACE_MARKER_TYPE_RSEQ_ENTRY, offs_move2));
    // Side exit is here; not taken in instrumented execution.
    raw.push_back(make_block(offs_jcc, 1));
    // The end of our rseq sequence, ending in a committing store.
    raw.push_back(make_block(offs_move1, 2));
    raw.push_back(make_memref(42));
    // A discontinuity as we continue with the side exit target.
    // But, a signal arrived (whose interruption must be that target).
    raw.push_back(make_marker(TRACE_MARKER_TYPE_KERNEL_EVENT, offs_move3));
    // Re-use the rseq end as our signal handler.
    raw.push_back(make_block(offs_move1, 2));
    raw.push_back(make_memref(42));
    raw.push_back(make_marker(TRACE_MARKER_TYPE_KERNEL_XFER, offs_store));
    raw.push_back(make_block(offs_move3, 1));
    raw.push_back(make_exit());

    std::vector<uint64_t> stats;
    std::vector<trace_entry_t> entries;
    if (!run_raw2trace(drcontext, raw, ilist, entries, &stats))
        return false;
    int idx = 0;
    return (
        stats[RAW2TRACE_STAT_RSEQ_SIDE_EXIT] == 1 &&
        check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
        check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER,
                    TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RSEQ_ENTRY) &&
        // The jcc instr.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#ifdef X86_32
        // An extra encoding entry is needed.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#endif
        check_entry(entries, idx, TRACE_TYPE_INSTR_TAKEN_JUMP, -1, offs_jcc) &&
        // The move2 + committing store should be gone.
        // We should go straight to the signal and then the move3 instr.
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_KERNEL_EVENT) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_move1) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_store) &&
        check_entry(entries, idx, TRACE_TYPE_WRITE, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_KERNEL_XFER) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_move3) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
        check_entry(entries, idx, TRACE_TYPE_FOOTER, -1));
}

/* Tests an inverted rseq side exit (i#5953). */
bool
test_rseq_side_exit_inverted(void *drcontext)
{
    std::cerr << "\n===============\nTesting inverted rseq side exit\n";
    instrlist_t *ilist = instrlist_create(drcontext);
    // raw2trace doesn't like offsets of 0 so we shift with a nop.
    instr_t *nop = XINST_CREATE_nop(drcontext);
    instr_t *move1 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
    instr_t *move3 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG2), opnd_create_reg(REG1));
    // Our conditional jumps over the jump which is the exit.
    instr_t *jcc =
        XINST_CREATE_jump_cond(drcontext, DR_PRED_EQ, opnd_create_instr(move1));
    instr_t *jmp = XINST_CREATE_jump(drcontext, opnd_create_instr(move3));
    instr_t *store =
        XINST_CREATE_store(drcontext, OPND_CREATE_MEMPTR(REG2, 0), opnd_create_reg(REG1));
    instr_t *move2 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG2), opnd_create_reg(REG1));
    instrlist_append(ilist, nop);
    instrlist_append(ilist, jcc);
    instrlist_append(ilist, jmp);
    instrlist_append(ilist, move1);
    instrlist_append(ilist, store);
    instrlist_append(ilist, move2);
    instrlist_append(ilist, move3);
    size_t offs_nop = 0;
    size_t offs_jcc = offs_nop + instr_length(drcontext, nop);
    size_t offs_jmp = offs_jcc + instr_length(drcontext, jcc);
    size_t offs_move1 = offs_jmp + instr_length(drcontext, jmp);
    size_t offs_store = offs_move1 + instr_length(drcontext, move1);
    size_t offs_move2 = offs_store + instr_length(drcontext, store);
    size_t offs_move3 = offs_move2 + instr_length(drcontext, move2);

    std::vector<offline_entry_t> raw;
    raw.push_back(make_header());
    raw.push_back(make_tid());
    raw.push_back(make_pid());
    raw.push_back(make_line_size());
    raw.push_back(make_timestamp());
    raw.push_back(make_core());
    raw.push_back(make_marker(TRACE_MARKER_TYPE_RSEQ_ENTRY, offs_move2));
    // The jcc is taken and we don't see the side exit in instrumented execution.
    raw.push_back(make_block(offs_jcc, 1));
    // The end of our rseq sequence, ending in a committing store.
    raw.push_back(make_block(offs_move1, 2));
    raw.push_back(make_memref(42));
    // A discontinuity as we continue with the side exit target.
    raw.push_back(make_block(offs_move3, 1));
    raw.push_back(make_exit());

    std::vector<uint64_t> stats;
    std::vector<trace_entry_t> entries;
    if (!run_raw2trace(drcontext, raw, ilist, entries, &stats))
        return false;
    int idx = 0;
    return (
        stats[RAW2TRACE_STAT_RSEQ_SIDE_EXIT] == 1 &&
        check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
        check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER,
                    TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RSEQ_ENTRY) &&
        // The jcc instr.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#ifdef X86_32
        // An extra encoding entry is needed.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#endif
        check_entry(entries, idx, TRACE_TYPE_INSTR_UNTAKEN_JUMP, -1, offs_jcc) &&
        // The jmp which raw2trace has to synthesize.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#ifdef X86_32
        // An extra encoding entry is needed.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#endif
        check_entry(entries, idx, TRACE_TYPE_INSTR_DIRECT_JUMP, -1, offs_jmp) &&
        // The move2 + committing store should be gone.
        // We should go straight to the move3 instr.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_move3) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
        check_entry(entries, idx, TRACE_TYPE_FOOTER, -1));
}

/* Tests an inverted rseq side exit with a timestamp (i#5986). */
bool
test_rseq_side_exit_inverted_with_timestamp(void *drcontext)
{
    std::cerr << "\n===============\nTesting inverted rseq side exit with timestamp\n";
    instrlist_t *ilist = instrlist_create(drcontext);
    // raw2trace doesn't like offsets of 0 so we shift with a nop.
    instr_t *nop = XINST_CREATE_nop(drcontext);
    instr_t *move1 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
    instr_t *move3 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG2), opnd_create_reg(REG1));
    // Our conditional jumps over the jump which is the exit.
    instr_t *jcc =
        XINST_CREATE_jump_cond(drcontext, DR_PRED_EQ, opnd_create_instr(move1));
    instr_t *jmp = XINST_CREATE_jump(drcontext, opnd_create_instr(move3));
    instr_t *store =
        XINST_CREATE_store(drcontext, OPND_CREATE_MEMPTR(REG2, 0), opnd_create_reg(REG1));
    instr_t *move2 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG2), opnd_create_reg(REG1));
    instrlist_append(ilist, nop);
    instrlist_append(ilist, jcc);
    instrlist_append(ilist, jmp);
    instrlist_append(ilist, move1);
    instrlist_append(ilist, store);
    instrlist_append(ilist, move2);
    instrlist_append(ilist, move3);
    size_t offs_nop = 0;
    size_t offs_jcc = offs_nop + instr_length(drcontext, nop);
    size_t offs_jmp = offs_jcc + instr_length(drcontext, jcc);
    size_t offs_move1 = offs_jmp + instr_length(drcontext, jmp);
    size_t offs_store = offs_move1 + instr_length(drcontext, move1);
    size_t offs_move2 = offs_store + instr_length(drcontext, store);
    size_t offs_move3 = offs_move2 + instr_length(drcontext, move2);

    std::vector<offline_entry_t> raw;
    raw.push_back(make_header());
    raw.push_back(make_tid());
    raw.push_back(make_pid());
    raw.push_back(make_line_size());
    raw.push_back(make_timestamp());
    raw.push_back(make_core());
    raw.push_back(make_marker(TRACE_MARKER_TYPE_RSEQ_ENTRY, offs_move2));
    // The jcc is taken and we don't see the side exit in instrumented execution.
    raw.push_back(make_block(offs_jcc, 1));
    // The end of our rseq sequence, ending in a committing store.
    raw.push_back(make_block(offs_move1, 2));
    raw.push_back(make_memref(42));
    // A timestamp is added after the store due to filling our buffer.
    raw.push_back(make_timestamp());
    raw.push_back(make_core());
    // A discontinuity as we continue with the side exit target.
    raw.push_back(make_block(offs_move3, 1));
    // Test a completed rseq to ensure we add encodings to move1+store.
    raw.push_back(make_marker(TRACE_MARKER_TYPE_RSEQ_ENTRY, offs_move2));
    raw.push_back(make_block(offs_jcc, 1));
    raw.push_back(make_block(offs_move1, 2));
    raw.push_back(make_memref(42));
    raw.push_back(make_block(offs_move2, 1));
    raw.push_back(make_exit());

    std::vector<uint64_t> stats;
    std::vector<trace_entry_t> entries;
    if (!run_raw2trace(drcontext, raw, ilist, entries, &stats))
        return false;
    int idx = 0;
    return (
        stats[RAW2TRACE_STAT_RSEQ_SIDE_EXIT] == 1 &&
        check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
        check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER,
                    TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RSEQ_ENTRY) &&
        // The jcc instr.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#ifdef X86_32
        // An extra encoding entry is needed.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#endif
        check_entry(entries, idx, TRACE_TYPE_INSTR_UNTAKEN_JUMP, -1, offs_jcc) &&
        // The jmp which raw2trace has to synthesize.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#ifdef X86_32
        // An extra encoding entry is needed.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#endif
        check_entry(entries, idx, TRACE_TYPE_INSTR_DIRECT_JUMP, -1, offs_jmp) &&
        // The move1 + committing store should be gone.
        // The timestamp+cpu should be rolled back along with the instructions.
        // We should go straight to the move3 instr.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_move3) &&
        // Our completed rseq execution should have encodings for move1+store.
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RSEQ_ENTRY) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR_TAKEN_JUMP, -1, offs_jcc) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_move1) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_store) &&
        check_entry(entries, idx, TRACE_TYPE_WRITE, -1) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_move2) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
        check_entry(entries, idx, TRACE_TYPE_FOOTER, -1));
}

/* Tests an inverted rseq side exit with delayed branch and synthetic jump (i#6346). */
bool
test_rseq_side_exit_inverted_with_delayed_branches(void *drcontext)
{
    std::cerr
        << "\n===============\nTesting inverted rseq side exit with delayed branches\n";
    instrlist_t *ilist = instrlist_create(drcontext);
    // raw2trace doesn't like offsets of 0 so we shift with a nop.
    instr_t *nop = XINST_CREATE_nop(drcontext);
    instr_t *move1 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
    instr_t *move3 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG2), opnd_create_reg(REG1));
    // Our conditional jumps over the jump which is the exit.
    instr_t *jcc =
        XINST_CREATE_jump_cond(drcontext, DR_PRED_EQ, opnd_create_instr(move1));
    instr_t *jmp = XINST_CREATE_jump(drcontext, opnd_create_instr(move3));
    instr_t *store =
        XINST_CREATE_store(drcontext, OPND_CREATE_MEMPTR(REG2, 0), opnd_create_reg(REG1));
    instr_t *move2 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG2), opnd_create_reg(REG1));
    instrlist_append(ilist, nop);
    instrlist_append(ilist, jcc);
    instrlist_append(ilist, jmp);
    instrlist_append(ilist, move1);
    instrlist_append(ilist, store);
    instrlist_append(ilist, move2);
    instrlist_append(ilist, move3);
    size_t offs_nop = 0;
    size_t offs_jcc = offs_nop + instr_length(drcontext, nop);
    size_t offs_jmp = offs_jcc + instr_length(drcontext, jcc);
    size_t offs_move1 = offs_jmp + instr_length(drcontext, jmp);
    size_t offs_store = offs_move1 + instr_length(drcontext, move1);
    size_t offs_move2 = offs_store + instr_length(drcontext, store);
    size_t offs_move3 = offs_move2 + instr_length(drcontext, move2);

    std::vector<offline_entry_t> raw;
    raw.push_back(make_header());
    raw.push_back(make_tid());
    raw.push_back(make_pid());
    raw.push_back(make_line_size());
    raw.push_back(make_timestamp());
    raw.push_back(make_core());
    raw.push_back(make_marker(TRACE_MARKER_TYPE_RSEQ_ENTRY, offs_move2));
    // The jcc is taken and we don't see the side exit in instrumented execution.
    raw.push_back(make_block(offs_jcc, 1));
    raw.push_back(make_timestamp());
    raw.push_back(make_core());
    // The end of our rseq sequence, ending in a committing store.
    raw.push_back(make_block(offs_move1, 2));
    raw.push_back(make_memref(42));
    // A discontinuity as we continue with the side exit target.
    raw.push_back(make_block(offs_move3, 1));
    raw.push_back(make_exit());

    std::vector<uint64_t> stats;
    std::vector<trace_entry_t> entries;
    if (!run_raw2trace(drcontext, raw, ilist, entries, &stats))
        return false;
    int idx = 0;
    return (
        stats[RAW2TRACE_STAT_RSEQ_SIDE_EXIT] == 1 &&
        check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
        check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER,
                    TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RSEQ_ENTRY) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        // The jcc instr.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#ifdef X86_32
        // An extra encoding entry is needed.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#endif
        check_entry(entries, idx, TRACE_TYPE_INSTR_UNTAKEN_JUMP, -1, offs_jcc) &&
        // The jmp which raw2trace has to synthesize.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#ifdef X86_32
        // An extra encoding entry is needed.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#endif
        check_entry(entries, idx, TRACE_TYPE_INSTR_DIRECT_JUMP, -1, offs_jmp) &&
        // The move1, move2, and committing store should be gone.
        // We should go straight to the move3 instr.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_move3) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
        check_entry(entries, idx, TRACE_TYPE_FOOTER, -1));
}

/* Tests rseq side exit with timestamps. */
bool
test_rseq_side_exit_with_timestamps(void *drcontext)
{
    std::cerr << "\n===============\nTesting rseq side exit with timestamps\n";
    instrlist_t *ilist = instrlist_create(drcontext);
    // raw2trace doesn't like offsets of 0 so we shift with a nop.
    instr_t *nop = XINST_CREATE_nop(drcontext);
    instr_t *move1 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
    instr_t *move2 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG2), opnd_create_reg(REG1));
    instr_t *move3 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
    instr_t *move4 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
    instr_t *jmp1 = XINST_CREATE_jump(drcontext, opnd_create_instr(move4));
    instr_t *jcc = XINST_CREATE_jump_cond(drcontext, DR_PRED_EQ, opnd_create_instr(jmp1));
    instr_t *store =
        XINST_CREATE_store(drcontext, OPND_CREATE_MEMPTR(REG2, 0), opnd_create_reg(REG1));
    instrlist_append(ilist, nop);
    instrlist_append(ilist, jcc);
    instrlist_append(ilist, move1);
    instrlist_append(ilist, store);
    instrlist_append(ilist, move2);
    instrlist_append(ilist, jmp1);
    instrlist_append(ilist, move3);
    instrlist_append(ilist, move4);
    size_t offs_nop = 0;
    size_t offs_jcc = offs_nop + instr_length(drcontext, nop);
    size_t offs_move1 = offs_jcc + instr_length(drcontext, jcc);
    size_t offs_store = offs_move1 + instr_length(drcontext, move1);
    size_t offs_move2 = offs_store + instr_length(drcontext, store);
    size_t offs_jmp1 = offs_move2 + instr_length(drcontext, move2);
    size_t offs_move3 = offs_jmp1 + instr_length(drcontext, jmp1);
    size_t offs_move4 = offs_move3 + instr_length(drcontext, move3);

    std::vector<offline_entry_t> raw;
    raw.push_back(make_header());
    raw.push_back(make_tid());
    raw.push_back(make_pid());
    raw.push_back(make_line_size());
    raw.push_back(make_timestamp(/*value=*/1));
    raw.push_back(make_core());
    raw.push_back(make_marker(TRACE_MARKER_TYPE_RSEQ_ENTRY, offs_move2));
    raw.push_back(make_block(offs_jcc, /*instr_count=*/1));
    // The jcc jumps to jmp1, and skips move1, store, and move2.
    raw.push_back(make_block(offs_move1, /*instr_count=*/2));
    raw.push_back(make_memref(/*addr=*/42));
    raw.push_back(make_block(offs_jmp1, /*instr_count=*/1));
    raw.push_back(make_timestamp(/*value=*/2));
    raw.push_back(make_core());
    raw.push_back(make_timestamp(/*value=*/3));
    raw.push_back(make_core());
    raw.push_back(make_block(offs_move4, /*instr_count=*/1));
    raw.push_back(make_exit());

    std::vector<uint64_t> stats;
    std::vector<trace_entry_t> entries;
    if (!run_raw2trace(drcontext, raw, ilist, entries, &stats))
        return false;
    int idx = 0;
    return (
        stats[RAW2TRACE_STAT_RSEQ_SIDE_EXIT] == 1 &&
        check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
        check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER,
                    TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RSEQ_ENTRY) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        // The jcc instr.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#ifdef X86_32
        // An extra encoding entry is needed.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#endif
        check_entry(entries, idx, TRACE_TYPE_INSTR_TAKEN_JUMP, -1, offs_jcc) &&
        // The move1, move2, and committing store should be gone.
        // We should go straight to the jmp1 instr.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#ifdef X86_32
        // An extra encoding entry is needed.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#endif
        check_entry(entries, idx, TRACE_TYPE_INSTR_DIRECT_JUMP, -1) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_move4) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
        check_entry(entries, idx, TRACE_TYPE_FOOTER, -1));
}

/* Tests a trace ending mid-rseq (i#6444).
 * If at_end is true, tests the endpoint just being reached but not pased;
 * else tests the endpoint not being reached.
 */
bool
test_midrseq_end_helper(void *drcontext, bool at_end)
{
    std::cerr << "\n===============\nTesting mid-rseq trace end\n";
    instrlist_t *ilist = instrlist_create(drcontext);
    instr_t *nop = XINST_CREATE_nop(drcontext);
    instr_t *move1 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
    instr_t *move2 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
    instr_t *jcc =
        XINST_CREATE_jump_cond(drcontext, DR_PRED_EQ, opnd_create_instr(move2));
    instr_t *store =
        XINST_CREATE_store(drcontext, OPND_CREATE_MEMPTR(REG2, 0), opnd_create_reg(REG1));
    instr_t *move3 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
    instrlist_append(ilist, nop);
    instrlist_append(ilist, move1);
    instrlist_append(ilist, jcc);
    instrlist_append(ilist, store);
    instrlist_append(ilist, move2);
    instrlist_append(ilist, move3);
    size_t offs_nop = 0;
    size_t offs_move1 = offs_nop + instr_length(drcontext, nop);
    size_t offs_jcc = offs_move1 + instr_length(drcontext, move1);
    size_t offs_store = offs_jcc + instr_length(drcontext, jcc);
    size_t offs_move2 = offs_store + instr_length(drcontext, store);
    size_t offs_move3 = offs_move2 + instr_length(drcontext, move2);

    std::vector<offline_entry_t> raw;
    raw.push_back(make_header());
    raw.push_back(make_tid());
    raw.push_back(make_pid());
    raw.push_back(make_line_size());
    raw.push_back(make_timestamp());
    raw.push_back(make_core());
    raw.push_back(
        make_marker(TRACE_MARKER_TYPE_RSEQ_ENTRY, at_end ? offs_move2 : offs_move3));
    raw.push_back(make_block(offs_move1, 2));
    raw.push_back(make_block(offs_store, 1));
    raw.push_back(make_memref(42));
    raw.push_back(make_exit());

    std::vector<uint64_t> stats;
    std::vector<trace_entry_t> entries;
    if (!run_raw2trace(drcontext, raw, ilist, entries, &stats))
        return false;
    int idx = 0;
    return (
        check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
        check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER,
                    TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RSEQ_ENTRY) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_move1) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#ifdef X86_32
        // An extra encoding entry is needed.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#endif
        check_entry(entries, idx, TRACE_TYPE_INSTR_UNTAKEN_JUMP, -1, offs_jcc) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_store) &&
        check_entry(entries, idx, TRACE_TYPE_WRITE, -1) &&
        // The trace exits before it reaches the rseq endpoint.
        check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
        check_entry(entries, idx, TRACE_TYPE_FOOTER, -1));
}

bool
test_midrseq_end(void *drcontext)
{
    return test_midrseq_end_helper(drcontext, /*at_end=*/false) &&
        test_midrseq_end_helper(drcontext, /*at_end=*/true);
}

/* Tests pre-OFFLINE_FILE_VERSION_XFER_ABS_PC (module offset) handling. */
bool
test_xfer_modoffs(void *drcontext)
{
#ifndef X64
    // Modoffs was only ever used for X64.
    return true;
#else
    std::cerr << "\n===============\nTesting legacy kernel xfer values\n";
    std::vector<test_multi_module_mapper_t::bounds_t> modules = {
        { 100, 150 },
        { 400, 450 },
    };

    kernel_interrupted_raw_pc_t interrupt;
    interrupt.pc.modidx = 1;
    interrupt.pc.modoffs = 42;

    std::vector<offline_entry_t> raw;
    // Version is < OFFLINE_FILE_VERSION_XFER_ABS_PC.
    raw.push_back(make_header(OFFLINE_FILE_VERSION_ENCODINGS));
    raw.push_back(make_tid());
    raw.push_back(make_pid());
    raw.push_back(make_line_size());
    raw.push_back(make_timestamp());
    raw.push_back(make_core());
    raw.push_back(make_marker(TRACE_MARKER_TYPE_KERNEL_EVENT, interrupt.combined_value));
    raw.push_back(make_exit());

    std::vector<trace_entry_t> entries;
    if (!run_raw2trace(drcontext, raw, nullptr, entries, /*stats=*/nullptr, 0, modules))
        return false;
    int idx = 0;
    return (
        check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
        check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER,
                    TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_KERNEL_EVENT,
                    static_cast<addr_t>(modules[interrupt.pc.modidx].start +
                                        interrupt.pc.modoffs)) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
        check_entry(entries, idx, TRACE_TYPE_FOOTER, -1));
#endif
}

/* Tests >=OFFLINE_FILE_VERSION_XFER_ABS_PC (absolute PC) handling. */
bool
test_xfer_absolute(void *drcontext)
{
    std::cerr << "\n===============\nTesting legacy kernel xfer values\n";
    std::vector<test_multi_module_mapper_t::bounds_t> modules = {
        { 100, 150 },
        { 400, 450 },
    };
    constexpr addr_t INT_PC = 442;

    std::vector<offline_entry_t> raw;
    raw.push_back(make_header(OFFLINE_FILE_VERSION_XFER_ABS_PC));
    raw.push_back(make_tid());
    raw.push_back(make_pid());
    raw.push_back(make_line_size());
    raw.push_back(make_timestamp());
    raw.push_back(make_core());
    raw.push_back(make_marker(TRACE_MARKER_TYPE_KERNEL_EVENT, INT_PC));
    raw.push_back(make_exit());

    std::vector<trace_entry_t> entries;
    if (!run_raw2trace(drcontext, raw, nullptr, entries, /*stats=*/nullptr, 0, modules))
        return false;
    int idx = 0;
    return (
        check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
        check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER,
                    TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_KERNEL_EVENT,
                    INT_PC) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
        check_entry(entries, idx, TRACE_TYPE_FOOTER, -1));
}

// Tests additional taken/untaken/indirect-target cases.
bool
test_branch_decoration(void *drcontext)
{
    std::cerr << "\n===============\nTesting branch decoration\n";
    // Simple cases and rseq side exits were already tested in existing tests.
    // We focus on signals, rseq rollbacks to branches, and terminal branches here.
    bool res = true;
    {
        // Taken branch before signal.
        instrlist_t *ilist = instrlist_create(drcontext);
        instr_t *nop1 = XINST_CREATE_nop(drcontext); // Avoid offset of 0.
        instr_t *move =
            XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
        instr_t *jcc =
            XINST_CREATE_jump_cond(drcontext, DR_PRED_EQ, opnd_create_instr(move));
        instr_t *nop2 = XINST_CREATE_nop(drcontext);
        instrlist_append(ilist, nop1);
        instrlist_append(ilist, jcc);
        instrlist_append(ilist, nop2);
        instrlist_append(ilist, move);
        size_t offs_nop1 = 0;
        size_t offs_jcc = offs_nop1 + instr_length(drcontext, nop1);
        size_t offs_nop2 = offs_jcc + instr_length(drcontext, jcc);
        size_t offs_mov = offs_nop2 + instr_length(drcontext, nop2);

        std::vector<offline_entry_t> raw;
        raw.push_back(make_header());
        raw.push_back(make_tid());
        raw.push_back(make_pid());
        raw.push_back(make_line_size());
        raw.push_back(make_block(offs_jcc, 1));
        raw.push_back(make_marker(TRACE_MARKER_TYPE_KERNEL_EVENT, offs_mov));
        raw.push_back(make_exit());

        std::vector<trace_entry_t> entries;
        if (!run_raw2trace(drcontext, raw, ilist, entries))
            return false;
        int idx = 0;
        res = res && check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
            check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
            check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER,
                        TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER,
                        TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
            check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#ifdef X86_32
            // An extra encoding entry is needed.
            check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#endif
            check_entry(entries, idx, TRACE_TYPE_INSTR_TAKEN_JUMP, -1, offs_jcc) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_KERNEL_EVENT,
                        offs_mov) &&
            check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
            check_entry(entries, idx, TRACE_TYPE_FOOTER, -1);
    }
    {
        // Untaken branch before signal.
        instrlist_t *ilist = instrlist_create(drcontext);
        instr_t *nop1 = XINST_CREATE_nop(drcontext); // Avoid offset of 0.
        instr_t *move =
            XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
        instr_t *jcc =
            XINST_CREATE_jump_cond(drcontext, DR_PRED_EQ, opnd_create_instr(move));
        instr_t *nop2 = XINST_CREATE_nop(drcontext);
        instrlist_append(ilist, nop1);
        instrlist_append(ilist, jcc);
        instrlist_append(ilist, nop2);
        instrlist_append(ilist, move);
        size_t offs_nop1 = 0;
        size_t offs_jcc = offs_nop1 + instr_length(drcontext, nop1);
        size_t offs_nop2 = offs_jcc + instr_length(drcontext, jcc);

        std::vector<offline_entry_t> raw;
        raw.push_back(make_header());
        raw.push_back(make_tid());
        raw.push_back(make_pid());
        raw.push_back(make_line_size());
        raw.push_back(make_block(offs_jcc, 1));
        raw.push_back(make_marker(TRACE_MARKER_TYPE_KERNEL_EVENT, offs_nop2));
        raw.push_back(make_exit());

        std::vector<trace_entry_t> entries;
        if (!run_raw2trace(drcontext, raw, ilist, entries))
            return false;
        int idx = 0;
        res = res && check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
            check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
            check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER,
                        TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER,
                        TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
            check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#ifdef X86_32
            // An extra encoding entry is needed.
            check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#endif
            check_entry(entries, idx, TRACE_TYPE_INSTR_UNTAKEN_JUMP, -1, offs_jcc) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_KERNEL_EVENT,
                        offs_nop2) &&
            check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
            check_entry(entries, idx, TRACE_TYPE_FOOTER, -1);
    }
    {
        // Untaken branch at and of rseq rollback.
        instrlist_t *ilist = instrlist_create(drcontext);
        instr_t *nop1 = XINST_CREATE_nop(drcontext); // Avoid offset of 0.
        instr_t *move =
            XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
        instr_t *jcc =
            XINST_CREATE_jump_cond(drcontext, DR_PRED_EQ, opnd_create_instr(move));
        instr_t *store = XINST_CREATE_store(drcontext, OPND_CREATE_MEMPTR(REG2, 0),
                                            opnd_create_reg(REG1));
        instrlist_append(ilist, nop1);
        instrlist_append(ilist, jcc);
        instrlist_append(ilist, store);
        instrlist_append(ilist, move);
        size_t offs_nop1 = 0;
        size_t offs_jcc = offs_nop1 + instr_length(drcontext, nop1);
        size_t offs_store = offs_jcc + instr_length(drcontext, jcc);
        size_t offs_mov = offs_store + instr_length(drcontext, store);

        std::vector<offline_entry_t> raw;
        raw.push_back(make_header());
        raw.push_back(make_tid());
        raw.push_back(make_pid());
        raw.push_back(make_line_size());
        raw.push_back(make_marker(TRACE_MARKER_TYPE_RSEQ_ENTRY, offs_mov));
        raw.push_back(make_block(offs_jcc, 1));
        // The end of our rseq sequence, ending in a committing store.
        raw.push_back(make_block(offs_store, 1));
        raw.push_back(make_memref(42));
        raw.push_back(make_marker(TRACE_MARKER_TYPE_RSEQ_ABORT, offs_mov));
        raw.push_back(make_marker(TRACE_MARKER_TYPE_KERNEL_EVENT, offs_mov));
        raw.push_back(make_block(offs_mov, 1));
        raw.push_back(make_exit());

        std::vector<trace_entry_t> entries;
        if (!run_raw2trace(drcontext, raw, ilist, entries))
            return false;
        int idx = 0;
        res = res && check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
            check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
            check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER,
                        TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER,
                        TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RSEQ_ENTRY) &&
            check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#ifdef X86_32
            // An extra encoding entry is needed.
            check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#endif
            check_entry(entries, idx, TRACE_TYPE_INSTR_UNTAKEN_JUMP, -1, offs_jcc) &&
            // The committing store should not be here.
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RSEQ_ABORT) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_KERNEL_EVENT,
                        offs_mov) &&
            check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
            check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_mov) &&
            check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
            check_entry(entries, idx, TRACE_TYPE_FOOTER, -1);
    }
    {
        // Taken branch at and of rseq rollback.
        instrlist_t *ilist = instrlist_create(drcontext);
        instr_t *nop1 = XINST_CREATE_nop(drcontext); // Avoid offset of 0.
        instr_t *nop2 = XINST_CREATE_nop(drcontext);
        instr_t *nop3 = XINST_CREATE_nop(drcontext);
        instr_t *move =
            XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
        instr_t *store = XINST_CREATE_store(drcontext, OPND_CREATE_MEMPTR(REG2, 0),
                                            opnd_create_reg(REG1));
        instr_t *jcc =
            XINST_CREATE_jump_cond(drcontext, DR_PRED_EQ, opnd_create_instr(store));
        instrlist_append(ilist, nop1);
        instrlist_append(ilist, jcc);
        instrlist_append(ilist, nop2);
        instrlist_append(ilist, nop3);
        instrlist_append(ilist, store);
        instrlist_append(ilist, move);
        size_t offs_nop1 = 0;
        size_t offs_jcc = offs_nop1 + instr_length(drcontext, nop1);
        size_t offs_nop2 = offs_jcc + instr_length(drcontext, jcc);
        size_t offs_nop3 = offs_nop2 + instr_length(drcontext, nop2);
        size_t offs_store = offs_nop3 + instr_length(drcontext, nop3);
        size_t offs_mov = offs_store + instr_length(drcontext, store);

        std::vector<offline_entry_t> raw;
        raw.push_back(make_header());
        raw.push_back(make_tid());
        raw.push_back(make_pid());
        raw.push_back(make_line_size());
        raw.push_back(make_marker(TRACE_MARKER_TYPE_RSEQ_ENTRY, offs_mov));
        raw.push_back(make_block(offs_jcc, 1));
        // The end of our rseq sequence, ending in a committing store.
        raw.push_back(make_block(offs_store, 1));
        raw.push_back(make_memref(42));
        raw.push_back(make_marker(TRACE_MARKER_TYPE_RSEQ_ABORT, offs_mov));
        raw.push_back(make_marker(TRACE_MARKER_TYPE_KERNEL_EVENT, offs_mov));
        raw.push_back(make_block(offs_mov, 1));
        raw.push_back(make_exit());

        std::vector<trace_entry_t> entries;
        if (!run_raw2trace(drcontext, raw, ilist, entries))
            return false;
        int idx = 0;
        res = res && check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
            check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
            check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER,
                        TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER,
                        TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RSEQ_ENTRY) &&
            check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#ifdef X86_32
            // An extra encoding entry is needed.
            check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#endif
            check_entry(entries, idx, TRACE_TYPE_INSTR_TAKEN_JUMP, -1, offs_jcc) &&
            // The committing store should not be here.
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RSEQ_ABORT) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_KERNEL_EVENT,
                        offs_mov) &&
            check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
            check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_mov) &&
            check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
            check_entry(entries, idx, TRACE_TYPE_FOOTER, -1);
    }
    {
        // Trace-final branch.
        instrlist_t *ilist = instrlist_create(drcontext);
        instr_t *nop1 = XINST_CREATE_nop(drcontext); // Avoid offset of 0.
        instr_t *nop2 = XINST_CREATE_nop(drcontext);
        instr_t *store = XINST_CREATE_store(drcontext, OPND_CREATE_MEMPTR(REG2, 0),
                                            opnd_create_reg(REG1));
        instr_t *jcc =
            XINST_CREATE_jump_cond(drcontext, DR_PRED_EQ, opnd_create_instr(store));
        instr_t *move =
            XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
        instrlist_append(ilist, nop1);
        instrlist_append(ilist, move);
        instrlist_append(ilist, jcc);
        instrlist_append(ilist, nop2);
        instrlist_append(ilist, store);
        size_t offs_nop1 = 0;
        size_t offs_mov = offs_nop1 + instr_length(drcontext, nop1);

        std::vector<offline_entry_t> raw;
        raw.push_back(make_header());
        raw.push_back(make_tid());
        raw.push_back(make_pid());
        raw.push_back(make_line_size());
        raw.push_back(make_block(offs_mov, 2));
        // The trace just ends here.
        raw.push_back(make_exit());

        std::vector<trace_entry_t> entries;
        if (!run_raw2trace(drcontext, raw, ilist, entries))
            return false;
        int idx = 0;
        res = res && check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
            check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
            check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER,
                        TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER,
                        TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
            check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
            check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_mov) &&
            // The branch and its encoding should be removed.
            check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
            check_entry(entries, idx, TRACE_TYPE_FOOTER, -1);
    }
    {
        // Window-final branch.
        instrlist_t *ilist = instrlist_create(drcontext);
        instr_t *nop1 = XINST_CREATE_nop(drcontext); // Avoid offset of 0.
        instr_t *nop2 = XINST_CREATE_nop(drcontext);
        instr_t *store = XINST_CREATE_store(drcontext, OPND_CREATE_MEMPTR(REG2, 0),
                                            opnd_create_reg(REG1));
        instr_t *jcc =
            XINST_CREATE_jump_cond(drcontext, DR_PRED_EQ, opnd_create_instr(store));
        instr_t *move =
            XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
        instrlist_append(ilist, nop1);
        instrlist_append(ilist, move);
        instrlist_append(ilist, jcc);
        instrlist_append(ilist, nop2);
        instrlist_append(ilist, store);
        size_t offs_nop1 = 0;
        size_t offs_mov = offs_nop1 + instr_length(drcontext, nop1);
        size_t offs_jcc = offs_mov + instr_length(drcontext, move);
        size_t offs_nop2 = offs_jcc + instr_length(drcontext, jcc);
        size_t offs_store = offs_nop2 + instr_length(drcontext, nop2);

        std::vector<offline_entry_t> raw;
        raw.push_back(make_header());
        raw.push_back(make_tid());
        raw.push_back(make_pid());
        raw.push_back(make_line_size());
        raw.push_back(make_block(offs_mov, 2));
        // Test a branch at the end of a window.
        raw.push_back(make_window_id(1));
        // Now repeat that branch to test encodings.
        raw.push_back(make_block(offs_mov, 2));
        raw.push_back(make_block(offs_store, 1));
        raw.push_back(make_memref(42));
        raw.push_back(make_exit());

        std::vector<trace_entry_t> entries;
        if (!run_raw2trace(drcontext, raw, ilist, entries))
            return false;
        int idx = 0;
        res = res && check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
            check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
            check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER,
                        TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER,
                        TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
            check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
            check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_mov) &&
            // The branch and its encoding should be removed.
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_WINDOW_ID) &&
            check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_mov) &&
            // The branch should have an encoding here.
            check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#ifdef X86_32
            // An extra encoding entry is needed.
            check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#endif
            check_entry(entries, idx, TRACE_TYPE_INSTR_TAKEN_JUMP, -1, offs_jcc) &&
            check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
            check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_store) &&
            check_entry(entries, idx, TRACE_TYPE_WRITE, -1) &&
            check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
            check_entry(entries, idx, TRACE_TYPE_FOOTER, -1);
    }
    {
        // Window-final two consecutive branches.
        instrlist_t *ilist = instrlist_create(drcontext);
        instr_t *nop1 = XINST_CREATE_nop(drcontext); // Avoid offset of 0.
        instr_t *nop2 = XINST_CREATE_nop(drcontext);
        instr_t *store = XINST_CREATE_store(drcontext, OPND_CREATE_MEMPTR(REG2, 0),
                                            opnd_create_reg(REG1));
        instr_t *jcc_store =
            XINST_CREATE_jump_cond(drcontext, DR_PRED_EQ, opnd_create_instr(store));
        instr_t *move =
            XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
        instr_t *jcc_move =
            XINST_CREATE_jump_cond(drcontext, DR_PRED_EQ, opnd_create_instr(move));
        instrlist_append(ilist, nop1);
        instrlist_append(ilist, move);
        instrlist_append(ilist, jcc_store);
        instrlist_append(ilist, jcc_move);
        instrlist_append(ilist, nop2);
        instrlist_append(ilist, store);
        size_t offs_nop1 = 0;
        size_t offs_mov = offs_nop1 + instr_length(drcontext, nop1);
        size_t offs_jcc_store = offs_mov + instr_length(drcontext, move);
        size_t offs_jcc_move = offs_jcc_store + instr_length(drcontext, jcc_store);
        size_t offs_nop2 = offs_jcc_move + instr_length(drcontext, jcc_move);
        size_t offs_store = offs_nop2 + instr_length(drcontext, nop2);

        std::vector<offline_entry_t> raw;
        raw.push_back(make_header());
        raw.push_back(make_tid());
        raw.push_back(make_pid());
        raw.push_back(make_line_size());
        raw.push_back(make_block(offs_mov, 2));
        raw.push_back(make_block(offs_jcc_move, 1));
        // Test two consecutive branches at the end of a window.
        raw.push_back(make_window_id(1));
        // Now repeat both branches to test encodings.
        raw.push_back(make_block(offs_mov, 2));
        raw.push_back(make_block(offs_jcc_move, 1));
        raw.push_back(make_block(offs_store, 1));
        raw.push_back(make_memref(42));
        raw.push_back(make_exit());

        std::vector<trace_entry_t> entries;
        if (!run_raw2trace(drcontext, raw, ilist, entries))
            return false;
        int idx = 0;
        res = res && check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
            check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
            check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER,
                        TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER,
                        TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
            check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
            check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_mov) &&
            // The first branch should remain and be marked untaken.
            check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#ifdef X86_32
            // An extra encoding entry is needed.
            check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#endif
            check_entry(entries, idx, TRACE_TYPE_INSTR_UNTAKEN_JUMP, -1,
                        offs_jcc_store) &&
            // The second branch and its encoding should be removed.
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_WINDOW_ID) &&
            check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_mov) &&
            // The first branch needs no encoding here.
            check_entry(entries, idx, TRACE_TYPE_INSTR_UNTAKEN_JUMP, -1,
                        offs_jcc_store) &&
            // The second branch does need an encoding.
            check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#ifdef X86_32
            // An extra encoding entry is needed.
            check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#endif
            check_entry(entries, idx, TRACE_TYPE_INSTR_UNTAKEN_JUMP, -1, offs_jcc_move) &&
            check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
            check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_store) &&
            check_entry(entries, idx, TRACE_TYPE_WRITE, -1) &&
            check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
            check_entry(entries, idx, TRACE_TYPE_FOOTER, -1);
    }
    return res;
}

bool
test_stats_timestamp_instr_count(void *drcontext)
{
    std::cerr
        << "\n===============\nTesting raw2trace stats for timestamps and instr count\n";
    // Our synthetic test first constructs a list of instructions to be encoded into
    // a buffer for decoding by raw2trace.
    instrlist_t *ilist = instrlist_create(drcontext);
    // raw2trace doesn't like offsets of 0 so we shift with a nop.
    instr_t *nop = XINST_CREATE_nop(drcontext);
    instr_t *move =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
    instr_t *jmp = XINST_CREATE_jump(drcontext, opnd_create_instr(move));
    instr_t *jcc = XINST_CREATE_jump_cond(drcontext, DR_PRED_EQ, opnd_create_instr(jmp));
    instrlist_append(ilist, nop);
    instrlist_append(ilist, jcc);
    instrlist_append(ilist, jmp);
    instrlist_append(ilist, move);
    size_t offs_nop = 0;
    size_t offs_jz = offs_nop + instr_length(drcontext, nop);
    size_t offs_jmp = offs_jz + instr_length(drcontext, jcc);
    size_t offs_mov = offs_jmp + instr_length(drcontext, jmp);

    // Now we synthesize our raw trace itself, including a valid header sequence.
    // For this test, we create a two-threaded trace because we want to verify if
    // the stats are accumulated across threads properly.
    std::vector<offline_entry_t> raw1;
    raw1.push_back(make_header());
    raw1.push_back(make_tid(1));
    raw1.push_back(make_pid());
    raw1.push_back(make_line_size());
    raw1.push_back(make_block(offs_jz, 1));
    raw1.push_back(make_timestamp(123));
    raw1.push_back(make_core());
    raw1.push_back(make_block(offs_jmp, 1));
    raw1.push_back(make_block(offs_mov, 1));
    raw1.push_back(make_timestamp(788));
    raw1.push_back(make_exit());

    std::vector<offline_entry_t> raw2;
    raw2.push_back(make_header());
    raw2.push_back(make_tid(2));
    raw2.push_back(make_pid());
    raw2.push_back(make_line_size());
    raw2.push_back(make_block(offs_jmp, 1));
    raw2.push_back(make_timestamp(124));
    raw2.push_back(make_core());
    raw2.push_back(make_timestamp(789));
    raw2.push_back(make_exit());

    // XXX: Below, we duplicate some work done by run_raw2trace. We could
    // extend run_raw2trace to work with multiple threads by accepting nested
    // vectors but maybe it's better to keep it specialized to the single
    // thread case so that the most common use remains simple.

    // We need an istream so we use istringstream.
    std::ostringstream raw_out1;
    for (const auto &entry : raw1) {
        std::string as_string(reinterpret_cast<const char *>(&entry),
                              reinterpret_cast<const char *>(&entry + 1));
        raw_out1 << as_string;
    }
    std::ostringstream raw_out2;
    for (const auto &entry : raw2) {
        std::string as_string(reinterpret_cast<const char *>(&entry),
                              reinterpret_cast<const char *>(&entry + 1));
        raw_out2 << as_string;
    }
    std::istringstream raw_in1(raw_out1.str()), raw_in2(raw_out2.str());
    std::vector<std::istream *> input;
    input.push_back(&raw_in1);
    input.push_back(&raw_in2);

    // We need an ostream to capture out.
    std::ostringstream result_stream1, result_stream2;
    std::vector<std::ostream *> output;
    output.push_back(&result_stream1);
    output.push_back(&result_stream2);

    // Run raw2trace with our subclass supplying our decodings.
    std::vector<uint64_t> stats;
    raw2trace_test_t raw2trace(input, output, *ilist, drcontext);
    std::string error = raw2trace.do_conversion();
    CHECK(error.empty(), error);
    populate_all_stats(raw2trace, &stats);
    return stats[RAW2TRACE_STAT_FINAL_TRACE_INSTRUCTION_COUNT] == 4 &&
        stats[RAW2TRACE_STAT_EARLIEST_TRACE_TIMESTAMP] == 123 &&
        stats[RAW2TRACE_STAT_LATEST_TRACE_TIMESTAMP] == 789;
}

bool
test_is_maybe_blocking_syscall(void *drcontext)
{
    std::cerr
        << "\n===============\nTesting raw2trace maybe blocking syscall function.\n";
#ifdef LINUX
#    ifdef X86
#        ifdef X64
    const uintptr_t syscall_futex = 202;
    const uintptr_t syscall_sendmsg = 46;
    const uintptr_t syscall_write = 1;
#        else
    const uintptr_t syscall_futex = 240;
    const uintptr_t syscall_sendmsg = 370;
    const uintptr_t syscall_write = 4;
#        endif
#    elif defined(ARM)
    const uintptr_t syscall_futex = 240;
    const uintptr_t syscall_sendmsg = 296;
    const uintptr_t syscall_write = 4;
#    elif defined(AARCH64) || defined(RISCV64)
    const uintptr_t syscall_futex = 98;
    const uintptr_t syscall_sendmsg = 211;
    const uintptr_t syscall_write = 64;
#    else
#        error Unsupported architecture.
#    endif
    std::vector<std::istream *> input;
    std::vector<std::ostream *> output;
    const std::vector<test_multi_module_mapper_t::bounds_t> modules;

    raw2trace_test_t raw2trace(input, output, modules, drcontext);

    for (const uintptr_t &syscall : { syscall_futex, syscall_sendmsg, syscall_write }) {
        if (!raw2trace.is_maybe_blocking_syscall(syscall)) {
            std::cerr << "Syscall " << syscall
                      << " should be marked as maybe blocking.\n";
            return false;
        }
    }
    return true;
#endif
    return true;
}

bool
test_ifiltered(void *drcontext)
{
#if defined(X86) || defined(ARM)
    std::cerr << "\n===============\nTesting ifiltered trace\n";
    // Our synthetic test first constructs a list of instructions to be encoded into
    // a buffer for decoding by raw2trace.
    instrlist_t *ilist = instrlist_create(drcontext);
    // raw2trace doesn't like offsets of 0 so we shift with a nop.
    instr_t *nop = XINST_CREATE_nop(drcontext);
    instr_t *move1 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
    instr_t *move2 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
    instr_t *jcc =
        XINST_CREATE_jump_cond(drcontext, DR_PRED_EQ, opnd_create_instr(move1));
    // Control flow in the test assumes that memaddr stores address to jcc.
    instr_t *jmp =
        XINST_CREATE_jump_mem(drcontext, opnd_create_mem_instr(jcc, 0, OPSZ_PTR));
    instr_t *move3 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
    instrlist_append(ilist, nop);
    instrlist_append(ilist, move1);
    instrlist_append(ilist, jmp);
    instrlist_append(ilist, jcc);
    instrlist_append(ilist, move2);
    instrlist_append(ilist, move3);
    size_t offs_nop = 0;
    size_t offs_move1 = offs_nop + instr_length(drcontext, nop);
    size_t offs_jmp = offs_move1 + instr_length(drcontext, move1);
    int jmp_length = instr_length(drcontext, jmp);
    size_t offs_jcc = offs_jmp + jmp_length;
    size_t offs_move2 = offs_jcc + instr_length(drcontext, jcc);
    size_t offs_move3 = offs_move2 + instr_length(drcontext, move2);

    // Now we synthesize our raw trace itself, including a valid header sequence.
    std::vector<offline_entry_t> raw;
    raw.push_back(make_header(OFFLINE_FILE_VERSION, OFFLINE_FILE_TYPE_IFILTERED));
    raw.push_back(make_tid());
    raw.push_back(make_pid());
    raw.push_back(make_line_size());
    // First instance of the jmp instr is filtered out but its memref is not filtered
    // out (indicated by the zero sized block), so no encoding will be emitted and
    // it will not count towards the chunk instr count. But this will still be
    // accumulated as a delayed branch.
    raw.push_back(make_block(offs_jmp, 0));
    raw.push_back(make_memref(42));
    // Second accumulated delayed branch.
    raw.push_back(make_block(offs_jcc, 1));
    // At this point, the jmp and jcc are accumulated as delayed branches.
    // When writing the delayed branches, we want to make sure we correctly track
    // the index into decode_pcs. If we don't increment the index at ifiltered
    // instrs, the decode pc of jmp will be accidentally used when recording the
    // encoding emitted for jcc. This will cause the jmp encoding to not be emitted
    // in the next entry because raw2trace incorrectly tracked that it had
    // already emitted it.
    raw.push_back(make_block(offs_move1, 1));
    // Second instance of the jmp instr is not filtered out. Its encoding must be
    // emitted by raw2trace, or else the reader (in memref_counter_t) will
    // complain about a missing encoding.
    raw.push_back(make_block(offs_jmp, 1));
    // The memref is also not filtered out. We have a separate pc entry with
    // zero instr count just before the memref.
    raw.push_back(make_block(offs_jmp, 0));
    raw.push_back(make_memref(42));
    raw.push_back(make_block(offs_jcc, 1));
    raw.push_back(make_block(offs_move2, 1));
    // End of first chunk.
    raw.push_back(make_block(offs_move3, 1));
    raw.push_back(make_exit());

    static const int CHUNK_INSTR_COUNT = 5;
    std::vector<trace_entry_t> entries;
    if (!run_raw2trace(drcontext, raw, ilist, entries, nullptr, CHUNK_INSTR_COUNT))
        return false;
    int idx = 0;
    return (
        check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
        check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER,
                    TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
        // jmp
        // No encoding for the i-filtered instr with 0-instr count.
        check_entry(entries, idx, TRACE_TYPE_INSTR_INDIRECT_JUMP, 0) &&
        check_entry(entries, idx, TRACE_TYPE_READ, -1) &&
        // jcc
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#    ifdef X86_32
        // An extra encoding entry is needed.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#    endif
        // Since we cannot infer branch targets accurately for i-filtered traces, this
        // has the generic conditional jump type (instead of the more specific
        // TRACE_TYPE_INSTR_TAKEN_JUMP type).
        check_entry(entries, idx, TRACE_TYPE_INSTR_CONDITIONAL_JUMP, -1) &&
        // move1
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1) &&
        // jmp
        // This has an encoding because the previous dynamic instance was actually
        // i-filtered.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#    ifdef X86_32
        // An extra encoding entry is needed.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
#    endif
        // In filtered traces, we have one pc entry for the instr itself (if the
        // instruction is not i-filtered out) which has the instr length, and another
        // zero-length pc entry before each of the instr's memrefs (if the memref
        // is not d-filtered out).
        check_entry(entries, idx, TRACE_TYPE_INSTR_INDIRECT_JUMP, jmp_length) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR_INDIRECT_JUMP, 0) &&
        check_entry(entries, idx, TRACE_TYPE_READ, -1) &&
        // jcc. No encoding because it has already been emitted above.
        // Since we cannot infer branch targets accurately for i-filtered traces, this
        // has the generic conditional jump type (instead of the more specific
        // TRACE_TYPE_INSTR_UNTAKEN_JUMP type).
        check_entry(entries, idx, TRACE_TYPE_INSTR_CONDITIONAL_JUMP, -1) &&
        // move2
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1) &&
        // Chunk ends since we've seen exactly 5 instrs.
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_FOOTER) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RECORD_ORDINAL) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        // move3
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
        check_entry(entries, idx, TRACE_TYPE_FOOTER, -1));
#else
    // This test requires a CTI (so that it gets accumulated as a delayed branch) that
    // also reads from memory (so that it's possible to have a case with a zero-sized PC
    // entry in the raw trace). AArch64 does not have such an instr.
    return true;
#endif
}

/* Tests asynchronous signal handling (i#7050). */
bool
test_asynchronous_signal(void *drcontext)
{
    bool res = true;
    {
        std::cerr << "\n===============\nTesting instr removal by async signal\n";
        instrlist_t *ilist = instrlist_create(drcontext);
        // raw2trace doesn't like offsets of 0 so we shift with a nop.
        instr_t *nop = XINST_CREATE_nop(drcontext);
        instr_t *move1 =
            XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
        instr_t *move2 =
            XINST_CREATE_move(drcontext, opnd_create_reg(REG2), opnd_create_reg(REG1));
        instrlist_append(ilist, nop);
        instrlist_append(ilist, move1);
        instrlist_append(ilist, move2);
        size_t offs_nop = 0;
        size_t offs_move1 = offs_nop + instr_length(drcontext, nop);

        std::vector<offline_entry_t> raw;
        raw.push_back(make_header());
        raw.push_back(make_tid());
        raw.push_back(make_pid());
        raw.push_back(make_line_size());
        raw.push_back(make_timestamp());
        raw.push_back(make_core());
        raw.push_back(make_block(offs_move1, 2));
        raw.push_back(make_marker(TRACE_MARKER_TYPE_KERNEL_EVENT, offs_move1));
        raw.push_back(make_exit());

        std::vector<uint64_t> stats;
        std::vector<trace_entry_t> entries;
        if (!run_raw2trace(drcontext, raw, ilist, entries, &stats))
            return false;
        int idx = 0;
        res = check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
            check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
            check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER,
                        TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER,
                        TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
            // The move1 instruction is removed because of the asynchronous signal.
            check_entry(entries, idx, TRACE_TYPE_MARKER,
                        TRACE_MARKER_TYPE_UNCOMPLETED_INSTRUCTION) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_KERNEL_EVENT,
                        offs_move1) &&
            check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
            check_entry(entries, idx, TRACE_TYPE_FOOTER, -1);
    }
    {
        std::cerr
            << "\n===============\nTesting instr and memref removal by async signal\n";
        instrlist_t *ilist = instrlist_create(drcontext);
        // raw2trace doesn't like offsets of 0 so we shift with a nop.
        instr_t *nop = XINST_CREATE_nop(drcontext);
        instr_t *load = XINST_CREATE_load(drcontext, opnd_create_reg(REG1),
                                          OPND_CREATE_MEMPTR(REG2, 0));
        instr_t *store = XINST_CREATE_store(drcontext, OPND_CREATE_MEMPTR(REG2, 0),
                                            opnd_create_reg(REG1));
        instr_t *move =
            XINST_CREATE_move(drcontext, opnd_create_reg(REG2), opnd_create_reg(REG1));
        instrlist_append(ilist, nop);
        instrlist_append(ilist, load);
        instrlist_append(ilist, store);
        instrlist_append(ilist, move);
        size_t offs_nop = 0;
        size_t offs_load = offs_nop + instr_length(drcontext, nop);
        size_t offs_store = offs_load + instr_length(drcontext, load);

        std::vector<offline_entry_t> raw;
        raw.push_back(make_header());
        raw.push_back(make_tid());
        raw.push_back(make_pid());
        raw.push_back(make_line_size());
        raw.push_back(make_timestamp());
        raw.push_back(make_core());
        raw.push_back(make_block(offs_load, 3));
        raw.push_back(make_memref(42));
        raw.push_back(make_marker(TRACE_MARKER_TYPE_KERNEL_EVENT, offs_store));
        raw.push_back(make_exit());

        std::vector<uint64_t> stats;
        std::vector<trace_entry_t> entries;
        if (!run_raw2trace(drcontext, raw, ilist, entries, &stats))
            return false;
        int idx = 0;
        res &=
            (check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
             check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
             check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
             check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
             check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
             check_entry(entries, idx, TRACE_TYPE_MARKER,
                         TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
             check_entry(entries, idx, TRACE_TYPE_MARKER,
                         TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
             check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP) &&
             check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
             // The load instruction.
             check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
             check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_load) &&
             check_entry(entries, idx, TRACE_TYPE_READ, -1) &&
             // The store instruction and the memref are removed.
             check_entry(entries, idx, TRACE_TYPE_MARKER,
                         TRACE_MARKER_TYPE_UNCOMPLETED_INSTRUCTION) &&
             check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_KERNEL_EVENT,
                         offs_store) &&
             check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
             check_entry(entries, idx, TRACE_TYPE_FOOTER, -1));
    }
#ifdef X86
    {
        std::cerr << "\n===============\nTesting rep string removal by async signal\n";
        // (test_repstr_firstlast has rep string tests w/o signals.)
        instrlist_t *ilist = instrlist_create(drcontext);
        // raw2trace doesn't like offsets of 0 so we shift with a nop.
        instr_t *nop = XINST_CREATE_nop(drcontext);
        instr_t *rep_stos = INSTR_CREATE_rep_stos_4(drcontext);
        instr_t *move =
            XINST_CREATE_move(drcontext, opnd_create_reg(REG2), opnd_create_reg(REG1));
        instrlist_append(ilist, nop);
        instrlist_append(ilist, rep_stos);
        instrlist_append(ilist, move);
        size_t offs_nop = 0;
        size_t offs_rep_stos = offs_nop + instr_length(drcontext, nop);

        std::vector<offline_entry_t> raw;
        raw.push_back(make_header());
        raw.push_back(make_tid());
        raw.push_back(make_pid());
        raw.push_back(make_line_size());
        raw.push_back(make_timestamp());
        raw.push_back(make_core());
        raw.push_back(make_block(offs_rep_stos, 1));
        raw.push_back(make_memref(42));
        // A zero-iter loop interrupted by a kernel event is considered to have not
        // started.
        raw.push_back(make_memref(42));
        raw.push_back(make_marker(TRACE_MARKER_TYPE_KERNEL_EVENT, offs_rep_stos));
        raw.push_back(make_exit());

        std::vector<uint64_t> stats;
        std::vector<trace_entry_t> entries;
        if (!run_raw2trace(drcontext, raw, ilist, entries, &stats))
            return false;
        int idx = 0;
        res &= check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
            check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
            check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER,
                        TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER,
                        TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
            // We expect an uncompleted marker for the removed instruction.
            check_entry(entries, idx, TRACE_TYPE_MARKER,
                        TRACE_MARKER_TYPE_UNCOMPLETED_INSTRUCTION) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_KERNEL_EVENT,
                        offs_rep_stos) &&
            check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
            check_entry(entries, idx, TRACE_TYPE_FOOTER, -1);
    }
    {
        std::cerr
            << "\n===============\nTesting legacy rep string removal by async signal\n";
        instrlist_t *ilist = instrlist_create(drcontext);
        // raw2trace doesn't like offsets of 0 so we shift with a nop.
        instr_t *nop = XINST_CREATE_nop(drcontext);
        instr_t *rep_stos = INSTR_CREATE_rep_stos_4(drcontext);
        instr_t *move =
            XINST_CREATE_move(drcontext, opnd_create_reg(REG2), opnd_create_reg(REG1));
        instrlist_append(ilist, nop);
        instrlist_append(ilist, rep_stos);
        instrlist_append(ilist, move);
        size_t offs_nop = 0;
        size_t offs_rep_stos = offs_nop + instr_length(drcontext, nop);

        std::vector<offline_entry_t> raw;
        // Set a version without the repstr first-last scheme.
        raw.push_back(make_header(OFFLINE_FILE_VERSION_REPSTR_LOOP - 1));
        raw.push_back(make_tid());
        raw.push_back(make_pid());
        raw.push_back(make_line_size());
        raw.push_back(make_timestamp());
        raw.push_back(make_core());
        raw.push_back(make_block(offs_rep_stos, 1));
        raw.push_back(make_memref(42));
        raw.push_back(make_block(offs_rep_stos, 1));
        raw.push_back(make_memref(46));
        raw.push_back(make_block(offs_rep_stos, 1));
        raw.push_back(make_memref(50));
        raw.push_back(make_marker(TRACE_MARKER_TYPE_KERNEL_EVENT, offs_rep_stos));
        raw.push_back(make_exit());

        std::vector<uint64_t> stats;
        std::vector<trace_entry_t> entries;
        if (!run_raw2trace(drcontext, raw, ilist, entries, &stats))
            return false;
        int idx = 0;
        res &= check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
            check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
            check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER,
                        TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER,
                        TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
            // The rep_stos instruction.
            check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
            check_entry(entries, idx, TRACE_TYPE_INSTR_REPEATED, -1, offs_rep_stos) &&
            check_entry(entries, idx, TRACE_TYPE_WRITE, -1) &&
            check_entry(entries, idx, TRACE_TYPE_WRITE, -1) &&
            // The last rep_stos instruction and the write record are removed because of
            // the asynchronous signal.
            // Actually, because of the expanded loop having the same PC for
            // each iteration, we can't be sure which iteration faulted:
            // but we are moving to never expanding string loops.
            check_entry(entries, idx, TRACE_TYPE_MARKER,
                        TRACE_MARKER_TYPE_UNCOMPLETED_INSTRUCTION) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_KERNEL_EVENT,
                        offs_rep_stos) &&
            check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
            check_entry(entries, idx, TRACE_TYPE_FOOTER, -1);
    }
#endif
    return res;
}

bool
test_syscall_injection(void *drcontext)
{
    std::cerr << "\n===============\nTesting syscall injection\n";
    // Our synthetic test first constructs a list of instructions to be encoded into
    // a buffer for decoding by raw2trace.
    instrlist_t *ilist = instrlist_create(drcontext);
    // raw2trace doesn't like offsets of 0 so we shift with a nop.
    instr_t *nop = XINST_CREATE_nop(drcontext);
    instr_t *move1 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
    // XXX: Adding an XINST_CREATE_syscall macro will simplify this but there are
    // complexities (xref create_syscall_instr()).
#ifdef X86
    instr_t *sys = INSTR_CREATE_syscall(drcontext);
#elif defined(AARCHXX)
    instr_t *sys = INSTR_CREATE_svc(drcontext, opnd_create_immed_int((sbyte)0x0, OPSZ_1));
#elif defined(RISCV64)
    instr_t *sys = INSTR_CREATE_ecall(drcontext);
#else
#    error Unsupported architecture.
#endif
#ifdef X86_32
    unsigned short expected_syscall_instr_type = TRACE_TYPE_INSTR_SYSENTER;
#else
    unsigned short expected_syscall_instr_type = TRACE_TYPE_INSTR;
#endif

    instr_t *move2 =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG2), opnd_create_reg(REG1));
    instrlist_append(ilist, nop);
    instrlist_append(ilist, move1);
    instrlist_append(ilist, sys);
    instrlist_append(ilist, move2);
    size_t offs_nop = 0;
    size_t offs_move1 = offs_nop + instr_length(drcontext, nop);
    size_t offs_sys = offs_move1 + instr_length(drcontext, move1);
    size_t offs_move2 = offs_sys + instr_length(drcontext, sys);

    // Syscall traces may be injected at different points in the trace:
    // A) for syscalls whose args and retval are traced with -record_syscall, the
    //    trace is injected before the func_id-func_retval markers.
    // B) for syscalls that are interrupted by a signal and do not have a post-
    //    syscall event, the trace is injected just before the kernel_event marker,
    //    which is also after the func_id-func_arg markers (if any).
    // C) for syscalls that are not traced with -record_syscall and are not
    //    interrupted by a signal, the trace is injected just before the timestamp
    //    marker after the syscall marker, which is also after the syscall and
    //    maybe_blocking_syscall marker if any.
    // D) for sigreturn, we inject just before the kernel_xfer marker (which is
    //    before the post-syscall timestamp marker).
    // E) if we reach the thread_exit with a pending injection, we inject the trace
    //    before the thread_exit.
    //
    // We test each of the above cases below.

    // Now we synthesize our raw trace itself, including a valid header sequence.
    static constexpr int SYSCALL_NUM = 42; // Doesn't really matter.
    static constexpr int FUNC_ID_SYSCALL =
        static_cast<int>(func_trace_t::TRACE_FUNC_ID_SYSCALL_BASE) + SYSCALL_NUM;
    std::vector<offline_entry_t> raw;
    raw.push_back(make_header());
    raw.push_back(make_tid());
    raw.push_back(make_pid());
    raw.push_back(make_line_size());
    raw.push_back(make_timestamp(1));
    raw.push_back(make_core());
    raw.push_back(make_block(offs_move1, 1));

    // ---------- Type (A) ----------
    raw.push_back(make_timestamp(2));
    raw.push_back(make_core());
    raw.push_back(make_block(offs_sys, 1));
    // Entries added by pre-syscall event.
    raw.push_back(make_timestamp(3));
    raw.push_back(make_core());
    raw.push_back(make_marker(TRACE_MARKER_TYPE_SYSCALL, SYSCALL_NUM));
    raw.push_back(make_marker(TRACE_MARKER_TYPE_FUNC_ID, FUNC_ID_SYSCALL));
    raw.push_back(make_marker(TRACE_MARKER_TYPE_FUNC_ARG, 1));
    // Entries added by post-syscall event.
    raw.push_back(make_marker(TRACE_MARKER_TYPE_FUNC_ID, FUNC_ID_SYSCALL));
    raw.push_back(make_marker(TRACE_MARKER_TYPE_FUNC_RETVAL, 1));
    raw.push_back(make_marker(TRACE_MARKER_TYPE_SYSCALL_FAILED, 0));
    raw.push_back(make_timestamp(4));
    raw.push_back(make_core());
    // Trace continues after syscall.
    raw.push_back(make_block(offs_move2, 1));

    // ---------- Type (B) ----------
    raw.push_back(make_timestamp(5));
    raw.push_back(make_core());
    raw.push_back(make_block(offs_sys, 1));
    // Entries added by pre-syscall event.
    raw.push_back(make_timestamp(6));
    raw.push_back(make_core());
    raw.push_back(make_marker(TRACE_MARKER_TYPE_SYSCALL, SYSCALL_NUM));
    raw.push_back(make_marker(TRACE_MARKER_TYPE_FUNC_ID, FUNC_ID_SYSCALL));
    raw.push_back(make_marker(TRACE_MARKER_TYPE_FUNC_ARG, 1));
    // Syscall interrupted by signal.
    raw.push_back(make_marker(TRACE_MARKER_TYPE_KERNEL_EVENT, offs_sys));
    raw.push_back(make_timestamp(7));
    raw.push_back(make_core());
    raw.push_back(make_block(offs_move2, 1));
    raw.push_back(make_marker(TRACE_MARKER_TYPE_KERNEL_XFER, offs_sys));

    // ---------- Type (C) ----------
    raw.push_back(make_timestamp(8));
    raw.push_back(make_core());
    raw.push_back(make_block(offs_sys, 1));
    // Entries added by pre-syscall event.
    raw.push_back(make_timestamp(9));
    raw.push_back(make_core());
    raw.push_back(make_marker(TRACE_MARKER_TYPE_SYSCALL, SYSCALL_NUM));
    // Entries added by post-syscall event.
    raw.push_back(make_timestamp(10));
    raw.push_back(make_core());
    // Trace continues after syscall.
    raw.push_back(make_block(offs_move2, 1));

    // ---------- Type (D) ----------
    raw.push_back(make_timestamp(11));
    raw.push_back(make_core());
    raw.push_back(make_block(offs_sys, 1));
    // Entries added by pre-syscall event.
    raw.push_back(make_timestamp(12));
    raw.push_back(make_core());
    raw.push_back(make_marker(TRACE_MARKER_TYPE_SYSCALL, SYSCALL_NUM));
    raw.push_back(make_marker(TRACE_MARKER_TYPE_FUNC_ID, FUNC_ID_SYSCALL));
    raw.push_back(make_marker(TRACE_MARKER_TYPE_FUNC_ARG, 1));
    raw.push_back(make_marker(TRACE_MARKER_TYPE_KERNEL_XFER, offs_sys));
    raw.push_back(make_timestamp(13));
    raw.push_back(make_core());
    // Trace continues after syscall.
    raw.push_back(make_block(offs_move2, 1));

    // ---------- Type (E) ----------
    raw.push_back(make_timestamp(14));
    raw.push_back(make_core());
    raw.push_back(make_block(offs_sys, 1));
    // Entries added by pre-syscall event.
    raw.push_back(make_timestamp(15));
    raw.push_back(make_core());
    raw.push_back(make_marker(TRACE_MARKER_TYPE_SYSCALL, SYSCALL_NUM));
    // No post-syscall.
    raw.push_back(make_exit());

    static constexpr memref_tid_t TID_IN_SYSCALL = 1;
    static constexpr addr_t SYSCALL_PC_START = 0xfeed101;
    static constexpr addr_t ENCODING_SIZE = 1;
    static constexpr addr_t ENCODING_IGNORE = 0xfe;
    std::vector<trace_entry_t> syscall_sequence = {
        /* clang-format off */
        // Test multi-version: start with an old version.
        test_util::make_header(TRACE_ENTRY_VERSION-1),
        test_util::make_thread(TID_IN_SYSCALL),
        test_util::make_pid(TID_IN_SYSCALL),
        test_util::make_version(TRACE_ENTRY_VERSION-1),
        test_util::make_timestamp(0),
        test_util::make_marker(TRACE_MARKER_TYPE_SYSCALL_TRACE_START, SYSCALL_NUM),
        test_util::make_encoding(ENCODING_SIZE, ENCODING_IGNORE),
        test_util::make_instr(SYSCALL_PC_START),
        test_util::make_marker(TRACE_MARKER_TYPE_BRANCH_TARGET, 0),
        test_util::make_encoding(ENCODING_SIZE, ENCODING_IGNORE),
        test_util::make_instr(SYSCALL_PC_START + 1, TRACE_TYPE_INSTR_INDIRECT_JUMP),
        test_util::make_marker(TRACE_MARKER_TYPE_SYSCALL_TRACE_END, SYSCALL_NUM),
        test_util::make_exit(TID_IN_SYSCALL),
        // Our version.
        test_util::make_header(TRACE_ENTRY_VERSION),
        test_util::make_thread(TID_IN_SYSCALL),
        test_util::make_pid(TID_IN_SYSCALL),
        test_util::make_version(TRACE_ENTRY_VERSION),
        test_util::make_timestamp(0),
        test_util::make_marker(TRACE_MARKER_TYPE_SYSCALL_TRACE_START, SYSCALL_NUM),
        test_util::make_encoding(ENCODING_SIZE, ENCODING_IGNORE),
        test_util::make_instr(SYSCALL_PC_START),
        // The actual branch_target marker value is set during injection; verified
        // below.
        test_util::make_marker(TRACE_MARKER_TYPE_BRANCH_TARGET, 0),
        test_util::make_encoding(ENCODING_SIZE, ENCODING_IGNORE),
        test_util::make_instr(SYSCALL_PC_START + 1, TRACE_TYPE_INSTR_INDIRECT_JUMP),
        test_util::make_marker(TRACE_MARKER_TYPE_SYSCALL_TRACE_END, SYSCALL_NUM),
        test_util::make_exit(TID_IN_SYSCALL)
        /* clang-format on */
    };
    auto syscall_tmpl = std::unique_ptr<record_reader_t>(
        new test_util::mock_record_reader_t(syscall_sequence));
    std::vector<uint64_t> stats;
    std::vector<trace_entry_t> entries;
    if (!run_raw2trace(drcontext, raw, ilist, entries, &stats, /*chunk_instr_count=*/0,
                       /*modules=*/ {}, std::move(syscall_tmpl)))
        return false;
    int idx = 0;
    return (
        stats[RAW2TRACE_STAT_SYSCALL_TRACES_INJECTED] == 5 &&
        stats[RAW2TRACE_STAT_KERNEL_INSTR_COUNT] == 10 &&
        check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
        check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER,
                    TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, 1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        // The move1 instr.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_move1) &&
        // ---------- Type (A) ----------
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, 2) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        // The sys instr.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, expected_syscall_instr_type, -1, offs_sys) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, 3) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_SYSCALL,
                    SYSCALL_NUM) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_ID,
                    FUNC_ID_SYSCALL) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_ARG, 1) &&
        // Injected syscall trace.
        check_entry(entries, idx, TRACE_TYPE_MARKER,
                    TRACE_MARKER_TYPE_SYSCALL_TRACE_START, SYSCALL_NUM) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, SYSCALL_PC_START) &&
        // Indirect branch at the end of the injected syscall trace that should point to
        // the move2 instr.
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_BRANCH_TARGET,
                    offs_move2) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR_INDIRECT_JUMP, -1,
                    SYSCALL_PC_START + 1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_SYSCALL_TRACE_END,
                    SYSCALL_NUM) &&
        // Injected syscall trace -- done.
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_ID,
                    FUNC_ID_SYSCALL) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_RETVAL, 1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_SYSCALL_FAILED,
                    0) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, 4) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        // The move2 instr.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_move2) &&

        // ---------- Type (B) ----------
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, 5) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        // The sys instr.
        check_entry(entries, idx, expected_syscall_instr_type, -1, offs_sys) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, 6) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_SYSCALL,
                    SYSCALL_NUM) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_ID,
                    FUNC_ID_SYSCALL) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_ARG, 1) &&
        // Injected syscall trace.
        check_entry(entries, idx, TRACE_TYPE_MARKER,
                    TRACE_MARKER_TYPE_SYSCALL_TRACE_START, SYSCALL_NUM) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, SYSCALL_PC_START) &&
        // Indirect branch at the end of the injected syscall trace that should point to
        // the move2 instr.
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_BRANCH_TARGET,
                    offs_move2) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR_INDIRECT_JUMP, -1,
                    SYSCALL_PC_START + 1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_SYSCALL_TRACE_END,
                    SYSCALL_NUM) &&
        // Injected syscall trace -- done.
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_KERNEL_EVENT,
                    offs_sys) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, 7) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        // The move2 instr.
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_move2) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_KERNEL_XFER,
                    offs_sys) &&

        // ---------- Type (C) ----------
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, 8) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        // The sys instr.
        check_entry(entries, idx, expected_syscall_instr_type, -1, offs_sys) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, 9) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_SYSCALL,
                    SYSCALL_NUM) &&
        // Injected syscall trace.
        check_entry(entries, idx, TRACE_TYPE_MARKER,
                    TRACE_MARKER_TYPE_SYSCALL_TRACE_START, SYSCALL_NUM) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, SYSCALL_PC_START) &&
        // Indirect branch at the end of the injected syscall trace that should point to
        // the move2 instr.
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_BRANCH_TARGET,
                    offs_move2) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR_INDIRECT_JUMP, -1,
                    SYSCALL_PC_START + 1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_SYSCALL_TRACE_END,
                    SYSCALL_NUM) &&
        // Injected syscall trace -- done.
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, 10) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        // The move2 instr.
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_move2) &&

        // ---------- Type (D) ----------
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, 11) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        // The sys instr.
        check_entry(entries, idx, expected_syscall_instr_type, -1, offs_sys) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, 12) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_SYSCALL,
                    SYSCALL_NUM) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_ID,
                    FUNC_ID_SYSCALL) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FUNC_ARG, 1) &&
        // Injected syscall trace.
        check_entry(entries, idx, TRACE_TYPE_MARKER,
                    TRACE_MARKER_TYPE_SYSCALL_TRACE_START, SYSCALL_NUM) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, SYSCALL_PC_START) &&
        // Indirect branch at the end of the injected syscall trace that should point to
        // the move2 instr.
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_BRANCH_TARGET,
                    offs_move2) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR_INDIRECT_JUMP, -1,
                    SYSCALL_PC_START + 1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_SYSCALL_TRACE_END,
                    SYSCALL_NUM) &&
        // Injected syscall trace -- done.
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_KERNEL_XFER,
                    offs_sys) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, 13) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        // The move2 instr.
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_move2) &&

        // ---------- Type (E) ----------
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, 14) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        // The sys instr.
        check_entry(entries, idx, expected_syscall_instr_type, -1, offs_sys) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP, 15) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_SYSCALL,
                    SYSCALL_NUM) &&
        // Injected syscall trace.
        check_entry(entries, idx, TRACE_TYPE_MARKER,
                    TRACE_MARKER_TYPE_SYSCALL_TRACE_START, SYSCALL_NUM) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, SYSCALL_PC_START) &&
        // Indirect branch at the end of the injected syscall trace that should point to
        // the move2 instr.
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_BRANCH_TARGET,
                    offs_move2) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR_INDIRECT_JUMP, -1,
                    SYSCALL_PC_START + 1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_SYSCALL_TRACE_END,
                    SYSCALL_NUM) &&
        // Injected syscall trace -- done.
        check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
        check_entry(entries, idx, TRACE_TYPE_FOOTER, -1));
}
bool
test_negative_timestamps(void *drcontext)
{
    std::cerr << "\n===============\nTesting negative timestamps\n";
    {
        // Test timestamp handling thresholds.
        instrlist_t *ilist = instrlist_create(drcontext);
        constexpr uint64_t TIME_A = 100;
        constexpr uint64_t TIME_B = 110;
        constexpr uint64_t TIME_C = 99; // Negative but beyond threshold.
        constexpr uint64_t TIME_D = 111;
        constexpr uint64_t TIME_E = 101; // Negative and under threshold.

        std::vector<offline_entry_t> raw;
        raw.push_back(make_header());
        raw.push_back(make_tid());
        raw.push_back(make_pid());
        raw.push_back(make_line_size());
        raw.push_back(make_timestamp(TIME_A));
        raw.push_back(make_timestamp(TIME_B));
        raw.push_back(make_timestamp(TIME_C));
        raw.push_back(make_timestamp(TIME_D));
        raw.push_back(make_timestamp(TIME_E));
        raw.push_back(make_exit());

        std::vector<uint64_t> stats;
        std::vector<trace_entry_t> entries;
        if (!run_raw2trace(drcontext, raw, ilist, entries, &stats))
            return false;
        int idx = 0;
        if (!(stats[RAW2TRACE_STAT_NEGATIVE_TIMES_CORRECTED] == 1 &&
              check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
              check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
              check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER,
                          TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER,
                          TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                          TIME_A) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                          TIME_B) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                          // Remains negative.
                          TIME_C) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                          TIME_D) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                          // Corrected.
                          TIME_D) &&
              check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
              check_entry(entries, idx, TRACE_TYPE_FOOTER, -1)))
            return false;
    }
    {
        // Test timestamp handling with blocks of instrs.
        instrlist_t *ilist = instrlist_create(drcontext);
        instr_t *nop = XINST_CREATE_nop(drcontext);
        instr_t *move =
            XINST_CREATE_move(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
        instrlist_append(ilist, nop);
        instrlist_append(ilist, move);
        size_t offs_nop = 0;
        size_t offs_move = offs_nop + instr_length(drcontext, nop);

        constexpr uint64_t TIME_A = 100;
        constexpr uint64_t TIME_B = 110;
        constexpr uint64_t TIME_C = 109; // Negative, under threshold.
        constexpr uint64_t TIME_D = 111;

        std::vector<offline_entry_t> raw;
        raw.push_back(make_header());
        raw.push_back(make_tid());
        raw.push_back(make_pid());
        raw.push_back(make_line_size());
        raw.push_back(make_timestamp(TIME_A));
        raw.push_back(make_core());
        raw.push_back(make_block(offs_move, /*instr_count=*/1));
        raw.push_back(make_timestamp(TIME_B));
        raw.push_back(make_core());
        raw.push_back(make_block(offs_move, /*instr_count=*/1));
        raw.push_back(make_timestamp(TIME_C));
        raw.push_back(make_core());
        raw.push_back(make_timestamp(TIME_D));
        raw.push_back(make_core());
        raw.push_back(make_exit());

        std::vector<uint64_t> stats;
        std::vector<trace_entry_t> entries;
        if (!run_raw2trace(drcontext, raw, ilist, entries, &stats))
            return false;
        int idx = 0;
        return (
            stats[RAW2TRACE_STAT_NEGATIVE_TIMES_CORRECTED] == 1 &&
            check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
            check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
            check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER,
                        TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER,
                        TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                        TIME_A) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
            check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
            check_entry(entries, idx, TRACE_TYPE_INSTR, -1) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                        TIME_B) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
            check_entry(entries, idx, TRACE_TYPE_INSTR, -1) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                        // Ensure corrected from C to B:
                        TIME_B) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                        TIME_D) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
            check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
            check_entry(entries, idx, TRACE_TYPE_FOOTER, -1));
    }
}

bool
test_top_byte_ignore(void *drcontext)
{
#ifndef X64
    return true;
#else
    std::cerr << "\n===============\nTesting non-canonical top bytes in addresses\n";
    instrlist_t *ilist = instrlist_create(drcontext);
    instr_t *nop = XINST_CREATE_nop(drcontext);
    instr_t *load1 =
        XINST_CREATE_load(drcontext, opnd_create_reg(REG1), OPND_CREATE_MEMPTR(REG2, 0));
    // Re-use the base so this will be elided, to test base sharing.
    constexpr int SHARE_DISP = 10;
    instr_t *load2 = XINST_CREATE_load(drcontext, opnd_create_reg(REG1),
                                       OPND_CREATE_MEMPTR(REG2, SHARE_DISP));
    // No elision (because REG1 has changed).
    instr_t *load3 =
        XINST_CREATE_load(drcontext, opnd_create_reg(REG1), OPND_CREATE_MEMPTR(REG1, 0));
    // No elision (because REG1 has changed).
    instr_t *load4 =
        XINST_CREATE_load(drcontext, opnd_create_reg(REG1), OPND_CREATE_MEMPTR(REG1, 0));
    // No elision (because REG1 has changed).
    instr_t *load5 =
        XINST_CREATE_load(drcontext, opnd_create_reg(REG1), OPND_CREATE_MEMPTR(REG1, 0));
    // No elision (because REG1 has changed).
    instr_t *load6 =
        XINST_CREATE_load(drcontext, opnd_create_reg(REG1), OPND_CREATE_MEMPTR(REG1, 0));
    // No elision (because REG1 has changed).
    instr_t *store1 =
        XINST_CREATE_store(drcontext, OPND_CREATE_MEMPTR(REG1, 0), opnd_create_reg(REG2));
    instr_t *move =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG2), opnd_create_reg(REG1));
    // No elision (b/c prior move changed REG2).
    instr_t *store2 =
        XINST_CREATE_store(drcontext, OPND_CREATE_MEMPTR(REG2, 0), opnd_create_reg(REG1));
    instrlist_append(ilist, nop);
    instrlist_append(ilist, load1);
    instrlist_append(ilist, load2);
    instrlist_append(ilist, load3);
    instrlist_append(ilist, load4);
    instrlist_append(ilist, load5);
    instrlist_append(ilist, load6);
    instrlist_append(ilist, store1);
    instrlist_append(ilist, move);
    instrlist_append(ilist, store2);
    size_t offs_nop = 0;
    size_t offs_load1 = offs_nop + instr_length(drcontext, nop);
    size_t offs_load2 = offs_load1 + instr_length(drcontext, load1);
    size_t offs_load3 = offs_load2 + instr_length(drcontext, load2);
    size_t offs_load4 = offs_load3 + instr_length(drcontext, load3);
    size_t offs_load5 = offs_load4 + instr_length(drcontext, load4);
    size_t offs_load6 = offs_load5 + instr_length(drcontext, load5);
    size_t offs_store1 = offs_load6 + instr_length(drcontext, load6);
    size_t offs_move = offs_store1 + instr_length(drcontext, store1);
    size_t offs_store2 = offs_move + instr_length(drcontext, move);

    std::vector<offline_entry_t> raw;
    raw.push_back(make_header());
    raw.push_back(make_tid());
    raw.push_back(make_pid());
    raw.push_back(make_line_size());
    constexpr uint64_t TIME_VALUE = 101;
    raw.push_back(make_timestamp(TIME_VALUE));
    raw.push_back(make_core());
    raw.push_back(make_block(offs_load1, 9));
    // Select addresses with top bits set such that they look like
    // other record types, to ensure we treat them as addresses.
    offline_entry_t check_type;
    constexpr uint64_t ADDR_LIKE_TIMESTAMP = 0x8000123400005678;
    check_type.combined_value = ADDR_LIKE_TIMESTAMP;
    ASSERT(check_type.timestamp.type == OFFLINE_TYPE_TIMESTAMP,
           "invalid top-bit constant");
    raw.push_back(make_memref(ADDR_LIKE_TIMESTAMP));
    constexpr uint64_t ADDR_LIKE_PC = 0x2000123400005678;
    check_type.combined_value = ADDR_LIKE_PC;
    ASSERT(check_type.pc.type == OFFLINE_TYPE_PC, "invalid top-bit constant");
    raw.push_back(make_memref(ADDR_LIKE_PC));
    constexpr uint64_t ADDR_LIKE_PC_TOP_BIT = 0xab00123400005678;
    check_type.combined_value = ADDR_LIKE_PC_TOP_BIT;
    ASSERT(check_type.pc.type == OFFLINE_TYPE_PC_TOP_BIT, "invalid top-bit constant");
    raw.push_back(make_memref(ADDR_LIKE_PC_TOP_BIT));
#    ifdef X86_64
    // Test bits 48..55 not being canonical.
    constexpr uint64_t ADDR_LIKE_PC_LAM_U57 = 0x2abc123400005678;
    check_type.combined_value = ADDR_LIKE_PC_LAM_U57;
    ASSERT(check_type.pc.type == OFFLINE_TYPE_PC, "invalid top-bit constant");
    raw.push_back(make_memref(ADDR_LIKE_PC_LAM_U57));
#    else
    raw.push_back(make_memref(ADDR_LIKE_PC));
#    endif
    constexpr uint64_t ADDR_LIKE_KERNEL_EVENT = 0xc200000000000000;
    check_type.combined_value = ADDR_LIKE_KERNEL_EVENT;
    ASSERT(check_type.extended.type == OFFLINE_TYPE_EXTENDED &&
               check_type.extended.ext == OFFLINE_EXT_TYPE_MARKER &&
               check_type.extended.valueB == TRACE_MARKER_TYPE_KERNEL_EVENT,
           "invalid top-bit constant");
    raw.push_back(make_memref(ADDR_LIKE_KERNEL_EVENT));
    constexpr uint64_t ADDR_LIKE_HEADER = 0xc400200000000c40;
    check_type.combined_value = ADDR_LIKE_HEADER;
    ASSERT(check_type.extended.type == OFFLINE_TYPE_EXTENDED &&
               check_type.extended.ext == OFFLINE_EXT_TYPE_HEADER,
           "invalid top-bit constant");
    raw.push_back(make_memref(ADDR_LIKE_HEADER));
    constexpr uint64_t ADDR_LIKE_FOOTER = 0xc100000000000000;
    check_type.combined_value = ADDR_LIKE_FOOTER;
    ASSERT(check_type.extended.type == OFFLINE_TYPE_EXTENDED &&
               check_type.extended.ext == OFFLINE_EXT_TYPE_FOOTER,
           "invalid top-bit constant");
    raw.push_back(make_memref(ADDR_LIKE_FOOTER));
    raw.push_back(make_exit());

    std::vector<uint64_t> stats;
    std::vector<trace_entry_t> entries;
    if (!run_raw2trace(drcontext, raw, ilist, entries, &stats))
        return false;
    int idx = 0;
    return (
        stats[RAW2TRACE_STAT_NON_CANONICAL_TOP_BITS] == 7 &&
        check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
        check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER,
                    TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                    TIME_VALUE) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_load1) &&
        check_entry(entries, idx, TRACE_TYPE_READ, -1, ADDR_LIKE_TIMESTAMP) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_load2) &&
        check_entry(entries, idx, TRACE_TYPE_READ, -1,
                    ADDR_LIKE_TIMESTAMP + SHARE_DISP) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_load3) &&
        check_entry(entries, idx, TRACE_TYPE_READ, -1, ADDR_LIKE_PC) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_load4) &&
        check_entry(entries, idx, TRACE_TYPE_READ, -1, ADDR_LIKE_PC_TOP_BIT) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_load5) &&
        check_entry(entries, idx, TRACE_TYPE_READ, -1,
                    IF_X86_ELSE(ADDR_LIKE_PC_LAM_U57, ADDR_LIKE_PC)) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_load6) &&
        check_entry(entries, idx, TRACE_TYPE_READ, -1, ADDR_LIKE_KERNEL_EVENT) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_store1) &&
        check_entry(entries, idx, TRACE_TYPE_WRITE, -1, ADDR_LIKE_HEADER) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_move) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_store2) &&
        check_entry(entries, idx, TRACE_TYPE_WRITE, -1, ADDR_LIKE_FOOTER) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
        check_entry(entries, idx, TRACE_TYPE_FOOTER, -1));
#endif
}

bool
test_missing_memref(void *drcontext)
{
#ifdef X86
    std::cerr << "\n===============\nTesting missing memref\n";
    // We need real timestamp values to avoid them looking like memrefs.
    constexpr uint64_t TIMESTAMP = 13423087440807175;
    {
        // Test a block with conditional loads/stores.
        instrlist_t *ilist = instrlist_create(drcontext);
        instr_t *nop = XINST_CREATE_nop(drcontext);
        instr_t *cmov = INSTR_CREATE_cmovcc(drcontext, OP_cmovnle, opnd_create_reg(REG1),
                                            OPND_CREATE_MEMPTR(REG2, 0));
        instr_t *ret = XINST_CREATE_return(drcontext);
        instrlist_append(ilist, nop);
        instrlist_append(ilist, cmov);
        instrlist_append(ilist, ret);
        size_t offs_cmov = instr_length(drcontext, nop);

        std::vector<offline_entry_t> raw;
        raw.push_back(make_header());
        raw.push_back(make_tid());
        raw.push_back(make_pid());
        raw.push_back(make_line_size());
        raw.push_back(make_timestamp(TIMESTAMP));
        raw.push_back(make_core());
        raw.push_back(make_block(offs_cmov, 2));
        // We have no memref for the cmov, which is normal, but we also omit
        // one for the ret just to show there is no error when any instruction
        // in the block is condtional.
        raw.push_back(make_timestamp(TIMESTAMP));
        raw.push_back(make_exit());

        std::string error = run_raw2trace_for_error_string(drcontext, raw, ilist);
        CHECK(error.empty(), "Failed to allow missing memref in conditional block");
    }
    {
        // Test an unconditional block.
        instrlist_t *ilist = instrlist_create(drcontext);
        instr_t *nop = XINST_CREATE_nop(drcontext);
        instr_t *load = INSTR_CREATE_mov_ld(drcontext, opnd_create_reg(REG1),
                                            OPND_CREATE_MEMPTR(REG2, 0));
        instr_t *ret = XINST_CREATE_return(drcontext);
        instrlist_append(ilist, nop);
        instrlist_append(ilist, load);
        instrlist_append(ilist, ret);
        size_t offs_load = instr_length(drcontext, nop);

        std::vector<offline_entry_t> raw;
        raw.push_back(make_header());
        raw.push_back(make_tid());
        raw.push_back(make_pid());
        raw.push_back(make_line_size());
        raw.push_back(make_timestamp(TIMESTAMP));
        raw.push_back(make_core());
        raw.push_back(make_block(offs_load, 2));
        // Just 1 memref when load+ret should be 2 total: error.
        raw.push_back(make_memref(42));
        raw.push_back(make_timestamp(TIMESTAMP));
        raw.push_back(make_exit());

        std::string error = run_raw2trace_for_error_string(drcontext, raw, ilist);
        CHECK(!error.empty() &&
                  error.find("Missing memref in block without predicated accesses") !=
                      std::string::npos,
              "Failed to detect missing memref");
    }
#endif
    return true;
}

bool
test_skipped_memrefs(void *drcontext)
{
#ifdef AARCH64
    std::cerr << "\n===============\nTesting skipped memrefs\n";
    instrlist_t *ilist = instrlist_create(drcontext);
    instr_t *nop = XINST_CREATE_nop(drcontext);
    constexpr int VECTOR_LENGTH_BYTES = 16; // In bytes.
    dr_set_vector_length(VECTOR_LENGTH_BYTES * 8);
    // First we do reg+imm memref with different element sizes and vector counts.
    // Test with a displacement.
    constexpr int DISP = VECTOR_LENGTH_BYTES;
    instr_t *ld1b_imm = INSTR_CREATE_ld1b_sve_pred(
        drcontext, opnd_create_reg_element_vector(DR_REG_Z12, OPSZ_1),
        opnd_create_predicate_reg(DR_REG_P4, /*is_merge=*/false),
        opnd_create_base_disp(REG2, DR_REG_NULL, 0, DISP, OPSZ_1));
    // Test with the potential for elision (base register hasn't changed) -- though
    // today we won't elide b/c these are in separate blocks and we avoid elision
    // for predicated/conditional.
    instr_t *ld1h_imm = INSTR_CREATE_ld1h_sve_pred(
        drcontext, opnd_create_reg_element_vector(DR_REG_Z12, OPSZ_2),
        opnd_create_predicate_reg(DR_REG_P4, /*is_merge=*/false),
        opnd_create_base_disp(REG2, DR_REG_NULL, 0, 0, OPSZ_2));
    // Clear the base so no elision for sure (though today there's already none).
    instr_t *move =
        XINST_CREATE_move(drcontext, opnd_create_reg(REG2), opnd_create_reg(REG1));
    instr_t *ld2w_imm = INSTR_CREATE_ld2w_sve_pred(
        drcontext, opnd_create_reg_element_vector(DR_REG_Z12, OPSZ_4),
        opnd_create_predicate_reg(DR_REG_P4, /*is_merge=*/false),
        opnd_create_base_disp(REG2, DR_REG_NULL, 0, 0, OPSZ_4));
    instr_t *ld4d_imm = INSTR_CREATE_ld4d_sve_pred(
        drcontext, opnd_create_reg_element_vector(DR_REG_Z12, OPSZ_8),
        opnd_create_predicate_reg(DR_REG_P4, /*is_merge=*/false),
        // REG1 so no elision.
        opnd_create_base_disp(REG1, DR_REG_NULL, 0, 0, OPSZ_8));
    // Test reg+reg.
    instr_t *st1w_reg = INSTR_CREATE_st1w_sve_pred(
        drcontext, opnd_create_reg_element_vector(DR_REG_Z12, OPSZ_4),
        opnd_create_predicate_reg(DR_REG_P4, /*is_merge=*/false),
        opnd_create_base_disp_shift_aarch64(REG2, REG1, DR_EXTEND_UXTX, /*scaled=*/true,
                                            0, DR_OPND_DEFAULT, OPSZ_4, 2));

    instrlist_append(ilist, nop);
    instrlist_append(ilist, ld1b_imm);
    instrlist_append(ilist, ld1h_imm);
    instrlist_append(ilist, move);
    instrlist_append(ilist, ld2w_imm);
    instrlist_append(ilist, ld4d_imm);
    instrlist_append(ilist, st1w_reg);

    size_t offs_nop = 0;
    size_t offs_ld1b_imm = offs_nop + instr_length(drcontext, nop);
    size_t offs_ld1h_imm = offs_ld1b_imm + instr_length(drcontext, ld1b_imm);
    size_t offs_move = offs_ld1h_imm + instr_length(drcontext, ld1h_imm);
    size_t offs_ld2w_imm = offs_move + instr_length(drcontext, move);
    size_t offs_ld4d_imm = offs_ld2w_imm + instr_length(drcontext, ld2w_imm);
    size_t offs_st1w_reg = offs_ld4d_imm + instr_length(drcontext, ld4d_imm);

    std::vector<offline_entry_t> raw;
    raw.push_back(make_header());
    raw.push_back(make_tid());
    raw.push_back(make_pid());
    raw.push_back(make_line_size());
    raw.push_back(make_marker(TRACE_MARKER_TYPE_VECTOR_LENGTH, VECTOR_LENGTH_BYTES));
    constexpr uint64_t TIME_VALUE = 0x0013000000000000;
    raw.push_back(make_timestamp(TIME_VALUE));
    raw.push_back(make_core());
    // The ld1b's non-masked-out addresses are every other one.
    raw.push_back(make_block(offs_ld1b_imm, 1));
    constexpr uint64_t BASE_ADDR_LD1B = 0x1234;
    // The gather base does have disp removal optimizations.
    raw.push_back(make_gather_base(BASE_ADDR_LD1B - DISP));
    // The tracer stores normal addresses w/o the disp, but our scatter/gather
    // expansion eliminates the disp on the instruction we instrument (and
    // raw2trace correspondingly assumes no disp optimizations for scatter/gather).
    raw.push_back(make_memref(BASE_ADDR_LD1B + 1));
    raw.push_back(make_memref(BASE_ADDR_LD1B + 3));
    raw.push_back(make_memref(BASE_ADDR_LD1B + 5));
    raw.push_back(make_memref(BASE_ADDR_LD1B + 7));
    raw.push_back(make_memref(BASE_ADDR_LD1B + 9));
    raw.push_back(make_memref(BASE_ADDR_LD1B + 11));
    raw.push_back(make_memref(BASE_ADDR_LD1B + 13));
    raw.push_back(make_memref(BASE_ADDR_LD1B + 15));
    // The ld1h's non-masked-out addresses are just the last 2.
    raw.push_back(make_block(offs_ld1h_imm, 1));
    constexpr uint64_t BASE_ADDR_LD1H = BASE_ADDR_LD1B;
    raw.push_back(make_gather_base(BASE_ADDR_LD1H));
    raw.push_back(make_memref(BASE_ADDR_LD1H + 12));
    raw.push_back(make_memref(BASE_ADDR_LD1H + 14));
    raw.push_back(make_block(offs_move, 1));
    // The ld2w just has one non-masked entry, so 2 addresses (one for each vector).
    raw.push_back(make_block(offs_ld2w_imm, 1));
    constexpr uint64_t BASE_ADDR_LD2W = 0x12345678;
    raw.push_back(make_gather_base(BASE_ADDR_LD2W));
    raw.push_back(make_memref(BASE_ADDR_LD2W + 0));
    raw.push_back(make_memref(BASE_ADDR_LD2W + 4));
    // The ld4d has no masked-out addresses.
    raw.push_back(make_block(offs_ld4d_imm, 1));
    constexpr uint64_t BASE_ADDR_LD4D = 0x5678;
    raw.push_back(make_gather_base(BASE_ADDR_LD4D));
    raw.push_back(make_memref(BASE_ADDR_LD4D + 0));
    raw.push_back(make_memref(BASE_ADDR_LD4D + 8));
    raw.push_back(make_memref(BASE_ADDR_LD4D + 16));
    raw.push_back(make_memref(BASE_ADDR_LD4D + 24));
    raw.push_back(make_memref(BASE_ADDR_LD4D + 32));
    raw.push_back(make_memref(BASE_ADDR_LD4D + 40));
    raw.push_back(make_memref(BASE_ADDR_LD4D + 48));
    raw.push_back(make_memref(BASE_ADDR_LD4D + 56));
    // The st1w has all addresses masked out.
    raw.push_back(make_block(offs_st1w_reg, 1));
    constexpr uint64_t BASE_ADDR_ST1W = 0x4320;
    // This is reg+reg with no displacement.
    raw.push_back(make_gather_base(BASE_ADDR_ST1W));
    raw.push_back(make_timestamp(TIME_VALUE));
    raw.push_back(make_core());
    raw.push_back(make_exit());

    std::vector<uint64_t> stats;
    std::vector<trace_entry_t> entries;
    if (!run_raw2trace(drcontext, raw, ilist, entries, &stats))
        return false;
    int idx = 0;
    return (
        check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
        check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER,
                    TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VECTOR_LENGTH,
                    VECTOR_LENGTH_BYTES) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                    TIME_VALUE) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        // The ld1b.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_ld1b_imm) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_SKIPPED_MEMREF,
                    BASE_ADDR_LD1B) &&
        check_entry(entries, idx, TRACE_TYPE_READ, -1, BASE_ADDR_LD1B + 1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_SKIPPED_MEMREF,
                    BASE_ADDR_LD1B + 2) &&
        check_entry(entries, idx, TRACE_TYPE_READ, -1, BASE_ADDR_LD1B + 3) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_SKIPPED_MEMREF,
                    BASE_ADDR_LD1B + 4) &&
        check_entry(entries, idx, TRACE_TYPE_READ, -1, BASE_ADDR_LD1B + 5) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_SKIPPED_MEMREF,
                    BASE_ADDR_LD1B + 6) &&
        check_entry(entries, idx, TRACE_TYPE_READ, -1, BASE_ADDR_LD1B + 7) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_SKIPPED_MEMREF,
                    BASE_ADDR_LD1B + 8) &&
        check_entry(entries, idx, TRACE_TYPE_READ, -1, BASE_ADDR_LD1B + 9) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_SKIPPED_MEMREF,
                    BASE_ADDR_LD1B + 10) &&
        check_entry(entries, idx, TRACE_TYPE_READ, -1, BASE_ADDR_LD1B + 11) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_SKIPPED_MEMREF,
                    BASE_ADDR_LD1B + 12) &&
        check_entry(entries, idx, TRACE_TYPE_READ, -1, BASE_ADDR_LD1B + 13) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_SKIPPED_MEMREF,
                    BASE_ADDR_LD1B + 14) &&
        check_entry(entries, idx, TRACE_TYPE_READ, -1, BASE_ADDR_LD1B + 15) &&
        // The ld1h.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_ld1h_imm) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_SKIPPED_MEMREF,
                    BASE_ADDR_LD1H) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_SKIPPED_MEMREF,
                    BASE_ADDR_LD1H + 2) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_SKIPPED_MEMREF,
                    BASE_ADDR_LD1H + 4) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_SKIPPED_MEMREF,
                    BASE_ADDR_LD1H + 6) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_SKIPPED_MEMREF,
                    BASE_ADDR_LD1H + 8) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_SKIPPED_MEMREF,
                    BASE_ADDR_LD1H + 10) &&
        check_entry(entries, idx, TRACE_TYPE_READ, -1, BASE_ADDR_LD1H + 12) &&
        check_entry(entries, idx, TRACE_TYPE_READ, -1, BASE_ADDR_LD1H + 14) &&
        // The move.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_move) &&
        // The ld2w.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_ld2w_imm) &&
        check_entry(entries, idx, TRACE_TYPE_READ, -1, BASE_ADDR_LD2W) &&
        check_entry(entries, idx, TRACE_TYPE_READ, -1, BASE_ADDR_LD2W + 4) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_SKIPPED_MEMREF,
                    BASE_ADDR_LD2W + 8) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_SKIPPED_MEMREF,
                    BASE_ADDR_LD2W + 12) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_SKIPPED_MEMREF,
                    BASE_ADDR_LD2W + 16) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_SKIPPED_MEMREF,
                    BASE_ADDR_LD2W + 20) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_SKIPPED_MEMREF,
                    BASE_ADDR_LD2W + 24) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_SKIPPED_MEMREF,
                    BASE_ADDR_LD2W + 28) &&
        // The ld4d.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_ld4d_imm) &&
        check_entry(entries, idx, TRACE_TYPE_READ, -1, BASE_ADDR_LD4D) &&
        check_entry(entries, idx, TRACE_TYPE_READ, -1, BASE_ADDR_LD4D + 8) &&
        check_entry(entries, idx, TRACE_TYPE_READ, -1, BASE_ADDR_LD4D + 16) &&
        check_entry(entries, idx, TRACE_TYPE_READ, -1, BASE_ADDR_LD4D + 24) &&
        check_entry(entries, idx, TRACE_TYPE_READ, -1, BASE_ADDR_LD4D + 32) &&
        check_entry(entries, idx, TRACE_TYPE_READ, -1, BASE_ADDR_LD4D + 40) &&
        check_entry(entries, idx, TRACE_TYPE_READ, -1, BASE_ADDR_LD4D + 48) &&
        check_entry(entries, idx, TRACE_TYPE_READ, -1, BASE_ADDR_LD4D + 56) &&
        // The st1w.
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_st1w_reg) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_SKIPPED_MEMREF,
                    BASE_ADDR_ST1W) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_SKIPPED_MEMREF,
                    BASE_ADDR_ST1W + 4) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_SKIPPED_MEMREF,
                    BASE_ADDR_ST1W + 8) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_SKIPPED_MEMREF,
                    BASE_ADDR_ST1W + 12) &&
        // Tail of trace.
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                    TIME_VALUE) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
        check_entry(entries, idx, TRACE_TYPE_FOOTER, -1));
#elif defined(X86)
    // TODO i#7914: Add x86 contiguous skipped memref support.
    return true;
#else
    // Not supported in tracer so no tests here.
    return true;
#endif
}

bool
test_stack_elision(void *drcontext)
{
    // Test x86 push/pop xsp elision.
    // Our main test is in burst_traceopts as an end-to-end test ensuring
    // results match with and without elision turned on.
    // This is a secondary sanity test.
#ifdef X86_64
    {
        std::cerr << "\n===============\nTesting push/pop elision\n";
        instrlist_t *ilist = instrlist_create(drcontext);
        instr_t *nop = XINST_CREATE_nop(drcontext);
        instr_t *push1 = INSTR_CREATE_push(drcontext, opnd_create_reg(REG2));
        instr_t *push2 = INSTR_CREATE_push(drcontext, opnd_create_reg(REG1));
        instr_t *push3 = INSTR_CREATE_push(drcontext, opnd_create_reg(REG2));
        instr_t *pop1 = INSTR_CREATE_pop(drcontext, opnd_create_reg(REG2));
        instr_t *pop2 = INSTR_CREATE_pop(drcontext, opnd_create_reg(REG1));
        instr_t *pop3 = INSTR_CREATE_pop(drcontext, opnd_create_reg(REG2));

        instrlist_append(ilist, nop);
        instrlist_append(ilist, push1);
        instrlist_append(ilist, push2);
        instrlist_append(ilist, push3);
        instrlist_append(ilist, pop1);
        instrlist_append(ilist, pop2);
        instrlist_append(ilist, pop3);

        size_t offs_nop = 0;
        size_t offs_push1 = offs_nop + instr_length(drcontext, nop);
        size_t offs_push2 = offs_push1 + instr_length(drcontext, push1);
        size_t offs_push3 = offs_push2 + instr_length(drcontext, push2);
        size_t offs_pop1 = offs_push3 + instr_length(drcontext, push3);
        size_t offs_pop2 = offs_pop1 + instr_length(drcontext, pop1);
        size_t offs_pop3 = offs_pop2 + instr_length(drcontext, pop2);

        std::vector<offline_entry_t> raw;
        raw.push_back(make_header());
        raw.push_back(make_tid());
        raw.push_back(make_pid());
        raw.push_back(make_line_size());
        constexpr uint64_t TIME_VALUE = 0x0013000000000000;
        raw.push_back(make_timestamp(TIME_VALUE));
        raw.push_back(make_core());
        raw.push_back(make_block(offs_push1, 6));
        constexpr uint64_t BASE_ADDR = 0x1200;
        // One single address covers all 6 push/pop instructions.
        raw.push_back(make_memref(BASE_ADDR));
        raw.push_back(make_timestamp(TIME_VALUE));
        raw.push_back(make_core());
        raw.push_back(make_exit());

        std::vector<uint64_t> stats;
        std::vector<trace_entry_t> entries;
        if (!run_raw2trace(drcontext, raw, ilist, entries, &stats))
            return false;
        int idx = 0;
        if (!(check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
              check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
              check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER,
                          TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER,
                          TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                          TIME_VALUE) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_push1) &&
              // A push subtracts from rsp first, so -8.
              check_entry(entries, idx, TRACE_TYPE_WRITE, -1, BASE_ADDR - 8) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_push2) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, -1, BASE_ADDR - 16) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_push3) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, -1, BASE_ADDR - 24) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_pop1) &&
              check_entry(entries, idx, TRACE_TYPE_READ, -1, BASE_ADDR - 24) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_pop2) &&
              check_entry(entries, idx, TRACE_TYPE_READ, -1, BASE_ADDR - 16) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_pop3) &&
              check_entry(entries, idx, TRACE_TYPE_READ, -1, BASE_ADDR - 8) &&
              // Tail of trace.
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                          TIME_VALUE) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
              check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
              check_entry(entries, idx, TRACE_TYPE_FOOTER, -1)))
            return false;
    }
    {
        std::cerr << "\n===============\nTesting legacy push/pop\n";
        instrlist_t *ilist = instrlist_create(drcontext);
        instr_t *nop = XINST_CREATE_nop(drcontext);
        instr_t *push1 = INSTR_CREATE_push(drcontext, opnd_create_reg(REG2));
        instr_t *push2 = INSTR_CREATE_push(drcontext, opnd_create_reg(REG1));
        instr_t *push3 = INSTR_CREATE_push(drcontext, opnd_create_reg(REG2));
        instr_t *pop1 = INSTR_CREATE_pop(drcontext, opnd_create_reg(REG2));
        instr_t *pop2 = INSTR_CREATE_pop(drcontext, opnd_create_reg(REG1));
        instr_t *pop3 = INSTR_CREATE_pop(drcontext, opnd_create_reg(REG2));

        instrlist_append(ilist, nop);
        instrlist_append(ilist, push1);
        instrlist_append(ilist, push2);
        instrlist_append(ilist, push3);
        instrlist_append(ilist, pop1);
        instrlist_append(ilist, pop2);
        instrlist_append(ilist, pop3);

        size_t offs_nop = 0;
        size_t offs_push1 = offs_nop + instr_length(drcontext, nop);
        size_t offs_push2 = offs_push1 + instr_length(drcontext, push1);
        size_t offs_push3 = offs_push2 + instr_length(drcontext, push2);
        size_t offs_pop1 = offs_push3 + instr_length(drcontext, push3);
        size_t offs_pop2 = offs_pop1 + instr_length(drcontext, pop1);
        size_t offs_pop3 = offs_pop2 + instr_length(drcontext, pop2);

        std::vector<offline_entry_t> raw;
        raw.push_back(make_header(OFFLINE_FILE_VERSION_ELIDE_X86_PUSH - 1));
        raw.push_back(make_tid());
        raw.push_back(make_pid());
        raw.push_back(make_line_size());
        constexpr uint64_t TIME_VALUE = 0x0013000000000000;
        raw.push_back(make_timestamp(TIME_VALUE));
        raw.push_back(make_core());
        // The ld1b's non-masked-out addresses are every other one.
        raw.push_back(make_block(offs_push1, 6));
        constexpr uint64_t BASE_ADDR = 0x1200;
        // This is a legacy trace: make sure raw2trace handles the full set of addrs.
        raw.push_back(make_memref(BASE_ADDR));
        raw.push_back(make_memref(BASE_ADDR - 8));
        raw.push_back(make_memref(BASE_ADDR - 16));
        raw.push_back(make_memref(BASE_ADDR - 24));
        raw.push_back(make_memref(BASE_ADDR - 16));
        raw.push_back(make_memref(BASE_ADDR - 8));
        raw.push_back(make_timestamp(TIME_VALUE));
        raw.push_back(make_core());
        raw.push_back(make_exit());

        std::vector<uint64_t> stats;
        std::vector<trace_entry_t> entries;
        if (!run_raw2trace(drcontext, raw, ilist, entries, &stats))
            return false;
        int idx = 0;
        if (!(check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
              check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
              check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER,
                          TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER,
                          TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                          TIME_VALUE) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_push1) &&
              // A push subtracts from rsp first, so -8.
              check_entry(entries, idx, TRACE_TYPE_WRITE, -1, BASE_ADDR - 8) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_push2) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, -1, BASE_ADDR - 16) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_push3) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, -1, BASE_ADDR - 24) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_pop1) &&
              check_entry(entries, idx, TRACE_TYPE_READ, -1, BASE_ADDR - 24) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_pop2) &&
              check_entry(entries, idx, TRACE_TYPE_READ, -1, BASE_ADDR - 16) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_pop3) &&
              check_entry(entries, idx, TRACE_TYPE_READ, -1, BASE_ADDR - 8) &&
              // Tail of trace.
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                          TIME_VALUE) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
              check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
              check_entry(entries, idx, TRACE_TYPE_FOOTER, -1)))
            return false;
    }
    {
        std::cerr << "\n===============\nTesting filtered push/pop\n";
        instrlist_t *ilist = instrlist_create(drcontext);
        instr_t *nop = XINST_CREATE_nop(drcontext);
        instr_t *push1 = INSTR_CREATE_push(drcontext, opnd_create_reg(REG2));
        instr_t *push2 = INSTR_CREATE_push(drcontext, opnd_create_reg(REG1));
        instr_t *push3 = INSTR_CREATE_push(drcontext, opnd_create_reg(REG2));
        instr_t *pop1 = INSTR_CREATE_pop(drcontext, opnd_create_reg(REG2));
        instr_t *pop2 = INSTR_CREATE_pop(drcontext, opnd_create_reg(REG1));
        instr_t *pop3 = INSTR_CREATE_pop(drcontext, opnd_create_reg(REG2));

        instrlist_append(ilist, nop);
        instrlist_append(ilist, push1);
        instrlist_append(ilist, push2);
        instrlist_append(ilist, push3);
        instrlist_append(ilist, pop1);
        instrlist_append(ilist, pop2);
        instrlist_append(ilist, pop3);

        size_t offs_nop = 0;
        size_t offs_push1 = offs_nop + instr_length(drcontext, nop);
        size_t offs_push2 = offs_push1 + instr_length(drcontext, push1);
        size_t offs_push3 = offs_push2 + instr_length(drcontext, push2);
        size_t offs_pop1 = offs_push3 + instr_length(drcontext, push3);
        size_t offs_pop2 = offs_pop1 + instr_length(drcontext, pop1);
        size_t offs_pop3 = offs_pop2 + instr_length(drcontext, pop2);

        std::vector<offline_entry_t> raw;
        raw.push_back(
            make_header(OFFLINE_FILE_VERSION,
                        OFFLINE_FILE_TYPE_IFILTERED | OFFLINE_FILE_TYPE_DFILTERED));
        raw.push_back(make_tid());
        raw.push_back(make_pid());
        raw.push_back(make_line_size());
        constexpr uint64_t TIME_VALUE = 0x0013000000000000;
        raw.push_back(make_timestamp(TIME_VALUE));
        raw.push_back(make_core());
        constexpr uint64_t BASE_ADDR = 0x1200;
        // This is a filtered trace: make sure raw2trace doesn't expect elision.
        raw.push_back(make_block(offs_push1, 1));
        raw.push_back(make_block(offs_push1, 0));
        raw.push_back(make_meminfo(TRACE_TYPE_WRITE, sizeof(void *)));
        raw.push_back(make_memref(BASE_ADDR));
        raw.push_back(make_block(offs_push2, 1));
        raw.push_back(make_block(offs_push2, 0));
        raw.push_back(make_meminfo(TRACE_TYPE_WRITE, sizeof(void *)));
        raw.push_back(make_memref(BASE_ADDR - 8));
        // Fetch for push3 is filtered out.
        raw.push_back(make_block(offs_push3, 0));
        raw.push_back(make_meminfo(TRACE_TYPE_WRITE, sizeof(void *)));
        raw.push_back(make_memref(BASE_ADDR - 16));
        raw.push_back(make_block(offs_pop1, 1));
        raw.push_back(make_block(offs_pop1, 0));
        raw.push_back(make_meminfo(TRACE_TYPE_READ, sizeof(void *)));
        raw.push_back(make_memref(BASE_ADDR - 24));
        // pop2 is filtered out completely.
        raw.push_back(make_block(offs_pop3, 1));
        raw.push_back(make_block(offs_pop3, 0));
        raw.push_back(make_meminfo(TRACE_TYPE_READ, sizeof(void *)));
        raw.push_back(make_memref(BASE_ADDR - 8));
        raw.push_back(make_timestamp(TIME_VALUE));
        raw.push_back(make_core());
        raw.push_back(make_exit());

        std::vector<uint64_t> stats;
        std::vector<trace_entry_t> entries;
        if (!run_raw2trace(drcontext, raw, ilist, entries, &stats))
            return false;
        int idx = 0;
        return (
            check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
            check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
            check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER,
                        TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER,
                        TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                        TIME_VALUE) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
            check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
            check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_push1) &&
            check_entry(entries, idx, TRACE_TYPE_INSTR, 0, offs_push1) &&
            // A push subtracts from rsp first, so -8.
            check_entry(entries, idx, TRACE_TYPE_WRITE, -1, BASE_ADDR - 8) &&
            check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
            check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_push2) &&
            check_entry(entries, idx, TRACE_TYPE_INSTR, 0, offs_push2) &&
            check_entry(entries, idx, TRACE_TYPE_WRITE, -1, BASE_ADDR - 16) &&
            // Fetch for push3 is filtered out.
            check_entry(entries, idx, TRACE_TYPE_INSTR, 0, offs_push3) &&
            check_entry(entries, idx, TRACE_TYPE_WRITE, -1, BASE_ADDR - 24) &&
            check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
            check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_pop1) &&
            check_entry(entries, idx, TRACE_TYPE_INSTR, 0, offs_pop1) &&
            check_entry(entries, idx, TRACE_TYPE_READ, -1, BASE_ADDR - 24) &&
            // Filtered out.
            check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
            check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_pop3) &&
            check_entry(entries, idx, TRACE_TYPE_INSTR, 0, offs_pop3) &&
            check_entry(entries, idx, TRACE_TYPE_READ, -1, BASE_ADDR - 8) &&
            // Tail of trace.
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                        TIME_VALUE) &&
            check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
            check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
            check_entry(entries, idx, TRACE_TYPE_FOOTER, -1));
    }
#elif defined(AARCH64)
    {
        std::cerr << "\n===============\nTesting push/pop elision\n";
        instrlist_t *ilist = instrlist_create(drcontext);
        instr_t *nop = XINST_CREATE_nop(drcontext);
        constexpr int DISP = 32;
        instr_t *ldr_pre = INSTR_CREATE_ldr_imm_preindex(
            drcontext, opnd_create_reg(REG2), opnd_create_reg(DR_REG_SP), DISP);
        instr_t *ldr_post = INSTR_CREATE_ldr_imm_postindex(
            drcontext, opnd_create_reg(REG2), opnd_create_reg(DR_REG_SP), DISP);
        instr_t *str_pre = INSTR_CREATE_str_imm_preindex(
            drcontext, opnd_create_reg(REG2), opnd_create_reg(DR_REG_SP), DISP);
        instr_t *str_post = INSTR_CREATE_str_imm_postindex(
            drcontext, opnd_create_reg(REG2), opnd_create_reg(DR_REG_SP), DISP);
        instr_t *ldp_pre = INSTR_CREATE_ldp_imm_preindex(
            drcontext, opnd_create_reg(DR_REG_R2), opnd_create_reg(REG2),
            opnd_create_reg(DR_REG_SP), DISP);
        instr_t *ldp_post = INSTR_CREATE_ldp_imm_postindex(
            drcontext, opnd_create_reg(DR_REG_R2), opnd_create_reg(REG2),
            opnd_create_reg(DR_REG_SP), DISP);
        instr_t *stp_pre = INSTR_CREATE_stp_imm_preindex(
            drcontext, opnd_create_reg(DR_REG_R2), opnd_create_reg(REG2),
            opnd_create_reg(DR_REG_SP), DISP);
        instr_t *stp_post = INSTR_CREATE_stp_imm_postindex(
            drcontext, opnd_create_reg(DR_REG_R2), opnd_create_reg(REG2),
            opnd_create_reg(DR_REG_SP), DISP);

        instrlist_append(ilist, nop);
        instrlist_append(ilist, ldr_pre);
        instrlist_append(ilist, ldr_post);
        instrlist_append(ilist, str_pre);
        instrlist_append(ilist, str_post);
        instrlist_append(ilist, ldp_pre);
        instrlist_append(ilist, ldp_post);
        instrlist_append(ilist, stp_pre);
        instrlist_append(ilist, stp_post);

        size_t offs_nop = 0;
        size_t offs_ldr_pre = offs_nop + instr_length(drcontext, nop);
        size_t offs_ldr_post = offs_ldr_pre + instr_length(drcontext, ldr_pre);
        size_t offs_str_pre = offs_ldr_post + instr_length(drcontext, ldr_post);
        size_t offs_str_post = offs_str_pre + instr_length(drcontext, str_pre);
        size_t offs_ldp_pre = offs_str_post + instr_length(drcontext, str_post);
        size_t offs_ldp_post = offs_ldp_pre + instr_length(drcontext, ldp_pre);
        size_t offs_stp_pre = offs_ldp_post + instr_length(drcontext, ldp_post);
        size_t offs_stp_post = offs_stp_pre + instr_length(drcontext, stp_pre);

        std::vector<offline_entry_t> raw;
        raw.push_back(make_header());
        raw.push_back(make_tid());
        raw.push_back(make_pid());
        raw.push_back(make_line_size());
        constexpr uint64_t TIME_VALUE = 0x0013000000000000;
        raw.push_back(make_timestamp(TIME_VALUE));
        raw.push_back(make_core());
        raw.push_back(make_block(offs_ldr_pre, 8));
        constexpr uint64_t BASE_ADDR = 0x1200;
        raw.push_back(make_memref(BASE_ADDR));
        raw.push_back(make_timestamp(TIME_VALUE));
        raw.push_back(make_core());
        raw.push_back(make_exit());

        std::vector<uint64_t> stats;
        std::vector<trace_entry_t> entries;
        if (!run_raw2trace(drcontext, raw, ilist, entries, &stats))
            return false;
        int idx = 0;
        if (!(check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
              check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
              check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER,
                          TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER,
                          TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                          TIME_VALUE) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_ldr_pre) &&
              check_entry(entries, idx, TRACE_TYPE_READ, -1, BASE_ADDR + DISP) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_ldr_post) &&
              check_entry(entries, idx, TRACE_TYPE_READ, -1, BASE_ADDR + DISP) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_str_pre) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, -1, BASE_ADDR + 3 * DISP) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_str_post) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, -1, BASE_ADDR + 3 * DISP) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_ldp_pre) &&
              check_entry(entries, idx, TRACE_TYPE_READ, -1, BASE_ADDR + 5 * DISP) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_ldp_post) &&
              check_entry(entries, idx, TRACE_TYPE_READ, -1, BASE_ADDR + 5 * DISP) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_stp_pre) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, -1, BASE_ADDR + 7 * DISP) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_stp_post) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, -1, BASE_ADDR + 7 * DISP) &&
              // Tail of trace.
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                          TIME_VALUE) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
              check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
              check_entry(entries, idx, TRACE_TYPE_FOOTER, -1)))
            return false;
    }
    {
        std::cerr << "\n===============\nTesting legacy push/pop\n";
        instrlist_t *ilist = instrlist_create(drcontext);
        instr_t *nop = XINST_CREATE_nop(drcontext);
        constexpr int DISP = 32;
        instr_t *ldr_pre = INSTR_CREATE_ldr_imm_preindex(
            drcontext, opnd_create_reg(REG2), opnd_create_reg(DR_REG_SP), DISP);
        instr_t *ldr_post = INSTR_CREATE_ldr_imm_postindex(
            drcontext, opnd_create_reg(REG2), opnd_create_reg(DR_REG_SP), DISP);
        instr_t *str_pre = INSTR_CREATE_str_imm_preindex(
            drcontext, opnd_create_reg(REG2), opnd_create_reg(DR_REG_SP), DISP);
        instr_t *str_post = INSTR_CREATE_str_imm_postindex(
            drcontext, opnd_create_reg(REG2), opnd_create_reg(DR_REG_SP), DISP);
        instr_t *ldp_pre = INSTR_CREATE_ldp_imm_preindex(
            drcontext, opnd_create_reg(DR_REG_R2), opnd_create_reg(REG2),
            opnd_create_reg(DR_REG_SP), DISP);
        instr_t *ldp_post = INSTR_CREATE_ldp_imm_postindex(
            drcontext, opnd_create_reg(DR_REG_R2), opnd_create_reg(REG2),
            opnd_create_reg(DR_REG_SP), DISP);
        instr_t *stp_pre = INSTR_CREATE_stp_imm_preindex(
            drcontext, opnd_create_reg(DR_REG_R2), opnd_create_reg(REG2),
            opnd_create_reg(DR_REG_SP), DISP);
        instr_t *stp_post = INSTR_CREATE_stp_imm_postindex(
            drcontext, opnd_create_reg(DR_REG_R2), opnd_create_reg(REG2),
            opnd_create_reg(DR_REG_SP), DISP);

        instrlist_append(ilist, nop);
        instrlist_append(ilist, ldr_pre);
        instrlist_append(ilist, ldr_post);
        instrlist_append(ilist, str_pre);
        instrlist_append(ilist, str_post);
        instrlist_append(ilist, ldp_pre);
        instrlist_append(ilist, ldp_post);
        instrlist_append(ilist, stp_pre);
        instrlist_append(ilist, stp_post);

        size_t offs_nop = 0;
        size_t offs_ldr_pre = offs_nop + instr_length(drcontext, nop);
        size_t offs_ldr_post = offs_ldr_pre + instr_length(drcontext, ldr_pre);
        size_t offs_str_pre = offs_ldr_post + instr_length(drcontext, ldr_post);
        size_t offs_str_post = offs_str_pre + instr_length(drcontext, str_pre);
        size_t offs_ldp_pre = offs_str_post + instr_length(drcontext, str_post);
        size_t offs_ldp_post = offs_ldp_pre + instr_length(drcontext, ldp_pre);
        size_t offs_stp_pre = offs_ldp_post + instr_length(drcontext, ldp_post);
        size_t offs_stp_post = offs_stp_pre + instr_length(drcontext, stp_pre);

        std::vector<offline_entry_t> raw;
        raw.push_back(make_header(OFFLINE_FILE_VERSION_ELIDE_AARCH64_SP - 1));
        raw.push_back(make_tid());
        raw.push_back(make_pid());
        raw.push_back(make_line_size());
        constexpr uint64_t TIME_VALUE = 0x0013000000000000;
        raw.push_back(make_timestamp(TIME_VALUE));
        raw.push_back(make_core());
        raw.push_back(make_block(offs_ldr_pre, 8));
        constexpr uint64_t BASE_ADDR = 0x1200;
        // This is a legacy trace: make sure raw2trace handles displacements and
        // the full set of addrs.
        raw.push_back(make_memref(BASE_ADDR + DISP));
        raw.push_back(make_memref(BASE_ADDR + DISP));
        raw.push_back(make_memref(BASE_ADDR + 3 * DISP));
        raw.push_back(make_memref(BASE_ADDR + 3 * DISP));
        raw.push_back(make_memref(BASE_ADDR + 5 * DISP));
        raw.push_back(make_memref(BASE_ADDR + 5 * DISP));
        raw.push_back(make_memref(BASE_ADDR + 7 * DISP));
        raw.push_back(make_memref(BASE_ADDR + 7 * DISP));
        raw.push_back(make_timestamp(TIME_VALUE));
        raw.push_back(make_core());
        raw.push_back(make_exit());

        std::vector<uint64_t> stats;
        std::vector<trace_entry_t> entries;
        if (!run_raw2trace(drcontext, raw, ilist, entries, &stats))
            return false;
        int idx = 0;
        if (!(check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
              check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
              check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER,
                          TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER,
                          TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                          TIME_VALUE) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_ldr_pre) &&
              check_entry(entries, idx, TRACE_TYPE_READ, -1, BASE_ADDR + DISP) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_ldr_post) &&
              check_entry(entries, idx, TRACE_TYPE_READ, -1, BASE_ADDR + DISP) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_str_pre) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, -1, BASE_ADDR + 3 * DISP) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_str_post) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, -1, BASE_ADDR + 3 * DISP) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_ldp_pre) &&
              check_entry(entries, idx, TRACE_TYPE_READ, -1, BASE_ADDR + 5 * DISP) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_ldp_post) &&
              check_entry(entries, idx, TRACE_TYPE_READ, -1, BASE_ADDR + 5 * DISP) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_stp_pre) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, -1, BASE_ADDR + 7 * DISP) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_stp_post) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, -1, BASE_ADDR + 7 * DISP) &&
              // Tail of trace.
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                          TIME_VALUE) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
              check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
              check_entry(entries, idx, TRACE_TYPE_FOOTER, -1)))
            return false;
    }
    return true;
#else
    return true;
#endif
}

// Tests an elided address whose base moved by more than 16 bits within its block.
bool
test_large_base_delta(void *drcontext)
{
#ifdef AARCH64
    std::cerr << "\n===============\nTesting a large base delta\n";
    instrlist_t *ilist = instrlist_create(drcontext);
    // Offset 0 would look like non-module code.
    instrlist_append(ilist, XINST_CREATE_nop(drcontext));
    size_t offs_block = instr_length(drcontext, instrlist_first(ilist));
    auto sp_reg = opnd_create_reg(DR_REG_XSP);
    // str REG2, [sp]
    instrlist_append(ilist,
                     XINST_CREATE_store(drcontext, OPND_CREATE_MEMPTR(DR_REG_XSP, 0),
                                        opnd_create_reg(REG2)));
    // 4080 is the largest 16-byte-aligned unshifted immediate. 9 of them move sp
    // 36720 bytes, past what 16 bits can hold.
    constexpr int SUB_COUNT = 9, SUB_IMM = 4080;
    for (int i = 0; i < SUB_COUNT; ++i) {
        // sub sp, sp, #4080
        instrlist_append(ilist,
                         XINST_CREATE_sub(drcontext, sp_reg, OPND_CREATE_INT(SUB_IMM)));
    }
    // str REG2, [sp, #8]
    instrlist_append(ilist,
                     XINST_CREATE_store(drcontext, OPND_CREATE_MEMPTR(DR_REG_XSP, 8),
                                        opnd_create_reg(REG2)));
    instrlist_append(ilist, XINST_CREATE_nop(drcontext));
    constexpr addr_t BASE = 0xfffff0001000;
    std::vector<offline_entry_t> raw = { make_header(),
                                         make_tid(),
                                         make_pid(),
                                         make_line_size(),
                                         make_timestamp(),
                                         make_core(),
                                         make_block(offs_block, SUB_COUNT + 3),
                                         make_memref(BASE),
                                         make_timestamp(),
                                         make_core(),
                                         make_exit() };
    std::vector<trace_entry_t> entries;
    if (!run_raw2trace(drcontext, raw, ilist, entries))
        return false;
    std::vector<addr_t> addrs;
    for (const auto &entry : entries) {
        if (entry.type == TRACE_TYPE_READ || entry.type == TRACE_TYPE_WRITE)
            addrs.push_back(entry.addr);
    }
    std::vector<addr_t> expect = { BASE, BASE - SUB_COUNT * SUB_IMM + 8 };
    CHECK(addrs == expect, "wrong address after a large base delta");
#endif
    return true;
}

bool
test_filter_endpoint(void *drcontext)
{
    std::cerr << "\n===============\nTesting a filter endpoint\n";
    instrlist_t *ilist = instrlist_create(drcontext);
    instr_t *nop = XINST_CREATE_nop(drcontext);
    instr_t *load =
        XINST_CREATE_load(drcontext, opnd_create_reg(REG1), OPND_CREATE_MEMPTR(REG1, 0));
    instrlist_append(ilist, nop);
    instrlist_append(ilist, load);
    size_t offs_nop = 0;
    size_t offs_load = offs_nop + instr_length(drcontext, nop);

    std::vector<offline_entry_t> raw;
    // This is a filtered trace that transitions to unfiltered.
    raw.push_back(make_header(OFFLINE_FILE_VERSION,
                              OFFLINE_FILE_TYPE_BIMODAL_FILTERED_WARMUP |
                                  OFFLINE_FILE_TYPE_IFILTERED |
                                  OFFLINE_FILE_TYPE_DFILTERED));
    raw.push_back(make_tid());
    raw.push_back(make_pid());
    raw.push_back(make_line_size());
    constexpr uint64_t TIME_VALUE = IF_X64_ELSE(0x0013000000000000, 0x13000000);
    raw.push_back(make_timestamp(TIME_VALUE));
    raw.push_back(make_core());
    constexpr uint64_t LOAD_ADDR = 0x1200;
    raw.push_back(make_block(offs_load, 1));
    raw.push_back(make_block(offs_load, 0));
    raw.push_back(make_meminfo(TRACE_TYPE_READ, sizeof(void *)));
    raw.push_back(make_memref(LOAD_ADDR));
    // Filtering ends.
    raw.push_back(make_marker(TRACE_MARKER_TYPE_FILTER_ENDPOINT, 0));
    // Now repeat the same PC to test i#8110.
    raw.push_back(make_block(offs_load, 1));
    raw.push_back(make_memref(LOAD_ADDR));
    raw.push_back(make_timestamp(TIME_VALUE));
    raw.push_back(make_core());
    raw.push_back(make_exit());

    std::vector<uint64_t> stats;
    std::vector<trace_entry_t> entries;
    if (!run_raw2trace(drcontext, raw, ilist, entries, &stats))
        return false;
    int idx = 0;
    return (
        check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
        check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER,
                    TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                    TIME_VALUE) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_load) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, 0, offs_load) &&
        check_entry(entries, idx, TRACE_TYPE_READ, sizeof(void *), LOAD_ADDR) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILTER_ENDPOINT) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_load) &&
        check_entry(entries, idx, TRACE_TYPE_READ, sizeof(void *), LOAD_ADDR) &&
        // Tail of trace.
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                    TIME_VALUE) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
        check_entry(entries, idx, TRACE_TYPE_FOOTER, -1));
}

bool
test_repstr_firstlast(void *drcontext)
{
    // The allasm-repstr-basic-counts and other tests running allasm_repstr
    // also help to test the use of un-expanded repstr storing the first
    // and last iteration addresses.
    // The burst_repstr test covers faults in unexpanded rep strings.
    // We limit this to 64-bit to avoid many ifdefs and complexity in the
    // 8-byte instructions.
#ifdef X86_64
    {
        std::cerr << "\n===============\nTesting repstr firstlast\n";
        instrlist_t *ilist = instrlist_create(drcontext);
        instr_t *nop = XINST_CREATE_nop(drcontext);
        // Test a one-memop instruction.
        instr_t *repsto_zero = INSTR_CREATE_rep_stos_4(drcontext);
        instr_t *repsto1 = INSTR_CREATE_rep_stos_1(drcontext);
        instr_t *repsto4 = INSTR_CREATE_rep_stos_4(drcontext);
        instr_t *repsto8 = INSTR_CREATE_rep_stos_8(drcontext);
        instr_t *repsto_back1 = INSTR_CREATE_rep_stos_1(drcontext);
        instr_t *repsto_back4 = INSTR_CREATE_rep_stos_4(drcontext);
        instr_t *repsto_back8 = INSTR_CREATE_rep_stos_8(drcontext);
        // Test a two-memop instruction.
        instr_t *repmov_zero = INSTR_CREATE_rep_movs_4(drcontext);
        instr_t *repmov1 = INSTR_CREATE_rep_movs_1(drcontext);
        instr_t *repmov4 = INSTR_CREATE_rep_movs_4(drcontext);
        instr_t *repmov8 = INSTR_CREATE_rep_movs_8(drcontext);
        instr_t *repmov_back1 = INSTR_CREATE_rep_movs_1(drcontext);
        // Include a cmps for a two-load test case.
        instr_t *repcmp_back4 = INSTR_CREATE_rep_cmps_4(drcontext);
        instr_t *repmov_back8 = INSTR_CREATE_rep_movs_8(drcontext);

        instrlist_append(ilist, nop);
        instrlist_append(ilist, repsto_zero);
        instrlist_append(ilist, repsto1);
        instrlist_append(ilist, repsto4);
        instrlist_append(ilist, repsto8);
        instrlist_append(ilist, repsto_back1);
        instrlist_append(ilist, repsto_back4);
        instrlist_append(ilist, repsto_back8);
        instrlist_append(ilist, repmov_zero);
        instrlist_append(ilist, repmov1);
        instrlist_append(ilist, repmov4);
        instrlist_append(ilist, repmov8);
        instrlist_append(ilist, repmov_back1);
        instrlist_append(ilist, repcmp_back4);
        instrlist_append(ilist, repmov_back8);

        size_t offs_nop = 0;
        size_t offs_repsto_zero = offs_nop + instr_length(drcontext, nop);
        size_t offs_repsto1 = offs_repsto_zero + instr_length(drcontext, repsto_zero);
        size_t offs_repsto4 = offs_repsto1 + instr_length(drcontext, repsto1);
        size_t offs_repsto8 = offs_repsto4 + instr_length(drcontext, repsto4);
        size_t offs_repsto_back1 = offs_repsto8 + instr_length(drcontext, repsto8);
        size_t offs_repsto_back4 =
            offs_repsto_back1 + instr_length(drcontext, repsto_back1);
        size_t offs_repsto_back8 =
            offs_repsto_back4 + instr_length(drcontext, repsto_back4);
        size_t offs_repmov_zero =
            offs_repsto_back8 + instr_length(drcontext, repsto_back8);
        size_t offs_repmov1 = offs_repmov_zero + instr_length(drcontext, repmov_zero);
        size_t offs_repmov4 = offs_repmov1 + instr_length(drcontext, repmov1);
        size_t offs_repmov8 = offs_repmov4 + instr_length(drcontext, repmov4);
        size_t offs_repmov_back1 = offs_repmov8 + instr_length(drcontext, repmov8);
        size_t offs_repcmp_back4 =
            offs_repmov_back1 + instr_length(drcontext, repmov_back1);
        size_t offs_repmov_back8 =
            offs_repcmp_back4 + instr_length(drcontext, repcmp_back4);

        std::vector<offline_entry_t> raw;
        raw.push_back(make_header());
        raw.push_back(make_tid());
        raw.push_back(make_pid());
        raw.push_back(make_line_size());
        constexpr uint64_t TIME_VALUE = 0x0013000000000000;
        raw.push_back(make_timestamp(TIME_VALUE));
        raw.push_back(make_core());
        constexpr uint64_t START_ADDR = 0x1200;
        // Test multiple repstr in one block.
        raw.push_back(make_block(offs_repsto_zero, 4));
        // repsto_zero:
        raw.push_back(make_memref(START_ADDR));
        raw.push_back(make_memref(START_ADDR));
        // repsto1:
        raw.push_back(make_memref(START_ADDR));
        raw.push_back(make_memref(START_ADDR + 4)); // 4 iters.
        // repsto4:
        raw.push_back(make_memref(START_ADDR));
        raw.push_back(make_memref(START_ADDR + 4)); // 1 iter.
        // repsto8:
        raw.push_back(make_memref(START_ADDR));
        raw.push_back(make_memref(START_ADDR + 16)); // 2 iters.
        // repsto_back1:
        raw.push_back(make_block(offs_repsto_back1, 3));
        raw.push_back(make_memref(START_ADDR));
        raw.push_back(make_memref(START_ADDR - 4)); // 4 iters.
        // repsto_back4:
        raw.push_back(make_memref(START_ADDR));
        raw.push_back(make_memref(START_ADDR - 4)); // 1 iter.
        // repsto_back8:
        raw.push_back(make_memref(START_ADDR));
        raw.push_back(make_memref(START_ADDR - 16)); // 2 iters.
        // repmov_zero:
        constexpr uint64_t START_ADDR2 = 0x9200;
        raw.push_back(make_block(offs_repmov_zero, 4));
        raw.push_back(make_memref(START_ADDR));
        raw.push_back(make_memref(START_ADDR2));
        raw.push_back(make_memref(START_ADDR));
        raw.push_back(make_memref(START_ADDR2));
        // repmov1:
        raw.push_back(make_memref(START_ADDR));
        raw.push_back(make_memref(START_ADDR2));
        raw.push_back(make_memref(START_ADDR + 4)); // 4 iters.
        raw.push_back(make_memref(START_ADDR2 + 4));
        // repmov4:
        raw.push_back(make_memref(START_ADDR));
        raw.push_back(make_memref(START_ADDR2));
        raw.push_back(make_memref(START_ADDR + 4)); // 1 iter.
        raw.push_back(make_memref(START_ADDR2 + 4));
        // repmov8:
        raw.push_back(make_memref(START_ADDR));
        raw.push_back(make_memref(START_ADDR2));
        raw.push_back(make_memref(START_ADDR + 16)); // 2 iters.
        raw.push_back(make_memref(START_ADDR2 + 16));
        // repmov_back1:
        raw.push_back(make_block(offs_repmov_back1, 3));
        raw.push_back(make_memref(START_ADDR));
        raw.push_back(make_memref(START_ADDR2));
        raw.push_back(make_memref(START_ADDR - 4)); // 4 iters.
        raw.push_back(make_memref(START_ADDR2 - 4));
        // repcmp_back4:
        raw.push_back(make_memref(START_ADDR));
        raw.push_back(make_memref(START_ADDR2));
        raw.push_back(make_memref(START_ADDR - 4)); // 1 iter.
        raw.push_back(make_memref(START_ADDR2 - 4));
        // repmov_back8:
        raw.push_back(make_memref(START_ADDR));
        raw.push_back(make_memref(START_ADDR2));
        raw.push_back(make_memref(START_ADDR - 16)); // 2 iters.
        raw.push_back(make_memref(START_ADDR2 - 16));
        raw.push_back(make_timestamp(TIME_VALUE));
        raw.push_back(make_core());
        raw.push_back(make_exit());

        std::vector<uint64_t> stats;
        std::vector<trace_entry_t> entries;
        if (!run_raw2trace(drcontext, raw, ilist, entries, &stats))
            return false;
        int idx = 0;
        if (!(check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
              check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
              check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER,
                          TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER,
                          TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                          TIME_VALUE) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
              // Entries for "rep stos" variants.
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR_REPEATED, -1,
                          offs_repsto_zero) &&
              // There should be no memref records for zero iters.
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR_REPEATED, -1, offs_repsto1) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, 1, START_ADDR) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, 1, START_ADDR + 1) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, 1, START_ADDR + 2) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, 1, START_ADDR + 3) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR_REPEATED, -1, offs_repsto4) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, 4, START_ADDR) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR_REPEATED, -1, offs_repsto8) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, 8, START_ADDR) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, 8, START_ADDR + 8) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR_REPEATED, -1,
                          offs_repsto_back1) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, 1, START_ADDR) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, 1, START_ADDR - 1) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, 1, START_ADDR - 2) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, 1, START_ADDR - 3) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR_REPEATED, -1,
                          offs_repsto_back4) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, 4, START_ADDR) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR_REPEATED, -1,
                          offs_repsto_back8) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, 8, START_ADDR) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, 8, START_ADDR - 8) &&
              // Entries for "rep movs" variants.
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR_REPEATED, -1,
                          offs_repmov_zero) &&
              // There should be no memref records for zero iters.
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR_REPEATED, -1, offs_repmov1) &&
              check_entry(entries, idx, TRACE_TYPE_READ, 1, START_ADDR) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, 1, START_ADDR2) &&
              check_entry(entries, idx, TRACE_TYPE_READ, 1, START_ADDR + 1) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, 1, START_ADDR2 + 1) &&
              check_entry(entries, idx, TRACE_TYPE_READ, 1, START_ADDR + 2) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, 1, START_ADDR2 + 2) &&
              check_entry(entries, idx, TRACE_TYPE_READ, 1, START_ADDR + 3) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, 1, START_ADDR2 + 3) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR_REPEATED, -1, offs_repmov4) &&
              check_entry(entries, idx, TRACE_TYPE_READ, 4, START_ADDR) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, 4, START_ADDR2) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR_REPEATED, -1, offs_repmov8) &&
              check_entry(entries, idx, TRACE_TYPE_READ, 8, START_ADDR) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, 8, START_ADDR2) &&
              check_entry(entries, idx, TRACE_TYPE_READ, 8, START_ADDR + 8) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, 8, START_ADDR2 + 8) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR_REPEATED, -1,
                          offs_repmov_back1) &&
              check_entry(entries, idx, TRACE_TYPE_READ, 1, START_ADDR) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, 1, START_ADDR2) &&
              check_entry(entries, idx, TRACE_TYPE_READ, 1, START_ADDR - 1) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, 1, START_ADDR2 - 1) &&
              check_entry(entries, idx, TRACE_TYPE_READ, 1, START_ADDR - 2) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, 1, START_ADDR2 - 2) &&
              check_entry(entries, idx, TRACE_TYPE_READ, 1, START_ADDR - 3) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, 1, START_ADDR2 - 3) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR_REPEATED, -1,
                          offs_repcmp_back4) &&
              check_entry(entries, idx, TRACE_TYPE_READ, 4, START_ADDR) &&
              // Note the 2nd load.
              check_entry(entries, idx, TRACE_TYPE_READ, 4, START_ADDR2) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR_REPEATED, -1,
                          offs_repmov_back8) &&
              check_entry(entries, idx, TRACE_TYPE_READ, 8, START_ADDR) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, 8, START_ADDR2) &&
              check_entry(entries, idx, TRACE_TYPE_READ, 8, START_ADDR - 8) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, 8, START_ADDR2 - 8) &&
              // Tail of trace.
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                          TIME_VALUE) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
              check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
              check_entry(entries, idx, TRACE_TYPE_FOOTER, -1)))
            return false;
    }
    {
        std::cerr << "\n===============\nTesting legacy repstr\n";
        instrlist_t *ilist = instrlist_create(drcontext);
        instr_t *nop = XINST_CREATE_nop(drcontext);
        instr_t *repsto = INSTR_CREATE_rep_stos_4(drcontext);
        instrlist_append(ilist, nop);
        instrlist_append(ilist, repsto);
        size_t offs_nop = 0;
        size_t offs_repsto = offs_nop + instr_length(drcontext, nop);

        std::vector<offline_entry_t> raw;
        // Set a version without the repstr first-last scheme.
        raw.push_back(make_header(OFFLINE_FILE_VERSION_REPSTR_LOOP - 1));
        raw.push_back(make_tid());
        raw.push_back(make_pid());
        raw.push_back(make_line_size());
        constexpr uint64_t TIME_VALUE = 0x0013000000000000;
        raw.push_back(make_timestamp(TIME_VALUE));
        raw.push_back(make_core());
        constexpr uint64_t START_ADDR = 0x1200;
        raw.push_back(make_block(offs_repsto, 1));
        raw.push_back(make_memref(START_ADDR));
        // Make sure raw2trace handles the old expanded format.
        raw.push_back(make_block(offs_repsto, 1));
        raw.push_back(make_memref(START_ADDR + 4));
        raw.push_back(make_block(offs_repsto, 1));
        raw.push_back(make_memref(START_ADDR + 8));
        raw.push_back(make_timestamp(TIME_VALUE));
        raw.push_back(make_core());
        raw.push_back(make_exit());

        std::vector<uint64_t> stats;
        std::vector<trace_entry_t> entries;
        if (!run_raw2trace(drcontext, raw, ilist, entries, &stats))
            return false;
        int idx = 0;
        if (!(check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
              check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
              check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER,
                          TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER,
                          TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                          TIME_VALUE) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR_REPEATED, -1, offs_repsto) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, 4, START_ADDR) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, 4, START_ADDR + 4) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, 4, START_ADDR + 8) &&
              // Tail of trace.
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                          TIME_VALUE) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
              check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
              check_entry(entries, idx, TRACE_TYPE_FOOTER, -1)))
            return false;
    }
    {
        std::cerr << "\n===============\nTesting legacy filtered repstr\n";
        instrlist_t *ilist = instrlist_create(drcontext);
        instr_t *nop = XINST_CREATE_nop(drcontext);
        instr_t *repsto = INSTR_CREATE_rep_stos_4(drcontext);
        instrlist_append(ilist, nop);
        instrlist_append(ilist, repsto);
        size_t offs_nop = 0;
        size_t offs_repsto = offs_nop + instr_length(drcontext, nop);

        std::vector<offline_entry_t> raw;
        // This is a legacy filtered trace, so it won't use the repstr first-last scheme.
        raw.push_back(make_header(OFFLINE_FILE_VERSION_REPSTR_LOOP_ALL - 1,
                                  OFFLINE_FILE_TYPE_DFILTERED));
        raw.push_back(make_tid());
        raw.push_back(make_pid());
        raw.push_back(make_line_size());
        constexpr uint64_t TIME_VALUE = 0x0013000000000000;
        raw.push_back(make_timestamp(TIME_VALUE));
        raw.push_back(make_core());
        constexpr uint64_t START_ADDR = 0x1200;
        raw.push_back(make_block(offs_repsto, 1));
        raw.push_back(make_memref(START_ADDR));
        // Make sure raw2trace handles the old expanded format.
        raw.push_back(make_block(offs_repsto, 1));
        raw.push_back(make_memref(START_ADDR + 4));
        raw.push_back(make_block(offs_repsto, 1));
        raw.push_back(make_memref(START_ADDR + 8));
        raw.push_back(make_timestamp(TIME_VALUE));
        raw.push_back(make_core());
        raw.push_back(make_exit());

        std::vector<uint64_t> stats;
        std::vector<trace_entry_t> entries;
        if (!run_raw2trace(drcontext, raw, ilist, entries, &stats))
            return false;
        int idx = 0;
        if (!(check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
              check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
              check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER,
                          TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER,
                          TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                          TIME_VALUE) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR_REPEATED, -1, offs_repsto) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, 4, START_ADDR) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, 4, START_ADDR + 4) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, 4, START_ADDR + 8) &&
              // Tail of trace.
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                          TIME_VALUE) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
              check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
              check_entry(entries, idx, TRACE_TYPE_FOOTER, -1)))
            return false;
    }
    {
        std::cerr << "\n===============\nTesting filtered repstr\n";
        instrlist_t *ilist = instrlist_create(drcontext);
        instr_t *nop = XINST_CREATE_nop(drcontext);
        instr_t *repsto = INSTR_CREATE_rep_stos_4(drcontext);
        instrlist_append(ilist, nop);
        instrlist_append(ilist, repsto);
        size_t offs_nop = 0;
        size_t offs_repsto = offs_nop + instr_length(drcontext, nop);

        std::vector<offline_entry_t> raw;
        raw.push_back(make_header(OFFLINE_FILE_VERSION, OFFLINE_FILE_TYPE_DFILTERED));
        raw.push_back(make_tid());
        raw.push_back(make_pid());
        raw.push_back(make_line_size());
        constexpr uint64_t TIME_VALUE = 0x0013000000000000;
        raw.push_back(make_timestamp(TIME_VALUE));
        raw.push_back(make_core());
        constexpr uint64_t START_ADDR = 0x1200;
        raw.push_back(make_block(offs_repsto, 1));
        raw.push_back(make_memref(START_ADDR));
        raw.push_back(make_memref(START_ADDR + 4));
        raw.push_back(make_memref(START_ADDR + 8));
        raw.push_back(make_timestamp(TIME_VALUE));
        raw.push_back(make_core());
        raw.push_back(make_exit());

        std::vector<uint64_t> stats;
        std::vector<trace_entry_t> entries;
        if (!run_raw2trace(drcontext, raw, ilist, entries, &stats))
            return false;
        int idx = 0;
        if (!(check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
              check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
              check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER,
                          TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER,
                          TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                          TIME_VALUE) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR_REPEATED, -1, offs_repsto) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, 4, START_ADDR) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, 4, START_ADDR + 4) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, 4, START_ADDR + 8) &&
              // Tail of trace.
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                          TIME_VALUE) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
              check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
              check_entry(entries, idx, TRACE_TYPE_FOOTER, -1)))
            return false;
    }
    {
        std::cerr << "\n===============\nTesting legacy start-filtered repstr\n";
        instrlist_t *ilist = instrlist_create(drcontext);
        instr_t *nop = XINST_CREATE_nop(drcontext);
        instr_t *nop2 = XINST_CREATE_nop(drcontext);
        instr_t *repsto = INSTR_CREATE_rep_stos_4(drcontext);
        instrlist_append(ilist, nop);
        instrlist_append(ilist, nop2);
        instrlist_append(ilist, repsto);
        size_t offs_nop = 0;
        size_t offs_nop2 = offs_nop + instr_length(drcontext, nop);
        size_t offs_repsto = offs_nop2 + instr_length(drcontext, nop2);

        std::vector<offline_entry_t> raw;
        // This is a filtered trace that transitions to unfiltered.
        // As it is a legacy version, it won't use the repstr first-last scheme.
        raw.push_back(make_header(OFFLINE_FILE_VERSION_REPSTR_LOOP_ALL - 1,
                                  OFFLINE_FILE_TYPE_BIMODAL_FILTERED_WARMUP |
                                      OFFLINE_FILE_TYPE_DFILTERED));
        raw.push_back(make_tid());
        raw.push_back(make_pid());
        raw.push_back(make_line_size());
        constexpr uint64_t TIME_VALUE = 0x0013000000000000;
        raw.push_back(make_timestamp(TIME_VALUE));
        raw.push_back(make_core());
        constexpr uint64_t START_ADDR = 0x1200;
        raw.push_back(make_block(offs_repsto, 1));
        raw.push_back(make_memref(START_ADDR));
        // Make sure raw2trace handles the old expanded format.
        raw.push_back(make_block(offs_repsto, 1));
        raw.push_back(make_memref(START_ADDR + 4));
        raw.push_back(make_block(offs_repsto, 1));
        raw.push_back(make_memref(START_ADDR + 8));
        // Check again after the endpoint marker.
        raw.push_back(make_marker(TRACE_MARKER_TYPE_FILTER_ENDPOINT, 0));
        // We can't point at offs_repsto again as raw2trace will use
        // a nofetch entry since the prior instr was a repstr (as part
        // of its code to handle TRACE_TYPE_INSTR_MAYBE_FETCH).
        // In real code there would be other code in between.
        // On that note: could there be a mode transition to the filter
        // endpoint mid-repstr-loop when expanded b/c each iter is a bb
        // and the mode checks are at bb boundaries? Even if so, we plan to
        // drop support for expanded so we do not try to fix any issue there.
        raw.push_back(make_block(offs_nop2, 2));
        raw.push_back(make_memref(START_ADDR));
        raw.push_back(make_block(offs_repsto, 1));
        raw.push_back(make_memref(START_ADDR + 4));
        raw.push_back(make_block(offs_repsto, 1));
        raw.push_back(make_memref(START_ADDR + 8));
        raw.push_back(make_timestamp(TIME_VALUE));
        raw.push_back(make_core());
        raw.push_back(make_exit());

        std::vector<uint64_t> stats;
        std::vector<trace_entry_t> entries;
        if (!run_raw2trace(drcontext, raw, ilist, entries, &stats))
            return false;
        int idx = 0;
        if (!(check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
              check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
              check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER,
                          TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER,
                          TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                          TIME_VALUE) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR_REPEATED, -1, offs_repsto) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, 4, START_ADDR) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, 4, START_ADDR + 4) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, 4, START_ADDR + 8) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER,
                          TRACE_MARKER_TYPE_FILTER_ENDPOINT) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_nop2) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR_REPEATED, -1, offs_repsto) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, 4, START_ADDR) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, 4, START_ADDR + 4) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, 4, START_ADDR + 8) &&
              // Tail of trace.
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                          TIME_VALUE) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
              check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
              check_entry(entries, idx, TRACE_TYPE_FOOTER, -1)))
            return false;
    }
    {
        std::cerr << "\n===============\nTesting start-filtered repstr\n";
        instrlist_t *ilist = instrlist_create(drcontext);
        instr_t *nop = XINST_CREATE_nop(drcontext);
        instr_t *repsto = INSTR_CREATE_rep_stos_4(drcontext);
        instr_t *repsto2 = INSTR_CREATE_rep_stos_4(drcontext);
        instrlist_append(ilist, nop);
        instrlist_append(ilist, repsto);
        instrlist_append(ilist, repsto2);
        size_t offs_nop = 0;
        size_t offs_repsto = offs_nop + instr_length(drcontext, nop);
        size_t offs_repsto2 = offs_repsto + instr_length(drcontext, repsto);

        std::vector<offline_entry_t> raw;
        // This is a filtered trace that transitions to unfiltered.
        raw.push_back(make_header(OFFLINE_FILE_VERSION,
                                  OFFLINE_FILE_TYPE_BIMODAL_FILTERED_WARMUP |
                                      OFFLINE_FILE_TYPE_DFILTERED));
        raw.push_back(make_tid());
        raw.push_back(make_pid());
        raw.push_back(make_line_size());
        constexpr uint64_t TIME_VALUE = 0x0013000000000000;
        raw.push_back(make_timestamp(TIME_VALUE));
        raw.push_back(make_core());
        constexpr uint64_t START_ADDR = 0x1200;
        raw.push_back(make_block(offs_repsto, 1));
        raw.push_back(make_memref(START_ADDR));
        raw.push_back(make_memref(START_ADDR + 4));
        raw.push_back(make_memref(START_ADDR + 8));
        // Check again after the endpoint marker.
        raw.push_back(make_marker(TRACE_MARKER_TYPE_FILTER_ENDPOINT, 0));
        // Test back-to-back rep string.
        raw.push_back(make_block(offs_repsto2, 1));
        raw.push_back(make_memref(START_ADDR));
        raw.push_back(make_memref(START_ADDR + 4));
        raw.push_back(make_memref(START_ADDR + 8));
        raw.push_back(make_timestamp(TIME_VALUE));
        raw.push_back(make_core());
        raw.push_back(make_exit());

        std::vector<uint64_t> stats;
        std::vector<trace_entry_t> entries;
        if (!run_raw2trace(drcontext, raw, ilist, entries, &stats))
            return false;
        int idx = 0;
        if (!(check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
              check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
              check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER,
                          TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER,
                          TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                          TIME_VALUE) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR_REPEATED, -1, offs_repsto) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, 4, START_ADDR) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, 4, START_ADDR + 4) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, 4, START_ADDR + 8) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER,
                          TRACE_MARKER_TYPE_FILTER_ENDPOINT) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR_REPEATED, -1, offs_repsto2) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, 4, START_ADDR) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, 4, START_ADDR + 4) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, 4, START_ADDR + 8) &&
              // Tail of trace.
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                          TIME_VALUE) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
              check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
              check_entry(entries, idx, TRACE_TYPE_FOOTER, -1)))
            return false;
    }
    return true;
#else
    return true;
#endif
}

bool
test_gpr_elision(void *drcontext)
{
    // Test generalized GPR add/sub/lea/pre-index/post-index elision.
    // Our main test is in burst_traceopts as an end-to-end test ensuring
    // results match with and without elision turned on.
    // This is a secondary sanity test.
    {
        std::cerr << "\n===============\nTesting GPR-modified elision\n";
        instrlist_t *ilist = instrlist_create(drcontext);
        instr_t *nop = XINST_CREATE_nop(drcontext);
        // Test a base reg modification before any elision: ensure we ignore it.
        instr_t *add1 =
            XINST_CREATE_add(drcontext, opnd_create_reg(REG1), OPND_CREATE_INT16(24));
        constexpr int LOAD_DISP = 8;
        instr_t *load = XINST_CREATE_load(drcontext, opnd_create_reg(REG2),
                                          OPND_CREATE_MEMPTR(REG1, LOAD_DISP));
        constexpr int SUB_VALUE = 24;
        instr_t *sub = XINST_CREATE_sub(drcontext, opnd_create_reg(REG1),
                                        OPND_CREATE_INT16(SUB_VALUE));
        constexpr int STORE_DISP = -16;
        instr_t *store1 = XINST_CREATE_store(
            drcontext, OPND_CREATE_MEMPTR(REG1, STORE_DISP), opnd_create_reg(REG2));
        // Stop the elision chain by adding a non-immed.
        instr_t *blocker =
            XINST_CREATE_add(drcontext, opnd_create_reg(REG1), opnd_create_reg(REG2));
        // Now start it again.
        constexpr int STORE_DISP2 = 16;
        instr_t *store2 = XINST_CREATE_store(
            drcontext, OPND_CREATE_MEMPTR(REG1, STORE_DISP2), opnd_create_reg(REG2));
        constexpr int ADD_VALUE = 42;
        instr_t *add2 = XINST_CREATE_add(drcontext, opnd_create_reg(REG1),
                                         OPND_CREATE_INT16(ADD_VALUE));
        instr_t *store3 = XINST_CREATE_store(
            drcontext, OPND_CREATE_MEMPTR(REG1, STORE_DISP), opnd_create_reg(REG2));

        instrlist_append(ilist, nop);
        instrlist_append(ilist, add1);
        instrlist_append(ilist, load);
        instrlist_append(ilist, sub);
        instrlist_append(ilist, store1);
        instrlist_append(ilist, blocker);
        instrlist_append(ilist, store2);
        instrlist_append(ilist, add2);
        instrlist_append(ilist, store3);

        size_t offs_nop = 0;
        size_t offs_add1 = offs_nop + instr_length(drcontext, nop);
        size_t offs_load = offs_add1 + instr_length(drcontext, add1);
        size_t offs_sub = offs_load + instr_length(drcontext, load);
        size_t offs_store1 = offs_sub + instr_length(drcontext, sub);
        size_t offs_blocker = offs_store1 + instr_length(drcontext, store1);
        size_t offs_store2 = offs_blocker + instr_length(drcontext, blocker);
        size_t offs_add2 = offs_store2 + instr_length(drcontext, store2);
        size_t offs_store3 = offs_add2 + instr_length(drcontext, add2);

        std::vector<offline_entry_t> raw;
        raw.push_back(make_header());
        raw.push_back(make_tid());
        raw.push_back(make_pid());
        raw.push_back(make_line_size());
        constexpr addr_t TIME_VALUE = IF_X64_ELSE(0x0013000000000000, 0x13000000);
        raw.push_back(make_timestamp(TIME_VALUE));
        raw.push_back(make_core());
        raw.push_back(make_block(offs_add1, 8));
        constexpr uint64_t BASE_ADDR = 0x1200;
        raw.push_back(make_memref(BASE_ADDR));
        // The 2nd chain as noted above.
        constexpr uint64_t BASE_ADDR2 = BASE_ADDR - SUB_VALUE;
        raw.push_back(make_memref(BASE_ADDR2));
        raw.push_back(make_timestamp(TIME_VALUE));
        raw.push_back(make_core());
        raw.push_back(make_exit());

        std::vector<uint64_t> stats;
        std::vector<trace_entry_t> entries;
        if (!run_raw2trace(drcontext, raw, ilist, entries, &stats))
            return false;
        int idx = 0;
        if (!(check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
              check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
              check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER,
                          TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER,
                          TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                          TIME_VALUE) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_add1) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_load) &&
              check_entry(entries, idx, TRACE_TYPE_READ, -1, BASE_ADDR + LOAD_DISP) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_sub) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_store1) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, -1,
                          BASE_ADDR - SUB_VALUE + STORE_DISP) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_blocker) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_store2) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, -1,
                          BASE_ADDR - SUB_VALUE + STORE_DISP2) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_add2) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_store3) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, -1,
                          BASE_ADDR2 + ADD_VALUE + STORE_DISP) &&
              // Tail of trace.
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                          TIME_VALUE) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
              check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
              check_entry(entries, idx, TRACE_TYPE_FOOTER, -1)))
            return false;
    }
#ifdef AARCH64
    {
        std::cerr << "\n===============\nTesting pre-and-post-indexed GPR elision\n";
        instrlist_t *ilist = instrlist_create(drcontext);
        instr_t *nop = XINST_CREATE_nop(drcontext);
        constexpr int DISP = 32;
        instr_t *ldr_pre = INSTR_CREATE_ldr_imm_preindex(drcontext, opnd_create_reg(REG2),
                                                         opnd_create_reg(REG1), DISP);
        instr_t *ldr_post = INSTR_CREATE_ldr_imm_postindex(
            drcontext, opnd_create_reg(REG2), opnd_create_reg(REG1), DISP);
        instr_t *str_pre = INSTR_CREATE_str_imm_preindex(drcontext, opnd_create_reg(REG2),
                                                         opnd_create_reg(REG1), DISP);
        instr_t *str_post = INSTR_CREATE_str_imm_postindex(
            drcontext, opnd_create_reg(REG2), opnd_create_reg(REG1), DISP);
        instr_t *ldp_pre = INSTR_CREATE_ldp_imm_preindex(
            drcontext, opnd_create_reg(DR_REG_R2), opnd_create_reg(REG2),
            opnd_create_reg(REG1), DISP);
        instr_t *ldp_post = INSTR_CREATE_ldp_imm_postindex(
            drcontext, opnd_create_reg(DR_REG_R2), opnd_create_reg(REG2),
            opnd_create_reg(REG1), DISP);
        instr_t *stp_pre = INSTR_CREATE_stp_imm_preindex(
            drcontext, opnd_create_reg(DR_REG_R2), opnd_create_reg(REG2),
            opnd_create_reg(REG1), DISP);
        instr_t *stp_post = INSTR_CREATE_stp_imm_postindex(
            drcontext, opnd_create_reg(DR_REG_R2), opnd_create_reg(REG2),
            opnd_create_reg(REG1), DISP);
        // Ensure a load into a base reg by a post-indexed instr blocks elision.
        instr_t *ldp_post_mod = INSTR_CREATE_ldp_imm_postindex(
            drcontext, opnd_create_reg(DR_REG_R2), opnd_create_reg(REG1),
            opnd_create_reg(REG2), DISP);
        instr_t *stp_post2 = INSTR_CREATE_stp_imm_postindex(
            drcontext, opnd_create_reg(DR_REG_R2), opnd_create_reg(REG2),
            opnd_create_reg(REG1), DISP);

        instrlist_append(ilist, nop);
        instrlist_append(ilist, ldr_pre);
        instrlist_append(ilist, ldr_post);
        instrlist_append(ilist, str_pre);
        instrlist_append(ilist, str_post);
        instrlist_append(ilist, ldp_pre);
        instrlist_append(ilist, ldp_post);
        instrlist_append(ilist, stp_pre);
        instrlist_append(ilist, stp_post);
        instrlist_append(ilist, ldp_post_mod);
        instrlist_append(ilist, stp_post2);

        size_t offs_nop = 0;
        size_t offs_ldr_pre = offs_nop + instr_length(drcontext, nop);
        size_t offs_ldr_post = offs_ldr_pre + instr_length(drcontext, ldr_pre);
        size_t offs_str_pre = offs_ldr_post + instr_length(drcontext, ldr_post);
        size_t offs_str_post = offs_str_pre + instr_length(drcontext, str_pre);
        size_t offs_ldp_pre = offs_str_post + instr_length(drcontext, str_post);
        size_t offs_ldp_post = offs_ldp_pre + instr_length(drcontext, ldp_pre);
        size_t offs_stp_pre = offs_ldp_post + instr_length(drcontext, ldp_post);
        size_t offs_stp_post = offs_stp_pre + instr_length(drcontext, stp_pre);
        size_t offs_ldp_post_mod = offs_stp_post + instr_length(drcontext, stp_post);
        size_t offs_stp_post2 = offs_ldp_post_mod + instr_length(drcontext, ldp_post_mod);

        std::vector<offline_entry_t> raw;
        raw.push_back(make_header());
        raw.push_back(make_tid());
        raw.push_back(make_pid());
        raw.push_back(make_line_size());
        constexpr uint64_t TIME_VALUE = 0x0013000000000000;
        raw.push_back(make_timestamp(TIME_VALUE));
        raw.push_back(make_core());
        raw.push_back(make_block(offs_ldr_pre, 10));
        // The first load's address.
        constexpr uint64_t BASE_ADDR = 0x1200;
        raw.push_back(make_memref(BASE_ADDR));
        // The ldp_post_mod blocked elision so it and the final store are here.
        constexpr uint64_t BLOCK_ADDR = 0x2200;
        raw.push_back(make_memref(BLOCK_ADDR));
        constexpr uint64_t BASE_ADDR2 = 0x3200;
        raw.push_back(make_memref(BASE_ADDR2));
        raw.push_back(make_timestamp(TIME_VALUE));
        raw.push_back(make_core());
        raw.push_back(make_exit());

        std::vector<uint64_t> stats;
        std::vector<trace_entry_t> entries;
        if (!run_raw2trace(drcontext, raw, ilist, entries, &stats))
            return false;
        int idx = 0;
        if (!(check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
              check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
              check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER,
                          TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER,
                          TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                          TIME_VALUE) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_ldr_pre) &&
              check_entry(entries, idx, TRACE_TYPE_READ, -1, BASE_ADDR + DISP) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_ldr_post) &&
              check_entry(entries, idx, TRACE_TYPE_READ, -1, BASE_ADDR + DISP) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_str_pre) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, -1, BASE_ADDR + 3 * DISP) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_str_post) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, -1, BASE_ADDR + 3 * DISP) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_ldp_pre) &&
              check_entry(entries, idx, TRACE_TYPE_READ, -1, BASE_ADDR + 5 * DISP) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_ldp_post) &&
              check_entry(entries, idx, TRACE_TYPE_READ, -1, BASE_ADDR + 5 * DISP) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_stp_pre) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, -1, BASE_ADDR + 7 * DISP) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_stp_post) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, -1, BASE_ADDR + 7 * DISP) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_ldp_post_mod) &&
              check_entry(entries, idx, TRACE_TYPE_READ, -1, BLOCK_ADDR) &&
              check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
              check_entry(entries, idx, TRACE_TYPE_INSTR, -1, offs_stp_post2) &&
              check_entry(entries, idx, TRACE_TYPE_WRITE, -1, BASE_ADDR2) &&
              // Tail of trace.
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                          TIME_VALUE) &&
              check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
              check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
              check_entry(entries, idx, TRACE_TYPE_FOOTER, -1)))
            return false;
    }
#endif
    return true;
}

static void
write_v2p_tracefs_event(std::ostream &out, uint64_t ts, uint64_t va, uint64_t pa,
                        uint64_t pages, v2p_tracefs_event_type_t type)
{
    v2p_tracefs_event_t ev = { ts, va, pa, pages, type };
    out.write(reinterpret_cast<const char *>(&ev), sizeof(ev));
}

// Verifies v2p.bin marker injection at page_size (tested at 4 KB and 64 KB) across
// multiple raw buffers and archive chunks (2 instructions per chunk).
static bool
test_v2p_tracefs_markers_for_page_size(void *drcontext, uint64_t page_size)
{
    std::cerr << "\n===============\nTesting v2p.bin marker injection (page_size="
              << page_size << ")\n";
    instrlist_t *ilist = instrlist_create(drcontext);
    instr_t *nop = XINST_CREATE_nop(drcontext);
    instr_t *load =
        XINST_CREATE_load(drcontext, opnd_create_reg(REG1), OPND_CREATE_MEMPTR(REG2, 0));
    instr_t *jump_reg = XINST_CREATE_jump_reg(drcontext, opnd_create_reg(REG1));
    instrlist_append(ilist, nop);
    instrlist_append(ilist, load);
    instrlist_append(ilist, jump_reg);
    size_t offs_nop = 0;
    size_t offs_load = offs_nop + instr_length(drcontext, nop);
    size_t offs_jump_reg = offs_load + instr_length(drcontext, load);

    constexpr size_t CODE_PAGE_IDX = 32;
    constexpr size_t DATA_PAGE_IDX = 64;
    constexpr size_t FAULT_PAGE_IDX = 96;
    constexpr size_t FUTURE_PAGE_IDX = 88;
    constexpr addr_t DATA_PAGE_OFFS = 0x18;
    constexpr addr_t FAULT_PAGE_OFFS = 0x24;
    constexpr addr_t FUTURE_PAGE_OFFS = 0x20;
    constexpr size_t STRADDLE_TAIL_BYTES = 2;

    const uint64_t THP_PAGES = page_size / sizeof(uint64_t);
    const addr_t THP_BASE_VPAGE = static_cast<addr_t>(THP_PAGES * page_size);
    const addr_t CODE_VPAGE =
        static_cast<addr_t>(THP_BASE_VPAGE + CODE_PAGE_IDX * page_size);
    const addr_t DATA_VPAGE =
        static_cast<addr_t>(THP_BASE_VPAGE + DATA_PAGE_IDX * page_size);
    const addr_t FAULT_VPAGE =
        static_cast<addr_t>(THP_BASE_VPAGE + FAULT_PAGE_IDX * page_size);
    const addr_t DATA_ADDR = DATA_VPAGE + DATA_PAGE_OFFS;
    const addr_t FAULT_ADDR = FAULT_VPAGE + FAULT_PAGE_OFFS;
    const addr_t STRADDLE_ADDR =
        static_cast<addr_t>(DATA_VPAGE + page_size - STRADDLE_TAIL_BYTES);
    // On 64-bit, give FUTURE_VPAGE top-byte tag bits matching OFFLINE_TYPE_TIMESTAMP
    // (with 0xff in bits 48..55 as a valid tagged address) to test that raw
    // timestamp lookahead does not mistake tagged addresses for timestamps.
    const addr_t FUTURE_TAG =
        IF_X64_ELSE((static_cast<addr_t>(OFFLINE_TYPE_TIMESTAMP) << 61) |
                        (static_cast<addr_t>(0xff) << 48),
                    0);
    const addr_t FUTURE_VPAGE = static_cast<addr_t>(
        FUTURE_TAG | (2 * THP_BASE_VPAGE + FUTURE_PAGE_IDX * page_size));
    const addr_t FUTURE_ADDR = FUTURE_VPAGE + FUTURE_PAGE_OFFS;

    constexpr uint64_t PFN_CODE_INIT = 0x100;
    constexpr uint64_t PFN_DATA_INIT = 0x200;
    constexpr uint64_t PFN_DATA_COW = 0x300;
    constexpr uint64_t PFN_FAULT = 0x400;
    const uint64_t PFN_THP_BASE = THP_PAGES;
    const uint64_t PFN_FUTURE = 2 * THP_PAGES + 0x100;

    // Use a FILETIME-scale base matching real traces on 64-bit so
    // could_entry_be_address() distinguishes these timestamps from tagged addresses.
    constexpr uint64_t TIME_BASE = IF_X64_ELSE(0x0013000000000000, 0x13000000);
    constexpr uint64_t TIME_SNAPSHOT = 0;
    constexpr uint64_t TIME_BUF1_OPEN = TIME_BASE + 100;
    constexpr uint64_t TIME_COW_MID_BUF1 = TIME_BASE + 140;
    constexpr uint64_t TIME_FAULT_MID_BUF1 = TIME_BASE + 160;
    constexpr uint64_t TIME_BUF1_CLOSE = TIME_BASE + 200;
    constexpr uint64_t TIME_BUF2_OPEN = TIME_BASE + 300;
    constexpr uint64_t TIME_THP_MID_BUF2 = TIME_BASE + 350;
    constexpr uint64_t TIME_BUF2_CLOSE = TIME_BASE + 400;
    constexpr uint64_t TIME_BUF3_OPEN = TIME_BASE + 400;
    constexpr uint64_t TIME_BUF3_CLOSE = TIME_BASE + 500;
    constexpr uint64_t TIME_FUTURE_MAP = TIME_BASE + 700;

    std::ostringstream v2p_out(std::ios::binary);

    // Initial snapshot mappings present before Buffer 1 opens.
    write_v2p_tracefs_event(v2p_out, TIME_SNAPSHOT, CODE_VPAGE, PFN_CODE_INIT * page_size,
                            1, V2P_TRACEFS_EVENT_MAP);
    write_v2p_tracefs_event(v2p_out, TIME_SNAPSHOT, DATA_VPAGE, PFN_DATA_INIT * page_size,
                            1, V2P_TRACEFS_EVENT_MAP);

    // Mid-Buffer-1 CoW on DATA_VPAGE (rolled forward by the later fault below).
    write_v2p_tracefs_event(v2p_out, TIME_COW_MID_BUF1, DATA_VPAGE,
                            PFN_DATA_COW * page_size, 1, V2P_TRACEFS_EVENT_MAP);

    // Mid-Buffer-1 first-touch demand fault on FAULT_VPAGE.
    write_v2p_tracefs_event(v2p_out, TIME_FAULT_MID_BUF1, FAULT_VPAGE,
                            PFN_FAULT * page_size, 1, V2P_TRACEFS_EVENT_MAP);

    // Mid-Buffer-2 background THP collapse remapping both CODE_VPAGE and DATA_VPAGE.
    write_v2p_tracefs_event(v2p_out, TIME_THP_MID_BUF2, THP_BASE_VPAGE,
                            PFN_THP_BASE * page_size, THP_PAGES,
                            V2P_TRACEFS_EVENT_MAP_HUGE);

    // Future mapping after Buffer 3 closes (must not be applied during Buffer 3).
    write_v2p_tracefs_event(v2p_out, TIME_FUTURE_MAP, FUTURE_VPAGE,
                            PFN_FUTURE * page_size, 1, V2P_TRACEFS_EVENT_MAP);
    write_v2p_tracefs_event(v2p_out, 0, 0, 0, 0, V2P_TRACEFS_EVENT_END);
    std::istringstream v2p_in(v2p_out.str(), std::ios::binary);

    std::vector<offline_entry_t> raw;
    raw.push_back(make_header());
    raw.push_back(make_tid());
    raw.push_back(make_pid());
    raw.push_back(make_line_size());
    raw.push_back(make_marker(TRACE_MARKER_TYPE_PAGE_SIZE, page_size));

    // Buffer 1 [TIME_BUF1_OPEN=100, TIME_BUF1_CLOSE=200] (Chunk #0):
    raw.push_back(make_timestamp(TIME_BUF1_OPEN));
    raw.push_back(make_core());

    // Instr 1: reads DATA_ADDR using initial snapshot mappings (PFN_CODE_INIT /
    // PFN_DATA_INIT).
    raw.push_back(make_block(offs_load, 1));
    raw.push_back(make_memref(DATA_ADDR));

    // Instr 2: demand-fault miss on unmapped FAULT_ADDR reads ahead to TIME_BUF1_CLOSE,
    // applying TIME_FAULT_MID_BUF1 and the earlier TIME_COW_MID_BUF1 on DATA_VPAGE.
    raw.push_back(make_block(offs_load, 1));
    raw.push_back(make_memref(FAULT_ADDR));
    raw.push_back(make_timestamp(TIME_BUF1_CLOSE));
    raw.push_back(make_core());

    // Buffer 2 [TIME_BUF2_OPEN=300, TIME_BUF2_CLOSE=400] (Chunk #1):
    // TIME_THP_MID_BUF2=350 occurs mid-buffer, but CODE_VPAGE and DATA_VPAGE are already
    // mapped so the THP collapse is deferred until TIME_BUF2_CLOSE.
    raw.push_back(make_timestamp(TIME_BUF2_OPEN));
    raw.push_back(make_core());

    // Instr 3: new chunk re-emits PFN_CODE_INIT and rolled-forward PFN_DATA_COW.
    raw.push_back(make_block(offs_load, 1));
    raw.push_back(make_memref(DATA_ADDR));

    // Instr 4: same pages already marked in Chunk #1 (no markers emitted).
    raw.push_back(make_block(offs_load, 1));
    raw.push_back(make_memref(DATA_ADDR));
    raw.push_back(make_timestamp(TIME_BUF2_CLOSE));
    raw.push_back(make_core());

    // Buffer 3 [TIME_BUF3_OPEN=400, TIME_BUF3_CLOSE=500] (Chunks #2-#4):
    // Crossing TIME_BUF3_OPEN=400 applies the deferred THP collapse (PFN_THP_BASE).
    raw.push_back(make_timestamp(TIME_BUF3_OPEN));
    raw.push_back(make_core());

    // Instr 5 (Chunk #2): emits new THP mappings for CODE_VPAGE and DATA_VPAGE.
    raw.push_back(make_block(offs_load, 1));
    raw.push_back(make_memref(DATA_ADDR));

    // Instr 6 (Chunk #2): indirect jump preserves [ENCODING, BRANCH_TARGET, INSTR].
    raw.push_back(make_block(offs_jump_reg, 1));

    // Instr 7 (Chunk #3): page-straddling load emits pairs for both spanned pages.
    raw.push_back(make_block(offs_load, 1));
    raw.push_back(make_memref(STRADDLE_ADDR));

    // Instr 8 (Chunk #3): unmapped FUTURE_ADDR lookahead must skip the tagged
    // FUTURE_ADDR memrefs on Instr 9 and 10, stop at TIME_BUF3_CLOSE
    // (< TIME_FUTURE_MAP), emit NOT_AVAILABLE, and cache the sentinel in v2p_.
    raw.push_back(make_block(offs_load, 1));
    raw.push_back(make_memref(FUTURE_ADDR));

    // Instr 9 & 10 (Chunk #4): first access in the new chunk re-emits NOT_AVAILABLE from
    // the cached sentinel; second access suppresses duplicate output via
    // pages_marked_in_chunk_.
    raw.push_back(make_block(offs_load, 1));
    raw.push_back(make_memref(FUTURE_ADDR));
    raw.push_back(make_block(offs_load, 1));
    raw.push_back(make_memref(FUTURE_ADDR));
    raw.push_back(make_timestamp(TIME_BUF3_CLOSE));
    raw.push_back(make_core());
    raw.push_back(make_exit());

    std::vector<trace_entry_t> entries;
    if (!run_raw2trace(drcontext, raw, ilist, entries, nullptr,
                       /*chunk_instr_count=*/2, {}, nullptr, /*verbose=*/false, &v2p_in,
                       reinterpret_cast<app_pc>(CODE_VPAGE))) {
        return false;
    }

    // Expected virtual and physical addresses in the converted trace.
    const addr_t pc_load = CODE_VPAGE + offs_load;
    const addr_t pc_jump = CODE_VPAGE + offs_jump_reg;
    const addr_t pa_code_init =
        static_cast<addr_t>(PFN_CODE_INIT * page_size + offs_load);
    const addr_t pa_code_thp_load =
        static_cast<addr_t>((PFN_THP_BASE + CODE_PAGE_IDX) * page_size + offs_load);
    const addr_t pa_data_init =
        static_cast<addr_t>(PFN_DATA_INIT * page_size + DATA_PAGE_OFFS);
    const addr_t pa_data_cow =
        static_cast<addr_t>(PFN_DATA_COW * page_size + DATA_PAGE_OFFS);
    const addr_t pa_fault = static_cast<addr_t>(PFN_FAULT * page_size + FAULT_PAGE_OFFS);
    const addr_t pa_data_thp =
        static_cast<addr_t>((PFN_THP_BASE + DATA_PAGE_IDX) * page_size + DATA_PAGE_OFFS);
    const addr_t pa_straddle_p0 = static_cast<addr_t>(
        (PFN_THP_BASE + DATA_PAGE_IDX) * page_size + page_size - STRADDLE_TAIL_BYTES);
    const addr_t pa_straddle_p1 =
        static_cast<addr_t>((PFN_THP_BASE + DATA_PAGE_IDX + 1) * page_size);
    const addr_t va_straddle_p1 = static_cast<addr_t>(DATA_VPAGE + page_size);

    int idx = 0;
    return (
        check_entry(entries, idx, TRACE_TYPE_HEADER, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VERSION) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_FILETYPE) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD, -1) &&
        check_entry(entries, idx, TRACE_TYPE_PID, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CACHE_LINE_SIZE) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER,
                    TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PAGE_SIZE,
                    static_cast<addr_t>(page_size)) &&
        // Chunk #0 (Buffer 1):
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                    TIME_BUF1_OPEN) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PHYSICAL_ADDRESS,
                    pa_code_init) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VIRTUAL_ADDRESS,
                    pc_load) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, pc_load) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PHYSICAL_ADDRESS,
                    pa_data_init) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VIRTUAL_ADDRESS,
                    DATA_ADDR) &&
        check_entry(entries, idx, TRACE_TYPE_READ, sizeof(void *), DATA_ADDR) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, pc_load) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PHYSICAL_ADDRESS,
                    pa_fault) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VIRTUAL_ADDRESS,
                    FAULT_ADDR) &&
        check_entry(entries, idx, TRACE_TYPE_READ, sizeof(void *), FAULT_ADDR) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_FOOTER) &&
        // Chunk #1 (Buffer 1 close + Buffer 2):
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RECORD_ORDINAL) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                    TIME_BUF1_OPEN) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                    TIME_BUF1_CLOSE) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                    TIME_BUF2_OPEN) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PHYSICAL_ADDRESS,
                    pa_code_init) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VIRTUAL_ADDRESS,
                    pc_load) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, pc_load) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PHYSICAL_ADDRESS,
                    pa_data_cow) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VIRTUAL_ADDRESS,
                    DATA_ADDR) &&
        check_entry(entries, idx, TRACE_TYPE_READ, sizeof(void *), DATA_ADDR) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, pc_load) &&
        check_entry(entries, idx, TRACE_TYPE_READ, sizeof(void *), DATA_ADDR) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_FOOTER) &&
        // Chunk #2 (Buffer 2 close + start of Buffer 3):
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RECORD_ORDINAL) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                    TIME_BUF2_OPEN) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                    TIME_BUF2_CLOSE) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                    TIME_BUF3_OPEN) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PHYSICAL_ADDRESS,
                    pa_code_thp_load) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VIRTUAL_ADDRESS,
                    pc_load) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, pc_load) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PHYSICAL_ADDRESS,
                    pa_data_thp) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VIRTUAL_ADDRESS,
                    DATA_ADDR) &&
        check_entry(entries, idx, TRACE_TYPE_READ, sizeof(void *), DATA_ADDR) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_BRANCH_TARGET,
                    pc_load) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR_INDIRECT_JUMP, -1, pc_jump) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_FOOTER) &&
        // Chunk #3 (Buffer 3 straddle + first unmapped FUTURE_ADDR):
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RECORD_ORDINAL) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                    TIME_BUF3_OPEN) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PHYSICAL_ADDRESS,
                    pa_code_thp_load) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VIRTUAL_ADDRESS,
                    pc_load) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, pc_load) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PHYSICAL_ADDRESS,
                    pa_straddle_p0) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VIRTUAL_ADDRESS,
                    STRADDLE_ADDR) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PHYSICAL_ADDRESS,
                    pa_straddle_p1) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VIRTUAL_ADDRESS,
                    va_straddle_p1) &&
        check_entry(entries, idx, TRACE_TYPE_READ, sizeof(void *), STRADDLE_ADDR) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, pc_load) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER,
                    TRACE_MARKER_TYPE_PHYSICAL_ADDRESS_NOT_AVAILABLE, FUTURE_ADDR) &&
        check_entry(entries, idx, TRACE_TYPE_READ, sizeof(void *), FUTURE_ADDR) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_FOOTER) &&
        // Chunk #4 (repeated unmapped FUTURE_ADDR accesses):
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RECORD_ORDINAL) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                    TIME_BUF3_OPEN) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_PHYSICAL_ADDRESS,
                    pa_code_thp_load) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_VIRTUAL_ADDRESS,
                    pc_load) &&
        check_entry(entries, idx, TRACE_TYPE_ENCODING, -1) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, pc_load) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER,
                    TRACE_MARKER_TYPE_PHYSICAL_ADDRESS_NOT_AVAILABLE, FUTURE_ADDR) &&
        check_entry(entries, idx, TRACE_TYPE_READ, sizeof(void *), FUTURE_ADDR) &&
        check_entry(entries, idx, TRACE_TYPE_INSTR, -1, pc_load) &&
        check_entry(entries, idx, TRACE_TYPE_READ, sizeof(void *), FUTURE_ADDR) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CHUNK_FOOTER) &&
        // Chunk #5 (trailing buffer-close markers and thread exit):
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_RECORD_ORDINAL) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                    TIME_BUF3_OPEN) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_TIMESTAMP,
                    TIME_BUF3_CLOSE) &&
        check_entry(entries, idx, TRACE_TYPE_MARKER, TRACE_MARKER_TYPE_CPU_ID) &&
        check_entry(entries, idx, TRACE_TYPE_THREAD_EXIT, -1) &&
        check_entry(entries, idx, TRACE_TYPE_FOOTER, -1) &&
        idx == static_cast<int>(entries.size()));
}

bool
test_v2p_tracefs_markers(void *drcontext)
{
    constexpr uint64_t PAGE_SIZE_4K = 4096;
    constexpr uint64_t PAGE_SIZE_64K = 65536;
    return test_v2p_tracefs_markers_for_page_size(drcontext, PAGE_SIZE_4K) &&
        test_v2p_tracefs_markers_for_page_size(drcontext, PAGE_SIZE_64K);
}

int
test_main(int argc, const char *argv[])
{
    void *drcontext = dr_standalone_init();
    if (!test_branch_delays(drcontext) || !test_marker_placement(drcontext) ||
        !test_marker_delays(drcontext) || !test_chunk_boundaries(drcontext) ||
        !test_chunk_encodings(drcontext) || !test_chunk_v2p(drcontext) ||
        !test_duplicate_syscalls(drcontext) || !test_false_syscalls(drcontext) ||
        !test_syscall_with_interleaving_markers(drcontext) ||
        !test_rseq_fallthrough(drcontext) || !test_rseq_rollback_legacy(drcontext) ||
        !test_rseq_rollback(drcontext) ||
        !test_rseq_rollback_with_timestamps(drcontext) ||
        !test_rseq_rollback_with_signal(drcontext) ||
        !test_rseq_rollback_with_signal_after_branch(drcontext) ||
        !test_rseq_rollback_with_chunks(drcontext) || !test_rseq_side_exit(drcontext) ||
        !test_rseq_side_exit_signal(drcontext) ||
        !test_rseq_side_exit_inverted(drcontext) ||
        !test_rseq_side_exit_inverted_with_timestamp(drcontext) ||
        !test_rseq_side_exit_inverted_with_delayed_branches(drcontext) ||
        !test_rseq_side_exit_with_timestamps(drcontext) || !test_midrseq_end(drcontext) ||
        !test_xfer_modoffs(drcontext) || !test_xfer_absolute(drcontext) ||
        !test_branch_decoration(drcontext) ||
        !test_stats_timestamp_instr_count(drcontext) ||
        !test_is_maybe_blocking_syscall(drcontext) || !test_ifiltered(drcontext) ||
        !test_asynchronous_signal(drcontext) || !test_syscall_injection(drcontext) ||
        !test_negative_timestamps(drcontext) || !test_top_byte_ignore(drcontext) ||
        !test_missing_memref(drcontext) || !test_skipped_memrefs(drcontext) ||
        !test_stack_elision(drcontext) || !test_filter_endpoint(drcontext) ||
        !test_repstr_firstlast(drcontext) || !test_gpr_elision(drcontext) ||
        !test_large_base_delta(drcontext) || !test_v2p_tracefs_markers(drcontext))
        return 1;
    return 0;
}

} // namespace drmemtrace
} // namespace dynamorio
