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
 *  C and C++ interfaces for libastf (Architectural Structured Trace Format)
 *
 *  Version 0.12.0
 */

#ifndef ASTF_H
#define ASTF_H

#include "astf_records.h"
#include <stddef.h>

////////////////////////////////////////////////////////////
// Common types - shared between C/C++ interfaces
////////////////////////////////////////////////////////////

#ifdef __cplusplus
extern "C" {
#endif

// Error reporting codes
typedef enum {
    ASTF_ERR_NONE = 0,
    ASTF_ERR_EOF = 1,           // End of file reached
    ASTF_ERR_NOT_OPEN = 2,      // Operation on a trace that is not opened
    ASTF_ERR_NOT_WRITE = 3,     // Write operation on a trace that's open for read
    ASTF_ERR_NOT_READ = 4,      // Read operation on a trace that's open for write
    ASTF_ERR_ALREADY_OPEN = 5,  // Attempt to open a file that's already open
    ASTF_ERR_HEADER_INVALID = 6,// This does not look like an ASTF trace
    ASTF_ERR_FILE_ERROR = 7,    // Error opening/creating trace file (check system errno), or ASTF file corrupt during reading
    ASTF_ERR_IO_ERROR = 8,      // Error reading/writing/closing trace file - check system errno
    ASTF_ERR_LZMA_ERROR = 9,    // Error reported by the LZMA (de)compression library
    ASTF_ERR_ZLIB_ERROR = 10,   // Error reported by the Zlib (de)compression library
    ASTF_ERR_UNSUPPORTED = 11,  // Feature requested or dictated by file header unknown/unsupported by this implementation
    ASTF_ERR_VALUE_INVALID = 12,// Provided value was invalid or out of bounds
    ASTF_ERR_VERSION = 13,      // Version in trace header incompatible with this version of libastf
    ASTF_ERR_LAST
} astf_errno_t;


// Configuration presets for astf_init(), can be adjusted with astf_configure()
typedef enum {
    ASTF_PRESET_DEFAULT = 0x0,      // Default settings
    ASTF_PRESET_DEBUG_MAX,          // Maximum debug and verbosity level, all messages to stderr, abort() on any failure
    // Presets applying to writing traces only
    ASTF_PRESET_RAW,                // Disable any compression and write raw record stream
    ASTF_PRESET_COMPRESSION_MAX,    // Maximum LZMA compression (default)
    ASTF_PRESET_COMPRESSION_FAST    // Lighter zLib compression (fast)
} astf_preset_t;

// Error reporting option, increasingly more aggressive;
typedef enum {
    ASTF_ERRORLVL_NONE = 0,         // libastf does not print/abort on errors, but returns
                                    // appropriate astf_errno_t to calling program
    ASTF_ERRORLVL_PRINT = 1,        // + libastf prints to stderr on an error condition
    ASTF_ERRORLVL_WARN = 2,         // + libastf prints to stderr on warnings
    ASTF_ERRORLVL_ERR_ABORT = 3,    // + libastf abort()s on an error
    ASTF_ERRORLVL_WARN_ABORT = 4,   // + libastf abort()s on a warning
    ASTF_ERRORLVL_LAST = 4          // Same as highest legal value
} astf_errorlvl_t;

// Used to set detailed individual configuration values through astf_configure()
typedef enum {
    ASTF_CFG_INVALID = 0x0,

    // Compression mode flags (set to != 0 to enable)
    ASTF_CFG_RAW_MODE,  // Write uncompressed traces
    ASTF_CFG_ZLIB_MODE, // Use zLib instead of LZMA for writing. No effect when RAW_MODE is set

    // Debugging options
    ASTF_CFG_ERROR_LEVEL,   // See astf_errorlvl_t above
    ASTF_CFG_VERBOSE_LEVEL, // Write nonzero to enable additional messages to stderr

    // Format options
    ASTF_CFG_VERSION,       // Read or override (for writing) version of a trace

    ASTF_CFG_LAST = 0xff
} astf_config_idx_t;

#ifdef __cplusplus
} // End extern "C"
#endif

#ifdef __cplusplus

////////////////////////////////////////////////////////////
// C++ interfaces
////////////////////////////////////////////////////////////

class astf_ctx {
  private:
    class astf_impl*    pimpl;
  public:
    // Allocate and initialize an ASTF context object
    astf_ctx(astf_preset_t config_preset);
    ~astf_ctx();

    // Set/change configuration of context
    // (enable/disable debug/warning/error messages, and abort() behavior)
    astf_errno_t configure(astf_config_idx_t config_idx, int64_t config_val);

    // Read configuration setting of context
    astf_errno_t get_config(astf_config_idx_t config_idx, int64_t* config_val_ptr);

    // Open specified file for reading, use NULL for STDIN
    astf_errno_t open_read(const char* filename);

    // Write either to STDOUT (use filename NULL), or provide file name.
    // Use features to indicate which features are present in this trace
    // Available feature flags can be found in <astf_records.h>
    astf_errno_t open_write(const char* filename, astf_features_t feature_cfg);

    // Close the file, if in write mode, flush buffered writes
    // On no error, invalidate and deallocate ASTF context.
    astf_errno_t close(void);

    // Returns the number of records read. If the returned number of records is 0,
    // use astf_get_error() to determine why zero records were read
    // Will never write more than nrecords * sizeof(astf_record) to *buffer
    size_t read(astf_record* buffer, size_t nrecords);

    // Write the specified number of records from the buffer to an open trace that
    // is opened for writing. Returns 0 on success, or error code on a failure.
    astf_errno_t write(const astf_record* buffer, size_t nrecords);

    // Return the most recent error code, especially useful after failing astf_read()
    astf_errno_t get_error(void) const;

    // Return a pointer to a string containing information on the most recent error
    const char* get_error_cstr(void) const;
};
#endif

////////////////////////////////////////////////////////////
// C interfaces
////////////////////////////////////////////////////////////

#ifndef __cplusplus
typedef struct astf_impl astf_impl;
#else
extern "C" {
#endif

// Allocate and initialize an ASTF context
astf_impl* astf_init(astf_preset_t config_preset);

// Set/change configuration of context
// (enable/disable debug/warning/error messages, and abort() behavior)
astf_errno_t astf_configure(astf_impl* context, astf_config_idx_t config_idx, int64_t config_val);

// Read configuration setting of context
astf_errno_t astf_get_config(astf_impl* context, astf_config_idx_t config_idx, int64_t* config_val_ptr);

// Open specified file for reading, use NULL for STDIN
astf_errno_t astf_open_read(astf_impl* context, const char* filename);

// Write either to STDOUT (use filename NULL), or provide file name.
// Use features to indicate which features are present in this trace
// Available feature flags can be found in <astf_records.h>
astf_errno_t astf_open_write(astf_impl* context, const char* filename, astf_features_t feature_cfg);

// Close the file, if in write mode, flush buffered writes
// On no error, invalidate and deallocate ASTF context.
astf_errno_t astf_close(astf_impl* context);

// Returns the number of records read. If the returned number of records is 0,
// use astf_get_error() to determine why zero records were read
// Will never write more than nrecords * sizeof(astf_record) to *buffer
size_t astf_read(astf_impl* context, astf_record* buffer, size_t nrecords);

// Write the specified number of records from the buffer to an open trace that
// is opened for writing. Returns 0 on success, or error code on a failure.
astf_errno_t astf_write(astf_impl* context, const astf_record* buffer, size_t nrecords);

// Return the most recent error code, especially useful after failing astf_read()
astf_errno_t astf_get_error(const astf_impl* context);

// Return a pointer to a string containing information on the most recent error
const char* astf_get_error_cstr(const astf_impl* context);

#ifdef __cplusplus
} // end extern "C"
#endif // __cplusplus not defined

#endif // ASTF_H
