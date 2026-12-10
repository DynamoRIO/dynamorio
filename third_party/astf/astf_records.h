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
 *  Header describing individual records for Arm ASTF
 *  (Architectural Structured Trace Format)
 *
 *  Version 0.12.0
 */

#ifndef ASTF_RECORDS_H
#define ASTF_RECORDS_H

#include <stdint.h>

// Version of the ASTF layout defined by this file
#define ASTF_VERSION_MAJOR 0
#define ASTF_VERSION_MINOR 12

// ----------------------------------------------------------------------------

// Individual record types, set in the first byte of every 32-byte record
typedef enum {
    ASTF_REC_INVALID = 0, // Reserved value, should never be encountered in a trace

    // Architectural state contents
    ASTF_REC_INSTR = 1, // Instruction with PC, opcode, effective address and properties
    ASTF_REC_REGINFO =
        2, // Register information update, new architectural value of up to two registers
    ASTF_REC_TRAP =
        5, // Trap/exception/interrupt taken on/after last instruction or exception return
    ASTF_REC_EXTRA_EA = 7, // Additional effective addresses information for an
                           // instruction which has multiple accesses
    ASTF_REC_CONTEXT = 8,  // Switch in execution state or context

    // Metadata records
    ASTF_REC_FILE_HEADER = 65, // Header record, value corresponds to ASCII Character 'A'
                               // to form magic "ASTF" bytes
    ASTF_REC_STRING = 67,      // Start of metadata string, and total size
    ASTF_REC_STRING_CONT = 68, // String continuation; Next 31 characters of string
    ASTF_REC_TIMESTAMP = 69,   // Time keeping record

    ASTF_REC_MAX = 255 // Maximum possible record type value to fit in 8 bit field
} astf_rectype;

// Generic record which can be used to read type
typedef struct {
    uint8_t type; // "generic" itself has no type associated
    uint8_t data[31];
} astf_record_generic;

// ----------------------------------------------------------------------------

// Extended attribute modes for instructions
typedef enum {
    ASTF_INSTR_XATTR_NONE = 0,  // No extended attributes present
    ASTF_INSTR_XATTR_RANGE = 1, // Xattr field contains EA range
    ASTF_INSTR_XATTR_SME = 2,   // Xattr field contains extra SME information
    ASTF_INSTR_XATTR_LAST = 2
} astf_instr_xattr_mode_t;

// Extended attribute layouts
typedef union {
    uint64_t reserved64;
    uint64_t ea_range;
    struct {
        uint8_t index;
        uint8_t reserved56[7];
    } sme;
} astf_instr_xattr_t;

// Instruction record designed to contain most convenient information.
// Some is redundant if the iword would be decoded, but it is useful/faster
// to know some information up front, e.g. memory access sizes and if this
// is a (taken/non-taken) branch or not.
typedef struct {
    uint8_t type; // Should always be ASTF_REC_INSTR

    uint8_t xattr_mode : 2; // Extended attribute mode, see astf_instr_xattr_mode_t above
    uint8_t reserved6 : 6;
    uint8_t reserved1 : 1;
    uint8_t ea_tagged : 1; // If FEAT_MTE, was this a tag checked memory access?
    uint8_t trap : 1;      // Did this instr take a trap?
    uint8_t is_branch : 1; // Is this instr a branch ?
    uint8_t is_read : 1;   // Did the instr read data from the EA?
    uint8_t is_write : 1;  // Did the instr (successfully) store data to the EA? (if
                           // is_read also set, instr was a read-modify-write atomic)
    uint8_t ea_valid : 1;  // If not a branch, is this a memop? If a branch, was it taken?
    uint8_t extra_eas : 1; // This is an extended memop with one or more additional EAs,
                           // (or misaligned across pages resolving to discontiguous
                           // (I)PAs), expect EXTRA_EA records

    uint8_t
        ea_size; // Size of the memory access minus one (support maximum 256 byte access).

    uint32_t iword; // Raw instruction word
    uint64_t pc;    // Address of this instruction (program counter)
    uint64_t
        ea; // Effective address (VA) of the instruction; memory access or branch target
    astf_instr_xattr_t xattr; // Extended attribute field(s)
} astf_record_instr;

// ----------------------------------------------------------------------------

typedef enum {
    ASTF_REGTYPE_INVALID = 0,

    ASTF_REGTYPE_INTEGER = 1, // General purpose integer registers, R0..R30 only. Does not
                              // use R31 for SP or Zero register
    ASTF_REGTYPE_SP = 2,      // Banked SP stack pointer registers, reflecting SP_ELx
    ASTF_REGTYPE_SYSTEM =
        3, // System or special pupose registers, using system register encoding space

    ASTF_REGTYPE_MAX = 255 // Maximum possible register file value to fit in 8 bit field
} astf_regtype_t;

// Register update record, representing an update to the architectural register state
typedef struct {
    uint8_t type; // Should always be ASTF_REC_REGINFO

    uint8_t reserved8;
    uint8_t regtype[2]; // Register type for first and second register update, uses
                        // astf_regtype_t
    uint16_t index[2];  // Register index for first and second register update
    uint64_t value[2];  // Actual 64-bit first and second register data values

    uint64_t reserved64;
} astf_record_reginfo;

// ----------------------------------------------------------------------------

// Trap/exception categories used for trap_type field
typedef enum {
    ASTF_TRAP_TYPE_SYNC = 0,   // Synchronous Exception
    ASTF_TRAP_TYPE_SERROR = 1, // SError
    ASTF_TRAP_TYPE_IRQ = 2,    // IRQ
    ASTF_TRAP_TYPE_FIQ = 3,    // FIQ
    ASTF_TRAP_TYPE_ERET = 4,   // Exception Return
    ASTF_TRAP_TYPE_RESET = 5   // PE Reset
    // Values 6-7 are Reserved
} astf_trap_type_t;

typedef enum {
    ASTF_SYSCALL_TYPE_NONE = 0, // Other
    ASTF_SYSCALL_TYPE_SVC = 1,  // System call to EL1
    ASTF_SYSCALL_TYPE_HVC = 2,  // Hypervisor call to EL2
    ASTF_SYSCALL_TYPE_SMC = 3   // Firmware call to EL3
} astf_syscall_type_t;

// Record to represent traps, exceptions, interrupts. It captures both entering
// and returning from a handler, showing how the PC is redirected after this
// event. Additional meta data on which exception occurred.
typedef struct {
    uint8_t type; // Should always be ASTF_REC_TRAP

    uint8_t reserved8;

    uint8_t trap_type : 3; // See astf_trap_type_t above
    uint8_t reserved1a : 1;
    uint8_t syscall_type : 2; // See astf_syscall_type_t above
    uint8_t reserved2 : 2;
    uint8_t is_virtual : 1; // Was it a virtualized vIRQ, vFIQ or vSError?
    uint8_t reserved1b : 1;
    uint8_t ec : 6; // Exception class for Sync and SE (also reported in ESR_ELx)

    uint16_t syscall_index; // Syscall, Hypercall or Firmware call index (SVC/HVC/SMC)

    uint16_t reserved16;
    uint64_t target_pc; // PC that the trap/exception redirected to

    uint64_t reserved128[2]; // Space for future expansion
} astf_record_trap;

// ----------------------------------------------------------------------------

// Record to represent up to two additional memory accesses for instructions
// that have multiple memory accesses
typedef struct {
    uint8_t type; // Should always be ASTF_REC_EXTRA_EA

    uint8_t mem0_reserved8;
    uint8_t mem0_reserved5 : 5;
    uint8_t mem0_tagged : 1;   // If FEAT_MTE, was this a tag checked memory access?
    uint8_t mem0_is_read : 1;  // If set, this is a read access
    uint8_t mem0_is_write : 1; // If set, this is a write access
    uint8_t mem0_size;         // Memory access size in bytes minus one (max 256)

    uint32_t mem0_reserved32;

    uint64_t mem0_addr; // First memory access address

    uint8_t mem1_valid : 1; // Is the mem1 access info filled and valid?
    uint8_t extra_eas : 1;  // Do more extra_ea records follow this one associated with
                            // this instruction?
    uint8_t mem1_addr_range : 1; // mem1_addr field is valid but contains a range-access
                                 // size for mem0_addr
    uint8_t reserved5 : 5;

    uint8_t mem1_reserved8;
    uint8_t mem1_reserved5 : 5;
    uint8_t mem1_tagged : 1;   // If FEAT_MTE, was this a tag checked memory access?
    uint8_t mem1_is_read : 1;  // If set, this is a read access
    uint8_t mem1_is_write : 1; // If set, this is a write access
    uint8_t mem1_size;         // Memory access size in bytes minus one (max 256)

    uint32_t mem1_reserved32;

    uint64_t mem1_addr; // Second memory access address
} astf_record_extra_ea;

// ----------------------------------------------------------------------------

// Record with executing context information, both architecturally (EL, N/NS, T/H),
// as well as metadata from the workload (PID/TID executing, if known)
typedef struct {
    uint8_t type;            // Should always be ASTF_REC_CONTEXT
    uint8_t pstate_sm : 1;   // If FEAT_SME, Streaming SVE mode enabled/disabled
    uint8_t pstate_dit : 1;  // If FEAT_DIT, Data independent timing enabled/disabled
    uint8_t pstate_ssbs : 1; // If FEAT_SSBS, Speculative store bypass allowed/disallowed
    uint8_t reserved5a : 5;
    uint16_t reserved16;
    uint16_t
        evl : 4; // If FEAT_SVE or FEAT_SME, Effective vector length (equal to VL or SVL)
    uint16_t reserved12 : 12;
    uint8_t unsupported : 1; // PE is in an unsupported execution mode (e.g. AArch32),
                             // does not reflect PSTATE.IL
    uint8_t mte_tcf : 2;     // If FEAT_MTE, effective current Tag Check Fault mode (none,
                             // sync, async, asymm)
    uint8_t reserved5b : 5;
    uint8_t el : 2;        // Exception Level
    uint8_t reserved2 : 2; // Reserved for future expansion
    uint8_t secure : 1;    // secure/nonsecure mode
    uint8_t handler : 1;   // thread/handler mode, if not set, EL > 0 uses SP_EL0, if set,
                           // ELx uses SP_ELx
    uint8_t pid_valid : 1; // pid field holds valid data
    uint8_t tid_valid : 1; // tid field holds valid data
    uint64_t pid;          // Currently executing process ID (if available)
    uint64_t tid;          // Currently executing thread ID (if available)

    uint64_t reserved64; // Space for future expansion

} astf_record_context;

// ----------------------------------------------------------------------------

// Trace features configuration information
// 64 bits of configuration flags indicating which features are present in this trace.
// These flags are to provide information to trace consumers about the trace contents.
// This struct is needed to write a trace to pass to the astf_open_write() call.
typedef union {
    struct {
        uint64_t reginfo : 2; // 0b00: trace does not contain values
                              // 0b01: trace contains register updates for integer
                              // registers and flags 0b10 and 0b11: Reserved
        uint64_t reserved3 : 3;   // Reserved for future use, must be 0
        uint64_t single_el : 1;   // if set to 1, this a filtered trace with only one EL
                                  // (Basic level trace)
        uint64_t timestamps : 1;  // if set to 1, time information available in this trace
                                  // using timestamp records
        uint64_t reserved57 : 57; // Reserved for future use
    } flags;
    uint64_t data64;
} astf_features_t;

// Internally used data structure in trace header to indicate how record stream has been
// encoded Generated and used by libastf -- should not be written/modified by trace
// readers/writers/models When all format_cfg flags are set to 0, trace will be in RAW
// format.
typedef union {
    struct {
        uint64_t compressed : 1;  // 0: RAW, uncompressed, trace 1: compressed trace
        uint64_t use_zlib : 1;    // If trace is compressed, 0: Use LZMA, 1: Use Zlib
        uint64_t reserved62 : 62; // Reserved for future use
    } flags;
    uint64_t data64;
} astf_format_cfg_t;

// Fileheader of ASTF, every ASTF trace should start with these 32 bytes
typedef struct {
    uint8_t type;            // Should always be ASTF_REC_FILE_HEADER (or value 'A')
    uint8_t magic_header[3]; // Should always contain 'STF' to form 'ASTF' as the first
                             // four bytes of the file

    uint8_t version_major; // Major file format version number
    uint8_t version_minor; // Minor file format version number

    uint16_t reserved16;

    astf_format_cfg_t format_cfg; // Internal configuration information about how the
                                  // record stream is encoded

    astf_features_t feature_cfg; // Trace content/features flags

    uint64_t reserved64; // Space for future expansion

} astf_record_fileheader;

// ----------------------------------------------------------------------------

// Record to start a metadata string
// (Only NULL terminated if < 28 chars in this record)
typedef struct {
    uint8_t type; // Should always be ASTF_REC_STRING
    uint8_t reserved8;
    uint16_t size; // Up to 65535 character long strings, excluding NULL termination byte
    char string[28]; // String contents, up to first 28 bytes
} astf_record_string;

// ----------------------------------------------------------------------------

// Record to continue a metadata string
// (Only NULL terminated if < 31 chars remaining in this record)
typedef struct {
    uint8_t type;    // Should always be ASTF_REC_STRING_CONT
    char string[31]; // String contents, next up to 31 bytes
} astf_record_string_cont;

// ----------------------------------------------------------------------------

// Units of time we can capture in timestamp records
// (currently there's only one type)
typedef enum {
    ASTF_TIME_UNIT_INVALID = 0,
    ASTF_TIME_UNIT_USEC = 1, // Only use value[0] to record a timestamp in micro-seconds
    ASTF_TIME_UNIT_MAX = 255 // Make sure we fit in 8-bit values
} astf_timeunit_t;

// Timestamp record to track the progress of time
typedef struct {
    uint8_t type; // Should always be ASTF_REC_TIMESTAMP

    uint8_t unit; // One of astf_timeunit_t above
    uint16_t reserved16;
    uint32_t reserved32;
    uint64_t value[2]; // Up to two counter values can be recorded
    uint64_t reserved64;
} astf_record_timestamp;

// ----------------------------------------------------------------------------

// Final ASTF record type, superimposing all the individual record types,
// as well as providing some raw data access fields.
typedef union {
    astf_record_generic generic;         // Generic accessor to determine type
    astf_record_instr instr;             // ASTF_REC_INSTR
    astf_record_reginfo reginfo;         // ASTF_REC_REGINFO
    astf_record_trap trap;               // ASTF_REC_TRAP
    astf_record_extra_ea extra_ea;       // ASTF_REC_EXTRA_EA
    astf_record_context context;         // ASTF_REC_CONTEXT
    astf_record_fileheader fileheader;   // ASTF_REC_FILE_HEADER
    astf_record_string string;           // ASTF_REC_STRING
    astf_record_string_cont string_cont; // ASTF_REC_STRING_CONT
    astf_record_timestamp timestamp;     // ASTF_REC_TIMESTAMP

    uint8_t raw_bytes[sizeof(astf_record_generic) / sizeof(uint8_t)];
    uint64_t raw_dwords[sizeof(astf_record_generic) / sizeof(uint64_t)];
} astf_record;

#endif // ASTF_RECORDS_H
