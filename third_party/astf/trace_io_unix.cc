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

#include "trace_io_unix.hh"

#include <cstdio>

#include <fcntl.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <unistd.h>

#include "astf_impl.hh"

trace_io_unix::~trace_io_unix() noexcept {
    close();
}

astf_errno_t trace_io_unix::open_read(const char * filename) {
    // Attempt to open the trace file to check if the file exists
    if(filename == nullptr) {
        // If the filename is NULL we read from stdin instead of opening a file
        tracefile_name = "STDIN";
        tracefile_fd = STDIN_FILENO;
        tracefile_noseek = true;
    } else {
        // Open regular file and test size
        tracefile_fd = open(filename, O_RDONLY);
        if(tracefile_fd < 0) {
            return ASTF_ERR_FILE_ERROR;
        }

        // Check if input trace is a fifo, otherwise get filesize in bytes to verify
        struct stat buf;
        if (fstat(tracefile_fd, &buf)) {
            ::close(tracefile_fd);
            tracefile_fd = -1;
            return ASTF_ERR_FILE_ERROR;
        }

        switch(buf.st_mode & S_IFMT) {
          case S_IFIFO:
            tracefile_noseek = true;
            break;
          case S_IFREG:
            if(buf.st_size  < (off_t) sizeof(astf_record)) {
                ::close(tracefile_fd);
                tracefile_fd = -1;
                return ASTF_ERR_HEADER_INVALID;
            }
            break;
          default:
            ::close(tracefile_fd);
            tracefile_fd = -1;
            return ASTF_ERR_FILE_ERROR;
        }

        // We've successfully opened the file, save a copy of the name
        tracefile_name = filename;
    }

    state = io_state_t::ok;
    return ASTF_ERR_NONE;
}


astf_errno_t trace_io_unix::open_write(const char * filename) {
    if(filename == nullptr) {
        tracefile_name = "STDOUT";
        tracefile_fd = STDOUT_FILENO;
    } else {
        tracefile_fd = open(filename, O_WRONLY | O_CREAT | O_TRUNC , S_IWUSR | S_IRUSR);
        if(tracefile_fd < 0) {
            return ASTF_ERR_FILE_ERROR;
        }

        // Check if output trace is a fifo or other special type
        struct stat buf;
        if (fstat(tracefile_fd, &buf)) {
            ::close(tracefile_fd);
            tracefile_fd = -1;
            return ASTF_ERR_FILE_ERROR;
        }

        const auto file_type = buf.st_mode & S_IFMT;
        if (file_type != S_IFIFO && file_type != S_IFREG) {
            ::close(tracefile_fd);
            tracefile_fd = -1;
            return ASTF_ERR_FILE_ERROR;
        }

        // We've successfully opened the file, save a copy of the name
        tracefile_name = filename;
    }

    state = io_state_t::ok;
    return ASTF_ERR_NONE;
}

// Read at least nbytes_min (unless failure or EOF), up to nbytes_max
size_t trace_io_unix::read(uint8_t* buffer, size_t nbytes_min, size_t nbytes_max) {
    size_t total_bytes_read = 0;
    size_t bytes_remaining = nbytes_max;

    if(is_eof()) {
        impl->handle_verbose(1, "read(): Redundant call while already on EOF: \"%s\"", tracefile_name.c_str());;
        return 0;
    }
    while(total_bytes_read < nbytes_min) {
        ssize_t bytes_read;
        if(tracefile_noseek)
            bytes_read = ::read(tracefile_fd, buffer, bytes_remaining);
        else
            bytes_read = ::pread(tracefile_fd, buffer, bytes_remaining, tracefile_pos);

        if(bytes_read <= 0) {
            if(bytes_read == 0) {
                // We've hit EOF
                state = io_state_t::eof;
                impl->handle_verbose(1, "read(): Hit EOF on trace file: \"%s\"", tracefile_name.c_str());
                // We didn't manage to return the minimum required number of bytes,
                // but that may be ok near EOF (for example in compressed streams)
                return total_bytes_read;
            } else {
                // Some read error occurred
                state = io_state_t::error;
                impl->handle_error(ASTF_ERR_IO_ERROR, "read(): Read I/O error from trace file: \"%s\"", tracefile_name.c_str());
                // We didn't manage to return the minimum required number of bytes,
                // but let another part determine if the bytes (if any) we managed
                // to read should be used or not.
                return total_bytes_read;
            }
        }
        buffer = &buffer[bytes_read];
        total_bytes_read += bytes_read;
        bytes_remaining -= bytes_read;
        tracefile_pos += bytes_read;
    }
    return total_bytes_read;
}

astf_errno_t trace_io_unix::write(const uint8_t* buffer, size_t nbytes) {
    size_t total_bytes_written = 0;
    size_t bytes_remaining = nbytes;
    while(total_bytes_written < nbytes) {
        ssize_t bytes_written = ::write(tracefile_fd, buffer, bytes_remaining);
        if(bytes_written <= 0) {
            // Some write error occurred (treat write of 0 bytes also as an I/O error)
            state = io_state_t::error;
            impl->handle_error(ASTF_ERR_IO_ERROR, "write(): write error to trace file: \"%s\"", tracefile_name.c_str());
            return ASTF_ERR_IO_ERROR;
        }
        buffer = &buffer[bytes_written];
        bytes_remaining -= bytes_written;
        total_bytes_written += bytes_written;
    }
    return ASTF_ERR_NONE;
}

astf_errno_t trace_io_unix::sync() {
    if (fsync(tracefile_fd) == 0) {
        return ASTF_ERR_NONE;
    }
    return ASTF_ERR_IO_ERROR;
}

astf_errno_t trace_io_unix::close() {
    if (tracefile_fd < 0) {
        return ASTF_ERR_NOT_OPEN;
    }

    const auto result = ::close(tracefile_fd);
    tracefile_fd = -1;

    if (result) {
        state = io_state_t::error;
        return ASTF_ERR_IO_ERROR;
    }
    state = io_state_t::closed;
    return ASTF_ERR_NONE;
}

const char * trace_io_unix::get_trace_file_name() const {
    return tracefile_name.c_str();
}
