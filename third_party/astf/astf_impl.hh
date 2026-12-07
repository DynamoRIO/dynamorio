/*
 * SPDX-FileCopyrightText: Copyright 2019-2026 Arm Limited and/or its affiliates <open-source-office@arm.com>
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

/*
 *  C++ internals for Arm ASTF (Architectural Structured Trace Format)
 *
 *  Version 0.12.0
 */

#ifndef ASTF_IMPL_H
#define ASTF_IMPL_H

#include <lzma.h>
#include <zlib.h>

#include "astf.h"
#if defined(_WIN32) || defined(_WIN64)
#  include "trace_io_windows.hh"
#else
#  include "trace_io_unix.hh"
#endif

class astf_impl {
    // Only allow access to C++ interface class
    friend class astf_ctx;
    // the io object needs access to the error reporting methods
    friend trace_io_type_t;

    // As well as the C wrapper interface functions
    friend astf_impl* astf_init(astf_preset_t config_preset);
    friend astf_errno_t astf_configure(astf_impl* context, astf_config_idx_t config_idx, int64_t config_val);
    friend astf_errno_t astf_get_config(astf_impl* context, astf_config_idx_t config_idx, int64_t* config_val_ptr);
    friend astf_errno_t astf_open_read(astf_impl* context, const char* filename);
    friend astf_errno_t astf_open_write(astf_impl* context, const char* filename, astf_features_t feature_cfg);
    friend astf_errno_t astf_close(astf_impl* context);
    friend size_t astf_read(astf_impl* context, astf_record* buffer, size_t nrecords);
    friend astf_errno_t astf_write(astf_impl* context, const astf_record* buffer, size_t nrecords);
    friend astf_errno_t astf_get_error(const astf_impl* context);
    friend const char* astf_get_error_cstr(const astf_impl* context);

  public:
    ~astf_impl() {
        if (is_open()) {
            close();
        }
    }

  private:

    ///// Exposed interface through the PIMPL /////
    astf_impl(astf_preset_t config_preset);

    astf_errno_t configure(astf_config_idx_t config_idx, int64_t config_val);
    astf_errno_t get_config(astf_config_idx_t config_idx, int64_t* config_val_ptr);
    astf_errno_t open_read(const char* filename);
    astf_errno_t open_write(const char* filename, astf_features_t feature_cfg);
    astf_errno_t close(void);
    size_t read(astf_record* buffer, size_t nrecords);
    astf_errno_t write(const astf_record* buffer, size_t nrecords);
    inline astf_errno_t get_error(void) const { return last_error; };
    inline const char* get_error_cstr(void) const { return last_error_cstr; };
    bool is_open() const { return tracefile_open; }

    ///// Internal helper methods /////
    void handle_error(astf_errno_t error_code, const char *fmt, ...);
    void handle_warning(const char *fmt, ...);
    void handle_verbose(int level, const char *fmt, ...);

    size_t read_raw(astf_record* buffer, size_t nrecords);
    size_t read_lzma(astf_record* buffer, size_t nrecords);
    size_t read_zlib(astf_record* buffer, size_t nrecords);

    astf_errno_t write_lzma(const astf_record* buffer, size_t nrecords);
    astf_errno_t write_zlib(const astf_record* buffer, size_t nrecords);

    ///// Internal state /////
    astf_errno_t last_error;
    char*   last_error_cstr;
    char    last_error_buf[256];

    // Internal configuration state
    int     error_reporting_level;  // Control error/warning printing and assert()s
    int     verbosity_level;
    astf_format_cfg_t     format_mode;  // Control compressed streams etc

    union {
        uint16_t single;  // Single value for ease of comparison
        struct {
            uint8_t minor;
            uint8_t major;
        } parts;                // With separate minor/major field
    } tracefile_version;

    trace_io_type_t io;
    bool    tracefile_open;
    bool    tracefile_closed;
    bool    write_mode;

    // State for the LZMA/Zlib (de)compressors
    lzma_stream  lzma_state;
    z_stream     zlib_state;

    uint8_t*    compressed_buffer;
    size_t      compressed_size;

    astf_record fileheader_cache; // Cached version of the header, read when opened, before first read call,
                                  // or constructed before/on first write call

    // State related to reading
    bool    fileheader_read;
    size_t  partial_read;
    uint8_t partial_buffer[sizeof(astf_record)];

    // State related to writing
    bool    fileheader_written;

};

#endif // ASTF_IMPL_H
