/* **********************************************************
 * Copyright (c) 2016-2026 Google, Inc.  All rights reserved.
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
 * ARE DISCLAIMED. IN NO EVENT SHALL VMWARE, INC. OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
 * SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
 * CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH
 * DAMAGE.
 */

/* Post-processes offline traces and converts them to the format expected
 * by the cache simulator and other analysis tools.
 */

#define NOMINMAX // Avoid windows.h messing up std::min.
#include "archive_ostream.h"
#include "dr_api.h"
#include "drcovlib.h"
#include "raw2trace.h"
#include "raw2trace_shared.h"
#include "record_file_reader.h"
#include "reader.h"
#include "memref.h"
#include "trace_entry.h"
#include "drmemtrace.h"
#include "instru.h"
#include "utils.h"
#ifdef LINUX
// XXX: We should have the core export this to an include dir.
#    include "../../core/unix/include/syscall_target.h"
#endif
#ifdef BUILD_PT_POST_PROCESSOR
#    include <unistd.h>
#    include "ir2trace.h"
#endif

#include <algorithm>
#include <array>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <iomanip>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace dynamorio {
namespace drmemtrace {

#define WARN(msg, ...)                                        \
    do {                                                      \
        fprintf(stderr, "WARNING: " msg "\n", ##__VA_ARGS__); \
        fflush(stderr);                                       \
    } while (0)

#define VPRINT_HEADER()                    \
    do {                                   \
        fprintf(stderr, "[drmemtrace]: "); \
    } while (0)

// We fflush for Windows cygwin where stderr is not flushed.
#undef VPRINT
#define VPRINT(level, ...)                 \
    do {                                   \
        if (this->verbosity_ >= (level)) { \
            VPRINT_HEADER();               \
            fprintf(stderr, __VA_ARGS__);  \
            fflush(stderr);                \
        }                                  \
    } while (0)

static online_instru_t instru(NULL, NULL, NULL);

int
trace_metadata_writer_t::write_thread_exit(byte *buffer, thread_id_t tid)
{
    return instru.append_thread_exit(buffer, tid);
}
trace_marker_type_t
trace_metadata_writer_t::canonicalize_marker_type(trace_marker_type_t marker_type)
{
    if (marker_type == TRACE_MARKER_TYPE_KERNEL_EVENT_RAW)
        return TRACE_MARKER_TYPE_KERNEL_EVENT;
    return marker_type;
}
int
trace_metadata_writer_t::write_marker(byte *buffer, trace_marker_type_t type,
                                      uintptr_t val)
{
    return instru.append_marker(buffer, canonicalize_marker_type(type), val);
}
int
trace_metadata_writer_t::write_iflush(byte *buffer, addr_t start, size_t size)
{
    return instru.append_iflush(buffer, start, size);
}
int
trace_metadata_writer_t::write_pid(byte *buffer, process_id_t pid)
{
    return instru.append_pid(buffer, pid);
}
int
trace_metadata_writer_t::write_tid(byte *buffer, thread_id_t tid)
{
    return instru.append_tid(buffer, tid);
}
int
trace_metadata_writer_t::write_timestamp(byte *buffer, uint64 timestamp)
{
    return instru.append_marker(buffer, TRACE_MARKER_TYPE_TIMESTAMP,
                                // XXX i#5634: Truncated for 32-bit, as documented.
                                (uintptr_t)timestamp);
}

/***************************************************************************
 * Module list
 */

std::string
raw2trace_t::handle_custom_data(const char *(*parse_cb)(const char *src,
                                                        DR_PARAM_OUT void **data),
                                std::string (*process_cb)(drmodtrack_info_t *info,
                                                          void *data, void *user_data),
                                void *process_cb_user_data, void (*free_cb)(void *data))
{
    user_parse_ = parse_cb;
    user_process_ = process_cb;
    user_process_data_ = process_cb_user_data;
    user_free_ = free_cb;
    return "";
}

std::string
raw2trace_t::do_module_parsing()
{
    if (!module_mapper_) {
        module_mapper_ = module_mapper_t::create(
            modmap_bytes_, user_parse_, user_process_, user_process_data_, user_free_,
            verbosity_, alt_module_dir_, encoding_file_);
    }
    return module_mapper_->get_last_error();
}

std::string
raw2trace_t::read_and_map_modules()
{
    if (!module_mapper_) {
        auto err = do_module_parsing();
        if (!err.empty())
            return err;
    }

    set_modvec_(&module_mapper_->get_loaded_modules());
    set_modmap_(module_mapper_.get());
    return module_mapper_->get_last_error();
}

std::string
raw2trace_t::do_module_parsing_and_mapping()
{
    std::string error = read_and_map_modules();
    if (!error.empty())
        return error;
    return "";
}

std::string
raw2trace_t::find_mapped_trace_address(app_pc trace_address,
                                       DR_PARAM_OUT app_pc *mapped_address)
{
    *mapped_address = module_mapper_->find_mapped_trace_address(trace_address);
    return module_mapper_->get_last_error();
}

/***************************************************************************
 * Top-level
 */

raw2trace_t::trace_template_t *
raw2trace_t::get_syscall_template(int syscall_num)
{
    auto it = syscall_trace_templates_.find(syscall_num);
    if (it != syscall_trace_templates_.end()) {
        return &it->second;
    }
    it = syscall_trace_templates_.find(DEFAULT_SYSCALL_TRACE_TEMPLATE_SYSNUM);
    if (it != syscall_trace_templates_.end())
        return &it->second;
    return nullptr;
}

app_pc
raw2trace_t::get_first_app_pc_for_syscall_template(trace_template_t *trace_template)
{
    assert(trace_template != nullptr);
    auto it = trace_template->entries.begin();
    while (it != trace_template->entries.end()) {
        if (type_is_instr(static_cast<trace_type_t>(it->type))) {
            return reinterpret_cast<app_pc>(it->addr);
        }
        ++it;
    }
    return nullptr;
}

bool
raw2trace_t::write_syscall_template(raw2trace_thread_data_t *tdata, byte *&buf_in,
                                    trace_entry_t *buf_base, int syscall_num)
{
    // Check if we have a template for this system call.
    trace_template_t *trace_template = get_syscall_template(syscall_num);
    if (trace_template == nullptr)
        return true;
    if ((get_file_type(tdata) & OFFLINE_FILE_TYPE_ARCH_ALL) !=
        (syscall_template_file_type_ & OFFLINE_FILE_TYPE_ARCH_ALL)) {
        tdata->error = "Trace architecture mismatch with system call trace "
                       "template.";
        return false;
    }
    // Write out delayed branches if any. When we're at a system call number marker
    // any delayed branches should already be written out at the prior syscall
    // instruction. However, on Win32 the WOW64 calls are treated as a system call
    // (has a corresponding system call number marker) but is also a CTI so is
    // delayed. We expect delayed branches only in that case.
    if (delayed_branches_exist(tdata)) {
        app_pc next_pc = get_first_app_pc_for_syscall_template(trace_template);
        if (next_pc == nullptr) {
            tdata->error = "Could not find first app pc in system call template for " +
                std::to_string(syscall_num);
            return false;
        }
        if (!append_delayed_branch(tdata, next_pc))
            return false;
    }
    trace_entry_t *buf = reinterpret_cast<trace_entry_t *>(buf_in);
    trace_entry_t start_entry = { TRACE_TYPE_MARKER,
                                  TRACE_MARKER_TYPE_SYSCALL_TRACE_START,
                                  { static_cast<addr_t>(syscall_num) } };
    *buf = start_entry;
    ++buf;
    // Now write any accumulated entries from before, plus the start entry.
    {
        size_t size = buf - buf_base;
        if ((uint)size >= WRITE_BUFFER_SIZE) {
            tdata->error = "Too many entries";
            return false;
        }
    }
    if (!write(tdata, buf_base, buf)) {
        return false;
    }
    buf = buf_base;
    buf_in = reinterpret_cast<byte *>(buf_base); // Defensive: update the returned buf.

    trace_entry_t *buf_last_branch_target_marker = nullptr;
    app_pc saved_decode_pc;
    int inserted_instr_count = 0;
    // XXX i#6495: For now we write out the template as-is to the output trace. But we can
    // potentially customize some properties of the trace. E.g. the start address for the
    // kernel code section.
    for (const auto &entry : trace_template->entries) {
        if (type_is_instr(static_cast<trace_type_t>(entry.type))) {
            // If this is the last instruction and an indirect branch, and there was a
            // branch target marker just before it, set it to the fallthrough pc of
            // the syscall instruction for which we're injecting the trace. This is
            // simpler than trying to get the actual post-syscall instruction for which
            // we would perhaps even need to read-ahead to the next raw trace buffer.
            // TODO i#7496: The above strategy does not work for syscalls that
            // transfer control (like sigreturn) or for syscalls auto-restarted by a
            // signal.
            if (type_is_instr_branch(static_cast<trace_type_t>(entry.type)) &&
                !type_is_instr_direct_branch(static_cast<trace_type_t>(entry.type)) &&
                inserted_instr_count == trace_template->instr_count - 1 &&
                buf_last_branch_target_marker != nullptr) {
                buf_last_branch_target_marker->addr =
                    reinterpret_cast<addr_t>(get_last_pc_fallthrough_if_syscall(tdata));
            }
            if (buf != buf_base) {
                if (!write(tdata, buf_base, buf, &saved_decode_pc, 1)) {
                    return false;
                }
                buf = buf_base;
                buf_last_branch_target_marker = nullptr;
            }
            if (type_is_instr(static_cast<trace_type_t>(entry.type))) {
                ++inserted_instr_count;
                accumulate_to_statistic(tdata, RAW2TRACE_STAT_KERNEL_INSTR_COUNT, 1);
            }
            saved_decode_pc = syscall_trace_template_encodings_.get_decode_pc(
                static_cast<addr_t>(entry.addr));
            if (saved_decode_pc == nullptr) {
                tdata->error =
                    "Missing encoding in system call trace template for app PC " +
                    std::to_string(entry.addr);
                return false;
            } else {
                record_encoding_emitted(tdata, saved_decode_pc);
            }
        } else if (entry.type == TRACE_TYPE_MARKER &&
                   entry.size == TRACE_MARKER_TYPE_BRANCH_TARGET) {
            buf_last_branch_target_marker = buf;
        }
        if (static_cast<size_t>(buf + 1 - buf_base) >= WRITE_BUFFER_SIZE) {
            if (!write(tdata, buf_base, buf, &saved_decode_pc, 1)) {
                return false;
            }
            buf = buf_base;
            DR_ASSERT(buf_last_branch_target_marker == nullptr);
        }
        *buf = entry;
        ++buf;
    }
    if (buf != buf_base) {
        if (!write(tdata, buf_base, buf, &saved_decode_pc, 1)) {
            return false;
        }
        buf = buf_base;
    }
    trace_entry_t end_entry = { TRACE_TYPE_MARKER,
                                TRACE_MARKER_TYPE_SYSCALL_TRACE_END,
                                { static_cast<addr_t>(syscall_num) } };
    *buf = end_entry;
    ++buf;
    if (!write(tdata, buf_base, buf)) {
        return false;
    }
    buf_in = reinterpret_cast<byte *>(buf_base);
    accumulate_to_statistic(tdata, RAW2TRACE_STAT_SYSCALL_TRACES_INJECTED, 1);
    log(2, "Inserted %d instrs from system call trace template for sysnum %d\n",
        inserted_instr_count, syscall_num);
    return true;
}

bool
raw2trace_t::process_offline_entry(raw2trace_thread_data_t *tdata,
                                   const offline_entry_t *in_entry, thread_id_t tid,
                                   DR_PARAM_OUT bool *end_of_record,
                                   DR_PARAM_OUT bool *last_bb_handled,
                                   DR_PARAM_OUT bool *flush_decode_cache)
{
    trace_entry_t *buf_base = get_write_buffer(tdata);
    byte *buf = reinterpret_cast<byte *>(buf_base);
    if (in_entry->extended.type == OFFLINE_TYPE_EXTENDED) {
        if (in_entry->extended.ext == OFFLINE_EXT_TYPE_FOOTER) {
            if (tid == INVALID_THREAD_ID) {
                tdata->error = "Missing thread id";
                return false;
            }
            if (tdata->rseq_buffering_enabled_) {
                // Finish off the rseq buffer.
                addr_t next_pc;
                if (tdata->rseq_past_end_) {
                    // The thread exited right as we hit the lst instr.
                    next_pc = tdata->rseq_end_pc_;
                } else {
                    // We exited mid-sequence.
                    // Deliberately pass 0 as the PC so it's treated as an instru
                    // exit and we just dump the buffer as-is.
                    next_pc = 0;
                }
                if (!adjust_and_emit_rseq_buffer(tdata, next_pc, 0))
                    return false;
            }
            log(2, "Thread %d exit\n", (uint)tid);
            buf += trace_metadata_writer_t::write_thread_exit(buf, tid);
            *end_of_record = true;
            if (!write(tdata, buf_base, reinterpret_cast<trace_entry_t *>(buf)))
                return false;
            // Let the user determine what other actions to take, e.g. account for
            // the ending of the current thread, etc.
            return on_thread_end(tdata);
        } else if (in_entry->extended.ext == OFFLINE_EXT_TYPE_MARKER) {
            uintptr_t marker_val = 0;
            if (!get_marker_value(tdata, &in_entry, &marker_val))
                return false;
            trace_marker_type_t marker_type =
                static_cast<trace_marker_type_t>(in_entry->extended.valueB);
            marker_type = trace_metadata_writer_t::canonicalize_marker_type(marker_type);
            if (!process_marker(tdata, marker_type, marker_val, buf, flush_decode_cache))
                return false;
            // If there is currently a delayed branch that has not been emitted yet,
            // delay most markers since intra-block markers can cause issues with
            // tools that do not expect markers amid records for a single instruction
            // or inside a basic block. We don't delay TRACE_MARKER_TYPE_CPU_ID which
            // identifies the CPU on which subsequent records were collected and
            // OFFLINE_TYPE_TIMESTAMP which is handled at a higher level in
            // process_next_thread_buffer() so there is no need to have a separate
            // check for it here.
            if (marker_type != TRACE_MARKER_TYPE_CPU_ID) {
                if (marker_type == TRACE_MARKER_TYPE_SYSCALL &&
                    get_syscall_template(static_cast<int>(marker_val)) != nullptr) {
                    assert(tdata->to_inject_syscall_ ==
                           raw2trace_thread_data_t::INJECT_NONE);
                    // The actual injection of the syscall trace happens later at the
                    // intended point between the syscall function tracing markers
                    tdata->to_inject_syscall_ = static_cast<int>(marker_val);
                    tdata->saw_first_func_id_marker_after_syscall_ = false;
                }
                if (delayed_branches_exist(tdata)) {
                    return write_delayed_branches(tdata, buf_base,
                                                  reinterpret_cast<trace_entry_t *>(buf));
                }
            }
            log(3, "Appended marker type %u value " PIFX "\n", marker_type,
                (uintptr_t)in_entry->extended.valueA);
        } else {
            std::stringstream ss;
            ss << "Invalid extension type " << (int)in_entry->extended.ext;
            tdata->error = ss.str();
            return false;
        }
    } else if (in_entry->addr.type == OFFLINE_TYPE_MEMREF ||
               in_entry->addr.type == OFFLINE_TYPE_MEMREF_HIGH) {
        if (!*last_bb_handled &&
            // Shouldn't get here if encodings are present.
            get_version(tdata) < OFFLINE_FILE_VERSION_ENCODINGS) {
            // For legacy traces with unhandled non-module code, memrefs are handled
            // here where we can easily handle the transition out of the bb.
            trace_entry_t *entry = reinterpret_cast<trace_entry_t *>(buf);
            entry->type = TRACE_TYPE_READ; // Guess.
            entry->size = 1;               // Guess.
            entry->addr = (addr_t)in_entry->combined_value;
            log(4, "Appended non-module memref to " PFX "\n", (ptr_uint_t)entry->addr);
            buf += sizeof(*entry);
        } else {
            // We should see an instr entry first
            log(3, "extra memref entry: %p\n", in_entry->addr.addr);
            tdata->error = "memref entry found outside of bb";
            return false;
        }
    } else if (in_entry->pc.type ==
               OFFLINE_TYPE_PC IF_X64(|| in_entry->pc.type == OFFLINE_TYPE_PC_TOP_BIT)) {
        if (reinterpret_cast<trace_entry_t *>(buf) != buf_base) {
            tdata->error = "We shouldn't have buffered anything before calling "
                           "append_bb_entries";
            return false;
        }
        if (!append_bb_entries(tdata, in_entry, last_bb_handled))
            return false;
#ifndef X64
    } else if (in_entry->addr.type == OFFLINE_TYPE_IFLUSH) {
        const offline_entry_t *entry = get_next_entry(tdata);
        if (entry == nullptr || entry->addr.type != OFFLINE_TYPE_IFLUSH) {
            tdata->error = "Flush missing 2nd entry";
            return false;
        }
        log(2, "Flush " PFX "-" PFX "\n", (ptr_uint_t)in_entry->addr.addr,
            (ptr_uint_t)entry->addr.addr);
        buf += trace_metadata_writer_t::write_iflush(
            buf, in_entry->addr.addr, (size_t)(entry->addr.addr - in_entry->addr.addr));
#endif
    } else {
        std::stringstream ss;
        ss << "Unknown trace type " << (int)in_entry->timestamp.type;
        tdata->error = ss.str();
        return false;
    }
    size_t size = reinterpret_cast<trace_entry_t *>(buf) - buf_base;
    if ((uint)size >= WRITE_BUFFER_SIZE) {
        tdata->error = "Too many entries";
        return false;
    }
    if (size > 0) {
        return write(tdata, buf_base, reinterpret_cast<trace_entry_t *>(buf));
    }
    return true;
}

bool
raw2trace_t::process_marker(raw2trace_thread_data_t *tdata,
                            trace_marker_type_t marker_type, uintptr_t marker_val,
                            byte *&buf, DR_PARAM_OUT bool *flush_decode_cache)
{
    // The type should have been canonicalized.
    DR_ASSERT(marker_type != TRACE_MARKER_TYPE_KERNEL_EVENT_RAW);
    if (marker_type == TRACE_MARKER_TYPE_MIDBLOCK_END_PC) {
        // Consumed by raw2trace and not made visible in final trace.
        return true;
    }
    if (!tdata->has_v2p &&
        (marker_type == TRACE_MARKER_TYPE_PHYSICAL_ADDRESS ||
         marker_type == TRACE_MARKER_TYPE_PHYSICAL_ADDRESS_NOT_AVAILABLE))
        tdata->has_v2p = true;
    if (marker_type == TRACE_MARKER_TYPE_PAGE_SIZE) {
        trace_entry_t marker;
        marker.type = TRACE_TYPE_MARKER;
        marker.size = static_cast<unsigned short>(marker_type);
        marker.addr = marker_val;
        std::vector<trace_entry_t> translations_to_add;
        std::string error = tdata->v2p->process_record(marker, translations_to_add);
        if (!error.empty()) {
            tdata->error = "Failed to handle v2p: " + error;
            return false;
        }
        if (!translations_to_add.empty()) {
            tdata->error = "Unexpected v2p records to add at page size marker";
            return false;
        }
    }
    if (marker_type == TRACE_MARKER_TYPE_TIMESTAMP) {
        uint64 stamp = static_cast<uint64>(marker_val);
        VPRINT(2, "Thread %u timestamp 0x" ZHEX64_FORMAT_STRING "\n",
               static_cast<uint>(tdata->tid), stamp);
        if (stamp < tdata->last_timestamp_) {
            // We see time values out of the Linux kernel go backward.
            // If we see at most 10 us difference we assume it's innocuous
            // and we correct it, to avoid invariant problems later.
            // If a subclass overrides process_marker() and acts before us, they'll
            // see the old one, but the difference is minimal and if it really matters
            // they'll have to arrange to run after our code.
            constexpr int64 NEGATIVE_TIME_CORRECT_THRESHOLD_US = 10;
            if (tdata->last_timestamp_ - stamp <= NEGATIVE_TIME_CORRECT_THRESHOLD_US) {
                stamp = tdata->last_timestamp_;
                marker_val = static_cast<uintptr_t>(stamp);
                accumulate_to_statistic(tdata, RAW2TRACE_STAT_NEGATIVE_TIMES_CORRECTED,
                                        1);
                VPRINT(2,
                       "Thread %u negative time corrected: using timestamp "
                       "0x" ZHEX64_FORMAT_STRING "\n",
                       static_cast<uint>(tdata->tid), stamp);
            }
        }
        accumulate_to_statistic(tdata, RAW2TRACE_STAT_EARLIEST_TRACE_TIMESTAMP, stamp);
        accumulate_to_statistic(tdata, RAW2TRACE_STAT_LATEST_TRACE_TIMESTAMP, stamp);
        tdata->last_timestamp_ = stamp;
        buf += trace_metadata_writer_t::write_timestamp(buf, marker_val);
        return true;
    }
    buf += trace_metadata_writer_t::write_marker(buf, marker_type, marker_val);
    if (marker_type == TRACE_MARKER_TYPE_KERNEL_EVENT) {
        log(4, "Signal/exception between bbs\n");
        // An rseq side exit may next hit a signal which is then the
        // boundary of the rseq region.
        if (tdata->rseq_past_end_) {
            if (!adjust_and_emit_rseq_buffer(tdata, marker_val))
                return false;
        }
    } else if (marker_type == TRACE_MARKER_TYPE_RSEQ_ABORT) {
        log(4, "Rseq abort %d\n", tdata->rseq_past_end_);
        if (!adjust_and_emit_rseq_buffer(tdata, marker_val, marker_val))
            return false;
        if (!append_delayed_branch(tdata, reinterpret_cast<app_pc>(marker_val)))
            return false;
    } else if (marker_type == TRACE_MARKER_TYPE_RSEQ_ENTRY) {
        if (tdata->rseq_want_rollback_) {
            if (tdata->rseq_buffering_enabled_) {
                // Our rollback schemes do the minimal rollback: for a side
                // exit, taking the last branch.  This means we don't need the
                // prior iterations in the buffer.
                log(4, "Rseq was already buffered: assuming loop; emitting\n");
                if (!adjust_and_emit_rseq_buffer(tdata, marker_val))
                    return false;
            }
            log(4, "--- Reached rseq entry (end=0x%zx): buffering all output ---\n",
                marker_val);
            if (!tdata->rseq_ever_saw_entry_)
                tdata->rseq_ever_saw_entry_ = true;
            tdata->rseq_buffering_enabled_ = true;
            tdata->rseq_end_pc_ = marker_val;
        }
    } else if (marker_type == TRACE_MARKER_TYPE_FILTER_ENDPOINT) {
        log(2, "Reached filter endpoint\n");

        // The file type needs to be updated during the switch to correctly
        // process the entries that follow after. This does not affect the
        // written-out type.
        int file_type = get_file_type(tdata);
        // We do not remove OFFLINE_FILE_TYPE_BIMODAL_FILTERED_WARMUP here
        // because that still stands true for this trace.
        file_type &= ~(OFFLINE_FILE_TYPE_FILTERED | OFFLINE_FILE_TYPE_IFILTERED |
                       OFFLINE_FILE_TYPE_DFILTERED);
        set_file_type(tdata, (offline_file_type_t)file_type);

        // For the full trace, the cache contains block-level info unlike the
        // filtered trace which contains instr-level info. Since we cannot use
        // the decode cache entries after the transition, we need to flush the
        // cache here.
        *flush_decode_cache = true;
    } else if (marker_type == TRACE_MARKER_TYPE_SYSCALL &&
               is_maybe_blocking_syscall(marker_val)) {
        log(2, "Maybe-blocking syscall %zu\n", marker_val);
        buf += trace_metadata_writer_t::write_marker(
            buf, TRACE_MARKER_TYPE_MAYBE_BLOCKING_SYSCALL, 0);
    } else if (marker_type == TRACE_MARKER_TYPE_VECTOR_LENGTH) {
#ifdef AARCH64
        log(4,
            "Setting SVE vector length for thread " INT64_FORMAT_STRING " to %zu bytes\n",
            tdata->tid, marker_val);

        const int new_vl_bits = marker_val * 8;
        if (dr_get_vector_length() != new_vl_bits) {
            dr_set_vector_length(new_vl_bits);
            // Some SVE load/store instructions have an offset which is scaled by a value
            // that depends on the vector length. These instructions will need to be
            // re-decoded after the vector length changes.
            *flush_decode_cache = true;
        }
#else
        log(2, "Ignoring unexpected dynamic vector length marker\n");
#endif
    }
    return true;
}

bool
raw2trace_t::read_header(raw2trace_thread_data_t *tdata,
                         DR_PARAM_OUT trace_header_t *header)
{
    const offline_entry_t *in_entry = get_next_entry(tdata);
    if (in_entry == nullptr) {
        tdata->error = "Failed to read header from input file";
        return false;
    }
    // Handle legacy traces which have the timestamp first.
    if (in_entry->tid.type == OFFLINE_TYPE_TIMESTAMP) {
        header->timestamp = in_entry->timestamp.usec;
        in_entry = get_next_entry(tdata);
        if (in_entry == nullptr) {
            tdata->error = "Failed to read header from input file";
            return false;
        }
    }
    DR_ASSERT(in_entry->tid.type == OFFLINE_TYPE_THREAD);
    header->tid = in_entry->tid.tid;

    in_entry = get_next_entry(tdata);
    if (in_entry == nullptr) {
        tdata->error = "Failed to read header from input file";
        return false;
    }
    DR_ASSERT(in_entry->pid.type == OFFLINE_TYPE_PID);
    header->pid = in_entry->pid.pid;

    in_entry = get_next_entry(tdata);
    if (in_entry == nullptr) {
        tdata->error = "Failed to read header from input file";
        return false;
    }
    if (is_marker_type(in_entry, TRACE_MARKER_TYPE_CACHE_LINE_SIZE)) {
        header->cache_line_size = in_entry->extended.valueA;
    } else {
        log(2,
            "Cache line size not found in raw trace header. Adding "
            "current processor's cache line size to final trace instead.\n");
        header->cache_line_size = proc_get_cache_line_size();
        unread_last_entry(tdata);
    }

    return true;
}

void
raw2trace_t::create_essential_header_entries(byte *&buf_ptr, int version,
                                             offline_file_type_t file_type,
                                             thread_id_t tid, process_id_t pid)
{

    trace_entry_t *header = (trace_entry_t *)buf_ptr;
    buf_ptr += sizeof(trace_entry_t);
    header->type = TRACE_TYPE_HEADER;
    header->size = 0;
    header->addr = static_cast<addr_t>(version);
    buf_ptr += instru.append_marker(buf_ptr, TRACE_MARKER_TYPE_VERSION, version);
    buf_ptr += instru.append_marker(buf_ptr, TRACE_MARKER_TYPE_FILETYPE, file_type);
    buf_ptr += trace_metadata_writer_t::write_tid(buf_ptr, tid);
    buf_ptr += trace_metadata_writer_t::write_pid(buf_ptr, pid);
}

bool
raw2trace_t::process_header(raw2trace_thread_data_t *tdata)
{
    int version = tdata->version < OFFLINE_FILE_VERSION_KERNEL_INT_PC
        ? TRACE_ENTRY_VERSION_NO_KERNEL_PC
        : TRACE_ENTRY_VERSION;

    // First read the tid and pid entries which precede any timestamps.
    trace_header_t header = { static_cast<process_id_t>(INVALID_PROCESS_ID),
                              INVALID_THREAD_ID, 0 };
    if (!read_header(tdata, &header))
        return false;
    VPRINT(2, "File %u is thread %u\n", tdata->index, (uint)header.tid);
    VPRINT(2, "File %u is process %u\n", tdata->index, (uint)header.pid);
    thread_id_t tid = header.tid;
    tdata->tid = tid;
#ifdef BUILD_PT_POST_PROCESSOR
    if (TESTANY(OFFLINE_FILE_TYPE_KERNEL_SYSCALLS |
                    OFFLINE_FILE_TYPE_KERNEL_SYSCALL_INSTR_ONLY,
                tdata->file_type)) {
        if (syscall_template_file_reader_ != nullptr) {
            tdata->error = "System call trace template injection not supported for "
                           "traces already with kernel parts.";
            return false;
        }
        DR_ASSERT(tdata->kthread_file == nullptr);
        auto it = kthread_files_map_.find(tid);
        if (it != kthread_files_map_.end()) {
            tdata->kthread_file = it->second;
        }
    }
#endif
    if (syscall_template_file_reader_ != nullptr) {
        tdata->file_type = static_cast<offline_file_type_t>(
            tdata->file_type | OFFLINE_FILE_TYPE_KERNEL_SYSCALLS);
    }
    tdata->cache_line_size = header.cache_line_size;
    // We can't adjust filtered instructions, so we disable buffering.
    if (!TESTANY(OFFLINE_FILE_TYPE_FILTERED | OFFLINE_FILE_TYPE_IFILTERED,
                 get_file_type(tdata)))
        tdata->rseq_want_rollback_ = true;
    process_id_t pid = header.pid;
    DR_ASSERT(tid != INVALID_THREAD_ID);
    DR_ASSERT(pid != (process_id_t)INVALID_PROCESS_ID);
    byte *buf_base = reinterpret_cast<byte *>(get_write_buffer(tdata));
    byte *buf = buf_base;
    // Write the version, arch, and other type flags.
    create_essential_header_entries(buf, version, tdata->file_type, tid, pid);
    buf += trace_metadata_writer_t::write_marker(buf, TRACE_MARKER_TYPE_CACHE_LINE_SIZE,
                                                 header.cache_line_size);
    // Write out further markers.
    // Even if tdata->out_archive == nullptr we write out a (0-valued) marker,
    // partly to simplify our test output.
    buf += instru.append_marker(buf, TRACE_MARKER_TYPE_CHUNK_INSTR_COUNT,
                                // i#5634: 32-bit is limited to 4G.
                                static_cast<uintptr_t>(chunk_instr_count_));
    if (header.timestamp != 0) {
        // Legacy traces have the timestamp in the header.
        buf += trace_metadata_writer_t::write_timestamp(buf, (uintptr_t)header.timestamp);
        tdata->last_timestamp_ = header.timestamp;
    }
    // We have to write this now before we append any bb entries.
    if ((uint)(buf - buf_base) >= WRITE_BUFFER_SIZE) {
        tdata->error = "Too many entries";
        return false;
    }
    return write(tdata, reinterpret_cast<trace_entry_t *>(buf_base),
                 reinterpret_cast<trace_entry_t *>(buf));
}

#ifdef BUILD_PT_POST_PROCESSOR

std::unique_ptr<pt_data_buf_t>
raw2trace_t::get_next_kernel_entry(raw2trace_thread_data_t *tdata,
                                   std::unique_ptr<pt_metadata_buf_t> &pt_metadata,
                                   uint64_t expected_syscall_idx)
{
    DR_ASSERT(tdata->kthread_file != nullptr);
    if (tdata->kthread_file->eof())
        return nullptr;
    if (!tdata->pt_metadata_processed) {
        log(2, "Reading PT metadata for tid " INT64_FORMAT_STRING "\n", tdata->tid);
        pt_metadata = std::unique_ptr<pt_metadata_buf_t>(new pt_metadata_buf_t());
        if (!tdata->kthread_file->read(reinterpret_cast<char *>(&pt_metadata->header[0]),
                                       PT_METADATA_PDB_HEADER_SIZE)) {
            tdata->error = "Unable to read the PDB header of PT metadata from kernel "
                           "thread log file";
            return nullptr;
        }

        if (!tdata->kthread_file->read(reinterpret_cast<char *>(&pt_metadata->metadata),
                                       sizeof(pt_metadata->metadata))) {
            tdata->error = "Unable to read the PT metadata from kernel thread log file";
            return nullptr;
        }
    }
    log(2,
        "Reading PT data header for tid " INT64_FORMAT_STRING
        " expected syscall idx " INT64_FORMAT_STRING "\n",
        tdata->tid, expected_syscall_idx);
    std::unique_ptr<pt_data_buf_t> pt_data(new pt_data_buf_t);
    if (!tdata->kthread_file->read(reinterpret_cast<char *>(&pt_data->header[0]),
                                   PT_DATA_PDB_HEADER_SIZE)) {
        if (tdata->kthread_file->eof()) {
            VPRINT(1, "Finished decoding all PT data for thread %d\n", tdata->tid);
            return nullptr;
        }
        tdata->error = "Unable to read the PDB header of next syscall's PT data "
                       "from kernel thread log file";
        return nullptr;
    }
    uint64_t pid = pt_data->header[PDB_HEADER_PID_IDX].pid.pid;
    uint64_t tid = pt_data->header[PDB_HEADER_TID_IDX].tid.tid;
    uint64_t syscall_idx = pt_data->header[PDB_HEADER_SYSCALL_IDX_IDX].syscall_idx.idx;
    uint64_t sysnum = pt_data->header[PDB_HEADER_SYSNUM_IDX].sysnum.sysnum;
    uint64_t syscall_args_num =
        pt_data->header[PDB_HEADER_NUM_ARGS_IDX].syscall_args_num.args_num;
    uint64_t pt_data_size =
        pt_data->header[PDB_HEADER_DATA_BOUNDARY_IDX].pt_data_boundary.data_size -
        PT_DATA_PDB_HEADER_SIZE - syscall_args_num * sizeof(uint64_t);

    log(2,
        "Reading PT data for syscall_idx " INT64_FORMAT_STRING
        " size " INT64_FORMAT_STRING " tid " INT64_FORMAT_STRING
        " pid " INT64_FORMAT_STRING " num " INT64_FORMAT_STRING "\n",
        syscall_idx, pt_data_size, tid, pid, sysnum);
    pt_data->data.reset(new uint8_t[pt_data_size]);
    if (!tdata->kthread_file->read((char *)pt_data->data.get(), pt_data_size)) {
        tdata->error = "Unable to read the PT data of syscall sysnum " +
            std::to_string(sysnum) + " from kernel thread log file";
        return nullptr;
    }
    return pt_data;
}

bool
raw2trace_t::process_syscall_pt(raw2trace_thread_data_t *tdata, uint64_t syscall_idx)
{
    DR_ASSERT(TESTANY(OFFLINE_FILE_TYPE_KERNEL_SYSCALL_INSTR_ONLY, tdata->file_type));
    std::unique_ptr<pt_metadata_buf_t> pt_metadata;
    std::unique_ptr<pt_data_buf_t> pt_data =
        get_next_kernel_entry(tdata, pt_metadata, syscall_idx);
    if (!tdata->pt_metadata_processed) {
        DR_ASSERT(syscall_idx == 0);
        if (pt_metadata == nullptr) {
            if (tdata->error.empty())
                tdata->error = "Did not find PT metadata";
            return false;
        }
        if (pt_metadata->header[PDB_HEADER_DATA_BOUNDARY_IDX].pt_metadata_boundary.type !=
            SYSCALL_PT_ENTRY_TYPE_PT_METADATA_BOUNDARY) {
            tdata->error = "Invalid PT raw trace format";
            return false;
        }

        pt2ir_config_t config = {};
        config.elf_file_path = kcore_path_;
        config.init_with_metadata(&pt_metadata->metadata);

        /* Set the buffer size to be at least the maximum stream data size.
         */
#    define RING_BUFFER_SIZE_SHIFT 8
        config.pt_raw_buffer_size =
            (1L << RING_BUFFER_SIZE_SHIFT) * sysconf(_SC_PAGESIZE);
        if (!tdata->pt2ir.init(config, verbosity_, pt2ir_best_effort_)) {
            tdata->error = "Unable to initialize PT2IR";
            return false;
        }
        tdata->pt_metadata_processed = true;
    }

    if (pt_data == nullptr) {
        if (!tdata->error.empty())
            return false;
        VPRINT(1, "Finished decoding all PT data for thread %d\n", tdata->tid);
        return true;
    }
    uint64_t syscall_args_num =
        pt_data->header[PDB_HEADER_NUM_ARGS_IDX].syscall_args_num.args_num;
    uint64_t pt_data_size =
        pt_data->header[PDB_HEADER_DATA_BOUNDARY_IDX].pt_data_boundary.data_size -
        PT_DATA_PDB_HEADER_SIZE - syscall_args_num * sizeof(uint64_t);

    if (pt_data->header[PDB_HEADER_DATA_BOUNDARY_IDX].pt_data_boundary.type !=
        SYSCALL_PT_ENTRY_TYPE_PT_DATA_BOUNDARY) {
        tdata->error = "Invalid PT raw trace format";
        return false;
    }
    if (pt_data->header[PDB_HEADER_SYSCALL_IDX_IDX].syscall_idx.type !=
            SYSCALL_PT_ENTRY_TYPE_SYSCALL_IDX ||
        pt_data->header[PDB_HEADER_SYSCALL_IDX_IDX].syscall_idx.idx != syscall_idx) {
        tdata->error = "Found unexpected syscall idx " +
            std::to_string(pt_data->header[PDB_HEADER_SYSCALL_IDX_IDX].syscall_idx.idx) +
            " expecting " + std::to_string(syscall_idx);
        return false;
    }

    /* Convert the PT Data to DR IR. */
    if (tdata->pt_decode_state_ == nullptr) {
        tdata->pt_decode_state_ = std::unique_ptr<drir_t>(new drir_t(GLOBAL_DCONTEXT));
    }
    tdata->pt_decode_state_->clear_ilist();
    uint64_t syscall_decode_non_fatal_error_count = 0;
    pt2ir_convert_status_t pt2ir_convert_status = tdata->pt2ir.convert(
        pt_data->data.get(), pt_data_size, tdata->pt_decode_state_.get(),
        &syscall_decode_non_fatal_error_count);
    if (pt2ir_convert_status != PT2IR_CONV_SUCCESS) {
        if (!pt2ir_best_effort_ ||
            pt2ir_convert_status != PT2IR_CONV_ERROR_DECODE_NEXT_INSTR) {
            tdata->error = "Failed to convert PT raw trace to DR IR [error status: " +
                std::to_string(pt2ir_convert_status) + "]";
            return false;
        }
        /* When -pt2ir_best_effort is set, we do not fail raw2trace when pt2ir is
         * unable to convert some PT syscall trace.
         * TODO i#5505: Maybe the invariant checker should also report such missing
         * syscall traces.
         */
        accumulate_to_statistic(tdata, RAW2TRACE_STAT_SYSCALL_TRACES_CONVERSION_FAILED,
                                1);
        return true;
    }
    accumulate_to_statistic(tdata,
                            RAW2TRACE_STAT_SYSCALL_TRACES_NON_FATAL_DECODING_ERROR_COUNT,
                            syscall_decode_non_fatal_error_count);

    /* Convert the DR IR to trace entries. */
    addr_t sysnum =
        pt_data->header[dynamorio::drmemtrace::PDB_HEADER_SYSNUM_IDX].sysnum.sysnum;
    std::vector<trace_entry_t> entries;
    trace_entry_t start_entry = { .type = TRACE_TYPE_MARKER,
                                  .size = TRACE_MARKER_TYPE_SYSCALL_TRACE_START,
                                  .addr = sysnum };
    entries.push_back(start_entry);
    // TODO i#5505: When ir2trace starts adding synthesized read/write memrefs for
    // the kernel trace, change the trace file type from
    // OFFLINE_FILE_TYPE_KERNEL_SYSCALL_INSTR_ONLY to
    // OFFLINE_FILE_TYPE_KERNEL_SYSCALLS.
    ir2trace_convert_status_t ir2trace_convert_status =
        ir2trace_t::convert(tdata->pt_decode_state_.get(), entries);
    if (ir2trace_convert_status != IR2TRACE_CONV_SUCCESS) {
        tdata->error = "Failed to convert DR IR to trace entries [error status: " +
            std::to_string(ir2trace_convert_status) + "]";
        return false;
    }
    trace_entry_t end_entry = { .type = TRACE_TYPE_MARKER,
                                .size = TRACE_MARKER_TYPE_SYSCALL_TRACE_END,
                                .addr = sysnum };
    entries.push_back(end_entry);
    if (entries.size() == 2) {
        // XXX: Is this simply because the syscall did not end up executing because of
        // being interrupted?
        accumulate_to_statistic(tdata, RAW2TRACE_STAT_SYSCALL_TRACES_CONVERSION_EMPTY, 1);
        return true;
    }

    accumulate_to_statistic(tdata, RAW2TRACE_STAT_SYSCALL_TRACES_CONVERTED, 1);
    app_pc saved_decode_pc;
    trace_entry_t entries_with_encodings[WRITE_BUFFER_SIZE];
    trace_entry_t *buf = entries_with_encodings;
    for (const auto &entry : entries) {
        if (type_is_instr(static_cast<trace_type_t>(entry.type))) {
            if (buf != entries_with_encodings) {
                if (!write(tdata, entries_with_encodings, buf, &saved_decode_pc, 1)) {
                    return false;
                }
                buf = entries_with_encodings;
            }
            accumulate_to_statistic(tdata, RAW2TRACE_STAT_KERNEL_INSTR_COUNT, 1);
            // The per-thread drir_t object (pt_decode_state_) keeps instr encoding
            // state across system calls. So different dynamic instances of the same
            // instruction in system calls will have the same decode_pc.
            saved_decode_pc = tdata->pt_decode_state_->get_decode_pc(
                reinterpret_cast<app_pc>(entry.addr));
            if (saved_decode_pc == nullptr) {
                tdata->error =
                    "Unknown pc after ir2trace: did ir2trace insert new instr?";
                return false;
            }
            if (record_encoding_emitted(tdata, saved_decode_pc) &&
                !append_encoding(tdata, saved_decode_pc, entry.size, buf,
                                 entries_with_encodings))
                return false;
        }
        *buf = entry;
        ++buf;
    }
    if (buf != entries_with_encodings) {
        if (!write(tdata, entries_with_encodings, buf, &saved_decode_pc, 1)) {
            return false;
        }
    }
    return true;
}
#endif

bool
raw2trace_t::maybe_inject_pending_syscall_sequence(raw2trace_thread_data_t *tdata,
                                                   const offline_entry_t &entry,
                                                   byte *buf_base)
{
    if (tdata->to_inject_syscall_ == raw2trace_thread_data_t::INJECT_NONE)
        return true;
    bool is_marker = entry.extended.type == OFFLINE_TYPE_EXTENDED &&
        entry.extended.ext == OFFLINE_EXT_TYPE_MARKER;
    bool is_injection_point = false;
    // We inject the syscall trace after all markers added in the
    // pre-syscall event.
    if (
        // For syscalls not specified in -record_syscall, which do not have
        // the func_id-func_retval markers.
        entry.timestamp.type == OFFLINE_TYPE_TIMESTAMP ||
        // For syscalls that did not have a post-event because the trace ended.
        (entry.extended.type == OFFLINE_TYPE_EXTENDED &&
         entry.extended.ext == OFFLINE_EXT_TYPE_FOOTER) ||
        // For sigreturn, we want to inject before the kernel_xfer marker which
        // is after the syscall func_arg markers (if any) but before the
        // post-syscall timestamp marker.
        (is_marker && entry.extended.valueB == TRACE_MARKER_TYPE_KERNEL_XFER) ||
        // For syscalls interrupted by a signal and did not have a post-syscall
        // event.
        (is_marker &&
         trace_metadata_writer_t::canonicalize_marker_type(
             static_cast<trace_marker_type_t>(entry.extended.valueB)) ==
             TRACE_MARKER_TYPE_KERNEL_EVENT)) {
        is_injection_point = true;
    } else if (is_marker && entry.extended.valueB == TRACE_MARKER_TYPE_FUNC_ID) {
        if (!tdata->saw_first_func_id_marker_after_syscall_) {
            // XXX i#7482: If we allow recording zero args for syscalls in
            // -record_syscall, we would need to update this logic.
            tdata->saw_first_func_id_marker_after_syscall_ = true;
        } else {
            // For syscalls specified in -record_syscall, for which we inject
            // just before the func_id-func_retval markers.
            is_injection_point = true;
        }
    }

    byte *buf = buf_base;
    // Also writes out the delayed branches if any.
    if (is_injection_point) {
        if (!write_syscall_template(tdata, buf,
                                    reinterpret_cast<trace_entry_t *>(buf_base),
                                    tdata->to_inject_syscall_)) {
            return false;
        }
        tdata->to_inject_syscall_ = raw2trace_thread_data_t::INJECT_NONE;
        tdata->saw_first_func_id_marker_after_syscall_ = false;
    }
    return true;
}
bool
raw2trace_t::process_next_thread_buffer(raw2trace_thread_data_t *tdata,
                                        DR_PARAM_OUT bool *end_of_record)
{
    // We now convert each offline entry into a trace_entry_t.
    // We fill in instr entries and memref type and size.
    const offline_entry_t *in_entry = get_next_entry(tdata);
    if (!tdata->saw_header) {
        // We look for the initial header here rather than the top of
        // process_thread_file() to support use cases where buffers are passed from
        // another source.
        tdata->saw_header = trace_metadata_reader_t::is_thread_start(
            in_entry, &tdata->error, &tdata->version, &tdata->file_type);
        tdata->start_file_type = tdata->file_type;
        tdata->instru_offline.set_disable_optimizations(
            TESTANY(OFFLINE_FILE_TYPE_NO_OPTIMIZATIONS, tdata->file_type));
        VPRINT(2, "Trace file version is %d; type is %d\n", tdata->version,
               tdata->file_type);
        if (!tdata->error.empty())
            return false;
        // We do not complain if tdata->version >= OFFLINE_FILE_VERSION_ENCODINGS
        // and encoding_file_ == INVALID_FILE since we have several tests with
        // that setup.  We do complain during processing about unknown instructions.
        if (tdata->saw_header) {
            if (!process_header(tdata))
                return false;
        }
        in_entry = get_next_entry(tdata);
    }
    byte *buf_base = reinterpret_cast<byte *>(get_write_buffer(tdata));
    bool last_bb_handled = true;
    for (; in_entry != nullptr; in_entry = get_next_entry(tdata)) {
        // Make a copy to avoid clobbering the entry we pass to process_offline_entry()
        // when it calls get_next_entry() on its own.
        offline_entry_t entry = *in_entry;
        if (!maybe_inject_pending_syscall_sequence(tdata, entry, buf_base))
            return false;
        if (entry.timestamp.type == OFFLINE_TYPE_TIMESTAMP) {
            tdata->next_buffer_timestamp_us = 0;
            // Give subclasses a chance for further action on a timestamp by
            // putting our processing as thought it were a marker at the raw level.
            bool flush_decode_cache = false;
            byte *buf = buf_base;
            uintptr_t value = static_cast<uintptr_t>(entry.timestamp.usec);
            if (!process_marker(tdata, TRACE_MARKER_TYPE_TIMESTAMP, value, buf,
                                &flush_decode_cache)) {
                return false;
            }
            if (flush_decode_cache)
                clear_decode_and_last_block_info(tdata);
            if ((uint)(buf - buf_base) >= WRITE_BUFFER_SIZE) {
                tdata->error = "Too many entries";
                return false;
            }
            if (!write(tdata, reinterpret_cast<trace_entry_t *>(buf_base),
                       reinterpret_cast<trace_entry_t *>(buf)))
                return false;
            continue;
        }
#ifdef BUILD_PT_POST_PROCESSOR
        if (is_marker_type(&entry, TRACE_MARKER_TYPE_SYSCALL_IDX)) {
            if (!process_syscall_pt(tdata, entry.extended.valueA))
                return false;
            continue;
        }
#endif
        // Append delayed branches at the end or before xfer or window-change
        // markers; else, delay until we see a non-cti inside a block, to handle
        // double branches (i#5141) and to group all (non-xfer) markers with a new
        // timestamp.
        if (entry.extended.type == OFFLINE_TYPE_EXTENDED &&
            (entry.extended.ext == OFFLINE_EXT_TYPE_FOOTER ||
             (entry.extended.ext == OFFLINE_EXT_TYPE_MARKER &&
              (trace_metadata_writer_t::canonicalize_marker_type(
                   static_cast<trace_marker_type_t>(entry.extended.valueB)) ==
                   TRACE_MARKER_TYPE_KERNEL_EVENT ||
               entry.extended.valueB == TRACE_MARKER_TYPE_KERNEL_XFER ||
               (entry.extended.valueB == TRACE_MARKER_TYPE_WINDOW_ID &&
                entry.extended.valueA != tdata->last_window))))) {
            app_pc next_pc = nullptr;
            // Get the next instr's pc from the interruption value in the marker
            // (a record for the next instr itself won't appear until the signal
            // returns, if that happens).
            if (is_marker_type(&entry, TRACE_MARKER_TYPE_KERNEL_EVENT)) {
                uintptr_t marker_val = 0;
                if (!get_marker_value(tdata, &in_entry, &marker_val))
                    return false;
                next_pc = reinterpret_cast<app_pc>(marker_val);
                // Restore in case it was a two-record value.
                unread_last_entry(tdata);
                in_entry = get_next_entry(tdata);
                entry = *in_entry;
            } // Else we will delete the final branch in append_delayed_branch().
            if (!append_delayed_branch(tdata, next_pc))
                return false;
        }
        if (is_marker_type(&entry, TRACE_MARKER_TYPE_WINDOW_ID))
            tdata->last_window = entry.extended.valueA;
        bool flush_decode_cache = false;
        bool success = process_offline_entry(tdata, &entry, tdata->tid, end_of_record,
                                             &last_bb_handled, &flush_decode_cache);
        if (flush_decode_cache)
            clear_decode_and_last_block_info(tdata);
        if (!success)
            return false;
    }
    return true;
}

bool
raw2trace_t::process_thread_file(raw2trace_thread_data_t *tdata)
{
    bool end_of_file = false;
    while (!end_of_file) {
        VPRINT(4, "About to read thread #%d==%d at pos %d\n", tdata->index,
               (uint)tdata->tid, (int)tdata->thread_file->tellg());
        if (!process_next_thread_buffer(tdata, &end_of_file) ||
            (!end_of_file && thread_file_at_eof(tdata))) {
            if (thread_file_at_eof(tdata)) {
                // Rather than a fatal error we try to continue to provide partial
                // results in case the disk was full or there was some other issue.
                WARN("Input file for thread %d is truncated", (uint)tdata->tid);
                offline_entry_t entry;
                entry.extended.type = OFFLINE_TYPE_EXTENDED;
                entry.extended.ext = OFFLINE_EXT_TYPE_FOOTER;
                bool last_bb_handled = true, flush_decode_cache = false;
                bool success =
                    process_offline_entry(tdata, &entry, tdata->tid, &end_of_file,
                                          &last_bb_handled, &flush_decode_cache);
                if (flush_decode_cache)
                    clear_decode_and_last_block_info(tdata);
                if (!end_of_file) {
                    tdata->error = "Synthetic footer failed";
                    return false;
                }
                if (!success)
                    return false;
            } else {
                std::stringstream ss;
                ss << "Failed to process file for thread " << (uint)tdata->tid << ": "
                   << tdata->error;
                tdata->error = ss.str();
                return false;
            }
        }
    }
    // The footer is written out by on_thread_end().
    return true;
}

std::string
raw2trace_t::check_thread_file(std::istream *f)
{
    // Check version header.
    offline_entry_t ver_entry;
    if (!f->read((char *)&ver_entry, sizeof(ver_entry))) {
        return "Unable to read thread log file";
    }
    // Put it back.
    f->seekg(-(std::streamoff)sizeof(ver_entry), f->cur);
    return trace_metadata_reader_t::check_entry_thread_start(&ver_entry);
}

#ifdef BUILD_PT_POST_PROCESSOR
std::string
raw2trace_t::get_kthread_file_tid(std::istream *f, thread_id_t *tid)
{
    syscall_pt_entry_t header[PT_METADATA_PDB_HEADER_ENTRY_NUM];
    if (!f->read((char *)&header[0], PT_METADATA_PDB_HEADER_SIZE)) {
        return "Unable to read kernel thread trace file";
    }
    f->seekg(-(std::streamoff)(PT_METADATA_PDB_HEADER_SIZE), f->cur);
    if (header[PDB_HEADER_TID_IDX].tid.type != SYSCALL_PT_ENTRY_TYPE_THREAD_ID) {
        *tid = INVALID_THREAD_ID;
        return "Unable to read thread id from kernel thread trace file";
    }
    *tid = header[PDB_HEADER_TID_IDX].tid.tid;
    return "";
}

std::string
raw2trace_t::check_kthread_file(std::istream *f)
{
    syscall_pt_entry_t header[PT_METADATA_PDB_HEADER_ENTRY_NUM];
    if (!f->read((char *)&header[0], PT_METADATA_PDB_HEADER_SIZE)) {
        return "Unable to read kernel thread log file";
    }
    f->seekg(-(std::streamoff)(PT_METADATA_PDB_HEADER_SIZE), f->cur);
    if (header[PDB_HEADER_DATA_BOUNDARY_IDX].pt_metadata_boundary.type !=
        SYSCALL_PT_ENTRY_TYPE_PT_METADATA_BOUNDARY) {
        return "Kernel thread log file is corrupted: missing thread shared PT metadata";
    }
    return "";
}
#endif

void
raw2trace_t::process_tasks(std::vector<raw2trace_thread_data_t *> *tasks)
{
    if (tasks->empty()) {
        VPRINT(1, "Worker has no tasks\n");
        return;
    }
    VPRINT(1, "Worker %d assigned %zd task(s)\n", (*tasks)[0]->worker, tasks->size());
    for (raw2trace_thread_data_t *tdata : *tasks) {
        VPRINT(1, "Worker %d starting on trace thread %d\n", tdata->worker, tdata->index);
        if (!process_thread_file(tdata)) {
            VPRINT(1, "Worker %d hit error %s on trace thread %d\n", tdata->worker,
                   tdata->error.c_str(), tdata->index);
            break;
        }
        VPRINT(1, "Worker %d finished trace thread %d\n", tdata->worker, tdata->index);
    }
}

// XXX i#6495: This assumes that all contents of the file can easily fit into memory.
// With zipfile support we can potentially stream only the required component (the one
// with the trace template we want) when needed in write_syscall_template().
std::string
raw2trace_t::read_syscall_template_file()
{
    if (syscall_template_file_reader_ == nullptr)
        return "";
    int last_syscall_num = -1;
    bool first_entry_for_syscall = false;
    // This object works for the eof check with any type of record_reader_t.
    dynamorio::drmemtrace::record_file_reader_t<std::ifstream> record_reader_end;
    int version = 0;
    while (*syscall_template_file_reader_ != record_reader_end) {
        trace_entry_t entry = **syscall_template_file_reader_;
        ++(*syscall_template_file_reader_);
        if (entry.type == TRACE_TYPE_HEADER)
            version = static_cast<int>(entry.addr);
        // Ignore entries for older versions.
        if (version != TRACE_ENTRY_VERSION)
            continue;
        // Track encodings for system call template instructions. We do not need the
        // returned entry memref count, but only the encoding locations that we will
        // query using get_decode_pc later.
        syscall_trace_template_encodings_.entry_memref_count(&entry);
        if (entry.type == TRACE_TYPE_MARKER) {
            switch (entry.size) {
            case TRACE_MARKER_TYPE_SYSCALL_TRACE_START:
                last_syscall_num = static_cast<int>(entry.addr);
                first_entry_for_syscall = true;
                continue;
            case TRACE_MARKER_TYPE_SYSCALL_TRACE_END: last_syscall_num = -1; continue;
            case TRACE_MARKER_TYPE_FILETYPE:
                // We cannot at this point verify that the trace being post-processed is
                // of the same arch. We do that later in write_syscall_template.
                syscall_template_file_type_ =
                    static_cast<offline_file_type_t>(entry.addr);
                if (!TESTANY(OFFLINE_FILE_TYPE_KERNEL_SYSCALL_TRACE_TEMPLATES,
                             entry.addr))
                    return "Invalid file type for system call trace template file.";
                if (!TESTANY(OFFLINE_FILE_TYPE_ENCODINGS, entry.addr)) {
                    return "System call trace templates without encodings are not "
                           "supported.";
                }
                continue;
            }
        }
        // No further processing if we're before the first system call template or at the
        // end, or in between two templates. All other entries between
        // TRACE_MARKER_TYPE_SYSCALL_TRACE_START and TRACE_MARKER_TYPE_SYSCALL_TRACE_END
        // markers are saved as-is.
        if (last_syscall_num == -1)
            continue;
        // We expect at most one template per system call for now.
        DR_ASSERT(!first_entry_for_syscall ||
                  syscall_trace_templates_[last_syscall_num].entries.empty());
        if (first_entry_for_syscall) {
            syscall_trace_templates_[last_syscall_num] = {};
        }
        if (type_is_instr(static_cast<trace_type_t>(entry.type))) {
            ++syscall_trace_templates_[last_syscall_num].instr_count;
        }
        syscall_trace_templates_[last_syscall_num].entries.push_back(entry);
        first_entry_for_syscall = false;
    }
    if (syscall_trace_templates_.empty()) {
        // This can happen with the default or zlib reader trying to read
        // a zipfile: that reader just returns EOF and no error; so convert
        // any requested file with no records found into an error.
        return "Failed to find any system call trace template for version " +
            std::to_string(TRACE_ENTRY_VERSION);
    }
    VPRINT(2, "Read %zu system call templates\n", syscall_trace_templates_.size());
    return "";
}

std::string
raw2trace_t::do_conversion()
{
    std::string error = read_and_map_modules();
    if (!error.empty())
        return error;
    if (thread_data_.empty())
        return "No thread files found.";
    error = read_syscall_template_file();
    if (!error.empty())
        return error;
    error = read_v2p_file();
    if (!error.empty())
        return error;
    if (v2p_file_ != nullptr)
        init_v2p_tracefs_injectors();
    // XXX i#3286: Add a %-completed progress message by looking at the file sizes.
    if (worker_count_ == 0) {
        for (size_t i = 0; i < thread_data_.size(); ++i) {
            raw2trace_thread_data_t *tdata = thread_data_[i].get();
            if (!process_thread_file(tdata))
                return tdata->error;
            count_elided_ += thread_data_[i]->count_elided;
            count_duplicate_syscall_ += thread_data_[i]->count_duplicate_syscall;
            count_false_syscall_ += thread_data_[i]->count_false_syscall;
            count_rseq_abort_ += thread_data_[i]->count_rseq_abort;
            count_rseq_side_exit_ += thread_data_[i]->count_rseq_side_exit;
            earliest_trace_timestamp_ = std::min(
                earliest_trace_timestamp_, thread_data_[i]->earliest_trace_timestamp);
            latest_trace_timestamp_ = std::max(latest_trace_timestamp_,
                                               thread_data_[i]->latest_trace_timestamp);
            final_trace_instr_count_ += thread_data_[i]->final_trace_instr_count;
            kernel_instr_count_ += thread_data_[i]->kernel_instr_count;
            syscall_traces_converted_ += thread_data_[i]->syscall_traces_converted;
            syscall_traces_conversion_failed_ +=
                thread_data_[i]->syscall_traces_conversion_failed;
            syscall_traces_non_fatal_decoding_error_count_ +=
                thread_data_[i]->syscall_traces_non_fatal_decoding_error_count;
            syscall_traces_conversion_empty_ +=
                thread_data_[i]->syscall_traces_conversion_empty;
            syscall_traces_injected_ += thread_data_[i]->syscall_traces_injected;
            negative_times_corrected_ += thread_data_[i]->negative_times_corrected;
            non_canonical_top_bits_ += thread_data_[i]->non_canonical_top_bits;
        }
    } else {
        // The files can be converted concurrently.
        std::vector<std::thread> threads;
        VPRINT(1, "Creating %d worker threads\n", worker_count_);
        threads.reserve(worker_count_);
        for (int i = 0; i < worker_count_; ++i) {
            threads.push_back(
                std::thread(&raw2trace_t::process_tasks, this, &worker_tasks_[i]));
        }
        for (std::thread &thread : threads)
            thread.join();
        for (auto &tdata : thread_data_) {
            if (!tdata->error.empty())
                return tdata->error;
            count_elided_ += tdata->count_elided;
            count_duplicate_syscall_ += tdata->count_duplicate_syscall;
            count_false_syscall_ += tdata->count_false_syscall;
            count_rseq_abort_ += tdata->count_rseq_abort;
            count_rseq_side_exit_ += tdata->count_rseq_side_exit;
            earliest_trace_timestamp_ =
                std::min(earliest_trace_timestamp_, tdata->earliest_trace_timestamp);
            latest_trace_timestamp_ =
                std::max(latest_trace_timestamp_, tdata->latest_trace_timestamp);
            final_trace_instr_count_ += tdata->final_trace_instr_count;
            kernel_instr_count_ += tdata->kernel_instr_count;
            syscall_traces_converted_ += tdata->syscall_traces_converted;
            syscall_traces_conversion_failed_ += tdata->syscall_traces_conversion_failed;
            syscall_traces_non_fatal_decoding_error_count_ +=
                tdata->syscall_traces_non_fatal_decoding_error_count;
            syscall_traces_conversion_empty_ += tdata->syscall_traces_conversion_empty;
            syscall_traces_injected_ += tdata->syscall_traces_injected;
            negative_times_corrected_ += tdata->negative_times_corrected;
            non_canonical_top_bits_ += tdata->non_canonical_top_bits;
        }
    }
    error = aggregate_and_write_schedule_files();
    if (!error.empty())
        return error;
    VPRINT(1, "Omitted " UINT64_FORMAT_STRING " duplicate system calls.\n",
           count_duplicate_syscall_);
    VPRINT(1, "Omitted " UINT64_FORMAT_STRING " false system calls.\n",
           count_false_syscall_);
    VPRINT(1, "Reconstructed " UINT64_FORMAT_STRING " elided addresses.\n",
           count_elided_);
    VPRINT(1, "Adjusted " UINT64_FORMAT_STRING " rseq aborts.\n", count_rseq_abort_);
    VPRINT(1, "Adjusted " UINT64_FORMAT_STRING " rseq side exits.\n",
           count_rseq_side_exit_);
    VPRINT(1, "Trace duration %.3fs.\n",
           (latest_trace_timestamp_ - earliest_trace_timestamp_) / 1000000.0);
    VPRINT(1, "Final trace instr count: " UINT64_FORMAT_STRING ".\n",
           final_trace_instr_count_);
    VPRINT(1, "Kernel instr count " UINT64_FORMAT_STRING "\n", kernel_instr_count_);
    VPRINT(1, "System call PT traces converted " UINT64_FORMAT_STRING "\n",
           syscall_traces_converted_);
    VPRINT(1, "System call PT traces conversion failed " UINT64_FORMAT_STRING "\n",
           syscall_traces_conversion_failed_);
    VPRINT(1, "System call PT trace conversion decode errors " UINT64_FORMAT_STRING "\n",
           syscall_traces_non_fatal_decoding_error_count_);
    VPRINT(1,
           "System call PT trace conversion found empty trace " UINT64_FORMAT_STRING "\n",
           syscall_traces_conversion_empty_);
    VPRINT(1, "System call traces injected from template " UINT64_FORMAT_STRING "\n",
           syscall_traces_injected_);
    VPRINT(1, "Successfully converted %zu thread files\n", thread_data_.size());
    return "";
}

std::string
raw2trace_t::aggregate_and_write_schedule_files()
{
    if (serial_schedule_file_ == nullptr && cpu_schedule_file_ == nullptr)
        return "";
    std::string err;
    schedule_file_t sched;
    for (auto &tdata : thread_data_) {
        err = sched.merge_shard_data(tdata->sched_data);
        if (!err.empty())
            return err;
    }
    if (serial_schedule_file_ != nullptr) {
        err = sched.write_serial_file(serial_schedule_file_);
        if (!err.empty())
            return err;
    }
    if (cpu_schedule_file_ != nullptr) {
        err = sched.write_cpu_file(cpu_schedule_file_);
        if (!err.empty())
            return err;
    }
    return "";
}

/***************************************************************************
 * Block and memref handling
 */

void
raw2trace_t::update_reg_deltas(raw2trace_thread_data_t *tdata, int version, instr_t *inst,
                               reg_id_t only_reg, bool reg_remembered[DR_NUM_GPR_REGS],
                               int reg_delta[DR_NUM_GPR_REGS])
{
    // Track immediate/displacement modifications to elided base registers.
    // Since the instr summary updates occur on the elision label *before*
    // the actual instr, the summary will *not* include base reg modifications
    // by the current instr (which is what we want for a dest, and for a disp
    // we explicitly add its value separately).
    for (int i = 0; i < instr_num_dsts(inst); ++i) {
        opnd_t dst = instr_get_dst(inst, i);
        if (!opnd_is_reg(dst))
            continue;
        reg_id_t reg = reg_to_pointer_sized(opnd_get_reg(dst));
        // We do not support non-GPR base elision.
        if (reg < DR_REG_START_GPR || reg > DR_REG_STOP_GPR)
            continue;
        // Do not start tracking until we've started remembering.
        if (!reg_remembered[reg - DR_REG_START_GPR] ||
            (only_reg != DR_REG_NULL && reg != only_reg))
            continue;
        int delta;
        if (tdata->instru_offline.does_reg_write_thwart_elision(version, inst, reg,
                                                                delta)) {
            // Clear if we were eliding and hit a break in the elision chain.
            reg_delta[reg - DR_REG_START_GPR] = 0;
            reg_remembered[reg - DR_REG_START_GPR] = false;
            log(5, "Clearing reg %s delta @ " PFX "\n", get_register_name(reg),
                instr_get_app_pc(inst));
        } else {
            reg_delta[reg - DR_REG_START_GPR] += delta;
            log(5, "New reg %s delta %d @ " PFX "\n", get_register_name(reg),
                reg_delta[reg - DR_REG_START_GPR], instr_get_app_pc(inst));
        }
    }
}

bool
raw2trace_t::analyze_elidable_addresses(raw2trace_thread_data_t *tdata, uint64 modidx,
                                        uint64 modoffs, app_pc start_pc, uint instr_count)
{
    int version = get_version(tdata);
    // Old versions have no elision; we also skip memcount-based checks there
    // for simplicity.
    if (version <= OFFLINE_FILE_VERSION_NO_ELISION)
        return true;
    // Filtered and instruction-only traces have no elision; we also skip
    // memcount-based checks.
    if (TESTANY(OFFLINE_FILE_TYPE_FILTERED | OFFLINE_FILE_TYPE_DFILTERED |
                    OFFLINE_FILE_TYPE_IFILTERED | OFFLINE_FILE_TYPE_INSTRUCTION_ONLY,
                get_file_type(tdata)))
        return true;
    // We build an ilist to use identify_elidable_addresses() and fill in
    // state needed to reconstruct elided addresses.
    instrlist_t *ilist = instrlist_create(dcontext_);
    app_pc pc = start_pc;
    for (uint count = 0; count < instr_count; ++count) {
        instr_t *inst = instr_create(dcontext_);
        app_pc next_pc = decode(dcontext_, pc, inst);
        DR_ASSERT(next_pc != NULL);
        instr_set_translation(inst, pc);
        instr_set_note(inst, reinterpret_cast<void *>(static_cast<ptr_int_t>(count)));
        pc = next_pc;
        instrlist_append(ilist, inst);
    }

    int total_traced_mem_count = tdata->instru_offline.identify_elidable_addresses(
        dcontext_, ilist, version, false);
    if (!set_block_mem_count(tdata, modidx, modoffs, start_pc, instr_count,
                             total_traced_mem_count)) {
        tdata->error = "Failed to set flags for elided base address";
        return false;
    }
    if (TESTANY(OFFLINE_FILE_TYPE_NO_OPTIMIZATIONS, get_file_type(tdata))) {
        // If optimizations are enabled we're done now that we have the count.
        return true;
    }

    int reg_delta[DR_NUM_GPR_REGS] = {};
    bool reg_remembered[DR_NUM_GPR_REGS] = {};
    for (instr_t *inst = instrlist_first(ilist); inst != nullptr;
         inst = instr_get_next(inst)) {

        update_reg_deltas(tdata, version, inst, DR_REG_NULL, reg_remembered, reg_delta);

        int index, memop_index;
        bool write, needs_base;
        if (!tdata->instru_offline.label_marks_elidable(inst, &index, &memop_index,
                                                        &write, &needs_base)) {
            continue;
        }
        // There could be multiple labels for one instr (e.g., "push (%rsp)".
        instr_t *meminst = instr_get_next(inst);
        while (meminst != nullptr && instr_is_label(meminst))
            meminst = instr_get_next(meminst);
        DR_ASSERT(meminst != nullptr);
        pc = instr_get_app_pc(meminst);
        int index_in_bb =
            static_cast<int>(reinterpret_cast<ptr_int_t>(instr_get_note(meminst)));
        app_pc orig_pc = modmap_().get_orig_pc_from_map_pc(pc, modidx, modoffs);
        if (!needs_base) {
            // We still need to set the use_remember flag for rip-rel, even though it
            // does not need a prior base, because we do not elide *all* rip-rels
            // (e.g., predicated rip-rels).
            log(5, "Marking < " PFX ", " PFX "> %s #%d to as rip-rel for elision\n",
                start_pc, pc, write ? "write" : "read", memop_index);
            if (!set_instr_summary_flags(tdata, modidx, modoffs, start_pc, instr_count,
                                         index_in_bb, pc, orig_pc, write, memop_index,
                                         true /*use_remembered*/,
                                         false /*don't change "remember"*/)) {
                tdata->error = "Failed to set flags for elided base address";
                return false;
            }
            continue;
        }
        opnd_t elided_op =
            write ? instr_get_dst(meminst, index) : instr_get_src(meminst, index);
        reg_id_t base = DR_REG_NULL;
        bool got_base = tdata->instru_offline.opnd_is_elidable(elided_op, base, version);
        DR_ASSERT(got_base && base != DR_REG_NULL && base >= DR_REG_START_GPR &&
                  base <= DR_REG_STOP_GPR);
        // Find the source of the base.  It has to be the first instance when
        // walking backward, which is an assumption currently provided by
        // instru_offline_t. But, we'd like to remove that assumption, to allow
        // things like an elision chain crossing an intermediate memref w/ an index
        // reg or something. It would be cleaner to have offline_instru_t add
        // a label at the precise source of each elision so we know exactly where it is.
        // Note that this backward walk could probably be eliminated by looking for
        // the same assumption of the prior memref when updating the deltas, but
        // if we're going to rewrite this, better to eliminate the assumptions
        // by the described label scheme.
        bool update_deltas_backward = !reg_remembered[base - DR_REG_START_GPR];
        reg_remembered[base - DR_REG_START_GPR] = true;
        log(5, "For backward walk base=%s updating=%d\n", get_register_name(base),
            update_deltas_backward);
        int remember_index = -1;
        for (instr_t *prev = meminst; prev != nullptr; prev = instr_get_prev(prev)) {
            if (!instr_is_app(prev))
                continue;
            // For the first elision for any one reg, we have to update on this
            // backward walk as we didn't have reg_remembered set on the forward walk.
            // See the comment above on possibly adding a label to avoid this.
            // The delta updates are commutative so this is fine, except an elision
            // break: but we know there's isn't one between here and the source
            // or else this wouldn't be marked as an elision.
            // We start on the prior instr to avoid double-counting.
            if (update_deltas_backward && prev != meminst)
                update_reg_deltas(tdata, version, prev, base, reg_remembered, reg_delta);
            //  Use instr_{reads,writes}_memory() to rule out LEA and NOP.
            if (!instr_reads_memory(prev) && !instr_writes_memory(prev))
                continue;
            bool remember_write = false;
            int mem_count = 0;
            if (prev != meminst || write) {
                for (int i = 0; i < instr_num_srcs(prev); i++) {
                    reg_id_t prev_base;
                    if (opnd_is_memory_reference(instr_get_src(prev, i))) {
                        if (tdata->instru_offline.opnd_is_elidable(instr_get_src(prev, i),
                                                                   prev_base, version) &&
                            prev_base == base) {
                            remember_index = mem_count;
                            break;
                        }
                        ++mem_count;
                    }
                }
            }
            if (remember_index == -1 && prev != meminst) {
                mem_count = 0;
                for (int i = 0; i < instr_num_dsts(prev); i++) {
                    reg_id_t prev_base;
                    if (opnd_is_memory_reference(instr_get_dst(prev, i))) {
                        if (tdata->instru_offline.opnd_is_elidable(instr_get_dst(prev, i),
                                                                   prev_base, version) &&
                            prev_base == base) {
                            remember_index = mem_count;
                            remember_write = true;
                            break;
                        }
                        ++mem_count;
                    }
                }
            }
            if (remember_index == -1)
                continue;
            int base_delta = reg_delta[base - DR_REG_START_GPR];
            log(5,
                "Marking < " PFX ", " PFX
                "> %s #%d to use remembered base base_delta=%d\n",
                start_pc, pc, write ? "write" : "read", memop_index, base_delta);
            if (!set_instr_summary_flags(tdata, modidx, modoffs, start_pc, instr_count,
                                         index_in_bb, pc, orig_pc, write, memop_index,
                                         true /*use_remembered*/,
                                         false /*don't change "remember"*/, base_delta)) {
                tdata->error = "Failed to set flags to use remembered base for elision";
                return false;
            }
            app_pc pc_prev = instr_get_app_pc(prev);
            app_pc orig_pc_prev =
                modmap_().get_orig_pc_from_map_pc(pc_prev, modidx, modoffs);
            int index_prev =
                static_cast<int>(reinterpret_cast<ptr_int_t>(instr_get_note(prev)));
            if (!set_instr_summary_flags(
                    tdata, modidx, modoffs, start_pc, instr_count, index_prev, pc_prev,
                    orig_pc_prev, remember_write, remember_index,
                    false /*don't change "use_remembered" or "base_delta"*/,
                    true /*remember*/)) {
                tdata->error = "Failed to set flags to remember base for elision";
                return false;
            }
            log(5, "Asking <" PFX ", " PFX "> %s #%d to remember base\n", start_pc,
                pc_prev, remember_write ? "write" : "read", remember_index);
            break;
        }
        if (remember_index == -1) {
            tdata->error = "Failed to find the source of the elided base";
            return false;
        }
    }
    instrlist_clear_and_destroy(dcontext_, ilist);
    return true;
}

bool
raw2trace_t::interrupted_by_kernel_event(raw2trace_thread_data_t *tdata, uint64_t cur_pc,
                                         uint64_t cur_offs)
{
    bool is_interrupted = false;
    std::vector<offline_entry_t> &pre_read_buffer = tdata->kernel_event_lookahead;
    pre_read_buffer.clear();

    const offline_entry_t *next_entry = get_next_entry(tdata);
    while (next_entry != NULL) {
        pre_read_buffer.push_back(*next_entry);
        if (next_entry->addr.type == OFFLINE_TYPE_MEMREF ||
            next_entry->addr.type == OFFLINE_TYPE_MEMREF_HIGH) {
            next_entry = get_next_entry(tdata);
            continue;
        }

        if (next_entry->extended.type != OFFLINE_TYPE_EXTENDED) {
            break;
        }
        if (next_entry->extended.ext == OFFLINE_EXT_TYPE_MEMINFO) {
            next_entry = get_next_entry(tdata);
            continue;
        }
        if (next_entry->extended.ext == OFFLINE_EXT_TYPE_MARKER) {
            if (next_entry->extended.valueB == TRACE_MARKER_TYPE_PHYSICAL_ADDRESS ||
                next_entry->extended.valueB == TRACE_MARKER_TYPE_VIRTUAL_ADDRESS ||
                next_entry->extended.valueB ==
                    TRACE_MARKER_TYPE_PHYSICAL_ADDRESS_NOT_AVAILABLE) {
                next_entry = get_next_entry(tdata);
                continue;
            }

            // Check for interruption of the basic block in the middle by either
            // a kernel event (e.g., a signal) or DR not finishing the block
            // (e.g., on detach or some thread relocation like a synchronous flush).
            if (trace_metadata_writer_t::canonicalize_marker_type(
                    static_cast<trace_marker_type_t>(next_entry->extended.valueB)) ==
                    TRACE_MARKER_TYPE_KERNEL_EVENT ||
                next_entry->extended.valueB == TRACE_MARKER_TYPE_MIDBLOCK_END_PC) {
                bool is_kernel =
                    trace_metadata_writer_t::canonicalize_marker_type(
                        static_cast<trace_marker_type_t>(next_entry->extended.valueB)) ==
                    TRACE_MARKER_TYPE_KERNEL_EVENT;
                uintptr_t marker_val = 0;
                if (!get_marker_value(tdata, &next_entry, &marker_val)) {
                    return false;
                }
                // Check the stored PC against cur_offs or cur_pc based on version.
                int version = get_version(tdata);
                if (is_kernel && version < OFFLINE_FILE_VERSION_KERNEL_INT_PC) {
                    // We have only the offs, so we can't handle differing modules for
                    // the source and target for legacy traces.
                    if (marker_val == cur_offs)
                        is_interrupted = true;
                } else {
                    if (marker_val == cur_pc)
                        is_interrupted = true;
                }
            }
        }
        break;
    }
    // Move the entries back to the pre_read queues.
    for (auto iter = pre_read_buffer.rbegin(); iter != pre_read_buffer.rend(); ++iter)
        tdata->pre_read.push_front(*iter);
    return is_interrupted;
}

bool
raw2trace_t::append_bb_entries(raw2trace_thread_data_t *tdata,
                               const offline_entry_t *in_entry,
                               DR_PARAM_OUT bool *handled)
{
    uint instr_count = in_entry->pc.instr_count;
    const instr_summary_t *instr = nullptr;
    app_pc start_pc = modmap_().get_map_pc(in_entry->pc.modidx, in_entry->pc.modoffs);
    app_pc pc, decode_pc = start_pc;
    if (in_entry->pc.modidx == PC_MODIDX_INVALID) {
        log(3, "Appending %u instrs in bb " PFX " in generated code\n", instr_count,
            reinterpret_cast<ptr_uint_t>(
                modmap_().get_orig_pc(in_entry->pc.modidx, in_entry->pc.modoffs)));
    } else if ((in_entry->pc.modidx == 0 && in_entry->pc.modoffs == 0) ||
               modvec_()[in_entry->pc.modidx].map_seg_base == NULL) {
        if (get_version(tdata) >= OFFLINE_FILE_VERSION_ENCODINGS) {
            // This is a fatal error if this trace should have encodings.
            tdata->error = "Non-module instructions found with no encoding information.";
            return false;
        }
        //  This is a legacy trace without generated code support.
        //  A race is fine for our visible ~one-time warning at level 0.
        static volatile bool warned_once;
        if (!warned_once) {
            log(0, "WARNING: Skipping ifetch for unknown-encoding instructions\n");
            warned_once = true;
        }
        log(1, "Skipping ifetch for %u unknown-encoding instrs (idx %d, +" PIFX ")\n",
            instr_count, in_entry->pc.modidx, in_entry->pc.modoffs);
        // XXX i#2062: If we abandon this graceful skip (maybe once all legacy
        // traces have expired), we can remove the bool return value and handle the
        // memrefs in this function.
        *handled = false;
        return true;
    } else {
        log(3, "Appending %u instrs in bb " PFX " in mod %u +" PIFX " = %s\n",
            instr_count, (ptr_uint_t)start_pc, (uint)in_entry->pc.modidx,
            (ptr_uint_t)in_entry->pc.modoffs, modvec_()[in_entry->pc.modidx].path);
    }
    bool skip_icache = false;
    // This indicates that each memref has its own PC entry and that each
    // icache entry does not need to be considered a memref PC entry as well.
    // For dfiltered-only, we handle the separate PC entries in append_memref().
    bool instrs_are_separate = TESTANY(
        OFFLINE_FILE_TYPE_FILTERED | OFFLINE_FILE_TYPE_IFILTERED, get_file_type(tdata));
    bool is_instr_only_trace =
        TESTANY(OFFLINE_FILE_TYPE_INSTRUCTION_ONLY, get_file_type(tdata));
    // Cast to unsigned pointer-sized int first to avoid sign-extending.
    uint64_t cur_pc = static_cast<uint64_t>(reinterpret_cast<ptr_uint_t>(
        modmap_().get_orig_pc(in_entry->pc.modidx, in_entry->pc.modoffs)));
    // Legacy traces need the offset, not the pc.
    uint64_t cur_offs = in_entry->pc.modoffs;
    std::unordered_map<reg_id_t, addr_t> reg_vals;
    int total_mem_count = -1;
    if (instr_count == 0) {
        // L0 filtering adds a PC entry with a count of 0 prior to each memref.
        skip_icache = true;
        instr_count = 1;
        // We should have set a flag to avoid peeking forward on instr entries
        // based on OFFLINE_FILE_TYPE_FILTERED and
        // OFFLINE_FILE_TYPE_IFILTERED.
        DR_ASSERT(instrs_are_separate);
    } else {
        if (!instr_summary_exists(tdata, in_entry->pc.modidx, in_entry->pc.modoffs,
                                  start_pc, 0, decode_pc)) {
            if (!analyze_elidable_addresses(tdata, in_entry->pc.modidx,
                                            in_entry->pc.modoffs, start_pc, instr_count))
                return false;
        }
        block_summary_t *block = lookup_block_summary(tdata, in_entry->pc.modidx,
                                                      in_entry->pc.modoffs, start_pc);
        if (block == nullptr) {
            // This must be a filtered or instr-only trace.
            DR_ASSERT(instrs_are_separate || is_instr_only_trace ||
                      TESTANY(OFFLINE_FILE_TYPE_DFILTERED, get_file_type(tdata)));
        } else {
            total_mem_count = block->total_mem_count;
        }
    }
    bool expect_all_memrefs = total_mem_count >= 0;
    log(4, "expect_all_memrefs=%d total_mem_count=%d\n", expect_all_memrefs,
        total_mem_count);
    if (instrs_are_separate && instr_count != 1) {
        tdata->error = "cannot mix 0-count and >1-count";
        return false;
    }
    int consumed_memrefs = 0;
    bool interrupted = false;
    bool rseq_aborted = false;
    bool repstr_only_first_last =
        get_version(tdata) >= OFFLINE_FILE_VERSION_REPSTR_LOOP_ALL ||
        (get_version(tdata) >= OFFLINE_FILE_VERSION_REPSTR_LOOP &&
         // For filtering of any kind, including -L0_filter_until_instrs,
         // all filtered data is present and we need no special handling, whether
         // rep strings were unrolled with first-last or not (since first-last we
         // expanded online when filtering).
         !TESTANY(OFFLINE_FILE_TYPE_FILTERED | OFFLINE_FILE_TYPE_DFILTERED,
                  tdata->start_file_type));
    for (uint i = 0; i < instr_count; ++i) {
        trace_entry_t *buf_start = get_write_buffer(tdata);
        trace_entry_t *buf = buf_start;
        app_pc saved_decode_pc = decode_pc;
        app_pc orig_pc = modmap_().get_orig_pc_from_map_pc(decode_pc, in_entry->pc.modidx,
                                                           in_entry->pc.modoffs);
        // To avoid repeatedly decoding the same instruction on every one of its
        // dynamic executions, we cache the decoding in a hashtable.
        pc = decode_pc;
        log_instruction(4, decode_pc, orig_pc);
        instr = get_instr_summary(tdata, in_entry->pc.modidx, in_entry->pc.modoffs,
                                  start_pc, instr_count, i, &pc, orig_pc);
        if (instr == nullptr) {
            // We hit some error somewhere, and already reported it. Just exit the
            // loop.
            break;
        }
        if (pc <= decode_pc) {
            tdata->error = "error advancing inside block";
            return false;
        }
        if (instr->is_cti() && i != instr_count - 1) {
            tdata->error = "invalid cti";
            return false;
        }
        if (instr->is_syscall() && should_omit_syscall(tdata)) {
            accumulate_to_statistic(tdata, RAW2TRACE_STAT_FALSE_SYSCALL, 1);
            log(3, "Omitting syscall instr without subsequent number marker.\n");
            // Exit and do not append this syscall instruction.  It must be the
            // final instruction in the block; since the tracer requests callbacks
            // on all syscalls, none are inlined.
            if (i != instr_count - 1) {
                tdata->error = "syscall not last in block";
                return false;
            }
            break;
        }
        // TODO i#5934: This is a workaround for the trace invariant error triggered
        // by consecutive duplicate system call instructions. Remove this when the
        // error is fixed in the drmemtrace tracer.
        // TODO i#6102: This actually does the wrong thing for SIG_IGN interrupting
        // an auto-restart syscall; we live with that until we remove it after fixing
        // the incorrect duplicate syscall error.
        if (instr->is_syscall() &&
            get_last_pc_fallthrough_if_syscall(tdata) == orig_pc + instr->length() &&
            instr_count == 1) {
            // Also remove the syscall marker.  It could be after a timestamp+cpuid
            // pair; we're fine removing those too and having the prior timestamp
            // go with the next block.
            if (TESTANY(OFFLINE_FILE_TYPE_SYSCALL_NUMBERS, tdata->file_type)) {
                const offline_entry_t *entry = get_next_entry(tdata);
                if (entry->timestamp.type == OFFLINE_TYPE_TIMESTAMP) {
                    // We are dropping this timestamp, so it must not remain cached
                    // as the next buffer timestamp.
                    tdata->next_buffer_timestamp_us = 0;
                    entry = get_next_entry(tdata);
                    if (is_marker_type(entry, TRACE_MARKER_TYPE_CPU_ID)) {
                        entry = get_next_entry(tdata);
                    }
                }
                if (!is_marker_type(entry, TRACE_MARKER_TYPE_SYSCALL)) {
                    tdata->error = "Syscall without marker should have been removed";
                    return false;
                }
                // We've consumed these records and we just drop them.
            }
            accumulate_to_statistic(tdata, RAW2TRACE_STAT_DUPLICATE_SYSCALL, 1);
            log(3, "Found block with duplicate system call instruction. Skipping.\n");
            // Since this instr is in its own block, we're done.
            // Note that this will result in a pair of timestamp+cpu markers without
            // anything before the next timestamp+cpu pair for legacy traces w/o
            // syscall number markers.
            break;
        }
        if (!instr->is_cti()) {
            // Write out delayed branches now that we have a target.
            if (!append_delayed_branch(tdata, orig_pc))
                return false;
        }
        if (tdata->rseq_buffering_enabled_) {
            addr_t instr_pc = reinterpret_cast<addr_t>(orig_pc);
            if (tdata->rseq_past_end_) {
                if (!adjust_and_emit_rseq_buffer(tdata, instr_pc))
                    return false;
                if (!instr->is_cti()) {
                    // Write out delayed branches now that we have a target.
                    if (!append_delayed_branch(tdata, orig_pc))
                        return false;
                }
            } else if (instr_pc < tdata->rseq_start_pc_ ||
                       instr_pc >= tdata->rseq_end_pc_) {
                log(4, "Hit exit to 0x%zx during instrumented rseq run\n", orig_pc);
                if (!adjust_and_emit_rseq_buffer(tdata, instr_pc))
                    return false;
            } else {
                if (instr->is_cti()) {
                    log(4, "Remembering rseq branch %p -> %p\n", orig_pc,
                        instr->branch_target_pc());
                    tdata->rseq_branch_targets_.emplace_back(
                        orig_pc, instr->branch_target_pc(),
                        // The branch may be delayed so this index may point to
                        // markers that will precede the branch.  The using code
                        // will walk it forward to the branch.
                        static_cast<int>(tdata->rseq_buffer_.size()));
                }
                if (tdata->rseq_start_pc_ == 0) {
                    tdata->rseq_start_pc_ = instr_pc;
                }
                if (instr_pc + instr->length() == tdata->rseq_end_pc_) {
                    log(4, "Hit rseq endpoint 0x%zx @ %p\n", tdata->rseq_end_pc_,
                        orig_pc);
                    tdata->rseq_commit_pc_ = instr_pc;
                    tdata->rseq_past_end_ = true;
                    tdata->rseq_commit_idx_ =
                        static_cast<int>(tdata->rseq_buffer_.size());
                }
            }
        }
        // i#7050: remove instructions which were interrupted by a kernel event,
        // or caused a fault.
        // The trace is recording instruction retirement, premmpted instructions
        // and the corresponding memrefs, and instructions causing a fault are
        // removed.
        DR_ASSERT(!interrupted);
        interrupted = interrupted_by_kernel_event(tdata, cur_pc, cur_offs);
        // Interrupting a rep string instruction is different: it can
        // partially complete its loop.
        bool partial_interrupt =
            interrupted && instr->is_rep_string() && repstr_only_first_last;
        bool added_encoding = false;
        if (interrupted && !partial_interrupt) {
            // Insert the TRACE_MARKER_TYPE_UNCOMPLETED_INSTRUCTION marker to
            // indicate an instruction is removed from the trace because it was
            // interrupted by an asynchronous signal or caused a fault.
            // We emit the marker for a midblock exit (detach or DR transfer such as
            // synchronous flush) as well: it helps on the DR transfer, and doesn't hurt
            // on the exit as normally the exit PC is the post-syscall PC and we never
            // match it.
            log(4, "Found interruption: inserting UNCOMPLETED_INSTRUCTION marker pc=%p\n",
                decode_pc);
            trace_entry_t trace_entry;
            trace_entry.addr = 0;
            trace_entry_t *trace_entry_ptr = &trace_entry;
            if (!append_encoding(tdata, decode_pc,
                                 std::min(static_cast<size_t>(instr->length()),
                                          sizeof(trace_entry.addr)),
                                 trace_entry_ptr, &trace_entry))
                return false;
            trace_metadata_writer_t::write_marker(
                reinterpret_cast<byte *>(buf), TRACE_MARKER_TYPE_UNCOMPLETED_INSTRUCTION,
                trace_entry.addr);
            buf++;
        } else {
            bool skip_fetch = false;
            // XXX i#1729: make bundles via lazy accum until hit memref/end, if
            // we don't need encodings.
            if (instr->type() == TRACE_TYPE_INSTR_MAYBE_FETCH) {
                tdata->error = "Should never see MAYBE_FETCH records.";
                return false;
            }
            if (instr->type() == TRACE_TYPE_INSTR_REPEATED) {
                // Handle a legacy trace with an instr fetch per iteration.
                // We want it to look like the original rep string, with just one instr
                // fetch for the whole loop, instead of the drutil-expanded loop.
                // We fix up the maybe-fetch here so our offline file doesn't have to
                // rely on our own reader.
                if (!was_prev_instr_rep_string(tdata) || repstr_only_first_last) {
                    set_prev_instr_rep_string(tdata, true);
                } else {
                    log(4, "Skipping instr fetch for " PFX "\n", (ptr_uint_t)decode_pc);
                    skip_fetch = true;
                }
            } else
                set_prev_instr_rep_string(tdata, false);
            if (instr->is_syscall())
                set_last_pc_fallthrough_if_syscall(tdata, orig_pc + instr->length());
            else
                set_last_pc_fallthrough_if_syscall(tdata, 0);
            if (!skip_fetch) {
                if (!skip_icache && record_encoding_emitted(tdata, decode_pc)) {
                    if (!append_encoding(tdata, decode_pc, instr->length(), buf,
                                         buf_start))
                        return false;
                    added_encoding = true;
                }
                buf->type = instr->type();
                buf->size = (ushort)(skip_icache ? 0 : instr->length());
                buf->addr = (addr_t)orig_pc;
                ++buf;
                log(4, "Appended instr fetch for original %p\n", orig_pc);
            }
        }
        decode_pc = pc;
        if (tdata->rseq_past_end_) {
            // In case handle_rseq_abort_marker() calls
            // adjust_and_emit_rseq_buffer() we need to have written this instr to the
            // rseq buffer.
            if (!write(tdata, buf_start, buf, &saved_decode_pc, 1))
                return false;
            buf = buf_start;
        }
        // We need to interleave instrs with memrefs.
        // There is no following memref for (instrs_are_separate && !skip_icache).
        if ((!interrupted || partial_interrupt) &&
            (!instrs_are_separate || skip_icache) &&
            // Rule out OP_lea.
            (instr->reads_memory() || instr->writes_memory()) &&
            // No following memref for instruction-only trace type.
            !is_instr_only_trace) {
            if (instr->is_scatter_or_gather()) {
                if (!append_scatter_gather(tdata, instr, &buf, reg_vals,
                                           expect_all_memrefs, consumed_memrefs, orig_pc))
                    return false;
            } else if (instr->is_rep_string() && repstr_only_first_last) {
                if (!append_repstring(tdata, instr, orig_pc, &buf, reg_vals,
                                      expect_all_memrefs, consumed_memrefs,
                                      &saved_decode_pc, interrupted, added_encoding))
                    return false;
            } else if (instrs_are_separate) {
                // There is only one memref entry (each memref is after a count=0 PC
                // entry). Full info (type and size) is provided via
                // OFFLINE_EXT_TYPE_MEMINFO records, so we don't need to iterate operands.
                if (instr->num_mem_srcs() + instr->num_mem_dests() > 0) {
                    if (!append_memref(tdata, &buf, instr, instr->mem_src_at(0), false,
                                       reg_vals, nullptr, expect_all_memrefs,
                                       consumed_memrefs, orig_pc))
                        return false;
                }
            } else {
                log(4, "Walking memrefs: %d srcs, %d dsts\n", instr->num_mem_srcs(),
                    instr->num_mem_dests());
                for (uint j = 0; j < instr->num_mem_srcs(); j++) {
                    if (!append_memref(tdata, &buf, instr, instr->mem_src_at(j), false,
                                       reg_vals, nullptr, expect_all_memrefs,
                                       consumed_memrefs, orig_pc))
                        return false;
                }
                // We break before subsequent memrefs on an interrupt, though with
                // today's tracer that will never happen (i#3958).
                for (uint j = 0; !interrupted && j < instr->num_mem_dests(); j++) {
                    if (!append_memref(tdata, &buf, instr, instr->mem_dest_at(j), true,
                                       reg_vals, nullptr, expect_all_memrefs,
                                       consumed_memrefs, orig_pc))
                        return false;
                }
            }
        } else {
            // Flush memref entries. We do not try to indicate which memref
            // might have caused a fault, we omit them all along with the
            // instruction fetch.
            if (interrupted) {
                bool dfiltered =
                    TESTANY(OFFLINE_FILE_TYPE_DFILTERED, get_file_type(tdata)) &&
                    !TESTANY(OFFLINE_FILE_TYPE_FILTERED | OFFLINE_FILE_TYPE_IFILTERED,
                             get_file_type(tdata));
                const offline_entry_t *next_entry = get_next_entry(tdata);
                while (next_entry != nullptr &&
                       (next_entry->addr.type == OFFLINE_TYPE_MEMREF ||
                        next_entry->addr.type == OFFLINE_TYPE_MEMREF_HIGH ||
                        // XXX i#8109: Add test cases for interrupted meminfo
                        // and interrupted dfiltered blocks.
                        (next_entry->extended.type == OFFLINE_TYPE_EXTENDED &&
                         next_entry->extended.ext == OFFLINE_EXT_TYPE_MEMINFO) ||
                        (dfiltered &&
                         (next_entry->pc.type ==
                          OFFLINE_TYPE_PC IF_X64(
                              || in_entry->pc.type == OFFLINE_TYPE_PC_TOP_BIT)) &&
                         next_entry->pc.instr_count == 0))) {
                    next_entry = get_next_entry(tdata);
                }
                if (next_entry != nullptr)
                    unread_last_entry(tdata);
            }
        }
        // Check for rseq abort *after* the instruction.
        DR_ASSERT(!rseq_aborted);
        if (!handle_rseq_abort_marker(tdata, &buf, cur_pc, cur_offs, &rseq_aborted))
            return false;

        cur_pc += instr->length();
        cur_offs += instr->length();
        if ((size_t)(buf - buf_start) >= WRITE_BUFFER_SIZE) {
            tdata->error = "Too many entries";
            return false;
        }
        if (instr->is_cti()) {
            // In case this is the last branch prior to a thread switch, buffer it. We
            // avoid swapping threads immediately after a branch so that analyzers can
            // more easily find the branch target.  Doing this in the tracer would
            // incur extra overhead, and in the reader would be more complex and messy
            // than here (and we are ok bailing on doing this for online traces), so
            // we handle it in post-processing by delaying a thread-block-final branch
            // (and its memrefs) to that thread's next block.  This changes the
            // timestamp of the branch, which we live with. To avoid marker
            // misplacement (e.g. in the middle of a basic block), we also
            // delay markers.
            log(4, "Delaying %d entries for decode=" PIFX "\n", buf - buf_start,
                saved_decode_pc);
            if (!write_delayed_branches(tdata, buf_start, buf, saved_decode_pc,
                                        instr->branch_target_pc()))
                return false;
        } else if (buf > buf_start) {
            if (!write(tdata, buf_start, buf, &saved_decode_pc, 1))
                return false;
        }
        if (rseq_aborted || interrupted)
            break;
    }
    if (expect_all_memrefs && !interrupted && !rseq_aborted &&
        consumed_memrefs != total_mem_count) {
        tdata->error = "Failed to find expected memref count";
        log(1, "Expected %d memrefs but found %d memrefs\n", total_mem_count,
            consumed_memrefs);
        return false;
    }
    *handled = true;
    return true;
}

bool
raw2trace_t::append_scatter_gather(raw2trace_thread_data_t *tdata,
                                   const instr_summary_t *instr,
                                   DR_PARAM_INOUT trace_entry_t **buf_in,
                                   std::unordered_map<reg_id_t, addr_t> &reg_vals,
                                   bool expect_all_memrefs,
                                   DR_PARAM_OUT int &consumed_memrefs, app_pc orig_pc)
{
    // The instr should either load or store, but not both. Also,
    // it should have a single src or dest operand.
    DR_ASSERT(instr->num_mem_srcs() + instr->num_mem_dests() == 1);
    bool is_scatter = instr->num_mem_dests() == 1;
    bool reached_end_of_memrefs = false;
    // For expanded scatter/gather instrs, we do not have prior knowledge
    // of the number of store/load memrefs that will be present. So we
    // continue reading entries until we find a non-memref entry.
    // This works only because drx_expand_scatter_gather ensures that the
    // expansion has its own basic block, with no other app instr in it.
    //
    // For a contiguous scatter/gather we do know the count and
    // offsets statically and can fill in skipped memrefs if we
    // have the base address, which we do via a special record
    // read below.
    bool add_skipped_markers = false;
    addr_t base_addr = 0;
    int mem_element_size = 0;
    int element_count = 0;
    // Conservative upper bound.
    constexpr int MAX_SG_ELEMENTS = 2048;
    auto sg_buf = std::make_unique<trace_entry_t[]>(MAX_SG_ELEMENTS);
    trace_entry_t *sg_buf_cur = sg_buf.get();
    const offline_entry_t *in_entry = get_next_entry(tdata);
    if (in_entry != nullptr) {
        if (!(in_entry->extended.type == OFFLINE_TYPE_EXTENDED &&
              in_entry->extended.ext == OFFLINE_EXT_TYPE_SCATTER_GATHER_BASE)) {
            // Support older traces without such records.
            unread_last_entry(tdata);
        } else {
            add_skipped_markers = true;
            base_addr = in_entry->extended.valueA;
            opnd_t memref =
                is_scatter ? instr->mem_dest_at(0).opnd : instr->mem_src_at(0).opnd;
            if (!TESTANY(OFFLINE_FILE_TYPE_NO_OPTIMIZATIONS, get_file_type(tdata)) &&
                tdata->instru_offline.opnd_disp_is_elidable(memref, get_version(tdata))) {
                // We stored only the base reg, as an optimization.
                // This happens even with predicated instructions where we
                // don't do base reg elision.
                base_addr += opnd_get_disp(memref);
            }
            int reg_element_size = instr->scatter_gather_element_size();
            DR_ASSERT(reg_element_size > 0);
            mem_element_size = opnd_size_in_bytes(opnd_get_size(memref));
            // dr_get_vector_length() is in bits.
            element_count = dr_get_vector_length() / 8 / reg_element_size;
            // We want the sum across all vectors, if multiple: e.g.,
            // LD4H writes into 4 separate vector registers.
            int vector_count = instr->scatter_gather_vector_count();
            DR_ASSERT(vector_count > 0);
            element_count *= vector_count;
            log(4,
                "Scatter/gather skip info: base=%p reg_el_sz=%d mem_el_sz=%d "
                "el_cnt=%d (for %d vectors)\n",
                base_addr, reg_element_size, mem_element_size, element_count,
                vector_count);
        }
    }
    int memref_count = 0;
    for (; !reached_end_of_memrefs; ++memref_count) {
        // XXX: Add sanity check for max count of store/load memrefs
        // possible for a given scatter/gather instr. For now we have
        // a conservative single max.
        DR_ASSERT(memref_count < MAX_SG_ELEMENTS);
        if (!append_memref(tdata, &sg_buf_cur, instr,
                           // These memrefs were output by multiple store/load instrs in
                           // the expanded scatter/gather sequence. In raw2trace we see
                           // only the original app instr though. So we use the 0th
                           // dest/src of the original scatter/gather instr for all.
                           is_scatter ? instr->mem_dest_at(0) : instr->mem_src_at(0),
                           is_scatter, reg_vals, &reached_end_of_memrefs,
                           expect_all_memrefs, consumed_memrefs, orig_pc))
            return false;
    }
    --memref_count; // The final append_memref did not find one.
    DR_ASSERT(!add_skipped_markers || memref_count <= element_count);
    sg_buf_cur = sg_buf.get();
    trace_entry_t *buf = *buf_in;
    int element_index = 0;
    for (int memref_index = 0; memref_index < memref_count ||
         (add_skipped_markers && element_index < element_count);
         ++memref_index) {
        if (add_skipped_markers) {
            addr_t next_addr = base_addr + element_index * mem_element_size;
            log(4, "Scatter/gather el %d: next_addr=%p cur memref %d %p\n", element_index,
                next_addr, memref_index,
                memref_index < memref_count ? sg_buf_cur->addr : 0);
            while (element_index < element_count &&
                   (memref_index >= memref_count || sg_buf_cur->addr > next_addr)) {
                log(4, "Scatter/gather el %d: filling in skipped addr=%p\n",
                    element_index, next_addr);
                buf->type = TRACE_TYPE_MARKER;
                buf->size = TRACE_MARKER_TYPE_SKIPPED_MEMREF;
                buf->addr = next_addr;
                ++buf;
                ++element_index;
                next_addr = base_addr + element_index * mem_element_size;
            }
            DR_ASSERT(memref_index >= memref_count || sg_buf_cur->addr == next_addr);
        }
        if (memref_index < memref_count) {
            log(4, "Scatter/gather el %d writing memref %d %p\n", element_index,
                memref_index, sg_buf_cur->addr);
            *buf = *sg_buf_cur;
            ++buf;
            ++sg_buf_cur;
            ++element_index;
        }
    }
    DR_ASSERT(!add_skipped_markers || element_index == element_count);
    *buf_in = buf;
    return true;
}

// For non-filtered traces, we do not expand repeated string operations and
// instead store the first and last addresses. We unroll the loop here.
// The caller is responsible for not calling if filtering is enabled.
bool
raw2trace_t::append_repstring(raw2trace_thread_data_t *tdata,
                              const instr_summary_t *instr, app_pc orig_pc,
                              DR_PARAM_INOUT trace_entry_t **buf_in,
                              std::unordered_map<reg_id_t, addr_t> &reg_vals,
                              bool expect_all_memrefs, DR_PARAM_OUT int &consumed_memrefs,
                              app_pc *saved_decode_pc, bool interrupted,
                              bool added_encoding)
{
    trace_entry_t *buf_start = get_write_buffer(tdata);
    trace_entry_t *buf = *buf_in;
    bool reached_end_of_memrefs = false;
    if (TESTANY(OFFLINE_FILE_TYPE_FILTERED | OFFLINE_FILE_TYPE_DFILTERED,
                tdata->start_file_type)) {
        // All the records are present: we just need to read until they stop.
        // For multi-memref, MEMINFO records will indicate the type and this parameter
        // will be ignored, so we just need to identify the type for single-memref
        // operations.
        bool has_store = instr->num_mem_dests() > 0;
        while (!reached_end_of_memrefs) {
            // If we're nearing the size limit, write out the buffer.
            if ((size_t)(buf - buf_start) + sizeof(*buf) >= WRITE_BUFFER_SIZE) {
                if (!write(tdata, buf_start, buf, saved_decode_pc, 1))
                    return false;
                buf = buf_start;
            }
            if (!append_memref(tdata, &buf, instr, /*ignored*/ instr->mem_src_at(0),
                               has_store, reg_vals, &reached_end_of_memrefs,
                               expect_all_memrefs, consumed_memrefs, orig_pc))
                return false;
        }
        // Don't leave the buffer full as the rest of the block assumes it has space.
        if (!write(tdata, buf_start, buf, saved_decode_pc, 1))
            return false;
        *buf_in = buf_start;
        return true;
    }
    // To support elision (though we don't expect any with these instructions
    // modifying the pointers, just to be safe), it's easier to append the 2 or
    // 4 memrefs and then modify the buffer afterward, instead of peeking ahead
    // in the raw stream and handling elision ourselves.
    int num_memrefs = static_cast<int>(instr->num_mem_srcs() + instr->num_mem_dests());
    log(5, "Rep string with %d memrefs (loads=%d stores=%d) pc=%p\n", num_memrefs,
        instr->num_mem_srcs(), instr->num_mem_dests(), orig_pc);
    DR_ASSERT(num_memrefs == 1 || num_memrefs == 2);
    for (int i = 0; i < 2 * num_memrefs; ++i) {
        const instr_summary_t::memref_summary_t *memref;
        bool is_store;
        if (instr->num_mem_srcs() > 0) {
            if (num_memrefs > 1) {
                if (i == 0 || i == 2) {
                    memref = &instr->mem_src_at(0);
                    is_store = false;
                } else if (instr->num_mem_srcs() > 1) {
                    memref = &instr->mem_src_at(1);
                    is_store = false;
                } else {
                    memref = &instr->mem_dest_at(0);
                    is_store = true;
                }
            } else {
                memref = &instr->mem_src_at(0);
                is_store = false;
            }
        } else {
            memref = &instr->mem_dest_at(0);
            is_store = true;
            DR_ASSERT(num_memrefs == 1);
        }
        if (!append_memref(tdata, &buf, instr, *memref, is_store, reg_vals,
                           &reached_end_of_memrefs, expect_all_memrefs, consumed_memrefs,
                           orig_pc))
            return false;
        if (reached_end_of_memrefs) {
            // We don't fully support an unhandled fault: we're ok with post-processing
            // failing in that case.
            // XXX i#5790: We would like to support DR thread relocation mid-loop but we
            // need an event from DR for that.
            tdata->error = "Missing repstr first-last memref";
            return false;
        }
    }
    addr_t start = num_memrefs == 1 ? (buf - 2)->addr : (buf - 4)->addr;
    addr_t start_2 = num_memrefs == 1 ? 0 : (buf - 3)->addr;
    addr_t end = num_memrefs == 1 ? (buf - 1)->addr : (buf - 2)->addr;
    addr_t end_2 = num_memrefs == 1 ? 0 : (buf - 1)->addr;
    int size = (buf - 1)->size;
    bool backward = end < start;
    DR_ASSERT(!backward || end_2 == 0 || end_2 < start_2);
    // Detect a zero-iter loop or never-started loop.
    // XXX i#4914: We could try to optimize and avoid writing out any records
    // for zero-iter and try to detect that here; for now we keep it simple.
    if (start == end) {
        DR_ASSERT(num_memrefs == 1 || start_2 == end_2);
        log(4, "Empty rep string: removing memref records\n");
        if (interrupted) {
            // Also remove the instruction, as this is not a zero-iter loop but
            // instead a loop that was about to start but was interrupted by
            // a signal or exception. Replace it with a marker.
            buf = *buf_in - 1;
            DR_ASSERT(buf->type == TRACE_TYPE_INSTR_REPEATED);
            if (added_encoding) {
                rollback_last_encoding(tdata);
                --buf;
                DR_ASSERT(buf->type == TRACE_TYPE_ENCODING);
                // Rep strings never need more than one encoding record.
                DR_ASSERT((buf - 1)->type != TRACE_TYPE_ENCODING);
            }
            trace_entry_t trace_entry;
            trace_entry.addr = 0;
            trace_entry_t *trace_entry_ptr = &trace_entry;
            if (!append_encoding(tdata, *saved_decode_pc,
                                 std::min(static_cast<size_t>(instr->length()),
                                          sizeof(trace_entry.addr)),
                                 trace_entry_ptr, &trace_entry))
                return false;
            trace_metadata_writer_t::write_marker(
                reinterpret_cast<byte *>(buf), TRACE_MARKER_TYPE_UNCOMPLETED_INSTRUCTION,
                trace_entry.addr);
            *buf_in = buf + 1;
        }
        return true; // We just don't update buf_in.
    }
    log(4, "Expanding rep string loop from %p to %p (and %p to %p)\n", start, end,
        start_2, end_2);
    // Roll back the end.
    buf -= num_memrefs;
    // Unroll the loop.
    start = backward ? (start - size) : (start + size);
    start_2 = backward ? (start_2 - size) : (start_2 + size);
    while ((backward && start > end) || (!backward && start < end)) {
        // If we're nearing the size limit, write out the buffer.
        if ((size_t)(buf - buf_start) + 3 * sizeof(*buf) >= WRITE_BUFFER_SIZE) {
            if (!write(tdata, buf_start, buf, saved_decode_pc, 1))
                return false;
            buf = buf_start;
        }
        log(4, "  Adding rep string memref %p\n", start);
        // We no longer emit TRACE_TYPE_INSTR_NO_FETCH: just the loads and stores.
        buf->type = static_cast<unsigned short>(
            instr->num_mem_srcs() > 0 ? TRACE_TYPE_READ : TRACE_TYPE_WRITE);
        buf->size = static_cast<unsigned short>(size);
        buf->addr = start;
        ++buf;
        if (num_memrefs > 1) {
            log(4, "  Adding rep string memref %p\n", start_2);
            buf->type = static_cast<unsigned short>(
                instr->num_mem_srcs() > 1 ? TRACE_TYPE_READ : TRACE_TYPE_WRITE);
            buf->size = static_cast<unsigned short>(size);
            buf->addr = start_2;
            ++buf;
        }
        start = backward ? (start - size) : (start + size);
        start_2 = backward ? (start_2 - size) : (start_2 + size);
    }
    DR_ASSERT(end_2 == 0 || start_2 == end_2);
    // Don't leave the buffer full as the rest of the block assumes it has space.
    if (!write(tdata, buf_start, buf, saved_decode_pc, 1))
        return false;
    *buf_in = buf_start;
    return true;
}

// Returns true if an rseq abort happened at cur_pc.
// Outputs a kernel interrupt if this is the right location.
// Outputs any other markers observed if !instrs_are_separate, since they
// are part of this block and need to be inserted now. Inserts all
// intra-block markers (i.e., the higher level process_offline_entry() will
// never insert a marker intra-block) and all inter-block markers are
// handled at a higher level (process_offline_entry()) and are never
// inserted here.
bool
raw2trace_t::handle_rseq_abort_marker(raw2trace_thread_data_t *tdata,
                                      DR_PARAM_INOUT trace_entry_t **buf_in,
                                      uint64_t cur_pc, uint64_t cur_offs,
                                      DR_PARAM_OUT bool *rseq_aborted)
{
    // To avoid having to backtrack later, we read ahead to ensure we insert
    // an interrupt at the right place between memrefs or between instructions.
    *rseq_aborted = false;
    bool append = false;
    trace_entry_t *buf_start = get_write_buffer(tdata);
    do {
        const offline_entry_t *in_entry = get_next_entry(tdata);
        if (in_entry == nullptr)
            return true;
        append = false;
        if (in_entry->extended.type != OFFLINE_TYPE_EXTENDED ||
            in_entry->extended.ext != OFFLINE_EXT_TYPE_MARKER) {
            // Not a marker: just put it back.
            unread_last_entry(tdata);
            continue;
        }
        // The kernel markers can take two entries, so we have to read both
        // if present to get to the type.  There is support for unreading
        // both.
        uintptr_t marker_val = 0;
        if (!get_marker_value(tdata, &in_entry, &marker_val))
            return false;
        // An abort always ends a block.
        if (in_entry->extended.valueB == TRACE_MARKER_TYPE_RSEQ_ABORT) {
            // A signal/exception marker in the next entry could be at any point
            // among non-memref instrs, or it could be after this bb.
            // We check the stored PC.
            int version = get_version(tdata);
            bool at_interrupted_pc = false;
            bool legacy_rseq_rollback = false;
            if (version < OFFLINE_FILE_VERSION_KERNEL_INT_PC) {
                // We have only the offs, so we can't handle differing modules for
                // the source and target for legacy traces.
                if (marker_val == cur_offs)
                    at_interrupted_pc = true;
            } else {
                if (marker_val == cur_pc)
                    at_interrupted_pc = true;
            }
            // Support legacy traces before we added TRACE_MARKER_TYPE_RSEQ_ENTRY.  We
            // identify them by not seeing an entry before an abort.  We won't fix up
            // rseq aborts with timestamps (i#5954) nor rseq side exits (i#5953) for
            // such traces but we can at least fix up typical aborts.
            if (!tdata->rseq_ever_saw_entry_ &&
                // I-filtered don't have every instr so we can't roll back.
                !TESTANY(OFFLINE_FILE_TYPE_FILTERED | OFFLINE_FILE_TYPE_IFILTERED,
                         get_file_type(tdata))) {
                // For the older version, we will not get here for Windows
                // callbacks, the other event with a 0 modoffs, because they are
                // always between bbs.  (Unfortunately there's no simple way to
                // assert or check that here or in the tracer.)
                legacy_rseq_rollback = true;
            }
            log(4,
                "Checking whether reached signal/exception %p vs "
                "cur 0x" HEX64_FORMAT_STRING "\n",
                marker_val, cur_pc);
            if (marker_val == 0 || at_interrupted_pc || legacy_rseq_rollback) {
                log(4, "Signal/exception interrupted the bb @ %p\n", cur_pc);
                if (tdata->rseq_past_end_) {
                    addr_t rseq_abort_pc = marker_val;
                    if (!adjust_and_emit_rseq_buffer(tdata, static_cast<addr_t>(cur_pc),
                                                     rseq_abort_pc))
                        return false;
                    if (!append_delayed_branch(tdata,
                                               reinterpret_cast<app_pc>(marker_val)))
                        return false;
                }
                append = true;
                *rseq_aborted = true;
                if (legacy_rseq_rollback) {
                    // This happens on rseq native aborts, where the trace instru
                    // includes the rseq committing store before the native rseq
                    // execution hits the native abort.  Pretend the native abort
                    // happened *before* the committing store by walking the store
                    // backward.  Everything in the buffer is for the store;
                    // there should be no (other) intra-bb markers not for the store.
                    log(4, "Rolling back %d entries for rseq abort\n",
                        *buf_in - buf_start);
                    accumulate_to_statistic(tdata, RAW2TRACE_STAT_RSEQ_ABORT, 1);
                    // If we recorded and emitted an encoding we would not emit
                    // it next time and be missing the encoding so we must clear
                    // the cache for that entry.  This will only happen once
                    // for any new encoding (one synchronous signal/rseq abort
                    // per instr) so we will satisfy the one-time limit of
                    // rollback_last_encoding() (it has an assert to verify).
                    for (trace_entry_t *entry = buf_start; entry < *buf_in; ++entry) {
                        if (entry->type == TRACE_TYPE_ENCODING) {
                            rollback_last_encoding(tdata);
                            break;
                        }
                    }
                    *buf_in = buf_start;
                }
            } else {
                // Put it back (below). We do not have a problem with other markers
                // following this, because we will have to hit the correct point
                // for this interrupt marker before we hit a memref entry, avoiding
                // the danger of wanting a memref entry, seeing a marker, continuing,
                // and hitting a fatal error when we find the memref back in the
                // not-inside-a-block main loop.
            }
        } else {
            // Other than the rseq abort marker checked above, markers should be
            // only at block boundaries, as we cannot figure out where they should go
            // (and could easily insert them in the middle of this block instead
            // of between this and the next block, with implicit instructions added).
            // Thus, we do not append any other markers.
        }
        if (append) {
            byte *buf = reinterpret_cast<byte *>(*buf_in);
            buf += trace_metadata_writer_t::write_marker(
                buf, (trace_marker_type_t)in_entry->extended.valueB, marker_val);
            *buf_in = reinterpret_cast<trace_entry_t *>(buf);
            log(3, "Appended marker type %u value " PIFX "\n",
                (trace_marker_type_t)in_entry->extended.valueB, marker_val);
            // There can be many markers in a row, esp for function tracing on
            // longjmp or some other xfer that skips many post-call points.
            // But, we can't easily write the buffer out, b/c we want to defer
            // it for branches, and roll it back for rseq.
            // XXX i#4159: We could switch to dynamic storage (and update all uses
            // that assume no re-allocation), but this should be pathological so for
            // now we have a release-build failure.
            if ((size_t)(*buf_in - buf_start) >= WRITE_BUFFER_SIZE) {
                tdata->error = "Too many entries";
                return false;
            }
        } else {
            // Put it back.
            unread_last_entry(tdata);
        }
    } while (append);
    return true;
}

bool
raw2trace_t::should_omit_syscall(raw2trace_thread_data_t *tdata)
{
    if (!TESTANY(OFFLINE_FILE_TYPE_SYSCALL_NUMBERS, tdata->file_type))
        return false;
#if defined(WINDOWS) && !defined(X64)
    // For WOW64 there is a store for the "syscall" call which complicates detecting and
    // removing it.  Furthermore, instr_is_wow64_syscall() can vary whether using full DR
    // or not: i#5949.  For simplicity for now we just bail on WOW64.
    return false;
#else
    // We have 2 scenarios where we record a syscall instr yet it doesn't
    // execute right away and so there's no syscall number marker:
    // 1) An asynchronous signal arrives during the block and is delivered
    //    from dispatch before handling the syscall.
    // 2) A syscall ends a tracing window and we disable tracing before the
    //    syscall is handled.
    // In both cases, we want to just remove the syscall instr: so we remove
    // if we find no subsequent marker either immediately following or after
    // potentially multiple timestamps or non-syscall markers.
    // (For the window case there are alternatives where we try to emit
    // the marker by passing info to the pre-syscall event handler or by moving
    // the marker to the block instrumentation but these all incur more complexity
    // than this relatively simple solution.)
    const offline_entry_t *in_entry = get_next_entry(tdata);
    std::vector<offline_entry_t> saved;
    while (in_entry->timestamp.type == OFFLINE_TYPE_TIMESTAMP ||
           (in_entry->extended.type == OFFLINE_TYPE_EXTENDED &&
            in_entry->extended.ext == OFFLINE_EXT_TYPE_MARKER &&
            in_entry->extended.valueB != TRACE_MARKER_TYPE_SYSCALL)) {
        saved.push_back(*in_entry);
        in_entry = get_next_entry(tdata);
    }
    bool omit = !is_marker_type(in_entry, TRACE_MARKER_TYPE_SYSCALL);
    saved.push_back(*in_entry);
    for (auto &entry : saved) {
        queue_entry(tdata, entry);
    }
    return omit;
#endif
}

inline bool
raw2trace_t::is_marker_type(const offline_entry_t *entry, trace_marker_type_t marker_type)
{
    return entry->extended.type == OFFLINE_TYPE_EXTENDED &&
        entry->extended.ext == OFFLINE_EXT_TYPE_MARKER &&
        (entry->extended.valueB == marker_type ||
         trace_metadata_writer_t::canonicalize_marker_type(
             static_cast<trace_marker_type_t>(entry->extended.valueB)) == marker_type);
}

bool
raw2trace_t::get_marker_value(raw2trace_thread_data_t *tdata,
                              DR_PARAM_INOUT const offline_entry_t **entry,
                              DR_PARAM_OUT uintptr_t *value)
{
    uintptr_t marker_val = static_cast<uintptr_t>((*entry)->extended.valueA);
    if ((*entry)->extended.valueB == TRACE_MARKER_TYPE_SPLIT_VALUE) {
#ifdef X64
        // Keep the prior so we can unread both at once if we roll back.
        const offline_entry_t *next = get_next_entry_keep_prior(tdata);
        if (next == nullptr || next->extended.ext != OFFLINE_EXT_TYPE_MARKER) {
            tdata->error = "SPLIT_VALUE marker is not adjacent to 2nd entry";
            return false;
        }
        marker_val = (marker_val << 32) | static_cast<uintptr_t>(next->extended.valueA);
        *entry = next;
#else
        return "TRACE_MARKER_TYPE_SPLIT_VALUE unexpected for 32-bit";
#endif
    }
#ifdef X64 // 32-bit always had the absolute pc as the raw marker value.
    if (trace_metadata_writer_t::canonicalize_marker_type(
            static_cast<trace_marker_type_t>((*entry)->extended.valueB)) ==
            TRACE_MARKER_TYPE_KERNEL_EVENT ||
        (*entry)->extended.valueB == TRACE_MARKER_TYPE_RSEQ_ABORT ||
        (*entry)->extended.valueB == TRACE_MARKER_TYPE_KERNEL_XFER) {
        if (get_version(tdata) >= OFFLINE_FILE_VERSION_KERNEL_INT_PC &&
            get_version(tdata) < OFFLINE_FILE_VERSION_XFER_ABS_PC) {
            // We convert the idx:offs to an absolute PC.
            // This doesn't work for non-module-code and is thus only present in
            // legacy traces.
            kernel_interrupted_raw_pc_t raw_pc;
            raw_pc.combined_value = marker_val;
            DR_ASSERT(raw_pc.pc.modidx != PC_MODIDX_INVALID);
            app_pc pc = modvec_()[raw_pc.pc.modidx].orig_seg_base +
                (raw_pc.pc.modoffs - modvec_()[raw_pc.pc.modidx].seg_offs);
            log(3,
                "Kernel marker: converting 0x" ZHEX64_FORMAT_STRING
                " idx=" INT64_FORMAT_STRING " with base=%p to %p\n",
                marker_val, raw_pc.pc.modidx, modvec_()[raw_pc.pc.modidx].orig_seg_base,
                pc);
            marker_val = reinterpret_cast<uintptr_t>(pc);
        } // For really old, we've already marked as TRACE_ENTRY_VERSION_NO_KERNEL_PC.
    }
#endif
    *value = marker_val;
    return true;
}

bool
raw2trace_t::could_entry_be_address(offline_entry_t entry)
{
    // With Top Byte Ignore the top byte might be anything, but on our current
    // architectures the 2nd-highest byte (bits 48..55) must be canonical:
    // all 0's or all 1's.  We use the logic outlined in the comment for
    // offline_type_t to rule out other records that can appear where we
    // look for addresses by having those other types containn non-canonical
    // values in 48..55 (and all other records cannot appear where we look
    // for addresses).
    // We further handle Linear Address Masking LAM_48 by ensuring the top
    // bit matches bit 47 and either both are zero or bits 48..55 are canonical.
    char bits48_55 = (entry.combined_value >> 48) & 0xff;
#ifdef X86_64
    return !TESTANY(0x8000800000000000, entry.combined_value) || bits48_55 == 0 ||
        bits48_55 == static_cast<char>(0xff);
#else
    return bits48_55 == 0 || bits48_55 == static_cast<char>(0xff);
#endif
}

bool
raw2trace_t::append_memref(raw2trace_thread_data_t *tdata,
                           DR_PARAM_INOUT trace_entry_t **buf_in,
                           const instr_summary_t *instr,
                           instr_summary_t::memref_summary_t memref, bool write,
                           std::unordered_map<reg_id_t, addr_t> &reg_vals,
                           DR_PARAM_OUT bool *reached_end_of_memrefs,
                           bool expect_all_memrefs, DR_PARAM_OUT int &consumed_memrefs,
                           app_pc orig_pc)
{
    DR_ASSERT(!TESTANY(OFFLINE_FILE_TYPE_INSTRUCTION_ONLY, get_file_type(tdata)));
    trace_entry_t *buf = *buf_in;
    const offline_entry_t *in_entry = nullptr;
    bool have_addr = false;
    bool have_type = false;
    reg_id_t base;
    int version = get_version(tdata);
    if (memref.use_remembered_base) {
        DR_ASSERT(!TESTANY(OFFLINE_FILE_TYPE_FILTERED | OFFLINE_FILE_TYPE_IFILTERED |
                               OFFLINE_FILE_TYPE_DFILTERED,
                           get_file_type(tdata)));
        bool is_elidable =
            tdata->instru_offline.opnd_is_elidable(memref.opnd, base, version);
        DR_ASSERT(is_elidable);
        if (base == DR_REG_NULL) {
            DR_ASSERT(IF_REL_ADDRS(opnd_is_near_rel_addr(memref.opnd) ||)
                          opnd_is_near_abs_addr(memref.opnd));
            buf->addr = reinterpret_cast<addr_t>(opnd_get_addr(memref.opnd));
            log(4, "Filling in elided rip-rel addr with %p\n", buf->addr);
        } else {
            buf->addr = reg_vals[base];
            log(4, "Filling in elided addr with remembered %s: %p\n",
                get_register_name(base), buf->addr);
        }
        have_addr = true;
        accumulate_to_statistic(tdata, RAW2TRACE_STAT_COUNT_ELIDED, 1);
    }
    if (!have_addr) {
        if (memref.use_remembered_base) {
            tdata->error = "Non-elided base mislabeled to use remembered base";
            return false;
        }
        in_entry = get_next_entry(tdata);
    }
    // For non-repstring, we only expect dfiltered-but-not-ifiltered to come
    // here with 0-instr-count PC entries. For repstring first-last iter expansion
    // we come here for ifiltered as well, so look for 0-instr-count for any filtering.
    if (TESTANY(OFFLINE_FILE_TYPE_DFILTERED | OFFLINE_FILE_TYPE_FILTERED |
                    OFFLINE_FILE_TYPE_IFILTERED,
                get_file_type(tdata))) {
        if (in_entry != nullptr &&
            (in_entry->pc.type ==
             OFFLINE_TYPE_PC IF_X64(|| in_entry->pc.type == OFFLINE_TYPE_PC_TOP_BIT))) {
            // A non-zero instr-count PC entry is the start of a new block.
            if (in_entry->pc.instr_count != 0) {
                // All further memrefs for this block must have been filtered out.
                unread_last_entry(tdata);
                if (reached_end_of_memrefs != nullptr)
                    *reached_end_of_memrefs = true;
                return true;
            }
            // Otherwise, this is a 0-instr-count entry identifying which PC the
            // following address record belongs to. With filtering, some instructions
            // had their address records ommitted, in which case we just return here.
            app_pc memref_pc =
                modmap_().get_orig_pc(in_entry->pc.modidx, in_entry->pc.modoffs);
            // This next PC could be larger in this same block, or smaller or larger
            // in the next block; if not equal in any way, return.
            if (memref_pc != orig_pc) {
                log(4, "Did not yet reach next memref @%p vs instr %p\n", memref_pc,
                    orig_pc);
                unread_last_entry(tdata);
                if (reached_end_of_memrefs != nullptr)
                    *reached_end_of_memrefs = true;
                return true;
            }
            in_entry = get_next_entry(tdata);
            if (in_entry == nullptr) {
                tdata->error = "Trace ends mid-block";
                return false;
            }
        }
    }
    // At this point we expect in_entry to be an address record, or a MEMINFO record
    // for multi-address instructions.
    if (in_entry != nullptr && in_entry->extended.type == OFFLINE_TYPE_EXTENDED &&
        in_entry->extended.ext == OFFLINE_EXT_TYPE_MEMINFO) {
        // For -L0_filter we have to store the type for multi-memref instrs where
        // we can't tell which memref it is (we'll still come here for the subsequent
        // memref operands but we'll exit early in the check below).
        have_type = true;
        buf->type = in_entry->extended.valueB;
        buf->size = in_entry->extended.valueA;
        log(4, "Found type entry type %s (%d) size %d\n", trace_type_names[buf->type],
            buf->type, buf->size);
        in_entry = get_next_entry(tdata);
        if (in_entry == nullptr) {
            tdata->error = "Trace ends mid-block";
            return false;
        }
    }
    if (!have_addr &&
        (in_entry == nullptr ||
         (in_entry->addr.type != OFFLINE_TYPE_MEMREF &&
          in_entry->addr.type != OFFLINE_TYPE_MEMREF_HIGH))) {
        if (in_entry != nullptr && could_entry_be_address(*in_entry)) {
            // We've distinguished other types as documented under the
            // offline_type_t type, so we assume this is in fact an address
            // and Top Byte Ignore or Linear Address Masking is enabled in the hardware.
            // We do not clear the top bits for remember_base or recording in
            // the trace: that's left to higher abstraction levels, and we need
            // the precise value for remember_base.
            log(2, "Found non-canonical-top-byte address 0x" ZHEX64_FORMAT_STRING "\n",
                in_entry->combined_value);
            accumulate_to_statistic(tdata, RAW2TRACE_STAT_NON_CANONICAL_TOP_BITS, 1);
        } else if (expect_all_memrefs) {
            tdata->error = "Missing memref in block without predicated accesses";
            log(1,
                "Error: missing memref in block without predicated accesses "
                "(next type is 0x" ZHEX64_FORMAT_STRING "; consumed %d memrefs)\n",
                in_entry == nullptr ? 0 : in_entry->combined_value, consumed_memrefs);
            // Though we're returning a presumably fatal error, we reset the state just in
            // case the caller handles and continues.
            if (in_entry != nullptr)
                unread_last_entry(tdata);
            return false;
        } else {
            // This happens when there are predicated memrefs in the bb, or for a
            // zero-iter rep string loop, or for a multi-memref instr with -L0_filter.
            // For predicated memrefs, they could be earlier, so "instr"
            // may not itself be predicated.
            // XXX i#2015: if there are multiple predicated memrefs, our instr vs
            // data stream may not be in the correct order here.
            log(4,
                "Missing memref from predication, 0-iter repstr, filter, "
                "or reached end of memrefs output by scatter/gather seq "
                "(next type is 0x" ZHEX64_FORMAT_STRING ")\n",
                in_entry == nullptr ? 0 : in_entry->combined_value);
            if (in_entry != nullptr) {
                unread_last_entry(tdata);
            }
            if (reached_end_of_memrefs != nullptr) {
                *reached_end_of_memrefs = true;
            }
            return true;
        }
    }
    if (!have_type) {
        if (instr->is_prefetch()) {
            buf->type = instr->prefetch_type();
            buf->size = 1;
        } else if (instr->is_flush()) {
            buf->type = instr->flush_type();
            // TODO i#4398: Handle flush sizes larger than ushort.
            // TODO i#4406: Handle flush instrs with sizes other than cache line.
            buf->size = (ushort)get_cache_line_size(tdata);
        } else {
            if (write)
                buf->type = TRACE_TYPE_WRITE;
            else
                buf->type = TRACE_TYPE_READ;
            buf->size = (ushort)opnd_size_in_bytes(opnd_get_size(memref.opnd));
        }
    }
    if (!have_addr) {
        DR_ASSERT(in_entry != nullptr);
        // We take the full value, to handle low or high.
        buf->addr = (addr_t)in_entry->combined_value;
        ++consumed_memrefs;
    }
    if (memref.remember_base &&
        tdata->instru_offline.opnd_is_elidable(memref.opnd, base, version)) {
        log(5, "Remembering base " PFX " for %s\n", buf->addr, get_register_name(base));
        reg_vals[base] = buf->addr;
    }
    if (!TESTANY(OFFLINE_FILE_TYPE_NO_OPTIMIZATIONS, get_file_type(tdata)) &&
        // Scatter/gather expansion uses scalar memrefs that aren't elidable
        // (we only elide the base marker for masked elements).
        !instr->is_scatter_or_gather() &&
        tdata->instru_offline.opnd_disp_is_elidable(memref.opnd, version)) {
        // We stored only the base reg, as an optimization.
        buf->addr += opnd_get_disp(memref.opnd);
        log(5, "Added disp %d\n", opnd_get_disp(memref.opnd));
        if (memref.base_delta != 0) {
            buf->addr += memref.base_delta;
            log(5, "Added base_delta %d\n", memref.base_delta);
        }
    }
    log(4, "Appended memref type %s (%d) size %d to " PFX "\n",
        trace_type_names[buf->type], buf->type, buf->size, (ptr_uint_t)buf->addr);

#ifdef AARCH64
    // TODO i#4400: Following is a workaround to correctly represent DC ZVA in
    // offline traces. Note that this doesn't help with online traces.
    // TODO i#3339: This workaround causes us to lose the address that was present
    // in the original instruction. For re-encoding fidelity, we may want the
    // original address in the IR.
    if (instr->is_aarch64_dc_zva()) {
        buf->addr = ALIGN_BACKWARD(buf->addr, get_cache_line_size(tdata));
        buf->size = get_cache_line_size(tdata);
        buf->type = TRACE_TYPE_WRITE;
    }
#endif
    *buf_in = ++buf;
    return true;
}

bool
raw2trace_t::record_encoding_emitted(raw2trace_thread_data_t *tdata, app_pc pc)
{
    if (tdata->encoding_emitted.find_and_insert(pc) == false)
        return false;
    tdata->last_encoding_emitted = pc;
    return true;
}

// This can only be called once between calls to record_encoding_emitted()
// and only after record_encoding_emitted() returns true.
void
raw2trace_t::rollback_last_encoding(raw2trace_thread_data_t *tdata)
{
    DEBUG_ASSERT(tdata->last_encoding_emitted != nullptr);
    tdata->encoding_emitted.erase(tdata->last_encoding_emitted);
    tdata->last_encoding_emitted = nullptr;
}

bool
raw2trace_t::rollback_rseq_buffer(raw2trace_thread_data_t *tdata,
                                  int remove_start_rough_idx,
                                  // This is inclusive.
                                  int remove_end_rough_idx)
{
    // First, advance to encoding/instruction boundaries, but include any timestamp
    // in what's being removed to avoid violating branch invariants (i#5986).
    // XXX: We could try to look for a prior branch and keep the timestamp if there
    // is none but it's not worth that complexity.
    int remove_start = remove_start_rough_idx;
    while (remove_start < static_cast<int>(tdata->rseq_buffer_.size()) &&
           tdata->rseq_buffer_[remove_start].type != TRACE_TYPE_ENCODING &&
           !type_is_instr(
               static_cast<trace_type_t>(tdata->rseq_buffer_[remove_start].type)) &&
           (tdata->rseq_buffer_[remove_start].type != TRACE_TYPE_MARKER ||
            tdata->rseq_buffer_[remove_start].size != TRACE_MARKER_TYPE_TIMESTAMP))
        ++remove_start;
    int remove_end = remove_end_rough_idx;
    while (
        remove_end < static_cast<int>(tdata->rseq_buffer_.size()) &&
        (tdata->rseq_buffer_[remove_end].type == TRACE_TYPE_ENCODING ||
         type_is_instr(static_cast<trace_type_t>(tdata->rseq_buffer_[remove_end].type)) ||
         type_is_data(static_cast<trace_type_t>(tdata->rseq_buffer_[remove_end].type)) ||
         (tdata->rseq_buffer_[remove_end].type == TRACE_TYPE_MARKER &&
          (tdata->rseq_buffer_[remove_end].size == TRACE_MARKER_TYPE_TIMESTAMP ||
           tdata->rseq_buffer_[remove_end].size == TRACE_MARKER_TYPE_CPU_ID))))
        ++remove_end;
    log(4, "rseq rollback: advanced rough %d-%d to %d-%d\n", remove_start_rough_idx,
        remove_end_rough_idx, remove_start, remove_end);
    // Now find the corresponding decode_pc start index.
    // XXX: Should we merge the decode_pc field into the rseq_buffer_ to simplify
    // this, and then pull it out for write() (or have write() pull it out or
    // write every entry singly)?
    int decode_start = 0;
    for (int i = 0; i < remove_start; i++) {
        if (type_is_instr(static_cast<trace_type_t>(tdata->rseq_buffer_[i].type)))
            ++decode_start;
    }
    // Now walk to the end, erasing from the encoding cache to ensure it's emitted next
    // time.
    int decode_end = decode_start;
    for (int i = remove_start; i < remove_end; i++) {
        if (tdata->rseq_buffer_[i].type == TRACE_TYPE_ENCODING) {
            log(4, "Erasing cached encoding for %p\n",
                tdata->rseq_decode_pcs_[decode_end]);
            tdata->encoding_emitted.erase(tdata->rseq_decode_pcs_[decode_end]);
        }
        if (type_is_instr(static_cast<trace_type_t>(tdata->rseq_buffer_[i].type)))
            ++decode_end;
    }
    // If the last instruction after the rollback is a branch, delay the branch.
    if (remove_start > 0 &&
        type_is_instr_branch(
            static_cast<trace_type_t>(tdata->rseq_buffer_[remove_start - 1].type))) {
        const int last_buffer_idx = remove_start - 1;
        // Walk backwards to find all the related encodings.
        int first_encoding_idx;
        for (first_encoding_idx = last_buffer_idx - 1; first_encoding_idx >= 0;
             --first_encoding_idx) {
            if (tdata->rseq_buffer_[first_encoding_idx].type != TRACE_TYPE_ENCODING)
                break;
        }
        const app_pc instr_addr =
            reinterpret_cast<app_pc>(tdata->rseq_buffer_[last_buffer_idx].addr);
        app_pc target_pc = 0;
        for (const auto &branch : tdata->rseq_branch_targets_) {
            if (branch.pc == instr_addr) {
                target_pc = branch.target_pc;
                break;
            }
        }
        if (!write_delayed_branches(tdata, &tdata->rseq_buffer_[first_encoding_idx + 1],
                                    &tdata->rseq_buffer_[last_buffer_idx] + 1,
                                    tdata->rseq_decode_pcs_[decode_start - 1], target_pc))
            return false;
        remove_start -= last_buffer_idx - first_encoding_idx;
        decode_start--;
    }
    log(4, "Rolling back %d entries for rseq: %d-%d\n", remove_end - remove_start,
        remove_start, remove_end);
    tdata->rseq_buffer_.erase(tdata->rseq_buffer_.begin() + remove_start,
                              tdata->rseq_buffer_.begin() + remove_end);
    tdata->rseq_decode_pcs_.erase(tdata->rseq_decode_pcs_.begin() + decode_start,
                                  tdata->rseq_decode_pcs_.begin() + decode_end);
    return true;
}

bool
raw2trace_t::adjust_and_emit_rseq_buffer(raw2trace_thread_data_t *tdata, addr_t next_pc,
                                         addr_t abort_pc)
{
    if (!tdata->rseq_want_rollback_)
        return true;
    log(4, "--- Rseq region %p-%p exited at %p ---\n", tdata->rseq_start_pc_,
        tdata->rseq_end_pc_, next_pc);
    if (verbosity_ >= 4) {
        log(4, "Rseq buffer contents:\n");
        for (int i = 0; i < static_cast<int>(tdata->rseq_buffer_.size()); i++) {
            log(4, "  #%2d: type=%d, size=%d, addr=0x%zx\n", i,
                tdata->rseq_buffer_[i].type, tdata->rseq_buffer_[i].size,
                tdata->rseq_buffer_[i].addr);
        }
    }
    // We need this in the outer scope for use by write() below.
    byte encoding[MAX_ENCODING_LENGTH];

    if ((abort_pc != 0 && next_pc == abort_pc) ||
        // Old traces have the commit PC instead of the handler in the abort and
        // signal events (so not really the "next_pc" but the "exit_pc") and
        // don't have abort events on a signal aborting an rseq region.
        (!tdata->rseq_ever_saw_entry_ && next_pc == tdata->rseq_commit_pc_)) {
        // An abort.  It could have aborted earlier but we have no way of knowing
        // so we do the simplest thing and only roll back the committing store.
        log(4, "Rseq aborted\n");
        accumulate_to_statistic(tdata, RAW2TRACE_STAT_RSEQ_ABORT, 1);
        if (tdata->rseq_commit_idx_ < 0) {
            if (tdata->rseq_buffer_.empty()) {
                // This is a graceful failure: we consider this a bug to
                // have an extra abort marker but we do not want to make it
                // fatal if the buffer is empty as we can continue.
                // XXX: Add an invariant check for this.
                log(1, "Extra abort marker found");
                return true;
            }
            // Else this is an abort in the instrumented run, such as a
            // fault or signal, so no rollback is needed.
        } else {
            if (!rollback_rseq_buffer(tdata, tdata->rseq_commit_idx_,
                                      tdata->rseq_commit_idx_))
                return false;
        }
    } else if (next_pc == tdata->rseq_end_pc_) {
        // Normal fall-through of the committing store: nothing to roll back.  We give
        // up on distinguishing a side exit whose target is the end PC fall-through from
        // a completion.
        log(4, "Rseq completed normally\n");
    } else if (!tdata->rseq_past_end_ &&
               (next_pc < tdata->rseq_start_pc_ || next_pc >= tdata->rseq_end_pc_)) {
        // The instrumented execution took a side exit.
        DEBUG_ASSERT(tdata->rseq_commit_pc_ == 0);
        DEBUG_ASSERT(abort_pc == 0);
        log(4, "Rseq instrumented side exit\n");
    } else {
        log(4, "Rseq exited on the side: searching for where\n");
        accumulate_to_statistic(tdata, RAW2TRACE_STAT_RSEQ_SIDE_EXIT, 1);
        bool found_direct = false;
        bool found_skip = false;
        branch_info_t info;
        for (const auto &branch : tdata->rseq_branch_targets_) {
            if (reinterpret_cast<addr_t>(branch.target_pc) == next_pc) {
                info = branch;
                found_direct = true;
                // We do not break as we want the last such branch for a shorter
                // rollback.
            }
        }
        if (!found_direct) {
            // An indirect branch exit that we traced is impossible so the
            // only option left is a conditional that jumped over the exit.
            for (const auto &branch : tdata->rseq_branch_targets_) {
                if (branch.target_pc > branch.pc &&
                    reinterpret_cast<addr_t>(branch.target_pc) < tdata->rseq_end_pc_) {
                    // A forward branch that remains inside the region.
                    // We've skipped over something: likely a direct jump exiting
                    // the region.
                    info = branch;
                    found_skip = true;
                    break;
                }
            }
        }
        if (!found_direct && !found_skip) {
            log(4, "Failed to find rseq side exit\n");
            tdata->error = "Failed to find rseq side exit";
            return false;
        }
        log(4, "Found rseq%s side exit: %p -> %p idx=%d tid=%d\n",
            found_skip ? " skipped" : "", info.pc, info.target_pc, info.buf_idx,
            tdata->tid);
        // Walk forward to the branch itself: there may be markers (since delayed) or
        // encoding records in between.
        int post_branch = info.buf_idx;
        while (post_branch < static_cast<int>(tdata->rseq_buffer_.size()) &&
               !type_is_instr(
                   static_cast<trace_type_t>(tdata->rseq_buffer_[post_branch].type)))
            ++post_branch;
        DEBUG_ASSERT(type_is_instr_branch(
            static_cast<trace_type_t>(tdata->rseq_buffer_[post_branch].type)));
        if (found_direct) {
            // It wasn't taken in the instrumented run, but we have to make it
            // appear taken to match the actual exit.
            DEBUG_ASSERT(tdata->rseq_buffer_[post_branch].type ==
                         TRACE_TYPE_INSTR_UNTAKEN_JUMP);
            tdata->rseq_buffer_[post_branch].type = TRACE_TYPE_INSTR_TAKEN_JUMP;
        } else {
            // It was taken in the instrumented run, but we have to make it
            // appear untaken to match the actual exit.
            DEBUG_ASSERT(tdata->rseq_buffer_[post_branch].type ==
                         TRACE_TYPE_INSTR_TAKEN_JUMP);
            tdata->rseq_buffer_[post_branch].type = TRACE_TYPE_INSTR_UNTAKEN_JUMP;
        }
        int branch_size = tdata->rseq_buffer_[post_branch].size;
        ++post_branch; // Now skip instr entry itself.
        if (!rollback_rseq_buffer(tdata, post_branch, tdata->rseq_commit_idx_))
            return false;
        if (found_skip) {
            // Append a synthetic jump.  This may not match the actual exit instruction:
            // there could have been several non-branches before the exit branch; the
            // exit could be indirect; etc.  But this is the best we can readily do.
            instr_t *instr = XINST_CREATE_jump(
                dcontext_, opnd_create_pc(reinterpret_cast<app_pc>(next_pc)));
            byte *enc_next =
                instr_encode_to_copy(dcontext_, instr, encoding, info.pc + branch_size);
            instr_destroy(dcontext_, instr);
            if (enc_next == nullptr) {
                tdata->error = "Failed to encode synthetic rseq exit jump";
                return false;
            }
            trace_entry_t jump;
            jump.type = TRACE_TYPE_INSTR_DIRECT_JUMP;
            jump.addr = reinterpret_cast<addr_t>(info.pc) + branch_size;
            jump.size = static_cast<unsigned short>(enc_next - encoding);
            trace_entry_t toadd[WRITE_BUFFER_SIZE];
            bool exists =
                !record_encoding_emitted(tdata, reinterpret_cast<app_pc>(jump.addr));
            trace_entry_t *buf = toadd;
            if (!append_encoding(tdata, encoding, jump.size, buf, toadd))
                return false;
            if (exists) {
                // Uh-oh, we've already seen this PC!  We don't cache the actual
                // encoding though so we can't try to use the real instructions;
                // we don't bail because this seems like it could easily happen;
                // instead we pretend the code changed, and we throw the jump
                // encoding out so it will change back if we see this PC again.
                rollback_last_encoding(tdata);
            }
            if (delayed_branches_exist(tdata)) {
                write_delayed_branches(tdata, toadd, buf, nullptr, nullptr);
                write_delayed_branches(tdata, &jump, &jump + 1, encoding,
                                       reinterpret_cast<app_pc>(next_pc));
                log(4, "Delayed synthetic jump 0x%zx -> 0x%zx\n", jump.addr, next_pc);
            } else {
                for (trace_entry_t *e = toadd; e < buf; e++)
                    tdata->rseq_buffer_.push_back(*e);
                tdata->rseq_buffer_.push_back(jump);
                tdata->rseq_decode_pcs_.push_back(encoding);
                log(4, "Appended synthetic jump 0x%zx -> 0x%zx\n", jump.addr, next_pc);
            }
        }
    }

    tdata->rseq_buffering_enabled_ = false;

    log(4, "Writing out rseq buffer: %zd entries\n", tdata->rseq_buffer_.size());
    if (!write(tdata, &tdata->rseq_buffer_[0], &tdata->rseq_buffer_.back() + 1,
               tdata->rseq_decode_pcs_.data(), tdata->rseq_decode_pcs_.size()))
        return false;

    tdata->rseq_past_end_ = false;
    tdata->rseq_commit_pc_ = 0;
    tdata->rseq_start_pc_ = 0;
    tdata->rseq_end_pc_ = 0;
    tdata->rseq_buffer_.clear();
    tdata->rseq_commit_idx_ = -1;
    tdata->rseq_branch_targets_.clear();
    tdata->rseq_decode_pcs_.clear();

    return true;
}

raw2trace_t::block_summary_t *
raw2trace_t::lookup_block_summary(raw2trace_thread_data_t *tdata, uint64 modidx,
                                  uint64 modoffs, app_pc block_start)
{
    // There is no sentinel available for modidx+modoffs so we use block_start for that.
    if (block_start == tdata->last_decode_block_start &&
        modidx == tdata->last_decode_modidx && modoffs == tdata->last_decode_modoffs) {
        VPRINT(5, "Using last block summary " PFX " for " PFX "\n",
               tdata->last_block_summary, tdata->last_decode_block_start);
        return tdata->last_block_summary;
    }
    block_summary_t *ret = decode_cache_[tdata->worker].lookup(modidx, modoffs);
    if (ret != nullptr) {
        DEBUG_ASSERT(ret->start_pc == block_start);
        tdata->last_decode_block_start = block_start;
        tdata->last_decode_modidx = modidx;
        tdata->last_decode_modoffs = modoffs;
        tdata->last_block_summary = ret;
        VPRINT(5, "Caching last block summary " PFX " for " PFX "\n",
               tdata->last_block_summary, tdata->last_decode_block_start);
    }
    return ret;
}

raw2trace_t::block_summary_t *
raw2trace_t::create_block_summary(raw2trace_thread_data_t *tdata, uint64 modidx,
                                  uint64 modoffs, app_pc block_start, int instr_count)
{

    block_summary_t *block = new block_summary_t(block_start, instr_count);
    decode_cache_[tdata->worker].add(modidx, modoffs, block);
    VPRINT(4,
           "Created new block summary " PFX " for " PFX " modidx=" INT64_FORMAT_STRING
           " modoffs=" HEX64_FORMAT_STRING "\n",
           block, block_start, modidx, modoffs);
    tdata->last_decode_block_start = block_start;
    tdata->last_decode_modidx = modidx;
    tdata->last_decode_modoffs = modoffs;
    tdata->last_block_summary = block;
    return block;
}

bool
raw2trace_t::set_block_mem_count(raw2trace_thread_data_t *tdata, uint64 modidx,
                                 uint64 modoffs, app_pc block_start, int instr_count,
                                 int total_traced_mem_count)
{
    block_summary_t *block = lookup_block_summary(tdata, modidx, modoffs, block_start);
    if (block == nullptr) {
        block = create_block_summary(tdata, modidx, modoffs, block_start, instr_count);
    }
    block->total_mem_count = total_traced_mem_count;
    VPRINT(4,
           "Set block mem count for " PFX " modidx=" INT64_FORMAT_STRING
           " modoffs=" HEX64_FORMAT_STRING " to %d\n",
           block_start, modidx, modoffs, total_traced_mem_count);
    return true;
}

instr_summary_t *
raw2trace_t::lookup_instr_summary(raw2trace_thread_data_t *tdata, uint64 modidx,
                                  uint64 modoffs, app_pc block_start, int index,
                                  app_pc pc, DR_PARAM_OUT block_summary_t **block_summary)
{
    block_summary_t *block = lookup_block_summary(tdata, modidx, modoffs, block_start);
    if (block_summary != nullptr)
        *block_summary = block;
    if (block == nullptr)
        return nullptr;
    DEBUG_ASSERT(index >= 0 && index < static_cast<int>(block->instrs.size()));
    if (block->instrs[index].pc() == nullptr)
        return nullptr;
    DEBUG_ASSERT(pc == block->instrs[index].pc());
    return &block->instrs[index];
}

bool
raw2trace_t::instr_summary_exists(raw2trace_thread_data_t *tdata, uint64 modidx,
                                  uint64 modoffs, app_pc block_start, int index,
                                  app_pc pc)
{
    return lookup_instr_summary(tdata, modidx, modoffs, block_start, index, pc,
                                nullptr) != nullptr;
}

instr_summary_t *
raw2trace_t::create_instr_summary(raw2trace_thread_data_t *tdata, uint64 modidx,
                                  uint64 modoffs, block_summary_t *block,
                                  app_pc block_start, int instr_count, int index,
                                  DR_PARAM_INOUT app_pc *pc, app_pc orig)
{
    if (block == nullptr) {
        block = create_block_summary(tdata, modidx, modoffs, block_start, instr_count);
    }
    DEBUG_ASSERT(index >= 0 && index < static_cast<int>(block->instrs.size()));
    instr_summary_t *desc = &block->instrs[index];
    if (!instr_summary_t::construct(dcontext_, block_start, pc, orig, desc, verbosity_)) {
        WARN("Encountered invalid/undecodable instr @ idx=" INT64_FORMAT_STRING
             " offs=" INT64_FORMAT_STRING " %s",
             modidx, modoffs,
             modidx == PC_MODIDX_INVALID ? "<gencode>"
                                         : modvec_()[static_cast<size_t>(modidx)].path);
        return nullptr;
    }
    return desc;
}

const instr_summary_t *
raw2trace_t::get_instr_summary(raw2trace_thread_data_t *tdata, uint64 modidx,
                               uint64 modoffs, app_pc block_start, int instr_count,
                               int index, DR_PARAM_INOUT app_pc *pc, app_pc orig)
{
    block_summary_t *block;
    const instr_summary_t *ret =
        lookup_instr_summary(tdata, modidx, modoffs, block_start, index, *pc, &block);
    if (ret == nullptr) {
        return create_instr_summary(tdata, modidx, modoffs, block, block_start,
                                    instr_count, index, pc, orig);
    }
    *pc = ret->next_pc();
    return ret;
}

// These flags are difficult to set on construction: because one instr_t may have
// multiple flags, we'd need get_instr_summary() to take in a vector or sthg.
// Instead we set after the fact.
bool
raw2trace_t::set_instr_summary_flags(raw2trace_thread_data_t *tdata, uint64 modidx,
                                     uint64 modoffs, app_pc block_start, int instr_count,
                                     int index, app_pc pc, app_pc orig, bool write,
                                     int memop_index, bool use_remembered_base,
                                     bool remember_base, int base_delta)
{
    block_summary_t *block;
    instr_summary_t *desc =
        lookup_instr_summary(tdata, modidx, modoffs, block_start, index, pc, &block);
    if (desc == nullptr) {
        app_pc pc_copy = pc;
        desc = create_instr_summary(tdata, modidx, modoffs, block, block_start,
                                    instr_count, index, &pc_copy, orig);
    }
    if (desc == nullptr)
        return false;
    if (write) {
        desc->set_mem_dest_flags(memop_index, use_remembered_base, remember_base,
                                 base_delta);
    } else {
        desc->set_mem_src_flags(memop_index, use_remembered_base, remember_base,
                                base_delta);
    }
    return true;
}

bool
instr_summary_t::construct(void *dcontext, app_pc block_start, DR_PARAM_INOUT app_pc *pc,
                           app_pc orig_pc, DR_PARAM_OUT instr_summary_t *desc,
                           uint verbosity)
{
    struct instr_destroy_t {
        instr_destroy_t(void *dcontext, instr_t *instr)
            : dcontext(dcontext)
            , instr(instr)
        {
        }
        void *dcontext;
        instr_t *instr;
        ~instr_destroy_t()
        {
            instr_destroy(dcontext, instr);
        }
    };

    instr_t *instr = instr_create(dcontext);
    instr_destroy_t instr_collector(dcontext, instr);

    desc->pc_ = *pc;
    *pc = decode_from_copy(dcontext, *pc, orig_pc, instr);
    if (*pc == nullptr || !instr_valid(instr)) {
        return false;
    }
    if (verbosity > 4) {
        // This is called for look-ahead and look-behind too so we leave the
        // main instr disasm to log_instruction and have high verbosity here.
        instr_set_translation(instr, orig_pc);
        dr_fprintf(STDERR, "<caching for start=" PFX "> ", block_start);
        dr_print_instr(dcontext, STDERR, instr, "");
    }
    DEBUG_ASSERT(*pc > desc->pc_);
    desc->length_ = static_cast<byte>(*pc - desc->pc_);
    // XXX i#4016: On ARM calling instr_length causes the instruction to be
    // reencoded and that can change the length of a T32 instr from 4 to 2.
#ifndef ARM
    DEBUG_ASSERT(*pc - desc->pc_ == instr_length(dcontext, instr));
#endif

    desc->packed_ = 0;

    bool is_prefetch = instr_is_prefetch(instr);
    bool is_flush = instru_t::instr_is_flush(instr);
    bool reads_memory = instr_reads_memory(instr);
    bool writes_memory = instr_writes_memory(instr);

    if (reads_memory)
        desc->packed_ |= kReadsMemMask;
    if (writes_memory)
        desc->packed_ |= kWritesMemMask;
    if (is_prefetch)
        desc->packed_ |= kIsPrefetchMask;
    if (instru_t::instr_is_flush(instr))
        desc->packed_ |= kIsFlushMask;
    if (instr_is_cti(instr)) {
        desc->packed_ |= kIsCtiMask;
        if (instr_is_ubr(instr) || instr_is_cbr(instr) || instr_is_call_direct(instr))
            desc->branch_target_pc_ = opnd_get_pc(instr_get_target(instr));
    }
    // XXX i#5949: This has some OS-specific behavior that should be preserved
    // even when decoding a trace collected on a different platform.
    if (instr_is_syscall(instr))
        desc->packed_ |= kIsSyscallMask;

#ifdef AARCH64
    bool is_dc_zva = instru_t::is_aarch64_dc_zva_instr(instr);
    if (is_dc_zva)
        desc->packed_ |= kIsAarch64DcZvaMask;
#endif

#if defined(X86) || defined(AARCH64)
    if (instr_is_scatter(instr) || instr_is_gather(instr)) {
        desc->packed_ |= kIsScatterOrGatherMask;
        // TODO i#7914: Add x86 contiguous skipped memref support.
#    ifdef AARCH64
        desc->scatter_gather_element_size_ =
            static_cast<byte>(opnd_size_in_bytes(opnd_get_vector_element_size(
                instr_is_scatter(instr) ? instr_get_src(instr, 0)
                                        : instr_get_dst(instr, 0))));
        desc->scatter_gather_vector_count_ = static_cast<byte>(
            instr_is_scatter(instr) ? (instr_num_srcs(instr) - 1 /*predicate*/)
                                    : instr_num_dsts(instr));
#    endif
    }
#endif
#ifdef X86
    if (instr_is_rep_string_op(instr))
        desc->packed_ |= kIsRepStringMask;
#endif
    desc->type_ = ir_utils_t::instr_to_instr_type(instr);
    desc->prefetch_type_ = is_prefetch ? instru_t::instr_to_prefetch_type(instr) : 0;
    desc->flush_type_ = is_flush ? instru_t::instr_to_flush_type(instr) : 0;

    if (reads_memory || writes_memory) {
        for (int i = 0, e = instr_num_srcs(instr); i < e; ++i) {
            opnd_t op = instr_get_src(instr, i);
            if (opnd_is_memory_reference(op))
                desc->mem_srcs_and_dests_.push_back(memref_summary_t(op));
        }
        desc->num_mem_srcs_ = static_cast<uint8_t>(desc->mem_srcs_and_dests_.size());

        for (int i = 0, e = instr_num_dsts(instr); i < e; ++i) {
            opnd_t op = instr_get_dst(instr, i);
            if (opnd_is_memory_reference(op))
                desc->mem_srcs_and_dests_.push_back(memref_summary_t(op));
        }
    }
    return true;
}

const offline_entry_t *
raw2trace_t::get_next_entry(raw2trace_thread_data_t *tdata)
{
    // We do our own buffering to avoid performance problems for some istreams where
    // seekg is slow.  We expect just 1 entry peeked and put back the vast majority of the
    // time, but we use a vector for generality.  We expect our overall performance to
    // be i/o bound (or ISA decode bound) and aren't worried about some extra copies
    // from the vector.
    tdata->last_entry_is_split = false;
    if (!tdata->pre_read.empty()) {
        tdata->last_entry = tdata->pre_read.front();
        VPRINT(5, "Reading from queue\n");
        tdata->pre_read.pop_front();
    } else {
        if (!tdata->thread_file->read((char *)&tdata->last_entry,
                                      sizeof(tdata->last_entry)))
            return nullptr;
    }
    VPRINT(5, "[get_next_entry]: type=%d val=" HEX64_FORMAT_STRING "\n",
           // Some compilers think .addr.type is "int" while others think it's "unsigned
           // long".  We avoid dueling warnings by casting to int.
           static_cast<int>(tdata->last_entry.addr.type),
           // Cast to long to avoid Mac warning on "long long" using "long" format.
           static_cast<uint64>(tdata->last_entry.combined_value));
    return &tdata->last_entry;
}

const offline_entry_t *
raw2trace_t::get_next_entry_keep_prior(raw2trace_thread_data_t *tdata)
{
    if (tdata->last_entry_is_split) {
        // Cannot record two live split entries.
        return nullptr;
    }
    VPRINT(4, "Remembering split entry for unreading both at once\n");
    tdata->last_split_first_entry = tdata->last_entry;
    const offline_entry_t *next = get_next_entry(tdata);
    // Set this *after* calling get_next_entry as it clears the field.
    tdata->last_entry_is_split = true;
    return next;
}

void
raw2trace_t::unread_last_entry(raw2trace_thread_data_t *tdata)
{
    VPRINT(5, "Unreading last entry\n");
    tdata->pre_read.push_front(tdata->last_entry);
    if (tdata->last_entry_is_split) {
        VPRINT(4, "Unreading both parts of split entry at once\n");
        tdata->pre_read.push_front(tdata->last_split_first_entry);
        tdata->last_entry_is_split = false;
    }
}

void
raw2trace_t::queue_entry(raw2trace_thread_data_t *tdata, offline_entry_t &entry)
{
    VPRINT(5, "Queueing a given entry type=%d\n", static_cast<int>(entry.addr.type));
    tdata->pre_read.push_back(entry);
}

bool
raw2trace_t::thread_file_at_eof(raw2trace_thread_data_t *tdata)
{
    return tdata->pre_read.empty() && tdata->thread_file->eof();
}

bool
raw2trace_t::append_delayed_branch(raw2trace_thread_data_t *tdata, app_pc next_pc)
{
    // While we no longer document a guarantee that branches are delayed to make them
    // adjacent to their targets now that we have TRACE_ENTRY_VERSION_BRANCH_INFO, we
    // still use the delayed branch mechanism as it was already in place and is the
    // easiest way to implement TRACE_ENTRY_VERSION_BRANCH_INFO.  If we decide to
    // use a different implementation we should perhaps wait for all users to
    // update their clients.
    if (tdata->delayed_branch_empty_)
        return true;
    // We can't infer branch targets for filtered instructions.
    if (!TESTANY(OFFLINE_FILE_TYPE_FILTERED | OFFLINE_FILE_TYPE_IFILTERED,
                 get_file_type(tdata))) {
        // We need to transform TRACE_TYPE_INSTR_CONDITIONAL_JUMP into
        // TRACE_TYPE_INSTR_{TAKEN,UNTAKEN}_JUMP based on which side of the branch
        // was taken.  We also need to add indirect branch target markers.
        int instr_count = 0;
        for (size_t i = 0; i < tdata->delayed_branch.size(); ++i) {
            const auto &entry = tdata->delayed_branch[i];
            if (type_is_instr(static_cast<trace_type_t>(entry.type)))
                ++instr_count;
        }
        int instr_index = instr_count - 1;
        app_pc next_instr_pc = next_pc;
        if (next_instr_pc == nullptr) {
            // We don't have the PC after the final branch so we may have to remove it.
            for (int i = static_cast<int>(tdata->delayed_branch.size()) - 1; i >= 0;
                 --i) {
                auto &entry = tdata->delayed_branch[i];
                if (type_is_instr(static_cast<trace_type_t>(entry.type))) {
                    DEBUG_ASSERT(
                        type_is_instr_branch(static_cast<trace_type_t>(entry.type)));
                    if (tdata->delayed_branch_target_pcs.size() <=
                        static_cast<size_t>(instr_index)) {
                        tdata->error = "Delayed branch target vector mis-sized";
                        return false;
                    }
                    app_pc target = tdata->delayed_branch_target_pcs[instr_index];
                    next_instr_pc = reinterpret_cast<app_pc>(entry.addr);
                    if (target == nullptr ||
                        entry.type == TRACE_TYPE_INSTR_CONDITIONAL_JUMP) {
                        // This is a trace-final or window-final indirect or conditional
                        // branch but we do not have its taken/target without a subsequent
                        // instr: just delete it.
                        DEBUG_ASSERT(instr_index == instr_count - 1);
                        if (i > 0 &&
                            tdata->delayed_branch[i - 1].type == TRACE_TYPE_ENCODING) {
                            log(4, "Erasing cached encoding for %p\n",
                                tdata->delayed_branch_decode_pcs[instr_index]);
                            tdata->encoding_emitted.erase(
                                tdata->delayed_branch_decode_pcs[instr_index]);
                        }
                        int erase_from = i;
                        while (erase_from > 0 &&
                               tdata->delayed_branch[erase_from - 1].type ==
                                   TRACE_TYPE_ENCODING) {
                            --erase_from;
                        }
                        VPRINT(
                            4,
                            "Discarded %zd entries for final branch without subsequent "
                            "instr\n",
                            tdata->delayed_branch.size() - erase_from);
                        tdata->delayed_branch.erase(tdata->delayed_branch.begin() +
                                                        erase_from,
                                                    tdata->delayed_branch.end());
                        tdata->delayed_branch_decode_pcs.pop_back();
                        tdata->delayed_branch_target_pcs.pop_back();
                        --instr_count;
                        --instr_index;
                    }
                    break;
                }
            }
        }
        // Walk backward so we have the next pc for stacked branches.
        for (int i = static_cast<int>(tdata->delayed_branch.size()) - 1; i >= 0; --i) {
            auto &entry = tdata->delayed_branch[i];
            if (type_is_instr(static_cast<trace_type_t>(entry.type))) {
                DEBUG_ASSERT(type_is_instr_branch(static_cast<trace_type_t>(entry.type)));
                if (tdata->delayed_branch_target_pcs.size() <=
                    static_cast<size_t>(instr_index)) {
                    tdata->error = "Delayed branch target vector mis-sized";
                    return false;
                }
                app_pc target = tdata->delayed_branch_target_pcs[instr_index];
                // Cache entry fields before we insert any markers at entry's position.
                app_pc branch_addr = reinterpret_cast<app_pc>(entry.addr);
                trace_type_t branch_type = static_cast<trace_type_t>(entry.type);
                DEBUG_ASSERT(next_instr_pc != nullptr ||
                             (target != nullptr &&
                              entry.type != TRACE_TYPE_INSTR_CONDITIONAL_JUMP));
                if (target == nullptr) {
                    DEBUG_ASSERT(!type_is_instr_direct_branch(
                        static_cast<trace_type_t>(entry.type)));
                    trace_entry_t local[3];
                    int size = trace_metadata_writer_t::write_marker(
                        reinterpret_cast<byte *>(local), TRACE_MARKER_TYPE_BRANCH_TARGET,
                        reinterpret_cast<uintptr_t>(next_instr_pc));
                    DEBUG_ASSERT(static_cast<size_t>(size) <= sizeof(local));
                    for (int local_idx = 0;
                         local_idx < size / static_cast<int>(sizeof(local[0]));
                         ++local_idx) {
                        tdata->delayed_branch.insert(tdata->delayed_branch.begin() + i,
                                                     local[local_idx]);
                    }
                    VPRINT(4, "Inserted indirect branch target %p\n", next_instr_pc);
                } else if (entry.type == TRACE_TYPE_INSTR_CONDITIONAL_JUMP) {
                    if (target == next_instr_pc) {
                        branch_type = TRACE_TYPE_INSTR_TAKEN_JUMP;
                    } else {
                        branch_type = TRACE_TYPE_INSTR_UNTAKEN_JUMP;
                    }
                    entry.type = static_cast<unsigned short>(branch_type);
                }
                VPRINT(4,
                       "Appending delayed branch type=%d pc=%p decode=%p target=%p for "
                       "thread %d\n",
                       branch_type, branch_addr,
                       tdata->delayed_branch_decode_pcs[instr_index], target,
                       tdata->index);
                next_instr_pc = branch_addr;
                --instr_index;
            } else {
                VPRINT(4,
                       "Appending delayed branch tagalong entry type %s (%d) for thread "
                       "%d\n",
                       trace_type_names[entry.type], entry.type, tdata->index);
            }
        }
    }
    if (!tdata->delayed_branch.empty()) {
        if (!write(tdata, tdata->delayed_branch.data(),
                   tdata->delayed_branch.data() + tdata->delayed_branch.size(),
                   tdata->delayed_branch_decode_pcs.data(),
                   tdata->delayed_branch_decode_pcs.size()))
            return false;
    }
    tdata->delayed_branch.clear();
    tdata->delayed_branch_decode_pcs.clear();
    tdata->delayed_branch_target_pcs.clear();
    tdata->delayed_branch_empty_ = true;
    return true;
}

trace_entry_t *
raw2trace_t::get_write_buffer(raw2trace_thread_data_t *tdata)
{
    return tdata->out_buf.data();
}

bool
raw2trace_t::emit_new_chunk_header(raw2trace_thread_data_t *tdata)
{
    // Re-emit the last timestamp + cpu from the prior chunk.  We don't
    // need to re-emit the top-level headers to make the chunk self-contained: we'll
    // need to read them from the first chunk to find the chunk size and we can cache
    // them there.  We only re-emit the timestamp and cpu.  On a linear read, we skip
    // over these duplicated headers.
    // We can't use get_write_buffer() because we may be in the middle of
    // processing its contents.
    std::array<trace_entry_t, WRITE_BUFFER_SIZE> local_out_buf;
    byte *buf_base = reinterpret_cast<byte *>(local_out_buf.data());
    byte *buf = buf_base;
    buf += trace_metadata_writer_t::write_marker(
        buf, TRACE_MARKER_TYPE_RECORD_ORDINAL,
        static_cast<uintptr_t>(tdata->cur_chunk_ref_count));
    log(2, "Chunk #" INT64_FORMAT_STRING " ord marker " INT64_FORMAT_STRING "\n",
        tdata->chunk_count_, tdata->cur_chunk_ref_count);
    buf +=
        trace_metadata_writer_t::write_timestamp(buf, (uintptr_t)tdata->last_timestamp_);
    buf += trace_metadata_writer_t::write_marker(buf, TRACE_MARKER_TYPE_CPU_ID,
                                                 tdata->last_cpu_);
    if ((uint)(buf - buf_base) >= WRITE_BUFFER_SIZE) {
        tdata->error = "Too many entries";
        return false;
    }
    // We write directly to avoid recursion issues; these duplicated headers do not
    // need to go into the schedule file.
    if (!tdata->out_file->write((char *)buf_base, buf - buf_base)) {
        tdata->error = "Failed to write to output file";
        return false;
    }
    // These didn't go through tdata->memref_counter but all 3 should be invisible
    // so we don't want to increment cur_chunk_ref_count.
    return true;
}

bool
raw2trace_t::open_new_chunk(raw2trace_thread_data_t *tdata)
{
    if (tdata->out_archive == nullptr) {
        tdata->error = "Archive file was not specified";
        return false;
    }

    log(1, "Creating new chunk #" INT64_FORMAT_STRING " for thread %d\n",
        tdata->chunk_count_, tdata->tid);

    if (tdata->chunk_count_ != 0) {
        // We emit a chunk footer so we can identify truncation.
        std::array<trace_entry_t, WRITE_BUFFER_SIZE> local_out_buf;
        byte *buf_base = reinterpret_cast<byte *>(local_out_buf.data());
        byte *buf = buf_base;
        buf += trace_metadata_writer_t::write_marker(
            buf, TRACE_MARKER_TYPE_CHUNK_FOOTER,
            static_cast<uintptr_t>(tdata->chunk_count_ - 1));
        if ((uint)(buf - buf_base) >= WRITE_BUFFER_SIZE) {
            tdata->error = "Too many entries";
            return false;
        }
        if (!tdata->out_file->write((char *)buf_base, buf - buf_base)) {
            tdata->error = "Failed to write to output file";
            return false;
        }
        // This didn't go through tdata->memref_counter so we manually add.
        tdata->cur_chunk_ref_count += (buf - buf_base) / sizeof(trace_entry_t);
    }

    std::ostringstream stream;
    // Ensure we have enough digits (xref i#7474).
    uint64_t val = tdata->chunk_count_;
    int digits = 0;
    while (val > 0) {
        ++digits;
        val /= 10;
    }
    if (digits > TRACE_CHUNK_SUFFIX_WIDTH) {
        tdata->error = "Chunk count " + std::to_string(tdata->chunk_count_) +
            " exceeds max " + std::to_string(TRACE_CHUNK_SUFFIX_WIDTH) +
            " digits in component names";
        return false;
    }
    stream << TRACE_CHUNK_PREFIX << std::setfill('0')
           << std::setw(TRACE_CHUNK_SUFFIX_WIDTH) << tdata->chunk_count_;
    tdata->error = tdata->out_archive->open_new_component(stream.str());
    if (!tdata->error.empty())
        return false;
    tdata->cur_chunk_instr_count = 0;
    ++tdata->chunk_count_;
    if (tdata->chunk_count_ == 1) {
        return true;
    }

    if (!emit_new_chunk_header(tdata))
        return false;

    // We need to clear the encoding cache so that each chunk is self-contained
    // and repeats all encodings used inside it.
    tdata->encoding_emitted.clear();
    tdata->last_encoding_emitted = nullptr;
    // Similarly, reset per-chunk v2p tracking and enable repeating for raw markers.
    tdata->v2p->start_new_chunk();

    return true;
}

bool
raw2trace_t::append_encoding(raw2trace_thread_data_t *tdata, app_pc pc,
                             size_t instr_length, trace_entry_t *&buf,
                             trace_entry_t *buf_start)
{
    size_t size_left = instr_length;
    size_t offs = 0;
#ifdef ARM
    // Remove any Thumb LSB.
    pc = dr_app_pc_as_load_target(DR_ISA_ARM_THUMB, pc);
#endif
    do {
        buf->type = TRACE_TYPE_ENCODING;
        buf->size =
            static_cast<unsigned short>(std::min(size_left, sizeof(buf->encoding)));
        memcpy(buf->encoding, pc + offs, buf->size);
        if (buf->size < sizeof(buf->encoding)) {
            // We don't have to set the rest to 0 but it is nice.
            memset(buf->encoding + buf->size, 0, sizeof(buf->encoding) - buf->size);
        }
        log(4, "Appended encoding entry for %p sz=%zu 0x%08x...\n", pc, buf->size,
            *(int *)buf->encoding);
        offs += buf->size;
        size_left -= buf->size;
        ++buf;
        if (static_cast<size_t>(buf - buf_start) >= WRITE_BUFFER_SIZE) {
            tdata->error = "Too many entries for write buffer";
            return false;
        }
    } while (size_left > 0);
    return true;
}

bool
raw2trace_t::write_instr_with_post_chunk_encodings(raw2trace_thread_data_t *tdata,
                                                   const trace_entry_t *instr,
                                                   app_pc decode_pc,
                                                   const trace_entry_t *branch_target)
{
    trace_entry_t entries[WRITE_BUFFER_SIZE];
    trace_entry_t *buf = entries;
    log(4, "Adding post-chunk-boundary encoding entry for decode=%p app=%p\n", decode_pc,
        instr->addr);
    if (branch_target != nullptr)
        *buf++ = *branch_target;
    if (!append_encoding(tdata, decode_pc, instr->size, buf, entries))
        return false;
    if (static_cast<size_t>(buf - entries) + 1 > WRITE_BUFFER_SIZE) {
        tdata->error = "Post-chunk encoding buffer overflow";
        return false;
    }
    *buf++ = *instr;
    return write_with_v2p_markers(tdata, entries, buf);
}

void
raw2trace_t::observe_entry_output(raw2trace_thread_data_t *tls,
                                  const trace_entry_t *entry)
{
    // Nothing to do for us: this is for subclasses.
}

// Loads timestamped kernel tracefs mapping events from v2p_file_ and sorts
// them chronologically so post-processing can replay them alongside thread time.
std::string
raw2trace_t::read_v2p_file()
{
    v2p_tracefs_events_.clear();
    if (v2p_file_ == nullptr)
        return "";
    if (!*v2p_file_)
        return "Failed to read v2p stream";

    // Upper bound on the number of pages covered by one event, used to reject
    // corrupt logs. A single mapping event covers at most one huge page: this bound
    // is the number of base pages in the largest huge pages on x86-64 and AArch64
    // (a 1GB huge page of 4KB base pages or a 16GB huge page of 64KB base pages).
    static constexpr uint64_t MAX_EVENT_PAGE_COUNT = 1ULL << 18;

    // Read binary tracefs events and verify the trailing V2P_TRACEFS_EVENT_END
    // sentinel so truncated logs produce a warning.
    bool saw_end = false;
    v2p_tracefs_event_t ev = {};
    while (v2p_file_->read(reinterpret_cast<char *>(&ev), sizeof(ev))) {
        switch (ev.type) {
        case V2P_TRACEFS_EVENT_MAP:
        // XXX i#8290: Currently applies base-page v2p translation markers; will emit
        // huge-page markers once TRACE_MARKER_TYPE_PHYSICAL_ADDRESS_HUGE is added.
        case V2P_TRACEFS_EVENT_MAP_HUGE:
            if (ev.page_count == 0) {
                return "Invalid V2P_TRACEFS_EVENT_MAP entry with page count of 0 in v2p "
                       "stream";
            }
            if (ev.page_count > MAX_EVENT_PAGE_COUNT) {
                return "Invalid V2P_TRACEFS_EVENT_MAP entry with page count of " +
                    std::to_string(ev.page_count) + " in v2p stream";
            }
            v2p_tracefs_events_.push_back(ev);
            break;
        case V2P_TRACEFS_EVENT_END: saw_end = true; break;
        case V2P_TRACEFS_EVENT_INVALID:
        default:
            return "Invalid event type " +
                std::to_string(static_cast<uint32_t>(ev.type)) + " in v2p stream";
        }
    }

    // Sort chronologically (stable_sort preserves ring-buffer order on ties).
    std::stable_sort(v2p_tracefs_events_.begin(), v2p_tracefs_events_.end(),
                     [](const v2p_tracefs_event_t &a, const v2p_tracefs_event_t &b) {
                         return a.timestamp_us < b.timestamp_us;
                     });
    if (!saw_end) {
        WARN("v2p stream (%s) is missing its END sentinel (truncated log)",
             DRMEMTRACE_V2P_LOG_FILENAME);
    }
    return "";
}

/***************************************************************************
 * Tracefs Virtual-to-Physical Marker Reconstruction
 *
 * Every raw trace buffer begins with an opening timestamp t1 (append_unit_header())
 * and ends with a closing timestamp t2 (clean_call() appends t2 on full buffers and
 * exit_thread_io() appends t2 on a thread's final buffer when -enable_v2p_tracefs is
 * active). Syscalls and signals also emit timestamps mid-buffer. However, instructions
 * inside [t1, t2] carry no per-instruction timestamps, so we do not know the exact
 * instruction inside [t1, t2] where an asynchronous kernel tracefs mapping event
 * occurred. We bound event placement using two rules:
 *
 * 1. Unmapped pages (first-touch demand faults): When an instruction inside [t1, t2]
 *    accesses a virtual page missing from v2p_ (assuming no illegal accesses to unmapped
 *    memory), that access bounds the latest point at which the page's mapping could have
 *    been established. When such a miss happens, we read ahead on demand in the thread's
 *    raw stream to find the next buffer timestamp t2 (next_buffer_timestamp_us) rather
 *    than pre-scanning every buffer upfront, and look for the next v2p event covering
 *    that page with timestamp_us <= t2 (with some tolerance for clock-jitter matching
 *    NEGATIVE_TIME_CORRECT_THRESHOLD_US). Because v2p_tracefs_events_ is globally sorted
 *    by timestamp, if such a v2p event exists at index i, every unapplied mapping event
 *    before i happened even earlier. We therefore immediately apply all unapplied events
 *    from event_idx_ up through i to v2p_ and advance event_idx_ to i + 1. If there is no
 *    v2p event before t2 that covers this page, we record a non-page-aligned sentinel in
 *    v2p_, mark the page in pages_marked_in_chunk_, and emit
 *    TRACE_MARKER_TYPE_PHYSICAL_ADDRESS_NOT_AVAILABLE once per chunk until a later v2p
 *    event establishes a mapping for that page.
 *
 * 2. Already-mapped pages (background Transparent Huge Page collapses and
 *    Copy-on-Write faults): When crossing t1, we advance v2p_ through all mapping events
 *    with timestamp_us <= t1. Any mid-buffer remapping of a virtual page already present
 *    in v2p_ (t1 < timestamp_us <= t2) is applied when we reach t2 at the end of that
 *    buffer (unless an unmapped page fault above forces us to advance past it sooner).
 *
 *    The maximum drift in when a v2p event occurs and when it is placed in the trace is
 *    the time it took to collect one trace buffer, so this algorithm works well when a
 *    single raw trace buffer is small relative to the whole program. For now we accept
 *    a single buffer as a reasonable amount of slack. The timing of certain events like
 *    background khugepaged THP collapse behavior is inherently non-deterministic anyway,
 *    so it may be fine to not have "perfect" accuracy here. Note that since timestamps
 *    differ across threads, this design could result in different threads having
 *    effectively different page tables. Worth further study if it affects simulation
 *    results downstream.
 */

// Subclass of virtual2physical_injector_t that reconstructs virtual-to-physical markers
// from raw2trace_t::v2p_tracefs_events_ instead of repeating raw -use_physical markers.
// Updates v2p_ from timestamped kernel events and delegates marker emission (and
// TRACE_MARKER_TYPE_PAGE_SIZE handling) to the parent class.
class raw2trace_t::v2p_tracefs_injector_t : public virtual2physical_injector_t {
public:
    v2p_tracefs_injector_t(raw2trace_t *raw2trace, raw2trace_thread_data_t *tdata)
        : raw2trace_(raw2trace)
        , tdata_(tdata)
    {
        // Enable marker emission from the initial chunk; the base class only repeats
        // starting at chunk 2.
        start_new_chunk();
    }

    // Processes one outgoing trace record: updates timestamps and held-back instruction
    // prefixes, advances v2p_ through v2p_tracefs_events_, resolves any unmapped page(s)
    // via lookahead in [&record + 1, buf_end), and delegates marker emission to
    // virtual2physical_injector_t::process_record(). When v2p_insertion_point is
    // non-null, sets *v2p_insertion_point to the start of the instruction group (or
    // &record) before which any returned translation markers should be written.
    std::string
    process_record(const trace_entry_t &record,
                   std::vector<trace_entry_t> &translations_to_add,
                   const trace_entry_t *buf_end = nullptr,
                   const trace_entry_t **v2p_insertion_point = nullptr) override
    {
        trace_type_t type = static_cast<trace_type_t>(record.type);
        // Defer pre-instruction encoding and branch-target prefix entries. Hold back
        // [ENCODING*, BRANCH_TARGET?] prefixes in instr_prefix_start_ so translation
        // markers are emitted before the whole instruction group rather than
        // splitting it.
        if (type == TRACE_TYPE_ENCODING ||
            (type == TRACE_TYPE_MARKER &&
             record.size == TRACE_MARKER_TYPE_BRANCH_TARGET)) {
            if (instr_prefix_start_ == nullptr)
                instr_prefix_start_ = &record;
            // Do not keep a pointer into this buffer past its end.
            if (buf_end != nullptr && &record + 1 == buf_end)
                instr_prefix_start_ = nullptr;
            return "";
        }

        const trace_entry_t *insertion_point =
            instr_prefix_start_ != nullptr ? instr_prefix_start_ : &record;
        instr_prefix_start_ = nullptr;

        if (type == TRACE_TYPE_MARKER && record.size == TRACE_MARKER_TYPE_TIMESTAMP) {
            if (record.addr > last_timestamp_)
                last_timestamp_ = record.addr;
            return "";
        }
        if (type == TRACE_TYPE_MARKER && record.size == TRACE_MARKER_TYPE_PAGE_SIZE) {
            return virtual2physical_injector_t::process_record(record,
                                                               translations_to_add);
        }

        // Only address-carrying instruction fetches (excluding zero-size PC-only
        // i-filtered instructions) and data memrefs need markers. Initial header
        // entries such as HEADER, THREAD, and PID return early before page_size_ is
        // needed.
        if (!type_has_address(type) || (type_is_instr(type) && record.size == 0))
            return "";

        if (page_size_ == 0 || !IS_POWER_OF_2(page_size_))
            return "Missing or invalid page size marker for v2p reconstruction";

        if (v2p_insertion_point != nullptr)
            *v2p_insertion_point = insertion_point;

        // Apply all mapping events up to the current trace timestamp t1.
        while (event_idx_ < raw2trace_->v2p_tracefs_events_.size() &&
               raw2trace_->v2p_tracefs_events_[event_idx_].timestamp_us <=
                   last_timestamp_) {
            apply_v2p_tracefs_event(raw2trace_->v2p_tracefs_events_[event_idx_++]);
        }

        // Collect markers for the base address and any additional spanned pages
        // (looking up the next buffer timestamp on demand if a page misses in v2p_).
        const trace_entry_t *lookahead_start = buf_end != nullptr ? &record + 1 : nullptr;
        std::string error = add_translation_marker_for_addr(record, lookahead_start,
                                                            buf_end, translations_to_add);
        if (!error.empty())
            return error;

        // Only accesses larger than 1 byte can span multiple pages; this also avoids
        // subtracting 1 from size == 0 on records such as large instruction flushes.
        if (record.size > 1) {
            addr_t last_byte_addr = record.addr + record.size - 1;
            // Skip spanned pages if addr + size - 1 wrapped around the address space.
            if (last_byte_addr >= record.addr) {
                uint64_t last_page = ALIGN_BACKWARD(last_byte_addr, page_size_);
                for (uint64_t p = ALIGN_BACKWARD(record.addr, page_size_); p < last_page;
                     p += page_size_) {
                    trace_entry_t spanned = record;
                    spanned.addr = static_cast<addr_t>(p + page_size_);
                    error = add_translation_marker_for_addr(spanned, lookahead_start,
                                                            buf_end, translations_to_add);
                    if (!error.empty())
                        return error;
                }
            }
        }
        return "";
    }

private:
    // Applies all contiguous page mappings covered by event to v2p_ and removes any
    // updated virtual pages from pages_marked_in_chunk_ so their new physical frame
    // will be emitted on next access.
    void
    apply_v2p_tracefs_event(const v2p_tracefs_event_t &event)
    {
        // A zero page size would apply every page of the event to its first page.
        DR_ASSERT(page_size_ != 0);
        for (uint64_t i = 0; i < event.page_count; ++i) {
            uint64_t vpage = event.vaddr + i * page_size_;
            uint64_t ppage = event.paddr + i * page_size_;
            auto it = v2p_.find(vpage);
            if (it == v2p_.end() || it->second != ppage) {
                v2p_[vpage] = ppage;
                pages_marked_in_chunk_.erase(vpage);
            }
        }
    }

    // Looks up the physical frame for record.addr in v2p_. Appends the corresponding
    // translation marker(s) to translations_to_add when vpage is not yet recorded in
    // pages_marked_in_chunk_. If no translation is found for record.addr's page in v2p_,
    // we scan v2p_tracefs_events_ up to the next buffer timestamp for an event covering
    // that page. This also allows us to apply all other not-yet-applied v2p events
    // preceding it.
    std::string
    add_translation_marker_for_addr(const trace_entry_t &record,
                                    const trace_entry_t *lookahead_start,
                                    const trace_entry_t *lookahead_end,
                                    std::vector<trace_entry_t> &translations_to_add)
    {
        static constexpr uint64_t CLOCK_JITTER_TOLERANCE_US = 10;

        const uint64_t vpage = ALIGN_BACKWARD(record.addr, page_size_);
        if (pages_marked_in_chunk_.find(vpage) != pages_marked_in_chunk_.end())
            return "";

        if (v2p_.find(vpage) == v2p_.end()) {
            // vpage is not yet in v2p_: find the next v2p event covering vpage before the
            // buffer's closing timestamp (with some tolerance for clock-jitter) and
            // immediately apply all not-yet-applied mapping events up through that event.
            const uint64_t next_timestamp_us = raw2trace_->get_next_buffer_timestamp(
                tdata_, lookahead_start, lookahead_end, last_timestamp_);
            const uint64_t max_ts =
                (next_timestamp_us > UINT64_MAX - CLOCK_JITTER_TOLERANCE_US)
                ? UINT64_MAX
                : (next_timestamp_us + CLOCK_JITTER_TOLERANCE_US);
            bool found = false;
            for (size_t i = event_idx_; i < raw2trace_->v2p_tracefs_events_.size(); ++i) {
                const v2p_tracefs_event_t &ev = raw2trace_->v2p_tracefs_events_[i];
                if (ev.timestamp_us > max_ts)
                    break;
                if (vpage >= ev.vaddr &&
                    (vpage - ev.vaddr) / page_size_ < ev.page_count) {
                    while (event_idx_ <= i) {
                        apply_v2p_tracefs_event(
                            raw2trace_->v2p_tracefs_events_[event_idx_++]);
                    }
                    found = true;
                    break;
                }
            }
            if (!found) {
                // Cache the non-page-aligned sentinel so repeated accesses avoid
                // redundant lookahead scans until a later mapping event overwrites it.
                v2p_[vpage] = NO_PHYS_SENTINEL;
            }
        }

        // Delegate marker emission to the base class, preserving the within-page offset
        // required by invariant_checker.
        return virtual2physical_injector_t::process_record(record, translations_to_add);
    }

    raw2trace_t *raw2trace_;
    raw2trace_thread_data_t *tdata_;
    // Next unapplied index in raw2trace_->v2p_tracefs_events_.
    size_t event_idx_ = 0;
    // Latest trace timestamp observed in output order (independent of
    // tdata_->last_timestamp_, which raw2trace may advance ahead of output).
    uint64_t last_timestamp_ = 0;
    // Start of a held-back [ENCODING*, BRANCH_TARGET?] prefix group in the active buffer.
    const trace_entry_t *instr_prefix_start_ = nullptr;
};

void
raw2trace_t::init_v2p_tracefs_injectors()
{
    for (auto &tdata : thread_data_) {
        tdata->v2p = std::make_unique<v2p_tracefs_injector_t>(this, tdata.get());
    }
}

// Reads ahead on demand in tdata's raw offline stream up to the next
// OFFLINE_TYPE_TIMESTAMP (typically the closing timestamp at the end of the current
// buffer or an earlier syscall/signal timestamp, falling back to
// tdata->last_timestamp_ if a truncated trace ends without a closing timestamp) and
// stores it in tdata->next_buffer_timestamp_us. We buffer entries read in this
// function in tdata->pre_read so normal decoding still processes them in order.
void
raw2trace_t::peek_next_buffer_timestamp(raw2trace_thread_data_t *tdata)
{
    // First check entries already buffered in pre_read without consuming them.
    for (const offline_entry_t &e : tdata->pre_read) {
        // Tagged addresses (AArch64 TBI, AMD UAI, Intel LAM) can have top bits
        // matching OFFLINE_TYPE_TIMESTAMP on 64-bit. Use !could_entry_be_address()
        // to rule them out (see offline_type_t in trace_entry.h).
        if (e.timestamp.type == OFFLINE_TYPE_TIMESTAMP &&
            IF_X64_ELSE(!could_entry_be_address(e), true)) {
            tdata->next_buffer_timestamp_us = e.timestamp.usec;
            return;
        }
    }

    // Otherwise read ahead up to the next raw timestamp (or EOF). We buffer
    // entries read here in tdata->pre_read so normal decoding still processes
    // them in order.
    const offline_entry_t saved_last = tdata->last_entry;
    const bool saved_is_split = tdata->last_entry_is_split;
    const offline_entry_t saved_split_first = tdata->last_split_first_entry;

    std::vector<offline_entry_t> lookahead(tdata->pre_read.begin(),
                                           tdata->pre_read.end());
    tdata->pre_read.clear();

    uint64_t found_timestamp = tdata->last_timestamp_;
    for (;;) {
        const offline_entry_t *next = get_next_entry(tdata);
        if (next == nullptr)
            break;
        lookahead.push_back(*next);
        if (next->timestamp.type == OFFLINE_TYPE_TIMESTAMP &&
            IF_X64_ELSE(!could_entry_be_address(*next), true)) {
            found_timestamp = next->timestamp.usec;
            break;
        }
    }

    tdata->pre_read.assign(lookahead.begin(), lookahead.end());
    tdata->last_entry = saved_last;
    tdata->last_entry_is_split = saved_is_split;
    tdata->last_split_first_entry = saved_split_first;
    tdata->next_buffer_timestamp_us = found_timestamp;
}

// Returns the first trace timestamp in [start, end), or tdata->last_timestamp_ if
// raw2trace already advanced past cur_timestamp_us ahead of output order, or reads ahead
// on demand in tdata's raw offline stream.
uint64_t
raw2trace_t::get_next_buffer_timestamp(raw2trace_thread_data_t *tdata,
                                       const trace_entry_t *start,
                                       const trace_entry_t *end,
                                       uint64_t cur_timestamp_us)
{
    for (const trace_entry_t *jt = start; jt < end; ++jt) {
        if (jt->type == TRACE_TYPE_MARKER && jt->size == TRACE_MARKER_TYPE_TIMESTAMP)
            return jt->addr;
    }
    if (tdata->last_timestamp_ > cur_timestamp_us)
        return tdata->last_timestamp_;
    if (tdata->next_buffer_timestamp_us == 0)
        peek_next_buffer_timestamp(tdata);
    return tdata->next_buffer_timestamp_us;
}

// Writes converted trace entries in [start, end) to tdata->out_file, injecting
// virtual-to-physical translation markers from v2p_tracefs_events_ (when a v2p tracefs
// file is provided) or repeating raw -use_physical markers across archive chunk
// boundaries.
bool
raw2trace_t::write_with_v2p_markers(raw2trace_thread_data_t *tdata,
                                    const trace_entry_t *start, const trace_entry_t *end,
                                    const trace_entry_t *lookahead_end)
{
    // We currently detect tracefs-based v2p marker injection by the presence of a
    // v2p file.
    const bool use_v2p_tracefs = (v2p_file_ != nullptr);
    if (use_v2p_tracefs && tdata->has_v2p) {
        tdata->error = "Combining raw physical address markers with a v2p tracefs "
                       "file is not supported";
        return false;
    }
    if (use_v2p_tracefs || (tdata->out_archive != nullptr && tdata->has_v2p)) {
        const trace_entry_t *timestamp_lookahead_end =
            lookahead_end != nullptr ? lookahead_end : end;
        // Process and inject/repeat v2p markers.
        // It is easier here than to try to insert at every point we add
        // an address-carrying record; we also don't determine the chunk boundaries
        // until we output.
        std::vector<trace_entry_t> translations_to_add;
        for (const trace_entry_t *it = start; it < end; ++it) {
            const trace_entry_t *v2p_insertion_point = start;
            // Tracefs also takes the buffer end to limit how far it looks ahead for
            // timestamps, and returns the insertion point for the translation markers.
            // Pass end for prefix records so process_record() does not retain a pointer
            // past [start, end).
            const bool is_prefix = it->type == TRACE_TYPE_ENCODING ||
                (it->type == TRACE_TYPE_MARKER &&
                 it->size == TRACE_MARKER_TYPE_BRANCH_TARGET);
            const trace_entry_t *record_buf_end =
                is_prefix ? end : timestamp_lookahead_end;
            std::string error = tdata->v2p->process_record(
                *it, translations_to_add, record_buf_end, &v2p_insertion_point);
            if (!error.empty()) {
                tdata->error = "Failed to handle v2p: " + error;
                return false;
            }
            if (!translations_to_add.empty()) {
                // Flush buffered trace entries prior to v2p_insertion_point, emit the
                // injected translation markers, and update the record count.
                // For raw -use_physical repeats, this should only happen on non-initial
                // chunks so we should be fine writing this first and don't have to worry
                // about it being before up front headers.
                for (const trace_entry_t &record : translations_to_add) {
                    observe_entry_output(tdata, &record);
                    if (tdata->out_archive != nullptr) {
                        tdata->cur_chunk_ref_count +=
                            tdata->memref_counter.entry_memref_count(&record);
                    }
                }
                size_t already_scanned_records =
                    static_cast<size_t>(v2p_insertion_point - start);
                if ((already_scanned_records > 0 &&
                     !tdata->out_file->write(reinterpret_cast<const char *>(start),
                                             already_scanned_records *
                                                 sizeof(trace_entry_t))) ||
                    !tdata->out_file->write(
                        reinterpret_cast<const char *>(translations_to_add.data()),
                        translations_to_add.size() * sizeof(trace_entry_t))) {
                    tdata->error = "Failed to write to output file";
                    return false;
                }
                translations_to_add.clear();
                start = v2p_insertion_point;
            }
        }
    }
    if (!tdata->out_file->write(reinterpret_cast<const char *>(start),
                                reinterpret_cast<const char *>(end) -
                                    reinterpret_cast<const char *>(start))) {
        tdata->error = "Failed to write to output file";
        return false;
    }
    return true;
}

// All writes to out_file go through this function, except new chunk headers
// and footers (to do so would cause recursion; we assume those do not need
// extra processing here).
bool
raw2trace_t::write(raw2trace_thread_data_t *tdata, const trace_entry_t *start,
                   const trace_entry_t *end, app_pc *decode_pcs, size_t decode_pcs_size)
{
    if (end == start) {
        tdata->error = "Empty buffer passed to write()";
        return false;
    }
    if (tdata->rseq_buffering_enabled_) {
        for (const trace_entry_t *it = start; it < end; ++it)
            tdata->rseq_buffer_.push_back(*it);
        // Look for a runaway buffer which indicates a bug.
        // There are rseq regions with loops but they should be relatively short.
        static constexpr int MAX_REASONABLE_RSEQ_LENGTH = 4096;
        if (tdata->rseq_buffer_.size() > MAX_REASONABLE_RSEQ_LENGTH) {
            tdata->error = "Runaway rseq buffer indicates an rseq exit was missed";
            return false;
        }
        tdata->rseq_decode_pcs_.insert(tdata->rseq_decode_pcs_.end(), decode_pcs,
                                       decode_pcs + decode_pcs_size);
        return true;
    }
    if (tdata->out_archive != nullptr) {
        bool prev_was_encoding = false;
        const trace_entry_t *last_branch_target = nullptr;
        int instr_ordinal = -1;
        for (const trace_entry_t *it = start; it < end; ++it) {
            observe_entry_output(tdata, it);
            tdata->cur_chunk_ref_count += tdata->memref_counter.entry_memref_count(it);
            // We wait until we're past the final instr to write, to ensure we
            // get all its memrefs, by not stopping until we hit an instr or an
            // encoding.  (We will put function markers for entry in the
            // prior chunk too: we live with that.)
            if ((type_is_instr(static_cast<trace_type_t>(it->type)) ||
                 (it->type == TRACE_TYPE_MARKER &&
                  it->size == TRACE_MARKER_TYPE_BRANCH_TARGET) ||
                 it->type == TRACE_TYPE_ENCODING) &&
                tdata->cur_chunk_instr_count >= chunk_instr_count_) {
                DEBUG_ASSERT(tdata->cur_chunk_instr_count == chunk_instr_count_);
                if (!write_with_v2p_markers(tdata, start, it, end))
                    return false;
                if (!open_new_chunk(tdata))
                    return false;
                start = it;
                DEBUG_ASSERT(tdata->cur_chunk_instr_count == 0);
            }
            if (type_is_instr(static_cast<trace_type_t>(it->type))) {
                ++instr_ordinal;
                // Do not count PC-only i-filtered instrs.
                if (it->size > 0) {
                    accumulate_to_statistic(
                        tdata, RAW2TRACE_STAT_FINAL_TRACE_INSTRUCTION_COUNT, 1);
                    ++tdata->cur_chunk_instr_count;
                    if (TESTANY(OFFLINE_FILE_TYPE_ENCODINGS, tdata->file_type) &&
                        instr_ordinal >= static_cast<int>(decode_pcs_size)) {
                        tdata->error = "decode_pcs is missing entries for written "
                                       "instructions";
                        return false;
                    }
                }
            }
            // Check for missing encodings after possibly opening a new chunk.
            // There can be multiple delayed branches in the same buffer here
            // so multiple could appear on the other side of a new chunk.
            //
            // XXX i#5724: Could we add a trace_entry_t-level invariant checker to
            // identify missing post-chunk encodings?  Or should we have the reader
            // deliberately clear its encoding history on a chunk boundary, raising
            // a fatal error on a missing encoding?  For now the only complex case
            // is these already-generated records which we handle here and have a
            // unit test covering so those further checks are lower priority.
            if (TESTANY(OFFLINE_FILE_TYPE_ENCODINGS, tdata->file_type) &&
                type_is_instr(static_cast<trace_type_t>(it->type)) &&
                // We don't want encodings for the PC-only i-filtered entries.
                it->size > 0) {
                if (prev_was_encoding) {
                    // We've already emitted the encoding(s) for this instr.  But if we
                    // opened a new chunk then we've cleared the hashtable record, so
                    // re-add it here.
                    record_encoding_emitted(tdata, *(decode_pcs + instr_ordinal));
                } else if
                    // Check whether this instr's encoding has already been emitted
                    // due to multiple instances of the same delayed branch (the encoding
                    // cache was cleared in open_new_chunk()).
                    // XXX: Do we need to delay PC-only (i-filtered) instrs (the ones
                    // with it->size == 0)? We're anyway skipping over those entries here
                    // so maybe we could avoid adding them to decode_pcs.
                    (record_encoding_emitted(tdata, *(decode_pcs + instr_ordinal))) {
                    DEBUG_ASSERT(last_branch_target == nullptr ||
                                 (it > start && last_branch_target == it - 1));
                    const trace_entry_t *flush_end =
                        last_branch_target != nullptr ? last_branch_target : it;
                    // Write any data we were waiting until post-loop to write, then
                    // write the optional branch target, re-emitted encoding(s), and
                    // instruction together through write_with_v2p_markers() so v2p
                    // markers precede the whole instruction group.
                    if (flush_end > start &&
                        !write_with_v2p_markers(tdata, start, flush_end, end))
                        return false;
                    if (!write_instr_with_post_chunk_encodings(
                            tdata, it, *(decode_pcs + instr_ordinal), last_branch_target))
                        return false;
                    start = it + 1;
                }
            }
            if (type_is_instr(static_cast<trace_type_t>(it->type)))
                last_branch_target = nullptr;
            else if (it->type == TRACE_TYPE_MARKER &&
                     it->size == TRACE_MARKER_TYPE_BRANCH_TARGET)
                last_branch_target = it;
            if (it->type == TRACE_TYPE_ENCODING)
                prev_was_encoding = true;
            else {
                // Do not clear across an indirect branch target, to avoid a duplicate
                // encoding being emitted when the indirect branch instruction itself is
                // reached.
                if (it->type != TRACE_TYPE_MARKER ||
                    it->size != TRACE_MARKER_TYPE_BRANCH_TARGET)
                    prev_was_encoding = false;
            }
            if (it->type == TRACE_TYPE_MARKER) {
                if (it->size == TRACE_MARKER_TYPE_TIMESTAMP)
                    tdata->last_timestamp_ = it->addr;
                else if (it->size == TRACE_MARKER_TYPE_CPU_ID) {
                    if (tdata->chunk_count_ <= 0) {
                        tdata->error = "chunk_count_ should have been incremented "
                                       "already";
                        return false;
                    }
                    uint64_t instr_count =
                        (tdata->chunk_count_ - 1) * chunk_instr_count_ +
                        tdata->cur_chunk_instr_count;
                    tdata->last_cpu_ = static_cast<uint>(it->addr);
                    tdata->sched_data.record_cpu_id(tdata->tid, tdata->last_cpu_,
                                                    tdata->last_timestamp_, instr_count);
                }
            }
        }
    } else {
        for (const trace_entry_t *it = start; it < end; ++it) {
            observe_entry_output(tdata, it);
            if (type_is_instr(static_cast<trace_type_t>(it->type))) {
                accumulate_to_statistic(tdata,
                                        RAW2TRACE_STAT_FINAL_TRACE_INSTRUCTION_COUNT, 1);
            }
        }
    }
    if (end > start && !write_with_v2p_markers(tdata, start, end))
        return false;

    // If we're at the end of a block (minus its delayed branch) we need
    // to split now to avoid going too far by waiting for the next instr.
    if (tdata->cur_chunk_instr_count >= chunk_instr_count_) {
        DEBUG_ASSERT(tdata->cur_chunk_instr_count == chunk_instr_count_);
        if (!open_new_chunk(tdata))
            return false;
    }
    log(4, "Chunk instr count is now " UINT64_FORMAT_STRING "\n",
        tdata->cur_chunk_instr_count);
    return true;
}

bool
raw2trace_t::write_delayed_branches(raw2trace_thread_data_t *tdata,
                                    const trace_entry_t *start, const trace_entry_t *end,
                                    app_pc decode_pc, app_pc target_pc)
{
    int instr_count = 0;
    for (const trace_entry_t *it = start; it < end; ++it) {
        tdata->delayed_branch.push_back(*it);
        tdata->delayed_branch_empty_ = false;
        if (type_is_instr(static_cast<trace_type_t>(it->type)))
            ++instr_count;
    }
    if (instr_count > 1) {
        tdata->error = "Only one instruction per delayed branch bundle is supported";
        return false;
    }
    if (instr_count == 1) {
        if (decode_pc == nullptr) {
            tdata->error = "A delayed instruction must have a valid decode PC";
            return false;
        }
        log(4, "Remembered delayed branch decode=%p target=%p\n", decode_pc, target_pc);
        tdata->delayed_branch_decode_pcs.push_back(decode_pc);
        tdata->delayed_branch_target_pcs.push_back(target_pc);
    } else if (decode_pc != nullptr) {
        tdata->error = "Delayed non-instructions should not have a decode PC";
        return false;
    }
    return true;
}

bool
raw2trace_t::delayed_branches_exist(raw2trace_thread_data_t *tdata)
{
    return !tdata->delayed_branch_empty_;
}

bool
raw2trace_t::write_footer(raw2trace_thread_data_t *tdata)
{
    trace_entry_t entry;
    entry.type = TRACE_TYPE_FOOTER;
    entry.size = 0;
    entry.addr = 0;
    return write(tdata, &entry, &entry + 1);
}

bool
raw2trace_t::on_thread_end(raw2trace_thread_data_t *tdata)
{
    if (get_next_entry(tdata) != nullptr || !thread_file_at_eof(tdata)) {
        tdata->error = "Footer is not the final entry";
        return false;
    }
    return write_footer(tdata);
}

void
raw2trace_t::log(uint level, const char *fmt, ...)
{
    if (verbosity_ >= level) {
        va_list args;
        va_start(args, fmt);
        VPRINT_HEADER();
        vfprintf(stderr, fmt, args);
#ifdef WINDOWS
        // We fflush for Windows cygwin where stderr is not flushed.
        fflush(stderr);
#endif
        va_end(args);
    }
}

void
raw2trace_t::log_instruction(uint level, app_pc decode_pc, app_pc orig_pc)
{
    if (verbosity_ >= level) {
        disassemble_from_copy(dcontext_, decode_pc, orig_pc, STDOUT, true /*pc*/,
                              true /*bytes*/);
    }
}

void
raw2trace_t::set_last_pc_fallthrough_if_syscall(raw2trace_thread_data_t *tdata,
                                                app_pc value)
{
    tdata->last_pc_fallthrough_if_syscall_ = value;
}

app_pc
raw2trace_t::get_last_pc_fallthrough_if_syscall(raw2trace_thread_data_t *tdata)
{
    return tdata->last_pc_fallthrough_if_syscall_;
}

void
raw2trace_t::set_prev_instr_rep_string(raw2trace_thread_data_t *tdata, bool value)
{
    tdata->prev_instr_was_rep_string = value;
}

bool
raw2trace_t::was_prev_instr_rep_string(raw2trace_thread_data_t *tdata)
{
    return tdata->prev_instr_was_rep_string;
}

int
raw2trace_t::get_version(raw2trace_thread_data_t *tdata)
{
    return tdata->version;
}

size_t
raw2trace_t::get_cache_line_size(raw2trace_thread_data_t *tdata)
{
    return tdata->cache_line_size;
}

offline_file_type_t
raw2trace_t::get_file_type(raw2trace_thread_data_t *tdata)
{
    return tdata->file_type;
}

void
raw2trace_t::set_file_type(raw2trace_thread_data_t *tdata, offline_file_type_t file_type)
{
    // The file type needs to be updated during the switch to correctly process the
    // entries that follow after TRACE_MARKER_TYPE_FILTER_ENDPOINT. This does not affect
    // the written-out type.
    tdata->file_type = file_type;
    tdata->instru_offline.set_disable_optimizations(
        TESTANY(OFFLINE_FILE_TYPE_NO_OPTIMIZATIONS, file_type));
}

void
raw2trace_t::clear_decode_and_last_block_info(raw2trace_thread_data_t *tdata)
{
    decode_cache_[tdata->worker].clear();
    tdata->last_decode_block_start = nullptr;
    tdata->last_decode_modidx = 0;
    tdata->last_decode_modoffs = 0;
    tdata->last_block_summary = nullptr;
}

raw2trace_t::raw2trace_t(
    const char *module_map, const std::vector<std::istream *> &thread_files,
    const std::vector<std::ostream *> &out_files,
    const std::vector<archive_ostream_t *> &out_archives, file_t encoding_file,
    std::ostream *serial_schedule_file, archive_ostream_t *cpu_schedule_file,
    void *dcontext, unsigned int verbosity, int worker_count,
    const std::string &alt_module_dir, uint64_t chunk_instr_count,
    const std::unordered_map<thread_id_t, std::istream *> &kthread_files_map,
    const std::string &kcore_path, const std::string &kallsyms_path,
    std::unique_ptr<dynamorio::drmemtrace::record_reader_t> syscall_template_file_reader,
    bool pt2ir_best_effort)
    : dcontext_(dcontext == nullptr ? dr_standalone_init() : dcontext)
    , passed_dcontext_(dcontext != nullptr)
    , worker_count_(worker_count)
    , user_process_(nullptr)
    , user_process_data_(nullptr)
    , modmap_bytes_(module_map)
    , encoding_file_(encoding_file)
    , serial_schedule_file_(serial_schedule_file)
    , cpu_schedule_file_(cpu_schedule_file)
    , verbosity_(verbosity)
    , alt_module_dir_(alt_module_dir)
    , chunk_instr_count_(chunk_instr_count)
    , kthread_files_map_(kthread_files_map)
    , kcore_path_(kcore_path)
    , kallsyms_path_(kallsyms_path)
    , syscall_template_file_reader_(std::move(syscall_template_file_reader))
    , pt2ir_best_effort_(pt2ir_best_effort)
{
    // Exactly one of out_files and out_archives should be non-empty.
    // If thread_files is not empty it must match the input size.
    if ((!out_files.empty() && !out_archives.empty()) ||
        (out_files.empty() && out_archives.empty()) ||
        (!thread_files.empty() &&
         out_files.size() + out_archives.size() != thread_files.size())) {
        VPRINT(0, "Invalid input and output file lists\n");
        return;
    }
#ifdef ARM
    // We keep the mode at ARM and rely on LSB=1 offsets in the modoffs fields
    // and encoding_file to trigger Thumb decoding.
    dr_set_isa_mode(dcontext == NULL ? GLOBAL_DCONTEXT : dcontext, DR_ISA_ARM_A32, NULL);
#endif
    thread_data_.resize(thread_files.size());
    for (size_t i = 0; i < thread_data_.size(); ++i) {
        thread_data_[i] =
            std::unique_ptr<raw2trace_thread_data_t>(new raw2trace_thread_data_t);
        thread_data_[i]->index = static_cast<int>(i);
        thread_data_[i]->thread_file = thread_files[i];
        if (out_files.empty()) {
            thread_data_[i]->out_archive = out_archives[i];
            // Set out_file too for code that doesn't care which it writes to.
            thread_data_[i]->out_file = out_archives[i];
            open_new_chunk(thread_data_[i].get());
        } else {
            thread_data_[i]->out_archive = nullptr;
            thread_data_[i]->out_file = out_files[i];
        }
    }
    // Since we know the traced-thread count up front, we use a simple round-robin
    // static work assignment.  This won't be as load balanced as a dynamic work
    // queue but it is much simpler.
    if (worker_count_ < 0) {
        worker_count_ = std::thread::hardware_concurrency();
        if (worker_count_ > kDefaultJobMax)
            worker_count_ = kDefaultJobMax;
    }
    int cache_count = worker_count_;
    if (worker_count_ > 0) {
        worker_tasks_.resize(worker_count_);
        int worker = 0;
        for (size_t i = 0; i < thread_data_.size(); ++i) {
            VPRINT(2, "Worker %d assigned trace thread %zd\n", worker, i);
            worker_tasks_[worker].push_back(thread_data_[i].get());
            thread_data_[i]->worker = worker;
            worker = (worker + 1) % worker_count_;
        }
    } else
        cache_count = 1;
    decode_cache_.reserve(cache_count);
    for (int i = 0; i < cache_count; ++i)
        decode_cache_.emplace_back(cache_count);
}

raw2trace_t::~raw2trace_t()
{
    module_mapper_.reset();
    if (!passed_dcontext_)
        dr_standalone_exit();
}

void
raw2trace_t::accumulate_to_statistic(raw2trace_thread_data_t *tdata,
                                     raw2trace_statistic_t stat, uint64 value)
{
    switch (stat) {
    case RAW2TRACE_STAT_COUNT_ELIDED: tdata->count_elided += value; break;
    case RAW2TRACE_STAT_DUPLICATE_SYSCALL: tdata->count_duplicate_syscall += value; break;
    case RAW2TRACE_STAT_FALSE_SYSCALL: tdata->count_false_syscall += value; break;
    case RAW2TRACE_STAT_RSEQ_ABORT: tdata->count_rseq_abort += value; break;
    case RAW2TRACE_STAT_RSEQ_SIDE_EXIT: tdata->count_rseq_side_exit += value; break;
    case RAW2TRACE_STAT_EARLIEST_TRACE_TIMESTAMP:
        tdata->earliest_trace_timestamp =
            std::min(tdata->earliest_trace_timestamp, value);
        break;
    case RAW2TRACE_STAT_LATEST_TRACE_TIMESTAMP:
        tdata->latest_trace_timestamp = std::max(tdata->latest_trace_timestamp, value);
        break;
    case RAW2TRACE_STAT_FINAL_TRACE_INSTRUCTION_COUNT:
        tdata->final_trace_instr_count += value;
        break;
    case RAW2TRACE_STAT_KERNEL_INSTR_COUNT: tdata->kernel_instr_count += value; break;
    case RAW2TRACE_STAT_SYSCALL_TRACES_CONVERTED:
        tdata->syscall_traces_converted += value;
        break;
    case RAW2TRACE_STAT_SYSCALL_TRACES_CONVERSION_FAILED:
        tdata->syscall_traces_conversion_failed += value;
        break;
    case RAW2TRACE_STAT_SYSCALL_TRACES_NON_FATAL_DECODING_ERROR_COUNT:
        tdata->syscall_traces_non_fatal_decoding_error_count += value;
        break;
    case RAW2TRACE_STAT_SYSCALL_TRACES_CONVERSION_EMPTY:
        tdata->syscall_traces_conversion_empty += value;
        break;
    case RAW2TRACE_STAT_SYSCALL_TRACES_INJECTED:
        tdata->syscall_traces_injected += value;
        break;
    case RAW2TRACE_STAT_NEGATIVE_TIMES_CORRECTED:
        tdata->negative_times_corrected += value;
        break;
    case RAW2TRACE_STAT_NON_CANONICAL_TOP_BITS:
        tdata->non_canonical_top_bits += value;
        break;
    case RAW2TRACE_STAT_MAX:
    default: DR_ASSERT(false);
    }
}

uint64
raw2trace_t::get_statistic(raw2trace_statistic_t stat)
{
    switch (stat) {
    case RAW2TRACE_STAT_COUNT_ELIDED: return count_elided_;
    case RAW2TRACE_STAT_DUPLICATE_SYSCALL: return count_duplicate_syscall_;
    case RAW2TRACE_STAT_FALSE_SYSCALL: return count_false_syscall_;
    case RAW2TRACE_STAT_RSEQ_ABORT: return count_rseq_abort_;
    case RAW2TRACE_STAT_RSEQ_SIDE_EXIT: return count_rseq_side_exit_;
    case RAW2TRACE_STAT_EARLIEST_TRACE_TIMESTAMP: return earliest_trace_timestamp_;
    case RAW2TRACE_STAT_LATEST_TRACE_TIMESTAMP: return latest_trace_timestamp_;
    case RAW2TRACE_STAT_FINAL_TRACE_INSTRUCTION_COUNT: return final_trace_instr_count_;
    case RAW2TRACE_STAT_KERNEL_INSTR_COUNT: return kernel_instr_count_;
    case RAW2TRACE_STAT_SYSCALL_TRACES_CONVERTED: return syscall_traces_converted_;
    case RAW2TRACE_STAT_SYSCALL_TRACES_NON_FATAL_DECODING_ERROR_COUNT:
        return syscall_traces_non_fatal_decoding_error_count_;
    case RAW2TRACE_STAT_SYSCALL_TRACES_CONVERSION_FAILED:
        return syscall_traces_conversion_failed_;
    case RAW2TRACE_STAT_SYSCALL_TRACES_CONVERSION_EMPTY:
        return syscall_traces_conversion_empty_;
    case RAW2TRACE_STAT_SYSCALL_TRACES_INJECTED: return syscall_traces_injected_;
    case RAW2TRACE_STAT_NEGATIVE_TIMES_CORRECTED: return negative_times_corrected_;
    case RAW2TRACE_STAT_NON_CANONICAL_TOP_BITS: return non_canonical_top_bits_;
    case RAW2TRACE_STAT_MAX:
    default: DR_ASSERT(false); return 0;
    }
}

bool
raw2trace_t::is_maybe_blocking_syscall(uintptr_t number)
{
#ifdef LINUX
    // Some of these can be non-blocking if certain flags were set in prior system
    // calls.  If we want to track such state it would have to be done in the tracer.
    // For our purposes of adding context switches when scheduling user-mode threads,
    // "maybe blocking" is close enough.
    //
    // TODO i#5843: This is not an exhaustive up-to-date list: there are newer variants
    // of some of these and brand-new syscalls which may block.  We need to do a full
    // audit to be comprehensive, but this should cover most cases.
    switch (number) {
#    ifdef SYS_accept
    case SYS_accept:
#    endif
    case SYS_accept4:
    case SYS_close:
#    ifdef SYS_creat
    case SYS_creat:
#    endif
    case SYS_epoll_pwait:
#    ifdef SYS_epoll_pwait2
    case SYS_epoll_pwait2:
#    endif
#    ifdef SYS_epoll_wait
    case SYS_epoll_wait:
#    endif
    case SYS_fcntl:
    case SYS_flock:
    case SYS_fsync:
    case SYS_futex:
#    ifdef SYS_getpmsg
    case SYS_getpmsg:
#    endif
    case SYS_ioctl:
    case SYS_membarrier:
    case SYS_mq_open:
    case SYS_msgrcv:
    case SYS_msgsnd:
    case SYS_msync:
    case SYS_nanosleep:
#    ifdef SYS_open
    case SYS_open:
#    endif
    case SYS_openat:
#    ifdef SYS_openat2
    case SYS_openat2:
#    endif
#    ifdef SYS_pause
    case SYS_pause:
#    endif
#    ifdef SYS_poll
    case SYS_poll:
#    endif
    case SYS_ppoll:
    case SYS_pread64:
    case SYS_preadv:
    case SYS_pselect6:
#    ifndef X64
    case SYS_pselect6_time64:
#    endif
#    ifdef SYS_putpmsg
    case SYS_putpmsg:
#    endif
    case SYS_pwrite64:
    case SYS_pwritev:
    case SYS_read:
    case SYS_readv:
    case SYS_recvfrom:
    case SYS_recvmmsg:
    case SYS_recvmsg:
    case SYS_sched_yield:
#    ifdef SYS_select
    case SYS_select:
#    endif
    case SYS_semctl:
    case SYS_semget:
#    ifdef SYS_semop
    case SYS_semop:
#    endif
    case SYS_sendmmsg:
    case SYS_sendmsg:
    case SYS_sendto:
#    ifdef SYS_wait4
    case SYS_wait4:
#    endif
#    ifdef SYS_waitid
    case SYS_waitid:
#    endif
#    ifdef SYS_waitpid
    case SYS_waitpid:
#    endif
    case SYS_write:
    case SYS_writev: return true;
    default: return false;
    }
#else
    // XXX i#5843: We only support Linux for now.  For Windows we may want to
    // link in drsyscall and add maybe-blocking info to the drsyscall database.
    return false;
#endif
}

} // namespace drmemtrace
} // namespace dynamorio
