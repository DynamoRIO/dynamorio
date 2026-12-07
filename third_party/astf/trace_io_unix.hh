/*
 * SPDX-FileCopyrightText: Copyright 2024-2026 Arm Limited and/or its affiliates <open-source-office@arm.com>
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *
 * 1. Redistributions of source code must retain the above copyright notice,
 *    this list of conditions and the following disclaimer.
 *
 * 2. Redistributions in binary form must reproduce the above copyright notice,
 *    this list of conditions and the following disclaimer in the documentation
 *    and/or other materials provided with the distribution.
 *
 * 3. Neither the name of Arm Limited nor the names of its contributors may be
 *    used to endorse or promote products derived from this software without
 *    specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
 * LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 * POSSIBILITY OF SUCH DAMAGE.
 */

#ifndef TRACE_IO_UNIX_H
#define TRACE_IO_UNIX_H

#include <cstdint>
#include <cstdlib>
#include <string>
#include <utility>

#include "astf.h"
#include "trace_io_common.hh"

class astf_impl;

class trace_io_unix;
using trace_io_type_t = trace_io_unix;


class trace_io_unix {
  public:
    trace_io_unix(astf_impl *impl) : impl(impl) {}

    // no copying
    trace_io_unix(const trace_io_unix &) = delete;
    trace_io_unix & operator=(const trace_io_unix &) = delete;

    // move only
    trace_io_unix(trace_io_unix && other) : trace_io_unix()
    {
        std::swap(state, other.state);
        std::swap(impl, other.impl);
        std::swap(tracefile_name, other.tracefile_name);
        std::swap(tracefile_fd, other.tracefile_fd);
        std::swap(tracefile_pos, other.tracefile_pos);
        std::swap(tracefile_noseek, other.tracefile_noseek);
    }

    trace_io_unix & operator=(trace_io_unix && other) {
        std::swap(state, other.state);
        std::swap(impl, other.impl);
        std::swap(tracefile_name, other.tracefile_name);
        std::swap(tracefile_fd, other.tracefile_fd);
        std::swap(tracefile_pos, other.tracefile_pos);
        std::swap(tracefile_noseek, other.tracefile_noseek);

        return *this;
    }

    ~trace_io_unix() noexcept;

    astf_errno_t open_read(const char * filename);

    astf_errno_t open_write(const char * filename);

    size_t read(uint8_t* buffer, size_t nbytes_min, size_t nbytes_max);

    astf_errno_t write(const uint8_t* buffer, size_t nbytes);

    astf_errno_t sync();

    astf_errno_t close();

    const char * get_trace_file_name() const;

    io_state_t get_state() const { return state; }

    bool is_eof() const { return get_state() == io_state_t::eof; }

  private:
    io_state_t state {io_state_t::invalid};
    astf_impl *impl {nullptr};
    std::string tracefile_name {};
    int         tracefile_fd {-1};
    off_t       tracefile_pos {0};
    bool        tracefile_noseek {false};

    trace_io_unix() = default;
};

#endif // TRACE_IO_UNIX_
