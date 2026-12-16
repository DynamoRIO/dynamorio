/* **********************************************************
 * Copyright (c) 2026 DynamoRIO contributors. All rights reserved.
 * Copyright (c) 2007-2010 VMware, Inc.  All rights reserved.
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
 * * Neither the name of VMware, Inc. nor the names of its contributors may be
 *   used to endorse or promote products derived from this software without
 *   specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED. IN NO EVENT SHALL VMWARE, INC. OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
 * SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
 * CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH
 * DAMAGE.
 */

#include "dr_api.h"

#include <signal.h>
#include <stddef.h>
#include <string.h>
#include <ucontext.h>

static app_pc fault_pc;
static app_pc queued_gate_pc;
static app_pc queued_resume_pc;
static bool queued_mode;
static bool awaiting_retry;
static volatile sig_atomic_t *callback_stage;

static void
module_load(void *drcontext, const module_data_t *module, bool loaded)
{
    if (callback_stage == NULL)
        callback_stage = (volatile sig_atomic_t *)dr_get_proc_address(
            module->handle, "rvv_callback_stage");
    if (queued_mode && queued_gate_pc == NULL) {
        queued_gate_pc =
            (app_pc)dr_get_proc_address(module->handle, "rvv_queued_gate_pc");
        queued_resume_pc =
            (app_pc)dr_get_proc_address(module->handle, "rvv_queued_resume_pc");
    } else if (!queued_mode && fault_pc == NULL)
        fault_pc = (app_pc)dr_get_proc_address(module->handle, "rvv_signal_fault_pc");
}

static byte *
vector_marker(dr_mcontext_t *mc)
{
    return (byte *)&mc->simd[31] + 1;
}

static bool
restore_state(void *drcontext, bool restore_memory, dr_restore_state_info_t *info)
{
    if (restore_memory && fault_pc != NULL && info->mcontext->pc == fault_pc)
        *vector_marker(info->mcontext) = 0x35;
    return true;
}

static dr_signal_action_t
signal_event(void *drcontext, dr_siginfo_t *info)
{
    if (info->sig != SIGSEGV || fault_pc == NULL || info->mcontext->pc != fault_pc)
        return DR_SIGNAL_DELIVER;

    if (!info->raw_mcontext_valid || info->raw_mcontext == NULL) {
        dr_fprintf(STDERR, "Missing raw RVV signal context\n");
        dr_abort();
    }

    byte raw = *vector_marker(info->raw_mcontext);
    byte *translated = vector_marker(info->mcontext);
    if (raw != 0xf9 || *translated != 0x35) {
        dr_fprintf(STDERR, "Unexpected RVV callback markers: raw=0x%x app=0x%x\n", raw,
                   *translated);
        dr_abort();
    }

    /* Suppress the first fault without making the page readable. The load
     * will fault again before the application handler repairs the page.
     */
    byte *raw_v31 = (byte *)&info->raw_mcontext->simd[31];
    if (!awaiting_retry) {
        raw_v31[2] = 0x4d;
        awaiting_retry = true;
        return DR_SIGNAL_SUPPRESS;
    }
    if (raw_v31[2] != 0x4d) {
        dr_fprintf(STDERR, "Lost raw RVV register edit after signal suppression\n");
        dr_abort();
    }
    awaiting_retry = false;
    *translated = 0x6a;
    return DR_SIGNAL_DELIVER;
}

static void
wait_for_sender(int *ready, int *release)
{
    __atomic_store_n(ready, 1, __ATOMIC_RELEASE);
    int result;
    do {
        result = __atomic_load_n(release, __ATOMIC_ACQUIRE);
    } while (result == 0);
    if (result != 1) {
        dr_fprintf(STDERR, "RVV queued signal sender did not complete\n");
        dr_abort();
    }
}

static dr_emit_flags_t
queued_bb_event(void *drcontext, void *tag, instrlist_t *bb, bool for_trace,
                bool translating)
{
    if (queued_gate_pc == NULL)
        return DR_EMIT_DEFAULT;
    for (instr_t *instr = instrlist_first_app(bb); instr != NULL;
         instr = instr_get_next_app(instr)) {
        if (instr_get_app_pc(instr) == queued_gate_pc) {
            dr_insert_clean_call(drcontext, bb, instr, (void *)wait_for_sender, false, 2,
                                 opnd_create_reg(DR_REG_A3), opnd_create_reg(DR_REG_A4));
            break;
        }
    }
    return DR_EMIT_DEFAULT;
}

static dr_signal_action_t
queued_signal_event(void *drcontext, dr_siginfo_t *info)
{
    if (info->sig != SIGUSR1)
        return DR_SIGNAL_DELIVER;
    if (info->raw_mcontext_valid || queued_resume_pc == NULL ||
        info->mcontext->pc != queued_resume_pc) {
        dr_fprintf(STDERR,
                   "RVV signal did not reach the expected queued delivery point\n");
        dr_abort();
    }
    if (((const byte *)&info->mcontext->simd[31])[0] != 9) {
        dr_fprintf(STDERR, "Stale RVV state in queued signal callback\n");
        dr_abort();
    }
    if (callback_stage == NULL || *callback_stage != 0)
        dr_abort();
    *callback_stage = 1;
    return DR_SIGNAL_DELIVER;
}

static void
check_invalid_sizes(void *drcontext, dr_mcontext_t *mc)
{
    /* Both calls have a full allocation, with a deliberately incompatible size. */
    size_t sizes[] = { sizeof(*mc) - 1, sizeof(*mc) + 1 };
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i) {
        mc->size = sizes[i];
        if (dr_get_mcontext(drcontext, mc) || dr_set_mcontext(drcontext, mc)) {
            dr_fprintf(STDERR, "Accepted incompatible RVV context size\n");
            dr_abort();
        }
    }
    mc->size = sizeof(*mc);
}

static void
check_delivery_size(void *drcontext, const dr_kernel_xfer_info_t *info)
{
    if (info->type != DR_XFER_SIGNAL_DELIVERY || info->sig != SIGSEGV)
        return;
    dr_mcontext_t mc = { sizeof(mc), DR_MC_MULTIMEDIA };
    if (!dr_get_mcontext(drcontext, &mc))
        dr_abort();
    check_invalid_sizes(drcontext, &mc);
    if (callback_stage == NULL || *callback_stage != 0)
        dr_abort();
    *callback_stage = 1;
}

static void
check_queued_delivery(void *drcontext, dr_mcontext_t *mc)
{
    /* Queued delivery exposes a private target mcontext. Compare the partial
     * getter with the full target and check which fields a partial setter writes.
     */
    dr_mcontext_t target = { sizeof(target), DR_MC_ALL };
    if (!dr_get_mcontext(drcontext, &target))
        dr_abort();
    /* The last selected field must fit, even when a client supplies a shorter
     * version of the public structure. Use a full allocation for both cases.
     */
    const dr_mcontext_flags_t groups[] = { DR_MC_INTEGER, DR_MC_CONTROL };
    const size_t sizes[] = { offsetof(dr_mcontext_t, pc),
                             offsetof(dr_mcontext_t, fcsr) + sizeof(mc->fcsr) };
    for (size_t i = 0; i < sizeof(groups) / sizeof(groups[0]); ++i) {
        mc->flags = groups[i];
        mc->size = sizes[i];
        if (!dr_get_mcontext(drcontext, mc) || !dr_set_mcontext(drcontext, mc))
            dr_abort();
        --mc->size;
        if (dr_get_mcontext(drcontext, mc) || dr_set_mcontext(drcontext, mc))
            dr_abort();
    }
    mc->size = sizeof(*mc);
    mc->flags = DR_MC_MULTIMEDIA;
    mc->fcsr = target.fcsr ^ 1;
    mc->a0 = target.a0 ^ 1;
    if (!dr_get_mcontext(drcontext, mc) || mc->a0 != (target.a0 ^ 1) ||
        mc->fcsr != (target.fcsr ^ 1) || mc->f0 != target.f0 || mc->vcsr != target.vcsr ||
        mc->vstart != target.vstart || mc->vtype != target.vtype || mc->vl != target.vl ||
        ((byte *)&mc->simd[31])[0] != 9) {
        dr_fprintf(STDERR, "Incorrect partial context at queued signal delivery\n");
        dr_abort();
    }
    check_invalid_sizes(drcontext, mc);
    mc->f0 ^= 1;
    mc->vcsr ^= 1;
    ((byte *)&mc->simd[31])[0] = 12;
    if (!dr_set_mcontext(drcontext, mc))
        dr_abort();
    mc->flags = DR_MC_ALL;
    if (!dr_get_mcontext(drcontext, mc) || mc->fcsr != target.fcsr ||
        mc->a0 != target.a0 || mc->f0 != (target.f0 ^ 1) ||
        mc->vcsr != (target.vcsr ^ 1) || ((byte *)&mc->simd[31])[0] != 12 ||
        !dr_set_mcontext(drcontext, &target)) {
        dr_fprintf(STDERR, "Incorrect partial write at queued signal delivery\n");
        dr_abort();
    }
}

/* A single rejected setter must preserve every requested register group,
 * including the first writable bytes of a register image spanning two pages.
 */
static void
check_rejected_update(void *drcontext)
{
    dr_mcontext_t saved = { sizeof(saved), DR_MC_ALL };
    if (!dr_get_mcontext(drcontext, &saved))
        dr_abort();
    dr_mcontext_t edited = saved;
    edited.a0 ^= 1;
    edited.fcsr ^= 1;
    edited.f0 ^= 1;
    edited.vcsr ^= 1;
    ((byte *)&edited.simd[0])[0] ^= 1;
    ((byte *)&edited.simd[31])[0] ^= 1;
    if (dr_set_mcontext(drcontext, &edited) || !dr_get_mcontext(drcontext, &edited) ||
        edited.a0 != saved.a0 || edited.fcsr != saved.fcsr || edited.f0 != saved.f0 ||
        edited.vcsr != saved.vcsr ||
        ((byte *)&edited.simd[0])[0] != ((byte *)&saved.simd[0])[0] ||
        ((byte *)&edited.simd[31])[0] != ((byte *)&saved.simd[31])[0]) {
        dr_fprintf(STDERR, "Rejected RVV update changed the signal return context\n");
        dr_abort();
    }
}

static void
queued_kernel_xfer(void *drcontext, const dr_kernel_xfer_info_t *info)
{
    static byte *metadata;
    static bool checked_read_only;
    if (info->sig != SIGUSR1)
        return;
    dr_mcontext_t mc = { sizeof(mc), DR_MC_INTEGER };
    if (info->type == DR_XFER_SIGNAL_DELIVERY) {
        if (!dr_get_mcontext(drcontext, &mc))
            dr_abort();
        /* a2 is the SA_SIGINFO handler's ucontext argument. */
        ucontext_t *uc = (ucontext_t *)mc.a2;
        metadata = (byte *)(&uc->uc_mcontext.__fpregs + 1);
        check_queued_delivery(drcontext, &mc);
        if (callback_stage == NULL || *callback_stage != 1)
            dr_abort();
        *callback_stage = 2;
        return;
    }
    if (info->type != DR_XFER_SIGNAL_RETURN)
        return;
    mc.flags = DR_MC_MULTIMEDIA;
    check_invalid_sizes(drcontext, &mc);
    mc.flags = DR_MC_CONTROL;
    if (!dr_get_mcontext(drcontext, &mc))
        dr_abort();
    reg_t saved_fcsr = mc.fcsr;
    mc.flags = DR_MC_MULTIMEDIA;
    mc.fcsr = saved_fcsr ^ 1;
    byte *marker = (byte *)&mc.simd[31];
    if (!dr_get_mcontext(drcontext, &mc) || *marker != 11 ||
        mc.fcsr != (saved_fcsr ^ 1)) {
        dr_fprintf(STDERR, "Incorrect RVV multimedia context at signal return\n");
        dr_abort();
    }
    if (!checked_read_only) {
        /* The application made the external image's second page read-only. */
        check_rejected_update(drcontext);
        checked_read_only = true;
    } else {
        /* The alternate stack puts metadata exactly on a new page. All fixed
         * registers precede it, and the app's external image is writable.
         */
        size_t page_size = dr_page_size();
        uint prot;
        if (metadata == NULL || (ptr_uint_t)metadata % page_size != 0 ||
            !dr_query_memory(metadata, NULL, NULL, &prot) ||
            (prot & DR_MEMPROT_WRITE) == 0 ||
            !dr_memory_protect(metadata, page_size, prot & ~DR_MEMPROT_WRITE)) {
            dr_fprintf(STDERR, "Unable to isolate RVV metadata on the alternate stack\n");
            dr_abort();
        }
        check_rejected_update(drcontext);
        if (!dr_memory_protect(metadata, page_size, prot))
            dr_abort();
        *marker = 10;
        if (!dr_set_mcontext(drcontext, &mc))
            dr_abort();
        mc.flags = DR_MC_CONTROL;
        if (!dr_get_mcontext(drcontext, &mc) || mc.fcsr != saved_fcsr) {
            dr_fprintf(STDERR, "Multimedia write changed fcsr at signal return\n");
            dr_abort();
        }
    }
    if (callback_stage == NULL || *callback_stage != 2)
        dr_abort();
    *callback_stage = 3;
}

DR_EXPORT void
dr_client_main(client_id_t id, int argc, const char *argv[])
{
    queued_mode = argc == 2 && strcmp(argv[1], "queued") == 0;
    dr_register_module_load_event(module_load);
    module_data_t *app = dr_get_main_module();
    if (app != NULL) {
        module_load(NULL, app, true);
        dr_free_module_data(app);
    }

    if (queued_mode) {
        dr_register_bb_event(queued_bb_event);
        dr_register_signal_event(queued_signal_event);
        dr_register_kernel_xfer_event(queued_kernel_xfer);
    } else {
        dr_register_restore_state_ex_event(restore_state);
        dr_register_signal_event(signal_event);
        dr_register_kernel_xfer_event(check_delivery_size);
    }
}
