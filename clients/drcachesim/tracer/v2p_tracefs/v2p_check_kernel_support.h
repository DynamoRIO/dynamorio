/* **********************************************************
 * Copyright (c) 2026 Google, Inc.  All rights reserved.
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
 * ARE DISCLAIMED. IN NO EVENT SHALL GOOGLE, INC. OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
 * SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
 * CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH
 * DAMAGE.
 */

/* v2p_check_kernel_support: Kernel BTF base layout validator for v2p_tracefs
 * (Linux 6.8+).
 */

#ifndef _V2P_CHECK_KERNEL_SUPPORT_H_
#define _V2P_CHECK_KERNEL_SUPPORT_H_

#ifndef HAS_V2P_TRACEFS
#    error v2p_check_kernel_support.h is only supported when HAS_V2P_TRACEFS is defined
#endif

#include <cstdint>
#include <string>

namespace dynamorio {
namespace drmemtrace {

// Kernel page and folio layout fields resolved from BTF.
struct v2p_kernel_plan_t {
    // Size of struct page in bytes, used to convert a page pointer offset from vmemmap
    // into a page frame number.
    uint32_t struct_page_size = 0;
    // Bit index of PG_head in struct page::flags, used to tell compound head pages apart
    // from single base pages.
    uint32_t pg_head_bit = 0;
    // Byte offset within struct folio of the byte storing the compound allocation order
    // (a compound folio spans 1 << order base pages).
    uint32_t folio_order_byte_off = 0;
};

// Validates kernel BTF at btf_path (defaults to /sys/kernel/btf/vmlinux if empty) and
// resolves the base struct page and struct folio layout required by v2p_tracefs. Returns
// true when validation succeeds. On failure, any error message is stored in error_out.
bool
v2p_check_kernel_support(const std::string &btf_path, v2p_kernel_plan_t &plan_out,
                         std::string &error_out);

} // namespace drmemtrace
} // namespace dynamorio

#endif /* _V2P_CHECK_KERNEL_SUPPORT_H_ */
