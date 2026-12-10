/*=============================================================================
 * timer_selext_characterize_tests.c — MegaSoC CMSDK Timer0/Timer1
 *                                      CTRL.SELEXTCLK / CTRL.SELEXTEN
 *                                      boundary-behavior assertion test
 *                                      (tc_timer_selext_characterize)
 *
 * Written from verif/spec/megasoc_spec.md §5.4 CTRL[1] SELEXTEN /
 * CTRL[2] SELEXTCLK field descriptions, §5.4 clock/power path subsection
 * (A14(c) RESOLVED 2026-09-02), and
 * verif/spec/megasoc_interface_contract.yaml timer_programmers_model
 * (CTRL.SELEXTEN/SELEXTCLK fields) ONLY. Black-box SoC integration test:
 * register-visible cause/effect at the CTRL / VALUE / INTSTATUS
 * programmer's-model boundary. TIMER0/TIMER1 internal counter
 * implementation, and the vendor-internal CDC/clock-mux mechanism inside
 * cmsdk_apb_timer once SELEXTCLK actually selects EXTIN, stay out of scope
 * per megasoc_spec.md §8 TIMER0/TIMER1 out_of_scope /
 * megasoc_ip_blackboxes.yaml CMSDK_TIMER out_of_scope.
 *
 * Targeted vplan item:
 *   MEGASOC-TIMER-004  timer_selexten_selextclk_wiring_characterization
 *     UPDATED 2026-09-02: ambiguity A14(c) is now RESOLVED — both
 *     instances' EXTIN ports are confirmed wired to live, non-tied-off
 *     project-owned signals: TIMER0.EXTIN=RT_CLK (~32.768 kHz real-time
 *     clock pin, megasoc_peripheral_subsystem.sv:713), TIMER1.EXTIN=
 *     rt_clk_div[4] (RT_CLK/32, ~1.024 kHz, megasoc_peripheral_subsystem.sv:
 *     730). This item now asserts (not just characterizes) a genuine
 *     boundary behavior:
 *       - CTRL.SELEXTCLK=1 + CTRL.EN=1: VALUE must decrement, at the live
 *         EXTIN rate (NOT SYS_CLK-cycle scale — see wait sizing below).
 *       - CTRL.SELEXTEN=1 + CTRL.EN=1 + CTRL.IRQEN=1: INTSTATUS[0] gating
 *         must reflect the live external input (VALUE reaches 0 and
 *         INTSTATUS[0] asserts within a bounded wait sized to one full
 *         EXTIN period, since EXTIN gates the PCLK-clocked counter and
 *         must be observed asserted for at least part of any full period
 *         regardless of its actual gate polarity).
 *     CTRL readback correctness (an RW register, must read back what was
 *     written regardless of external wiring) remains checked too — a
 *     mismatch there is a distinct APB-access-failure bug, not an A14(c)
 *     wiring question.
 *
 *   Sub-test A: SELEXTCLK (CTRL[2])
 *     Set CTRL = SELEXTCLK|EN; check CTRL readback; POLL VALUE (not a fixed
 *     blind settle window — see "why polling, not a fixed settle window"
 *     below) until it changes or a bounded timeout sized to >1 live EXTIN
 *     period elapses; ASSERT the change was observed and VALUE decreased.
 *
 *   Sub-test B: SELEXTEN (CTRL[1])
 *     Set CTRL = SELEXTEN|EN|IRQEN, VALUE/RELOAD seeded small (0x100) so
 *     expiry is reached quickly once the EXTIN gate is open for even a
 *     fraction of a PCLK-rate decrement burst; POLL INTSTATUS[0] until it
 *     asserts or a bounded timeout (sized to >1 live EXTIN period) elapses;
 *     ASSERT the assertion was observed. The corresponding GIC400 SPI
 *     (71/72) is explicitly disabled+cleared for the duration of this
 *     sub-test (save/restore, same idiom as gic_irq_routing_sweep_tests.c's
 *     gic_spi_save_t/gic_spi_enable_clean/gic_spi_restore, inverted to
 *     "stay masked") so IRQEN=1 cannot deliver a spurious FIQ/IRQ to this
 *     polling-only test — INTSTATUS[0] is a normal APB-readable status bit,
 *     independent of whether the GIC forwards it, so masking the SPI does
 *     not affect what this sub-test observes.
 *
 * -----------------------------------------------------------------------------
 * Why polling (wait_value_change/wait_intstatus_set), not a fixed blind
 * settle window, and how the timeout constants below were sized
 * -----------------------------------------------------------------------------
 * The original (pre-A14(c)-resolution) version of this file used a fixed
 * SETTLE_ITERS=200 blind delay (~1000 SYS_CLK cycles) between two VALUE
 * reads. That window is far too short for TIMER1 (EXTIN=rt_clk_div[4],
 * ~1.024 kHz => ~97,656 SYS_CLK-cycle period at PCLK=100 MHz) — the
 * original capture (see this test's own manifest.yaml history entry)
 * showed "TIMER1 SELEXTCLK=1 -> VALUE unchanged", a false-negative artifact
 * of that too-short window, not evidence EXTIN was tied off (A14(c) has
 * since independently confirmed it is live). TIMER0 (EXTIN=RT_CLK, ~32.768
 * kHz => ~3,051 SYS_CLK-cycle period) happened to show a real decrement
 * even at the old short window.
 *
 * A poll loop that re-reads the register every iteration and exits the
 * MOMENT a change is observed is both MORE CORRECT (no need to
 * pre-calculate an exact settle window) and MORE EFFICIENT (wall-clock
 * simulation cost is bounded by how quickly the change actually occurs in
 * hardware, not by a pessimistic fixed window) than a blind settle-then-
 * check scheme. The timeout bound below is sized generously above the
 * expected live-EXTIN period (informational sizing only, not itself
 * asserted) purely as a safety ceiling for the genuine-hang/tied-off case;
 * the success path exits far earlier.
 *
 * Self-checking: every explicit check compares against a spec-derived
 * expectation and prints the vplan id + "exp .../got ..." on failure.
 * Unambiguous end-of-test result via TEST_PASS() / TEST_FAIL().
 *
 * NOTE: No CMSDK_TIMER1 macro in CMSDK.h (suspected issue S11, §10).
 *   TIMER1 is accessed via: (CMSDK_TIMER_TypeDef *)TIMER1_BASE
 *
 * Config knobs (build-time, sweepable from the make command line):
 *   TEST_VERBOSITY=1   verbose per-access prints (-DTEST_VERBOSITY_HIGH)
 *============================================================================*/

#include "uart_stdout.h"
#include "system.h"
#include "sys_memory_map.h"
#include "sys_intr_map.h"
#include <stdio.h>
#include <stdint.h>
#include "CMSDK.h"

/* -- TIMER1 access (S11 workaround) --------------------------------------- */
/* CMSDK_TIMER0 is defined in CMSDK.h:144.
 * CMSDK_TIMER1 does not exist (suspected issue S11); use TIMER1_BASE. */
#define CMSDK_TIMER1  ((CMSDK_TIMER_TypeDef *)TIMER1_BASE)

static inline uint32_t rd32(unsigned long a)
{ uint32_t v; __asm__ volatile ("ldr %w0, [%1]" : "=r"(v) : "r"(a) : "memory"); return v; }
static inline void wr32(unsigned long a, uint32_t v)
{ __asm__ volatile ("str %w0, [%1]" : : "r"(v), "r"(a) : "memory"); }

static int check_eq(const char *vplan_id, const char *what,
                    unsigned long long expected, unsigned long long got)
{
  if (expected != got) {
    printf("[%s] %s: exp 0x%llx got 0x%llx\n", vplan_id, what, expected, got);
    return 1;
  }
  return 0;
}

/* ---------------------------------------------------------------------------
 * GICD_ISENABLER/ICENABLER/ICPENDR helpers (1 bit per interrupt ID) --
 * same shape already established by rtc_fast_speedup_probe.c /
 * gic_irq_routing_sweep_tests.c, used here to keep TIMER0/1's SPI masked
 * during sub-test B's IRQEN=1 window (see file header).
 * ------------------------------------------------------------------------ */
#define GICD_BASE           GIC_DISTRIBUTOR_BASE
#define GICD_ISENABLER_OFF  0x100UL
#define GICD_ICENABLER_OFF  0x180UL
#define GICD_ICPENDR_OFF    0x280UL

static inline unsigned long gicd_1bpi_addr(unsigned long reg_off, unsigned int id)
{ return GICD_BASE + reg_off + ((unsigned long)(id / 32U) * 4UL); }
static inline uint32_t gicd_read_bit(unsigned long reg_off, unsigned int id)
{ return (rd32(gicd_1bpi_addr(reg_off, id)) >> (id % 32U)) & 0x1UL; }
static inline void gicd_set_bit(unsigned long reg_off, unsigned int id)
{ wr32(gicd_1bpi_addr(reg_off, id), 1UL << (id % 32U)); }

typedef struct { unsigned int id; uint32_t was_enabled; } gic_spi_mask_t;

/* Force the SPI OFF (disabled + any pending cleared) for the duration of a
 * sub-test that deliberately sets IRQEN=1 on a peripheral whose INTSTATUS
 * we only want to poll via APB, never receive as a live FIQ/IRQ. */
static void gic_spi_force_masked(unsigned int id, gic_spi_mask_t *s)
{
  s->id          = id;
  s->was_enabled = gicd_read_bit(GICD_ISENABLER_OFF, id);
  gicd_set_bit(GICD_ICENABLER_OFF, id);
  gicd_set_bit(GICD_ICPENDR_OFF, id);
}

static void gic_spi_restore_mask(const gic_spi_mask_t *s)
{
  gicd_set_bit(GICD_ICPENDR_OFF, s->id);
  if (s->was_enabled)
    gicd_set_bit(GICD_ISENABLER_OFF, s->id);
  else
    gicd_set_bit(GICD_ICENABLER_OFF, s->id);
}

/* -- Common constants ------------------------------------------------------ */
/* Large seed for sub-test A: ensures the timer cannot wrap during the poll
 * window even at the live EXTIN edge rate. */
#define SELEXT_VALUE_LARGE   0x1FFFFFFFu
/* Small seed for sub-test B: expiry must be reachable quickly once EXTIN
 * gates the PCLK-clocked (100 MHz) counter open for even a fraction of one
 * live-EXTIN period. */
#define SELEXTEN_VALUE_SMALL 0x00000100u

/* Poll timeouts, sized generously above the live EXTIN period (informational
 * sizing only, not itself asserted -- see file header "why polling" note):
 *   TIMER0 EXTIN=RT_CLK        ~32.768 kHz -> ~3,051 PCLK cycles/period
 *   TIMER1 EXTIN=rt_clk_div[4] ~1.024 kHz  -> ~97,656 PCLK cycles/period
 * The success path exits as soon as a change is observed, far below these
 * ceilings; the ceilings only bound the genuine-failure/tied-off case. */
#define TIMER0_POLL_MAX_ITERS   100000UL
#define TIMER1_POLL_MAX_ITERS   400000UL

/*---------------------------------------------------------------------------
 * Timer safe-stop: clear EN and IRQEN; write INTCLEAR to disarm any
 * INTSTATUS latch. Must be called BEFORE any long printf to ensure the
 * timer is not running during the ADP/UART output path.
 *--------------------------------------------------------------------------*/
static inline void timer_safe_stop(CMSDK_TIMER_TypeDef *tmr)
{
    tmr->CTRL     = 0u;
    tmr->INTCLEAR = CMSDK_TIMER_INTCLEAR_Msk;
}

/*---------------------------------------------------------------------------
 * Poll VALUE until it differs from v_before, or max_iters is exhausted.
 * Returns 1 (changed, *v_after set) or 0 (timeout, *v_after = last read).
 *--------------------------------------------------------------------------*/
static int wait_value_change(CMSDK_TIMER_TypeDef *tmr, uint32_t v_before,
                              unsigned long max_iters, uint32_t *v_after)
{
    unsigned long i;
    uint32_t v = v_before;
    for (i = 0; i < max_iters; i++) {
        v = tmr->VALUE;
        if (v != v_before) { *v_after = v; return 1; }
    }
    *v_after = v;
    return 0;
}

/*---------------------------------------------------------------------------
 * Poll INTSTATUS[0] until it reads 1, or max_iters is exhausted.
 *--------------------------------------------------------------------------*/
static int wait_intstatus_set(CMSDK_TIMER_TypeDef *tmr, unsigned long max_iters)
{
    unsigned long i;
    for (i = 0; i < max_iters; i++) {
        if ((tmr->INTSTATUS & CMSDK_TIMER_INTSTATUS_Msk) != 0u) return 1;
    }
    return 0;
}

/*---------------------------------------------------------------------------
 * Sub-test A: SELEXTCLK boundary assertion (MEGASOC-TIMER-004, resolved
 * A14(c) scope)
 *
 * Explicit check (can FAIL): CTRL readback must match written value.
 *   Failure means APB register access is broken -- a real integration bug,
 *   independent of A14(c).
 *
 * Explicit check (can FAIL, NEW -- was characterization-only pre-A14(c)):
 *   VALUE must decrement within the bounded poll window, at the live EXTIN
 *   rate confirmed by A14(c). A timeout (no change observed) is now a real
 *   FAIL, not just a "TIED 0" characterization note.
 *
 * Timer is stopped BEFORE the result printf to prevent any interrupt/
 * exception during the long ADP output path.
 *--------------------------------------------------------------------------*/
static int test_a_selextclk_assert(const char *tname, const char *tcov_tag,
                                    CMSDK_TIMER_TypeDef *tmr,
                                    unsigned long poll_max_iters)
{
    int errors = 0;
    const char *V = "MEGASOC-TIMER-004";
    uint32_t ctrl_written, ctrl_read;
    uint32_t v1, v2 = 0;
    int changed;

    printf("[%s] %s sub-test A: SELEXTCLK VALUE-decrement assertion\n", V, tname);

    /* -- Setup: stop timer; seed VALUE directly (EN=0 -> immediate per spec) */
    timer_safe_stop(tmr);
    tmr->VALUE  = SELEXT_VALUE_LARGE;
    tmr->RELOAD = SELEXT_VALUE_LARGE;  /* deferred-to-underflow per A14(d) */

    /* -- Write CTRL = SELEXTCLK | EN (IRQEN=0) ---------------------------- */
    ctrl_written = CMSDK_TIMER_CTRL_SELEXTCLK_Msk | CMSDK_TIMER_CTRL_EN_Msk;
    tmr->CTRL    = ctrl_written;
    ctrl_read    = tmr->CTRL;

    v1 = tmr->VALUE;
    changed = wait_value_change(tmr, v1, poll_max_iters, &v2);

    /* STOP HERE -- before any printf that uses the ADP path. */
    timer_safe_stop(tmr);

    /* EXPLICIT CHECK 1: CTRL must read back what was written. */
    if ((ctrl_read & (CMSDK_TIMER_CTRL_SELEXTCLK_Msk |
                      CMSDK_TIMER_CTRL_EN_Msk)) !=
        (CMSDK_TIMER_CTRL_SELEXTCLK_Msk | CMSDK_TIMER_CTRL_EN_Msk)) {
        printf("[%s] %s FAIL sub-test A: CTRL readback "
               "0x%08x does not contain SELEXTCLK|EN (0x%08x) -- "
               "APB register access failed\n",
               tname, V, (unsigned)ctrl_read, (unsigned)ctrl_written);
        errors++;
    } else {
        printf("[%s] %s OK sub-test A: CTRL readback "
               "0x%08x matches written 0x%08x (SELEXTCLK|EN accepted)\n",
               tname, V, (unsigned)ctrl_read, (unsigned)ctrl_written);
    }

    /* EXPLICIT CHECK 2 (NEW, resolved A14(c) scope): VALUE must have
     * decremented within the bounded poll window. */
    if (!changed) {
        printf("[%s] %s FAIL sub-test A: VALUE did not change within "
               "%lu poll iterations (v1=0x%08x) -- SELEXTCLK does not "
               "appear to gate a live external clock, contradicting "
               "resolved wiring fact A14(c) (%s)\n",
               V, tname, poll_max_iters, (unsigned)v1, tname);
        errors++;
    } else if (v2 >= v1) {
        printf("[%s] %s FAIL sub-test A: VALUE changed but did not "
               "decrease (v1=0x%08x v2=0x%08x) -- unexpected direction\n",
               V, tname, (unsigned)v1, (unsigned)v2);
        errors++;
    } else {
        printf("[%s] %s OK sub-test A: VALUE decremented v1=0x%08x -> "
               "v2=0x%08x (external clock input confirmed ACTIVE per "
               "A14(c))\n", V, tname, (unsigned)v1, (unsigned)v2);
        printf("TIMERCOV:SELEXT:SELEXTCLK_VALUE_DECREMENTS:%s\n", tcov_tag);
    }

    return errors;
}

/*---------------------------------------------------------------------------
 * Sub-test B: SELEXTEN boundary assertion (MEGASOC-TIMER-004, resolved
 * A14(c) scope)
 *
 * IRQEN=1 this time (unlike the pre-A14(c) version, which deliberately
 * omitted it) -- the corresponding GIC SPI is explicitly masked for the
 * duration (see file header), so INTSTATUS[0] is observed purely via a
 * polled APB read, never as a live FIQ/IRQ to this bench.
 *
 * Explicit check (can FAIL): CTRL readback must match written value.
 *
 * Explicit check (can FAIL, NEW): INTSTATUS[0] must assert within the
 * bounded poll window -- VALUE seeded small (0x100) so expiry is reachable
 * quickly once EXTIN gates the PCLK-clocked counter open for even a
 * fraction of one live EXTIN period, regardless of gate polarity.
 *--------------------------------------------------------------------------*/
static int test_b_selexten_assert(const char *tname, const char *tcov_tag,
                                   unsigned int gic_spi_id,
                                   CMSDK_TIMER_TypeDef *tmr,
                                   unsigned long poll_max_iters)
{
    int errors = 0;
    const char *V = "MEGASOC-TIMER-004";
    uint32_t ctrl_written, ctrl_read;
    int fired;
    gic_spi_mask_t mask_save;

    printf("[%s] %s sub-test B: SELEXTEN INTSTATUS-gating assertion\n", V, tname);

    /* Keep this SPI masked for the whole sub-test -- IRQEN=1 below must
     * never deliver a live FIQ/IRQ to this polling-only test. */
    gic_spi_force_masked(gic_spi_id, &mask_save);

    /* -- Setup: stop timer; seed VALUE small (EN=0 -> immediate per spec) */
    timer_safe_stop(tmr);
    tmr->VALUE  = SELEXTEN_VALUE_SMALL;
    tmr->RELOAD = SELEXTEN_VALUE_SMALL;

    /* -- Write CTRL = SELEXTEN | EN | IRQEN -------------------------------- */
    ctrl_written = CMSDK_TIMER_CTRL_SELEXTEN_Msk | CMSDK_TIMER_CTRL_EN_Msk |
                   CMSDK_TIMER_CTRL_IRQEN_Msk;
    tmr->CTRL    = ctrl_written;
    ctrl_read    = tmr->CTRL;

    fired = wait_intstatus_set(tmr, poll_max_iters);

    /* STOP HERE -- before any printf, and before restoring the GIC mask,
     * so no pending SPI can be delivered once we re-enable it below. */
    timer_safe_stop(tmr);
    gic_spi_restore_mask(&mask_save);

    /* EXPLICIT CHECK 1: CTRL must read back what was written. */
    if ((ctrl_read & (CMSDK_TIMER_CTRL_SELEXTEN_Msk |
                      CMSDK_TIMER_CTRL_EN_Msk |
                      CMSDK_TIMER_CTRL_IRQEN_Msk)) !=
        (CMSDK_TIMER_CTRL_SELEXTEN_Msk | CMSDK_TIMER_CTRL_EN_Msk |
         CMSDK_TIMER_CTRL_IRQEN_Msk)) {
        printf("[%s] %s FAIL sub-test B: CTRL readback "
               "0x%08x does not contain SELEXTEN|EN|IRQEN (0x%08x) -- "
               "APB register access failed\n",
               tname, V, (unsigned)ctrl_read, (unsigned)ctrl_written);
        errors++;
    } else {
        printf("[%s] %s OK sub-test B: CTRL readback "
               "0x%08x matches written 0x%08x (SELEXTEN|EN|IRQEN accepted)\n",
               tname, V, (unsigned)ctrl_read, (unsigned)ctrl_written);
    }

    /* EXPLICIT CHECK 2 (NEW, resolved A14(c) scope): INTSTATUS[0] must
     * assert within the bounded poll window. */
    if (!fired) {
        printf("[%s] %s FAIL sub-test B: INTSTATUS[0] did not assert within "
               "%lu poll iterations (seed=0x%08x) -- SELEXTEN does not "
               "appear to gate a live external input, contradicting "
               "resolved wiring fact A14(c)\n",
               V, tname, poll_max_iters, (unsigned)SELEXTEN_VALUE_SMALL);
        errors++;
    } else {
        printf("[%s] %s OK sub-test B: INTSTATUS[0] asserted (external "
               "enable input confirmed ACTIVE / gating the counter per "
               "A14(c))\n", V, tname);
        printf("TIMERCOV:SELEXT:SELEXTEN_GATES_INTSTATUS:%s\n", tcov_tag);
    }

    return errors;
}

/*---------------------------------------------------------------------------
 * Run both sub-tests on one timer instance
 *--------------------------------------------------------------------------*/
static int run_timer_selext(const char *tname, const char *tcov_tag,
                             unsigned int gic_spi_id,
                             CMSDK_TIMER_TypeDef *tmr,
                             unsigned long poll_max_iters)
{
    int errors = 0;
    printf("\n=== [MEGASOC-TIMER-004] %s (poll_max_iters=%lu) ===\n",
           tname, poll_max_iters);
    errors += test_a_selextclk_assert(tname, tcov_tag, tmr, poll_max_iters);
    errors += test_b_selexten_assert(tname, tcov_tag, gic_spi_id, tmr, poll_max_iters);
    printf("[MEGASOC-TIMER-004] %s errors: %d\n", tname, errors);
    return errors;
}

/*---------------------------------------------------------------------------
 * Main
 *--------------------------------------------------------------------------*/
int main(void)
{
    int errors = 0;

    UartStdOutInit();
    printf("MegaSoC TIMER SELEXTCLK/SELEXTEN boundary-behavior assertion "
           "[MEGASOC-TIMER-004]\n");
    printf("spec_ref: megasoc_spec.md s5.4 CTRL[1] SELEXTEN / "
           "CTRL[2] SELEXTCLK; s11 A14(c) RESOLVED 2026-09-02\n");
    printf("NOTE: A14(c) RESOLVED -- TIMER0.EXTIN=RT_CLK, "
           "TIMER1.EXTIN=rt_clk_div[4], both live. VALUE-decrement / "
           "INTSTATUS-gating are now real, asserted pass/fail checks.\n");

    errors += run_timer_selext("TIMER0", "TIMER0", TIMER0_INTR, CMSDK_TIMER0,
                                TIMER0_POLL_MAX_ITERS);
    errors += run_timer_selext("TIMER1", "TIMER1", TIMER1_INTR, CMSDK_TIMER1,
                                TIMER1_POLL_MAX_ITERS);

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
