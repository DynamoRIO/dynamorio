/* **********************************************************
 * Copyright 2026 Arm Limited and/or its affiliates <open-source-office@arm.com>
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
 * * Neither the name of Arm Limited nor the names of its contributors may be
 *   used to endorse or promote products derived from this software without
 *   specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED. IN NO EVENT SHALL ARM LIMITED OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
 * SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
 * CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH
 * DAMAGE.
 */

/* Unit tests for the astf_writer_t tool. */

#include <memory>
#include <unordered_map>
#include <vector>
#include <cstdio>
#include <iostream>

#include "../common/utils.h"
#include "../tools/astf_writer.h"
#include "astf.h"
#include "memref_gen.h"

template <typename T>
void
assert_eq(const char *filename, uint line_num, const char *left_name, T left_value,
          const char *right_name, T right_value)
{
    if (!(left_value == right_value)) {
        std::cerr << filename << ":" << line_num << "\nAssert failed: " << left_name
                  << " == " << right_name << "\nleft : " << left_value
                  << "\nright: " << right_value << "\n";
        abort();
    }
}

// Without this overload unsigned char left_values are printed as chars whereas we would
// like them to be printed as integers.
template <typename T>
void
assert_eq(const char *filename, uint line_num, const char *left_name,
          unsigned char left_value, const char *right_name, T right_value)
{
    assert_eq<T>(filename, line_num, left_name, static_cast<T>(left_value), right_name,
                 right_value);
}

#define ASSERT_EQ(a, b) assert_eq(__FILE__, __LINE__, #a, a, #b, b)

namespace dynamorio {
namespace drmemtrace {
namespace {

static constexpr memref_tid_t THREAD0 = 1; // linux thread IDs start with the PID
static constexpr memref_tid_t THREAD1 = 2;
static constexpr memref_tid_t THREAD2 = 3;
static constexpr memref_pid_t PROCESS1 = 1;
static constexpr uint64 PAGE_SIZE = 4096;
static constexpr uint64 TIME = 1000;
static constexpr uint64 VL_BYTES = 32;

/*
 * ASTF records vector lengths using the same format as the LEN field of the ZCR_EL*
 * register where:
 *   (LEN + 1) * 16 = vl_bytes.
 * This function will tell you LEN given vl_bytes.
 */
constexpr uint64
vl_bytes_to_zcr_len(uint64 vl_bytes)
{
    return (vl_bytes / 16) - 1;
}

void
check_timestamp(const astf_record_timestamp &timestamp, uint64_t time0,
                uint64_t time1 = 0)
{
    ASSERT_EQ(timestamp.unit, ASTF_TIME_UNIT_USEC);
    ASSERT_EQ(timestamp.value[0], time0);
    ASSERT_EQ(timestamp.value[1], time1);
}

void
check_context(const astf_record_context &context, uint64 vl_bytes, memref_tid_t tid)
{
    ASSERT_EQ(context.pstate_sm, 0); // Not in Streaming SVE mode.
    ASSERT_EQ(context.pstate_dit, 0);
    ASSERT_EQ(context.pstate_ssbs, 0);
    ASSERT_EQ(context.evl, vl_bytes_to_zcr_len(vl_bytes));
    ASSERT_EQ(context.unsupported, 0);
    ASSERT_EQ(context.mte_tcf, 0);
    ASSERT_EQ(context.el, 0);
    ASSERT_EQ(context.secure, 0);
    ASSERT_EQ(context.handler, 0);
    ASSERT_EQ(context.pid_valid, 1);
    ASSERT_EQ(context.tid_valid, 1);
    ASSERT_EQ(context.pid, 0);
    ASSERT_EQ(context.tid, (uint64)tid);
}

// An ASTF sink implementation that collects trace reconds into a borrowed vector.
// This should only be used for small test traces that easily fit in memory.
class test_sink_t : public astf_writer_t::sink_t {
private:
    std::vector<astf_record> &trace_;

public:
    test_sink_t(std::vector<astf_record> &trace)
        : trace_(trace)
    {
    }

    // Close all output.
    astf_errno_t
    close() override
    {
        // There is nothing to close because we are not doing real file I/O.
        return ASTF_ERR_NONE;
    }

    // Write the specified number of records from the buffer to the sink.
    astf_errno_t
    write(const astf_record *buffer, size_t nrecords) override
    {
        std::copy(buffer, buffer + nrecords, std::back_inserter(trace_));
        return ASTF_ERR_NONE;
    }

    virtual ~test_sink_t()
    {
    }
};

// Convert a trace of drmemtrace memref_t into ASTF astf_records.
std::unordered_map<ssize_t, std::vector<astf_record>>
process_trace(const std::vector<memref_t> &memrefs, uint64_t skip_refs = 0,
              uint64_t sim_refs = 0, unsigned int num_cores = 4,
              bool cpu_scheduling = true, uint64_t workaround_pc = 0,
              bool assert_on_error = true)
{
    // All produced traces will be collected into this container.
    std::unordered_map<ssize_t, std::vector<astf_record>> traces;

    auto create_sink = [&](ssize_t cpuidx, const char *filename, bool max_compression) {
        return std::make_unique<test_sink_t>(traces[cpuidx]);
    };

    { // force astf_writer destructor to be called before we return traces.
        astf_writer_t astf_writer(cpu_scheduling, num_cores, skip_refs,
                                  sim_refs > 0 ? sim_refs : memrefs.size(), workaround_pc,
                                  /*verbose=*/1, /*max_compression=*/false,
                                  std::move(create_sink));

        default_memtrace_stream_t stream;
        if (!cpu_scheduling) {
            ASSERT_EQ(num_cores > 0, true);

            ASSERT_EQ(astf_writer.initialize_stream(&stream), std::string(""));
            ASSERT_EQ(astf_writer.initialize_shard_type(SHARD_BY_CORE), std::string(""));
        }
        ASSERT_EQ(astf_writer.initialize(), std::string(""));

        size_t ref_ordinal = 0;
        for (const auto &ref : memrefs) {
            if (!cpu_scheduling) {
                int cpuid = static_cast<int>(ref_ordinal % num_cores);
                stream.set_shard_index(cpuid);
                stream.set_output_cpuid(cpuid);
            }
            // A false return normally means that the specified number of refs (sim_refs)
            // have been processed.
            if (!astf_writer.process_memref(ref)) {
                if (assert_on_error)
                    ASSERT_EQ(sim_refs > 0, true);
                break;
            }
            ++ref_ordinal;
        }
    }
    return traces;
}

std::vector<memref_with_IR_t>
generate_markers(uint64 cpuid, uint64 time = TIME, uint64 vl_bytes = VL_BYTES,
                 memref_tid_t thread = THREAD0, uint64 page_size = PAGE_SIZE)
{
    std::vector<memref_with_IR_t> memref_setup = {
        { gen_marker(thread, TRACE_MARKER_TYPE_VERSION, 7), nullptr },
        { gen_marker(thread, TRACE_MARKER_TYPE_FILETYPE,
                     OFFLINE_FILE_TYPE_ARCH_AARCH64 | OFFLINE_FILE_TYPE_ENCODINGS),
          nullptr },
        { gen_marker(thread, TRACE_MARKER_TYPE_CACHE_LINE_SIZE, 64), nullptr },
        { gen_marker(thread, TRACE_MARKER_TYPE_PAGE_SIZE, page_size), nullptr },
        { gen_marker(thread, TRACE_MARKER_TYPE_VECTOR_LENGTH, vl_bytes), nullptr },
        { gen_marker(thread, TRACE_MARKER_TYPE_TIMESTAMP, time), nullptr },
        { gen_marker(thread, TRACE_MARKER_TYPE_CPU_ID, cpuid), nullptr }
    };

    return memref_setup;
}

void
append_refs(std::vector<memref_with_IR_t> &existing,
            std::vector<memref_with_IR_t> &&new_refs)
{
    existing.reserve(existing.size() + new_refs.size());

    existing.insert(existing.end(), std::make_move_iterator(new_refs.begin()),
                    std::make_move_iterator(new_refs.end()));

    new_refs.clear();
}

void
basic_test(void *drcontext)
{
    const addr_t BASE_ADDR = 0x80000000;
    const uint64 time = 1000;
    const uint64 vl_bytes = 16; // Claim a vector length of 16-bytes.
    const uint64 cpuid = 1;

    auto nop = XINST_CREATE_nop(drcontext);
    auto ilist = instrlist_create(drcontext);
    instrlist_append(ilist, nop);

    auto memref_setup = generate_markers(cpuid, time, vl_bytes);

    append_refs(memref_setup,
                {
                    { gen_instr(THREAD0), nop },
                    { gen_exit(THREAD0), nullptr },
                });

    const auto memrefs =
        add_encodings_to_memrefs(ilist, memref_setup, BASE_ADDR, false, true);

    const auto traces = process_trace(memrefs);
    ASSERT_EQ(traces.size(), 1);
    const auto trace = traces.at(cpuid);

    ASSERT_EQ(trace.size(), 3);

    ASSERT_EQ(trace[0].generic.type, ASTF_REC_TIMESTAMP);
    check_timestamp(trace[0].timestamp, time);

    ASSERT_EQ(trace[1].generic.type, ASTF_REC_CONTEXT);
    check_context(trace[1].context, vl_bytes, THREAD0);

    ASSERT_EQ(trace[2].generic.type, ASTF_REC_INSTR);
    const auto &instr = trace[2].instr;
    ASSERT_EQ(instr.xattr_mode, ASTF_INSTR_XATTR_NONE);
    ASSERT_EQ(instr.ea_tagged, 0);
    ASSERT_EQ(instr.trap, 0);
    ASSERT_EQ(instr.is_branch, 0);
    ASSERT_EQ(instr.is_read, 0);
    ASSERT_EQ(instr.is_write, 0);
    ASSERT_EQ(instr.ea_valid, 0);
    ASSERT_EQ(instr.extra_eas, 0);
    ASSERT_EQ(instr.ea_size, 0);
    ASSERT_EQ(instr.iword, instr_get_raw_word(nop, 0));
    ASSERT_EQ(instr.pc, BASE_ADDR);
    ASSERT_EQ(instr.ea, 0);

    instrlist_clear_and_destroy(drcontext, ilist);
}

enum access_type_t {
    NO_ACCESS = 0,
    READS_MEMORY = 1,
    WRITES_MEMORY = 2,
    READS_AND_WRITES_MEMORY = READS_MEMORY | WRITES_MEMORY,
};

std::vector<astf_record>
trace_access(void *drcontext, instr_t *ldst, access_type_t access_type,
             uint64 access_addr, uint64 size_bytes, uint64 page_size = PAGE_SIZE)
{
    const addr_t BASE_ADDR = 0x80000000;
    const uint64 cpuid = 5;

    auto ilist = instrlist_create(drcontext);
    instrlist_append(ilist, ldst);

    auto memref_setup = generate_markers(cpuid, /*time=*/TIME, /*vl_bytes=*/VL_BYTES,
                                         /*thread=*/THREAD0, page_size);

    memref_setup.push_back({ gen_instr(THREAD0), ldst });

    if (TESTANY(READS_MEMORY, access_type)) {
        memref_setup.push_back(
            { gen_data(THREAD0, /*load=*/true, access_addr, size_bytes), nullptr });
    }
    if (TESTANY(WRITES_MEMORY, access_type)) {
        memref_setup.push_back(
            { gen_data(THREAD0, /*load=*/false, access_addr, size_bytes), nullptr });
    }

    memref_setup.push_back({ gen_exit(THREAD0), nullptr });

    const auto memrefs =
        add_encodings_to_memrefs(ilist, memref_setup, BASE_ADDR, false, true);

    // Don't destroy the ldst instr so the caller can use it in asserts.
    instrlist_remove(ilist, ldst);
    instrlist_destroy(drcontext, ilist);

    const auto traces = process_trace(memrefs);
    ASSERT_EQ(traces.size(), 1);
    return traces.at(cpuid);
}

// Check an Extra Effective Address record with one address.
void
check_extra_ea(const astf_record_extra_ea &extra_ea, access_type_t access_type,
               uint64 addr0, uint64 size0)
{
    ASSERT_EQ(extra_ea.mem0_tagged, 0);
    ASSERT_EQ(extra_ea.mem0_is_read, TESTANY(READS_MEMORY, access_type) ? 1 : 0);
    ASSERT_EQ(extra_ea.mem0_is_write, TESTANY(WRITES_MEMORY, access_type) ? 1 : 0);
    ASSERT_EQ(extra_ea.mem0_size, size0 - 1);
    ASSERT_EQ(extra_ea.mem0_addr, addr0);

    ASSERT_EQ(extra_ea.mem1_valid, 0);
    ASSERT_EQ(extra_ea.extra_eas, 0);
}

// Check an Extra Effective Address record with two addresses.
void
check_extra_ea(const astf_record_extra_ea &extra_ea, access_type_t access_type,
               uint64 addr0, uint64 size0, uint64 addr1, uint64 size1,
               bool expect_more_addresses)
{
    ASSERT_EQ(extra_ea.mem0_tagged, 0);
    ASSERT_EQ(extra_ea.mem0_is_read, TESTANY(READS_MEMORY, access_type) ? 1 : 0);
    ASSERT_EQ(extra_ea.mem0_is_write, TESTANY(WRITES_MEMORY, access_type) ? 1 : 0);
    ASSERT_EQ(extra_ea.mem0_size, size0 - 1);
    ASSERT_EQ(extra_ea.mem0_addr, addr0);

    ASSERT_EQ(extra_ea.mem1_valid, 1);
    ASSERT_EQ(extra_ea.mem1_tagged, 0);
    ASSERT_EQ(extra_ea.mem1_is_read, TESTANY(READS_MEMORY, access_type) ? 1 : 0);
    ASSERT_EQ(extra_ea.mem1_is_write, TESTANY(WRITES_MEMORY, access_type) ? 1 : 0);
    ASSERT_EQ(extra_ea.mem1_size, size1 - 1);
    ASSERT_EQ(extra_ea.mem1_addr, addr1);

    ASSERT_EQ(extra_ea.extra_eas, expect_more_addresses ? 1 : 0);
}

void
test_access(void *drcontext, instr_t *ldst, access_type_t access_type, uint64 size_bytes)
{
    const addr_t ACCESS_ADDR = 0xff80000100;

    const auto trace =
        trace_access(drcontext, ldst, access_type, ACCESS_ADDR, size_bytes);

    // Work out how many records we should expect. ASTF can only record accesses up to
    // 256-bytes. Anything larger than that gets split into multiple ranges with EXTRA_EA
    // records appended.
    const auto num_addresses = (255 + size_bytes) / 256;
    const auto num_extra_ea_records = num_addresses / 2;
    ASSERT_EQ(trace.size(), 3 + num_extra_ea_records);

    ASSERT_EQ(trace[2].generic.type, ASTF_REC_INSTR);
    const auto &instr = trace[2].instr;
    ASSERT_EQ(instr.xattr_mode, ASTF_INSTR_XATTR_NONE);
    ASSERT_EQ(instr.ea_tagged, 0);
    ASSERT_EQ(instr.trap, 0);
    ASSERT_EQ(instr.is_branch, 0);
    ASSERT_EQ(instr.is_read, TESTANY(READS_MEMORY, access_type) ? 1 : 0);
    ASSERT_EQ(instr.is_write, TESTANY(WRITES_MEMORY, access_type) ? 1 : 0);
    ASSERT_EQ(instr.iword, instr_get_raw_word(ldst, 0));
    ASSERT_EQ(instr.ea, access_type != NO_ACCESS ? ACCESS_ADDR : 0);

    if (access_type == NO_ACCESS) {
        ASSERT_EQ(instr.extra_eas, 0);
        ASSERT_EQ(instr.ea_valid, 0);
        ASSERT_EQ(instr.ea_size, 0);
    } else if (num_extra_ea_records == 0) {
        ASSERT_EQ(instr.extra_eas, 0);
        ASSERT_EQ(instr.ea_valid, 1);
        ASSERT_EQ(instr.ea_size, size_bytes - 1);
    } else {
        ASSERT_EQ(instr.extra_eas, 1);
        ASSERT_EQ(instr.ea_valid, 1);
        ASSERT_EQ(instr.ea_size, 255);

        auto size_remaining = size_bytes - 256;
        auto addresses_remaining = num_addresses - 1;
        auto addr = ACCESS_ADDR + 256;
        for (uint64 i = 0; i < num_extra_ea_records; i++) {
            ASSERT_EQ(trace[3 + i].generic.type, ASTF_REC_EXTRA_EA);
            const auto &extra_ea = trace[3 + i].extra_ea;
            if (addresses_remaining == 1) {
                check_extra_ea(extra_ea, access_type, addr, size_remaining);
            } else if (addresses_remaining == 2) {
                check_extra_ea(extra_ea, access_type, addr, 256, addr + 256,
                               size_remaining - 256, /*expect_more_addresses=*/false);
            } else {
                const auto addr1 = addr + 256;
                check_extra_ea(extra_ea, access_type, addr, 256, addr1, 256,
                               /*expect_more_addresses=*/true);

                size_remaining -= 512;
                addresses_remaining -= 2;
                addr += 512;
            }
        }
    }

    instr_destroy(drcontext, ldst);
}

void
test_cas_accesses(void *drcontext, access_type_t access_type)
{
    const auto w0 = opnd_create_reg(DR_REG_W0);
    const auto w1 = opnd_create_reg(DR_REG_W1);
    const auto w2 = opnd_create_reg(DR_REG_W2);
    const auto w3 = opnd_create_reg(DR_REG_W3);
    const auto x0 = opnd_create_reg(DR_REG_X0);
    const auto x1 = opnd_create_reg(DR_REG_X1);
    const auto x2 = opnd_create_reg(DR_REG_X2);
    const auto x3 = opnd_create_reg(DR_REG_X3);
#define MEM(size) opnd_create_base_disp(DR_REG_X11, DR_REG_NULL, 0, 0, size)
#define TEST_CAS(instr, size) test_access(drcontext, instr, access_type, size)

    TEST_CAS(INSTR_CREATE_casb(drcontext, w0, w1, MEM(OPSZ_1)), 1);
    TEST_CAS(INSTR_CREATE_casab(drcontext, w0, w1, MEM(OPSZ_1)), 1);
    TEST_CAS(INSTR_CREATE_casalb(drcontext, w0, w1, MEM(OPSZ_1)), 1);
    TEST_CAS(INSTR_CREATE_caslb(drcontext, w0, w1, MEM(OPSZ_1)), 1);

    TEST_CAS(INSTR_CREATE_cash(drcontext, w0, w1, MEM(OPSZ_2)), 2);
    TEST_CAS(INSTR_CREATE_casah(drcontext, w0, w1, MEM(OPSZ_2)), 2);
    TEST_CAS(INSTR_CREATE_casalh(drcontext, w0, w1, MEM(OPSZ_2)), 2);
    TEST_CAS(INSTR_CREATE_caslh(drcontext, w0, w1, MEM(OPSZ_2)), 2);

    TEST_CAS(INSTR_CREATE_cas(drcontext, w0, w1, MEM(OPSZ_4)), 4);
    TEST_CAS(INSTR_CREATE_casa(drcontext, w0, w1, MEM(OPSZ_4)), 4);
    TEST_CAS(INSTR_CREATE_casal(drcontext, w0, w1, MEM(OPSZ_4)), 4);
    TEST_CAS(INSTR_CREATE_casl(drcontext, w0, w1, MEM(OPSZ_4)), 4);

    TEST_CAS(INSTR_CREATE_cas(drcontext, x0, x1, MEM(OPSZ_8)), 8);
    TEST_CAS(INSTR_CREATE_casa(drcontext, x0, x1, MEM(OPSZ_8)), 8);
    TEST_CAS(INSTR_CREATE_casal(drcontext, x0, x1, MEM(OPSZ_8)), 8);
    TEST_CAS(INSTR_CREATE_casl(drcontext, x0, x1, MEM(OPSZ_8)), 8);

    TEST_CAS(INSTR_CREATE_casp(drcontext, w0, w1, w2, w3, MEM(OPSZ_8)), 8);
    TEST_CAS(INSTR_CREATE_caspa(drcontext, w0, w1, w2, w3, MEM(OPSZ_8)), 8);
    TEST_CAS(INSTR_CREATE_caspal(drcontext, w0, w1, w2, w3, MEM(OPSZ_8)), 8);
    TEST_CAS(INSTR_CREATE_caspl(drcontext, w0, w1, w2, w3, MEM(OPSZ_8)), 8);

    TEST_CAS(INSTR_CREATE_casp(drcontext, x0, x1, x2, x3, MEM(OPSZ_16)), 16);
    TEST_CAS(INSTR_CREATE_caspa(drcontext, x0, x1, x2, x3, MEM(OPSZ_16)), 16);
    TEST_CAS(INSTR_CREATE_caspal(drcontext, x0, x1, x2, x3, MEM(OPSZ_16)), 16);
    TEST_CAS(INSTR_CREATE_caspl(drcontext, x0, x1, x2, x3, MEM(OPSZ_16)), 16);

#undef TEST_CAS
#undef MEM
}

void
test_store_exclusive_accesses(void *drcontext, access_type_t access_type)
{
    const auto w0 = opnd_create_reg(DR_REG_W0);
    const auto w1 = opnd_create_reg(DR_REG_W1);
    const auto w2 = opnd_create_reg(DR_REG_W2);
    const auto x0 = opnd_create_reg(DR_REG_X0);
    const auto x1 = opnd_create_reg(DR_REG_X1);
#define MEM(size) opnd_create_base_disp(DR_REG_X11, DR_REG_NULL, 0, 0, size)
#define TEST_STX(instr, size) test_access(drcontext, instr, access_type, size)

    TEST_STX(INSTR_CREATE_stxrb(drcontext, MEM(OPSZ_1), w0, w1), 1);
    TEST_STX(INSTR_CREATE_stxrh(drcontext, MEM(OPSZ_2), w0, w1), 2);
    TEST_STX(INSTR_CREATE_stxr(drcontext, MEM(OPSZ_4), w0, w1), 4);
    TEST_STX(INSTR_CREATE_stxr(drcontext, MEM(OPSZ_8), w0, x0), 8);
    TEST_STX(INSTR_CREATE_stxp(drcontext, MEM(OPSZ_8), w0, w1, w2), 8);
    TEST_STX(INSTR_CREATE_stxp(drcontext, MEM(OPSZ_16), w0, x0, x1), 16);

    TEST_STX(INSTR_CREATE_stlxrb(drcontext, MEM(OPSZ_1), w0, w1), 1);
    TEST_STX(INSTR_CREATE_stlxrh(drcontext, MEM(OPSZ_2), w0, w1), 2);
    TEST_STX(INSTR_CREATE_stlxr(drcontext, MEM(OPSZ_4), w0, w1), 4);
    TEST_STX(INSTR_CREATE_stlxr(drcontext, MEM(OPSZ_8), w0, x0), 8);
    TEST_STX(INSTR_CREATE_stlxp(drcontext, MEM(OPSZ_8), w0, w1, w2), 8);
    TEST_STX(INSTR_CREATE_stlxp(drcontext, MEM(OPSZ_16), w0, x0, x1), 16);

#undef TEST_STX
#undef MEM
}

void
test_page_crossing_ldp(void *drcontext, uint64 page_size)
{
    const uint64 ACCESS_ADDR = ALIGN_BACKWARD(0x0000a4330b766000, page_size) - 4;
    auto *ldp = INSTR_CREATE_ldp(
        drcontext, opnd_create_reg(DR_REG_W11), opnd_create_reg(DR_REG_W12),
        opnd_create_base_disp(DR_REG_X6, DR_REG_NULL, 0, 0x4c, OPSZ_8));
    const auto trace =
        trace_access(drcontext, ldp, READS_MEMORY, ACCESS_ADDR, 8, page_size);

    ASSERT_EQ(trace.size(), 4);

    ASSERT_EQ(trace[2].generic.type, ASTF_REC_INSTR);
    const auto &instr = trace[2].instr;
    ASSERT_EQ(instr.xattr_mode, ASTF_INSTR_XATTR_NONE);
    ASSERT_EQ(instr.ea_tagged, 0);
    ASSERT_EQ(instr.trap, 0);
    ASSERT_EQ(instr.is_branch, 0);
    ASSERT_EQ(instr.is_read, 1);
    ASSERT_EQ(instr.is_write, 0);
    ASSERT_EQ(instr.ea_valid, 1);
    ASSERT_EQ(instr.extra_eas, 1);
    ASSERT_EQ(instr.ea_size, 3);
    ASSERT_EQ(instr.iword, instr_get_raw_word(ldp, 0));
    ASSERT_EQ(instr.ea, ACCESS_ADDR);

    ASSERT_EQ(trace[3].generic.type, ASTF_REC_EXTRA_EA);
    const auto &extra_ea = trace[3].extra_ea;
    ASSERT_EQ(extra_ea.mem0_tagged, 0);
    ASSERT_EQ(extra_ea.mem0_is_read, 1);
    ASSERT_EQ(extra_ea.mem0_size, 3);
    ASSERT_EQ(extra_ea.mem0_addr, ACCESS_ADDR + 4);
    ASSERT_EQ(extra_ea.mem1_valid, 0);
    ASSERT_EQ(extra_ea.extra_eas, 0);

    instr_destroy(drcontext, ldp);
}

void
test_memory_accesses(void *drcontext)
{
    const auto w0 = opnd_create_reg(DR_REG_W0);
    const auto w1 = opnd_create_reg(DR_REG_W1);
    const auto x0 = opnd_create_reg(DR_REG_X0);
    const auto x1 = opnd_create_reg(DR_REG_X1);
#define MEM(size) opnd_create_base_disp(DR_REG_X11, DR_REG_NULL, 0, 0, size)

    test_access(drcontext, INSTR_CREATE_ldrb(drcontext, w0, MEM(OPSZ_1)), READS_MEMORY,
                1);
    test_access(drcontext, INSTR_CREATE_ldrh(drcontext, w0, MEM(OPSZ_2)), READS_MEMORY,
                2);
    test_access(drcontext, INSTR_CREATE_ldr(drcontext, w0, MEM(OPSZ_4)), READS_MEMORY, 4);
    test_access(drcontext, INSTR_CREATE_ldr(drcontext, x0, MEM(OPSZ_8)), READS_MEMORY, 8);
    test_access(drcontext, INSTR_CREATE_ldp(drcontext, x0, x1, MEM(OPSZ_16)),
                READS_MEMORY, 16);
    test_access(drcontext, INSTR_CREATE_strb(drcontext, MEM(OPSZ_1), w0), WRITES_MEMORY,
                1);
    test_access(drcontext, INSTR_CREATE_strh(drcontext, MEM(OPSZ_2), w0), WRITES_MEMORY,
                2);
    test_access(drcontext, INSTR_CREATE_str(drcontext, MEM(OPSZ_4), w0), WRITES_MEMORY,
                4);
    test_access(drcontext, INSTR_CREATE_str(drcontext, MEM(OPSZ_8), x0), WRITES_MEMORY,
                8);
    test_access(drcontext, INSTR_CREATE_stp(drcontext, MEM(OPSZ_16), x0, x1),
                WRITES_MEMORY, 16);

    // CAS can appear in the trace as a read/write on success, or read-only on
    // comparison failure. Cover each CAS memory size in both forms.
    test_cas_accesses(drcontext, READS_AND_WRITES_MEMORY);
    test_cas_accesses(drcontext, READS_MEMORY);

    // Store-exclusive instructions can appear in the trace as a write on success
    // or with no access when the store fails. Cover each STX memory size in both forms.
    test_store_exclusive_accesses(drcontext, WRITES_MEMORY);
    test_store_exclusive_accesses(drcontext, NO_ACCESS);

    test_access(drcontext, INSTR_CREATE_ldaddb(drcontext, w0, w1, MEM(OPSZ_1)),
                READS_AND_WRITES_MEMORY, 1);
    test_access(drcontext, INSTR_CREATE_ldclrh(drcontext, w0, w1, MEM(OPSZ_2)),
                READS_AND_WRITES_MEMORY, 2);
    test_access(drcontext, INSTR_CREATE_ldeoral(drcontext, w0, w1, MEM(OPSZ_4)),
                READS_AND_WRITES_MEMORY, 4);
    test_access(drcontext, INSTR_CREATE_ldset(drcontext, x0, x1, MEM(OPSZ_8)),
                READS_AND_WRITES_MEMORY, 8);

    test_access(drcontext, INSTR_CREATE_swpb(drcontext, w0, w1, MEM(OPSZ_1)),
                READS_AND_WRITES_MEMORY, 1);
    test_access(drcontext, INSTR_CREATE_swph(drcontext, w0, w1, MEM(OPSZ_2)),
                READS_AND_WRITES_MEMORY, 2);
    test_access(drcontext, INSTR_CREATE_swp(drcontext, w0, w1, MEM(OPSZ_4)),
                READS_AND_WRITES_MEMORY, 4);
    test_access(drcontext, INSTR_CREATE_swp(drcontext, x0, x1, MEM(OPSZ_8)),
                READS_AND_WRITES_MEMORY, 8);

    test_access(drcontext, INSTR_CREATE_swpab(drcontext, w0, w1, MEM(OPSZ_1)),
                READS_AND_WRITES_MEMORY, 1);
    test_access(drcontext, INSTR_CREATE_swpah(drcontext, w0, w1, MEM(OPSZ_2)),
                READS_AND_WRITES_MEMORY, 2);
    test_access(drcontext, INSTR_CREATE_swpa(drcontext, w0, w1, MEM(OPSZ_4)),
                READS_AND_WRITES_MEMORY, 4);
    test_access(drcontext, INSTR_CREATE_swpa(drcontext, x0, x1, MEM(OPSZ_8)),
                READS_AND_WRITES_MEMORY, 8);

    test_access(drcontext, INSTR_CREATE_swpalb(drcontext, w0, w1, MEM(OPSZ_1)),
                READS_AND_WRITES_MEMORY, 1);
    test_access(drcontext, INSTR_CREATE_swpalh(drcontext, w0, w1, MEM(OPSZ_2)),
                READS_AND_WRITES_MEMORY, 2);
    test_access(drcontext, INSTR_CREATE_swpal(drcontext, w0, w1, MEM(OPSZ_4)),
                READS_AND_WRITES_MEMORY, 4);
    test_access(drcontext, INSTR_CREATE_swpal(drcontext, x0, x1, MEM(OPSZ_8)),
                READS_AND_WRITES_MEMORY, 8);

    test_access(drcontext, INSTR_CREATE_swplb(drcontext, w0, w1, MEM(OPSZ_1)),
                READS_AND_WRITES_MEMORY, 1);
    test_access(drcontext, INSTR_CREATE_swplh(drcontext, w0, w1, MEM(OPSZ_2)),
                READS_AND_WRITES_MEMORY, 2);
    test_access(drcontext, INSTR_CREATE_swpl(drcontext, w0, w1, MEM(OPSZ_4)),
                READS_AND_WRITES_MEMORY, 4);
    test_access(drcontext, INSTR_CREATE_swpl(drcontext, x0, x1, MEM(OPSZ_8)),
                READS_AND_WRITES_MEMORY, 8);

    test_access(drcontext, INSTR_CREATE_dc_zva(drcontext, x0), WRITES_MEMORY, 64);
    test_access(drcontext, INSTR_CREATE_dc_zva(drcontext, x0), WRITES_MEMORY, 256);
    test_access(drcontext, INSTR_CREATE_dc_zva(drcontext, x0), WRITES_MEMORY, 512);
    test_access(drcontext, INSTR_CREATE_dc_zva(drcontext, x0), WRITES_MEMORY, 1024);
#undef MEM

    // Test accesses that cross a page boundary with the three different translation
    // granules.
    test_page_crossing_ldp(drcontext, /*page_size=*/4 * 1024);
    test_page_crossing_ldp(drcontext, /*page_size=*/16 * 1024);
    test_page_crossing_ldp(drcontext, /*page_size=*/64 * 1024);
}

void
test_prefetch_cache(void *drcontext, instr_t *instr, trace_type_t operation)
{
    const addr_t ACCESS_ADDR = 0xff80000100;
    const addr_t BASE_ADDR = 0x80000000;
    const uint64 cpuid = 8;

    auto ilist = instrlist_create(drcontext);
    instrlist_append(ilist, instr);

    auto memref_setup = generate_markers(cpuid, /*time=*/1000, /*vl_bytes=*/64);

    append_refs(memref_setup,
                {
                    { gen_instr(THREAD0), instr },
                    { gen_data_type(THREAD0, operation, ACCESS_ADDR, 1), nullptr },
                    { gen_exit(THREAD0), nullptr },
                });

    const auto memrefs =
        add_encodings_to_memrefs(ilist, memref_setup, BASE_ADDR, false, true);

    const auto traces = process_trace(memrefs);
    ASSERT_EQ(traces.size(), 1);
    const auto trace = traces.at(cpuid);

    ASSERT_EQ(trace.size(), 3);

    ASSERT_EQ(trace[2].generic.type, ASTF_REC_INSTR);
    const auto &astf_instr = trace[2].instr;
    ASSERT_EQ(astf_instr.xattr_mode, ASTF_INSTR_XATTR_NONE);
    ASSERT_EQ(astf_instr.ea_tagged, 0);
    ASSERT_EQ(astf_instr.trap, 0);
    ASSERT_EQ(astf_instr.is_branch, 0);
    ASSERT_EQ(astf_instr.is_read, 0);
    ASSERT_EQ(astf_instr.is_write, 0);
    ASSERT_EQ(astf_instr.ea_valid, 1);
    ASSERT_EQ(astf_instr.extra_eas, 0);
    ASSERT_EQ(astf_instr.ea_size, 0);
    ASSERT_EQ(astf_instr.iword, instr_get_raw_word(instr, 0));
    ASSERT_EQ(astf_instr.ea, ACCESS_ADDR);

    instrlist_clear_and_destroy(drcontext, ilist);
}

void
test_prefetch_instrs(void *drcontext)
{
    const addr_t BASE_ADDR = 0x80000000;
    // A selection of prefetch operations to test with. For an explanation of what these
    // mean see:
    // https://developer.arm.com/documentation/ddi0602/2026-03/Base-Instructions/
    //      PRFM--register---Prefetch-memory--register--
    const auto pldl1keep = opnd_create_immed_int(0x00, OPSZ_5b);
    const auto plil1strm = opnd_create_immed_int(0x09, OPSZ_5b);
    const auto pstl2keep = opnd_create_immed_int(0x12, OPSZ_5b);
    const auto pldl3strm = opnd_create_immed_int(0x05, OPSZ_5b);

    test_prefetch_cache(
        drcontext,
        INSTR_CREATE_prfm(
            drcontext, pldl1keep,
            opnd_create_rel_addr(reinterpret_cast<app_pc>(BASE_ADDR + 16), OPSZ_0)),
        TRACE_TYPE_PREFETCH_READ_L1);
    test_prefetch_cache(drcontext,
                        INSTR_CREATE_prfm(drcontext, plil1strm,
                                          opnd_create_base_disp_aarch64(
                                              DR_REG_X1, DR_REG_W2, DR_EXTEND_UXTW, true,
                                              0, DR_OPND_DEFAULT, OPSZ_0)),
                        TRACE_TYPE_PREFETCH_INSTR_L1_NT);
    test_prefetch_cache(
        drcontext,
        INSTR_CREATE_prfm(drcontext, pstl2keep,
                          opnd_create_base_disp(DR_REG_X3, DR_REG_NULL, 0, 64, OPSZ_0)),
        TRACE_TYPE_PREFETCH_WRITE_L2);
    test_prefetch_cache(
        drcontext,
        INSTR_CREATE_prfum(drcontext, pldl3strm,
                           opnd_create_base_disp(DR_REG_X4, DR_REG_NULL, 0, -16, OPSZ_0)),
        TRACE_TYPE_PREFETCH_READ_L3_NT);
}

void
test_cache_maintenance_instrs(void *drcontext)
{
    // Test the "xyz by VA" cache maintenance operations include correct address
    // information.
    const auto x0 = opnd_create_reg(DR_REG_X0);

    test_prefetch_cache(drcontext, INSTR_CREATE_dc_civac(drcontext, x0),
                        TRACE_TYPE_DATA_FLUSH);
    test_prefetch_cache(drcontext, INSTR_CREATE_dc_cvac(drcontext, x0),
                        TRACE_TYPE_DATA_FLUSH);
    test_prefetch_cache(drcontext, INSTR_CREATE_dc_cvau(drcontext, x0),
                        TRACE_TYPE_DATA_FLUSH);
    test_prefetch_cache(drcontext, INSTR_CREATE_dc_cvap(drcontext, x0),
                        TRACE_TYPE_DATA_FLUSH);
    test_prefetch_cache(drcontext, INSTR_CREATE_dc_cvadp(drcontext, x0),
                        TRACE_TYPE_DATA_FLUSH);
    test_prefetch_cache(drcontext, INSTR_CREATE_dc_ivac(drcontext, x0),
                        TRACE_TYPE_DATA_FLUSH);

    test_prefetch_cache(drcontext, INSTR_CREATE_ic_ivau(drcontext, x0),
                        TRACE_TYPE_INSTR_FLUSH);
}

void
test_branch(void *drcontext,
            std::function<instr_t *(void *drcontext, opnd_t branch_target)> create_branch,
            trace_type_t branch_type)
{
    const addr_t BASE_ADDR = 0x80000000;
    const uint64 cpuid = 16;

    const auto branch_taken = branch_type != TRACE_TYPE_INSTR_UNTAKEN_JUMP;

    auto ilist = instrlist_create(drcontext);
    auto branch_target = INSTR_CREATE_label(drcontext);
    auto branch_instr = create_branch(drcontext, opnd_create_instr(branch_target));
    auto nop1 = INSTR_CREATE_nop(drcontext);
    auto nop2 = INSTR_CREATE_nop(drcontext);
    instrlist_append(ilist, branch_instr);
    instrlist_append(ilist, nop1);
    instrlist_append(ilist, branch_target);
    instrlist_append(ilist, nop2);

    auto memref_setup = generate_markers(cpuid, /*time=*/1000, /*vl_bytes=*/128);

    memref_setup.push_back(
        { gen_marker(THREAD0, TRACE_MARKER_TYPE_BRANCH_TARGET, 0), branch_target });
    memref_setup.push_back({ gen_instr_type(branch_type, THREAD0), branch_instr });

    if (!branch_taken) {
        memref_setup.push_back({ gen_instr(THREAD0), nop1 });
    }
    memref_setup.push_back({ gen_instr(THREAD0), nop2 });

    memref_setup.push_back({ gen_exit(THREAD0), nullptr });

    const auto memrefs =
        add_encodings_to_memrefs(ilist, memref_setup, BASE_ADDR, false, true);

    const auto traces = process_trace(memrefs);
    ASSERT_EQ(traces.size(), 1);
    const auto trace = traces.at(cpuid);

    ASSERT_EQ(trace.size(), branch_taken ? 4 : 5);

    ASSERT_EQ(trace[2].generic.type, ASTF_REC_INSTR);
    const auto &instr = trace[2].instr;
    ASSERT_EQ(instr.xattr_mode, ASTF_INSTR_XATTR_NONE);
    ASSERT_EQ(instr.ea_tagged, 0);
    ASSERT_EQ(instr.trap, 0);
    ASSERT_EQ(instr.is_branch, 1);
    ASSERT_EQ(instr.is_read, 0);
    ASSERT_EQ(instr.is_write, 0);
    ASSERT_EQ(instr.ea_valid, branch_taken ? 1 : 0);
    ASSERT_EQ(instr.extra_eas, 0);
    ASSERT_EQ(instr.ea_size, 0);
    ASSERT_EQ(instr.iword, instr_get_raw_word(branch_instr, 0));

    const auto branch_target_addr = BASE_ADDR + instr_get_offset(branch_target);
    ASSERT_EQ(instr.ea, branch_taken ? branch_target_addr : 0);

    ASSERT_EQ(trace[3].generic.type, ASTF_REC_INSTR);
    ASSERT_EQ(trace[3].instr.pc,
              branch_taken ? branch_target_addr : BASE_ADDR + instr_get_offset(nop1));

    instrlist_clear_and_destroy(drcontext, ilist);
}

void
test_branch_instrs(void *drcontext)
{
    auto create_b = [](void *drcontext, opnd_t branch_target) {
        return INSTR_CREATE_b(drcontext, branch_target);
    };
    auto create_bl = [](void *drcontext, opnd_t branch_target) {
        return INSTR_CREATE_bl(drcontext, branch_target);
    };

    auto create_bcond = [](void *drcontext, opnd_t branch_target) {
        return XINST_CREATE_jump_cond(drcontext, DR_PRED_EQ, branch_target);
    };

    auto create_cbz = [](void *drcontext, opnd_t branch_target) {
        return INSTR_CREATE_cbz(drcontext, branch_target, opnd_create_reg(DR_REG_X0));
    };

    auto create_tbz = [](void *drcontext, opnd_t branch_target) {
        return INSTR_CREATE_tbz(drcontext, branch_target, opnd_create_reg(DR_REG_X1),
                                OPND_CREATE_INTPTR(3));
    };

    auto create_br = [](void *drcontext, opnd_t branch_target) {
        (void)branch_target;
        return INSTR_CREATE_br(drcontext, opnd_create_reg(DR_REG_X2));
    };

    auto create_blr = [](void *drcontext, opnd_t branch_target) {
        (void)branch_target;
        return INSTR_CREATE_blr(drcontext, opnd_create_reg(DR_REG_X3));
    };

    auto create_ret = [](void *drcontext, opnd_t branch_target) {
        (void)branch_target;
        return INSTR_CREATE_ret(drcontext, opnd_create_reg(DR_REG_X30));
    };

    test_branch(drcontext, create_b, TRACE_TYPE_INSTR_DIRECT_JUMP);
    test_branch(drcontext, create_bl, TRACE_TYPE_INSTR_DIRECT_CALL);
    test_branch(drcontext, create_bcond, TRACE_TYPE_INSTR_TAKEN_JUMP);
    test_branch(drcontext, create_bcond, TRACE_TYPE_INSTR_UNTAKEN_JUMP);
    test_branch(drcontext, create_cbz, TRACE_TYPE_INSTR_TAKEN_JUMP);
    test_branch(drcontext, create_cbz, TRACE_TYPE_INSTR_UNTAKEN_JUMP);
    test_branch(drcontext, create_tbz, TRACE_TYPE_INSTR_TAKEN_JUMP);
    test_branch(drcontext, create_tbz, TRACE_TYPE_INSTR_UNTAKEN_JUMP);

    test_branch(drcontext, create_br, TRACE_TYPE_INSTR_INDIRECT_JUMP);
    test_branch(drcontext, create_blr, TRACE_TYPE_INSTR_INDIRECT_CALL);
    test_branch(drcontext, create_ret, TRACE_TYPE_INSTR_RETURN);
}

void
test_thread_migration(void *drcontext)
{
    // Trace a thread that starts on one core and migrates to another.
    // Check that two astf traces are produced (one for each core) and the contents are
    // correct.

    const addr_t BASE_ADDR = 0x80000000;
    const uint64 time_on_cpu1 = 1000;
    const uint64 time_on_cpu2 = 2000;
    const uint64 vl_bytes = 256;
    const uint64 cpu1_id = 1;
    const uint64 cpu2_id = 2;

    const auto w0 = opnd_create_reg(DR_REG_W0);
    const auto w1 = opnd_create_reg(DR_REG_W1);
    const auto w2 = opnd_create_reg(DR_REG_W2);
    const auto w3 = opnd_create_reg(DR_REG_W3);
    const auto w4 = opnd_create_reg(DR_REG_W4);

    // It doesn't matter what these instructions are, they just need to have different
    // encodings so we can check they come out in the right place.
    auto add1 = INSTR_CREATE_add(drcontext, w0, w1, w2);
    auto add2 = INSTR_CREATE_add(drcontext, w1, w2, w3);
    auto add3 = INSTR_CREATE_add(drcontext, w2, w3, w4);
    auto ilist = instrlist_create(drcontext);
    instrlist_append(ilist, add1);
    instrlist_append(ilist, add2);
    instrlist_append(ilist, add3);

    auto memref_setup = generate_markers(cpu1_id, time_on_cpu1, vl_bytes);

    append_refs(
        memref_setup,
        {
            { gen_instr(THREAD0), add1 },
            { gen_instr(THREAD0), add2 },
            { gen_marker(THREAD0, TRACE_MARKER_TYPE_TIMESTAMP, time_on_cpu2), nullptr },
            { gen_marker(THREAD0, TRACE_MARKER_TYPE_CPU_ID, cpu2_id), nullptr },
            { gen_instr(THREAD0), add3 },
            { gen_exit(THREAD0), nullptr },
        });

    const auto memrefs =
        add_encodings_to_memrefs(ilist, memref_setup, BASE_ADDR, false, true);

    const auto traces = process_trace(memrefs);
    ASSERT_EQ(traces.size(), 2);
    const auto cpu1_trace = traces.at(cpu1_id);
    const auto cpu2_trace = traces.at(cpu2_id);

    ASSERT_EQ(cpu1_trace.size(), 5);

    ASSERT_EQ(cpu1_trace[0].generic.type, ASTF_REC_TIMESTAMP);
    check_timestamp(cpu1_trace[0].timestamp, time_on_cpu1);

    ASSERT_EQ(cpu1_trace[1].generic.type, ASTF_REC_CONTEXT);
    check_context(cpu1_trace[1].context, vl_bytes, THREAD0);

    ASSERT_EQ(cpu1_trace[2].generic.type, ASTF_REC_INSTR);
    ASSERT_EQ(cpu1_trace[2].instr.iword, instr_get_raw_word(add1, 0));
    ASSERT_EQ(cpu1_trace[2].instr.pc, BASE_ADDR);

    ASSERT_EQ(cpu1_trace[3].generic.type, ASTF_REC_INSTR);
    ASSERT_EQ(cpu1_trace[3].instr.iword, instr_get_raw_word(add2, 0));
    ASSERT_EQ(cpu1_trace[3].instr.pc, BASE_ADDR + instr_get_offset(add2));

    ASSERT_EQ(cpu1_trace[4].generic.type, ASTF_REC_TIMESTAMP);
    check_timestamp(cpu1_trace[4].timestamp, time_on_cpu2);

    ASSERT_EQ(cpu2_trace.size(), 3);

    ASSERT_EQ(cpu2_trace[0].generic.type, ASTF_REC_TIMESTAMP);
    check_timestamp(cpu2_trace[0].timestamp, time_on_cpu2);

    ASSERT_EQ(cpu2_trace[1].generic.type, ASTF_REC_CONTEXT);
    check_context(cpu2_trace[1].context, vl_bytes, THREAD0);

    ASSERT_EQ(cpu2_trace[2].generic.type, ASTF_REC_INSTR);
    ASSERT_EQ(cpu2_trace[2].instr.iword, instr_get_raw_word(add3, 0));
    ASSERT_EQ(cpu2_trace[2].instr.pc, BASE_ADDR + instr_get_offset(add3));

    instrlist_clear_and_destroy(drcontext, ilist);
}

void
test_multiple_threads(void *drcontext)
{
    const memref_tid_t thread1 = 1;
    const memref_tid_t thread2 = 2;
    const addr_t BASE_ADDR = 0x80000000;
    const uint64 time_thread1 = 1000;
    const uint64 time_thread2 = 2000;
    const uint64 time_thread1_resumed = 3000;
    const uint64 vl_bytes = 16;
    const uint64 cpuid = 3;

    const auto w0 = opnd_create_reg(DR_REG_W0);
    const auto w1 = opnd_create_reg(DR_REG_W1);
    const auto w2 = opnd_create_reg(DR_REG_W2);
    const auto w3 = opnd_create_reg(DR_REG_W3);
    const auto w4 = opnd_create_reg(DR_REG_W4);

    auto add1 = INSTR_CREATE_add(drcontext, w0, w1, w2);
    auto add2 = INSTR_CREATE_add(drcontext, w1, w2, w3);
    auto add3 = INSTR_CREATE_add(drcontext, w2, w3, w4);
    auto ilist = instrlist_create(drcontext);
    instrlist_append(ilist, add1);
    instrlist_append(ilist, add2);
    instrlist_append(ilist, add3);

    auto memref_setup = generate_markers(cpuid, time_thread1, vl_bytes, thread1);
    memref_setup.push_back({ gen_instr(thread1), add1 });

    append_refs(memref_setup, generate_markers(cpuid, time_thread2, vl_bytes, thread2));

    append_refs(
        memref_setup,
        {
            { gen_instr(thread2), add2 },
            // ----- resume thread 1.
            { gen_marker(thread1, TRACE_MARKER_TYPE_TIMESTAMP, time_thread1_resumed),
              nullptr },
            { gen_marker(thread1, TRACE_MARKER_TYPE_CPU_ID, cpuid), nullptr },
            { gen_instr(thread1), add3 },
            // ----- exit both threads.
            { gen_exit(thread2), nullptr },
            { gen_exit(thread1), nullptr },
        });

    const auto memrefs =
        add_encodings_to_memrefs(ilist, memref_setup, BASE_ADDR, false, true);

    const auto traces = process_trace(memrefs);
    ASSERT_EQ(traces.size(), 1);
    const auto trace = traces.at(cpuid);

    ASSERT_EQ(trace.size(), 9);

    // ----- start thread 1.
    ASSERT_EQ(trace[0].generic.type, ASTF_REC_TIMESTAMP);
    check_timestamp(trace[0].timestamp, time_thread1);

    ASSERT_EQ(trace[1].generic.type, ASTF_REC_CONTEXT);
    check_context(trace[1].context, vl_bytes, thread1);

    ASSERT_EQ(trace[2].generic.type, ASTF_REC_INSTR);
    ASSERT_EQ(trace[2].instr.iword, instr_get_raw_word(add1, 0));
    ASSERT_EQ(trace[2].instr.pc, BASE_ADDR);

    // ----- start thread 2.
    ASSERT_EQ(trace[3].generic.type, ASTF_REC_TIMESTAMP);
    check_timestamp(trace[3].timestamp, time_thread2);

    ASSERT_EQ(trace[4].generic.type, ASTF_REC_CONTEXT);
    check_context(trace[4].context, vl_bytes, thread2);

    ASSERT_EQ(trace[5].generic.type, ASTF_REC_INSTR);
    ASSERT_EQ(trace[5].instr.iword, instr_get_raw_word(add2, 0));
    ASSERT_EQ(trace[5].instr.pc, BASE_ADDR + instr_get_offset(add2));

    // ----- resume thread 1.
    ASSERT_EQ(trace[6].generic.type, ASTF_REC_TIMESTAMP);
    check_timestamp(trace[6].timestamp, time_thread1_resumed);

    ASSERT_EQ(trace[7].generic.type, ASTF_REC_CONTEXT);
    check_context(trace[7].context, vl_bytes, thread1);

    ASSERT_EQ(trace[8].generic.type, ASTF_REC_INSTR);
    ASSERT_EQ(trace[8].instr.iword, instr_get_raw_word(add3, 0));
    ASSERT_EQ(trace[8].instr.pc, BASE_ADDR + instr_get_offset(add3));

    instrlist_clear_and_destroy(drcontext, ilist);
}

void
test_syscall(void *drcontext)
{
    const addr_t BASE_ADDR = 0x80000000;
    const uint64 start_time = 1000;
    const uint64 vl_bytes = 32;
    const uint64 cpuid = 10;

    const auto x0 = opnd_create_reg(DR_REG_X0);
    const auto x8 = opnd_create_reg(DR_REG_X8);
    const auto x19 = opnd_create_reg(DR_REG_X19);

    auto svc = INSTR_CREATE_svc(drcontext, OPND_CREATE_INT(0));
    auto mov1 = XINST_CREATE_move(drcontext, x0, x8);
    auto mov2 = XINST_CREATE_move(drcontext, x19, x0);
    auto ilist = instrlist_create(drcontext);
    instrlist_append(ilist, mov1);
    instrlist_append(ilist, svc);
    instrlist_append(ilist, mov2);

    auto memref_setup = generate_markers(cpuid, start_time, vl_bytes);

    append_refs(memref_setup,
                {
                    { gen_instr(THREAD0), mov1 },
                    { gen_instr(THREAD0), svc },
                    { gen_marker(THREAD0, TRACE_MARKER_TYPE_TIMESTAMP, start_time + 100),
                      nullptr },
                    { gen_marker(THREAD0, TRACE_MARKER_TYPE_CPU_ID, cpuid), nullptr },
                    { gen_marker(THREAD0, TRACE_MARKER_TYPE_SYSCALL, 214), nullptr },
                    { gen_marker(THREAD0, TRACE_MARKER_TYPE_TIMESTAMP, start_time + 200),
                      nullptr },
                    { gen_marker(THREAD0, TRACE_MARKER_TYPE_CPU_ID, cpuid), nullptr },
                    { gen_instr(THREAD0), mov2 },
                    { gen_exit(THREAD0), nullptr },
                });

    const auto memrefs =
        add_encodings_to_memrefs(ilist, memref_setup, BASE_ADDR, false, true);

    const auto traces = process_trace(memrefs);
    ASSERT_EQ(traces.size(), 1);
    const auto trace = traces.at(cpuid);

    ASSERT_EQ(trace.size(), 7);
    ASSERT_EQ(trace[0].generic.type, ASTF_REC_TIMESTAMP);
    check_timestamp(trace[0].timestamp, start_time);

    ASSERT_EQ(trace[1].generic.type, ASTF_REC_CONTEXT);
    check_context(trace[1].context, vl_bytes, THREAD0);

    // First mov instruction.
    ASSERT_EQ(trace[2].generic.type, ASTF_REC_INSTR);
    ASSERT_EQ(trace[2].instr.xattr_mode, ASTF_INSTR_XATTR_NONE);
    ASSERT_EQ(trace[2].instr.ea_tagged, 0);
    ASSERT_EQ(trace[2].instr.trap, 0);
    ASSERT_EQ(trace[2].instr.is_branch, 0);
    ASSERT_EQ(trace[2].instr.is_read, 0);
    ASSERT_EQ(trace[2].instr.is_write, 0);
    ASSERT_EQ(trace[2].instr.ea_valid, 0);
    ASSERT_EQ(trace[2].instr.extra_eas, 0);
    ASSERT_EQ(trace[2].instr.ea_size, 0);
    ASSERT_EQ(trace[2].instr.iword, instr_get_raw_word(mov1, 0));
    ASSERT_EQ(trace[2].instr.pc, BASE_ADDR + instr_get_offset(mov1));

    // svc instruction.
    ASSERT_EQ(trace[3].generic.type, ASTF_REC_INSTR);
    ASSERT_EQ(trace[3].instr.xattr_mode, ASTF_INSTR_XATTR_NONE);
    ASSERT_EQ(trace[3].instr.ea_tagged, 0);
    ASSERT_EQ(trace[3].instr.trap, 1);
    ASSERT_EQ(trace[3].instr.is_branch, 0);
    ASSERT_EQ(trace[3].instr.is_read, 0);
    ASSERT_EQ(trace[3].instr.is_write, 0);
    ASSERT_EQ(trace[3].instr.ea_valid, 0);
    ASSERT_EQ(trace[3].instr.extra_eas, 0);
    ASSERT_EQ(trace[3].instr.ea_size, 0);
    ASSERT_EQ(trace[3].instr.iword, instr_get_raw_word(svc, 0));
    ASSERT_EQ(trace[3].instr.pc, BASE_ADDR + instr_get_offset(svc));

    ASSERT_EQ(trace[4].generic.type, ASTF_REC_TIMESTAMP);
    check_timestamp(trace[4].timestamp, start_time + 200);

    ASSERT_EQ(trace[5].generic.type, ASTF_REC_CONTEXT);
    check_context(trace[5].context, vl_bytes, THREAD0);

    ASSERT_EQ(trace[6].generic.type, ASTF_REC_INSTR);
    ASSERT_EQ(trace[6].instr.xattr_mode, ASTF_INSTR_XATTR_NONE);
    ASSERT_EQ(trace[6].instr.ea_tagged, 0);
    ASSERT_EQ(trace[6].instr.trap, 0);
    ASSERT_EQ(trace[6].instr.is_branch, 0);
    ASSERT_EQ(trace[6].instr.is_read, 0);
    ASSERT_EQ(trace[6].instr.is_write, 0);
    ASSERT_EQ(trace[6].instr.ea_valid, 0);
    ASSERT_EQ(trace[6].instr.extra_eas, 0);
    ASSERT_EQ(trace[6].instr.ea_size, 0);
    ASSERT_EQ(trace[6].instr.iword, instr_get_raw_word(mov2, 0));
    ASSERT_EQ(trace[6].instr.pc, BASE_ADDR + instr_get_offset(mov2));

    instrlist_clear_and_destroy(drcontext, ilist);
}

void
sanity_check_instruction(const astf_record &record, addr_t base_addr, instr_t *instr)
{
    ASSERT_EQ(record.generic.type, ASTF_REC_INSTR);
    ASSERT_EQ(record.instr.iword, instr_get_raw_word(instr, 0));
    ASSERT_EQ(record.instr.pc, base_addr + instr_get_offset(instr));
}

void
test_signal_handler(void *drcontext)
{
    const addr_t BASE_ADDR = 0x80000000;
    const uint64 start_time = 1000;
    const uint64 vl_bytes = 64;
    const uint64 cpuid = 8;

    const auto w0 = opnd_create_reg(DR_REG_W0);
    const auto w8 = opnd_create_reg(DR_REG_W8);
    const auto wzr = opnd_create_reg(DR_REG_WZR);
    const auto x30 = opnd_create_reg(DR_REG_X30);
    const auto sp = opnd_create_reg(DR_REG_SP);

    // These instructions are mostly arbitrary as far as the test is concerned but they
    // are taken from a real trace.
    auto movz = INSTR_CREATE_movz(drcontext, w8, OPND_CREATE_INT(0x8b),
                                  OPND_CREATE_INT(0));                    // mov w8, #0x8b
    auto sigreturn_svc = INSTR_CREATE_svc(drcontext, OPND_CREATE_INT(0)); // svc #0x0

    // signal handler:
    //   sub sp, sp, #0x10 (16)
    //   str w0, [sp, #12]
    //   nop
    //   add sp, sp, #0x10 (16)
    //   ret
    auto sub = INSTR_CREATE_sub(drcontext, sp, sp, OPND_CREATE_INT(0x10));
    auto str = INSTR_CREATE_str(
        drcontext, opnd_create_base_disp(DR_REG_SP, DR_REG_NULL, 0, 12, OPSZ_4), w0);
    auto nop = INSTR_CREATE_nop(drcontext);
    auto add = INSTR_CREATE_add(drcontext, sp, sp, OPND_CREATE_INT(16));
    auto ret = INSTR_CREATE_ret(drcontext, x30);

    // application code:
    auto tgkill_svc = INSTR_CREATE_svc(drcontext, OPND_CREATE_INT(0x0));
    auto cmn = INSTR_CREATE_adds_imm(drcontext, wzr, w0, OPND_CREATE_INT(1),
                                     OPND_CREATE_INT(12)); // cmn w0, #0x1000 (4096)

    auto ilist = instrlist_create(drcontext);
    instrlist_append(ilist, movz);
    instrlist_append(ilist, sigreturn_svc);
    // Add some padding so the addresses aren't contiguous.
    instrlist_append(ilist, INSTR_CREATE_nop(drcontext));
    instrlist_append(ilist, INSTR_CREATE_nop(drcontext));
    instrlist_append(ilist, INSTR_CREATE_nop(drcontext));
    instrlist_append(ilist, INSTR_CREATE_nop(drcontext));
    instrlist_append(ilist, INSTR_CREATE_nop(drcontext));
    // Now add the signal handler.
    instrlist_append(ilist, sub);
    instrlist_append(ilist, str);
    instrlist_append(ilist, nop);
    instrlist_append(ilist, add);
    instrlist_append(ilist, ret);
    // More padding.
    instrlist_append(ilist, INSTR_CREATE_nop(drcontext));
    instrlist_append(ilist, INSTR_CREATE_nop(drcontext));
    instrlist_append(ilist, INSTR_CREATE_nop(drcontext));
    instrlist_append(ilist, INSTR_CREATE_nop(drcontext));
    instrlist_append(ilist, INSTR_CREATE_nop(drcontext));
    // And finally the "application" code.
    instrlist_append(ilist, tgkill_svc);
    instrlist_append(ilist, cmn);

    auto memref_setup = generate_markers(cpuid, start_time, vl_bytes);

    append_refs(memref_setup,
                {
                    // Trace starts at the syscall that raises the signal.
                    { gen_instr(THREAD0), tgkill_svc },
                    { gen_marker(THREAD0, TRACE_MARKER_TYPE_TIMESTAMP, start_time + 100),
                      nullptr },
                    { gen_marker(THREAD0, TRACE_MARKER_TYPE_CPU_ID, cpuid), nullptr },
                    { gen_marker(THREAD0, TRACE_MARKER_TYPE_SYSCALL, 131), nullptr },
                    { gen_marker(THREAD0, TRACE_MARKER_TYPE_TIMESTAMP, start_time + 200),
                      nullptr },
                    { gen_marker(THREAD0, TRACE_MARKER_TYPE_CPU_ID, cpuid), nullptr },
                    { gen_marker(THREAD0, TRACE_MARKER_TYPE_KERNEL_EVENT, 0), nullptr },
                    { gen_marker(THREAD0, TRACE_MARKER_TYPE_SIGNAL_NUMBER, 10), nullptr },
                    { gen_marker(THREAD0, TRACE_MARKER_TYPE_TIMESTAMP, start_time + 300),
                      nullptr },
                    { gen_marker(THREAD0, TRACE_MARKER_TYPE_CPU_ID, cpuid), nullptr },

                    // Trace the signal handler execution.
                    { gen_instr(THREAD0), sub },
                    { gen_instr(THREAD0), str },
                    { gen_data(THREAD0, /*load=*/false, 0x0000fffff729ed6c, 4), nullptr },
                    { gen_instr(THREAD0), nop },
                    { gen_instr(THREAD0), add },
                    { gen_marker(THREAD0, TRACE_MARKER_TYPE_BRANCH_TARGET, 0), movz },
                    { gen_instr_type(TRACE_TYPE_INSTR_RETURN, THREAD0), ret },
                    { gen_instr(THREAD0), movz },
                    { gen_instr(THREAD0), sigreturn_svc },

                    { gen_marker(THREAD0, TRACE_MARKER_TYPE_TIMESTAMP, start_time + 400),
                      nullptr },
                    { gen_marker(THREAD0, TRACE_MARKER_TYPE_CPU_ID, cpuid), nullptr },
                    { gen_marker(THREAD0, TRACE_MARKER_TYPE_SYSCALL, 139), nullptr },
                    { gen_marker(THREAD0, TRACE_MARKER_TYPE_KERNEL_XFER, 0), nullptr },
                    { gen_marker(THREAD0, TRACE_MARKER_TYPE_TIMESTAMP, start_time + 500),
                      nullptr },
                    { gen_marker(THREAD0, TRACE_MARKER_TYPE_CPU_ID, cpuid), nullptr },
                    { gen_instr(THREAD0), cmn },

                    { gen_exit(THREAD0), nullptr },
                });

    const auto memrefs =
        add_encodings_to_memrefs(ilist, memref_setup, BASE_ADDR, false, true);

    const auto traces = process_trace(memrefs);
    ASSERT_EQ(traces.size(), 1);
    const auto trace = traces.at(cpuid);

    ASSERT_EQ(trace.size(), 16);

    ASSERT_EQ(trace[0].generic.type, ASTF_REC_TIMESTAMP);
    check_timestamp(trace[0].timestamp, start_time + 200);

    ASSERT_EQ(trace[1].generic.type, ASTF_REC_CONTEXT);
    check_context(trace[1].context, vl_bytes, THREAD0);

    sanity_check_instruction(trace[2], BASE_ADDR, tgkill_svc);

    ASSERT_EQ(trace[3].generic.type, ASTF_REC_TIMESTAMP);
    check_timestamp(trace[3].timestamp, start_time + 300);

    ASSERT_EQ(trace[4].generic.type, ASTF_REC_CONTEXT);
    check_context(trace[4].context, vl_bytes, THREAD0);

    sanity_check_instruction(trace[5], BASE_ADDR, sub);
    sanity_check_instruction(trace[6], BASE_ADDR, str);
    sanity_check_instruction(trace[7], BASE_ADDR, nop);
    sanity_check_instruction(trace[8], BASE_ADDR, add);
    sanity_check_instruction(trace[9], BASE_ADDR, ret);
    sanity_check_instruction(trace[10], BASE_ADDR, movz);
    sanity_check_instruction(trace[11], BASE_ADDR, sigreturn_svc);

    ASSERT_EQ(trace[12].generic.type, ASTF_REC_TIMESTAMP);
    check_timestamp(trace[12].timestamp, start_time + 400);

    ASSERT_EQ(trace[13].generic.type, ASTF_REC_TIMESTAMP);
    check_timestamp(trace[13].timestamp, start_time + 500);

    ASSERT_EQ(trace[14].generic.type, ASTF_REC_CONTEXT);
    check_context(trace[14].context, vl_bytes, THREAD0);

    sanity_check_instruction(trace[15], BASE_ADDR, cmn);

    instrlist_clear_and_destroy(drcontext, ilist);
}

// Test an SVE predicated contiguous load or store.
void
test_sve_contiguous_access(void *drcontext, instr_t *ldst, access_type_t access_type,
                           uint64 element_size, uint64 active_elements,
                           addr_t access_addr = 0x0000bd83b95e3df8,
                           bool expect_page_crossing = false)
{
    const addr_t BASE_ADDR = 0x80000000;
    const uint64 cpuid = 5;

    auto ilist = instrlist_create(drcontext);
    instrlist_append(ilist, ldst);

    auto memref_setup = generate_markers(cpuid);

    memref_setup.push_back({ gen_instr(THREAD0), ldst });

    for (uint64 i = 0; i < active_elements; i++) {
        memref_setup.push_back({ gen_data(THREAD0, TESTANY(READS_MEMORY, access_type),
                                          access_addr + i * element_size, element_size),
                                 nullptr });
    }

    memref_setup.push_back({ gen_exit(THREAD0), nullptr });

    const auto memrefs =
        add_encodings_to_memrefs(ilist, memref_setup, BASE_ADDR, false, true);
    const uint32_t iword = instr_get_raw_word(ldst, 0);

    const auto traces = process_trace(memrefs);
    ASSERT_EQ(traces.size(), 1);
    const auto trace = traces.at(cpuid);

    // The per-lane accesses are contiguous so they should have been merged and recorded
    // as a single access or two accesses if it crosses a page boundary.
    ASSERT_EQ(trace.size(), expect_page_crossing ? 4 : 3);

    ASSERT_EQ(trace[2].generic.type, ASTF_REC_INSTR);
    const auto &instr = trace[2].instr;
    ASSERT_EQ(instr.xattr_mode, ASTF_INSTR_XATTR_NONE);
    ASSERT_EQ(instr.ea_tagged, 0);
    ASSERT_EQ(instr.trap, 0);
    ASSERT_EQ(instr.is_branch, 0);
    ASSERT_EQ(instr.is_read, TESTANY(READS_MEMORY, access_type) ? 1 : 0);
    ASSERT_EQ(instr.is_write, TESTANY(WRITES_MEMORY, access_type) ? 1 : 0);
    ASSERT_EQ(instr.iword, iword);
    ASSERT_EQ(instr.ea, access_addr);
    ASSERT_EQ(instr.ea_valid, 1);

    const auto full_access_size = element_size * active_elements;
    if (expect_page_crossing) {
        const auto first_access_size =
            ALIGN_FORWARD(access_addr, PAGE_SIZE) - access_addr;
        const auto second_access_size = full_access_size - first_access_size;

        ASSERT_EQ(instr.ea_size, first_access_size - 1);
        ASSERT_EQ(instr.extra_eas, 1);

        ASSERT_EQ(trace[3].generic.type, ASTF_REC_EXTRA_EA);
        check_extra_ea(trace[3].extra_ea, access_type, instr.ea + instr.ea_size + 1,
                       second_access_size);
    } else {
        ASSERT_EQ(instr.ea_size, full_access_size - 1);
        ASSERT_EQ(instr.extra_eas, 0);
    }

    instrlist_clear_and_destroy(drcontext, ilist);
}

void
test_sve_contiguous_loads_and_stores(void *drcontext)
{
    const auto p0_zeroing = opnd_create_predicate_reg(DR_REG_P0, /*merging=*/false);
    const auto p0 = opnd_create_reg(DR_REG_P0);
    const auto mem_b = opnd_create_base_disp(DR_REG_X0, DR_REG_NULL, 0, 0, OPSZ_1);
    const auto mem_h = opnd_create_base_disp(DR_REG_X0, DR_REG_NULL, 0, 0, OPSZ_2);
    const auto mem_w = opnd_create_base_disp(DR_REG_X0, DR_REG_NULL, 0, 0, OPSZ_4);
    const auto mem_d = opnd_create_base_disp(DR_REG_X0, DR_REG_NULL, 0, 0, OPSZ_8);
    const auto z0_b = opnd_create_reg_element_vector(DR_REG_Z0, OPSZ_1);
    const auto z0_h = opnd_create_reg_element_vector(DR_REG_Z0, OPSZ_2);
    const auto z0_s = opnd_create_reg_element_vector(DR_REG_Z0, OPSZ_4);
    const auto z0_d = opnd_create_reg_element_vector(DR_REG_Z0, OPSZ_8);

    test_sve_contiguous_access(
        drcontext, INSTR_CREATE_ld1b_sve_pred(drcontext, z0_b, p0_zeroing, mem_b),
        READS_MEMORY, /*element_size=*/1, /*active_elements=*/32);
    test_sve_contiguous_access(
        drcontext, INSTR_CREATE_ld1h_sve_pred(drcontext, z0_h, p0_zeroing, mem_h),
        READS_MEMORY, /*element_size=*/2, /*active_elements=*/16);
    test_sve_contiguous_access(
        drcontext, INSTR_CREATE_ld1w_sve_pred(drcontext, z0_s, p0_zeroing, mem_w),
        READS_MEMORY, /*element_size=*/4, /*active_elements=*/8);
    test_sve_contiguous_access(
        drcontext, INSTR_CREATE_ld1d_sve_pred(drcontext, z0_d, p0_zeroing, mem_d),
        READS_MEMORY, /*element_size=*/8, /*active_elements=*/4);

    test_sve_contiguous_access(drcontext,
                               INSTR_CREATE_st1b_sve_pred(drcontext, z0_b, p0, mem_b),
                               WRITES_MEMORY, /*element_size=*/1, /*active_elements=*/32);
    test_sve_contiguous_access(drcontext,
                               INSTR_CREATE_st1h_sve_pred(drcontext, z0_h, p0, mem_h),
                               WRITES_MEMORY, /*element_size=*/2, /*active_elements=*/16);
    test_sve_contiguous_access(drcontext,
                               INSTR_CREATE_st1w_sve_pred(drcontext, z0_s, p0, mem_w),
                               WRITES_MEMORY, /*element_size=*/4, /*active_elements=*/8);
    test_sve_contiguous_access(drcontext,
                               INSTR_CREATE_st1d_sve_pred(drcontext, z0_d, p0, mem_d),
                               WRITES_MEMORY, /*element_size=*/8, /*active_elements=*/4);

    // Test a page crossing access.
    test_sve_contiguous_access(
        drcontext, INSTR_CREATE_st3w_sve_pred(drcontext, z0_s, p0, mem_w), WRITES_MEMORY,
        /*element_size=*/4, /*active_elements=*/3 * 8, /*access_addr=*/0x90000000 - 8,
        /*expect_page_crossing=*/true);
}

std::vector<astf_record>
trace_sve_scatter_gather_access(void *drcontext, instr_t *instr, bool load,
                                const std::vector<uint64> &access_addrs,
                                uint64 size_bytes)
{
    const addr_t BASE_ADDR = 0x80000000;
    const uint64 cpuid = 5;

    auto ilist = instrlist_create(drcontext);
    instrlist_append(ilist, instr);

    auto memref_setup = generate_markers(cpuid);
    memref_setup.push_back({ gen_instr(THREAD0), instr });
    for (uint64 addr : access_addrs) {
        memref_setup.push_back({ gen_data(THREAD0, load, addr, size_bytes), nullptr });
    }
    memref_setup.push_back({ gen_exit(THREAD0), nullptr });

    const auto memrefs =
        add_encodings_to_memrefs(ilist, memref_setup, BASE_ADDR, false, true);

    // Don't destroy the instruction so the caller can use it in asserts.
    instrlist_remove(ilist, instr);
    instrlist_destroy(drcontext, ilist);

    const auto traces = process_trace(memrefs);
    ASSERT_EQ(traces.size(), 1);
    return traces.at(cpuid);
}

void
check_sve_scatter_gather_trace(const std::vector<astf_record> &trace, instr_t *instr,
                               access_type_t access_type,
                               const std::vector<uint64> &access_addrs, uint64 size_bytes)
{
    ASSERT_EQ(access_addrs.empty(), false);
    const size_t base_records = 3; // timestamp, context, instruction.
    const size_t extra_ea_records = access_addrs.size() / 2;
    ASSERT_EQ(trace.size(), base_records + extra_ea_records);

    ASSERT_EQ(trace[2].generic.type, ASTF_REC_INSTR);
    const auto &astf_instr = trace[2].instr;
    ASSERT_EQ(astf_instr.xattr_mode, ASTF_INSTR_XATTR_NONE);
    ASSERT_EQ(astf_instr.ea_tagged, 0);
    ASSERT_EQ(astf_instr.trap, 0);
    ASSERT_EQ(astf_instr.is_branch, 0);
    ASSERT_EQ(astf_instr.is_read, TESTANY(READS_MEMORY, access_type) ? 1 : 0);
    ASSERT_EQ(astf_instr.is_write, TESTANY(WRITES_MEMORY, access_type) ? 1 : 0);
    ASSERT_EQ(astf_instr.ea_valid, 1);
    ASSERT_EQ(astf_instr.extra_eas, access_addrs.size() > 1 ? 1 : 0);
    ASSERT_EQ(astf_instr.ea_size, size_bytes - 1);
    ASSERT_EQ(astf_instr.iword, instr_get_raw_word(instr, 0));
    ASSERT_EQ(astf_instr.ea, access_addrs[0]);

    size_t access_index = 1;
    size_t record_index = 3;
    while (access_index < access_addrs.size()) {
        ASSERT_EQ(trace[record_index].generic.type, ASTF_REC_EXTRA_EA);
        if (access_index + 1 < access_addrs.size()) {
            check_extra_ea(
                trace[record_index].extra_ea, access_type, access_addrs[access_index],
                size_bytes, access_addrs[access_index + 1], size_bytes,
                /*expect_more_addresses=*/access_index + 2 < access_addrs.size());
            access_index += 2;
        } else {
            check_extra_ea(trace[record_index].extra_ea, access_type,
                           access_addrs[access_index], size_bytes);
            access_index++;
        }
        record_index++;
    }
}

void
test_sve_scatter_gather(void *drcontext)
{
    const std::vector<uint64> access_addrs = {
        0x0000bd83b95e3df8,
        0x0000bd83b95e3e80,
        0x0000bd83b95e3e10,
        0x0000bd83b95e3f20,
    };
    const uint64 size_bytes = 4;

    const auto z0_s = opnd_create_reg_element_vector(DR_REG_Z0, OPSZ_4);
    const auto p0_zeroing = opnd_create_predicate_reg(DR_REG_P0, /*merging=*/false);
    const auto z1_s_mem = opnd_create_vector_base_disp_aarch64(
        DR_REG_Z1, DR_REG_NULL, OPSZ_4, DR_EXTEND_UXTX, /*scaled=*/false,
        /*disp=*/0, DR_OPND_DEFAULT, OPSZ_4, /*shift=*/0);

    auto ld1w = INSTR_CREATE_ld1w_sve_pred(drcontext, z0_s, p0_zeroing, z1_s_mem);
    ASSERT_EQ(instr_is_gather(ld1w), true);
    const auto gather_trace = trace_sve_scatter_gather_access(
        drcontext, ld1w, /*load=*/true, access_addrs, size_bytes);
    check_sve_scatter_gather_trace(gather_trace, ld1w, READS_MEMORY, access_addrs,
                                   size_bytes);
    instr_destroy(drcontext, ld1w);

    const auto p0 = opnd_create_reg(DR_REG_P0);
    const auto z1_s_store_mem = opnd_create_vector_base_disp_aarch64(
        DR_REG_Z1, DR_REG_NULL, OPSZ_4, DR_EXTEND_UXTX, /*scaled=*/false,
        /*disp=*/0, DR_OPND_DEFAULT, OPSZ_4, /*shift=*/0);

    auto st1w = INSTR_CREATE_st1w_sve_pred(drcontext, z0_s, p0, z1_s_store_mem);
    ASSERT_EQ(instr_is_scatter(st1w), true);
    const auto scatter_trace = trace_sve_scatter_gather_access(
        drcontext, st1w, /*load=*/false, access_addrs, size_bytes);
    check_sve_scatter_gather_trace(scatter_trace, st1w, WRITES_MEMORY, access_addrs,
                                   size_bytes);
    instr_destroy(drcontext, st1w);
}

void
test_skip_refs(void *drcontext)
{
    const addr_t BASE_ADDR = 0x80000000;
    const addr_t ACCESS_ADDR = 0xff80000100;
    const uint64 cpuid = 1;
    const int NUM_LOADS = 50;

    auto ilist = instrlist_create(drcontext);
    const auto w0 = opnd_create_reg(DR_REG_W0);
    auto loop = INSTR_CREATE_label(drcontext);
    auto ldrb = INSTR_CREATE_ldrb(
        drcontext, w0, opnd_create_base_disp(DR_REG_X11, DR_REG_NULL, 0, 0, OPSZ_1));
    auto branch = INSTR_CREATE_b(drcontext, opnd_create_instr(loop));

    instrlist_append(ilist, loop);
    instrlist_append(ilist, ldrb);
    instrlist_append(ilist, branch);

    auto memref_setup = generate_markers(cpuid);

    for (int i = 0; i < NUM_LOADS; i++) {
        memref_setup.push_back({ gen_instr(THREAD0), ldrb });
        memref_setup.push_back(
            { gen_data(THREAD0, /*load=*/true, ACCESS_ADDR, /*size=*/1), nullptr });
        memref_setup.push_back(
            { gen_instr_type(TRACE_TYPE_INSTR_DIRECT_JUMP, THREAD0), branch });
    }

    append_refs(memref_setup,
                {
                    { gen_marker(THREAD0, TRACE_MARKER_TYPE_TIMESTAMP, 2000), nullptr },
                    { gen_marker(THREAD0, TRACE_MARKER_TYPE_CPU_ID, cpuid), nullptr },
                });

    for (int i = 0; i < NUM_LOADS; i++) {
        memref_setup.push_back({ gen_instr(THREAD0), ldrb });
        memref_setup.push_back(
            { gen_data(THREAD0, /*load=*/true, ACCESS_ADDR, /*size=*/1), nullptr });
        memref_setup.push_back(
            { gen_instr_type(TRACE_TYPE_INSTR_DIRECT_JUMP, THREAD0), branch });
    }

    const auto memrefs =
        add_encodings_to_memrefs(ilist, memref_setup, BASE_ADDR, false, true);

    instrlist_clear_and_destroy(drcontext, ilist);

    // First test normal case where all memrefs are processed.
    const auto traces = process_trace(memrefs);

    ASSERT_EQ(traces.size(), 1);
    const auto trace = traces.at(cpuid);

    // The ASTF stream starts with a timestamp record and a context record.
    // Then there are two instruction records for each loop iteration. In the middle is
    // another context record.
    ASSERT_EQ(trace.size(), 203);

    // Test skipping the first 20 refs.
    const auto traces2 = process_trace(memrefs, /*skip_refs=*/20);

    ASSERT_EQ(traces2.size(), 1);
    const auto trace2 = traces2.at(cpuid);

    // ASTF writer skips past the memref markers and some instructions and then waits for
    // a timestamp before turning on the tracer. The tracer always outputs a timestamp
    // record and contest record at the start.
    ASSERT_EQ(trace2.size(), 102);

    // Test skipping 20 refs and then processing 20 refs.
    const auto traces3 = process_trace(memrefs, /*skip_refs=*/20, /*sim_refs=*/20);

    ASSERT_EQ(traces3.size(), 1);
    const auto trace3 = traces3.at(cpuid);

    // The timestamp memref and CPU memref are processed to give a timestamp record and a
    // context record. Then every 3 memrefs in the loop results in 2 instruction records.
    ASSERT_EQ(trace3.size(), 15);
}

void
test_cores_param(void *drcontext)
{
    // Create a trace of 3 threads on 3 cores.
    // Convert it to ASTF with the cores param set to 1 and check that
    // only one ASTF trace is produced.
    const addr_t BASE_ADDR = 0x80000000;
    const uint64 time_on_cpu0 = 1000;
    const uint64 time_on_cpu1 = 2000;
    const uint64 time_on_cpu2 = 3000;
    const uint64 vl_bytes = 256;
    const uint64 cpu0_id = 1;
    const uint64 cpu1_id = 2;
    const uint64 cpu2_id = 3;

    const auto w0 = opnd_create_reg(DR_REG_W0);
    const auto w1 = opnd_create_reg(DR_REG_W1);
    const auto w2 = opnd_create_reg(DR_REG_W2);
    const auto w3 = opnd_create_reg(DR_REG_W3);
    const auto w4 = opnd_create_reg(DR_REG_W4);
    const auto w5 = opnd_create_reg(DR_REG_W5);
    const auto w6 = opnd_create_reg(DR_REG_W6);

    // It doesn't matter what these instructions are, they just need to have different
    // encodings so we can check they come out in the right place.
    auto add1 = INSTR_CREATE_add(drcontext, w0, w1, w2);
    auto add2 = INSTR_CREATE_add(drcontext, w1, w2, w3);
    auto add3 = INSTR_CREATE_add(drcontext, w2, w3, w4);
    auto add4 = INSTR_CREATE_add(drcontext, w3, w4, w5);
    auto add5 = INSTR_CREATE_add(drcontext, w4, w5, w6);
    auto ilist = instrlist_create(drcontext);
    instrlist_append(ilist, add1);
    instrlist_append(ilist, add2);
    instrlist_append(ilist, add3);
    instrlist_append(ilist, add4);
    instrlist_append(ilist, add5);

    auto memref_setup = generate_markers(cpu0_id, time_on_cpu0, vl_bytes);

    append_refs(memref_setup,
                {
                    { gen_instr(THREAD0), add1 },
                    { gen_instr(THREAD0), add2 },
                });

    append_refs(memref_setup, generate_markers(cpu1_id, time_on_cpu1, vl_bytes, THREAD1));

    append_refs(memref_setup,
                { { gen_instr(THREAD1), add3 }, { gen_instr(THREAD1), add4 } });

    append_refs(memref_setup, generate_markers(cpu2_id, time_on_cpu2, vl_bytes, THREAD2));

    append_refs(memref_setup,
                {
                    { gen_instr(THREAD2), add5 },
                    { gen_instr(THREAD0),
                      add1 }, // simulate the scheduler silently switching thread
                    { gen_instr(THREAD0), add2 },
                    { gen_exit(THREAD0), nullptr },
                });

    const auto memrefs =
        add_encodings_to_memrefs(ilist, memref_setup, BASE_ADDR, false, true);

    const auto traces = process_trace(memrefs, /*skip_refs=*/0, /*sim_refs=*/0,
                                      /*num_cores=*/1, /*cpu_scheduling=*/false);
    ASSERT_EQ(traces.size(), 1);

    // use 0 rather than cpu0_id as cpu_scheduling is turned off and everything is on core
    // 0
    const auto cpu0_trace = traces.at(0);

    // expect the following records:
    const std::vector<astf_rectype> expected = {
        ASTF_REC_TIMESTAMP, ASTF_REC_CONTEXT, ASTF_REC_INSTR, ASTF_REC_INSTR,
        ASTF_REC_TIMESTAMP, ASTF_REC_CONTEXT, ASTF_REC_INSTR, ASTF_REC_INSTR,
        ASTF_REC_TIMESTAMP, ASTF_REC_CONTEXT, ASTF_REC_INSTR, ASTF_REC_CONTEXT,
        ASTF_REC_INSTR,     ASTF_REC_INSTR,
    };

    ASSERT_EQ(cpu0_trace.size(), expected.size());

    for (size_t i = 0; i < expected.size(); ++i) {
        ASSERT_EQ(cpu0_trace[i].generic.type, expected[i]);
    }

    instrlist_clear_and_destroy(drcontext, ilist);
}

void
test_astf_workaround_pc_param(void *drcontext)
{
    // Create a trace of a few instructions and then modify the PC of
    // an instruction to be non-contiguous. Check that the memref
    // is rejected by astf_writer but accepted when the workaround_pc
    // parameter is used.
    const addr_t BASE_ADDR = 0x80000000;
    const uint64 time = 1000;
    const uint64 vl_bytes = 16; // Claim a vector length of 16-bytes.
    const uint64 cpuid = 1;

    const auto w0 = opnd_create_reg(DR_REG_W0);
    const auto w1 = opnd_create_reg(DR_REG_W1);
    const auto w2 = opnd_create_reg(DR_REG_W2);
    const auto w3 = opnd_create_reg(DR_REG_W3);

    auto add1 = INSTR_CREATE_add(drcontext, w0, w1, w2);
    auto add2 = INSTR_CREATE_add(drcontext, w1, w2, w3);
    auto ilist = instrlist_create(drcontext);
    instrlist_append(ilist, add1);
    instrlist_append(ilist, add2);

    auto memref_setup = generate_markers(cpuid, time, vl_bytes);
    append_refs(memref_setup,
                { { gen_instr(THREAD0), add1 },
                  { gen_instr(THREAD0), add2 },
                  { gen_exit(THREAD0), nullptr } });

    auto memrefs = add_encodings_to_memrefs(ilist, memref_setup, BASE_ADDR, false, true);

    // update the second instruction to have an invalid PC
    auto &memref = memrefs[8];
    ASSERT_EQ(type_is_instr(memref.instr.type), true);

    memref.instr.addr -= 4;

    const auto traces = process_trace(
        memrefs, /*skip_refs=*/0, /*sim_refs=*/0, /*num_cores=*/4,
        /*cpu_scheduling=*/true, /*workaround_pc=*/0, /*assert_on_error=*/false);
    ASSERT_EQ(traces.size(), 1);

    const auto trace = traces.at(cpuid);
    // The output does not contain any instructions.
    const std::vector<astf_rectype> expected = { ASTF_REC_TIMESTAMP, ASTF_REC_CONTEXT };

    ASSERT_EQ(trace.size(), expected.size());

    for (size_t i = 0; i < expected.size(); ++i) {
        ASSERT_EQ(trace[i].generic.type, expected[i]);
    }

    // Now set workaround_pc so that astf_writer allows the non-contiguous PC.
    const auto new_traces =
        process_trace(memrefs, /*skip_refs=*/0, /*sim_refs=*/0, /*num_cores=*/4,
                      /*cpu_scheduling=*/true, /*workaround_pc=*/memref.instr.addr,
                      /*assert_on_error=*/false);
    ASSERT_EQ(new_traces.size(), 1);

    const auto new_trace = new_traces.at(cpuid);
    const std::vector<astf_rectype> new_expected = {
        // A context record is inserted where the PC discontinuity is found.
        ASTF_REC_TIMESTAMP, ASTF_REC_CONTEXT, ASTF_REC_INSTR, ASTF_REC_CONTEXT,
        ASTF_REC_INSTR
    };

    ASSERT_EQ(new_trace.size(), new_expected.size());

    for (size_t i = 0; i < new_expected.size(); ++i) {
        ASSERT_EQ(new_trace[i].generic.type, new_expected[i]);
    }

    instrlist_clear_and_destroy(drcontext, ilist);
}

} // anonymous namespace

int
test_main(int argc, const char *argv[])
{
    void *drcontext = dr_standalone_init();
    // Make sure we can encode any instruction regardless of the host CPU.
    enable_all_test_cpu_features();

    basic_test(drcontext);
    test_memory_accesses(drcontext);
    test_prefetch_instrs(drcontext);
    test_cache_maintenance_instrs(drcontext);
    test_branch_instrs(drcontext);
    test_thread_migration(drcontext);
    test_multiple_threads(drcontext);
    test_syscall(drcontext);
    test_signal_handler(drcontext);
    test_sve_contiguous_loads_and_stores(drcontext);
    test_sve_scatter_gather(drcontext);
    test_skip_refs(drcontext);
    test_cores_param(drcontext);
    test_astf_workaround_pc_param(drcontext);

    std::cerr << "astf_writer_test passed\n";
    return 0;
}

} // namespace drmemtrace
} // namespace dynamorio
