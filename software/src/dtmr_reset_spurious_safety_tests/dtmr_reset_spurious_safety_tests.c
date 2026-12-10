/*=============================================================================
 * dtmr_reset_spurious_safety_tests.c -- MegaSoC CMSDK Dual Timer
 *                                        INTEN=1-at-reset / spurious-interrupt
 *                                        safety check (tc_dual_timer_reset)
 *
 * Targeted vplan item:
 *   MEGASOC-DTMR-004  dual_timer_inten_reset_spurious_safety
 *
 * spec_ref: megasoc_spec.md §5.10 property 4
 *   "Read TIMER1CONTROL immediately after SYS_PRESETn deasserts — confirm
 *    reset=0x20 (INTEN=1, ENABLE=0). Confirm TIMINT1/SPI 73 is NOT asserted
 *    at reset (TIMER1RIS=0). This checks that the timer-halted state prevents
 *    false firing despite INTEN=1."
 *   Also: spec §5.10 register map:
 *     TIMER1CONTROL reset=0x20 (INTEN=1, ENABLE=0, all other fields=0)
 *     TIMER1RIS     reset=0x0
 *     TIMER2CONTROL reset=0x20
 *     TIMER2RIS     reset=0x0
 *   And: spec §5 interrupt map rows 73/74 (SPI 73=TIMINT1, SPI 74=TIMINT2)
 * interface_contract: dual_timer_programmers_model.registers.TIMER1/2CONTROL
 *                     (reset=0x20) / TIMER1/2RIS (reset=0x0)
 *
 * Coverage bins (vplan MEGASOC-DTMR-004,
 *   covergroup cg_dtmr_control.cp_reset_safe):
 *   timer1control_reset_0x20  -- TIMER1CONTROL reads 0x20 at reset
 *   timer2control_reset_0x20  -- TIMER2CONTROL reads 0x20 at reset
 *   timer1ris_zero_at_reset   -- TIMER1RIS reads 0x0 at reset
 *   timer2ris_zero_at_reset   -- TIMER2RIS reads 0x0 at reset
 *   spi73_not_pending_at_reset -- GIC SPI 73 NOT pending at reset
 *   spi74_not_pending_at_reset -- GIC SPI 74 NOT pending at reset
 *
 * Test is READ-ONLY on the dual timer registers.  No timer is started and
 * no interrupt is generated.  GIC registers are also read-only (GICD_ISPENDRn
 * is readable without GICD_CTLR=1).
 *
 * NOTE: The TIMER1/2CONTROL reset-value check is only meaningful when this
 * test runs before any other software has written those registers (i.e. first
 * or early in the dual-timer regression group).  If a prior test wrote and
 * then restored TIMER1/2CONTROL to 0x20, the check remains correct.
 * The TIMER1/2RIS=0 and SPI-not-pending checks are the definitive
 * spurious-safety assertions and hold whenever ENABLE=0.
 *
 * 2026-11-23 (test-agent, Dual-Timer 8-path close-out Phase 4): markers
 * DTMRCOV:RESET:{control_reset_0x20,ris_zero_at_reset,spi_not_pending_at_reset}
 * :<TIMER1|TIMER2> printed after each passing sub-test (cp_reset, shared with
 * MEGASOC-DTMR-007). Backup: *.c.bak_20261123.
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
#define DTMR_T1CONTROL  0x008UL  /* RW, reset=0x20: INTEN=1, ENABLE=0 */
#define DTMR_T1RIS      0x010UL  /* RO, reset=0x0  */
#define DTMR_T2CONTROL  0x028UL  /* RW, reset=0x20: INTEN=1, ENABLE=0 */
#define DTMR_T2RIS      0x030UL  /* RO, reset=0x0  */

/* TIMERCONTROL expected reset value (spec §5.10: INTEN=bit5=1, all others 0) */
#define DTMR_CTRL_RESET 0x20u

/* ---- GIC400 base addresses (sys_memory_map.h §2 row GIC) ---- */
#define GICD_BASE       0x01101000UL   /* Distributor: GIC_BASE + 0x1000     */
#define GICD_CTLR_OFF   0x000UL        /* GICD_CTLR  (RW) reset=0x0          */
#define GICD_ISPENDR_OFF 0x200UL       /* GICD_ISPENDRn (RW) 1 bit per IRQ   */

/* GIC SPI IDs for the dual timer (sys_intr_map.h; spec §5 rows 73/74) */
#define TIMINT1_SPI  73U   /* Timer 1: PERI[36] -> GIC SPI 73 */
#define TIMINT2_SPI  74U   /* Timer 2: PERI[37] -> GIC SPI 74 */

/* ---- Raw memory accessors with DSB ---- */
static inline uint32_t rd32(unsigned long a)
{
    uint32_t v;
    __asm__ volatile ("ldr %w0, [%1]" : "=r"(v) : "r"(a) : "memory");
    return v;
}

/* ---- GIC helper: read the pending bit for one SPI from GICD_ISPENDRn ---- */
/* Returns 1 if SPI <id> is pending, 0 if not.                                */
static uint32_t gicd_spi_pending(unsigned int id)
{
    unsigned long reg_addr = GICD_BASE + GICD_ISPENDR_OFF
                             + (unsigned long)((id / 32U) * 4U);
    uint32_t bit = 1u << (id % 32U);
    return (rd32(reg_addr) & bit) ? 1u : 0u;
}

/* ===========================================================================
 * Sub-test A: TIMER1CONTROL reset value = 0x20
 * spec §5.10 TIMER1CONTROL reset=0x20 (INTEN=1, ENABLE=0)
 *   [MEGASOC-DTMR-004] coverage bin: timer1control_reset_0x20
 * No writes; purely observational.
 * =========================================================================== */
static int test_a_t1ctrl_reset(void)
{
    uint32_t ctrl = rd32(DUALTIMER_BASE + DTMR_T1CONTROL);

#ifdef TEST_VERBOSITY_HIGH
    printf("[MEGASOC-DTMR-004] subtest-A: TIMER1CONTROL=0x%02x (expect 0x20)\n",
           (unsigned)ctrl);
#endif

    if (ctrl != DTMR_CTRL_RESET) {
        printf("[MEGASOC-DTMR-004] FAIL subtest-A timer1control_reset_0x20: "
               "expected 0x%02x got 0x%02x\n",
               (unsigned)DTMR_CTRL_RESET, (unsigned)ctrl);
        return 1;
    }
    printf("[MEGASOC-DTMR-004] PASS subtest-A: TIMER1CONTROL=0x20 "
           "(INTEN=1 ENABLE=0) confirmed\n");
    printf("DTMRCOV:RESET:control_reset_0x20:TIMER1\n");
    return 0;
}

/* ===========================================================================
 * Sub-test B: TIMER1RIS = 0 at reset
 * spec §5.10 TIMER1RIS reset=0x0 (ENABLE=0 prevents counter from expiring,
 * so no interrupt is pending despite INTEN=1)
 *   [MEGASOC-DTMR-004] coverage bin: timer1ris_zero_at_reset
 * =========================================================================== */
static int test_b_t1ris_zero(void)
{
    uint32_t ris = rd32(DUALTIMER_BASE + DTMR_T1RIS);

#ifdef TEST_VERBOSITY_HIGH
    printf("[MEGASOC-DTMR-004] subtest-B: TIMER1RIS=0x%08x (expect 0x0)\n",
           (unsigned)ris);
#endif

    if (ris != 0u) {
        printf("[MEGASOC-DTMR-004] FAIL subtest-B timer1ris_zero_at_reset: "
               "expected 0x0 got 0x%08x (spurious)\n",
               (unsigned)ris);
        return 1;
    }
    printf("[MEGASOC-DTMR-004] PASS subtest-B: TIMER1RIS=0x0 "
           "(no spurious interrupt; ENABLE=0 halts counter)\n");
    printf("DTMRCOV:RESET:ris_zero_at_reset:TIMER1\n");
    return 0;
}

/* ===========================================================================
 * Sub-test C: GIC SPI 73 (TIMINT1) NOT pending at reset
 * spec §5 interrupt map row 73; §5.10 property 4
 *   [MEGASOC-DTMR-004] coverage bin: spi73_not_pending_at_reset
 * GICD_ISPENDRn is readable without GICD_CTLR=1.
 * =========================================================================== */
static int test_c_spi73_not_pending(void)
{
    uint32_t pending = gicd_spi_pending(TIMINT1_SPI);

#ifdef TEST_VERBOSITY_HIGH
    printf("[MEGASOC-DTMR-004] subtest-C: GIC SPI 73 pending=%u (expect 0)\n",
           (unsigned)pending);
#endif

    if (pending != 0u) {
        printf("[MEGASOC-DTMR-004] FAIL subtest-C spi73_not_pending_at_reset: "
               "GIC SPI 73 pending at reset (spurious)\n");
        return 1;
    }
    printf("[MEGASOC-DTMR-004] PASS subtest-C: GIC SPI 73 (TIMINT1) "
           "NOT pending at reset\n");
    printf("DTMRCOV:RESET:spi_not_pending_at_reset:TIMER1\n");
    return 0;
}

/* ===========================================================================
 * Sub-test D: TIMER2CONTROL reset value = 0x20 (symmetric to sub-test A)
 *   [MEGASOC-DTMR-004] coverage bin: timer2control_reset_0x20
 * =========================================================================== */
static int test_d_t2ctrl_reset(void)
{
    uint32_t ctrl = rd32(DUALTIMER_BASE + DTMR_T2CONTROL);

#ifdef TEST_VERBOSITY_HIGH
    printf("[MEGASOC-DTMR-004] subtest-D: TIMER2CONTROL=0x%02x (expect 0x20)\n",
           (unsigned)ctrl);
#endif

    if (ctrl != DTMR_CTRL_RESET) {
        printf("[MEGASOC-DTMR-004] FAIL subtest-D timer2control_reset_0x20: "
               "expected 0x%02x got 0x%02x\n",
               (unsigned)DTMR_CTRL_RESET, (unsigned)ctrl);
        return 1;
    }
    printf("[MEGASOC-DTMR-004] PASS subtest-D: TIMER2CONTROL=0x20 "
           "(INTEN=1 ENABLE=0) confirmed\n");
    printf("DTMRCOV:RESET:control_reset_0x20:TIMER2\n");
    return 0;
}

/* ===========================================================================
 * Sub-test E: TIMER2RIS = 0 at reset (symmetric to sub-test B)
 *   [MEGASOC-DTMR-004] coverage bin: timer2ris_zero_at_reset
 * =========================================================================== */
static int test_e_t2ris_zero(void)
{
    uint32_t ris = rd32(DUALTIMER_BASE + DTMR_T2RIS);

#ifdef TEST_VERBOSITY_HIGH
    printf("[MEGASOC-DTMR-004] subtest-E: TIMER2RIS=0x%08x (expect 0x0)\n",
           (unsigned)ris);
#endif

    if (ris != 0u) {
        printf("[MEGASOC-DTMR-004] FAIL subtest-E timer2ris_zero_at_reset: "
               "expected 0x0 got 0x%08x (spurious)\n",
               (unsigned)ris);
        return 1;
    }
    printf("[MEGASOC-DTMR-004] PASS subtest-E: TIMER2RIS=0x0 "
           "(no spurious interrupt; ENABLE=0 halts counter)\n");
    printf("DTMRCOV:RESET:ris_zero_at_reset:TIMER2\n");
    return 0;
}

/* ===========================================================================
 * Sub-test F: GIC SPI 74 (TIMINT2) NOT pending at reset
 * (symmetric to sub-test C)
 *   [MEGASOC-DTMR-004] coverage bin: spi74_not_pending_at_reset
 * =========================================================================== */
static int test_f_spi74_not_pending(void)
{
    uint32_t pending = gicd_spi_pending(TIMINT2_SPI);

#ifdef TEST_VERBOSITY_HIGH
    printf("[MEGASOC-DTMR-004] subtest-F: GIC SPI 74 pending=%u (expect 0)\n",
           (unsigned)pending);
#endif

    if (pending != 0u) {
        printf("[MEGASOC-DTMR-004] FAIL subtest-F spi74_not_pending_at_reset: "
               "GIC SPI 74 pending at reset (spurious)\n");
        return 1;
    }
    printf("[MEGASOC-DTMR-004] PASS subtest-F: GIC SPI 74 (TIMINT2) "
           "NOT pending at reset\n");
    printf("DTMRCOV:RESET:spi_not_pending_at_reset:TIMER2\n");
    return 0;
}

/* ---- Main ----------------------------------------------------------------- */
int main(void)
{
    int errors = 0;
    UartStdOutInit();
    printf("MegaSoC Dual Timer INTEN=1-at-reset / spurious-interrupt safety test "
           "[MEGASOC-DTMR-004]\n");
    printf("spec_ref: megasoc_spec.md §5.10 property 4 "
           "(CONTROL=0x20, RIS=0, SPI 73/74 not pending at reset)\n");
    printf("NOTE: TIMER1/2CONTROL reset-value sub-tests (A, D) are definitive\n"
           "  only when run before any other software writes those registers.\n"
           "  TIMER1/2RIS=0 (B, E) and SPI-not-pending (C, F) remain valid as\n"
           "  long as ENABLE=0 in TIMER1/2CONTROL.\n");

    /* Sub-tests A-C: Timer 1 */
    errors += test_a_t1ctrl_reset();
    errors += test_b_t1ris_zero();
    errors += test_c_spi73_not_pending();

    /* Sub-tests D-F: Timer 2 (symmetric) */
    errors += test_d_t2ctrl_reset();
    errors += test_e_t2ris_zero();
    errors += test_f_spi74_not_pending();

    printf("Total number of dual timer reset/spurious-safety errors: %d\n", errors);
    if (errors == 0) {
        printf("TEST PASSED\n");
        TEST_PASS();
    } else {
        printf("TEST FAILED\n");
        TEST_FAIL();
    }
    while (1) { }
}
