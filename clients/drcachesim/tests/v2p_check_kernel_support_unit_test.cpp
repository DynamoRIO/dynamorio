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

// Offline unit tests for v2p_check_kernel_support() using synthetic BTF v1 files.

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <unistd.h>
#include <vector>

#include "dr_api.h"
#include "test_helpers.h"
#include "tracer/v2p_tracefs/v2p_check_kernel_support.h"

namespace dynamorio {
namespace drmemtrace {
namespace {

// Linux BTF v1 constants (include/uapi/linux/btf.h) used to build synthetic binaries.
constexpr uint16_t BTF_MAGIC = 0xeb9f;
constexpr uint8_t BTF_VERSION = 1;
enum btf_kind_t : uint32_t {
    KIND_INT = 1,
    KIND_PTR = 2,
    KIND_ARRAY = 3,
    KIND_STRUCT = 4,
    KIND_UNION = 5,
    KIND_ENUM = 6,
    KIND_FWD = 7,
    KIND_TYPEDEF = 8,
    KIND_VOLATILE = 9,
    KIND_CONST = 10,
    KIND_RESTRICT = 11,
    KIND_FUNC = 12,
    KIND_FUNC_PROTO = 13,
    KIND_VAR = 14,
    KIND_DATASEC = 15,
    KIND_FLOAT = 16,
    KIND_DECL_TAG = 17,
    KIND_TYPE_TAG = 18,
    KIND_ENUM64 = 19,
};

// Describes one struct or union field for btf_builder_t::add_composite().
struct member_spec_t {
    const char *name;
    uint32_t type;
    uint32_t offset;
    // Set raw_name_off != 0 to emit a deliberate invalid string offset in negative tests.
    uint32_t raw_name_off = 0;
};

// Minimal in-memory encoder for synthetic Linux BTF v1 files. Each add_*() method
// appends one 12-byte btf_type header plus its kind-specific payload words and returns
// its assigned BTF type ID.
class btf_builder_t {
public:
    btf_builder_t()
    {
        // BTF string tables must begin with a NUL byte at offset 0 (btf.rst Section 2.1).
        strings_.push_back('\0');
    }

    // Appends s to the string table and returns its byte offset (0 for empty strings).
    uint32_t
    add_str(const char *s)
    {
        if (s == nullptr || s[0] == '\0')
            return 0;
        const uint32_t off = static_cast<uint32_t>(strings_.size());
        strings_.append(s);
        strings_.push_back('\0');
        return off;
    }

    // Appends a raw BTF type record with any trailing 32-bit payload words.
    uint32_t
    add_type(const char *name, uint32_t kind, uint32_t vlen, uint32_t size_or_type,
             const std::vector<uint32_t> &payload = {}, bool kflag = false)
    {
        const uint32_t info =
            (kflag ? (1U << 31) : 0U) | ((kind & 0x7fU) << 24) | (vlen & 0xffffffU);
        append_u32(types_, add_str(name));
        append_u32(types_, info);
        append_u32(types_, size_or_type);
        for (uint32_t w : payload)
            append_u32(types_, w);
        return next_id_++;
    }

    // Appends a BTF_KIND_INT record. Passing bits == 0 fills all bytes * 8 bits.
    uint32_t
    add_int(const char *name, uint32_t bytes, uint32_t bit_off = 0, uint32_t bits = 0)
    {
        const uint32_t actual_bits = (bits == 0) ? (bytes * 8) : bits;
        return add_type(name, KIND_INT, 0, bytes,
                        { ((bit_off & 0xffU) << 16) | (actual_bits & 0xffU) });
    }

    // Appends a BTF_KIND_STRUCT or BTF_KIND_UNION with the given member list.
    uint32_t
    add_composite(uint32_t kind, const char *name, uint32_t size,
                  const std::vector<member_spec_t> &members, bool kflag = false)
    {
        std::vector<uint32_t> words;
        words.reserve(members.size() * 3);
        for (const member_spec_t &m : members) {
            words.push_back(m.raw_name_off != 0 ? m.raw_name_off : add_str(m.name));
            words.push_back(m.type);
            words.push_back(m.offset);
        }
        return add_type(name, kind, static_cast<uint32_t>(members.size()), size, words,
                        kflag);
    }

    // Appends a 32-bit BTF_KIND_ENUM or 64-bit BTF_KIND_ENUM64 record.
    uint32_t
    add_enum(const char *name, const std::vector<std::pair<const char *, uint64_t>> &vals,
             bool is_64bit = false)
    {
        std::vector<uint32_t> words;
        for (const auto &kv : vals) {
            words.push_back(add_str(kv.first));
            words.push_back(static_cast<uint32_t>(kv.second & 0xffffffffULL));
            if (is_64bit)
                words.push_back(static_cast<uint32_t>(kv.second >> 32));
        }
        return add_type(name, is_64bit ? KIND_ENUM64 : KIND_ENUM,
                        static_cast<uint32_t>(vals.size()), is_64bit ? 8 : 4, words);
    }

    uint32_t
    peek_next_id() const
    {
        return next_id_;
    }

    // Serializes the header, type section, Linux 7.1+ layout section (when non-empty),
    // and string section into a BTF binary. Each layout entry is packed as
    // (info_sz | (elem_sz << 8)) in a 4-byte word.
    std::string
    serialize(uint32_t hdr_len = 24,
              const std::vector<uint32_t> &layout_entries = {}) const
    {
        std::string out;
        char magic_buf[2];
        memcpy(magic_buf, &BTF_MAGIC, sizeof(magic_buf));
        out.append(magic_buf, sizeof(magic_buf));
        out.push_back(static_cast<char>(BTF_VERSION));
        out.push_back('\0'); // Reserved flags byte (must be 0).
        const uint32_t actual_hdr_len =
            (!layout_entries.empty() && hdr_len < 32) ? 32 : hdr_len;
        const uint32_t layout_bytes =
            static_cast<uint32_t>(layout_entries.size() * sizeof(uint32_t));
        const uint32_t layout_off = static_cast<uint32_t>(types_.size());
        const uint32_t str_off = layout_off + layout_bytes;
        append_u32(out, actual_hdr_len);
        append_u32(out, 0); // type_off
        append_u32(out, static_cast<uint32_t>(types_.size()));
        append_u32(out, str_off);
        append_u32(out, static_cast<uint32_t>(strings_.size()));
        if (actual_hdr_len >= 32) {
            append_u32(out, layout_off);
            append_u32(out, layout_bytes);
            if (actual_hdr_len > 32)
                out.append(actual_hdr_len - 32, '\0');
        } else if (actual_hdr_len > 24) {
            out.append(actual_hdr_len - 24, '\0');
        }
        out.append(types_);
        for (uint32_t entry : layout_entries)
            append_u32(out, entry);
        out.append(strings_);
        return out;
    }

private:
    static void
    append_u32(std::string &dst, uint32_t v)
    {
        char buf[4];
        memcpy(buf, &v, sizeof(buf));
        dst.append(buf, sizeof(buf));
    }

    uint32_t next_id_ = 1;
    std::string types_;
    std::string strings_;
};

// Writes bytes to a unique temporary file, runs v2p_check_kernel_support(), and deletes
// the temporary file before returning.
bool
run_check_on_bytes(const std::string &bytes, v2p_kernel_plan_t &plan, std::string &err)
{
    static int counter = 0;
    const std::string path = "/tmp/dr_v2p_btf_test_" + std::to_string(getpid()) + "_" +
        std::to_string(++counter) + ".btf";
    {
        std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
        assert(ofs.is_open());
        ofs.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        ofs.close();
        assert(ofs.good());
    }
    const bool ok = v2p_check_kernel_support(path, plan, err);
    std::remove(path.c_str());
    return ok;
}

// Verifies that bytes is rejected, error_out contains expected_substr, and plan_out is
// reset to all zeros even if earlier checks succeeded before a later check failed.
void
expect_fail(const std::string &bytes, const std::string &expected_substr,
            const char *case_name)
{
    v2p_kernel_plan_t plan = { 99, 99, 99 };
    std::string err;
    const bool ok = run_check_on_bytes(bytes, plan, err);
    if (ok || plan.struct_page_size != 0 || plan.pg_head_bit != 0 ||
        plan.folio_order_byte_off != 0 ||
        err.find(expected_substr) == std::string::npos) {
        std::cerr << "FAIL [" << case_name << "]: ok=" << ok << " err=" << err << "\n";
        exit(1);
    }
}

// Returns a copy of bytes with a single 32-bit word overwritten at byte offset off.
std::string
patch_u32(std::string bytes, size_t off, uint32_t val)
{
    memcpy(&bytes[off], &val, sizeof(val));
    return bytes;
}

// Layout parameters for build_layout_btf(). Defaults form a valid BTF file, so negative
// tests only change the single field they want to break.
struct layout_opts_t {
    uint32_t page_size = 64;
    uint32_t flags_bits = 64;
    uint32_t flags_member_off = 0;
    bool page_kflag = false;
    bool include_folio_order = false;
    uint32_t folio_order_bytes = 1;
    uint32_t folio_order_bit_off = 64 * 8;
    bool include_flags1 = true;
    const char *enum_name = "pageflags";
    uint32_t pg_head_val = 6;
};

// Builds a synthetic BTF file whose struct page, struct folio, and enum pageflags use
// the field sizes, offsets, and names configured in opts.
std::string
build_layout_btf(const layout_opts_t &opts)
{
    btf_builder_t b;
    const uint32_t u64 = b.add_int("u64", 8);
    const uint32_t flags_t = b.add_int("flags_int", 8, 0, opts.flags_bits);
    const uint32_t page =
        b.add_composite(KIND_STRUCT, "page", opts.page_size,
                        { { "flags", flags_t, opts.flags_member_off } }, opts.page_kflag);
    std::vector<member_spec_t> fmembers = { { "page", page, 0 } };
    if (opts.include_folio_order) {
        const uint32_t ord_t = b.add_int("ord_int", opts.folio_order_bytes);
        fmembers.push_back({ "_folio_order", ord_t, opts.folio_order_bit_off });
    }
    if (opts.include_flags1)
        fmembers.push_back({ "_flags_1", u64, 64 * 8 });
    b.add_composite(KIND_STRUCT, "folio", 128, fmembers);
    if (opts.enum_name != nullptr)
        b.add_enum(opts.enum_name, { { "PG_head", opts.pg_head_val } });
    return b.serialize();
}

// Verify valid BTF resolution when _folio_order sits inside anonymous nested structs
// and unions, page::flags is wrapped in a single-field struct behind typedef/const,
// folio::page carries a type_tag, and a decoy enum also defines PG_head.
void
test_valid_folio_order_and_wrappers()
{
    btf_builder_t b;
    const uint32_t u64 = b.add_int("unsigned long", 8);
    const uint32_t u8 = b.add_int("unsigned char", 1);
    const uint32_t wrap =
        b.add_composite(KIND_STRUCT, "memdesc_flags_t", 8, { { "f", u64, 0 } });
    const uint32_t td = b.add_type("flags_t", KIND_TYPEDEF, 0, wrap);
    const uint32_t c_td = b.add_type("", KIND_CONST, 0, td);
    const uint32_t page =
        b.add_composite(KIND_STRUCT, "page", 64, { { "flags", c_td, 0 } });
    const uint32_t tagged_page = b.add_type("rcu", KIND_TYPE_TAG, 0, page);

    // Put _folio_order at +1 byte inside an anonymous struct inside an anonymous union.
    const uint32_t anon_st =
        b.add_composite(KIND_STRUCT, "", 8, { { "_folio_order", u8, 8 } });
    const uint32_t anon_un = b.add_composite(KIND_UNION, "", 8, { { "", anon_st, 0 } });
    b.add_composite(KIND_STRUCT, "folio", 128,
                    { { "page", tagged_page, 0 }, { "", anon_un, 64 * 8 } });

    // Decoy enum after pageflags must not overwrite enum pageflags::PG_head.
    b.add_enum("pageflags", { { "PG_locked", 0 }, { "PG_head", 6 } });
    b.add_enum("decoy_enum", { { "PG_head", 42 } });

    v2p_kernel_plan_t plan;
    std::string err;
    assert(run_check_on_bytes(b.serialize(), plan, err) && err.empty());
    assert(plan.struct_page_size == 64 && plan.pg_head_bit == 6 &&
           plan.folio_order_byte_off == 65);
}

// Verify that validation falls back to 8-byte _flags_1 when _folio_order is absent.
// Also covers ENUM64, an 80-byte struct page, a 32-byte extended header, and skipping
// all remaining BTF v1 kinds.
void
test_valid_flags1_enum64_and_skippable_kinds()
{
    btf_builder_t b;
    const uint32_t u64 = b.add_int("unsigned long", 8);
    const uint32_t page =
        b.add_composite(KIND_STRUCT, "page", 80, { { "flags", u64, 0 } });
    b.add_composite(KIND_STRUCT, "folio", 160,
                    { { "page", page, 0 }, { "_flags_1", u64, 80 * 8 } });
    b.add_enum("pageflags", { { "PG_head", 15 } }, /*is_64bit=*/true);

    // Exercise skipping all remaining BTF v1 kinds (both payload-less and
    // payload-bearing).
    b.add_type("", KIND_PTR, 0, u64);
    b.add_type("", KIND_ARRAY, 0, 0, { u64, u64, 4 });
    b.add_type("fwd_t", KIND_FWD, 0, 0);
    b.add_type("", KIND_VOLATILE, 0, u64);
    b.add_type("", KIND_RESTRICT, 0, u64);
    const uint32_t proto = b.add_type("", KIND_FUNC_PROTO, 1, u64, { 0, u64 });
    b.add_type("fn", KIND_FUNC, 0, proto);
    b.add_type("v", KIND_VAR, 0, u64, { 1 });
    b.add_type("ds", KIND_DATASEC, 1, 8, { 1, 0, 8 });
    b.add_type("f32", KIND_FLOAT, 0, 4);
    b.add_type("tag", KIND_DECL_TAG, 0, u64, { 0 });

    v2p_kernel_plan_t plan;
    std::string err;
    assert(run_check_on_bytes(b.serialize(/*hdr_len=*/32), plan, err) && err.empty());
    assert(plan.struct_page_size == 80 && plan.pg_head_bit == 15 &&
           plan.folio_order_byte_off == 80);
}

// Verify that a Linux 7.1+ layout table allows skipping a newer type kind above 19
// (such as kind 20 with fixed + repeated payload words), and that invalid layout
// headers or unaligned entry sizes are rejected.
void
test_layout_table_for_newer_kinds()
{
    btf_builder_t b;
    // Emit a kind-20 record before struct page with info_sz=4, elem_sz=4, vlen=2
    // (3 payload words = 12 bytes).
    b.add_type("", /*kind=*/20, /*vlen=*/2, 0, { 1, 2, 3 });
    const uint32_t u64 = b.add_int("unsigned long", 8);
    const uint32_t page =
        b.add_composite(KIND_STRUCT, "page", 64, { { "flags", u64, 0 } });
    b.add_composite(KIND_STRUCT, "folio", 128,
                    { { "page", page, 0 }, { "_flags_1", u64, 64 * 8 } });
    b.add_enum("pageflags", { { "PG_head", 6 } });

    // Entries 0..19 are unused because known kinds use BTF_KNOWN_LAYOUTS; entry 20
    // encodes info_sz=4 and elem_sz=4.
    std::vector<uint32_t> layout(21, 0);
    layout[20] = 4U | (4U << 8);

    v2p_kernel_plan_t plan;
    std::string err;
    const std::string valid = b.serialize(/*hdr_len=*/32, layout);
    assert(run_check_on_bytes(valid, plan, err) && err.empty());
    assert(plan.struct_page_size == 64 && plan.pg_head_bit == 6 &&
           plan.folio_order_byte_off == 64);

    // Reject a misaligned layout_off (byte offset 24 in the 32-byte header).
    expect_fail(patch_u32(valid, 24, 2), "BTF layout section has invalid alignment",
                "misaligned_layout_off");

    // Reject a layout entry whose info_sz is not a 4-byte multiple.
    layout[20] = 3U | (4U << 8);
    expect_fail(b.serialize(/*hdr_len=*/32, layout), "unrecognized type kind 20",
                "unaligned_layout_info_sz");
}

// Verify that unreadable files, invalid BTF headers, bad string tables, and truncated
// or unrecognized type records are rejected.
void
test_malformed_headers_and_records()
{
    v2p_kernel_plan_t plan = { 1, 2, 3 };
    std::string err;
    assert(!v2p_check_kernel_support("/tmp/dr_nonexistent_btf_99999", plan, err));
    assert(plan.struct_page_size == 0 && !err.empty());
    expect_fail("", "unable to read kernel BTF", "empty_file");
    expect_fail(std::string(12, '\0'), "BTF header is truncated", "truncated_hdr");

    // Perturb individual header fields on an otherwise valid BTF binary.
    const std::string base = build_layout_btf({});
    std::string bad = base;
    bad[0] = 0; // Bad magic.
    expect_fail(bad, "unexpected magic, version, or layout", "bad_magic");
    bad = base;
    bad[2] = 2; // Unsupported BTF version 2.
    expect_fail(bad, "unexpected magic, version, or layout", "bad_version");
    bad = base;
    bad[3] = 1; // Non-zero reserved flags.
    expect_fail(bad, "unexpected magic, version, or layout", "bad_flags");
    expect_fail(patch_u32(base, 4, 16), "unexpected magic, version, or layout",
                "small_hdr_len");
    expect_fail(patch_u32(base, 8, 2), "unexpected magic, version, or layout",
                "misaligned_type_off");

    // Overwrite the mandatory leading NUL byte of the string section.
    uint32_t str_off = 0;
    memcpy(&str_off, &base[16], sizeof(str_off));
    bad = base;
    bad[24 + str_off] = 'X';
    expect_fail(bad, "lack leading null byte", "missing_leading_nul");

    // Unknown type kind and truncated INT payload.
    btf_builder_t unk;
    unk.add_type("", 25, 0, 0);
    expect_fail(unk.serialize(), "unrecognized type kind 25", "unknown_kind");
    btf_builder_t trunc;
    trunc.add_type("", KIND_INT, 0, 4); // Missing 4-byte INT descriptor.
    expect_fail(trunc.serialize(), "type payload exceeds type section", "trunc_payload");
}

// Verify that invalid page, folio, and enum layouts are rejected (unaligned struct
// page, bitfields, invalid PG_head, invalid or misaligned _folio_order, corrupted
// member name offsets, and cyclic type references).
void
test_invalid_layouts_and_cycles()
{
    layout_opts_t o;
    o.page_size = 60; // Not an 8-byte multiple.
    expect_fail(build_layout_btf(o), "8-byte multiple", "unaligned_page_size");

    o = {};
    o.flags_bits = 60; // Sub-word BTF_KIND_INT bitfield.
    expect_fail(build_layout_btf(o), "struct page::flags", "int_bitfield");

    o = {};
    o.page_kflag = true;
    o.flags_member_off = (32U << 24); // Member bitfield with width 32 in high byte.
    expect_fail(build_layout_btf(o), "struct page::flags", "member_bitfield");

    o = {};
    o.pg_head_val = 64; // Exceeds 64-bit flags word.
    expect_fail(build_layout_btf(o), "PG_head", "pg_head_oob");

    o = {};
    o.enum_name = "other_enum"; // Must belong to enum pageflags specifically.
    expect_fail(build_layout_btf(o), "PG_head", "pg_head_wrong_enum");

    o = {};
    o.include_folio_order = true;
    o.folio_order_bytes = 2; // Must fail instead of falling back to _flags_1.
    expect_fail(build_layout_btf(o), "_folio_order", "wrong_width_folio_order");

    o = {};
    o.include_folio_order = true;
    o.folio_order_bit_off = 128 * 8; // At/past sizeof(struct folio).
    expect_fail(build_layout_btf(o), "_folio_order", "oob_folio_order");

    o = {};
    o.include_folio_order = true;
    o.include_flags1 = false;
    o.folio_order_bit_off = 64 * 8 + 3; // Non-byte-aligned bit offset.
    expect_fail(build_layout_btf(o), "unable to resolve struct folio order",
                "misaligned_folio_order");

    // Out-of-bounds member.name_off must not be mistaken for an anonymous nested struct.
    {
        btf_builder_t b;
        const uint32_t u64 = b.add_int("u64", 8);
        const uint32_t u8 = b.add_int("u8", 1);
        const uint32_t inner =
            b.add_composite(KIND_STRUCT, "inner", 8, { { "_folio_order", u8, 0 } });
        const uint32_t page =
            b.add_composite(KIND_STRUCT, "page", 64, { { "flags", u64, 0 } });
        b.add_composite(KIND_STRUCT, "folio", 128,
                        { { "page", page, 0 }, { "", inner, 64 * 8, 0xdeadbeefU } });
        b.add_enum("pageflags", { { "PG_head", 6 } });
        expect_fail(b.serialize(), "unable to resolve struct folio order",
                    "corrupt_member_name_off");
    }

    // Verify that a self-referential typedef loop stops at the traversal depth limit and
    // returns an error rather than looping indefinitely.
    {
        btf_builder_t b;
        const uint32_t u64 = b.add_int("u64", 8);
        const uint32_t cyc_td = b.peek_next_id();
        b.add_type("cyc", KIND_TYPEDEF, 0, cyc_td);
        const uint32_t page =
            b.add_composite(KIND_STRUCT, "page", 64, { { "flags", cyc_td, 0 } });
        b.add_composite(KIND_STRUCT, "folio", 128,
                        { { "page", page, 0 }, { "_flags_1", u64, 64 * 8 } });
        b.add_enum("pageflags", { { "PG_head", 6 } });
        expect_fail(b.serialize(), "struct page::flags", "cyclic_typedef");
    }

    // Verify that a self-referential anonymous struct loop stops at the recursion depth
    // limit and returns an error rather than recursing indefinitely.
    {
        btf_builder_t b;
        const uint32_t u64 = b.add_int("u64", 8);
        const uint32_t page =
            b.add_composite(KIND_STRUCT, "page", 64, { { "flags", u64, 0 } });
        const uint32_t cyc_st = b.peek_next_id();
        b.add_composite(KIND_STRUCT, "", 8, { { "", cyc_st, 0 } });
        b.add_composite(KIND_STRUCT, "folio", 128,
                        { { "page", page, 0 }, { "", cyc_st, 64 * 8 } });
        b.add_enum("pageflags", { { "PG_head", 6 } });
        expect_fail(b.serialize(), "unable to resolve struct folio order",
                    "cyclic_anon_struct");
    }
}

} // namespace

int
test_main(int argc, const char *argv[])
{
    dr_standalone_init();
    test_valid_folio_order_and_wrappers();
    test_valid_flags1_enum64_and_skippable_kinds();
    test_layout_table_for_newer_kinds();
    test_malformed_headers_and_records();
    test_invalid_layouts_and_cycles();
    dr_standalone_exit();
    std::cerr << "all done\n";
    return 0;
}

} // namespace drmemtrace
} // namespace dynamorio
