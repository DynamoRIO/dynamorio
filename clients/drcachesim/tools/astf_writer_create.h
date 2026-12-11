/* **********************************************************
 * Copyright 2019-2026 Arm Limited and/or its affiliates <open-source-office@arm.com>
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
 * * Neither the name of Arm Limited nor the names of its contributors may be
 *   used to endorse or promote products derived from this software without
 *   specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED. IN NO EVENT SHALL ARM LIMITED OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
 * SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
 * CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH
 * DAMAGE.
 */

/*
 * astf_write_create: Wrapper for drcachesim/ASTF writer tool creation
 */

#ifndef _ASTF_WRITER_CREATE_H_
#    define _ASTF_WRITER_CREATE_H_ 1

/**
 * @file drmemtrace/astf_writer_create.h
 * @brief DrMemtrace to ASTF writer tool.
 */

#    include "analysis_tool.h"

namespace dynamorio {
namespace drmemtrace {

/**
 * Creates an analysis tool which writes out the instructions in ASTF traces
 * in the order they are present in the DrMemtrace. It creates one ASTF trace
 * per CPU, and can use either the CPU information from DrMemtrace or remap
 * the CPUs using the CPU scheduling option provided by the DrCachesim
 * simulator_t object
 */
analysis_tool_t *
astf_writer_create(bool cpu_scheduling, unsigned int num_cores, uint64_t skip_refs,
                   uint64_t sim_refs, uint64_t workaround_pc, unsigned int verbose = 0,
                   bool max_compression = false);

} // namespace drmemtrace
} // namespace dynamorio

#endif /* _ASTF_WRITER_CREATE_H_ */
