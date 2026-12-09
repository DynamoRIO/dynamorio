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
 *  These are the stable interfaces for C and C++
 *
 *  Version 0.12.0
 */

#include "astf_impl.hh"

// Wrappers to provide a C interface
extern "C" {
    astf_impl* astf_init(astf_preset_t config_preset) {
        return new astf_impl(config_preset);
    }

    astf_errno_t astf_configure(astf_impl* context, astf_config_idx_t config_idx, int64_t config_val) {
        return context->configure(config_idx, config_val);
    }

    astf_errno_t astf_get_config(astf_impl* context, astf_config_idx_t config_idx, int64_t* config_val_ptr) {
        return context->get_config(config_idx, config_val_ptr);
    }

    astf_errno_t astf_open_read(astf_impl* context, const char* filename) {
        return context->open_read(filename);
    }

    astf_errno_t astf_open_write(astf_impl* context, const char* filename, astf_features_t feature_cfg) {
        return context->open_write(filename, feature_cfg);
    }

    astf_errno_t astf_close(astf_impl* context) {
        astf_errno_t ret = context->close();
        if(ret == ASTF_ERR_NONE)
            delete context;
        return ret;
    }

    size_t astf_read(astf_impl* context, astf_record* buffer, size_t nrecords) {
        return context->read(buffer, nrecords);
    }

    astf_errno_t astf_write(astf_impl* context, const astf_record* buffer, size_t nrecords) {
        return context->write(buffer, nrecords);
    }

    astf_errno_t astf_get_error(const astf_impl* context) {
        return context->get_error();
    }

    const char* astf_get_error_cstr(const astf_impl* context) {
        return context->get_error_cstr();
    }

} // End extern "C"

// Stable interface wrapper for the C++ interface (PIMPL)
astf_ctx::astf_ctx(astf_preset_t config_preset) {
    pimpl = new astf_impl(config_preset);
}

astf_ctx::~astf_ctx(void) {
    delete pimpl;
    pimpl = nullptr;
}

astf_errno_t astf_ctx::configure(astf_config_idx_t config_idx, int64_t config_val) {
    return pimpl->configure(config_idx, config_val);
}

astf_errno_t astf_ctx::get_config(astf_config_idx_t config_idx, int64_t* config_val_ptr) {
    return pimpl->get_config(config_idx, config_val_ptr);
}

astf_errno_t astf_ctx::open_read(const char* filename) {
    return pimpl->open_read(filename);
}

astf_errno_t astf_ctx::open_write(const char* filename, astf_features_t feature_cfg) {
    return pimpl->open_write(filename, feature_cfg);
}

astf_errno_t astf_ctx::close(void) {
    astf_errno_t ret = pimpl->close();
    return ret;
}

size_t astf_ctx::read(astf_record* buffer, size_t nrecords) {
    return pimpl->read(buffer, nrecords);
}

astf_errno_t astf_ctx::write(const astf_record* buffer, size_t nrecords) {
    return pimpl->write(buffer, nrecords);
}

astf_errno_t astf_ctx::get_error(void) const {
    return pimpl->get_error();
}

const char* astf_ctx::get_error_cstr(void) const {
    return pimpl->get_error_cstr();
}
