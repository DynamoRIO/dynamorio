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

/* Validates the running kernel's BPF Type Format (BTF) binary data (typically
 * /sys/kernel/btf/vmlinux) and resolves the base struct page and struct folio layout
 * needed to decode tracefs kprobe events.
 *
 * BTF is the Linux kernel's compact binary representation of its own C type
 * definitions (structs, fields, and enums). See Linux Documentation/bpf/btf.rst
 * (https://docs.kernel.org/bpf/btf.html) and include/uapi/linux/btf.h for the format
 * specification. A BTF v1 file consists of a fixed header followed by two sections:
 *   1. A type section holding variable-length type records assigned sequential type IDs
 *      starting at 1 (type ID 0 represents void).
 *   2. A string section holding NUL-terminated names referenced by byte offset, starting
 *      with an empty string at offset 0 for unnamed types or members.
 *
 * Both the format definitions and parser methods below follow Section 2 of btf.rst.
 */

#include "v2p_check_kernel_support.h"

#include <errno.h>
#include <stdint.h>
#include <string.h>

#include <unordered_map>
#include <vector>

#include "dr_api.h"

namespace dynamorio {
namespace drmemtrace {
namespace {

/***************************************************************************
 * Linux BTF v1 On-Disk Format Definitions (btf.rst Section 2)
 */

// Local definitions of the Linux BTF v1 on-disk format (include/uapi/linux/btf.h).
// Linux treats BTF v1 as a stable userspace ABI. Newer kernels may append optional
// fields or new type kinds, while pre-existing fields remain unchanged in the same
// struct layout.

// File header constants and 24-byte base prefix (btf.rst Section 2, linux/btf.h).
constexpr uint16_t BTF_HDR_MAGIC = 0xeb9f;
constexpr uint8_t BTF_HDR_VERSION = 1;

struct btf_header_t {
    uint16_t magic;
    uint8_t version;
    uint8_t flags;
    uint32_t hdr_len;
    // Byte offsets (from the end of the hdr_len header, not byte 0) and byte lengths of
    // the type and string sections in the BTF file.
    uint32_t type_off;
    uint32_t type_len;
    uint32_t str_off;
    uint32_t str_len;
};
static_assert(sizeof(btf_header_t) == 24, "btf_header_t must match 24-byte BTF prefix");

// Type kind numbers and 12-byte common type header (btf.rst Section 2.2, linux/btf.h).
enum btf_kind_t : uint32_t {
    BTF_KIND_UNKN = 0,
    BTF_KIND_INT = 1,
    BTF_KIND_PTR = 2,
    BTF_KIND_ARRAY = 3,
    BTF_KIND_STRUCT = 4,
    BTF_KIND_UNION = 5,
    BTF_KIND_ENUM = 6,
    BTF_KIND_FWD = 7,
    BTF_KIND_TYPEDEF = 8,
    BTF_KIND_VOLATILE = 9,
    BTF_KIND_CONST = 10,
    BTF_KIND_RESTRICT = 11,
    BTF_KIND_FUNC = 12,
    BTF_KIND_FUNC_PROTO = 13,
    BTF_KIND_VAR = 14,
    BTF_KIND_DATASEC = 15,
    BTF_KIND_FLOAT = 16,
    BTF_KIND_DECL_TAG = 17,
    BTF_KIND_TYPE_TAG = 18,
    BTF_KIND_ENUM64 = 19,
    BTF_KIND_MAX = BTF_KIND_ENUM64,
};

struct btf_type_t {
    // Byte offset into the string section for this type's name (0 if unnamed).
    uint32_t name_off;
    // Bit-packed type metadata: kind (btf_kind_t, bits 24..30), trailing entry count
    // vlen (such as struct members or enum constants, bits 0..23), and kind_flag
    // (bit 31, kind-specific meaning such as struct bitfield mode).
    uint32_t info;
    // Byte size for sized types (INT, ENUM, STRUCT, UNION, DATASEC, ENUM64), or the
    // target type ID for indirection types (PTR, TYPEDEF, qualifiers, TYPE_TAG).
    uint32_t size_or_type;
};
static_assert(sizeof(btf_type_t) == 12, "btf_type_t must match 12-byte BTF record");

// Bitfield extractors from linux/btf.h.
#define BTF_INFO_KIND(info) (((info) >> 24) & 0x7fU)
#define BTF_INFO_VLEN(info) ((info) & 0xffffffU)
#define BTF_INFO_KFLAG(info) (((info) >> 31) != 0)

// Trailing 32-bit descriptor following BTF_KIND_INT (btf.rst Section 2.2.1).
constexpr size_t BTF_INT_PAYLOAD_BYTES = 4;
#define BTF_INT_OFFSET(data) (((data) >> 16) & 0xffU)
#define BTF_INT_BITS(data) ((data) & 0xffU)

// Trailing member record for BTF_KIND_STRUCT and BTF_KIND_UNION (btf.rst 2.2.4, 2.2.5).
struct btf_member_t {
    uint32_t name_off;
    uint32_t type;
    // Bit offset from start of struct, or (bitfield_size << 24 | bit_offset) when the
    // enclosing struct/union's kind_flag bit is set.
    uint32_t offset;
};
static_assert(sizeof(btf_member_t) == 12, "btf_member_t must match 12-byte BTF member");

#define BTF_MEMBER_BITFIELD_SIZE(offset) ((offset) >> 24)
#define BTF_MEMBER_BIT_OFFSET(offset) ((offset) & 0xffffffU)

// Trailing name/value entries for 32-bit and 64-bit C enums (btf.rst 2.2.6, 2.2.19).
struct btf_enum_t {
    uint32_t name_off;
    uint32_t val;
};
static_assert(sizeof(btf_enum_t) == 8, "btf_enum_t must match 8-byte BTF enum");

struct btf_enum64_t {
    uint32_t name_off;
    uint32_t val_lo32;
    uint32_t val_hi32;
};
static_assert(sizeof(btf_enum64_t) == 12, "btf_enum64_t must match 12-byte BTF enum64");

// Trailing payload sizes for BTF kinds we skip over without decoding (btf.rst
// Section 2.2).
constexpr size_t BTF_ARRAY_PAYLOAD_BYTES = 12;
constexpr size_t BTF_PARAM_ENTRY_BYTES = 8;
constexpr size_t BTF_VAR_PAYLOAD_BYTES = 4;
constexpr size_t BTF_DATASEC_ENTRY_BYTES = 12;
constexpr size_t BTF_DECL_TAG_PAYLOAD_BYTES = 4;

/***************************************************************************
 * File Reading and BTF Payload Sizing
 */

// Upper bound on BTF file size read into memory (typical vmlinux BTF is 5-8 MB).
constexpr size_t MAX_INPUT_FILE_BYTES = 64 * 1024 * 1024;

// Recursion depth caps to guard against infinite recursion on corrupted BTF input.
constexpr int MAX_TYPE_CHAIN_DEPTH = 16;
constexpr int MAX_NESTED_TYPE_DEPTH = 8;

// Index entry pairing a copied 12-byte BTF type header with the byte offset of its
// trailing payload in the file buffer (payload format depends on kind).
struct parsed_btf_type_t {
    btf_type_t rec = {};
    size_t payload_off = 0;
};

// Reads a bounded file (such as a kernel BTF file) completely into memory. Returns false
// on open or read failure, an empty file, or a file larger than MAX_INPUT_FILE_BYTES.
bool
read_file_bytes(const std::string &path, std::string &out)
{
    out.clear();
    file_t fd = dr_open_file(path.c_str(), DR_FILE_READ);
    if (fd == INVALID_FILE)
        return false;
    char buf[16384];
    bool ok = true;
    for (;;) {
        ssize_t n = dr_read_file(fd, buf, sizeof(buf));
        if (n == -EINTR)
            continue;
        if (n < 0) {
            ok = false;
            break;
        }
        if (n == 0)
            break;
        const size_t got = static_cast<size_t>(n);
        if (got > MAX_INPUT_FILE_BYTES - out.size()) {
            ok = false;
            break;
        }
        out.append(buf, got);
    }
    dr_close_file(fd);
    if (!ok) {
        out.clear();
        return false;
    }
    return !out.empty();
}

// Returns the byte length of the trailing payload that immediately follows a btf_type_t
// record of the given kind and vlen (btf.rst Section 2.2). Returns false for
// unrecognized kinds or lengths that would overflow size_t.
bool
type_payload_size(uint32_t kind, uint32_t vlen, size_t &size_out)
{
    size_t elem_size = 0;
    switch (kind) {
    case BTF_KIND_INT: size_out = BTF_INT_PAYLOAD_BYTES; return true;
    case BTF_KIND_ARRAY: size_out = BTF_ARRAY_PAYLOAD_BYTES; return true;
    case BTF_KIND_STRUCT:
    case BTF_KIND_UNION: elem_size = sizeof(btf_member_t); break;
    case BTF_KIND_ENUM: elem_size = sizeof(btf_enum_t); break;
    case BTF_KIND_FUNC_PROTO: elem_size = BTF_PARAM_ENTRY_BYTES; break;
    case BTF_KIND_VAR: size_out = BTF_VAR_PAYLOAD_BYTES; return true;
    case BTF_KIND_DATASEC: elem_size = BTF_DATASEC_ENTRY_BYTES; break;
    case BTF_KIND_DECL_TAG: size_out = BTF_DECL_TAG_PAYLOAD_BYTES; return true;
    case BTF_KIND_ENUM64: elem_size = sizeof(btf_enum64_t); break;
    default:
        // All other known kinds carry no trailing payload beyond btf_type_t.
        if (kind == BTF_KIND_UNKN || kind > BTF_KIND_MAX)
            return false;
        size_out = 0;
        return true;
    }
    if (static_cast<size_t>(vlen) > SIZE_MAX / elem_size)
        return false;
    size_out = static_cast<size_t>(vlen) * elem_size;
    return true;
}

/***************************************************************************
 * BTF Parser and Base Kernel Layout Validator
 */

// Parses in-memory BTF v1 binary data, indexes its named structs and enum constants,
// and validates the struct page and struct folio layout. The caller owns the raw BTF
// buffer and must keep it alive during validate(). Any fatal format or layout errors
// are appended to errors_.
class btf_checker_t {
public:
    btf_checker_t(const std::string &btf_path, v2p_kernel_plan_t &plan,
                  std::vector<std::string> &errors)
        : btf_path_(btf_path)
        , plan_(plan)
        , errors_(errors)
    {
    }

    // Parses the BTF binary data and checks the required page and folio layout. Returns
    // false only if the BTF data itself cannot be parsed or indexed.
    bool
    validate(const std::string &raw)
    {
        size_t type_start = 0;
        size_t type_end = 0;
        if (!parse_header(raw, type_start, type_end))
            return false;
        if (!index_types(type_start, type_end))
            return false;
        validate_page_and_folio_layout();
        return true;
    }

private:
    // Validates the BTF v1 header and section bounds, saves the string section range,
    // and outputs the type section byte range [type_start_out, type_end_out). See
    // btf.rst Sections 2 and 2.1, linux/btf.h, and kernel/bpf/btf.c.
    bool
    parse_header(const std::string &raw, size_t &type_start_out, size_t &type_end_out)
    {
        if (raw.size() < sizeof(btf_header_t)) {
            add_error("BTF header is truncated");
            return false;
        }
        btf_header_t hdr = {};
        memcpy(&hdr, raw.data(), sizeof(hdr));
        if (hdr.magic != BTF_HDR_MAGIC ||         // BTF file signature (0xeb9f).
            hdr.version != BTF_HDR_VERSION ||     // Only BTF v1 format is supported.
            hdr.flags != 0 ||                     // Reserved flags must be zero in v1.
            hdr.hdr_len < sizeof(btf_header_t) || // Must cover the 24-byte base prefix.
            hdr.hdr_len > raw.size() ||           // Header cannot extend past EOF.
            (hdr.type_off % 4) != 0) {            // Type section must be 4-byte aligned.
            add_error("BTF header has unexpected magic, version, or layout");
            return false;
        }

        // Section offsets are relative to hdr_len. Widen to uint64_t before adding two
        // 32-bit values so malformed headers cannot overflow.
        const uint64_t type_start = static_cast<uint64_t>(hdr.hdr_len) + hdr.type_off;
        const uint64_t type_end = type_start + hdr.type_len;
        const uint64_t str_start = static_cast<uint64_t>(hdr.hdr_len) + hdr.str_off;
        const uint64_t str_end = str_start + hdr.str_len;
        // Per btf.rst Section 2.1, the string section must start with a NUL byte
        // representing the empty string.
        if (type_end > raw.size() || // Type section exceeds file.
            str_end > raw.size() ||  // String section exceeds file.
            hdr.str_len == 0 ||      // String table cannot be empty.
            raw[static_cast<size_t>(str_start)] != '\0') { // Must begin with NUL byte.
            add_error("BTF sections exceed file bounds or lack leading null byte");
            return false;
        }

        raw_ = &raw;
        str_start_ = static_cast<size_t>(str_start);
        str_end_ = static_cast<size_t>(str_end);
        // Per btf.rst Section 2.2, type ID 0 represents void, so reserve slot 0.
        types_.assign(1, {});
        type_start_out = static_cast<size_t>(type_start);
        type_end_out = static_cast<size_t>(type_end);
        return true;
    }

    // Returns the NUL-terminated string at byte offset off inside the BTF string table
    // (btf.rst Section 2.1), or an empty string if off is out of bounds or unterminated.
    const char *
    get_btf_str(uint32_t off) const
    {
        if (raw_ == nullptr || off >= str_end_ - str_start_)
            return "";
        const size_t pos = str_start_ + static_cast<size_t>(off);
        const char *base = raw_->data() + pos;
        return memchr(base, '\0', str_end_ - pos) != nullptr ? base : "";
    }

    // Walks every btf_type_t record in [type_start, type_end) sequentially (btf.rst
    // Section 2.2), checks its kind and payload bounds, assigns its type ID in types_,
    // and indexes named structs and enum pageflags constants.
    bool
    index_types(size_t type_start, size_t type_end)
    {
        size_t pos = type_start;
        while (pos < type_end) {
            if (sizeof(btf_type_t) > type_end - pos) {
                add_error("BTF type record header is truncated");
                return false;
            }
            btf_type_t rec = {};
            memcpy(&rec, raw_->data() + pos, sizeof(rec));
            const size_t payload_off = pos + sizeof(rec);

            const uint32_t kind = BTF_INFO_KIND(rec.info);
            const uint32_t vlen = BTF_INFO_VLEN(rec.info);
            size_t payload = 0;
            if (!type_payload_size(kind, vlen, payload)) {
                add_error("BTF contains unrecognized type kind " + std::to_string(kind));
                return false;
            }
            if (payload > type_end - payload_off) {
                add_error("BTF type payload exceeds type section");
                return false;
            }

            const uint32_t type_id = static_cast<uint32_t>(types_.size());
            types_.push_back({ rec, payload_off });

            // Forward declarations use BTF_KIND_FWD separately (btf.rst Section 2.2.7),
            // so BTF_KIND_STRUCT entries are complete struct definitions.
            if (kind == BTF_KIND_STRUCT) {
                const char *tname = get_btf_str(rec.name_off);
                if (tname[0] != '\0')
                    structs_.emplace(tname, type_id);
            } else if ((kind == BTF_KIND_ENUM || kind == BTF_KIND_ENUM64) &&
                       strcmp(get_btf_str(rec.name_off), "pageflags") == 0) {
                index_enum_values(kind, vlen, payload_off);
            }

            pos = payload_off + payload;
        }
        return true;
    }

    // Verifies that a kernel struct field we plan to read via kprobes as a raw
    // expected_bytes-wide integer is genuinely a plain, byte-aligned scalar integer
    // (rejecting pointers, mismatched widths, and bitfields). Handles two BTF formats:
    //   1. BTF_KIND_INT (btf.rst Section 2.2.1): checks the type's byte size plus the
    //      trailing 32-bit bit-offset/bit-width word to reject sub-word bitfields.
    //   2. Single-field BTF_KIND_STRUCT (btf.rst Section 2.2.4): Linux wraps some
    //      integer fields (such as struct page::flags via memdesc_flags_t) in a
    //      one-member struct for type safety while keeping identical raw integer
    //      layout, so we unwrap the sole non-bitfield member at offset 0 recursively.
    //      Recursion is capped at MAX_NESTED_TYPE_DEPTH to guard against corrupted BTF
    //      input.
    bool
    is_plain_int_type(uint32_t type_id, uint32_t expected_bytes, int depth = 0) const
    {
        if (depth > MAX_NESTED_TYPE_DEPTH)
            return false;
        type_id = resolve_base_type_id(type_id);
        if (type_id == 0)
            return false;
        const parsed_btf_type_t &ent = types_[type_id];
        const uint32_t kind = BTF_INFO_KIND(ent.rec.info);

        if (kind == BTF_KIND_INT) {
            if (ent.rec.size_or_type != expected_bytes)
                return false;
            uint32_t int_data = 0;
            memcpy(&int_data, raw_->data() + ent.payload_off, sizeof(int_data));
            return BTF_INT_OFFSET(int_data) == 0 &&
                BTF_INT_BITS(int_data) == expected_bytes * 8;
        }
        if (kind == BTF_KIND_STRUCT && BTF_INFO_VLEN(ent.rec.info) == 1 &&
            ent.rec.size_or_type == expected_bytes) {
            btf_member_t member = {};
            memcpy(&member, raw_->data() + ent.payload_off, sizeof(member));
            const bool kflag = BTF_INFO_KFLAG(ent.rec.info);
            if (kflag && BTF_MEMBER_BITFIELD_SIZE(member.offset) != 0)
                return false;
            const uint32_t bit_off =
                kflag ? BTF_MEMBER_BIT_OFFSET(member.offset) : member.offset;
            if (bit_off == 0)
                return is_plain_int_type(member.type, expected_bytes, depth + 1);
        }
        return false;
    }

    // Resolves struct_name::field_name (including fields inside anonymous nested
    // structs and unions) to a byte-aligned offset and BTF type ID (btf.rst Sections
    // 2.2.4 and 2.2.5). Returns false if missing, a bitfield, or not byte-aligned.
    bool
    find_struct_field(const char *struct_name, const char *field_name,
                      uint32_t &byte_offset_out, uint32_t &field_type_out) const
    {
        auto it = structs_.find(struct_name);
        if (it == structs_.end())
            return false;
        uint32_t bit_offset = 0;
        if (!search_members(it->second, field_name, 0, bit_offset, field_type_out) ||
            (bit_offset % 8) != 0) {
            return false;
        }
        byte_offset_out = bit_offset / 8;
        return true;
    }

    // Recursively scans the btf_member_t entries of struct or union type_id starting at
    // base_bits for a particular field (named 'field_name') that is not a bitfield,
    // descending into anonymous inner structs and unions (btf.rst Sections 2.2.4 and
    // 2.2.5). Recursion is capped at MAX_NESTED_TYPE_DEPTH to guard against corrupted
    // BTF input.
    bool
    search_members(uint32_t type_id, const char *field_name, uint32_t base_bits,
                   uint32_t &bit_offset_out, uint32_t &type_out, int depth = 0) const
    {
        type_id = resolve_base_type_id(type_id);
        if (depth > MAX_NESTED_TYPE_DEPTH || type_id == 0)
            return false;
        const parsed_btf_type_t &st = types_[type_id];
        const uint32_t kind = BTF_INFO_KIND(st.rec.info);
        if (kind != BTF_KIND_STRUCT && kind != BTF_KIND_UNION)
            return false;

        const uint32_t vlen = BTF_INFO_VLEN(st.rec.info);
        // Per btf.rst Sections 2.2.4 and 2.2.5, when kind_flag is set, member.offset
        // packs the bitfield width into bits 24..31 and the bit offset into bits 0..23.
        // Otherwise member.offset holds only the bit offset.
        const bool kflag = BTF_INFO_KFLAG(st.rec.info);
        for (uint32_t i = 0; i < vlen; ++i) {
            btf_member_t member = {};
            memcpy(&member,
                   raw_->data() + st.payload_off +
                       sizeof(member) * static_cast<size_t>(i),
                   sizeof(member));
            const uint32_t rel_bits =
                kflag ? BTF_MEMBER_BIT_OFFSET(member.offset) : member.offset;
            if (rel_bits > UINT32_MAX - base_bits)
                continue;
            const uint32_t m_bits = base_bits + rel_bits;
            const char *mname = get_btf_str(member.name_off);
            if (strcmp(mname, field_name) == 0) {
                // Reject bitfields because kprobe fetch arguments only read byte-sized
                // scalars.
                if (kflag && BTF_MEMBER_BITFIELD_SIZE(member.offset) != 0)
                    return false;
                bit_offset_out = m_bits;
                type_out = member.type;
                return true;
            }
            // Anonymous nested structs and unions have an empty member name
            // (name_off == 0) and expose their fields in the enclosing struct's
            // namespace. Unnamed struct members are permitted in kernel/bpf/btf.c.
            if (member.name_off == 0 &&
                search_members(member.type, field_name, m_bits, bit_offset_out, type_out,
                               depth + 1)) {
                return true;
            }
        }
        return false;
    }

    // Indexes each C enum constant (such as PG_head inside enum pageflags) trailing a
    // BTF enum record. BTF encodes 32-bit enums as 8-byte btf_enum_t entries (btf.rst
    // Section 2.2.6) and 64-bit enums as 12-byte btf_enum64_t entries split into low
    // and high 32-bit halves (btf.rst Section 2.2.19).
    void
    index_enum_values(uint32_t kind, uint32_t vlen, size_t payload_off)
    {
        for (uint32_t i = 0; i < vlen; ++i) {
            uint32_t name_off = 0;
            uint64_t val = 0;
            if (kind == BTF_KIND_ENUM) {
                btf_enum_t item = {};
                memcpy(&item,
                       raw_->data() + payload_off + sizeof(item) * static_cast<size_t>(i),
                       sizeof(item));
                name_off = item.name_off;
                val = item.val;
            } else {
                btf_enum64_t item = {};
                memcpy(&item,
                       raw_->data() + payload_off + sizeof(item) * static_cast<size_t>(i),
                       sizeof(item));
                name_off = item.name_off;
                val = (static_cast<uint64_t>(item.val_hi32) << 32) | item.val_lo32;
            }
            const char *ename = get_btf_str(name_off);
            if (ename[0] != '\0')
                enums_.emplace(ename, val);
        }
    }

    // Resolves a BTF type chain across C type modifiers and tags
    // ([type_tag]* -> [const | volatile | restrict | typedef]* -> base_type) to the
    // underlying base type ID (btf.rst Sections 2.2 and 2.2.18). Returns 0 for void or
    // out-of-range IDs. Traversal is capped at MAX_TYPE_CHAIN_DEPTH to guard against
    // corrupted BTF input, returning 0 if exceeded.
    uint32_t
    resolve_base_type_id(uint32_t type_id) const
    {
        for (int depth = 0;
             depth < MAX_TYPE_CHAIN_DEPTH && type_id > 0 && type_id < types_.size();
             ++depth) {
            const uint32_t kind = BTF_INFO_KIND(types_[type_id].rec.info);
            if (kind == BTF_KIND_TYPEDEF || kind == BTF_KIND_VOLATILE ||
                kind == BTF_KIND_CONST || kind == BTF_KIND_RESTRICT ||
                kind == BTF_KIND_TYPE_TAG) {
                type_id = types_[type_id].rec.size_or_type;
            } else {
                return type_id;
            }
        }
        return 0;
    }

    // Validates the Linux struct page and struct folio layout invariants that our
    // kprobes rely on to turn page/folio pointers into PFNs and compound page sizes.
    void
    validate_page_and_folio_layout()
    {
        // Read and save the exact byte size of struct page, which probes divide a page
        // pointer's offset from vmemmap by to obtain a page frame number. Reject zero or
        // unaligned values.
        auto page_it = structs_.find("page");
        const uint32_t page_sz =
            (page_it != structs_.end()) ? types_[page_it->second].rec.size_or_type : 0;
        if (page_sz == 0 || (page_sz % sizeof(uint64_t)) != 0) {
            add_error("sizeof(struct page) in BTF is " + std::to_string(page_sz) +
                      " bytes, expected a non-zero 8-byte multiple");
        } else {
            plan_.struct_page_size = page_sz;
        }

        // Verify struct page::flags is a plain 8-byte integer at offset 0 so kprobes
        // can read the flags word directly from a page or folio pointer with no offset.
        uint32_t off = 0;
        uint32_t ftype = 0;
        if (!find_struct_field("page", "flags", off, ftype) || off != 0 ||
            !is_plain_int_type(ftype, 8)) {
            add_error("struct page::flags is missing or not an 8-byte value at +0");
        }

        // Verify struct folio embeds struct page at offset 0 so kprobes can treat a
        // struct folio pointer as its head struct page pointer for both vmemmap PFN
        // arithmetic and flags reads.
        uint32_t base_type_id = 0;
        if (!find_struct_field("folio", "page", off, ftype) || off != 0 ||
            (base_type_id = resolve_base_type_id(ftype)) == 0 ||
            page_it == structs_.end() || base_type_id != page_it->second) {
            add_error("struct folio::page is missing or not at +0");
        }

        // Locate enum pageflags::PG_head inside the 64-bit flags word. A single struct
        // page describes one base page (typically 4 KB), whereas a compound head page
        // represents a multi-page allocation (such as a 2 MB transparent hugepage)
        // spanning 1 << order base pages. The tracker checks this bit on each event to
        // know whether the mapping is a single page or a compound allocation whose
        // order byte must be read.
        auto pg_head_it = enums_.find("PG_head");
        if (pg_head_it == enums_.end() || pg_head_it->second >= 64)
            add_error("enum pageflags::PG_head not found in BTF");
        else
            plan_.pg_head_bit = static_cast<uint32_t>(pg_head_it->second);

        // Locate the byte holding the compound folio allocation order (so a compound
        // mapping spans 1 << order base pages). Check folio::_folio_order first, then
        // fall back to the low byte of the 8-byte folio::_flags_1 slot.
        auto folio_it = structs_.find("folio");
        const uint64_t folio_sz =
            (folio_it != structs_.end()) ? types_[folio_it->second].rec.size_or_type : 0;
        if (find_struct_field("folio", "_folio_order", off, ftype)) {
            if (is_plain_int_type(ftype, 1) &&
                static_cast<uint64_t>(off) + 1 <= folio_sz) {
                plan_.folio_order_byte_off = off;
            } else {
                add_error("struct folio::_folio_order is not a 1-byte integer within "
                          "struct folio");
            }
        } else if (find_struct_field("folio", "_flags_1", off, ftype) &&
                   is_plain_int_type(ftype, 8) &&
                   static_cast<uint64_t>(off) + 8 <= folio_sz) {
#if !defined(__BYTE_ORDER__) || __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#    error Reading the low byte of folio::_flags_1 requires a little-endian host
#endif
            plan_.folio_order_byte_off = off;
        } else {
            add_error("unable to resolve struct folio order byte offset in BTF");
        }
    }

    // Appends a formatted fatal BTF error message to errors_.
    void
    add_error(const std::string &detail)
    {
        const std::string label =
            btf_path_.empty() ? "/sys/kernel/btf/vmlinux" : btf_path_;
        errors_.push_back(
            "(CRITICAL) " + label + " (" + detail +
            ") - cannot decode kernel page/folio metadata for live V2P tracking");
    }

    // Non-owning pointer to the raw BTF bytes passed to validate().
    const std::string *raw_ = nullptr;
    // Start offset and exclusive end offset of the BTF string section inside raw_.
    size_t str_start_ = 0;
    size_t str_end_ = 0;
    // Path label used only to format error messages (the file is read before constructing
    // this checker).
    std::string btf_path_;
    // Output struct populated with resolved kernel page and folio offsets.
    v2p_kernel_plan_t &plan_;
    // Error messages collected during validation.
    std::vector<std::string> &errors_;
    // Parsed BTF type records indexed by BTF type ID (slot 0 is reserved for void).
    std::vector<parsed_btf_type_t> types_;
    // Map from struct name to its BTF type ID in types_.
    std::unordered_map<std::string, uint32_t> structs_;
    // Map from enum pageflags constant name (such as PG_head) to its unsigned 64-bit
    // value.
    std::unordered_map<std::string, uint64_t> enums_;
};

} // namespace

/***************************************************************************
 * Public Entry Point
 */

bool
v2p_check_kernel_support(const std::string &btf_path, v2p_kernel_plan_t &plan_out,
                         std::string &error_out)
{
    plan_out = {};
    error_out.clear();

    std::string btf_raw;
    if (btf_path.empty() || !read_file_bytes(btf_path, btf_raw)) {
        const std::string label = btf_path.empty() ? "/sys/kernel/btf/vmlinux" : btf_path;
        error_out = "(CRITICAL) " + label +
            " (unable to read kernel BTF, CONFIG_DEBUG_INFO_BTF required) - cannot "
            "decode kernel page/folio metadata for live V2P tracking";
        return false;
    }

    std::vector<std::string> errors;
    btf_checker_t checker(btf_path, plan_out, errors);
    checker.validate(btf_raw);
    if (errors.empty())
        return true;
    plan_out = {};
    for (const std::string &err : errors) {
        if (!error_out.empty())
            error_out += "\n";
        error_out += err;
    }
    return false;
}

} // namespace drmemtrace
} // namespace dynamorio
