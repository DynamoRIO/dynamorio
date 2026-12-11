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

#ifndef _ASTF_WRITER_H_
#    define _ASTF_WRITER_H_ 1

#    include <cstdio>
#    include <iostream>
#    include <functional>
#    include <memory>
#    include <sstream>
#    include <stdarg.h>
#    include <unordered_map>
#    include <utility>
#    include <vector>

#    include <astf.h>
#    include "simulator/simulator.h"

namespace dynamorio {
namespace drmemtrace {

class astf_writer_t : public simulator_t {
public:
    // Abstract interface for consuming the generated ASTF trace.
    class sink_t {
    public:
        // Close this sink.
        virtual astf_errno_t
        close() = 0;

        // Write the specified number of records from the buffer to the sink.
        virtual astf_errno_t
        write(const astf_record *buffer, size_t nrecords) = 0;

        virtual ~sink_t()
        {
        }
    };

    using create_sink_t = std::function<std::unique_ptr<sink_t>(
        ssize_t cpuidx, const char *filename, bool max_compression)>;

private:
    static const std::string TOOL_NAME;

    // Factory function to create new trace sinks.
    create_sink_t create_sink_;

    uint64_t config_workaround_pc_; // Configurable PC for PC inconsistency workaround.

    // Trace version/mode information.
    int trace_version_;
    uint64_t filetype_;
    bool need_branch_tracking_;

    bool max_compression_; // If enabled this saves file space but is slow.

    // ASTF writer's state tracking.
    bool disable_tracer_; // ASTF writing disabled during at least skip_refs instructions
                          // (until next timestamp).
    bool saw_rseq_event_;

    // Processing counts, printed on log messages.
    uint64_t memref_count_;
    uint64_t instr_count_;
    uint64_t last_timestamp_;

    uint64_t timestamp_count_; // Used for heartbeat.

    // Stats to count artifacts observed from input drmemtrace.
    struct stats_t {
        uint64_t pc_discont; // Number of times we observed a PC discontinuity.
        uint64_t atomic;     // An atomic with read/write to same address.
        uint64_t empty_svc;  // A thread only containing an SVC, that is being ignored.
        uint64_t branch_shelf_cpu;   // Shelved a branch to switch a thread between CPUs.
        uint64_t branch_unshelf_cpu; // Unshelved a branch after switching a thread
                                     // between CPUs.
        uint64_t kernel_rseq;  // Detected number of kernel events related to rseq abort.
        uint64_t kernel_event; // Enter kernel switch in thread.
        uint64_t kernel_xfer;  // Return from kernel switch in thread.
        uint64_t
            rseq_bogus_jump; // Detected an rseq abort which had a bogus interrupted PC.
        uint64_t workaround_pc; // How often was the PC inconsistency workaround applied.

        uint64_t instr_count; // Total number of (successful) instructions.
    };

    stats_t summed_stats_; // Aggregate statistics across CPUs.

    struct pending_instr_t {
        _memref_instr_t instr; // Original memref with the instruction.
        std::vector<_memref_data_t> data;
        uint32_t iword; // 32-bit encoding of instruction.
    };

    // Per-thread data structure.
    struct thread_state_t {
        ssize_t cpuid; // CPU this TID is currently running on, -1 means the thread was
                       // descheduled.
        uintptr_t timestamp; // Last timestamp seen for this TID.
        bool started;        // Has this TID seen instructions yet (except bogus SVC?)
        bool branch_pending; // Did this TID have a branch pending when descheduled?
        pending_instr_t
            pending_branch; // Instruction data for the pending (shelved) branch.
        uint64_t page_size_bytes;
        uint64_t vl_bytes; // Current SVE vector length in bytes.
    };

    // Hash table of drmemtrace thread ids to pre-thread data structure.
    std::unordered_map<memref_tid_t, thread_state_t> tidmap_;

    memref_tid_t last_tid_;              // TID for last TID map lookup.
    thread_state_t *last_tid_entry_ptr_; // Cache last TID map lookup.

    // Per-CPU data structure.
    struct cpu_state_t {
        ssize_t cpuidx;
        memref_tid_t tid;          // Last TID seen on this CPU.
        memref_pid_t pid;          // Last PID seen on this CPU.
        uint64_t timestamp_mapped; // Last timestamp the TID was mapped onto this CPU.
        uint64_t timestamp_last_written; // Last timestamp that was written to trace.
        uint64_t timestamp_pending; // Last timestamp, held until pending instruction is
                                    // written.
        uint64_t instrs; // Number of instructions executed since this TID was mapped onto
                         // this CPU.

        bool instr_valid;    // There is a valid instruction pending for this CPU.
        bool branch_pending; // Pending instruction is a branch and should be treated with
                             // extra attention.
        bool context_pending; // Do we need to emit a context with PID/TID before the next
                              // instr?
        pending_instr_t instr_pending;

        std::unique_ptr<sink_t> trace; // Output trace stream for this CPU.

        stats_t stats; // Per-CPU statistics.
    };

    // Hash table of CPU ids to per-CPU data.
    std::unordered_map<ssize_t, cpu_state_t> cpumap_;

public:
    astf_writer_t(bool cpu_scheduling, unsigned int num_cores, uint64_t skip_refs,
                  uint64_t sim_refs, uint64_t workaround_pc, unsigned int verbose,
                  bool max_compression);
    astf_writer_t(bool cpu_scheduling, unsigned int num_cores, uint64_t skip_refs,
                  uint64_t sim_refs, uint64_t workaround_pc, unsigned int verbose,
                  bool max_compression, create_sink_t create_sink);
    ~astf_writer_t(void);

    std::string
    initialize() override;
    bool
    process_memref(const memref_t &memref) override;
    bool
    print_results() override;

private:
    // Create a new CPU object.
    void
    register_new_cpu(ssize_t cpuid);

    // Flush the pending instruction to the trace. Returns false if there was an error
    // processing any pending instruction.
    bool
    flush_instruction(cpu_state_t &cpu, thread_state_t &tid_entry, memref_tid_t tid,
                      uintptr_t timestamp);

    // Returns false if there was an error processing any pending instruction during
    // unmap.
    bool
    unmap_thread_from_cpu(cpu_state_t &cpu, thread_state_t &tid_entry, memref_tid_t tid,
                          uintptr_t timestamp);

    // Register thread on a new CPU.
    void
    map_thread_to_cpu(cpu_state_t &cpu, thread_state_t &tid_entry, memref_tid_t tid,
                      memref_pid_t pid, uintptr_t timestamp);

    // Construct and write out an ASTF Timestamp record, unless this timestamp was seen
    // before.
    void
    write_timestamp(cpu_state_t &cpu, uintptr_t timestamp);

    // Construct and write out an ASTF Context record.
    void
    write_context(const cpu_state_t &cpu, const thread_state_t &tid_entry) const;

    // Returns false if there was an error processing the instruction.
    bool
    process_cpu(cpu_state_t &cpu, thread_state_t &tid_entry, addr_t next_pc);

    // Printing and aggregating stats, only used by close_traces().
    void
    print_stats(stats_t *stats);
    void
    sum_stats(stats_t *stats);

    // Close and finalize all ASTF traces and dump stats.
    void
    close_traces(void);

    // Print disassembly of instruction pending on given CPU for debugging.
    void
    print_instr(const ssize_t cpuid);

    // std::cerr wrapper which prefixes messages with timestamp/instruction/memref counts
    // for debugging convenience.
    template <typename... Args>
    void
    print_msg(Args &&...args)
    {
        std::ostringstream os;
        (os << ... << std::forward<Args>(args));
        std::cerr << "[" << last_timestamp_ << "usec:" << instr_count_
                  << "inst:" << memref_count_ << "mref] " << os.str();
    }
};

} // namespace drmemtrace
} // namespace dynamorio

#endif /* _ASTF_WRITER_H_ */
