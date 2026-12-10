/*=============================================================================
 * timer_load_reload_countdown_tests.c — MegaSoC CMSDK Timer0/Timer1
 *                                        load/reload countdown control
 *                                        integration test
 *                                        (tc_timer_load_countdown)
 *
 * Written from verif/spec/megasoc_spec.md §5.4 property 1 and
 * verif/spec/megasoc_interface_contract.yaml
 * timer_programmers_model.control_response_properties.
 * load_and_reload_countdown_control
 * ONLY.  Black-box SoC integration check: register-visible cause/effect at
 * the CTRL / VALUE / RELOAD / INTSTATUS / INTCLEAR programmer's-model
 * boundary.  TIMER0/TIMER1 internal countdown counter implementation is out
 * of scope per megasoc_spec.md §8 TIMER0/TIMER1 out_of_scope.
 *
 * Targeted vplan item:
 *   MEGASOC-TIMER-001  timer_load_reload_countdown_control
 *     A RELOAD write does NOT change VALUE (deferred-reload-at-underflow;
 *     corrected 2026-07-16, megasoc_spec.md A14(d) — the original
 *     "write-to-reload" assumption was a documented Arm DDI0479 r1p0 TRM
 *     erratum, fixed in r1p1, see SRC9).  Write CTRL.EN=1 → VALUE strictly
 *     decreases (v2 < v1).  On expiry with IRQEN=1, INTSTATUS[0] asserts and
 *     VALUE reloads from RELOAD and resumes decrement.  CTRL.EN=0 freezes
 *     VALUE (two successive reads equal).  Writing RELOAD while running does
 *     NOT immediately change VALUE; the new RELOAD value is only picked up
 *     at the next underflow.  Writing VALUE directly (EN=0) sets the
 *     countdown position immediately.  CTRL/VALUE/RELOAD reset values = 0x0
 *     CONFIRMED and MUST be asserted (not merely characterised) post-reset,
 *     before any write (A14(a)/A14(b) FULLY RESOLVED 2026-07-27 from
 *     Arm CoreLink SSE-200 TRM §3.4.1 Table 3-20 p.3-93).  Exercised independently on
 *     TIMER0 (0x4000_0000) and TIMER1 (0x4000_1000).
 *
 * 2026-09-04 (test-agent, gap-closure pass): the original version of this
 * file only WARN-printed a non-fatal CTRL reset-value characterisation and
 * did not check VALUE/RELOAD reset values at all. The vplan item's own text
 * has since sharpened this from "characterise" to "must assert 0x0" now
 * that A14(a)/A14(b) are FULLY RESOLVED primary-source facts (Arm CoreLink SSE-200 TRM,
 * not an inferred/ambiguous value) -- the same "resolved ambiguity sharpens
 * the acceptance bar" pattern already applied to MEGASOC-TIMER-004 in this
 * codebase (see timer_selext_characterize_tests.c's own 2026-09-03 update
 * note). check_reset_values() below replaces the old WARN-only
 * characterise_ctrl_reset() with three real, hard-failing checks (CTRL,
 * VALUE, RELOAD each == 0x0), run before any other sub-test touches the
 * timer's registers so the reset-state read is genuine.
 *
 * 2026-11-23 (test-agent, Timer 8-path close-out Phase 4): cg_timer_control
 * cp_countdown markers TIMERCOV:COUNTDOWN:<bin>:<TIMER0|TIMER1> added, each
 * printed only after its own check passed: value_decrements (A),
 * expiry_asserts_intstatus + reload_after_expiry (B), en0_freezes_value (C),
 * reload_write_deferred (D), value_write_immediate (E, which now also checks a
 * VALUE write while EN=1 lands at once). Subtest-D PASS line shortened (was
 * past the 160-byte c_print buffer, BUG-22). Backup: *.c.bak_20261123.
 *
 * Self-checking: every check compares against a spec-derived expectation and
 * prints the vplan id in the failure message, e.g.:
 *   [MEGASOC-TIMER-001] TIMER0 FAIL subtest-A: VALUE 0x... > RELOAD 0x...
 * Unambiguous end-of-test result via TEST_PASS() / TEST_FAIL().
 *
 * NOTE: No CMSDK_TIMER1 macro exists in CMSDK.h (suspected issue S11,
 * megasoc_spec.md §10).  TIMER1 is accessed via direct address arithmetic:
 *   (CMSDK_TIMER_TypeDef *)TIMER1_BASE
 * per the vplan item note.  TIMER1_BASE is from sys_memory_map.h.
 *
 * Config knobs (build-time, sweepable from the make command line):
 *   TEST_VERBOSITY=1   verbose per-access prints (-DTEST_VERBOSITY_HIGH)
 *============================================================================*/

#include "uart_stdout.h"
#include "system.h"
#include "sys_memory_map.h"
#include <stdio.h>
#include <stdint.h>
#include "CMSDK.h"

/* -- Timer bases ------------------------------------------------------------ */
/* CMSDK_TIMER0 is defined in CMSDK.h at line 144.
 * CMSDK_TIMER1 is not defined (S11): use TIMER1_BASE from sys_memory_map.h. */
#define CMSDK_TIMER1  ((CMSDK_TIMER_TypeDef *)TIMER1_BASE)

/* -- Reload constants ------------------------------------------------------- */
/* Large: provides headroom so the decrement check does not expire mid-test. */
#define RELOAD_LARGE    0x3FFFFFFFu
/* Expiry-test: used as the direct VALUE seed so the first expiry fires
 * quickly (written to tmr->VALUE directly, not to tmr->RELOAD).  NOT used
 * as the RELOAD register value in subtest-B — see RELOAD_RESUME below. */
#define VALUE_EXPIRY_SEED   0x200u
/* Post-expiry RELOAD for subtest-B.  Written to tmr->RELOAD before the
 * first expiry; after that expiry VALUE auto-reloads to this value.
 * Must be large enough that two back-to-back APB reads of VALUE (each
 * potentially separated by ~200 simulated SYS_CLK cycles through the
 * CMSDK peripheral subsystem → NIC400 AHB bridge path) cannot both fall
 * in the same 0..RELOAD countdown cycle, i.e. RELOAD_RESUME >> 200.
 * 0x4000 = 16 384 cycles — safe headroom (>80x the observed read gap).
 * Corrects the original RELOAD_EXPIRY=0x200 setting that caused TIMER0
 * subtest-B to fail non-deterministically: a second timer underflow could
 * occur between va and vb reads, making vb > va even though VALUE was
 * correctly reloading and decrementing (test bug, not RTL bug). */
#define RELOAD_RESUME   0x4000u
/* Mid-run override: distinct from RELOAD_LARGE so the update is detectable. */
#define RELOAD_MID_RUN  0x10000u
/* Value written directly for the VALUE-write sub-test (EN=0, frozen). */
#define VALUE_DIRECT    0x00A5A500u
/* Max decrement between the running VALUE write and its read-back (one APB
 * write + one read, a few hundred PCLK at most). */
#define VALUE_RUN_SLACK 0x1000u

/* -- Settle counts --------------------------------------------------------- */
#define SETTLE_SHORT  20u
#define SETTLE_LONG   200u

/* -- Poll timeout ---------------------------------------------------------- */
#define POLL_TIMEOUT  1000000u

/*---------------------------------------------------------------------------
 * Helpers
 *--------------------------------------------------------------------------*/

static inline void timer_safe_stop(CMSDK_TIMER_TypeDef *tmr)
{
    tmr->CTRL     = 0u;
    tmr->INTCLEAR = CMSDK_TIMER_INTCLEAR_Msk;
}

/*---------------------------------------------------------------------------
 * Sub-test A: RELOAD write does NOT change VALUE; EN=1 decrements VALUE
 *
 * Spec §5.4 property 1 (corrected 2026-07-16, see A14(d)):
 *   "A RELOAD write does not change the current VALUE ... VALUE continues
 *    on its existing trajectory until the next underflow"
 *   "VALUE must strictly decrease over successive reads (v2 < v1)"
 * The original "write-to-reload" assumption (VALUE <= N immediately after
 * a RELOAD write) was a documented Arm DDI0479 r1p0 TRM erratum (SRC9),
 * fixed in r1p1 -- NOT how this RTL (correctly) behaves. This sub-test now
 * directly verifies the deferred-reload property instead.
 * Coverage bins: reload_write_does_not_change_value, value_decrements_with_en
 *--------------------------------------------------------------------------*/
static int test_a_reload_deferred_and_decrement(const char *tname,
                                                CMSDK_TIMER_TypeDef *tmr)
{
    int errors = 0;
    uint32_t v_before, v_after_reload_write, v1, v2;
    volatile uint32_t i;
    const uint32_t N = RELOAD_LARGE;

    timer_safe_stop(tmr);

    /* RELOAD write must NOT change VALUE (deferred-reload-at-underflow) */
    v_before = tmr->VALUE;
    tmr->RELOAD = N;
    v_after_reload_write = tmr->VALUE;

    if (v_after_reload_write != v_before) {
        printf("[MEGASOC-TIMER-001] %s FAIL subtest-A: VALUE changed from "
               "0x%08x to 0x%08x right after a RELOAD write\n",
               tname, (unsigned)v_before, (unsigned)v_after_reload_write);
        errors++;
    }

    /* Seed a known large VALUE directly (EN=0, so this is immediate per
     * spec) so the decrement check below has headroom. */
    tmr->VALUE = N;

    /* Start countdown */
    tmr->CTRL = CMSDK_TIMER_CTRL_EN_Msk;
    v1 = tmr->VALUE;
    for (i = 0u; i < SETTLE_SHORT; i++) { }
    v2 = tmr->VALUE;

    if (v1 > N) {
        printf("[MEGASOC-TIMER-001] %s FAIL subtest-A: v1=0x%08x > seeded "
               "VALUE 0x%08x with EN=1\n", tname, (unsigned)v1, (unsigned)N);
        errors++;
    }
    if (v2 >= v1) {
        printf("[MEGASOC-TIMER-001] %s FAIL subtest-A: VALUE not strictly "
               "decreasing: v1=0x%08x v2=0x%08x expected v2<v1\n",
               tname, (unsigned)v1, (unsigned)v2);
        errors++;
    }

    if (errors == 0) {
        printf("[MEGASOC-TIMER-001] %s PASS subtest-A: VALUE 0x%08x kept after "
               "RELOAD write; v2=0x%08x<v1=0x%08x\n",
               tname, (unsigned)v_before, (unsigned)v2, (unsigned)v1);
        printf("TIMERCOV:COUNTDOWN:value_decrements:%s\n", tname);
    }

    timer_safe_stop(tmr);
    return errors;
}

/*---------------------------------------------------------------------------
 * Sub-test B: expiry with IRQEN=1 asserts INTSTATUS[0]; VALUE reloads and
 *             resumes countdown
 *
 * Spec §5.4 property 1:
 *   "On reaching 0: INTSTATUS[0] asserts if IRQEN=1; counter reloads from
 *    RELOAD and continues."
 * Coverage bins: expiry_asserts_intstatus, reload_resumes_after_expiry
 *--------------------------------------------------------------------------*/
static int test_b_expiry_intstatus_and_reload_resumes(const char *tname,
                                                      CMSDK_TIMER_TypeDef *tmr)
{
    int errors = 0, err_int;
    volatile uint32_t timeout = POLL_TIMEOUT;
    uint32_t va, vb;

    timer_safe_stop(tmr);
    /* RELOAD_RESUME (0x4000) is written to the RELOAD register so that after
     * the first underflow VALUE auto-reloads to 0x4000.  This gives enough
     * headroom that two back-to-back APB reads of VALUE (each ~100-200 sim-
     * cycles apart through the CMSDK subsystem) cannot both land in the same
     * countdown period and produce a spurious vb > va — the bug that caused
     * TIMER0 subtest-B to fail with the original RELOAD_EXPIRY=0x200 setting.
     * VALUE_EXPIRY_SEED (0x200) is written directly to VALUE so the FIRST
     * expiry still fires quickly — RELOAD writes are deferred-to-underflow
     * (A14(d)/SRC9), so the tmr->RELOAD write does not change VALUE; the
     * explicit tmr->VALUE assignment is required to seed a quick initial
     * countdown.  Spec §5.4: "Writing VALUE directly sets the current countdown
     * position immediately." */
    tmr->RELOAD = RELOAD_RESUME;
    tmr->VALUE  = VALUE_EXPIRY_SEED;
    tmr->CTRL   = CMSDK_TIMER_CTRL_EN_Msk | CMSDK_TIMER_CTRL_IRQEN_Msk;

    /* Poll for INTSTATUS[0] to assert at expiry */
    while (((tmr->INTSTATUS & CMSDK_TIMER_INTSTATUS_Msk) == 0u) && (--timeout != 0u)) { }

    if (timeout == 0u) {
        printf("[MEGASOC-TIMER-001] %s FAIL subtest-B: INTSTATUS[0] timeout "
               "(VALUE seed 0x%08x RELOAD 0x%08x)\n",
               tname, VALUE_EXPIRY_SEED, RELOAD_RESUME);
        timer_safe_stop(tmr);
        return 1;
    }

    /* Check INTSTATUS[0]=1 (spec: "asserts if IRQEN=1") */
    if ((tmr->INTSTATUS & CMSDK_TIMER_INTSTATUS_Msk) == 0u) {
        printf("[MEGASOC-TIMER-001] %s FAIL subtest-B: INTSTATUS[0] not set "
               "after expiry with IRQEN=1 (expiry_asserts_intstatus)\n", tname);
        errors++;
    }
    err_int = errors;

    /* Clear INTSTATUS; timer continues from reloaded RELOAD value */
    tmr->INTCLEAR = CMSDK_TIMER_INTCLEAR_Msk;

    /* Sample VALUE twice, back-to-back.  After the first expiry, VALUE has
     * auto-reloaded from RELOAD_RESUME (0x4000 = 16 384 cycles).  With a
     * 16 384-cycle reload period and ~100-200 sim-cycles between consecutive
     * APB reads, a second underflow cannot occur between va and vb — the
     * fix for the TIMER0 wrap that was observed with the original
     * RELOAD_EXPIRY=0x200 setting. */
    va = tmr->VALUE;
    vb = tmr->VALUE;

    if (va > RELOAD_RESUME) {
        printf("[MEGASOC-TIMER-001] %s FAIL subtest-B: VALUE 0x%08x > RELOAD "
               "0x%08x after expiry\n",
               tname, (unsigned)va, (unsigned)RELOAD_RESUME);
        errors++;
    }
    if (vb >= va) {
        printf("[MEGASOC-TIMER-001] %s FAIL subtest-B: VALUE not decreasing "
               "after reload: va=0x%08x vb=0x%08x\n",
               tname, (unsigned)va, (unsigned)vb);
        errors++;
    }

    if (errors == 0) {
        printf("[MEGASOC-TIMER-001] %s PASS subtest-B: INTSTATUS set; "
               "reload va=0x%08x vb=0x%08x<=0x%08x\n",
               tname, (unsigned)va, (unsigned)vb, RELOAD_RESUME);
    }
    /* 2026-11-23: cp_countdown markers, each after its own check passed */
    if (err_int == 0)
        printf("TIMERCOV:COUNTDOWN:expiry_asserts_intstatus:%s\n", tname);
    if (errors == err_int)
        printf("TIMERCOV:COUNTDOWN:reload_after_expiry:%s\n", tname);

    timer_safe_stop(tmr);
    return errors;
}

/*---------------------------------------------------------------------------
 * Sub-test C: CTRL.EN=0 freezes VALUE
 *
 * Spec §5.4 property 1:
 *   "Setting CTRL.EN=0 must freeze VALUE at its current value (two successive
 *    reads must return equal values)."
 * Coverage bin: en0_freezes_value
 *--------------------------------------------------------------------------*/
static int test_c_en0_freezes_value(const char *tname, CMSDK_TIMER_TypeDef *tmr)
{
    int errors = 0;
    uint32_t vr1, vr2;   /* while running — positive control */
    uint32_t vf1, vf2;   /* while frozen  — main check      */
    volatile uint32_t i;

    timer_safe_stop(tmr);
    tmr->RELOAD = RELOAD_LARGE;
    /* RELOAD write is deferred (see A14(d)) -- seed VALUE directly so the
     * positive-control decrement check below has headroom and doesn't
     * underflow-and-reload mid-check on a small leftover VALUE. */
    tmr->VALUE  = RELOAD_LARGE;
    tmr->CTRL   = CMSDK_TIMER_CTRL_EN_Msk;

    /* Positive control: verify VALUE IS decrementing before we stop */
    vr1 = tmr->VALUE;
    for (i = 0u; i < SETTLE_SHORT; i++) { }
    vr2 = tmr->VALUE;

    if (vr2 >= vr1) {
        printf("[MEGASOC-TIMER-001] %s FAIL subtest-C positive-ctrl: VALUE not "
               "decrementing with EN=1: vr1=0x%08x vr2=0x%08x\n",
               tname, (unsigned)vr1, (unsigned)vr2);
        errors++;
    }

    /* Stop: EN=0 */
    tmr->CTRL = 0u;
    for (i = 0u; i < SETTLE_SHORT; i++) { }   /* allow halt to propagate */

    /* Freeze check: two reads separated by SETTLE_LONG must be equal */
    vf1 = tmr->VALUE;
    for (i = 0u; i < SETTLE_LONG; i++) { }
    vf2 = tmr->VALUE;

    if (vf1 != vf2) {
        printf("[MEGASOC-TIMER-001] %s FAIL subtest-C: VALUE not frozen with "
               "EN=0: vf1=0x%08x vf2=0x%08x\n",
               tname, (unsigned)vf1, (unsigned)vf2);
        errors++;
    } else {
        printf("[MEGASOC-TIMER-001] %s PASS subtest-C: VALUE frozen at 0x%08x "
               "with EN=0 (en0_freezes_value)\n",
               tname, (unsigned)vf1);
        if (errors == 0)
            printf("TIMERCOV:COUNTDOWN:en0_freezes_value:%s\n", tname);
    }

    timer_safe_stop(tmr);
    return errors;
}

/*---------------------------------------------------------------------------
 * Sub-test D: RELOAD write while running does NOT immediately update VALUE;
 *             the new RELOAD value is only picked up at the next underflow
 *
 * Spec §5.4 property 1 (corrected 2026-07-16, see A14(d)):
 *   "Writing RELOAD while running does not immediately change VALUE ...
 *    VALUE continues its current trajectory and only picks up the new
 *    RELOAD value at the next underflow."
 * The original "write-to-reload mid-run" assumption was the same Arm
 * DDI0479 r1p0 TRM erratum (SRC9) as sub-tests A/C -- fixed in r1p1.
 * Coverage bins: reload_mid_run_does_not_change_value,
 *                new_reload_applies_at_next_underflow
 *--------------------------------------------------------------------------*/
static int test_d_reload_mid_run_deferred(const char *tname,
                                          CMSDK_TIMER_TypeDef *tmr)
{
    int errors = 0;
    uint32_t v_before, v_immediately_after;
    volatile uint32_t i;
    volatile uint32_t timeout = POLL_TIMEOUT;

    /* Start with a large reload/value so VALUE is well above RELOAD_MID_RUN */
    timer_safe_stop(tmr);
    tmr->RELOAD = RELOAD_LARGE;
    tmr->VALUE  = RELOAD_LARGE;   /* deferred RELOAD write -- seed directly */
    /* IRQEN=1 so the forced underflow below is observable via INTSTATUS. */
    tmr->CTRL   = CMSDK_TIMER_CTRL_EN_Msk | CMSDK_TIMER_CTRL_IRQEN_Msk;

    for (i = 0u; i < SETTLE_LONG; i++) { }  /* let it count for a while */

    v_before = tmr->VALUE;

    /* Overwrite RELOAD with a much smaller value while running */
    tmr->RELOAD = RELOAD_MID_RUN;
    v_immediately_after = tmr->VALUE;

    /* Corrected property: VALUE must NOT jump down to the new RELOAD; it
     * should still be close to its pre-write trajectory (large, still
     * well above RELOAD_MID_RUN). */
    if (v_immediately_after <= RELOAD_MID_RUN) {
        printf("[MEGASOC-TIMER-001] %s FAIL subtest-D: VALUE 0x%08x <= new "
               "RELOAD 0x%08x right after a mid-run RELOAD write\n",
               tname, (unsigned)v_immediately_after, (unsigned)RELOAD_MID_RUN);
        errors++;
    } else if (v_immediately_after > v_before) {
        printf("[MEGASOC-TIMER-001] %s FAIL subtest-D: VALUE 0x%08x > "
               "pre-write VALUE 0x%08x\n",
               tname, (unsigned)v_immediately_after, (unsigned)v_before);
        errors++;
    }

    /* Force a quick underflow (direct VALUE write, immediate per spec) and
     * confirm the NEW RELOAD value (not the old large one) is what gets
     * loaded at that underflow. */
    tmr->VALUE = 1u;
    while (((tmr->INTSTATUS & CMSDK_TIMER_INTSTATUS_Msk) == 0u) && (--timeout != 0u)) { }

    if (timeout == 0u) {
        printf("[MEGASOC-TIMER-001] %s FAIL subtest-D: timeout waiting for "
               "underflow after forcing VALUE=1\n", tname);
        errors++;
    } else {
        uint32_t v_after_underflow = tmr->VALUE;
        if (v_after_underflow > RELOAD_MID_RUN) {
            printf("[MEGASOC-TIMER-001] %s FAIL subtest-D: VALUE 0x%08x > "
                   "new RELOAD 0x%08x after underflow\n",
                   tname, (unsigned)v_after_underflow, (unsigned)RELOAD_MID_RUN);
            errors++;
        } else if (errors == 0) {
            /* 2026-11-23: shortened (was ~176 chars expanded, > the
             * 160-byte c_print buffer, BUG-22). */
            printf("[MEGASOC-TIMER-001] %s PASS subtest-D: VALUE 0x%08x kept "
                   "after RELOAD write; new RELOAD 0x%08x used (VALUE=0x%08x)\n",
                   tname, (unsigned)v_immediately_after,
                   (unsigned)RELOAD_MID_RUN, (unsigned)v_after_underflow);
            printf("TIMERCOV:COUNTDOWN:reload_write_deferred:%s\n", tname);
        }
    }

    timer_safe_stop(tmr);
    return errors;
}

/*---------------------------------------------------------------------------
 * Sub-test E: writing VALUE directly updates current countdown position
 *
 * Spec §5.4 property 1:
 *   "Writing VALUE directly sets the current countdown position immediately."
 * With EN=0, VALUE is frozen; a direct write must be immediately readable.
 *--------------------------------------------------------------------------*/
static int test_e_value_write_direct(const char *tname, CMSDK_TIMER_TypeDef *tmr)
{
    int errors = 0;
    uint32_t v_read;

    /* Stop timer so VALUE is frozen; write a distinctive test pattern */
    timer_safe_stop(tmr);
    tmr->VALUE = VALUE_DIRECT;
    v_read     = tmr->VALUE;

    /* With EN=0, VALUE must read back the written value exactly */
    if (v_read != VALUE_DIRECT) {
        printf("[MEGASOC-TIMER-001] %s FAIL subtest-E: VALUE write: wrote "
               "0x%08x read back 0x%08x expected equal (EN=0)\n",
               tname, (unsigned)VALUE_DIRECT, (unsigned)v_read);
        errors++;
    } else {
        printf("[MEGASOC-TIMER-001] %s PASS subtest-E: VALUE write updated "
               "position to 0x%08x (EN=0)\n", tname, (unsigned)v_read);
    }

    /* 2026-11-23: running variant. With EN=1 counting down from RELOAD_LARGE,
     * a VALUE write must move the count to the written value at once: the
     * next read is <= VALUE_DIRECT and within VALUE_RUN_SLACK of it (a far
     * larger value would mean the write was ignored). Spec 5.4 property 1. */
    timer_safe_stop(tmr);
    tmr->RELOAD = RELOAD_LARGE;
    tmr->VALUE  = RELOAD_LARGE;
    tmr->CTRL   = CMSDK_TIMER_CTRL_EN_Msk;
    tmr->VALUE  = VALUE_DIRECT;
    v_read      = tmr->VALUE;
    timer_safe_stop(tmr);
    if (v_read > VALUE_DIRECT || (VALUE_DIRECT - v_read) > VALUE_RUN_SLACK) {
        printf("[MEGASOC-TIMER-001] %s FAIL subtest-E: EN=1 VALUE write 0x%08x "
               "read 0x%08x (not immediate)\n",
               tname, (unsigned)VALUE_DIRECT, (unsigned)v_read);
        errors++;
    } else {
        printf("[MEGASOC-TIMER-001] %s PASS subtest-E: EN=1 VALUE write 0x%08x "
               "read 0x%08x\n", tname, (unsigned)VALUE_DIRECT, (unsigned)v_read);
    }
    if (errors == 0)
        printf("TIMERCOV:COUNTDOWN:value_write_immediate:%s\n", tname);

    timer_safe_stop(tmr);
    return errors;
}

/*---------------------------------------------------------------------------
 * CTRL/VALUE/RELOAD reset-value checks (A14(a)/A14(b), FULLY RESOLVED
 * 2026-07-27 from Arm CoreLink SSE-200 TRM §3.4.1 Table 3-20 p.3-93: CTRL=0x0,
 * VALUE=0x0, RELOAD=0x0).  Hard, assertable checks -- must run before any
 * other sub-test writes to this timer's registers, since the vplan item's
 * own acceptance criterion is "post-reset boundary read must assert 0x0
 * before programming."  Replaces the prior WARN-only
 * characterise_ctrl_reset() (see file header 2026-09-04 note).
 *--------------------------------------------------------------------------*/
static int check_reset_values(const char *tname, CMSDK_TIMER_TypeDef *tmr)
{
    int errors = 0;
    uint32_t ctrl   = tmr->CTRL;
    uint32_t value  = tmr->VALUE;
    uint32_t reload = tmr->RELOAD;

    printf("[MEGASOC-TIMER-001] %s reset values (expect 0): CTRL=0x%08x "
           "VALUE=0x%08x RELOAD=0x%08x\n",
           tname, (unsigned)ctrl, (unsigned)value, (unsigned)reload);

    if (ctrl != 0x0u) {
        printf("[MEGASOC-TIMER-001] %s FAIL: CTRL reset value 0x%08x != 0x0 "
               "(A14(b))\n", tname, (unsigned)ctrl);
        errors++;
    }
    if (value != 0x0u) {
        printf("[MEGASOC-TIMER-001] %s FAIL: VALUE reset value 0x%08x != 0x0 "
               "(A14(a))\n", tname, (unsigned)value);
        errors++;
    }
    if (reload != 0x0u) {
        printf("[MEGASOC-TIMER-001] %s FAIL: RELOAD reset value 0x%08x != 0x0 "
               "(A14(a))\n", tname, (unsigned)reload);
        errors++;
    }
    if (errors == 0) {
        printf("[MEGASOC-TIMER-001] %s PASS: CTRL/VALUE/RELOAD all read 0x0 "
               "post-reset, before any write\n", tname);
    }
    return errors;
}

/*---------------------------------------------------------------------------
 * Run all sub-tests on one timer instance
 *--------------------------------------------------------------------------*/
static int run_all_subtests(const char *tname, CMSDK_TIMER_TypeDef *tmr)
{
    int errors = 0;
    printf("=== [MEGASOC-TIMER-001] %s ===\n", tname);
    errors += check_reset_values(tname, tmr);
    errors += test_a_reload_deferred_and_decrement(tname, tmr);
    errors += test_b_expiry_intstatus_and_reload_resumes(tname, tmr);
    errors += test_c_en0_freezes_value(tname, tmr);
    errors += test_d_reload_mid_run_deferred(tname, tmr);
    errors += test_e_value_write_direct(tname, tmr);
    return errors;
}

/*---------------------------------------------------------------------------
 * Main
 *--------------------------------------------------------------------------*/
int main(void)
{
    int errors = 0;

    UartStdOutInit();
    printf("MegaSoC TIMER load/reload countdown control test "
           "[MEGASOC-TIMER-001]\n");
    printf("spec_ref: megasoc_spec.md s5.4 property 1\n");

    errors += run_all_subtests("TIMER0", CMSDK_TIMER0);
    errors += run_all_subtests("TIMER1", CMSDK_TIMER1);

    printf("Total errors: %d\n", errors);
    if (errors == 0) {
        printf("TEST PASSED\n");
        TEST_PASS();
    } else {
        printf("TEST FAILED\n");
        TEST_FAIL();
    }

    while (1) { }
}
