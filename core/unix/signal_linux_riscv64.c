/* **********************************************************
 * Copyright (c) 2022 Rivos, Inc.  All rights reserved.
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
 * * Neither the name of Rivos, Inc. nor the names of its contributors may be
 *   used to endorse or promote products derived from this software without
 *   specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED. IN NO EVENT SHALL RIVOS, INC. OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
 * SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
 * CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH
 * DAMAGE.
 */

/***************************************************************************
 * signal_linux_riscv64.c - signal code for RISC-V Linux
 */

#include "signal_private.h" /* pulls in globals.h for us, in right order */

#ifndef LINUX
#    error Linux-only
#endif

#ifndef RISCV64
#    error RISC-V-only
#endif

#include "arch.h"

static int sigill_caught = 0;
static dr_jmp_buf_t jmpbuf;

extern cpu_info_t cpu_info;

void
save_fpstate(dcontext_t *dcontext, sigframe_rt_t *frame)
{
    /* XXX i#3544: Not implemented */
    ASSERT_NOT_IMPLEMENTED(false);
}

#ifdef DEBUG
void
dump_sigcontext(dcontext_t *dcontext, sigcontext_t *sc)
{

    LOG(THREAD, LOG_ASYNCH, 1, "\tpc  = " PFX "\n", sc->sc_regs.pc);
    LOG(THREAD, LOG_ASYNCH, 1, "\tra  = " PFX "\n", sc->sc_regs.ra);
    LOG(THREAD, LOG_ASYNCH, 1, "\tsp  = " PFX "\n", sc->sc_regs.sp);
    LOG(THREAD, LOG_ASYNCH, 1, "\tgp  = " PFX "\n", sc->sc_regs.gp);
    LOG(THREAD, LOG_ASYNCH, 1, "\ttp  = " PFX "\n", sc->sc_regs.tp);
    LOG(THREAD, LOG_ASYNCH, 1, "\tt0  = " PFX "\n", sc->sc_regs.t0);
    LOG(THREAD, LOG_ASYNCH, 1, "\tt1  = " PFX "\n", sc->sc_regs.t1);
    LOG(THREAD, LOG_ASYNCH, 1, "\tt2  = " PFX "\n", sc->sc_regs.t2);
    LOG(THREAD, LOG_ASYNCH, 1, "\ts0  = " PFX "\n", sc->sc_regs.s0);
    LOG(THREAD, LOG_ASYNCH, 1, "\ts1  = " PFX "\n", sc->sc_regs.s1);
    LOG(THREAD, LOG_ASYNCH, 1, "\ta0  = " PFX "\n", sc->sc_regs.a0);
    LOG(THREAD, LOG_ASYNCH, 1, "\ta1  = " PFX "\n", sc->sc_regs.a1);
    LOG(THREAD, LOG_ASYNCH, 1, "\ta2  = " PFX "\n", sc->sc_regs.a2);
    LOG(THREAD, LOG_ASYNCH, 1, "\ta3  = " PFX "\n", sc->sc_regs.a3);
    LOG(THREAD, LOG_ASYNCH, 1, "\ta4  = " PFX "\n", sc->sc_regs.a4);
    LOG(THREAD, LOG_ASYNCH, 1, "\ta5  = " PFX "\n", sc->sc_regs.a5);
    LOG(THREAD, LOG_ASYNCH, 1, "\ta6  = " PFX "\n", sc->sc_regs.a6);
    LOG(THREAD, LOG_ASYNCH, 1, "\ta7  = " PFX "\n", sc->sc_regs.a7);
    LOG(THREAD, LOG_ASYNCH, 1, "\ts2  = " PFX "\n", sc->sc_regs.s2);
    LOG(THREAD, LOG_ASYNCH, 1, "\ts3  = " PFX "\n", sc->sc_regs.s3);
    LOG(THREAD, LOG_ASYNCH, 1, "\ts4  = " PFX "\n", sc->sc_regs.s4);
    LOG(THREAD, LOG_ASYNCH, 1, "\ts5  = " PFX "\n", sc->sc_regs.s5);
    LOG(THREAD, LOG_ASYNCH, 1, "\ts6  = " PFX "\n", sc->sc_regs.s6);
    LOG(THREAD, LOG_ASYNCH, 1, "\ts7  = " PFX "\n", sc->sc_regs.s7);
    LOG(THREAD, LOG_ASYNCH, 1, "\ts8  = " PFX "\n", sc->sc_regs.s8);
    LOG(THREAD, LOG_ASYNCH, 1, "\ts9  = " PFX "\n", sc->sc_regs.s9);
    LOG(THREAD, LOG_ASYNCH, 1, "\ts10 = " PFX "\n", sc->sc_regs.s10);
    LOG(THREAD, LOG_ASYNCH, 1, "\ts11 = " PFX "\n", sc->sc_regs.s11);
    LOG(THREAD, LOG_ASYNCH, 1, "\tt3  = " PFX "\n", sc->sc_regs.t3);
    LOG(THREAD, LOG_ASYNCH, 1, "\tt4  = " PFX "\n", sc->sc_regs.t4);
    LOG(THREAD, LOG_ASYNCH, 1, "\tt5  = " PFX "\n", sc->sc_regs.t5);
    LOG(THREAD, LOG_ASYNCH, 1, "\tt6  = " PFX "\n", sc->sc_regs.t6);
}
#endif /* DEBUG */

/* Old qemu-linux-user ends the kernel frame after the D registers. The OS
 * layout is process-wide. Observe it at kernel entry, before translation
 * changes the saved SP or a pending frame is moved to the heap.
 */
DECLARE_NEVERPROT_VAR(static bool short_signal_context, false);

#define RISCV64_SHORT_CONTEXT_SIZE \
    ALIGN_FORWARD(                 \
        offsetof(sigcontext_t, sc_fpregs) + sizeof(struct __riscv_d_ext_state), 16)

static bool
riscv64_signal_frame_is_short(const sigframe_rt_t *frame)
{
    ptr_uint_t base = (ptr_uint_t)frame;
    ptr_uint_t top = frame->uc.uc_mcontext.SC_XSP;
#ifdef HAVE_SIGALTSTACK
    const stack_t *alt = &frame->uc.uc_stack;
    ptr_uint_t low = (ptr_uint_t)alt->ss_sp;
    /* Our SA_ONSTACK handler starts at the configured top when switching
     * stacks. Linux also switches there with SS_AUTODISARM armed, even if
     * the interrupted SP already lies within the alternate stack.
     */
    if (base >= low && base - low < alt->ss_size &&
        (TESTANY(SS_AUTODISARM, alt->ss_flags) || top <= low || top - low > alt->ss_size))
        top = low + alt->ss_size;
#endif
    size_t short_size =
        offsetof(sigframe_rt_t, uc.uc_mcontext) + RISCV64_SHORT_CONTEXT_SIZE;
    return top >= base && ALIGN_BACKWARD(top - base, 16) == short_size;
}

void
riscv64_observe_signal_frame(sigframe_rt_t *frame)
{
    if (!atomic_read_bool(&short_signal_context) && riscv64_signal_frame_is_short(frame))
        ATOMIC_1BYTE_WRITE(&short_signal_context, true, false);
}

#ifdef STANDALONE_UNIT_TEST
void
unit_test_riscv64_signal_frame(void)
{
    sigframe_rt_t frame = { 0 };
    ptr_uint_t base = (ptr_uint_t)&frame;
    size_t short_size =
        offsetof(sigframe_rt_t, uc.uc_mcontext) + RISCV64_SHORT_CONTEXT_SIZE;

    frame.uc.uc_mcontext.SC_XSP = base + short_size;
    EXPECT(riscv64_signal_frame_is_short(&frame), true);
    frame.uc.uc_mcontext.SC_XSP = base + sizeof(frame);
    EXPECT(riscv64_signal_frame_is_short(&frame), false);

    /* The same interrupted SP can describe a nested short frame or a
     * switched full frame. The saved alternate-stack flags distinguish them.
     */
    frame.uc.uc_stack.ss_sp = (void *)base;
    frame.uc.uc_stack.ss_size = sizeof(frame);
    frame.uc.uc_mcontext.SC_XSP = base + short_size;
    EXPECT(riscv64_signal_frame_is_short(&frame), true);
    frame.uc.uc_stack.ss_flags = SS_AUTODISARM;
    EXPECT(riscv64_signal_frame_is_short(&frame), false);
}
#endif

size_t
riscv64_fixed_context_size(void)
{
    return atomic_read_bool(&short_signal_context) ? RISCV64_SHORT_CONTEXT_SIZE
                                                   : sizeof(sigcontext_t);
}

static struct __riscv_v_ext_state *
signal_vector_state(sig_full_cxt_t *sc_full)
{
    struct __sc_riscv_v_state *vector = NULL;
    if (!riscv64_signal_context_extension(sc_full->sc, NULL, &vector) || vector == NULL)
        return NULL;
    return &vector->v_state;
}

static void
read_vector_registers(priv_mcontext_t *mc, const struct __riscv_v_ext_state *v)
{
    /* Linux may omit the record. Clear unavailable bytes before exposing the context. */
    memset(mc->simd, 0, sizeof(mc->simd));
    mc->vstart = v == NULL ? 0 : v->vstart;
    mc->vl = v == NULL ? 0 : v->vl;
    mc->vtype = v == NULL ? 0 : v->vtype;
    mc->vcsr = v == NULL ? 0 : v->vcsr;
    if (v != NULL) {
        const byte *data = v->datap;
        for (size_t i = 0; i < MCXT_NUM_SIMD_SLOTS; ++i)
            memcpy(&mc->simd[i], data + i * v->vlenb, v->vlenb);
    }
}

static void
write_vector_registers(struct __riscv_v_ext_state *v, const priv_mcontext_t *mc)
{
    if (v != NULL) {
        v->vstart = mc->vstart;
        v->vl = mc->vl;
        v->vtype = mc->vtype;
        v->vcsr = mc->vcsr;
        byte *data = v->datap;
        for (size_t i = 0; i < MCXT_NUM_SIMD_SLOTS; ++i)
            memcpy(data + i * v->vlenb, &mc->simd[i], v->vlenb);
    }
}

void
sigcontext_to_mcontext_simd(priv_mcontext_t *mc, sig_full_cxt_t *sc_full)
{
    struct __riscv_d_ext_state *fpc =
        (struct __riscv_d_ext_state *)sc_full->fp_simd_state;
    if (fpc == NULL)
        return;
    memcpy(&mc->f0, &fpc->f, sizeof(fpc->f));

    read_vector_registers(mc, signal_vector_state(sc_full));
}

void
mcontext_to_sigcontext_simd(sig_full_cxt_t *sc_full, priv_mcontext_t *mc)
{
    struct __riscv_d_ext_state *fpc =
        (struct __riscv_d_ext_state *)sc_full->fp_simd_state;
    if (fpc == NULL)
        return;
    memcpy(&fpc->f, &mc->f0, sizeof(fpc->f));

    write_vector_registers(signal_vector_state(sc_full), mc);
}

/* Check the pages that will actually be written, including single-page ranges.
 * Several register groups often share a page. Reuse its permission check within
 * this request. The application can still change its mappings concurrently.
 */
static bool
sigreturn_range_writable(const void *addr, size_t size, ptr_uint_t *checked_page)
{
    ASSERT(size > 0);
    if (POINTER_OVERFLOW_ON_ADD(addr, size - 1))
        return false;
    ptr_uint_t page = PAGE_START(addr);
    ptr_uint_t last = PAGE_START((ptr_uint_t)addr + size - 1);
    for (;;) {
        if (page != *checked_page) {
            uint prot;
            if (!get_memory_info_from_os((byte *)page, NULL, NULL, &prot) ||
                !TESTANY(MEMPROT_WRITE, prot))
                return false;
            *checked_page = page;
        }
        if (page == last)
            return true;
        page += PAGE_SIZE;
    }
}

static bool
sigreturn_context_writable(sigcontext_t *sc, dr_mcontext_flags_t flags,
                           struct __sc_riscv_v_state *record,
                           const struct __riscv_v_ext_state *v)
{
    ptr_uint_t page = (ptr_uint_t)-1;
    struct user_regs_struct *regs = &sc->sc_regs;
    struct __riscv_d_ext_state *fp = &sc->sc_fpregs.d;
    /* INTEGER excludes pc and sp. CONTROL includes those and fcsr. */
    if (TESTANY(DR_MC_INTEGER, flags) &&
        (!sigreturn_range_writable(&regs->ra, sizeof(regs->ra), &page) ||
         !sigreturn_range_writable(
             &regs->gp, sizeof(*regs) - offsetof(struct user_regs_struct, gp), &page)))
        return false;
    if (TESTANY(DR_MC_CONTROL, flags) &&
        (!sigreturn_range_writable(&regs->pc, sizeof(regs->pc), &page) ||
         !sigreturn_range_writable(&regs->sp, sizeof(regs->sp), &page) ||
         !sigreturn_range_writable(&fp->fcsr, sizeof(fp->fcsr), &page)))
        return false;
    if (TESTANY(DR_MC_MULTIMEDIA, flags)) {
        if (!sigreturn_range_writable(fp->f, sizeof(fp->f), &page))
            return false;
        if (v != NULL &&
            (!sigreturn_range_writable(
                 &record->v_state, offsetof(struct __riscv_v_ext_state, vlenb), &page) ||
             !sigreturn_range_writable(v->datap, MCXT_NUM_SIMD_SLOTS * v->vlenb, &page)))
            return false;
    }
    return true;
}

/* The application can change datap before rt_sigreturn. Linux follows that
 * pointer. Work on a snapshot of the record bounds and contain faults while
 * accessing the application-owned frame from a kernel-transfer callback.
 */
static bool
access_sigreturn_mcontext(sig_full_cxt_t *osc, priv_mcontext_t *mc,
                          dr_mcontext_flags_t flags, bool to_frame)
{
    sigcontext_t *sc = osc->sc;
    struct __riscv_v_ext_state state;
    struct __riscv_v_ext_state *v = NULL;
    struct __sc_riscv_v_state *record = NULL;
    if (TESTANY(DR_MC_MULTIMEDIA, flags) && !atomic_read_bool(&short_signal_context)) {
        struct __riscv_ctx_hdr hdr = sc->sc_extdesc.hdr;
        if (sc->sc_extdesc.reserved != 0)
            return false;
        if (hdr.magic == RISCV_V_MAGIC) {
            if (!proc_has_feature(FEATURE_VECTOR))
                return false;
            /* proc_init precedes vector feature detection and can cache the
             * fallback size. Verify the app's record against this hart.
             */
            size_t vlenb;
            __asm__ volatile("csrr %0, 0xc22" : "=r"(vlenb));
            if (vlenb == 0 || vlenb > sizeof(dr_simd_t) ||
                hdr.size != sizeof(hdr) + sizeof(*record) + MCXT_NUM_SIMD_SLOTS * vlenb)
                return false;
            record = (struct __sc_riscv_v_state *)(sc + 1);
            state = record->v_state;
            struct __riscv_ctx_hdr end =
                *(struct __riscv_ctx_hdr *)((byte *)&sc->sc_extdesc.hdr + hdr.size);
            if (end.magic != RISCV_END_MAGIC || end.size != RISCV_END_HDR_SIZE ||
                state.vlenb != vlenb)
                return false;
            v = &state;
        } else if (hdr.magic != RISCV_END_MAGIC || hdr.size != RISCV_END_HDR_SIZE)
            return false;
    }
    if (to_frame && !sigreturn_context_writable(sc, flags, record, v))
        return false;
    if (TESTANY(DR_MC_MULTIMEDIA, flags)) {
        struct __riscv_d_ext_state *fp = &sc->sc_fpregs.d;
        if (to_frame) {
            write_vector_registers(v, mc);
            if (v != NULL) {
                /* Leave the application's datap and the read-only vlenb intact. */
                memcpy(&record->v_state, v, offsetof(struct __riscv_v_ext_state, vlenb));
            }
            memcpy(fp->f, &mc->f0, sizeof(fp->f));
        } else {
            memcpy(&mc->f0, fp->f, sizeof(fp->f));
            read_vector_registers(mc, v);
        }
    }
    /* An inaccessible out-of-line vector payload must leave the resume PC and
     * other control registers intact.
     */
    if (to_frame)
        mcontext_to_sigcontext(osc, mc, flags & ~DR_MC_MULTIMEDIA);
    else
        sigcontext_to_mcontext(mc, osc, flags & ~DR_MC_MULTIMEDIA);
    return true;
}

bool
riscv64_sigreturn_mcontext(sig_full_cxt_t *osc, dr_mcontext_t *dmc, priv_mcontext_t *mc,
                           bool to_frame)
{
    dr_mcontext_flags_t flags = DR_MC_ALL;
    if (dmc != NULL) {
        flags = dmc->flags;
        mc = dr_mcontext_as_priv_mcontext(dmc);
    }
    if (mc == NULL)
        return false;
    volatile bool ok;
    TRY_EXCEPT(
        get_thread_private_dcontext(),
        { ok = access_sigreturn_mcontext(osc, mc, flags, to_frame); }, { ok = false; });
    return ok;
}

size_t
signal_frame_extra_size(bool include_alignment)
{
    /* The first record header already occupies the end of the fixed frame.
     * This leaves room for the vector state and END.
     */
    size_t size = RISCV64_SIGNAL_MAX_EXTRA_SIZE;
    return include_alignment ? ALIGN_FORWARD(size, 16) : size;
}

bool
riscv64_signal_context_extension(sigcontext_t *sc, size_t *extra_size,
                                 struct __sc_riscv_v_state **vector_out)
{
    if (atomic_read_bool(&short_signal_context)) {
        if (extra_size != NULL)
            *extra_size = 0;
        if (vector_out != NULL)
            *vector_out = NULL;
        return true;
    }

    struct __riscv_ctx_hdr *first = &sc->sc_extdesc.hdr;
    struct __riscv_ctx_hdr *head = first;
    struct __sc_riscv_v_state *vector = NULL;
    /* Each supported extension can appear once. Only advance by known record sizes. */
    ASSERT((byte *)(first + 1) == (byte *)(sc + 1));
    if (sc->sc_extdesc.reserved != 0)
        return false;

    while (head->magic != RISCV_END_MAGIC) {
        if (head->magic == RISCV_V_MAGIC && vector == NULL) {
            size_t metadata_size = sizeof(*head) + sizeof(*vector);
            if (head->size < metadata_size ||
                head->size > metadata_size + MCXT_NUM_SIMD_SLOTS * sizeof(dr_simd_t))
                return false;
            vector = (struct __sc_riscv_v_state *)(head + 1);
            size_t vlenb = vector->v_state.vlenb;
            if (vlenb == 0 || vlenb > sizeof(dr_simd_t) || (vlenb & (vlenb - 1)) != 0 ||
                head->size != metadata_size + MCXT_NUM_SIMD_SLOTS * vlenb ||
                vector->v_state.datap != vector + 1)
                return false;
        } else {
            /* A shadow-stack restore token, in particular, cannot be copied. */
            return false;
        }
        head = (struct __riscv_ctx_hdr *)((byte *)head + head->size);
    }
    if (head->size != RISCV_END_HDR_SIZE)
        return false;
    /* The END header is part of the copied extent, including an END-only frame. */
    if (extra_size != NULL)
        *extra_size = (byte *)head - (byte *)first;
    if (vector_out != NULL)
        *vector_out = vector;
    return true;
}

bool
riscv64_signal_frame_extension(sigframe_rt_t *frame, size_t *extra_size,
                               struct __sc_riscv_v_state **vector_out)
{
    sigcontext_t *sc = &frame->uc.uc_mcontext;
    ASSERT((byte *)(sc + 1) == (byte *)(frame + 1));
    return riscv64_signal_context_extension(sc, extra_size, vector_out);
}

bool
riscv64_copy_signal_context(sigcontext_t *dst, sigcontext_t *src)
{
    size_t extra_size;
    struct __sc_riscv_v_state *vector;
    if (dst == src)
        return true;
    if (!riscv64_signal_context_extension(src, &extra_size, &vector))
        return false;
    memcpy(dst, src, riscv64_fixed_context_size() + extra_size);
    if (vector != NULL) {
        size_t offset = (byte *)vector - (byte *)src;
        struct __sc_riscv_v_state *new_vector =
            (struct __sc_riscv_v_state *)((byte *)dst + offset);
        new_vector->v_state.datap = new_vector + 1;
    }
    return true;
}

static void
catch_sigill(int signo, kernel_siginfo_t *si, void *data)
{
    (void)signo;
    (void)si;
    (void)data;

    sigill_caught = 1;
    dr_longjmp(&jmpbuf, 1);
}

static int
sigill_detected(void *func)
{
    sigill_caught = 0;

    kernel_sigaction_t act = { 0 };
    kernel_sigaction_t old_act;

    set_handler_sigact(&act, SIGILL, (handler_t)catch_sigill);
    sigaction_syscall(SIGILL, &act, &old_act);

    /* We use dr_longjmp to exit the SIGILL handler, which skips the signal mask restoring
     * of OS. Manually save and restore the signal mask here.
     * XXX: Add dr_longjmp_sigmask() to make this easier?
     */
    kernel_sigset_t oset;
    sigprocmask_syscall(SIG_SETMASK, NULL, &oset, sizeof(oset));

    if (dr_setjmp(&jmpbuf) == 0) {
        ((void (*)(void))func)();
    }

    sigprocmask_syscall(SIG_SETMASK, &oset, NULL, sizeof(oset));

    sigaction_syscall(SIGILL, &old_act, NULL);

    return sigill_caught;
}

static void
func_v(void)
{
    /* csrr zero, vcsr */
    asm volatile(".align 2\n.word 0xf02073");
}

void
signal_arch_init(void)
{
    /* Detects RISC-V extensions support using SIGILL.
     * We could also use the riscv_hwprobe syscall (since kernel 6.4) or /proc/cpuinfo to
     * detect extension support, but as of year 2024, using SIGILL is still the most
     * reliable way for various devices and kernel versions.
     *
     * Only supports the V extension detection for now.
     */
    if (!sigill_detected((void *)func_v)) {
        *cpu_info.features.isa_features |= 1 << FEATURE_VECTOR;
    }
}
