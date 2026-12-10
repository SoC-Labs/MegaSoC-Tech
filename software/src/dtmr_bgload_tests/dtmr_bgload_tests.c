/*=============================================================================
 * dtmr_bgload_tests.c -- MegaSoC CMSDK Dual Timer BGLOAD deferred-reload test
 *                        (tc_dual_timer_bgload)
 *
 * Targeted vplan item:
 *   MEGASOC-DTMR-003  dual_timer_bgload_deferred_reload
 *
 * spec_ref: megasoc_spec.md §5.10 property 3 (TIMER1/2BGLOAD deferred-reload)
 *   "In periodic mode: write TIMER1BGLOAD=N2 mid-count (without touching
 *    TIMER1LOAD). TIMER1VALUE must NOT immediately become N2 (BGLOAD deferred,
 *    current count cycle continues from its current position). After the NEXT
 *    expiry, TIMER1VALUE must reload from N2 (not original N1). Symmetric
 *    test for Timer 2 (TIMER2BGLOAD offset 0x038). Use periodic mode (MODE=1)
 *    per A22."
 * interface_contract:
 *   dual_timer_programmers_model.control_response_properties.
 *   bgload_deferred_reload
 *
 * Sub-test sequence per timer:
 *   1. LOAD=N1, CTRL=0xE2 (ENABLE|MODE|INTEN|SIZE, 32-bit periodic with INT)
 *   2. Poll TIMER1MIS=1 (first expiry). After reload, VALUE reloads to N1.
 *   3. Clear first interrupt (TIMER1INTCLR). Timer resumes from N1.
 *   4. Write TIMER1BGLOAD=N2 immediately (mid-count, near start of new cycle).
 *   5. Read TIMER1VALUE immediately: v_mid. Check v_mid > N2
 *      (bin: current_count_unaffected_by_bgload -- VALUE kept counting from N1,
 *       not jumped to N2).
 *   6. Poll TIMER1MIS=1 (second expiry). After this expiry, VALUE reloads from
 *      BGLOAD=N2 (not from original LOAD=N1).
 *   7. Read VALUE twice: v_after1, v_after2. Check v_after1 <= N2 and v_after2 <= N2
 *      (bin: next_reload_uses_bgload_value -- reload came from N2, not N1).
 *   8. Safe-stop, clear interrupt.
 *
 * N1 >> N2 so that after writing BGLOAD=N2 mid-count (near the start of the
 * N1 countdown), v_mid is comfortably above N2, making the deferred-vs-immediate
 * distinction unambiguous.
 *
 * 2026-11-23 (test-agent, Dual-Timer 8-path close-out Phase 4): new check
 * load_reads_bgload_value (LOAD and BGLOAD both read N2 right after the BGLOAD
 * write, spec 5.10.1 T6) and markers DTMRCOV:BGLOAD:{current_count_unaffected_
 * by_bgload,load_reads_bgload_value,next_reload_uses_bgload_value}:<TIMER1|
 * TIMER2>, each after its own check passed. Backup: *.c.bak_20261123.
 *
 * No pad dependency; GIC required only for INTEN=1 to detect expiry via MIS.
 * GIC is polling-only (no PSTATE.I unmask, no vector table).
 *
 * Sweep knobs:
 *   TEST_VERBOSITY=1  verbose per-access prints (-DTEST_VERBOSITY_HIGH)
 *============================================================================*/

#include "uart_stdout.h"
#include "system.h"
#include "sys_memory_map.h"
#include <stdio.h>
#include <stdint.h>

/* ---- Dual Timer register offsets (spec §5.10) ---- */
#define DTMR_T1LOAD     0x000UL
#define DTMR_T1VALUE    0x004UL
#define DTMR_T1CONTROL  0x008UL
#define DTMR_T1INTCLR   0x00CUL
#define DTMR_T1RIS      0x010UL
#define DTMR_T1MIS      0x014UL
#define DTMR_T1BGLOAD   0x018UL
#define DTMR_T2LOAD     0x020UL
#define DTMR_T2VALUE    0x024UL
#define DTMR_T2CONTROL  0x028UL
#define DTMR_T2INTCLR   0x02CUL
#define DTMR_T2RIS      0x030UL
#define DTMR_T2MIS      0x034UL
#define DTMR_T2BGLOAD   0x038UL

/* TIMERCONTROL bits */
#define DTMR_CTRL_ENABLE  (1u << 7)
#define DTMR_CTRL_MODE    (1u << 6)
#define DTMR_CTRL_INTEN   (1u << 5)
#define DTMR_CTRL_SIZE    (1u << 1)
#define DTMR_CTRL_RESET   0x20u
/* 0xE2 = ENABLE|MODE|INTEN|SIZE -- periodic 32-bit with interrupt */
#define DTMR_CTRL_RUN_WITH_INT \
    (DTMR_CTRL_ENABLE | DTMR_CTRL_MODE | DTMR_CTRL_INTEN | DTMR_CTRL_SIZE)

_Static_assert(DTMR_CTRL_RUN_WITH_INT == 0xE2u, "DTMR_CTRL_RUN_WITH_INT must be 0xE2");

/*
 * Timer 1 load values:
 *   N1 = initial TIMER1LOAD (large: reload cycle has many counts before next expiry)
 *   N2 = TIMER1BGLOAD value (small, << N1: easily distinguishable in VALUE readback)
 * Timer 2 uses a different pair to be independent of Timer 1.
 *
 * At 100 MHz (PRESCALE=00=÷1):
 *   N1_T1=0x3000 → 12288 cycles → ~123 µs per expiry
 *   N2_T1=0x300  →   768 cycles
 *   N1_T2=0x2800 → 10240 cycles → ~102 µs per expiry
 *   N2_T2=0x280  →   640 cycles
 */
#define N1_T1     0x3000u
#define N2_T1     0x300u
#define N1_T2     0x2800u
#define N2_T2     0x280u

#define POLL_TIMEOUT      500000u
#define GIC_POLL_TIMEOUT  200u

/* ---- GIC base addresses ---- */
#define GICD_BASE           0x01101000UL
#define GICC_BASE           0x01102000UL
#define GICD_CTLR_OFF       0x000UL
#define GICD_ISENABLER_OFF  0x100UL
#define GICD_ICENABLER_OFF  0x180UL
#define GICD_ISPENDR_OFF    0x200UL
#define GICD_ICPENDR_OFF    0x280UL
#define GICC_CTLR_OFF       0x000UL
#define GICC_PMR_OFF        0x004UL

#define TIMINT1_SPI  73U
#define TIMINT2_SPI  74U
#define TIMINT_COMB  75U

/* ---- Raw memory accessors with DSB ---- */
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

/* ---- GIC helpers ---- */
static inline unsigned long gicd_1bpi_addr(unsigned long reg_off, unsigned int id)
{ return GICD_BASE + reg_off + ((unsigned long)(id / 32U) * 4UL); }
static inline uint32_t gicd_read_bit(unsigned long reg_off, unsigned int id)
{ return (rd32(gicd_1bpi_addr(reg_off, id)) >> (id % 32U)) & 0x1u; }
static inline void gicd_set_bit(unsigned long reg_off, unsigned int id)
{ wr32(gicd_1bpi_addr(reg_off, id), 1UL << (id % 32U)); }

/* ---- GIC context save/restore ---- */
static uint32_t saved_gicd_ctlr, saved_gicc_ctlr, saved_gicc_pmr;
static uint32_t saved_spi73_en, saved_spi74_en, saved_spi75_en;

static void gic_setup(void)
{
    saved_gicd_ctlr = rd32(GICD_BASE + GICD_CTLR_OFF);
    saved_gicc_ctlr = rd32(GICC_BASE + GICC_CTLR_OFF);
    saved_gicc_pmr  = rd32(GICC_BASE + GICC_PMR_OFF);
    saved_spi73_en  = gicd_read_bit(GICD_ISENABLER_OFF, TIMINT1_SPI);
    saved_spi74_en  = gicd_read_bit(GICD_ISENABLER_OFF, TIMINT2_SPI);
    saved_spi75_en  = gicd_read_bit(GICD_ISENABLER_OFF, TIMINT_COMB);

    wr32(GICD_BASE + GICD_CTLR_OFF, 0x1u);
    gicd_set_bit(GICD_ISENABLER_OFF, TIMINT1_SPI);
    gicd_set_bit(GICD_ISENABLER_OFF, TIMINT2_SPI);
    gicd_set_bit(GICD_ISENABLER_OFF, TIMINT_COMB);
    wr32(GICC_BASE + GICC_PMR_OFF,   0xFFu);
    wr32(GICC_BASE + GICC_CTLR_OFF,  0x1u);
}

static void gic_restore(void)
{
    gicd_set_bit(GICD_ICPENDR_OFF,   TIMINT1_SPI);
    gicd_set_bit(GICD_ICPENDR_OFF,   TIMINT2_SPI);
    gicd_set_bit(GICD_ICPENDR_OFF,   TIMINT_COMB);
    gicd_set_bit(GICD_ICENABLER_OFF, TIMINT1_SPI);
    gicd_set_bit(GICD_ICENABLER_OFF, TIMINT2_SPI);
    gicd_set_bit(GICD_ICENABLER_OFF, TIMINT_COMB);
    if (saved_spi73_en) gicd_set_bit(GICD_ISENABLER_OFF, TIMINT1_SPI);
    if (saved_spi74_en) gicd_set_bit(GICD_ISENABLER_OFF, TIMINT2_SPI);
    if (saved_spi75_en) gicd_set_bit(GICD_ISENABLER_OFF, TIMINT_COMB);
    wr32(GICC_BASE + GICC_PMR_OFF,   saved_gicc_pmr);
    wr32(GICC_BASE + GICC_CTLR_OFF,  saved_gicc_ctlr);
    wr32(GICD_BASE + GICD_CTLR_OFF,  saved_gicd_ctlr);
}

/* ---- Dual Timer context ---- */
static uint32_t saved_t1ctrl, saved_t2ctrl;

static void dtmr_ctx_save(void)
{
    saved_t1ctrl = rd32(DUALTIMER_BASE + DTMR_T1CONTROL);
    saved_t2ctrl = rd32(DUALTIMER_BASE + DTMR_T2CONTROL);
}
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
static void dtmr_ctx_restore(void)
{
    dtmr_safe_stop_t1();
    dtmr_safe_stop_t2();
    wr32(DUALTIMER_BASE + DTMR_T1LOAD,    0u);
    wr32(DUALTIMER_BASE + DTMR_T2LOAD,    0u);
    wr32(DUALTIMER_BASE + DTMR_T1BGLOAD,  0u);
    wr32(DUALTIMER_BASE + DTMR_T2BGLOAD,  0u);
    wr32(DUALTIMER_BASE + DTMR_T1CONTROL, saved_t1ctrl);
    wr32(DUALTIMER_BASE + DTMR_T2CONTROL, saved_t2ctrl);
}

/* ===========================================================================
 * test_bgload_timer(): BGLOAD deferred-reload sequence for one timer.
 *
 * Parameters:
 *   label     : "Timer 1" or "Timer 2" (for printf)
 *   vplan_id  : "[MEGASOC-DTMR-003]" (in every failure message)
 *   load_base : base offset for TIMER1LOAD / TIMER2LOAD (DTMR_T1LOAD or T2LOAD)
 *   mis_spi   : GIC SPI for this timer's TIMINT signal (73 or 74)
 *   n1        : initial LOAD value (large)
 *   n2        : BGLOAD value (small, << n1)
 *
 * Returns error count.
 * =========================================================================== */
static int test_bgload_timer(const char *label,
                             const char *inst,         /* "TIMER1"/"TIMER2" marker tag */
                             unsigned long load_off,   /* TIMER?LOAD offset  */
                             unsigned long value_off,  /* TIMER?VALUE offset */
                             unsigned long ctrl_off,   /* TIMER?CONTROL off  */
                             unsigned long intclr_off, /* TIMER?INTCLR off   */
                             unsigned long ris_off,    /* TIMER?RIS offset   */
                             unsigned long mis_off,    /* TIMER?MIS offset   */
                             unsigned long bgload_off, /* TIMER?BGLOAD off   */
                             unsigned int  mis_spi,
                             uint32_t n1,
                             uint32_t n2)
{
    int errors = 0;
    uint32_t timeout, v_mid, v_after1, v_after2, ld_rd, bg_rd;
    int err_mid, err_rd;
    unsigned long base = DUALTIMER_BASE;

    printf("[MEGASOC-DTMR-003] %s BGLOAD deferred-reload "
           "(N1=0x%x N2=0x%x)\n", label, (unsigned)n1, (unsigned)n2);

    /* --- Setup: LOAD=N1, CTRL=0xE2 (periodic 32-bit with INTEN=1) --- */
    wr32(base + ctrl_off,   DTMR_CTRL_RESET);   /* safe-stop first */
    wr32(base + intclr_off, 1u);
    wr32(base + load_off,   n1);
    wr32(base + ctrl_off,   DTMR_CTRL_RUN_WITH_INT); /* 0xE2 */

    /* --- Wait for first expiry (TIMER?MIS=1) --- */
    timeout = POLL_TIMEOUT;
    while ((rd32(base + mis_off) & 0x1u) == 0u && --timeout) { }
    if (timeout == 0u) {
        printf("[MEGASOC-DTMR-003] FAIL %s: timeout waiting for first expiry "
               "(MIS poll, LOAD=0x%x CTRL=0xE2)\n", label, (unsigned)n1);
        wr32(base + ctrl_off, DTMR_CTRL_RESET);
        return 1;
    }

#ifdef TEST_VERBOSITY_HIGH
    printf("[MEGASOC-DTMR-003] %s first expiry: MIS=1, VALUE=0x%08x\n",
           label, (unsigned)rd32(base + value_off));
#endif

    /* --- Halt timer and clear first interrupt before writing BGLOAD ---
     * Halt first (ENABLE=0) so the timer doesn't race to a second expiry
     * before we can write BGLOAD and sample VALUE.
     * Note: BGLOAD write takes effect at the NEXT enable-period expiry, so
     * halting and re-enabling below is equivalent to mid-count write
     * per spec §5.10 property 3. */
    wr32(base + ctrl_off, DTMR_CTRL_MODE | DTMR_CTRL_INTEN | DTMR_CTRL_SIZE); /* halt */
    wr32(base + intclr_off, 1u);  /* clear first interrupt */

    /* Re-enable timer so it reloads from N1 and starts the second cycle */
    wr32(base + ctrl_off, DTMR_CTRL_RUN_WITH_INT); /* 0xE2: re-enable */

    /* --- Write BGLOAD=N2 (mid-count, shortly after reload to N1) --- */
    wr32(base + bgload_off, n2);

    /* --- Read VALUE immediately: must NOT be N2 (deferred, not immediate) ---
     * The timer has just reloaded from N1 and only a few APB cycles have
     * elapsed since re-enable. VALUE should be close to N1.
     * Check: v_mid > N2 (still counting from N1 direction, far above N2). */
    v_mid = rd32(base + value_off);
    /* 2026-11-23 (load_reads_bgload_value, spec 5.10.1 T6): a BGLOAD write
     * also overwrites LOAD; LOAD and BGLOAD both read N2. Read after v_mid so
     * the deferred-reload sample stays immediate. */
    ld_rd = rd32(base + load_off);
    bg_rd = rd32(base + bgload_off);

#ifdef TEST_VERBOSITY_HIGH
    printf("[MEGASOC-DTMR-003] %s after BGLOAD=N2 write: VALUE=0x%08x "
           "(N1=0x%x N2=0x%x; expect v_mid > N2)\n",
           label, (unsigned)v_mid, (unsigned)n1, (unsigned)n2);
#endif

    /* bin: current_count_unaffected_by_bgload */
    if (v_mid <= n2) {
        printf("[MEGASOC-DTMR-003] FAIL %s: VALUE=0x%08x <= N2=0x%x right after "
               "the BGLOAD write (N1=0x%x)\n",
               label, (unsigned)v_mid, (unsigned)n2, (unsigned)n1);
        errors++;
    }
    /* Also check VALUE <= N1 (confirm it started counting from N1, not wrapped) */
    if (v_mid > n1) {
        printf("[MEGASOC-DTMR-003] FAIL %s: VALUE=0x%08x > N1=0x%x after "
               "the second enable\n",
               label, (unsigned)v_mid, (unsigned)n1);
        errors++;
    }

    err_mid = errors;
    err_rd = 0;
    if (ld_rd != n2 || bg_rd != n2) {
        printf("[MEGASOC-DTMR-003] FAIL %s: after BGLOAD=0x%x LOAD=0x%08x BGLOAD=0x%08x\n",
               label, (unsigned)n2, (unsigned)ld_rd, (unsigned)bg_rd);
        err_rd = 1;
        errors++;
    }

    /* --- Wait for second expiry (TIMER?MIS=1 again) ---
     * After this expiry the reload should come from BGLOAD=N2, not LOAD=N1. */
    timeout = POLL_TIMEOUT;
    while ((rd32(base + mis_off) & 0x1u) == 0u && --timeout) { }
    if (timeout == 0u) {
        printf("[MEGASOC-DTMR-003] FAIL %s: timeout waiting for second expiry "
               "(MIS poll, BGLOAD=0x%x expected reload)\n",
               label, (unsigned)n2);
        wr32(base + ctrl_off, DTMR_CTRL_RESET);
        return errors + 1;
    }

    /* Halt before reading to avoid race with third expiry (N2 is small) */
    wr32(base + ctrl_off, DTMR_CTRL_MODE | DTMR_CTRL_INTEN | DTMR_CTRL_SIZE);
    wr32(base + intclr_off, 1u);

    v_after1 = rd32(base + value_off);
    v_after2 = rd32(base + value_off);

#ifdef TEST_VERBOSITY_HIGH
    printf("[MEGASOC-DTMR-003] %s second expiry: VALUE=0x%08x 0x%08x "
           "(expect both <= N2=0x%x; BGLOAD reload)\n",
           label, (unsigned)v_after1, (unsigned)v_after2, (unsigned)n2);
#endif

    /* bin: next_reload_uses_bgload_value
     * Both reads must be <= N2 (timer reloaded from BGLOAD=N2, not N1).
     * Timer is now halted so v_after1 == v_after2; either way both <= N2. */
    if (v_after1 > n2) {
        printf("[MEGASOC-DTMR-003] FAIL %s: VALUE=0x%08x after 2nd expiry > "
               "N2=0x%x (N1=0x%x reload?)\n",
               label, (unsigned)v_after1, (unsigned)n2, (unsigned)n1);
        errors++;
    }
    if (v_after2 > n2) {
        printf("[MEGASOC-DTMR-003] FAIL %s: TIMER?VALUE second read=0x%08x > N2=0x%x\n",
               label, (unsigned)v_after2, (unsigned)n2);
        errors++;
    }

    /* Also sanity-check GIC SPI de-pended (interrupt cleared) */
    timeout = GIC_POLL_TIMEOUT;
    while (gicd_read_bit(GICD_ISPENDR_OFF, mis_spi) != 0u && --timeout) { }
    if (timeout == 0u) {
        printf("[MEGASOC-DTMR-003] WARN %s: GIC SPI %u still pending after "
               "INTCLR (non-fatal: primary BGLOAD check passed)\n",
               label, (unsigned)mis_spi);
        /* Not counted as an error -- BGLOAD behavior is the primary check */
    }

    /* 2026-11-23 cp_bgload markers, each after its own check passed */
    if (err_mid == 0)
        printf("DTMRCOV:BGLOAD:current_count_unaffected_by_bgload:%s\n", inst);
    if (err_rd == 0)
        printf("DTMRCOV:BGLOAD:load_reads_bgload_value:%s\n", inst);
    if (v_after1 <= n2 && v_after2 <= n2)
        printf("DTMRCOV:BGLOAD:next_reload_uses_bgload_value:%s\n", inst);

    if (errors == 0)
        printf("[MEGASOC-DTMR-003] PASS %s: v_mid=0x%08x > N2=0x%x; "
               "reload=0x%08x <= N2\n",
               label, (unsigned)v_mid, (unsigned)n2, (unsigned)v_after1);

    wr32(base + ctrl_off, DTMR_CTRL_RESET);
    return errors;
}

/* ---- Main ----------------------------------------------------------------- */
int main(void)
{
    int errors = 0;
    UartStdOutInit();
    printf("MegaSoC Dual Timer BGLOAD deferred-reload test "
           "[MEGASOC-DTMR-003]\n");
    printf("spec_ref: megasoc_spec.md §5.10 property 3 "
           "(TIMER1/2BGLOAD: new value deferred to NEXT expiry in periodic mode)\n");

    dtmr_ctx_save();
    gic_setup();

    /* Sub-test A: Timer 1 BGLOAD deferred-reload */
    errors += test_bgload_timer(
        "Timer 1", "TIMER1",
        DTMR_T1LOAD, DTMR_T1VALUE, DTMR_T1CONTROL,
        DTMR_T1INTCLR, DTMR_T1RIS, DTMR_T1MIS, DTMR_T1BGLOAD,
        TIMINT1_SPI, N1_T1, N2_T1);

    /* Sub-test B: Timer 2 BGLOAD deferred-reload (symmetric) */
    errors += test_bgload_timer(
        "Timer 2", "TIMER2",
        DTMR_T2LOAD, DTMR_T2VALUE, DTMR_T2CONTROL,
        DTMR_T2INTCLR, DTMR_T2RIS, DTMR_T2MIS, DTMR_T2BGLOAD,
        TIMINT2_SPI, N1_T2, N2_T2);

    gic_restore();
    dtmr_ctx_restore();

    printf("Total number of dual timer BGLOAD errors: %d\n", errors);
    if (errors == 0) {
        printf("TEST PASSED\n");
        TEST_PASS();
    } else {
        printf("TEST FAILED\n");
        TEST_FAIL();
    }
    while (1) { }
}
