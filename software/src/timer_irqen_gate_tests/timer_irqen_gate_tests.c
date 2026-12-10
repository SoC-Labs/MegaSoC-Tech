/*=============================================================================
 * timer_irqen_gate_tests.c — MegaSoC CMSDK Timer0/Timer1 CTRL.IRQEN=0
 *                             gates INTSTATUS (no-separate-RIS design)
 *                             integration test
 *                             (tc_timer_irqen_gate)
 *
 * Written from verif/spec/megasoc_spec.md §5.4 (INTSTATUS design note) and
 * verif/spec/megasoc_interface_contract.yaml
 * timer_programmers_model.control_response_properties.irqen_gates_intstatus
 * ONLY.  Black-box SoC integration check: register-visible cause/effect
 * demonstrating that CMSDK Timer INTSTATUS[0] is gated by CTRL.IRQEN — the
 * ONLY interrupt-status register, with NO separate raw-status register
 * (unlike the SP805 Watchdog's WDOGRIS, §5.3).  TIMER0/TIMER1 internal
 * countdown counter implementation is out of scope (§8 out_of_scope).
 *
 * Targeted vplan item:
 *   MEGASOC-TIMER-003  timer_irqen_gates_intstatus_no_raw_ris
 *     With CTRL.EN=1 and CTRL.IRQEN=0 and a short RELOAD, after the counter
 *     underflows and reloads (confirmed by observing VALUE decrease to ≤
 *     threshold), INTSTATUS[0] must remain 0.  GIC400 SPI 71 (TIMER0) /
 *     SPI 72 (TIMER1) must not become pending.
 *     Coverage bins: intstatus_stays_0_with_irqen0, spi_not_pending_with_irqen0
 *     Exercised independently on TIMER0 and TIMER1.
 *     Complements MEGASOC-TIMER-002 (the IRQEN=1 path, where INTSTATUS MUST
 *     assert).
 *
 * Expiry confirmation method: poll VALUE in a loop until it drops to
 * NEAR_ZERO_THRESHOLD (≤ 2), confirming the countdown ran to near-zero.
 * A fixed additional wait ensures reload completed.  Then INTSTATUS is read
 * and GIC pending state is sampled.
 *
 * This is a POLLING-based register test: no IRQ vector table, PSTATE.I not
 * unmasked.  GIC state saved and restored via the same pattern as
 * timer_intclear_intstatus_tests.c / wdog_ris_mis_intclr_tests.c.
 *
 * NOTE: No CMSDK_TIMER1 macro in CMSDK.h (suspected issue S11, §10).
 *   TIMER1 accessed via (CMSDK_TIMER_TypeDef*)TIMER1_BASE.
 *
 * 2026-11-23 (test-agent, Timer 8-path close-out Phase 4): the expiry is now
 * proven by an observed reload (a VALUE read larger than the previous one,
 * RELOAD=VALUE=0x400) instead of VALUE<=2 + a blind settle; markers
 * TIMERCOV:IRQEN_GATE:{intstatus_stays_0_with_irqen0,spi_not_pending_with_irqen0}
 * :<TIMER0|TIMER1> printed after each check passed. Backup *.c.bak_20261123.
 *
 * Config knobs:
 *   TEST_VERBOSITY=1   verbose per-access prints (-DTEST_VERBOSITY_HIGH)
 *============================================================================*/

#include "uart_stdout.h"
#include "system.h"
#include "sys_memory_map.h"
#include <stdio.h>
#include <stdint.h>
#include "CMSDK.h"

/* -- TIMER1 access (S11 workaround) --------------------------------------- */
#define CMSDK_TIMER1  ((CMSDK_TIMER_TypeDef *)TIMER1_BASE)

/* -- Reload for IRQEN=0 test: small enough to expire quickly in sim -------- */
/* 2026-11-23: was 50 SYS_CLK; 0x400 is several APB reads long, so a reload
 * (VALUE larger than the previous read) is observed by polling. */
#define IRQEN0_RELOAD       0x400u

/* After observing VALUE reach NEAR_ZERO, wait this many more iterations
 * (> IRQEN0_RELOAD cycles) so the reload definitely completed. */
#define POST_ZERO_SETTLE    100u

/* Poll timeout for the VALUE-near-zero confirmation loop */
#define NEAR_ZERO_THRESHOLD  2u
#define POLL_TIMEOUT         1000000u

/* -- GIC addresses and offsets (spec §5.1) --------------------------------- */
#define GICD_BASE  0x01101000UL
#define GICC_BASE  0x01102000UL

#define GICD_CTLR_OFF      0x000UL
#define GICD_ISENABLER_OFF 0x100UL
#define GICD_ICENABLER_OFF 0x180UL
#define GICD_ISPENDR_OFF   0x200UL
#define GICD_ICPENDR_OFF   0x280UL
#define GICC_CTLR_OFF      0x00UL
#define GICC_PMR_OFF       0x04UL

/* -- SPI IDs (spec §5 interrupt map) --------------------------------------- */
#define TIMER0_SPI_ID  71U
#define TIMER1_SPI_ID  72U

/*---------------------------------------------------------------------------
 * Raw memory accessors (AArch64 inline asm)
 *--------------------------------------------------------------------------*/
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

/*---------------------------------------------------------------------------
 * 1-bit-per-IRQ banked register helpers
 *--------------------------------------------------------------------------*/
static inline unsigned long gicd_1bpi_addr(unsigned long reg_off,
                                           unsigned int id)
{ return GICD_BASE + reg_off + ((unsigned long)(id / 32U) * 4UL); }

static inline unsigned int gicd_1bpi_bit(unsigned int id)
{ return id % 32U; }

static inline uint32_t gicd_read_bit(unsigned long reg_off, unsigned int id)
{ return (rd32(gicd_1bpi_addr(reg_off, id)) >> gicd_1bpi_bit(id)) & 0x1UL; }

static inline void gicd_set_bit(unsigned long reg_off, unsigned int id)
{ wr32(gicd_1bpi_addr(reg_off, id), 1UL << gicd_1bpi_bit(id)); }

/*---------------------------------------------------------------------------
 * GIC context save / restore
 *--------------------------------------------------------------------------*/
static uint32_t saved_gicd_ctlr;
static uint32_t saved_gicc_ctlr;
static uint32_t saved_gicc_pmr;
static uint32_t saved_spi_enable;
static unsigned int saved_spi_id;

static void gic_setup(unsigned int spi_id)
{
    saved_spi_id       = spi_id;
    saved_gicd_ctlr    = rd32(GICD_BASE + GICD_CTLR_OFF);
    saved_gicc_ctlr    = rd32(GICC_BASE + GICC_CTLR_OFF);
    saved_gicc_pmr     = rd32(GICC_BASE + GICC_PMR_OFF);
    saved_spi_enable   = gicd_read_bit(GICD_ISENABLER_OFF, spi_id);

    wr32(GICD_BASE + GICD_CTLR_OFF, 0x1UL);
    gicd_set_bit(GICD_ISENABLER_OFF, spi_id);
    wr32(GICC_BASE + GICC_PMR_OFF,   0xFFUL);
    wr32(GICC_BASE + GICC_CTLR_OFF,  0x1UL);

#ifdef TEST_VERBOSITY_HIGH
    printf("[MEGASOC-TIMER-003] gic_setup: SPI%u enabled GICD_CTLR=1 "
           "GICC_PMR=0xFF GICC_CTLR=1\n", spi_id);
#endif
}

static void gic_restore(void)
{
    unsigned int spi_id = saved_spi_id;
    gicd_set_bit(GICD_ICPENDR_OFF,   spi_id);
    gicd_set_bit(GICD_ICENABLER_OFF, spi_id);

    if (saved_spi_enable)
        gicd_set_bit(GICD_ISENABLER_OFF, spi_id);

    wr32(GICC_BASE + GICC_PMR_OFF,   saved_gicc_pmr);
    wr32(GICC_BASE + GICC_CTLR_OFF,  saved_gicc_ctlr);
    wr32(GICD_BASE + GICD_CTLR_OFF,  saved_gicd_ctlr);
}

/*---------------------------------------------------------------------------
 * Timer safe-stop
 *--------------------------------------------------------------------------*/
static inline void timer_safe_stop(CMSDK_TIMER_TypeDef *tmr)
{
    tmr->CTRL     = 0u;
    tmr->INTCLEAR = CMSDK_TIMER_INTCLEAR_Msk;
}

/*---------------------------------------------------------------------------
 * Core sub-test: IRQEN=0 → INTSTATUS stays 0 after expiry
 *
 * Method:
 *  1. Set RELOAD=SMALL, EN=1, IRQEN=0 (interrupt enable gated OFF)
 *  2. Poll VALUE until ≤ NEAR_ZERO_THRESHOLD (confirms countdown ran)
 *  3. Wait POST_ZERO_SETTLE more iterations (allow reload to complete)
 *  4. Check INTSTATUS[0] = 0  [intstatus_stays_0_with_irqen0]
 *  5. Check GIC SPI not pending [spi_not_pending_with_irqen0]
 *
 * Spec §5.4 (INTSTATUS note):
 *   "INTSTATUS[0]=0 when IRQEN=0 even after a counter expiry."
 *   "No separate RIS/MIS as in SP805 Watchdog §5.3."
 *--------------------------------------------------------------------------*/
static int test_irqen0_intstatus_stays_zero(const char *tname,
                                             CMSDK_TIMER_TypeDef *tmr,
                                             unsigned int spi_id)
{
    int errors = 0;
    uint32_t v;
    volatile uint32_t i;
    uint32_t timeout;
    int saw_near_zero = 0;
    uint32_t intstatus;
    uint32_t spi_pend;

    printf("[MEGASOC-TIMER-003] %s: IRQEN=0 gate test (SPI %u)\n",
           tname, spi_id);

    /* --- Step 1: configure IRQEN=0, EN=1 (2026-11-23: VALUE seeded) ----- */
    timer_safe_stop(tmr);
    tmr->RELOAD = IRQEN0_RELOAD;
    tmr->VALUE  = IRQEN0_RELOAD;      /* RELOAD write is deferred (A14(d)) */
    /* EN=1 only -- IRQEN bit is NOT set */
    tmr->CTRL   = CMSDK_TIMER_CTRL_EN_Msk;

    /* --- Step 2 (2026-11-23): observe an underflow + reload directly: a
     * VALUE read larger than the previous one can only follow a reload from
     * RELOAD (vplan cover: "sampled only after an underflow has been observed
     * (VALUE reload seen)"). Replaces the old VALUE<=2 + blind settle. ----- */
    v = tmr->VALUE;
    timeout = POLL_TIMEOUT;
    while (--timeout != 0u) {
        uint32_t cur = tmr->VALUE;
        if (cur > v) {
            saw_near_zero = 1;        /* reload seen */
            v = cur;
            break;
        }
        v = cur;
    }

    if (!saw_near_zero) {
        printf("[MEGASOC-TIMER-003] %s FAIL: no VALUE reload seen "
               "(RELOAD=%u EN=1 IRQEN=0)\n", tname, IRQEN0_RELOAD);
        timer_safe_stop(tmr);
        return 1;
    }

#ifdef TEST_VERBOSITY_HIGH
    printf("[MEGASOC-TIMER-003] %s: reload seen (VALUE=%u)\n", tname, (unsigned)v);
#endif

    /* --- Step 3: a second period for margin ------------------------------- */
    for (i = 0u; i < POST_ZERO_SETTLE; i++) { }

    /* --- Check 1: INTSTATUS[0]=0 [intstatus_stays_0_with_irqen0] --------- */
    intstatus = tmr->INTSTATUS;
    if ((intstatus & CMSDK_TIMER_INTSTATUS_Msk) != 0u) {
        printf("[MEGASOC-TIMER-003] %s FAIL intstatus_stays_0_with_irqen0: "
               "INTSTATUS=0x%08x with IRQEN=0 after expiry, expected [0]=0\n",
               tname, (unsigned)intstatus);
        errors++;
    } else {
        printf("[MEGASOC-TIMER-003] %s OK intstatus_stays_0_with_irqen0: "
               "INTSTATUS[0]=0 with IRQEN=0 after expiry\n", tname);
        printf("TIMERCOV:IRQEN_GATE:intstatus_stays_0_with_irqen0:%s\n", tname);
    }

    /* --- Check 2: GIC SPI not pending [spi_not_pending_with_irqen0] ------ */
    /* INTSTATUS=0 (because IRQEN=0 gated it) → SPI level low → GIC not pend */
    spi_pend = gicd_read_bit(GICD_ISPENDR_OFF, spi_id);
    if (spi_pend != 0u) {
        printf("[MEGASOC-TIMER-003] %s FAIL spi_not_pending_with_irqen0: "
               "GIC SPI %u pending with IRQEN=0\n", tname, spi_id);
        errors++;
    } else {
        printf("[MEGASOC-TIMER-003] %s OK spi_not_pending_with_irqen0: "
               "GIC SPI %u not pending with IRQEN=0\n", tname, spi_id);
        printf("TIMERCOV:IRQEN_GATE:spi_not_pending_with_irqen0:%s\n", tname);
    }

    timer_safe_stop(tmr);
    return errors;
}

/*---------------------------------------------------------------------------
 * Main
 *--------------------------------------------------------------------------*/
int main(void)
{
    int errors = 0;

    UartStdOutInit();
    printf("MegaSoC TIMER IRQEN=0 gates INTSTATUS (no-separate-RIS) test "
           "[MEGASOC-TIMER-003]\n");
    printf("spec_ref: megasoc_spec.md s5.4 INTSTATUS note "
           "(no separate RIS/MIS)\n");

    /* --- TIMER0 / SPI 71 ------------------------------------------------- */
    printf("\n--- TIMER0 (SPI 71) ---\n");
    gic_setup(TIMER0_SPI_ID);
    errors += test_irqen0_intstatus_stays_zero("TIMER0", CMSDK_TIMER0,
                                               TIMER0_SPI_ID);
    gic_restore();

    /* --- TIMER1 / SPI 72 ------------------------------------------------- */
    printf("\n--- TIMER1 (SPI 72) ---\n");
    gic_setup(TIMER1_SPI_ID);
    errors += test_irqen0_intstatus_stays_zero("TIMER1", CMSDK_TIMER1,
                                               TIMER1_SPI_ID);
    gic_restore();

    /* --- Result ----------------------------------------------------------- */
    printf("\nTotal errors: %d\n", errors);
    if (errors == 0) {
        printf("TEST PASSED\n");
        TEST_PASS();
    } else {
        printf("TEST FAILED\n");
        TEST_FAIL();
    }

    while (1) { }
}
