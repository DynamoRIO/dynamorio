/* **********************************************************
 * Copyright (c) 2026 DynamoRIO contributors. All rights reserved.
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
 * * Neither the name of the copyright holder nor the names of its contributors
 *   may be used to endorse or promote products derived from this software
 *   without specific prior written permission.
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

#include "tools.h"

#include <asm/hwcap.h>
#include <sys/auxv.h>

int
main(void)
{
    const unsigned char input[] = { 1, 2, 3, 4 };
    const unsigned char expected[] = { 0, 2, 3, 4 };
    unsigned char output[sizeof(input)] = { 0 };
    unsigned long vstart;

    if ((getauxval(AT_HWCAP) & COMPAT_HWCAP_ISA_V) == 0) {
        print("RVV vstart test skipped: V extension unavailable\n");
        return 0;
    }

    /* The taken branch ends the block. On the first execution, the target
     * has no cached fragment yet, forcing the dispatcher to restore vstart.
     *
     * vse8.v implicitly reads vstart. With vstart set to 1, it starts at
     * element 1 and leaves output[0] untouched.
     */
    __asm__ __volatile__(".option push\n\t"
                         ".option arch, +v\n\t"
                         "vsetivli zero, 4, e8, m1, ta, ma\n\t"
                         "vle8.v v0, (%[input])\n\t"
                         "li t0, 1\n\t"
                         "csrw vstart, t0\n\t"
                         "bnez t0, 1f\n\t"
                         "unimp\n\t"
                         "1:\n\t"
                         "vse8.v v0, (%[output])\n\t"
                         "csrr %[vstart], vstart\n\t"
                         ".option pop"
                         : [vstart] "=r"(vstart)
                         : [input] "r"(input), [output] "r"(output)
                         : "t0", "v0", "memory");

    if (memcmp(output, expected, sizeof(output)) != 0 || vstart != 0) {
        print("Unexpected RVV store result: %d %d %d %d, vstart=%lu\n", output[0],
              output[1], output[2], output[3], vstart);
        return 1;
    }
    print("RVV vstart preserved\n");
    return 0;
}
