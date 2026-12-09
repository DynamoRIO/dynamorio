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
 *  Trace reader/writer library for Arm ASTF (Architectural Structured Trace Format)
 *
 *  Version 0.12.0
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <errno.h>

#include <string.h>

#include "astf_impl.hh"

// Version constants for this compiled version of libastf
constexpr uint8_t version_major = ASTF_VERSION_MAJOR;
constexpr uint8_t version_minor = ASTF_VERSION_MINOR;
constexpr uint16_t version_libastf = (((uint16_t) version_major) << 8) | version_minor;
constexpr uint16_t version_min_read = 0x0009; // The minimum version we support for reading is 0.9
constexpr uint16_t version_min_write = 0x000A; // The minimum version we support for writing is 0.10

astf_impl::astf_impl(astf_preset_t config_preset) : last_error(ASTF_ERR_NONE), last_error_cstr(NULL),
                                              io(this), tracefile_open(false), tracefile_closed(false),
                                              fileheader_read(false), partial_read(0), fileheader_written(false)
{
    tracefile_version.single = version_libastf;
    memset(&fileheader_cache, 0, sizeof(astf_record));

    // Common default values
    error_reporting_level = ASTF_ERRORLVL_ERR_ABORT; // abort() in library on errors
    verbosity_level = 0;
    format_mode.data64 = 0x0ULL;      // Clear all flags (corresponds to RAW mode)
    format_mode.flags.compressed = 1; // By default, use LZMA compression

    // Parse config preset
    switch(config_preset) {
        case ASTF_PRESET_DEFAULT:
        case ASTF_PRESET_COMPRESSION_MAX:
            // Already matches default configuration
            break;
        case ASTF_PRESET_DEBUG_MAX:
            error_reporting_level = ASTF_ERRORLVL_WARN_ABORT;
            verbosity_level = 1;
            break;
        case ASTF_PRESET_RAW:
            format_mode.flags.compressed = 0;
            break;
        case ASTF_PRESET_COMPRESSION_FAST:
            format_mode.flags.compressed = 1;
            format_mode.flags.use_zlib = 1;
            break;

        default:
            handle_warning("Unknown configuration preset value: 0x%lx - using defaults instead", (long) config_preset);
            break;
    }

    return;
}

astf_errno_t astf_impl::configure(astf_config_idx_t config_idx, int64_t config_val) {

    switch(config_idx) {
        case ASTF_CFG_RAW_MODE:
            if(tracefile_open || tracefile_closed) {
                handle_error(ASTF_ERR_ALREADY_OPEN, "configure(): Can't configure ASTF_CFG_RAW_MODE after trace file already opened. File: \"%s\"", io.get_trace_file_name());
                return ASTF_ERR_ALREADY_OPEN;
            }
            if(config_val)
                format_mode.flags.compressed = 0;
            else
                format_mode.flags.compressed = 1;
            break;
        case ASTF_CFG_ZLIB_MODE:
            if(tracefile_open || tracefile_closed) {
                handle_error(ASTF_ERR_ALREADY_OPEN, "configure(): Can't configure ASTF_CFG_ZLIB_MODE after trace file already opened. File: \"%s\"", io.get_trace_file_name());
                return ASTF_ERR_ALREADY_OPEN;
            }
            if(config_val)
                format_mode.flags.use_zlib = 1;
            else
                format_mode.flags.use_zlib = 0;
            break;
        case ASTF_CFG_ERROR_LEVEL:
            if((config_val > ASTF_ERRORLVL_LAST) || (config_val < ASTF_ERRORLVL_NONE)) {
                handle_error(ASTF_ERR_VALUE_INVALID, "configure(): Value for ASTF_CFG_ERROR_LEVEL of %lld out of bounds. Legal range: 0..%d", (long long) config_val, ASTF_ERRORLVL_LAST);
                return ASTF_ERR_VALUE_INVALID;
            }
            error_reporting_level = (int) config_val;
            break;
        case ASTF_CFG_VERBOSE_LEVEL:
            // Currently only verbosity level 0 and 1 exist
            if((config_val > 1) || (config_val < 0)) {
                handle_error(ASTF_ERR_VALUE_INVALID, "configure(): Value for ASTF_CFG_VERBOSE_LEVEL of %lld out of bounds.", (long long) config_val);
                return ASTF_ERR_VALUE_INVALID;
            }
            verbosity_level = (int) config_val;
            break;
        case ASTF_CFG_VERSION:
            if(tracefile_open || tracefile_closed) {
                handle_error(ASTF_ERR_ALREADY_OPEN, "configure(): Can't configure ASTF_CFG_VERSION after trace file already opened. File: \"%s\"", io.get_trace_file_name());
                return ASTF_ERR_ALREADY_OPEN;
            }
            // Make sure there's nothing set except the two lowest bytes
            if(config_val & ~0xFFFFLL) {
                handle_error(ASTF_ERR_VALUE_INVALID, "configure(): Value for ASTF_CFG_VERSION of 0x%llx out of bounds.", (unsigned long long) config_val);
                return ASTF_ERR_VALUE_INVALID;
            }
            if(config_val < version_min_write) {
                handle_error(ASTF_ERR_VERSION, "configure(): Requested format version too old. Requested: %d.%d, minimum supported for writing: %d.%d",
                                                (config_val >> 8) & 0xFF, config_val & 0xFF, version_min_write >> 8, version_min_write & 0xFF);
                return ASTF_ERR_VERSION;
            }
            if(config_val > version_libastf) {
                handle_error(ASTF_ERR_VERSION, "configure(): Requested format newer than library version. Requested: %d.%d, libastf version: %d.%d",
                                                (config_val >> 8) & 0xFF, config_val & 0xFF, version_major, version_minor);
                return ASTF_ERR_VERSION;
            }
            tracefile_version.single = (int16_t) config_val;
            break;
        default:
            handle_error(ASTF_ERR_UNSUPPORTED, "configure(): Configuration index 0x%lx not recognized.", (long) config_idx);
            return ASTF_ERR_UNSUPPORTED;
    }

    return ASTF_ERR_NONE;
}

astf_errno_t astf_impl::get_config(astf_config_idx_t config_idx, int64_t* config_val_ptr) {

    if(!config_val_ptr) {
        handle_error(ASTF_ERR_VALUE_INVALID, "get_config(): Invalid pointer argument to return config information.");
        return ASTF_ERR_VALUE_INVALID;
    }

    switch(config_idx) {
        case ASTF_CFG_RAW_MODE:
            // Return the inverse of the compressed mode flag
            *config_val_ptr = 1LL - format_mode.flags.compressed;
            break;
        case ASTF_CFG_ZLIB_MODE:
            // Return the zlib mode flag directly
            *config_val_ptr = (int64_t) format_mode.flags.use_zlib;
            break;
        case ASTF_CFG_ERROR_LEVEL:
            *config_val_ptr = (int64_t) error_reporting_level;
            break;
        case ASTF_CFG_VERBOSE_LEVEL:
            // Currently only verbosity level 0 and 1 exist
            *config_val_ptr = (int64_t) verbosity_level;
            break;
        case ASTF_CFG_VERSION:
            *config_val_ptr = (int64_t) tracefile_version.single;
            break;
        default:
            handle_error(ASTF_ERR_UNSUPPORTED, "get_config(): Configuration index 0x%lx not recognized.", (long) config_idx);
            return ASTF_ERR_UNSUPPORTED;
    }
    return ASTF_ERR_NONE;
}

astf_errno_t astf_impl::open_read(const char* filename) {
    if(tracefile_open || tracefile_closed) {
        handle_error(ASTF_ERR_ALREADY_OPEN, "open_read(): Could not open trace file: \"%s\" - "
                                            "already opened previously for file: \"%s\"",
                                            filename, io.get_trace_file_name());
        return ASTF_ERR_ALREADY_OPEN;
    }

    // use a method-local IO object so that file handles/resources are cleaned up
    // immediately, if we exit with an error condition.
    trace_io_type_t io(this);
    const auto open_result = io.open_read(filename);
    if (open_result != ASTF_ERR_NONE) {
        handle_error(open_result, "open_read(): could not open trace file \"%s\"", filename);
        return open_result;
    }

    // Should read header now and determine how to deal with stream(s) within the file
    io.read((uint8_t*)&fileheader_cache, sizeof(astf_record), sizeof(astf_record));

    // Verify the four magic header bytes
    if((fileheader_cache.generic.type != ASTF_REC_FILE_HEADER) ||
        fileheader_cache.fileheader.magic_header[0] != 'S' ||
        fileheader_cache.fileheader.magic_header[1] != 'T' ||
        fileheader_cache.fileheader.magic_header[2] != 'F') {

        handle_error(ASTF_ERR_HEADER_INVALID, "open_read(): Header did not match ASTF magic bytes in trace file: \"%s\". "
                                              "Not an ASTF file or format mismatch?", io.get_trace_file_name());
        return ASTF_ERR_HEADER_INVALID;
    }

    // Verify the version information from the trace
    tracefile_version.parts.major = fileheader_cache.fileheader.version_major;
    tracefile_version.parts.minor = fileheader_cache.fileheader.version_minor;

    if(tracefile_version.single < version_min_read) {
        handle_error(ASTF_ERR_VERSION, "open_read(): Trace file in old unsupported format. File: %d.%d, minimum supported: %d.%d",
                                        tracefile_version.parts.major, tracefile_version.parts.minor, version_min_read >> 8, version_min_read & 0xff);
        return ASTF_ERR_VERSION;
    }

    if(tracefile_version.single > version_libastf) {
        handle_error(ASTF_ERR_VERSION, "open_read(): Trace file format newer than library version. File: %d.%d, libastf version: %d.%d",
                                        tracefile_version.parts.major, tracefile_version.parts.minor, version_major, version_minor);
        return ASTF_ERR_VERSION;
    }

    // Compressed flag used to be raw_trace flag with inverted semantics before ASTF 0.10
    // Patch the fileheader accordingly if it is a pre 0.10 trace
    if(tracefile_version.single < 0x000A)
        fileheader_cache.fileheader.format_cfg.flags.compressed = 1 - fileheader_cache.fileheader.format_cfg.flags.compressed;

    format_mode = fileheader_cache.fileheader.format_cfg;

    // Now parse compression information from the header
    if(format_mode.flags.compressed == 0) {
        // RAW mode, no init needed
    } else if(format_mode.flags.use_zlib) {
        // Zlib mode

        // Initialize Zlib state
        zlib_state.zalloc = Z_NULL;
        zlib_state.zfree = Z_NULL;
        zlib_state.opaque = Z_NULL;

        int ret = inflateInit(&zlib_state);

        if(ret != Z_OK) {
            handle_error(ASTF_ERR_ZLIB_ERROR, "open_read(): Zlib decompression initialization error, code: %d", ret);
            return ASTF_ERR_ZLIB_ERROR;
        }

        // Size of the buffer that Zlib will decompress from (and will be filled with read())
        // Note: This may conflict in the future if we implement mmap()ing traces
        compressed_size = 128 * 1024;
        compressed_buffer = (uint8_t*) malloc(compressed_size);

        if(compressed_buffer == NULL) {
            handle_error(ASTF_ERR_ZLIB_ERROR, "open_read(): Failed to allocate read buffer for Zlib decompression.");
            return ASTF_ERR_ZLIB_ERROR;
        }

        zlib_state.next_out = 0;
        zlib_state.avail_out = 0;
        zlib_state.next_in = compressed_buffer;
        zlib_state.avail_in = 0;
    } else {
        // Default, LZMA mode

        // Initialize LZMA decompression state
        lzma_state = LZMA_STREAM_INIT;

        // Note: Second argument is memory usage limit (should we limit this?)
        lzma_ret ret = lzma_stream_decoder(&lzma_state, UINT64_MAX, 0);

        if(ret != LZMA_OK) {
            handle_error(ASTF_ERR_LZMA_ERROR, "open_read(): LZMA decompression initialization error, code: %d", ret);
            return ASTF_ERR_LZMA_ERROR;
        }

        // Size of the buffer that LZMA will decompress from (and will be filled with read())
        // Note: This may conflict in the future if we implement mmap()ing traces
        compressed_size = 128 * 1024;
        compressed_buffer = (uint8_t*) malloc(compressed_size);

        if(compressed_buffer == NULL) {
            handle_error(ASTF_ERR_LZMA_ERROR, "open_read(): Failed to allocate read buffer for LZMA decompression.");
            return ASTF_ERR_LZMA_ERROR;
        }

        lzma_state.next_out = 0;
        lzma_state.avail_out = 0;
        lzma_state.next_in = compressed_buffer;
        lzma_state.avail_in = 0;
    }

    // We've successfully opened the trace.
    tracefile_open = true;
    write_mode = false;

    // move the local io object into the member var - we now own the resources
    this->io = std::move(io);

    return ASTF_ERR_NONE;
}

astf_errno_t astf_impl::open_write(const char* filename, astf_features_t feature_cfg) {

    if(tracefile_open || tracefile_closed) {
        handle_error(ASTF_ERR_ALREADY_OPEN, "open_write(): Could not open trace file: \"%s\" - "
                                            "already opened previously for file: \"%s\"",
                                            filename, io.get_trace_file_name());
        return ASTF_ERR_ALREADY_OPEN;
    }

    // use a method-local IO object so that file handles/resources are cleaned up
    // immediately, if we exit with an error condition.
    trace_io_type_t io(this);
    const auto open_result= io.open_write(filename);
    if (open_result != ASTF_ERR_NONE) {
        handle_error(open_result, "open_write(): Could not open trace file for writing: \"%s\"", filename);
        return open_result;
    }

    if(format_mode.flags.compressed == 0) {
        // RAW, don't need to init anything
    } else if(format_mode.flags.use_zlib) {
        // Initialize Zlib state
        zlib_state.zalloc = Z_NULL;
        zlib_state.zfree = Z_NULL;
        zlib_state.opaque = Z_NULL;

        // Use level 3 to enable deflate_fast mode (we override the tunings)
        constexpr int level = 3;

        // These tuned options give us 2x speed and loses -15% compression compared
        // to level 6, beating level 1 and level 2 in both speed and compression
        // on Basic/BasicPlus traces. It achieves around 9x compression on average.
        // This should be re-evaluated and measured again when we expand the format.
        constexpr int good_length = 4;  // Has no effect in deflate_fast mode
        constexpr int max_lazy = 0;     // Don't waste time on storing stuff in the hash chain
                                        // Note that this parameter does *not* mean lazy in fast mode!
        constexpr int nice_length = 24; // This turned out to be more optimal than 32, which
                                        // would have matched record size, this is ~5% faster
        constexpr int max_chain = 9;    // Best tradeoff in speed/compression for the above

        // For comparison, our tuning compared to level 1, 2 and 6 from zlib:
        //          good lazy nice chain mode
        // libastf: {4,    0,  24,   9, deflate_fast}
        // zlib 1:  {4,    4,   8,   4, deflate_fast} this is Z_BEST_SPEED
        // zlib 2:  {4,    5,  16,   8, deflate_fast}
        // zlib 6:  {8,   16, 128, 128, deflate_slow} this is Z_DEFAULT_COMPRESSION

        int ret = deflateInit(&zlib_state, level);
        if(ret != Z_OK) {
            handle_error(ASTF_ERR_ZLIB_ERROR, "open_write(): Zlib compression initialization error, code: %d", ret);
            return ASTF_ERR_ZLIB_ERROR;
        }

        // Apply tuned compression parameters
        ret = deflateTune(&zlib_state, good_length, max_lazy, nice_length, max_chain);
        if(ret != Z_OK) {
            handle_error(ASTF_ERR_ZLIB_ERROR, "open_write(): Zlib parameter tuning initialization error, code: %d", ret);
            return ASTF_ERR_ZLIB_ERROR;
        }

        // Size of the buffer that Zlib will compress to (and will be emptied to the fd with write())
        compressed_size = 64 * 1024;
        compressed_buffer = (uint8_t*) malloc(compressed_size);

        if(compressed_buffer == NULL) {
            handle_error(ASTF_ERR_ZLIB_ERROR, "open_write(): Failed to allocate write buffer for Zlib compression.");
            return ASTF_ERR_ZLIB_ERROR;
        }

        zlib_state.next_out = compressed_buffer;
        zlib_state.avail_out = compressed_size;
        zlib_state.next_in = 0;
        zlib_state.avail_in = 0;
    } else {
        // Initialize LZMA state
        lzma_state = LZMA_STREAM_INIT;

        lzma_options_lzma opt_lzma {};

        // These tuned options give us 10x speed and +6.5% compression compared
        // to preset 9, on Basic/BasicPlus traces, for +18% more memory usage.
        // This achieves around 140-150x compression on average at 2.7x slower than zlib.
        // This should be re-evaluated and measured again when we expand the format.
        opt_lzma.dict_size = 1U << 27;  // Increase dictionary by 2x, improves mostly compression
                                        // but gives some speed improvement as well
        opt_lzma.lc = 0;                // Should be 0, non-zero helps for compressing text
        opt_lzma.lp = 4;                // 3 or 4 performed best, 4 on average better. This sets
                                        // the assumed literal alignment to 16-bytes.
        opt_lzma.pb = 4;                // 4 for 16-byte alignment is the best match for ASTF
                                        // This is the highest setting, 5/32-byte is not supported
        opt_lzma.preset_dict = nullptr;
        opt_lzma.mode = LZMA_MODE_FAST; // Enabling FAST mode is half of the speedup
        opt_lzma.nice_len = 256;        // Increase from 64->256 to look for longer matches,
                                        // this improves compression (max is 273)
        opt_lzma.mf = LZMA_MF_HC3;      // Changing BT4->HC3 gives a huge speedup at a slightly
                                        // worse compression, 4-5x faster. Uses less memory,
                                        // about -38%, allowing for a larger dictionary.
        opt_lzma.depth = 0;             // 0 means auto-determine search depth and was found
                                        // to be better on average than hand tuned values

        // The initialization call we use requires a filter chain to be specified, this
        // specifies the default filter chain:
        lzma_filter filters[2];
        filters[0].id = LZMA_FILTER_LZMA2;
        filters[0].options = &opt_lzma;
        filters[1].id = LZMA_VLI_UNKNOWN;

        // Init
        lzma_ret ret = lzma_stream_encoder(&lzma_state, filters, LZMA_CHECK_CRC64);

        if(ret != LZMA_OK) {
            handle_error(ASTF_ERR_LZMA_ERROR, "open_write(): LZMA compression initialization error, code: %d", ret);
            return ASTF_ERR_LZMA_ERROR;
        }

        // Size of the buffer that LZMA will compress to (and will be emptied to the fd with write())
        compressed_size = 64 * 1024;
        compressed_buffer = (uint8_t*) malloc(compressed_size);

        if(compressed_buffer == NULL) {
            handle_error(ASTF_ERR_LZMA_ERROR, "open_write(): Failed to allocate write buffer for LZMA compression.");
            return ASTF_ERR_LZMA_ERROR;
        }

        lzma_state.next_out = compressed_buffer;
        lzma_state.avail_out = compressed_size;
        lzma_state.next_in = 0;
        lzma_state.avail_in = 0;
    }

    // Prepare generic header values
    fileheader_cache.generic.type = ASTF_REC_FILE_HEADER;
    fileheader_cache.fileheader.magic_header[0] = 'S';
    fileheader_cache.fileheader.magic_header[1] = 'T';
    fileheader_cache.fileheader.magic_header[2] = 'F';
    fileheader_cache.fileheader.version_major = tracefile_version.parts.major;
    fileheader_cache.fileheader.version_minor = tracefile_version.parts.minor;

    // Write the used format and features header
    fileheader_cache.fileheader.format_cfg = format_mode;
    fileheader_cache.fileheader.feature_cfg = feature_cfg;

    tracefile_open = true;
    write_mode = true;

    this->io = std::move(io);
    return ASTF_ERR_NONE;
}

astf_errno_t astf_impl::close(void) {
    if(!tracefile_open || tracefile_closed) {
        handle_error(ASTF_ERR_NOT_OPEN, "close(): Trying to close a trace that is not open.");
        return ASTF_ERR_NOT_OPEN;
    }

    // Handle esoteric case where the header has not been written yet (empty trace file?)
    if(write_mode && !fileheader_written) {
        fileheader_written = true;

        // Write the generated header to the trace
        astf_errno_t err = io.write((uint8_t*) &fileheader_cache, sizeof(astf_record));
        if(err != ASTF_ERR_NONE) {
            return err;
        }
    }

    if(format_mode.flags.compressed == 0) {
        // Nothing special to close RAW trace
    } else if(format_mode.flags.use_zlib) {
        if(write_mode) {
            // If we were writing, make sure we end the written Zlib stream properly and flush all to the file
            int ret;
            if(zlib_state.avail_out != 0) {
                ret = deflate(&zlib_state, Z_FINISH);
            } else {
                // Force write first
                ret = Z_OK;
            }
            // Z_OK means write more data and call again, stream end means we're really done...
            while(ret == Z_OK) {
                if(io.write(compressed_buffer, compressed_size - zlib_state.avail_out)) {
                    handle_error(last_error, "close(): Error while flushing Zlib write buffers when closing trace file: \"%s\"", io.get_trace_file_name());
                    return last_error;
                }
                zlib_state.avail_out = compressed_size;
                zlib_state.next_out = compressed_buffer;
                ret = deflate(&zlib_state, Z_FINISH);
            }
            if(ret != Z_STREAM_END) {
                handle_error(ASTF_ERR_ZLIB_ERROR, "close(): Zlib error closing stream, not seen Z_STREAM_END but code: %d", ret);
                return ASTF_ERR_ZLIB_ERROR;
            }

            // Is there still data in the compression buffer that we need to write out?
            if(zlib_state.avail_out != compressed_size) {
                if(io.write(compressed_buffer, compressed_size - zlib_state.avail_out)) {
                    handle_error(last_error, "close(): Error while flushing Zlib write buffers when closing trace file: \"%s\"", io.get_trace_file_name());
                    return last_error;
                }
            }
            // Unlike LZMA, Zlib has separate cleanup calls for inflate/deflate mode
            deflateEnd(&zlib_state);
        } else {
            inflateEnd(&zlib_state);
        }

        free(compressed_buffer);
    } else {
        // Close LZMA trace
        if(write_mode) {
            // If we were writing, make sure we end the written LZMA stream properly and flush all to the file
            lzma_ret ret = lzma_code(&lzma_state, LZMA_FINISH);
            // LZMA_OK means write more data and call again, stream end means we're really done...
            while(ret == LZMA_OK) {
                if(io.write(compressed_buffer, compressed_size - lzma_state.avail_out)) {
                    handle_error(last_error, "close(): Error while flushing LZMA write buffers when closing trace file: \"%s\"", io.get_trace_file_name());
                    return last_error;
                }
                lzma_state.avail_out = compressed_size;
                lzma_state.next_out = compressed_buffer;
                ret = lzma_code(&lzma_state, LZMA_FINISH);
            }
            if(ret != LZMA_STREAM_END) {
                handle_error(ASTF_ERR_LZMA_ERROR, "close(): LZMA error closing stream, not seen LZMA_STREAM_END but code: %d", ret);
                return ASTF_ERR_LZMA_ERROR;
            }

            // Is there still data in the compression buffer that we need to write out?
            if(lzma_state.avail_out != compressed_size) {
                if(io.write(compressed_buffer, compressed_size - lzma_state.avail_out)) {
                    handle_error(last_error, "close(): Error while flushing LZMA write buffers when closing trace file: \"%s\"", io.get_trace_file_name());
                    return last_error;
                }
            }
        }
        lzma_end(&lzma_state);
        free(compressed_buffer);
    }

    io.sync();

    const auto result = io.close();
    if(result != ASTF_ERR_NONE) {
        handle_error(result, "close(): Unexpected I/O error when closing trace file: \"%s\"", io.get_trace_file_name());
        return result;
    };

    tracefile_open = false;
    tracefile_closed = true;

    return ASTF_ERR_NONE;
}

size_t astf_impl::read_raw(astf_record* buffer, size_t nrecords) {

    // Handle raw reading;
    size_t requested_bytes = nrecords * sizeof(astf_record);
    uint8_t* byte_buffer_p = (uint8_t*) buffer;

    if(partial_read) {
        // If we have a partial record lying around, copy that to the buffer first
        memcpy(buffer, partial_buffer, partial_read);
        byte_buffer_p += partial_read;
    }

    size_t read_bytes = partial_read + io.read(byte_buffer_p, sizeof(astf_record) - partial_read, requested_bytes - partial_read);

    // If we couldn't read any further bytes and our reader indicated EOF, signal it
    if(read_bytes == 0 && io.is_eof()) {
        last_error = ASTF_ERR_EOF;
        last_error_cstr = NULL;
        return 0;
    }

    // Did we read the whole requested chunk? Then we can exit early
    if(requested_bytes == read_bytes) {
        partial_read = 0;
        return nrecords;
    }

    // We didn't read the whole chunk, need to check if we need to save a partial chunk
    size_t records_read = read_bytes / sizeof(astf_record);
    partial_read = read_bytes % sizeof(astf_record);
    if(partial_read) {
        if(io.is_eof()) {
            // This means we read an incomplete record at the end of the stream and it appears truncated/corrupted
            handle_error(ASTF_ERR_FILE_ERROR, "read(): Incomplete record near end of trace file, trace corrupt/truncated? File: \"%s\"", io.get_trace_file_name());
            return records_read;
        }

        // Copy the partially read record to the partial buffer, to be re-used on next read
        memcpy(partial_buffer, &buffer[records_read], partial_read);
        handle_verbose(1, "read(): Handled partial read of %d bytes, copied %d bytes to partial buffer.", read_bytes, partial_read);
    }

    return records_read;
}

size_t astf_impl::read_lzma(astf_record* buffer, size_t nrecords) {
    lzma_state.next_out = (uint8_t*) buffer;
    lzma_state.avail_out = nrecords * sizeof(astf_record);
    size_t records_read = 0;
    lzma_ret ret = LZMA_OK;

    if(partial_read) {
        // If we have a partial record lying around, copy that to the buffer first
        memcpy(buffer, partial_buffer, partial_read);
        lzma_state.next_out += partial_read;
        lzma_state.avail_out -= partial_read;
    }

    while(lzma_state.avail_out) {
        if(lzma_state.avail_in == 0 && (!io.is_eof())) {
            size_t bytes_read = io.read(compressed_buffer, compressed_size, compressed_size);
            if(bytes_read == 0 && (!io.is_eof())) {
                // If we read 0 but not reach EOF, there was a read error
                // We can't run the decoder again as that might override this error, so stop
                break;
            }
            lzma_state.avail_in = bytes_read;
            lzma_state.next_in = compressed_buffer;
        }

        // We should have compressed bytes to process now, run decompressor
        ret = lzma_code(&lzma_state, LZMA_RUN);

        if(ret != LZMA_OK) {
            // Either hit end of stream or an error, stop decoding.
            break;
        }
    }

    const size_t filled_bytes = (nrecords * sizeof(astf_record)) - lzma_state.avail_out;
    records_read = filled_bytes / sizeof(astf_record);
    partial_read = filled_bytes % sizeof(astf_record);

    if(partial_read) {
        if(ret == LZMA_STREAM_END) {
            // This means we read an incomplete record at the end of the stream and it appears truncated/corrupted
            handle_error(ASTF_ERR_FILE_ERROR, "read_lzma(): Incomplete record in compressed stream, trace corrupt/truncated? File: \"%s\"", io.get_trace_file_name());
            return records_read;
        }

        // Copy the partially read record to the partial buffer, to be re-used on next read
        memcpy(partial_buffer, &buffer[records_read], partial_read);
        handle_verbose(1, "read_lzma(): Handled partial read of %d bytes, copied %d bytes to partial buffer.", lzma_state.avail_out, partial_read);
    }

    if(ret == LZMA_STREAM_END) {
        // Do we have any compressed data remaining which may indicate an error?
        if(lzma_state.avail_in > 0) {
            handle_error(ASTF_ERR_FILE_ERROR, "read_lzma(): Bytes remaining after compressed stream, trace corrupt? File: \"%s\"", io.get_trace_file_name());
            return records_read;
        } else if(!io.is_eof()) {
            // It may be that the raw reader has not detected EOF yet, attempt to read one more byte
            // which should fail and signal EOF - or we are dealing with a corrupt file
            lzma_state.avail_in = io.read(compressed_buffer, 1, 1);

            if(lzma_state.avail_in) {
                handle_error(ASTF_ERR_FILE_ERROR, "read_lzma(): Bytes remaining after compressed stream, trace corrupt? File: \"%s\"", io.get_trace_file_name());
                return records_read;
            }
        }

        // If we have no records to return, signal EOF (we know it wasn't an error)
        if(records_read == 0) {
            // Signal EOF
            last_error = ASTF_ERR_EOF;
            last_error_cstr = NULL;
            return 0;
        }
    } else if(ret != LZMA_OK) {
        handle_error(ASTF_ERR_LZMA_ERROR, "read_lzma(): LZMA decompression decoding error, code: %d", ret);
        return records_read;
    }

    return records_read;
}

size_t astf_impl::read_zlib(astf_record* buffer, size_t nrecords) {
    zlib_state.next_out = (uint8_t*) buffer;
    zlib_state.avail_out = nrecords * sizeof(astf_record);
    size_t records_read = 0;
    int ret = Z_OK;

    if(partial_read) {
        // If we have a partial record lying around, copy that to the buffer first
        memcpy(buffer, partial_buffer, partial_read);
        zlib_state.next_out += partial_read;
        zlib_state.avail_out -= partial_read;
    }

    while(zlib_state.avail_out) {
        if(zlib_state.avail_in == 0 && (!io.is_eof())) {
            size_t bytes_read = io.read(compressed_buffer, compressed_size, compressed_size);
            if(bytes_read == 0 && (!io.is_eof())) {
                // If we read 0 but not reach EOF, there was a read error
                // We can't run the decoder again as that might override this error, so stop
                break;
            }
            zlib_state.avail_in = bytes_read;
            zlib_state.next_in = compressed_buffer;
        }

        // We should have compressed bytes to process now, run decompressor
        ret = inflate(&zlib_state, Z_NO_FLUSH);

        if(ret != Z_OK) {
            // Either hit end of stream or an error, stop decoding.
            break;
        }
    }

    const size_t filled_bytes = (nrecords * sizeof(astf_record)) - zlib_state.avail_out;
    records_read = filled_bytes / sizeof(astf_record);
    partial_read = filled_bytes % sizeof(astf_record);

    if(partial_read) {
        if(ret == Z_STREAM_END) {
            // This means we read an incomplete record at the end of the stream and it appears truncated/corrupted
            handle_error(ASTF_ERR_FILE_ERROR, "read_zlib(): Incomplete record in compressed stream, trace corrupt/truncated? File: \"%s\"", io.get_trace_file_name());
            return records_read;
        }

        // Copy the partially read record to the partial buffer, to be re-used on next read
        memcpy(partial_buffer, &buffer[records_read], partial_read);
        handle_verbose(1, "read_zlib(): Handled partial read of %d bytes, copied %d bytes to partial buffer.", zlib_state.avail_out, partial_read);
    }

    if(ret == Z_STREAM_END) {
        // Do we have any compressed data remaining which may indicate an error?
        if(zlib_state.avail_in > 0) {
            handle_error(ASTF_ERR_FILE_ERROR, "read_zlib(): Bytes remaining after compressed stream, trace corrupt? File: \"%s\"", io.get_trace_file_name());
            return records_read;
        } else if(!io.is_eof()) {
            // It may be that the raw reader has not detected EOF yet, attempt to read one more byte
            // which should fail and signal EOF - or we are dealing with a corrupt file
            zlib_state.avail_in = io.read(compressed_buffer, 1, 1);

            if(zlib_state.avail_in) {
                handle_error(ASTF_ERR_FILE_ERROR, "read_zlib(): Bytes remaining after compressed stream, trace corrupt? File: \"%s\"", io.get_trace_file_name());
                return records_read;
            }
        }

        // If we have no records to return, signal EOF (we know it wasn't an error)
        if(records_read == 0) {
            // Signal EOF
            last_error = ASTF_ERR_EOF;
            last_error_cstr = NULL;
            return 0;
        }
    } else if(ret != Z_OK) {
        handle_error(ASTF_ERR_ZLIB_ERROR, "read_zlib(): Zlib decompression decoding error, code: %d", ret);
        return records_read;
    }

    return records_read;
}

size_t astf_impl::read(astf_record* buffer, size_t nrecords) {

    if(nrecords == 0)
        return 0;

    // Sanity checks that we are open for reading
    if(!tracefile_open || tracefile_closed) {
        handle_error(ASTF_ERR_NOT_OPEN, "read(): Trying to read from a trace that is not open.");
        return 0;
    }

    if(write_mode) {
        handle_error(ASTF_ERR_NOT_READ, "read(): Trying to read from trace file: \"%s\", which is opened for writing.", io.get_trace_file_name());
        return 0;
    }


    size_t records_read = 0;

    if(!fileheader_read) {
        fileheader_read = true;
        buffer[0] = fileheader_cache;
        buffer = &buffer[1];
        if(nrecords == 1)
            return 1;

        nrecords--;
        records_read = 1;
    }

    if(format_mode.flags.compressed == 0) {
        records_read += read_raw(buffer, nrecords);
    } else if(format_mode.flags.use_zlib) {
        records_read += read_zlib(buffer, nrecords);
    } else {
        records_read += read_lzma(buffer, nrecords);
    }

    return records_read;
}

astf_errno_t astf_impl::write_lzma(const astf_record* buffer, size_t nrecords) {
    lzma_state.next_in = (uint8_t*) buffer;
    lzma_state.avail_in = nrecords * sizeof(astf_record);

    while(lzma_state.avail_in > 0) {
        if(lzma_state.avail_out == 0) {
            astf_errno_t retval = io.write(compressed_buffer, compressed_size);
            if(retval != ASTF_ERR_NONE) {
                return retval; // Throw error code up, inner function already did handle_error()
            }
            lzma_state.avail_out = compressed_size;
            lzma_state.next_out = compressed_buffer;
        }

        // We should have space in the compressed buffer to run the compressor now
        lzma_ret ret = lzma_code(&lzma_state, LZMA_RUN);

        if(ret != LZMA_OK) {
            handle_error(ASTF_ERR_LZMA_ERROR, "write(): LZMA compression encoding error, code: %d", ret);
            return ASTF_ERR_LZMA_ERROR;
        }
    }

    return ASTF_ERR_NONE;
}

astf_errno_t astf_impl::write_zlib(const astf_record* buffer, size_t nrecords) {
    zlib_state.next_in = (uint8_t*) buffer;
    zlib_state.avail_in = nrecords * sizeof(astf_record);

    while(zlib_state.avail_in > 0) {
        if(zlib_state.avail_out == 0) {
            astf_errno_t retval = io.write(compressed_buffer, compressed_size);
            if(retval != ASTF_ERR_NONE) {
                return retval; // Throw error code up, inner function already did handle_error()
            }
            zlib_state.avail_out = compressed_size;
            zlib_state.next_out = compressed_buffer;
        }

        // We should have space in the compressed buffer to run the compressor now
        int ret = deflate(&zlib_state, Z_NO_FLUSH);

        if(ret != Z_OK) {
            handle_error(ASTF_ERR_ZLIB_ERROR, "write(): Zlib compression encoding error, code: %d", ret);
            return ASTF_ERR_ZLIB_ERROR;
        }
    }

    return ASTF_ERR_NONE;
}

astf_errno_t astf_impl::write(const astf_record* buffer, size_t nrecords) {

    // Sanity checks that we are open for writing
    if(!tracefile_open || tracefile_closed) {
        handle_error(ASTF_ERR_NOT_OPEN, "write(): Trying to write to a trace that is not open.");
        return ASTF_ERR_NOT_OPEN;
    }

    if(!write_mode) {
        handle_error(ASTF_ERR_NOT_WRITE, "write(): Trying to write to trace file: \"%s\", which is opened for reading.", io.get_trace_file_name());
        return ASTF_ERR_NOT_WRITE;
    }

    if(nrecords == 0)
        return ASTF_ERR_NONE;

    if(!fileheader_written) {
        fileheader_written = true;

        // Safety check which will generate a warning if the first write()
        // starts with an ASTF header record
        if(buffer[0].generic.type == ASTF_REC_FILE_HEADER)
            handle_warning("write(): First write sequence should not start with a header record.");

        // Write the generated header to the trace
        astf_errno_t err = io.write((uint8_t*) &fileheader_cache, sizeof(astf_record));
        if(err != ASTF_ERR_NONE) {
            return err;
        }
    }

    astf_errno_t retval;
    if(format_mode.flags.compressed == 0) {
        retval = io.write((uint8_t*) buffer, nrecords * sizeof(astf_record));
    } else if(format_mode.flags.use_zlib) {
        retval = write_zlib(buffer, nrecords);
    } else {
        retval = write_lzma(buffer, nrecords);
    }

    return retval;
}

inline void astf_impl::handle_error(astf_errno_t error_code, const char *fmt, ... ) {
    last_error = error_code;

    // Preserve errno around printing functions
    int errno_bak = errno;

    memset(last_error_buf, 0, 256);

    // Handle formatting of error message with variable args
    // We are limited to 255 characters due to the buffer size
    // so very long error messages (e.g. including long path names)
    // may end up truncated.
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(last_error_buf, 256, fmt, ap);
    va_end(ap);

    last_error_cstr = last_error_buf;

    // Restore errno after print
    errno = errno_bak;

    // Is error handling done by calling library?
    // Then, no handling required here.
    if(error_reporting_level == ASTF_ERRORLVL_NONE)
        return;

    // If originating from a libc/syscall, errno may be set and yield additional info
    if(errno)
        perror("libastf: Encountered error on last libc call");

    // Preserve errno around printing functions
    errno_bak = errno;

    fprintf(stderr, "libastf: %s\n", last_error_buf);

    // Should errors be fatal and result into abort?
    if(error_reporting_level >= ASTF_ERRORLVL_ERR_ABORT)
        abort();

    // When we return, restore errno again
    errno = errno_bak;
}

inline void astf_impl::handle_warning(const char *fmt, ... ) {
    // Is error handling done by calling library?
    // Then, no handling required here.
    if(error_reporting_level < ASTF_ERRORLVL_WARN)
        return;

    // Preserve errno
    int errno_bak = errno;

    // Handle actual printing with variable args
    fprintf(stderr, "libastf (Warning): ");
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fprintf(stderr, "\n");

    // Should warnings be fatal and result into abort?
    if(error_reporting_level >= ASTF_ERRORLVL_WARN_ABORT)
        abort();

    // When we return, use original errno again
    errno = errno_bak;
}

inline void astf_impl::handle_verbose(int level, const char *fmt, ...) {

    if(verbosity_level < level)
        return;

    // Preserve errno
    int errno_bak = errno;

    // Handle actual printing with variable args
    // (Could possibly dump some additional debug info? e.g. which file was open etc?)
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fprintf(stderr, "\n");

    // When we return, use original errno again
    errno = errno_bak;
}
