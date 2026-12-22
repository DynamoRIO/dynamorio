/* **********************************************************
 * Copyright 2019-2026 Arm Limited and/or its affiliates <open-source-office@arm.com>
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

#include "astf_writer.h"

#include "dr_api.h"
#include "utils.h"

#include <cassert>
#include <memory>
#include <string.h>
#include <unordered_map>
#include <vector>

// Uncomment the following line to work around some PC flow inconsistencies
// around Kernel Events where the reported interrupted PC is equal to that of
// the last seen instruction. This forces it to PC+4 instead.
#define EXTRA_KEVENT_WORKAROUND

// Uncomment the following line to work around some PC flow inconsistencies
// around RSEQ aborts and the subsequent kernel event, where the kernel event
// does not report the interrupted PC as PC+4 even though the last instruction
// was not a branch (it will suppress PC inconsistency errors in these cases).
#define EXTRA_RSEQ_WORKAROUND

// Uncomment the following line to work around 'empty' threads which only
// execute a single SVC instruction and nothing else. Enabling this workaround
// will cause the SVC instruction and its empty thread to be discarded in the
// conversion.
// #define EXTRA_EMPTY_SVC_WORKAROUND

namespace dynamorio {
namespace drmemtrace {

// With the default setting libastf will abort() on error so libastf functions should
// always return ASTF_ERR_NONE.
#define CHECK_ASTF_ERRNO(expr)              \
    do {                                    \
        IF_DEBUG(astf_errno_t err =)(expr); \
        assert(err == ASTF_ERR_NONE);       \
    } while (0)

class libastf_sink_t : public astf_writer_t::sink_t {
private:
    astf_ctx trace;

public:
    libastf_sink_t(astf_writer_t::cpuid_t cpuidx, const char *filename,
                   astf_writer_t::compression_format_t compression)
        : trace(ASTF_PRESET_DEFAULT)
    {
        switch (compression) {
        case astf_writer_t::compression_format_t::NONE:
            trace.configure(ASTF_CFG_RAW_MODE, 1); // Disable compression.
            break;
        case astf_writer_t::compression_format_t::ZLIB:
            trace.configure(ASTF_CFG_RAW_MODE, 0);  // Enable compression.
            trace.configure(ASTF_CFG_ZLIB_MODE, 1); // Use zlib for compression.
            break;
        case astf_writer_t::compression_format_t::LZMA:
            trace.configure(ASTF_CFG_RAW_MODE, 0);  // Enable compression.
            trace.configure(ASTF_CFG_ZLIB_MODE, 0); // Use lzma for compression.
            break;
        }

        // Now configure and create a trace file for this CPU.
        astf_features_t features = { { 0 } };

        // TODO i#8298: Add support for converting traces with kernel content into ASTF
        // BasicPlus traces.
        features.flags.single_el = 1;
        features.flags.timestamps = 1;

        CHECK_ASTF_ERRNO(trace.open_write(filename, features));
    }

    astf_errno_t
    close() override
    {
        return trace.close();
    }

    astf_errno_t
    write(const astf_record *buffer, size_t nrecords) override
    {
        return trace.write(buffer, nrecords);
    }

    ~libastf_sink_t() override
    {
    }

    static std::unique_ptr<astf_writer_t::sink_t>
    create_sink(astf_writer_t::cpuid_t cpuidx, const char *filename,
                astf_writer_t::compression_format_t compression)
    {
        return std::make_unique<libastf_sink_t>(cpuidx, filename, compression);
    }
};

analysis_tool_t *
astf_writer_create(bool cpu_scheduling, unsigned int num_cores, uint64_t skip_refs,
                   uint64_t sim_refs, unsigned int verbose,
                   const std::string &compression)
{
    astf_writer_t::compression_format_t decoded_compression =
        astf_writer_t::compression_format_t::ZLIB;
    if (compression == "zlib") {
        decoded_compression = astf_writer_t::compression_format_t::ZLIB;
    } else if (compression == "lzma") {
        decoded_compression = astf_writer_t::compression_format_t::LZMA;
    } else if (compression == "none") {
        decoded_compression = astf_writer_t::compression_format_t::NONE;
    } else {
        ERRMSG("Usage error: -compress must be one of \"zlib\", \"lzma\", or \"none\"");
        return nullptr;
    }

    return new astf_writer_t(cpu_scheduling, num_cores, skip_refs, sim_refs, verbose,
                             decoded_compression);
}

const std::string astf_writer_t::TOOL_NAME = "ASTF writer";

astf_writer_t::astf_writer_t(bool cpu_scheduling, unsigned int num_cores,
                             uint64_t skip_refs, uint64_t sim_refs, unsigned int verbose,
                             compression_format_t compression,
                             astf_writer_t::create_sink_t create_sink)
    : simulator_t(num_cores, skip_refs, 0, 0.0, sim_refs, cpu_scheduling, false, verbose)
    , create_sink_(std::move(create_sink))
    , trace_version_(-1)
    , filetype_(~0ULL)
    , need_branch_tracking_(false)
    , compression_(compression)
    , disable_tracer_(true)
    , saw_rseq_event_(false)
    , memref_count_(0)
    , instr_count_(0)
    , last_timestamp_(0)
    , timestamp_count_(0)
    , summed_stats_ {}
    , last_tid_(-1)
    , last_tid_entry_ptr_(nullptr)
{
    // pre-alloc memory up front to improve locality.
    tidmap_.reserve(4096);
    cpumap_.reserve(256);
}

astf_writer_t::astf_writer_t(bool cpu_scheduling, unsigned int num_cores,
                             uint64_t skip_refs, uint64_t sim_refs, unsigned int verbose,
                             compression_format_t compression)
    : astf_writer_t(cpu_scheduling, num_cores, skip_refs, sim_refs, verbose, compression,
                    libastf_sink_t::create_sink)
{
}

astf_writer_t::~astf_writer_t(void)
{
    print_msg("Destroying trace converter...\n");

    // Need to properly close ASTF traces of all registered CPUs.
    close_traces();
}

std::string
astf_writer_t::initialize()
{
    return "";
}

bool
astf_writer_t::process_memref(const memref_t &memref)
{
    memref_count_++;

    // Ready the associated thread information for this memref.
    const memref_tid_t tid = memref.data.tid;

    // If this is a new TID, have we seen it before?
    if (tid != last_tid_) {
        auto exists = tidmap_.find(tid);
        if (exists == tidmap_.end()) {
            // If TID not seen before create new tidmap entry.
            thread_state_t newtid {};
            newtid.cpuid = -1;
            tidmap_[tid] = newtid;
            last_tid_entry_ptr_ = &(tidmap_[tid]);
        } else {
            last_tid_entry_ptr_ = &(exists->second);
        }

        last_tid_ = tid;
    }

    thread_state_t &tid_entry = *last_tid_entry_ptr_;

    // Check for thread metadata markers even if the tracer is disabled.
    if (memref.marker.type == TRACE_TYPE_MARKER) {

        switch (memref.marker.marker_type) {
        case TRACE_MARKER_TYPE_VERSION:
            // Marker value tells us the version of the trace, where we only
            // support traces which contain instruction encodings and optionally
            // the additional branch target information.
            if (trace_version_ == -1) {
                trace_version_ = (int)memref.marker.marker_value;
                if (trace_version_ < TRACE_ENTRY_VERSION_ENCODINGS) {
                    print_msg(
                        "Error: ASTF writer does not support drmemtrace format older "
                        "than TRACE_ENTRY_VERSION_ENCODINGS. Trace has version: ",
                        trace_version_, "\n");
                    return false;
                }

                if (trace_version_ < TRACE_ENTRY_VERSION_BRANCH_INFO)
                    need_branch_tracking_ = true;

            } else if (trace_version_ != (int)memref.marker.marker_value) {
                print_msg(
                    "Error: mismatching version information in trace. Read version: ",
                    memref.marker.marker_value,
                    "while previously seen version was: ", trace_version_, "\n");
                return false;
            }
            return true;

            // This marker tells us which features are present in a trace.
        case TRACE_MARKER_TYPE_FILETYPE:
            // Have we seen any filetype marker yet?
            if (filetype_ == ~0ULL) {
                filetype_ = memref.marker.marker_value;

                // Validate that this is for the only architecture we support.
                if (!TESTALL(OFFLINE_FILE_TYPE_ARCH_AARCH64, filetype_)) {
                    print_msg("Error: Not an AArch64 trace, not supported\n");
                    return false;
                }

                // We need the instructions to be encoded in the trace (no old modules.log
                // support).
                if (!TESTALL(OFFLINE_FILE_TYPE_ENCODINGS, filetype_)) {
                    print_msg("Error: No instruction encodings available in trace.\n");
                    return false;
                }

                // TODO i#8298: Add support for converting traces with kernel content into
                // ASTF BasicPlus traces.
                if (TESTANY(OFFLINE_FILE_TYPE_WHOLE_SYSTEM |
                                OFFLINE_FILE_TYPE_KERNEL_SYSCALLS,
                            filetype_)) {
                    print_msg("Error: astf_writer currently only supports  userspace "
                              "traces.\n");
                    return false;
                }
            }
            // Sanity check if this file is the same to any previously seen filetype.
            else if (filetype_ != memref.marker.marker_value) {
                print_msg("Error: trace contains a mismatched file type: 0x", std::hex,
                          std::setw(4), std::setfill('0'), memref.marker.marker_value,
                          " compared to previously seen: 0x", std::setw(4), filetype_,
                          "\n");
                return false;
            }

            return true;

        case TRACE_MARKER_TYPE_PAGE_SIZE: {
            const auto page_size_bytes = memref.marker.marker_value;

            switch (page_size_bytes) {
            case 4 * 1024:
            case 16 * 1024:
            case 64 * 1024: tid_entry.page_size_bytes = page_size_bytes; return true;
            default:
                print_msg("Error: invalid AArch64 page size ", page_size_bytes,
                          " bytes\n");
                return false;
            }
        }

        case TRACE_MARKER_TYPE_VECTOR_LENGTH: {
            const auto vl_bytes = memref.marker.marker_value;

            switch (vl_bytes) {
            case 16:
            case 32:
            case 64:
            case 128:
            case 256: tid_entry.vl_bytes = vl_bytes; return true;
            default:
                print_msg("Error: invalid AArch64 vector length ", vl_bytes, " bytes\n");
                return false;
            }
        }

        default:
            // Other markers are handled below if the tracer is enabled.
            break;
        }
    }

    // Logic to enable/disable tracer, but we only enable on the next
    // timestamp marker we see so we don't miss any info.
    // Note; This assumes the pattern that a timestamp marker is always
    //       followed by a CPU marker, as otherwise we won't know where
    //       the TID is mapped.
    if (knob_sim_refs_ == 0)
        return false;

    // If we are in the enabled region look for the next timestamp ref and then
    // enable.

    if (knob_skip_refs_ == 0 && disable_tracer_) {
        if ((memref.marker.type == TRACE_TYPE_MARKER) &&
            (memref.marker.marker_type == TRACE_MARKER_TYPE_TIMESTAMP)) {
            print_msg("Enabled ASTF writer\n");
            disable_tracer_ = false;
        }
    }

    if (type_is_instr(memref.instr.type))
        instr_count_++;

    if (knob_skip_refs_ > 0) {
        // Only count non-markers toward skip_refs count.
        if (memref.marker.type != TRACE_TYPE_MARKER)
            knob_skip_refs_--;
    }

    if (disable_tracer_)
        return true;

    // Only count non-markers toward knob_sim_refs_ count.
    if (memref.marker.type != TRACE_TYPE_MARKER)
        knob_sim_refs_--;

    // Use the markers to determine and update the TID/CPU mappings.
    if (memref.marker.type == TRACE_TYPE_MARKER) {
        // Kernel event should always follow rseq event, if not, that's an error.
        if (saw_rseq_event_ &&
            (memref.marker.marker_type != TRACE_MARKER_TYPE_KERNEL_EVENT)) {
            print_msg("Error: No kernel event seen after Rseq event, instead saw: ",
                      memref.marker.marker_type, "\n\n");
            return false;
        }

        switch (memref.marker.marker_type) {
        case TRACE_MARKER_TYPE_TIMESTAMP:
            // Just update last-seen timestamp, it'll be used by following events.
            last_timestamp_ = tid_entry.timestamp = memref.marker.marker_value;
            timestamp_count_++;

            // Check if we should print a heartbeat/progress indicator.
            // Every 2500 timestamps seems to be a reasonable frequency.
            if (timestamp_count_ == 2500) {
                std::cerr << "Heartbeat - Timestamp: " << last_timestamp_
                          << ", instr_count: " << instr_count_
                          << ", memref_count: " << memref_count_ << "\n";
                timestamp_count_ = 0;
            }
            return true;

        case TRACE_MARKER_TYPE_CPU_ID: {
            memref_pid_t pid = memref.marker.pid;

            size_t curtime = tid_entry.timestamp;
            cpuid_t oldcpuidx = tid_entry.cpuid;
            cpuid_t newcpuidx = knob_cpu_scheduling_ ? memref.marker.marker_value
                                                     : simulator_t::core_for_thread(tid);

            // First check if the thread migrated from a different CPU.
            if (oldcpuidx == -1) {
                // Thread started running.
                if (knob_verbose_ > 0)
                    print_msg("TID ", tid, " was descheduled, starts executing on CPU ",
                              newcpuidx, "\n");
            } else if (oldcpuidx != newcpuidx) {
                cpu_state_t &oldcpu = cpumap_.at(oldcpuidx);
                // Thread migrated to a different CPU, remove it from the previous CPU.
                if (knob_verbose_ > 0)
                    print_msg("TID ", tid, " moved from CPU ", oldcpuidx, " to CPU ",
                              newcpuidx, ", after executing there for ", oldcpu.instrs,
                              " instr for time ", curtime - oldcpu.timestamp_mapped,
                              " since timestamp ", oldcpu.timestamp_mapped, "\n");

                if (unmap_thread_from_cpu(oldcpu, tid_entry, tid, curtime) == false)
                    return false;
            }

            auto cpu_exists = cpumap_.find(newcpuidx);
            if (cpu_exists == cpumap_.end()) {
                // Very first time this CPU was seen, set it up and register it in the CPU
                // map.
                register_new_cpu(newcpuidx);
            }
            cpu_state_t &newcpu = cpumap_.at(newcpuidx);

            if (tid != newcpu.tid) {
                // If there was a previously valid TID on this CPU, unmap it.
                if (newcpu.tid != 0) {
                    memref_tid_t oldtid = newcpu.tid;
                    thread_state_t &oldtid_entry = tidmap_.at(oldtid);
                    if (knob_verbose_ > 0)
                        print_msg("TID ", oldtid, " replaced with ", tid, " on CPU ",
                                  newcpuidx, ", after executing there for ",
                                  newcpu.instrs, " instr for time ",
                                  curtime - newcpu.timestamp_mapped, " since timestamp ",
                                  newcpu.timestamp_mapped, "\n");

                    if (unmap_thread_from_cpu(newcpu, oldtid_entry, oldtid, curtime) ==
                        false)
                        return false;
                }
            }

            // Install this TID on this CPU, if it wasn't there yet.
            if (newcpuidx != oldcpuidx) {
                map_thread_to_cpu(newcpu, tid_entry, tid, pid, curtime);
                // Otherwise, just output the most recent seen timestamp after the next
                // pending instruction.
            } else {
                if (newcpu.instr_valid) {
                    newcpu.timestamp_pending = curtime;
                } else {
                    // Or output directly if there was no pending instruction on this CPU.
                    write_timestamp(newcpu, curtime);
                }
            }
            return true;
        }

        // The next event should be a kernel event - we currently only use this
        // information for a sanity check.
        case TRACE_MARKER_TYPE_RSEQ_ABORT: {
            saw_rseq_event_ = true;
            return true;
        }

        // Start of a kernel-initiated transfer, e.g. signal handler entry, or effect of
        // rseq abort.
        case TRACE_MARKER_TYPE_KERNEL_EVENT: {
            cpuid_t cpuidx = tid_entry.cpuid;
            if (cpuidx == -1) {
                print_msg("Error: TID ", tid,
                          " not mapped to a CPU, but received a kernel event?\n");
                return false;
            }
            cpu_state_t &cpu = cpumap_.at(cpuidx);

            uint64_t target_pc = memref.marker.marker_value;
            const char *debug_msg;

#ifdef EXTRA_KEVENT_WORKAROUND
            // There have been traces in which the reported interrupted PC was from the
            // previous instead of the next instruction. Patch this up by forcing PC+4.
            if (memref.marker.marker_value == cpu.instr_pending.instr.addr)
                target_pc = memref.marker.marker_value + 4;
#endif

            if (saw_rseq_event_) {
                if (knob_verbose_ > 0)
                    print_msg("TID ", tid, " saw Kernel rseq abort event on CPU ", cpuidx,
                              "\n");
                cpu.stats.kernel_rseq++;
                debug_msg = "KERNEL_EVENT due to rseq abort, TID %d";

#ifdef EXTRA_RSEQ_WORKAROUND
                // Check for unexpected PC inconsistency reported after an rseq, if so,
                // force to PC+4.
                if (cpu.instr_valid &&
                    (target_pc != (cpu.instr_pending.instr.addr + 4)) &&
                    !cpu.branch_pending) {
                    print_msg("Warning: TID ", tid,
                              " saw Kernel rseq abort bogus jump from PC 0x", std::hex,
                              std::setw(16), std::setfill('0'),
                              cpu.instr_pending.instr.addr, " to 0x", std::setw(16),
                              memref.marker.marker_value, std::dec, " on CPU ", cpuidx,
                              "\n");

                    cpu.stats.rseq_bogus_jump++;
                    target_pc = cpu.instr_pending.instr.addr + 4;
                }
#endif
                // We don't need to do anything special for rseq at this moment.
                saw_rseq_event_ = false;
            } else {
                if (knob_verbose_ > 0)
                    print_msg("TID ", tid, " saw Kernel event on CPU ", cpuidx, "\n");
                cpu.stats.kernel_event++;
                debug_msg = "KERNEL_EVENT transfer, TID %d";

                // No further handling needed as we have the interrupted PC.
            }

            // Record the last instruction before the kernel event.
            if (cpu.instr_valid) {
                if (process_cpu(cpu, tid_entry, target_pc) == false)
                    return false;
            }

            // Take a context switch before the next instruction.
            cpu.context_pending = true;

            return true;
        }

        // Kernel-initiated transfer, usually a return from signal after a syscall.
        case TRACE_MARKER_TYPE_KERNEL_XFER: {
            cpuid_t cpuidx = tid_entry.cpuid;
            if (cpuidx == -1) {
                print_msg("Error: TID ", tid,
                          " not mapped to a CPU, but received a kernel xfer event?\n");
                return false;
            }
            cpu_state_t &cpu = cpumap_.at(cpuidx);
            if (knob_verbose_ > 0)
                print_msg("TID ", tid, " Kernel xfer on CPU ", cpuidx, "\n");

            cpu.stats.kernel_xfer++;

            if (cpu.instr_valid) {
                // If the thread still had a pending branch, this XFER is unexpected.
                if (cpu.branch_pending) {
                    print_msg("Error: TID ", tid,
                              " had a pending branch on a KERNEL_XFER (expected SVC)\n");
                    return false;
                }
                if (process_cpu(cpu, tid_entry, 0) == false)
                    return false;
            }

            // Take a context switch before the next instruction.
            cpu.context_pending = true;

            break;
        }
        default:
            // Other markers are not used by the ASTF writer and can be ignored.
            break;
        }
        return true;
    }

    if (memref.data.type == TRACE_TYPE_READ || memref.data.type == TRACE_TYPE_WRITE ||
        type_is_prefetch(memref.data.type) ||
        (memref.data.type >= TRACE_TYPE_INSTR_FLUSH &&
         memref.data.type <= TRACE_TYPE_DATA_FLUSH_END)) {
        cpuid_t cpuidx = tid_entry.cpuid;
        if (cpuidx == -1) {
            print_msg("Error: TID ", tid,
                      " not mapped to a CPU, but made a memory access?\n");
            return false;
        }
        cpu_state_t &cpu = cpumap_.at(cpuidx);

        if (!cpu.instr_valid) {
            print_msg("Error: TID ", tid, " on CPU ", cpuidx,
                      " did not have a valid instruction assigned, but made a "
                      "memory access?\n");
            return false;
        }

        for (auto &existing_memref : cpu.instr_pending.data) {
            if (existing_memref.type == memref.data.type &&
                (existing_memref.addr < memref.data.addr) &&
                (existing_memref.addr + existing_memref.size) == memref.data.addr) {
                // Merge into the previous memory access if they are the same type and
                // contiguous.
                existing_memref.size += memref.data.size;
                return true;
            }
        }
        // Copy this memory access into the per-CPU structure so it can be
        // processed together with the instruction.
        cpu.instr_pending.data.push_back(memref.data);
        return true;
    } else if (memref.data.type == TRACE_TYPE_THREAD_EXIT) {
        cpuid_t cpuidx = tid_entry.cpuid;
        if (cpuidx != -1) {
            // Flush any pending instructions if the cpu has not already been unmapped.
            cpu_state_t &cpu = cpumap_.at(cpuidx);
            return flush_instruction(cpu, tid_entry, tid);
        }
        return true;
    } else if ((memref.data.type == TRACE_TYPE_INSTR_NO_FETCH) ||
               (memref.data.type == TRACE_TYPE_THREAD)) {
        // None of these markers are currently used by the ASTF writer.
        return true;
    }

    // Only instructions should reach here.
    if (!type_is_instr(memref.instr.type)) {
        // Any non-instruction trace type marker was encountered that this code is unaware
        // about and that wasn't caught above.
        print_msg("Error: TID ", tid, " on CPU ", tid_entry.cpuid,
                  " Unexpected data type: 0x", std::hex, memref.instr.type, "\n");
        return false;
    }

    // Update the instruction counts for the right CPU.
    cpuid_t cpuid = tid_entry.cpuid;

    if (cpuid == -1 && !knob_cpu_scheduling_) {
        // If cpu_scheduling is not specified sometimes the simulator schedules a
        // different thread on a CPU without a preceding TRACE_MARKER_TYPE_CPU_ID marker.
        // Update the thread and CPU state here.
        cpuid_t cpuidx = simulator_t::core_for_thread(tid);
        cpu_state_t &cpu = cpumap_.at(cpuidx);
        auto old_tid = cpu.tid;

        if (old_tid != 0) {
            auto &old_thread_state = tidmap_.at(old_tid);

            if (knob_verbose_ > 0)
                print_msg("TID ", old_tid, " replaced with ", tid, " on CPU ", cpuidx,
                          ", after executing there for ", cpu.instrs, " instructions\n");

            unmap_thread_from_cpu(cpu, old_thread_state, old_tid,
                                  old_thread_state.timestamp);
        }

        // The new thread may have an older timestamp than the latest on the CPU.
        // With ASTF the timestamps must never go backwards.
        if (tid_entry.timestamp < cpu.timestamp_last_written)
            tid_entry.timestamp = cpu.timestamp_last_written;

        map_thread_to_cpu(cpu, tid_entry, tid, memref.marker.pid, tid_entry.timestamp);
        cpuid = cpu.cpuidx;
    }

    if (cpuid != -1) {
        cpu_state_t &cpu = cpumap_.at(cpuid);
        if (cpu.instr_valid) {
            // There was a pending instruction, send that one off.
            if (process_cpu(cpu, tid_entry, memref.instr.addr) == false)
                return false;
        } else {
            // Very first instr on this CPU, or after a resume.
            // But we don't need to handle this in a special way right now.
        }

        // Hold the current instruction as pending for this CPU,
        // to accumulate its associated memory accesses.
        memcpy(&cpu.instr_pending.iword, memref.instr.encoding,
               sizeof(cpu.instr_pending.iword));
        cpu.instr_valid = true;

        cpu.instr_pending.instr = memref.instr;
        cpu.instr_pending.data.clear();
        cpu.timestamp_pending = 0;

        cpu.instrs++;

        // Handle branches.
        if (type_is_instr_branch(memref.instr.type)) {
            // See if we can already determine the branch target.
            cpu.branch_pending = true;
            uint64_t next_pc = ~0ULL;
            switch (memref.instr.type) {
            case TRACE_TYPE_INSTR_DIRECT_JUMP:
            case TRACE_TYPE_INSTR_DIRECT_CALL:
            case TRACE_TYPE_INSTR_TAKEN_JUMP: {
                // Decode the instruction to obtain the PC-relative branch target.
                instr_noalloc_t noalloc;
                instr_noalloc_init(GLOBAL_DCONTEXT, &noalloc);
                instr_t *noalloc_instr = instr_from_noalloc(&noalloc);
                decode_from_copy(GLOBAL_DCONTEXT, (byte *)&cpu.instr_pending.iword,
                                 (byte *)memref.instr.addr, noalloc_instr);
                next_pc = (uint64_t)instr_get_branch_target_pc(noalloc_instr);
                break;
            }
            case TRACE_TYPE_INSTR_UNTAKEN_JUMP:
                // Non-taken conditional branch in >= TRACE_ENTRY_VERSION_BRANCH_INFO.
                next_pc = memref.instr.addr + 4;
                break;
            case TRACE_TYPE_INSTR_INDIRECT_JUMP:
            case TRACE_TYPE_INSTR_INDIRECT_CALL:
            case TRACE_TYPE_INSTR_RETURN:
                // Only know the target in >= TRACE_ENTRY_VERSION_BRANCH_INFO.
                if (!need_branch_tracking_) {
                    next_pc = memref.instr.indirect_branch_target;
                }
                // Otherwise, wait until next instr seen to determine target.
                break;
            case TRACE_TYPE_INSTR_CONDITIONAL_JUMP:
                // Old < TRACE_ENTRY_VERSION_BRANCH_INFO event, need to see next instr
                // to infer if the branch was taken or not.
                break;
            default:
                print_msg("Error: TID ", tid, " on CPU ", tid_entry.cpuid,
                          " Unknown branch type: ", memref.instr.type, "\n");
                return false;
            }

            if (next_pc != ~0ULL) {
                // We determined the branch target, so record it straight away.
                if (process_cpu(cpu, tid_entry, next_pc) == false)
                    return false;
            } else {
                // Could not determine the next pc, handle branch when next instr seen.
                // This should never be the case in TRACE_ENTRY_VERSION_BRANCH_INFO or
                // newer traces.
                if (!need_branch_tracking_) {
                    print_msg("Error: TID ", tid, " on CPU ", tid_entry.cpuid,
                              " Could not determine branch target for branch type: ",
                              memref.instr.type,
                              " in >= TRACE_ENTRY_VERSION_BRANCH_INFO trace\n");
                    return false;
                }
                // Deal with this branch when the next instr for this thread is seen.
            }
        } else {
            // Not a branch, no special handling required.
            cpu.branch_pending = false;
        }

    } else {
        // Instruction executed while thread not on a CPU...?
        print_msg("Error: TID ", memref.instr.tid,
                  " executing without being mapped to a CPU\n");
        return false;
    }

    return true;
}

bool
astf_writer_t::print_results()
{
    std::cerr << "[" << TOOL_NAME << "] processed: " << memref_count_ << " memrefs, "
              << instr_count_ << " instructions, " << timestamp_count_ << " timestamps\n";
    return true;
}

void
astf_writer_t::register_new_cpu(cpuid_t cpuidx)
{
    // Register a new CPU in the CPU map, and create/open a corresponding ASTF trace file
    // through libastf.

    cpu_state_t &newcpu = cpumap_[cpuidx];

    newcpu.cpuidx = cpuidx;
    newcpu.tid = 0;
    newcpu.pid = 0;
    newcpu.timestamp_mapped = 0;
    newcpu.timestamp_last_written = 0;
    newcpu.timestamp_pending = 0;
    newcpu.instrs = 0;
    newcpu.instr_valid = false;
    newcpu.branch_pending = false;

    char filename[200];

    const char *compression_suffix = nullptr;
    switch (compression_) {
    case compression_format_t::NONE: compression_suffix = ""; break;
    case compression_format_t::ZLIB: compression_suffix = ".gz"; break;
    case compression_format_t::LZMA: compression_suffix = ".xz"; break;
    }
    snprintf(filename, 199, "drmemtrace_cpu%03ld.basic%s.astf", cpuidx,
             compression_suffix);

    newcpu.trace = create_sink_(cpuidx, filename, compression_);

    print_msg("Registered CPU ", cpuidx, " and opened trace: ", filename, "\n");
}

bool
astf_writer_t::flush_instruction(cpu_state_t &cpu, thread_state_t &tid_entry,
                                 memref_tid_t tid)
{
    if (cpu.instr_valid) {
        if (cpu.branch_pending) {
            // If we have a pending branch we don't know its destination yet, so keep it
            // pending in the thread until it is resuming execution again. We have to keep
            // it in the thread instead of in the CPU as it could be rescheduled on a
            // different CPU.
            // If there was a pending timestamp, emit it now.
            if (cpu.timestamp_pending != 0) {
                write_timestamp(cpu, cpu.timestamp_pending);
                cpu.timestamp_pending = 0;
            }
            tid_entry.branch_pending = true;
            tid_entry.pending_branch = cpu.instr_pending;
            cpu.instr_valid = false;
            cpu.branch_pending = false;
            cpu.stats.branch_shelf_cpu++;
            print_msg("TID ", tid, " shelved branch instruction from CPU ", cpu.cpuidx,
                      " during unmap\n");
        } else {
            // We process the instruction, but we don't know the next PC. That's OK though
            // as it was not a branch.
            if (process_cpu(cpu, tid_entry, 0) == false)
                return false;
        }
    }
    return true;
}

bool
astf_writer_t::unmap_thread_from_cpu(cpu_state_t &cpu, thread_state_t &tid_entry,
                                     memref_tid_t tid, uintptr_t timestamp)
{
    // Should flush CPU's instruction if it is still held but not a branch.
    if (!flush_instruction(cpu, tid_entry, tid))
        return false;

    cpu.tid = 0;
    cpu.pid = 0;
    cpu.instrs = 0;
    cpu.context_pending = false;
    cpu.timestamp_pending = 0;

    tid_entry.cpuid = -1;
    tid_entry.timestamp = timestamp;

    // Tag the old CPU with the timestamp on which this thread stopped there,
    // as it is the first time we are certain the thread was no longer running there.
    write_timestamp(cpu, timestamp);

    return true;
}

void
astf_writer_t::map_thread_to_cpu(cpu_state_t &cpu, thread_state_t &tid_entry,
                                 memref_tid_t tid, memref_pid_t pid, uintptr_t timestamp)
{
    cpu.tid = tid;
    cpu.pid = pid;
    cpu.instrs = 0;
    cpu.timestamp_mapped = timestamp;

    tid_entry.cpuid = cpu.cpuidx;
    tid_entry.timestamp = timestamp;

    if (tid_entry.branch_pending) {
        // If the thread still had a pending branch, put that as the next pending
        // instruction on this CPU.
        cpu.instr_valid = true;
        cpu.branch_pending = true;
        cpu.instr_pending = tid_entry.pending_branch;
        tid_entry.branch_pending = false;
        cpu.stats.branch_unshelf_cpu++;
        print_msg("TID ", tid, " unshelved branch instruction to CPU ", cpu.cpuidx,
                  " during map\n");
    }

    cpu.context_pending = true;
}

void
astf_writer_t::write_timestamp(cpu_state_t &cpu, uintptr_t timestamp)
{
    // Prevent consecutive duplicate timestamps to be written to the ASTF trace.
    if (timestamp == cpu.timestamp_last_written)
        return;

    // This would be a major error/problem, so stop processing and exit.
    if (timestamp < cpu.timestamp_last_written) {
        print_msg("Error: time on CPU ", cpu.cpuidx, " went back from ",
                  cpu.timestamp_last_written, " to ", timestamp, ". Stopping.\n");
        close_traces();
        exit(-1);
    }

    astf_record record {};
    record.timestamp.type = ASTF_REC_TIMESTAMP;
    record.timestamp.unit = ASTF_TIME_UNIT_USEC;
    record.timestamp.value[0] = timestamp;
    CHECK_ASTF_ERRNO(cpu.trace->write(&record, 1));

    cpu.timestamp_last_written = timestamp;
}

void
astf_writer_t::write_context(const cpu_state_t &cpu,
                             const thread_state_t &tid_entry) const
{
    // Construct and write out an ASTF Context record.
    // Note: This currently does not write out the detailed fields supported by ASTF
    // v0.11.
    astf_record record {};
    record.context.type = ASTF_REC_CONTEXT;

    record.context.tid_valid = 1;
    record.context.pid_valid = 1;
    record.context.tid = cpu.tid;
    record.context.pid = cpu.pid;

    if (tid_entry.vl_bytes > 0) {
        // evl uses the same format as ZCR_Elx.LEN where
        // (LEN + 1) * 16 = vl_bytes
        record.context.evl = (tid_entry.vl_bytes / 16) - 1;
    } else {
        // No SVE/SSVE support. evl must be set to 0.
        record.context.evl = 0;
    }

    CHECK_ASTF_ERRNO(cpu.trace->write(&record, 1));
}

static inline bool
aarch64_instr_is_class_atomic_rmw(instr_t *instr)
{
    switch (instr_get_opcode(instr)) {
    case OP_cas:
    case OP_casa:
    case OP_casab:
    case OP_casah:
    case OP_casal:
    case OP_casalb:
    case OP_casalh:
    case OP_casb:
    case OP_cash:
    case OP_casl:
    case OP_caslb:
    case OP_caslh:
    case OP_casp:
    case OP_caspa:
    case OP_caspal:
    case OP_caspl:
    case OP_ldadd:
    case OP_ldadda:
    case OP_ldaddab:
    case OP_ldaddah:
    case OP_ldaddal:
    case OP_ldaddalb:
    case OP_ldaddalh:
    case OP_ldaddb:
    case OP_ldaddh:
    case OP_ldaddl:
    case OP_ldaddlb:
    case OP_ldaddlh:
    case OP_ldclr:
    case OP_ldclra:
    case OP_ldclrab:
    case OP_ldclrah:
    case OP_ldclral:
    case OP_ldclralb:
    case OP_ldclralh:
    case OP_ldclrb:
    case OP_ldclrh:
    case OP_ldclrl:
    case OP_ldclrlb:
    case OP_ldclrlh:
    case OP_ldeor:
    case OP_ldeora:
    case OP_ldeorab:
    case OP_ldeorah:
    case OP_ldeoral:
    case OP_ldeoralb:
    case OP_ldeoralh:
    case OP_ldeorb:
    case OP_ldeorh:
    case OP_ldeorl:
    case OP_ldeorlb:
    case OP_ldeorlh:
    case OP_ldset:
    case OP_ldseta:
    case OP_ldsetab:
    case OP_ldsetah:
    case OP_ldsetal:
    case OP_ldsetalb:
    case OP_ldsetalh:
    case OP_ldsetb:
    case OP_ldseth:
    case OP_ldsetl:
    case OP_ldsetlb:
    case OP_ldsetlh:
    case OP_ldsmax:
    case OP_ldsmaxa:
    case OP_ldsmaxab:
    case OP_ldsmaxah:
    case OP_ldsmaxal:
    case OP_ldsmaxalb:
    case OP_ldsmaxalh:
    case OP_ldsmaxb:
    case OP_ldsmaxh:
    case OP_ldsmaxl:
    case OP_ldsmaxlb:
    case OP_ldsmaxlh:
    case OP_ldsmin:
    case OP_ldsmina:
    case OP_ldsminab:
    case OP_ldsminah:
    case OP_ldsminal:
    case OP_ldsminalb:
    case OP_ldsminalh:
    case OP_ldsminb:
    case OP_ldsminh:
    case OP_ldsminl:
    case OP_ldsminlb:
    case OP_ldsminlh:
    case OP_ldumax:
    case OP_ldumaxa:
    case OP_ldumaxab:
    case OP_ldumaxah:
    case OP_ldumaxal:
    case OP_ldumaxalb:
    case OP_ldumaxalh:
    case OP_ldumaxb:
    case OP_ldumaxh:
    case OP_ldumaxl:
    case OP_ldumaxlb:
    case OP_ldumaxlh:
    case OP_ldumin:
    case OP_ldumina:
    case OP_lduminab:
    case OP_lduminah:
    case OP_lduminal:
    case OP_lduminalb:
    case OP_lduminalh:
    case OP_lduminb:
    case OP_lduminh:
    case OP_lduminl:
    case OP_lduminlb:
    case OP_lduminlh:
    case OP_swp:
    case OP_swpa:
    case OP_swpab:
    case OP_swpah:
    case OP_swpal:
    case OP_swpalb:
    case OP_swpalh:
    case OP_swpb:
    case OP_swph:
    case OP_swpl:
    case OP_swplb:
    case OP_swplh: return true;
    }
    return false;
}

// ASTF has three different sets of fields that can represent a memory access:
//  Instruction record:
//      ea, ea_size, is_read, is_write
//  Extra Effective Address record:
//      mem0_addr, mem0_size, mem0_is_read, mem0_is_write
//      mem1_addr, mem1_size, mem1_is_read, mem1_is_write
// This makes it difficult to compare and manipulate access records directly.
// Instead we can collect the access data into a generic struct and only convert it to
// ASTF when we have finished manipulating it.
struct memory_access_t {
    uint64 address; // Base address of the access.
    uint64 size;    // Size of the access in bytes. Unlike the ASTF ea_size fields this is
                    // NOT encoded as (size - 1) and does not have a limit of 256 bytes.
    bool is_read;
    bool is_write;
};

// Split any accesses > 256 bytes into multiple entries.
static void
split_large_accesses(std::vector<memory_access_t> &accesses)
{
    for (auto it = accesses.begin(); it != accesses.end(); ++it) {
        while (it->size > 256) {
            // Shrink the current entry to 256 bytes and add a new entry for the rest of
            // the access.
            const memory_access_t second_access {
                it->address + 256,
                it->size - 256,
                it->is_read,
                it->is_write,
            };
            it->size = 256;
            it = accesses.insert(std::next(it), second_access);
        }
    }
}

static void
split_page_crossing_accesses(std::vector<memory_access_t> &accesses, uint64 page_size)
{
    for (auto it = accesses.begin(); it != accesses.end(); ++it) {
        if (it->size == 0) {
            // Skip 0-byte accesses (prefetch, CMOs).
            continue;
        }
        uint64 first_address_page_base;
        uint64 last_address_page_base;
        do {
            first_address_page_base = ALIGN_BACKWARD(it->address, page_size);
            last_address_page_base =
                ALIGN_BACKWARD(it->address + it->size - 1, page_size);
            if (first_address_page_base != last_address_page_base) {
                const auto first_access_size =
                    first_address_page_base + page_size - it->address;

                const memory_access_t second_access {
                    it->address + first_access_size,
                    it->size - first_access_size,
                    it->is_read,
                    it->is_write,
                };

                it->size = first_access_size;
                it = accesses.insert(std::next(it), second_access);
            }
        } while (first_address_page_base != last_address_page_base);
    }
}

bool
astf_writer_t::process_cpu(cpu_state_t &cpu, thread_state_t &tid_entry, addr_t next_pc)
{
    // Mark the pending instruction processed.
    cpu.instr_valid = false;

    const uint32_t iword = cpu.instr_pending.iword;
    const addr_t cur_pc = cpu.instr_pending.instr.addr;

    instr_noalloc_t noalloc;
    instr_noalloc_init(GLOBAL_DCONTEXT, &noalloc);
    instr_t *noalloc_instr = instr_from_noalloc(&noalloc);
    decode_from_copy(GLOBAL_DCONTEXT, cpu.instr_pending.instr.encoding,
                     reinterpret_cast<byte *>(cur_pc), noalloc_instr);

    const bool is_branch = cpu.branch_pending;
    // We consider a PC contiguous if it moved on to the next expected PC.
    const bool pc_contiguous = (next_pc == (cur_pc + 4));
    const bool is_syscall = instr_is_syscall(noalloc_instr);
    const bool is_memop = !cpu.instr_pending.data.empty();

#ifdef EXTRA_EMPTY_SVC_WORKAROUND
    // Workaround for "empty" threads with only an SVC showing up at the start of
    // the trace; if this TID hasn't seen any instrs and the first one is an SVC,
    // ignore it. (and also ignore the timestamp/context that we'd normally do here).
    if (!tid_entry.started && is_syscall) {
        // Just return and ignore this instruction.
        cpu.stats.empty_svc++;
        print_msg("Warning: CPU ", cpu.cpuidx,
                  " observed empty SVC-only thread snippet from TID ", cpu.tid,
                  ", ignored\n");
        return true;
    }

    // No longer consider this TID for the above workaround in the future.
    tid_entry.started = true;
#endif

    if (cpu.context_pending) {
        write_timestamp(cpu, tid_entry.timestamp);
        write_context(cpu, tid_entry);
        cpu.context_pending = false;
    }

    // Start to populate the ASTF instruction record.
    astf_record record {};
    record.generic.type = ASTF_REC_INSTR;
    record.instr.pc = cur_pc;
    record.instr.iword = iword;

    // Collect all memory accesses into a vector to manipulate before converting to ASTF.
    // This makes it easier to do things like split page crossing accesses.
    std::vector<memory_access_t> memory_accesses;

    // Handle branches and PC discontinuities.
    if (next_pc != 0) {
        if (is_branch) {
            record.instr.is_branch = 1;
            if ((cpu.instr_pending.instr.type == TRACE_TYPE_INSTR_UNTAKEN_JUMP) ||
                (cpu.instr_pending.instr.type == TRACE_TYPE_INSTR_CONDITIONAL_JUMP &&
                 pc_contiguous)) {
                // Note: In traces < TRACE_ENTRY_VERSION_BRANCH_INFO we can't distinguish
                // a taken conditional branch to PC+4 from non-taken. Assume
                // non-taken. In newer traces we know due to
                // TRACE_TYPE_INSTR_UNTAKEN_JUMP.
                record.instr.ea_valid = 0;
                record.instr.ea = 0;
            } else {
                // All other branch types are always taken.
                record.instr.ea_valid = 1;
                record.instr.ea = next_pc;
            }

            // PC discontinuity on a non-branch, if it wasn't after a syscall this is a
            // problem.
        } else if (!pc_contiguous && !is_syscall) {
            // If we see a PC discontinuity but have not seen appropriate markers,
            // that's an error/problem.
            print_msg("Error: CPU ", cpu.cpuidx, " observed PC discontinuity from PC 0x",
                      std::hex, cur_pc, " to 0x", next_pc, std::dec,
                      " after instruction:\n");
            print_instr(cpu.cpuidx);
            cpu.stats.pc_discont++;

            return false;
        }
    } else {
        if (is_branch) {
            print_msg("Error: CPU ", cpu.cpuidx, " , TID ", cpu.tid,
                      " had a branch pending but process_cpu() called without a "
                      "valid PC\n");
            return false;
        }
        // There was no next_pc available but it wasn't on a branch so no problem - except
        // we can't detect a PC discontinuity.
    }

    // Handle memory accesses.
    if (is_memop) {
        // Sanity check.
        if (is_branch) {
            print_msg(
                "Error: CPU ", cpu.cpuidx,
                " observed an instruction that was identified as both branch and memop "
                "at PC 0x",
                std::hex, cur_pc, std::dec, " on instruction:\n");
            print_instr(cpu.cpuidx);
            return false;
        }

        // Check for atomics/cas.
        // If we saw two memory accesses, determine if it was an atomic access if:
        // - It has a read and a write or a write and a read,
        // - Both accesses to the same address,
        // - Both accesses are the same size.
        if (cpu.instr_pending.data.size() == 2 &&
            (((cpu.instr_pending.data[0].type == TRACE_TYPE_READ) &&
              (cpu.instr_pending.data[1].type == TRACE_TYPE_WRITE)) ||
             ((cpu.instr_pending.data[0].type == TRACE_TYPE_WRITE) &&
              (cpu.instr_pending.data[1].type == TRACE_TYPE_READ))) &&
            (cpu.instr_pending.data[0].addr == cpu.instr_pending.data[1].addr) &&
            (cpu.instr_pending.data[0].size == cpu.instr_pending.data[1].size)) {
            // Test for matching instruction encoding.
            if (!aarch64_instr_is_class_atomic_rmw(noalloc_instr)) {
                print_msg("Error: CPU ", cpu.cpuidx,
                          " had a 2-access load/store but isn't an atomic at PC 0x",
                          std::hex, std::setw(16), std::setfill('0'), cur_pc,
                          ", iword: 0x", std::setw(8), iword, std::dec, "\ninstr: ");
                print_instr(cpu.cpuidx);
                return false;
            }

            memory_accesses.push_back({ cpu.instr_pending.data[0].addr,
                                        cpu.instr_pending.data[0].size, /*is_read=*/true,
                                        /*is_write=*/true });

            cpu.stats.atomic++;
        } else {
            for (const auto &memref : cpu.instr_pending.data) {
                if (memref.type == TRACE_TYPE_READ) {
                    if (memref.size == 0) {
                        print_msg("Error: CPU ", cpu.cpuidx,
                                  " observed a 0-byte load at PC 0x", std::hex, cur_pc,
                                  " to address 0x", memref.addr, std::dec,
                                  " on instruction:\n");
                        print_instr(cpu.cpuidx);
                        return false;
                    }
                    memory_accesses.push_back({ memref.addr, memref.size,
                                                /*is_read=*/true,
                                                /*is_write=*/false });
                } else if (memref.type == TRACE_TYPE_WRITE) {
                    if (memref.size == 0) {
                        print_msg("Error: CPU ", cpu.cpuidx,
                                  " observed a 0-byte store at PC 0x", std::hex, cur_pc,
                                  " to address 0x", memref.addr, std::dec,
                                  " on instruction:\n");
                        print_instr(cpu.cpuidx);
                        return false;
                    }
                    memory_accesses.push_back({ memref.addr, memref.size,
                                                /*is_read=*/false,
                                                /*is_write=*/true });
                } else if (instr_is_prefetch(noalloc_instr) ||
                           (memref.type >= TRACE_TYPE_INSTR_FLUSH &&
                            memref.type <= TRACE_TYPE_DATA_FLUSH_END)) {
                    // Prefetch instructions and CMOs in ASTF don't have a size
                    // associated.
                    memory_accesses.push_back({ memref.addr,
                                                /*size=*/0, /*is_read=*/false,
                                                /*is_write=*/false });
                } else {
                    // Unclear in what situation this could happen, bail out.
                    print_msg(
                        "Error: CPU ", cpu.cpuidx,
                        " observed a non-load/store, non-prefetch memory access at PC 0x",
                        std::hex, cur_pc, " to address 0x", memref.addr, std::dec,
                        " on instruction:\n");
                    print_instr(cpu.cpuidx);
                    return false;
                }
            }
        }
    } else if (is_syscall) {
        // SVC is the only userspace instruction DR sees that traps.
        record.instr.trap = 1;
    }

    std::vector<astf_record> extra_ea_records;
    if (memory_accesses.size() > 0) {
        // Finish processing the memory records and convert them to ASTF.
        split_large_accesses(memory_accesses);
        assert(tid_entry.page_size_bytes != 0);
        split_page_crossing_accesses(memory_accesses, tid_entry.page_size_bytes);

        // The first access is recorded in the instruction record.
        const auto &access = memory_accesses[0];
        record.instr.ea_valid = 1;
        record.instr.ea = access.address;
        record.instr.ea_size = access.size == 0 ? 0 : access.size - 1;
        record.instr.is_read = access.is_read ? 1 : 0;
        record.instr.is_write = access.is_write ? 1 : 0;

        // All the rest (if there are any) go in Extra Effective Address records.
        if (memory_accesses.size() > 1) {
            record.instr.extra_eas = 1;

            for (size_t i = 1; i < memory_accesses.size(); i += 2) {
                const auto &mem0 = memory_accesses[i];
                astf_record new_extra_ea = { { 0 } };
                new_extra_ea.generic.type = ASTF_REC_EXTRA_EA;
                new_extra_ea.extra_ea.mem0_addr = mem0.address;
                new_extra_ea.extra_ea.mem0_size = mem0.size == 0 ? 0 : mem0.size - 1;
                new_extra_ea.extra_ea.mem0_is_read = mem0.is_read ? 1 : 0;
                new_extra_ea.extra_ea.mem0_is_write = mem0.is_write ? 1 : 0;

                if (i + 1 < memory_accesses.size()) {
                    const auto &mem1 = memory_accesses[i + 1];
                    new_extra_ea.extra_ea.mem1_valid = 1;
                    new_extra_ea.extra_ea.mem1_addr = mem1.address;
                    new_extra_ea.extra_ea.mem1_size = mem1.size == 0 ? 0 : mem1.size - 1;
                    new_extra_ea.extra_ea.mem1_is_read = mem1.is_read ? 1 : 0;
                    new_extra_ea.extra_ea.mem1_is_write = mem1.is_write ? 1 : 0;

                    if (i + 2 < memory_accesses.size()) {
                        // There are more accesses to come.
                        new_extra_ea.extra_ea.extra_eas = 1;
                    }
                }
                extra_ea_records.push_back(new_extra_ea);
            }
        }
    }

    // Write the records to the ASTF output stream.
    CHECK_ASTF_ERRNO(cpu.trace->write(&record, 1));
    if (extra_ea_records.size() > 0) {
        CHECK_ASTF_ERRNO(
            cpu.trace->write(extra_ea_records.data(), extra_ea_records.size()));
    }
    cpu.stats.instr_count++;

    if (cpu.timestamp_pending != 0) {
        write_timestamp(cpu, cpu.timestamp_pending);
        cpu.timestamp_pending = 0;
    }

    // After an SVC we always need to see a Context record before the next instr in
    // userspace traces.
    if (is_syscall) {
        cpu.context_pending = true;
    }

    return true;
}

void
astf_writer_t::print_stats(stats_t *stats)
{
    std::cerr << "instr_count         " << std::setw(12) << stats->instr_count << "\n";

    // All the stats below are printed both plain as well as "per 1000 instructions".

    // Number of times we observed a PC discontinuity.
    std::cerr << "pc_discont          " << std::setw(12) << stats->pc_discont << "\t"
              << std::fixed << std::setprecision(5)
              << stats->pc_discont * 1000.0 / stats->instr_count << "\n";
    // An atomic with read/write to same address.
    std::cerr << "atomic              " << std::setw(12) << stats->atomic << "\t"
              << std::fixed << std::setprecision(5)
              << stats->atomic * 1000.0 / stats->instr_count << "\n";
#ifdef EXTRA_EMPTY_SVC_WORKAROUND
    // A thread starting with an SVC, that is being ignored.
    std::cerr << "empty_svc           " << std::setw(12) << stats->empty_svc << "\t"
              << std::fixed << std::setprecision(5)
              << stats->empty_svc * 1000.0 / stats->instr_count << "\n";
#endif
    // Shelved a branch to switch a thread between CPUs.
    std::cerr << "branch_shelf_cpu    " << std::setw(12) << stats->branch_shelf_cpu
              << "\t" << std::fixed << std::setprecision(5)
              << stats->branch_shelf_cpu * 1000.0 / stats->instr_count << "\n";
    // Unshelved a branch to switch a thread between CPUs.
    std::cerr << "branch_unshelf_cpu  " << std::setw(12) << stats->branch_unshelf_cpu
              << "\t" << std::fixed << std::setprecision(5)
              << stats->branch_unshelf_cpu * 1000.0 / stats->instr_count << "\n";
    // Detected number of kernel events related to rseq abort.
    std::cerr << "kernel_rseq         " << std::setw(12) << stats->kernel_rseq << "\t"
              << std::fixed << std::setprecision(5)
              << stats->kernel_rseq * 1000.0 / stats->instr_count << "\n";
    // Enter kernel switch in thread.
    std::cerr << "kernel_event        " << std::setw(12) << stats->kernel_event << "\t"
              << std::fixed << std::setprecision(5)
              << stats->kernel_event * 1000.0 / stats->instr_count << "\n";
    // Return from kernel switch in thread.
    std::cerr << "kernel_xfer         " << std::setw(12) << stats->kernel_xfer << "\t"
              << std::fixed << std::setprecision(5)
              << stats->kernel_xfer * 1000.0 / stats->instr_count << "\n";
#ifdef EXTRA_RSEQ_WORKAROUND
    // Detected an rseq abort which had a bogus interrupted PC.
    std::cerr << "rseq_bogus_jump     " << std::setw(12) << stats->rseq_bogus_jump << "\t"
              << std::fixed << std::setprecision(5)
              << stats->rseq_bogus_jump * 1000.0 / stats->instr_count << "\n";
#endif
}

void
astf_writer_t::sum_stats(stats_t *stats)
{
    summed_stats_.instr_count += stats->instr_count;

    // Number of times we observed a PC discontinuity.
    summed_stats_.pc_discont += stats->pc_discont;
    // An atomic with read/write to same address.
    summed_stats_.atomic += stats->atomic;
#ifdef EXTRA_EMPTY_SVC_WORKAROUND
    // A thread starting with an SVC, that is being ignored.
    summed_stats_.empty_svc += stats->empty_svc;
#endif
    // Shelved a branch to switch a thread between CPUs.
    summed_stats_.branch_shelf_cpu += stats->branch_shelf_cpu;
    // Unshelved a branch to switch a thread between CPUs.
    summed_stats_.branch_unshelf_cpu += stats->branch_unshelf_cpu;
    // Detected number of kernel events related to rseq abort.
    summed_stats_.kernel_rseq += stats->kernel_rseq;
    // Enter kernel switch in thread.
    summed_stats_.kernel_event += stats->kernel_event;
    // Return from kernel switch in thread.
    summed_stats_.kernel_xfer += stats->kernel_xfer;
#ifdef EXTRA_RSEQ_WORKAROUND
    // Detected an rseq abort which had a bogus interrupted PC.
    summed_stats_.rseq_bogus_jump += stats->rseq_bogus_jump;
#endif
}

// Close all traces and dump stats.
void
astf_writer_t::close_traces(void)
{
    std::cerr << "\n\nSTATS\n\n";
    for (auto cpu_exists = cpumap_.begin(); cpu_exists != cpumap_.end(); cpu_exists++) {
        std::cerr << "\n====== [ CPU " << cpu_exists->first << " ] ======\n";
        // Flush and close the associated ASTF trace.
        if (cpu_exists->second.instr_valid) {
            auto tid_entry = tidmap_[cpu_exists->second.tid];
            flush_instruction(cpu_exists->second, tid_entry, cpu_exists->second.tid);
        }
        CHECK_ASTF_ERRNO(cpu_exists->second.trace->close());
        print_stats(&(cpu_exists->second.stats));
        sum_stats(&(cpu_exists->second.stats));
    }

    cpumap_.clear();

    std::cerr << "\n------- [ Total Aggregated Stats ] -------\n";
    print_stats(&summed_stats_);
}

void
astf_writer_t::print_instr(const cpuid_t cpuid)
{
    cpu_state_t &cpu = cpumap_.at(cpuid);
    struct _memref_instr_t instr = cpu.instr_pending.instr;

    byte *pc = (byte *)instr.addr;
    byte *instr_ptr = (byte *)&(cpu.instr_pending.iword);

    // Assume a max size equal to MAX_PC_DIS_SZ here which is defined in
    // core/ir/disassemble.h to be set to 228, as this value is not exported
    // through any headers.
    constexpr size_t buf_size = 228;
    char buf[buf_size];
    if (disassemble_to_buffer(GLOBAL_DCONTEXT, instr_ptr, pc, true, true, buf, buf_size,
                              nullptr) == nullptr) {
        print_msg("Error: Failed to disassemble opcode: 0x", std::hex, std::setw(8),
                  std::setfill('0'), (uint32_t)*instr_ptr, "\n");
        return;
    }

    print_msg(buf, "\n");
}

} // namespace drmemtrace
} // namespace dynamorio
