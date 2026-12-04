/* **********************************************************
 * Copyright (c) Bryan Berns  All rights reserved.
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

#ifndef ASM_CODE_ONLY /* C code */
#    include "configure.h"
#    include "dr_api.h"
#    include "tools.h"

DWORD WINAPI
check_flags(void *arg);

int
main(void)
{
    volatile LONG spinning = 0;
    HANDLE thread;
    DWORD result;
    INIT();
    thread = CreateThread(NULL, 0, check_flags, (void *)&spinning, 0, NULL);
    assert(thread != NULL);
    while (!spinning)
        Sleep(1);

    // Attach while a native peer has live flags across its loop branches.
    dr_app_setup();
    dr_app_start();
    assert(dr_app_running_under_dynamorio());
    spinning = 0;
    assert(WaitForSingleObject(thread, 10000) == WAIT_OBJECT_0);
    assert(GetExitCodeThread(thread, &result));
    assert(result == 0);
    CloseHandle(thread);
    dr_app_stop_and_cleanup();
    print("asynchronous attachment preserved flags\n");
    return 0;
}

#else /* asm code *************************************************************/
#    include "asm_defines.asm"
/* clang-format off */
START_FILE

/* A Windows thread entry point uses stdcall on 32-bit. */
#define FUNCNAME IF_X64_ELSE(check_flags, check_flags@4)
        DECLARE_FUNC(FUNCNAME)
GLOBAL_LABEL(FUNCNAME:)
        mov      REG_XDX, ARG1
        xor      eax, eax
        mov      DWORD [REG_XDX], 1
        /* Keep ZF set from the ready signal through the last loop iteration. */
wait_for_attach:
        mov      ecx, DWORD [REG_XDX]
        jnz      flags_changed
        jecxz    done
        jmp      wait_for_attach
flags_changed:
        mov      eax, 1
done:
        ret      IF_NOT_X64(4)
        END_FUNC(FUNCNAME)

END_FILE
/* clang-format on */
#endif
