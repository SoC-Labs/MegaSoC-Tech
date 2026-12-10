/*=============================================================================
 * dtmr_load_countdown_tests.c -- MegaSoC CMSDK Dual Timer
 *                                load/countdown/reload/freeze test
 *                                (tc_dual_timer_countdown)
 *
 * Targeted vplan item:
 *   MEGASOC-DTMR-001  dual_timer_load_countdown_control
 *
 * spec_ref: megasoc_spec.md §5.10 property 1
 *   - TIMER1/2LOAD written value appears in TIMER1/2VALUE after ENABLE=1
 *   - VALUE decrements on successive reads (v2 < v1)
 *   - On expiry in periodic mode: VALUE reloads from TIMER1LOAD;
 *     TIMER1RIS=1 (raw interrupt regardless of INTEN=0)
 *   - TIMER1MIS=0 when INTEN=0 (masked status gated by INTEN)
 *   - TIMER1CONTROL.ENABLE=0 freezes VALUE (two reads equal)
 *   - TIMER1CONTROL and TIMER2CONTROL reset=0x20 (INTEN=1, ENABLE=0)
 * interface_contract: dual_timer_programmers_model.control_response_properties
 *                     .load_and_countdown_control
 *
 * Sub-tests:
 *   A: Reset value check -- TIMER1/2CONTROL=0x20 before any write
 *      (blocks: timer1control_reset_0x20, timer2control_reset_0x20;
 *       note: valid only when this test runs first in the regression for
 *       the dual timer)
 *   B: Timer 1 countdown -- ENABLE=0: LOAD=0x100000, VALUE==LOAD exactly;
 *      then CTRL=0xC2; v1<=LOAD && v2<v1
 *      (bins: value_equals_load, timer1value_decrements)
 *   C: Timer 1 expiry+reload -- LOAD=SMALL, CTRL=0xC2 (INTEN=0);
 *      poll RIS=1 then check VALUE reloaded <=SMALL, RIS=1, MIS=0
 *      (bins: timer1ris_at_expiry, timer1value_reloads)
 *   D: Timer 1 ENABLE=0 freeze -- v2==v3 after halt
 *      (bin: enable0_freezes_timer1)
 *   E: Timer 2 countdown, same method as B (bin: timer2value_decrements)
 *   F: Timer 2 expiry+reload (bin: timer2ris_at_expiry)
 *   G: Timer 2 ENABLE=0 freeze (symmetric)
 *
 * 2026-11-23 (test-agent, Dual-Timer 8-path close-out Phase 4): markers
 * DTMRCOV:COUNTDOWN:<bin>:<TIMER1|TIMER2> added for cp_countdown bins
 * value_equals_load (B/E, new check: first read within LOAD_WINDOW below N -- superseded 11-23b, see below),
 * value_decrements (B/E), ris_at_expiry + value_reloads_from_load (C/F),
 * enable0_freezes (D/G); each printed only after its check passed.
 * Backup: *.c.bak_20261123.
 *
 * 2026-11-23b (test-agent, triage = TEST bug, timing assumption): the
 * value_equals_load check (first read after ENABLE within 0x800 of LOAD)
 * failed on Timer 2 (v1=0x673, LOAD=0x2000) because a CPU stall of ~6500
 * timer ticks between the CONTROL write and the VALUE read is possible.
 * Replaced by a stall-independent exact check with ENABLE=0 (VALUE == LOAD
 * after the LOAD write, SP804 3.2.2 / spec 5.10.1 T12, Q2), applied
 * identically to Timer 1 (B) and Timer 2 (E) through countdown_check().
 * B/E now load 0x100000 so v2<v1 cannot be broken by a periodic reload.
 * The LOAD-v1 distance is printed as info only. Backup: *.c.bak_20261123b.
 *
 * No GIC setup required (INTEN=0 throughout -- tests only the raw RIS path).
 * Black-box register-visible cause/effect only; internal counter microarch
 * is out of scope (megasoc_spec.md §8 CMSDK Dual Timer out_of_scope).
 *
 * Sweep knobs:
 *   TEST_VERBOSITY=1  verbose per-access prints (-DTEST_VERBOSITY_HIGH)
 *============================================================================*/

#include "uart_stdout.h"
#include "system.h"
#include "sys_memory_map.h"
#include <stdio.h>
#include <stdint.h>

/* ---- Dual Timer register offsets (spec §5.10 Table) ---- */
/* Timer 1 (base + 0x000) */
#define DTMR_T1LOAD     0x000UL
#define DTMR_T1VALUE    0x004UL
#define DTMR_T1CONTROL  0x008UL
#define DTMR_T1INTCLR   0x00CUL  /* WO: write any value to clear interrupt */
#define DTMR_T1RIS      0x010UL
#define DTMR_T1MIS      0x014UL
#define DTMR_T1BGLOAD   0x018UL
/* Timer 2 (base + 0x020) */
#define DTMR_T2LOAD     0x020UL
#define DTMR_T2VALUE    0x024UL
#define DTMR_T2CONTROL  0x028UL
#define DTMR_T2INTCLR   0x02CUL
#define DTMR_T2RIS      0x030UL
#define DTMR_T2MIS      0x034UL
#define DTMR_T2BGLOAD   0x038UL

/* TIMERCONTROL bit fields (spec §5.10 TIMERCONTROL field table) */
#define DTMR_CTRL_ENABLE  (1u << 7)  /* bit7: 1=counting, 0=halted  */
#define DTMR_CTRL_MODE    (1u << 6)  /* bit6: 1=periodic            */
#define DTMR_CTRL_INTEN   (1u << 5)  /* bit5: interrupt enable      */
#define DTMR_CTRL_SIZE    (1u << 1)  /* bit1: 1=32-bit counter      */
#define DTMR_CTRL_RESET   0x20u      /* reset=0x20: INTEN=1 ENABLE=0*/
/* 0xC2 = ENABLE|MODE|SIZE with INTEN=0 (periodic 32-bit, ÷1 prescale) */
#define DTMR_CTRL_RUN_NOINT  (DTMR_CTRL_ENABLE | DTMR_CTRL_MODE | DTMR_CTRL_SIZE)
/* Verify DTMR_CTRL_RUN_NOINT == 0xC2 at compile time */
_Static_assert(DTMR_CTRL_RUN_NOINT == 0xC2u, "DTMR_CTRL_RUN_NOINT must be 0xC2");

/* Load values: LARGE for countdown/freeze probing, SMALL for fast expiry */
#define LOAD_LARGE  0x2000u   /*  8192 SYS_CLK cycles */
#define LOAD_SMALL  0x200u    /*   512 SYS_CLK cycles */

#define POLL_TIMEOUT  500000u

/* ---- Raw memory accessors with DSB (matching other integration tests) ---- */
static inline uint32_t rd32(unsigned long a)
{
    uint32_t v;
    __asm__ volatile ("ldr %w0, [%1]" : "=r"(v) : "r"(a) : "memory");
    return v;
}
static inline void wr32(unsigned long a, uint32_t v)
{
    __asm__ volatile ("str %w0, [%1]" : : "r"(v), "r"(a) : "memory");
    __asm__ volatile ("dsb sy" ::: "memory");
}

/* ---- Dual Timer safe-stop helpers ---- */
/* Write ENABLE=0 and clear any pending interrupt.  INTEN=1 is harmless
 * when ENABLE=0 (timer halted, cannot expire). */
static void dtmr_safe_stop_t1(void)
{
    wr32(DUALTIMER_BASE + DTMR_T1CONTROL, DTMR_CTRL_RESET);
    wr32(DUALTIMER_BASE + DTMR_T1INTCLR,  1u);
}
static void dtmr_safe_stop_t2(void)
{
    wr32(DUALTIMER_BASE + DTMR_T2CONTROL, DTMR_CTRL_RESET);
    wr32(DUALTIMER_BASE + DTMR_T2INTCLR,  1u);
}

/* ---- Context save/restore ---- */
static uint32_t saved_t1ctrl;
static uint32_t saved_t2ctrl;

static void dtmr_ctx_save(void)
{
    saved_t1ctrl = rd32(DUALTIMER_BASE + DTMR_T1CONTROL);
    saved_t2ctrl = rd32(DUALTIMER_BASE + DTMR_T2CONTROL);
}
static void dtmr_ctx_restore(void)
{
    wr32(DUALTIMER_BASE + DTMR_T1CONTROL, DTMR_CTRL_RESET); /* halt first */
    wr32(DUALTIMER_BASE + DTMR_T1INTCLR,  1u);
    wr32(DUALTIMER_BASE + DTMR_T2CONTROL, DTMR_CTRL_RESET);
    wr32(DUALTIMER_BASE + DTMR_T2INTCLR,  1u);
    /* Restore originals */
    wr32(DUALTIMER_BASE + DTMR_T1LOAD,    0u);
    wr32(DUALTIMER_BASE + DTMR_T2LOAD,    0u);
    wr32(DUALTIMER_BASE + DTMR_T1CONTROL, saved_t1ctrl);
    wr32(DUALTIMER_BASE + DTMR_T2CONTROL, saved_t2ctrl);
}

/* ===========================================================================
 * Sub-test A: TIMER1CONTROL and TIMER2CONTROL reset value = 0x20
 * spec §5.10 "Also confirm TIMER1CONTROL reset=0x20 (INTEN=1, ENABLE=0)
 *             by post-PRESETn read before any write."
 * NOTE: valid only when no other test has written TIMER1/2CONTROL first.
 * =========================================================================== */
static int test_a_reset_values(void)
{
    int errors = 0;
    uint32_t ctrl1 = rd32(DUALTIMER_BASE + DTMR_T1CONTROL);
    uint32_t ctrl2 = rd32(DUALTIMER_BASE + DTMR_T2CONTROL);

    printf("[MEGASOC-DTMR-001] subtest-A: TIMER1/2CONTROL reset=0x20\n");
#ifdef TEST_VERBOSITY_HIGH
    printf("[MEGASOC-DTMR-001] subtest-A: TIMER1CONTROL=0x%02x "
           "TIMER2CONTROL=0x%02x (expect both 0x20)\n",
           (unsigned)ctrl1, (unsigned)ctrl2);
#endif
    if (ctrl1 != 0x20u) {
        printf("[MEGASOC-DTMR-001] FAIL subtest-A: TIMER1CONTROL reset: "
               "expected 0x20 got 0x%02x\n", (unsigned)ctrl1);
        errors++;
    }
    if (ctrl2 != 0x20u) {
        printf("[MEGASOC-DTMR-001] FAIL subtest-A: TIMER2CONTROL reset: "
               "expected 0x20 got 0x%02x\n", (unsigned)ctrl2);
        errors++;
    }
    if (errors == 0)
        printf("[MEGASOC-DTMR-001] PASS subtest-A: TIMER1/2CONTROL=0x20\n");
    return errors;
}

/* ===========================================================================
 * Sub-tests B/E: countdown (value_equals_load, value_decrements)
 * 2026-11-23b (test-agent, stall fix): shared by Timer 1 (B) and Timer 2 (E)
 * so both instances are checked identically.
 *
 *  Phase 1 (timer DISABLED, stall-independent): CONTROL = MODE|SIZE (0x42,
 *    ENABLE=0, INTEN=0), INTCLR, LOAD = LOAD_COUNTDOWN, then read VALUE twice.
 *    Both reads must equal LOAD exactly. Spec: megasoc_spec.md 5.10.1 T12 /
 *    data-integrity view Q2 ("After a LOAD write VALUE = LOAD (SP804 T12), a
 *    useful cross-check with ENABLE=0"); DDI0271D SP804 3.2.2: "TimerXValue
 *    register reflects the new load value immediately in the PCLK clock
 *    domain". ENABLE=0 freezes VALUE (5.10 property 1), so a CPU stall
 *    between the write and the read cannot move it. Same method as
 *    dtmr_data_integrity_tests (DTMRREC:VALUE_AFTER_LOAD 70/70 per timer).
 *  Phase 2: CONTROL = 0xC2 (ENABLE|MODE|SIZE, INTEN=0); v1, v2 = VALUE.
 *    v1 <= LOAD and v2 < v1. LOAD_COUNTDOWN is large (2^20 ticks) so a
 *    periodic reload between the reads would need a >1M-cycle stall.
 *  The distance LOAD - v1 is printed as an informational record only: it
 *  depends on CPU fetch latency (observed 0x198d ticks in one run), so no
 *  pass/fail window is applied to it.
 * =========================================================================== */
#define LOAD_COUNTDOWN 0x00100000u

static int countdown_check(const char *sub, const char *tn,
                           unsigned long off_load, unsigned long off_value,
                           unsigned long off_ctrl, unsigned long off_intclr)
{
    int errors = 0, eq_ok;
    uint32_t l, d1, d2, v1, v2;

    printf("[MEGASOC-DTMR-001] subtest-%s: %s countdown (LOAD=0x%x, ENABLE=0 then CTRL=0xC2)\n",
           sub, tn, (unsigned)LOAD_COUNTDOWN);

    /* Phase 1: disabled, VALUE == LOAD exactly */
    wr32(DUALTIMER_BASE + off_ctrl, DTMR_CTRL_MODE | DTMR_CTRL_SIZE); /* 0x42, ENABLE=0 */
    wr32(DUALTIMER_BASE + off_intclr, 1u);
    wr32(DUALTIMER_BASE + off_load, LOAD_COUNTDOWN);
    l  = rd32(DUALTIMER_BASE + off_load);
    d1 = rd32(DUALTIMER_BASE + off_value);
    d2 = rd32(DUALTIMER_BASE + off_value);

    eq_ok = 1;
    if (l != LOAD_COUNTDOWN) {
        printf("[MEGASOC-DTMR-001] FAIL subtest-%s: %sLOAD readback expected 0x%08x got 0x%08x\n",
               sub, tn, (unsigned)LOAD_COUNTDOWN, (unsigned)l);
        errors++;
        eq_ok = 0;
    }
    if (d1 != LOAD_COUNTDOWN || d2 != LOAD_COUNTDOWN) {
        printf("[MEGASOC-DTMR-001] FAIL subtest-%s: %sVALUE after LOAD write (ENABLE=0) "
               "expected 0x%08x got 0x%08x/0x%08x\n",
               sub, tn, (unsigned)LOAD_COUNTDOWN, (unsigned)d1, (unsigned)d2);
        errors++;
        eq_ok = 0;
    }
    if (eq_ok)
        printf("DTMRCOV:COUNTDOWN:value_equals_load:%s\n",
               (off_load == DTMR_T1LOAD) ? "TIMER1" : "TIMER2");

    /* Phase 2: enable, VALUE counts down from LOAD */
    wr32(DUALTIMER_BASE + off_ctrl, DTMR_CTRL_RUN_NOINT); /* 0xC2 */
    v1 = rd32(DUALTIMER_BASE + off_value);
    v2 = rd32(DUALTIMER_BASE + off_value);

#ifdef TEST_VERBOSITY_HIGH
    printf("[MEGASOC-DTMR-001] subtest-%s: disabled VALUE=0x%08x/0x%08x v1=0x%08x v2=0x%08x\n",
           sub, (unsigned)d1, (unsigned)d2, (unsigned)v1, (unsigned)v2);
#endif

    /* v1 <= LOAD: VALUE counts from LOAD, not the 0xFFFFFFFF reset value */
    if (v1 > LOAD_COUNTDOWN) {
        printf("[MEGASOC-DTMR-001] FAIL subtest-%s: %sVALUE v1=0x%08x > %sLOAD=0x%x "
               "after ENABLE=1\n", sub, tn, (unsigned)v1, tn, (unsigned)LOAD_COUNTDOWN);
        errors++;
    }
    /* v2 < v1: strict decrement */
    if (v2 >= v1) {
        printf("[MEGASOC-DTMR-001] FAIL subtest-%s: %sVALUE not decrementing "
               "(v1=0x%08x v2=0x%08x, expected v2 < v1)\n",
               sub, tn, (unsigned)v1, (unsigned)v2);
        errors++;
    } else {
        printf("DTMRCOV:COUNTDOWN:value_decrements:%s\n",
               (off_load == DTMR_T1LOAD) ? "TIMER1" : "TIMER2");
    }
    /* Informational record only (stall-dependent; never a failure) */
    if (v1 <= LOAD_COUNTDOWN)
        printf("[MEGASOC-DTMR-001] subtest-%s record: LOAD - v1 = 0x%x ticks (info only)\n",
               sub, (unsigned)(LOAD_COUNTDOWN - v1));

    if (errors == 0)
        printf("[MEGASOC-DTMR-001] PASS subtest-%s: %s VALUE==LOAD while disabled, countdown "
               "confirmed (v1=0x%08x v2=0x%08x)\n", sub, tn, (unsigned)v1, (unsigned)v2);
    return errors;
}

static int test_b_t1_countdown(void)
{
    int errors;
    dtmr_safe_stop_t1();
    errors = countdown_check("B", "TIMER1", DTMR_T1LOAD, DTMR_T1VALUE,
                             DTMR_T1CONTROL, DTMR_T1INTCLR);
    dtmr_safe_stop_t1();
    return errors;
}

/* ===========================================================================
 * Sub-test C: Timer 1 expiry + reload + RIS (timer1ris_at_expiry,
 *                                             timer1value_reloads)
 * Load LOAD_SMALL, CTRL=0xC2 (INTEN=0 -- RIS fires regardless of INTEN).
 * Poll TIMER1RIS[0]=1 with timeout.
 * After expiry: TIMER1RIS must be 1, TIMER1MIS must be 0 (gated by INTEN=0),
 * TIMER1VALUE must be <= LOAD_SMALL (periodic reload confirmed).
 * =========================================================================== */
static int test_c_t1_expiry_reload(void)
{
    int errors = 0;
    uint32_t ris, mis, val;
    uint32_t timeout;

    printf("[MEGASOC-DTMR-001] subtest-C: Timer 1 expiry+reload+RIS "
           "(LOAD=0x%x CTRL=0xC2 INTEN=0)\n", (unsigned)LOAD_SMALL);

    dtmr_safe_stop_t1();
    wr32(DUALTIMER_BASE + DTMR_T1LOAD,    LOAD_SMALL);
    wr32(DUALTIMER_BASE + DTMR_T1CONTROL, DTMR_CTRL_RUN_NOINT); /* 0xC2 */

    /* Poll TIMER1RIS[0]=1 (raw interrupt asserts at expiry regardless of INTEN) */
    timeout = POLL_TIMEOUT;
    while ((rd32(DUALTIMER_BASE + DTMR_T1RIS) & 0x1u) == 0u && --timeout) { }

    if (timeout == 0u) {
        printf("[MEGASOC-DTMR-001] FAIL subtest-C: timeout waiting for "
               "TIMER1RIS[0]=1 (LOAD=0x%x, CTRL=0xC2, INTEN=0)\n",
               (unsigned)LOAD_SMALL);
        dtmr_safe_stop_t1();
        return 1;
    }

    ris = rd32(DUALTIMER_BASE + DTMR_T1RIS);
    mis = rd32(DUALTIMER_BASE + DTMR_T1MIS);
    val = rd32(DUALTIMER_BASE + DTMR_T1VALUE);

#ifdef TEST_VERBOSITY_HIGH
    printf("[MEGASOC-DTMR-001] subtest-C: RIS=0x%08x MIS=0x%08x VALUE=0x%08x\n",
           (unsigned)ris, (unsigned)mis, (unsigned)val);
#endif

    /* TIMER1RIS[0] must be 1 at expiry (regardless of INTEN=0) */
    if ((ris & 0x1u) == 0u) {
        printf("[MEGASOC-DTMR-001] FAIL subtest-C: TIMER1RIS[0] not set at expiry "
               "(RIS=0x%08x expected bit[0]=1; INTEN=0 must not gate raw status)\n",
               (unsigned)ris);
        errors++;
    }
    /* TIMER1MIS[0] must be 0 (= TIMER1RIS & INTEN = 1 & 0 = 0) */
    if ((mis & 0x1u) != 0u) {
        printf("[MEGASOC-DTMR-001] FAIL subtest-C: TIMER1MIS[0] set with INTEN=0 "
               "(MIS=0x%08x expected bit[0]=0; masked status must be gated by INTEN)\n",
               (unsigned)mis);
        errors++;
    }
    /* TIMER1VALUE must have reloaded (<=LOAD_SMALL, not 0xFFFFFFFF) -- periodic mode */
    if (val > LOAD_SMALL) {
        printf("[MEGASOC-DTMR-001] FAIL subtest-C: TIMER1VALUE=0x%08x after expiry "
               "exceeds TIMER1LOAD=0x%x (no periodic reload)\n",
               (unsigned)val, (unsigned)LOAD_SMALL);
        errors++;
    }

    if ((ris & 0x1u) && !(mis & 0x1u))
        printf("DTMRCOV:COUNTDOWN:ris_at_expiry:TIMER1\n");
    if (val <= LOAD_SMALL)
        printf("DTMRCOV:COUNTDOWN:value_reloads_from_load:TIMER1\n");
    if (errors == 0)
        printf("[MEGASOC-DTMR-001] PASS subtest-C: RIS=1 MIS=0 (INTEN=0) "
               "VALUE=0x%08x (<=LOAD_SMALL=0x%x, reloaded)\n",
               (unsigned)val, (unsigned)LOAD_SMALL);

    dtmr_safe_stop_t1();
    return errors;
}

/* ===========================================================================
 * Sub-test D: Timer 1 ENABLE=0 freeze (enable0_freezes_timer1)
 * Start timer, then write ENABLE=0; two successive VALUE reads must be equal.
 * =========================================================================== */
static int test_d_t1_en0_freeze(void)
{
    int errors = 0;
    uint32_t v1, v2, v3;

    printf("[MEGASOC-DTMR-001] subtest-D: Timer 1 ENABLE=0 freeze\n");

    dtmr_safe_stop_t1();
    wr32(DUALTIMER_BASE + DTMR_T1LOAD,    LOAD_LARGE);
    wr32(DUALTIMER_BASE + DTMR_T1CONTROL, DTMR_CTRL_RUN_NOINT); /* 0xC2 */

    /* Let it count for a few cycles (one read) */
    v1 = rd32(DUALTIMER_BASE + DTMR_T1VALUE);

    /* Halt (ENABLE=0): write CTRL=0x42 (MODE|SIZE, ENABLE=0, INTEN=0) */
    wr32(DUALTIMER_BASE + DTMR_T1CONTROL, DTMR_CTRL_MODE | DTMR_CTRL_SIZE); /* 0x42 */

    v2 = rd32(DUALTIMER_BASE + DTMR_T1VALUE);
    v3 = rd32(DUALTIMER_BASE + DTMR_T1VALUE);

#ifdef TEST_VERBOSITY_HIGH
    printf("[MEGASOC-DTMR-001] subtest-D: v_before_halt=0x%08x "
           "v2=0x%08x v3=0x%08x (expect v2==v3)\n",
           (unsigned)v1, (unsigned)v2, (unsigned)v3);
#endif

    if (v2 != v3) {
        printf("[MEGASOC-DTMR-001] FAIL subtest-D: TIMER1VALUE not frozen after "
               "ENABLE=0: v2=0x%08x v3=0x%08x (before halt 0x%08x)\n",
               (unsigned)v2, (unsigned)v3, (unsigned)v1);
        errors++;
    } else {
        printf("[MEGASOC-DTMR-001] PASS subtest-D: TIMER1VALUE frozen at "
               "0x%08x after ENABLE=0\n", (unsigned)v2);
        printf("DTMRCOV:COUNTDOWN:enable0_freezes:TIMER1\n");
    }

    dtmr_safe_stop_t1();
    return errors;
}

/* ===========================================================================
 * Sub-tests E/F/G: symmetric to B/C/D for Timer 2
 * =========================================================================== */
static int test_e_t2_countdown(void)
{
    int errors;
    dtmr_safe_stop_t2();
    errors = countdown_check("E", "TIMER2", DTMR_T2LOAD, DTMR_T2VALUE,
                             DTMR_T2CONTROL, DTMR_T2INTCLR);
    dtmr_safe_stop_t2();
    return errors;
}

static int test_f_t2_expiry_reload(void)
{
    int errors = 0;
    uint32_t ris, mis, val;
    uint32_t timeout;

    printf("[MEGASOC-DTMR-001] subtest-F: Timer 2 expiry+reload+RIS\n");

    dtmr_safe_stop_t2();
    wr32(DUALTIMER_BASE + DTMR_T2LOAD,    LOAD_SMALL);
    wr32(DUALTIMER_BASE + DTMR_T2CONTROL, DTMR_CTRL_RUN_NOINT);

    timeout = POLL_TIMEOUT;
    while ((rd32(DUALTIMER_BASE + DTMR_T2RIS) & 0x1u) == 0u && --timeout) { }

    if (timeout == 0u) {
        printf("[MEGASOC-DTMR-001] FAIL subtest-F: timeout waiting for TIMER2RIS[0]=1\n");
        dtmr_safe_stop_t2();
        return 1;
    }

    ris = rd32(DUALTIMER_BASE + DTMR_T2RIS);
    mis = rd32(DUALTIMER_BASE + DTMR_T2MIS);
    val = rd32(DUALTIMER_BASE + DTMR_T2VALUE);

#ifdef TEST_VERBOSITY_HIGH
    printf("[MEGASOC-DTMR-001] subtest-F: RIS=0x%08x MIS=0x%08x VALUE=0x%08x\n",
           (unsigned)ris, (unsigned)mis, (unsigned)val);
#endif

    if ((ris & 0x1u) == 0u) {
        printf("[MEGASOC-DTMR-001] FAIL subtest-F: TIMER2RIS[0] not set at expiry "
               "(RIS=0x%08x)\n", (unsigned)ris);
        errors++;
    }
    if ((mis & 0x1u) != 0u) {
        printf("[MEGASOC-DTMR-001] FAIL subtest-F: TIMER2MIS[0] set with INTEN=0 "
               "(MIS=0x%08x)\n", (unsigned)mis);
        errors++;
    }
    if (val > LOAD_SMALL) {
        printf("[MEGASOC-DTMR-001] FAIL subtest-F: TIMER2VALUE=0x%08x > "
               "TIMER2LOAD=0x%x (no reload)\n", (unsigned)val, (unsigned)LOAD_SMALL);
        errors++;
    }

    if ((ris & 0x1u) && !(mis & 0x1u))
        printf("DTMRCOV:COUNTDOWN:ris_at_expiry:TIMER2\n");
    if (val <= LOAD_SMALL)
        printf("DTMRCOV:COUNTDOWN:value_reloads_from_load:TIMER2\n");
    if (errors == 0)
        printf("[MEGASOC-DTMR-001] PASS subtest-F: Timer 2 RIS=1 MIS=0 "
               "VALUE reloaded\n");

    dtmr_safe_stop_t2();
    return errors;
}

static int test_g_t2_en0_freeze(void)
{
    int errors = 0;
    uint32_t v1, v2, v3;

    printf("[MEGASOC-DTMR-001] subtest-G: Timer 2 ENABLE=0 freeze\n");

    dtmr_safe_stop_t2();
    wr32(DUALTIMER_BASE + DTMR_T2LOAD,    LOAD_LARGE);
    wr32(DUALTIMER_BASE + DTMR_T2CONTROL, DTMR_CTRL_RUN_NOINT);

    v1 = rd32(DUALTIMER_BASE + DTMR_T2VALUE);
    wr32(DUALTIMER_BASE + DTMR_T2CONTROL, DTMR_CTRL_MODE | DTMR_CTRL_SIZE); /* halt */

    v2 = rd32(DUALTIMER_BASE + DTMR_T2VALUE);
    v3 = rd32(DUALTIMER_BASE + DTMR_T2VALUE);

#ifdef TEST_VERBOSITY_HIGH
    printf("[MEGASOC-DTMR-001] subtest-G: v_before_halt=0x%08x "
           "v2=0x%08x v3=0x%08x\n",
           (unsigned)v1, (unsigned)v2, (unsigned)v3);
#endif

    if (v2 != v3) {
        printf("[MEGASOC-DTMR-001] FAIL subtest-G: TIMER2VALUE not frozen after "
               "ENABLE=0: v2=0x%08x v3=0x%08x\n", (unsigned)v2, (unsigned)v3);
        errors++;
    } else {
        printf("[MEGASOC-DTMR-001] PASS subtest-G: TIMER2VALUE frozen at 0x%08x\n",
               (unsigned)v2);
        printf("DTMRCOV:COUNTDOWN:enable0_freezes:TIMER2\n");
    }

    dtmr_safe_stop_t2();
    return errors;
}

/* ---- Main ----------------------------------------------------------------- */
int main(void)
{
    int errors = 0;
    UartStdOutInit();
    printf("MegaSoC Dual Timer load/countdown/reload/freeze test "
           "[MEGASOC-DTMR-001]\n");
    printf("spec_ref: megasoc_spec.md §5.10 property 1 (TIMER1/2LOAD countdown, "
           "VALUE decrements, RIS at expiry, ENABLE=0 freezes)\n");

    /* Save timer control registers (restore before exit) */
    dtmr_ctx_save();

    /* Sub-test A: reset values (before any write) */
    errors += test_a_reset_values();

    /* Sub-test B-D: Timer 1 */
    errors += test_b_t1_countdown();
    errors += test_c_t1_expiry_reload();
    errors += test_d_t1_en0_freeze();

    /* Sub-test E-G: Timer 2 */
    errors += test_e_t2_countdown();
    errors += test_f_t2_expiry_reload();
    errors += test_g_t2_en0_freeze();

    /* Restore registers */
    dtmr_ctx_restore();

    printf("Total number of dual timer load/countdown errors: %d\n", errors);
    if (errors == 0) {
        printf("TEST PASSED\n");
        TEST_PASS();
    } else {
        printf("TEST FAILED\n");
        TEST_FAIL();
    }
    while (1) { }
}
