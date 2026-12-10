/*=============================================================================
 * dtmr_intclr_ris_mis_tests.c -- MegaSoC CMSDK Dual Timer TIMERxINTCLR ->
 *                                RIS/MIS clear + level SPI 73/74/75 de-pend
 *                                (tc_dual_timer_intclr)
 *
 * REWRITTEN 2026-11-23 (test-agent, Dual-Timer 8-path close-out Phase 4) from
 * verif/spec/megasoc_spec.md 5.10 property 2, 5.10.1 T9 (level output held
 * until INTCLR; MIS = RIS AND INTEN; TIMINTC = OR of the masked outputs; any
 * INTCLR write clears), 5.10.3 (TIMINT1/2/C -> SPI 73/74/75; level-sensitive
 * row), 5.4.3 GIC trigger-type row (Q4), and the contract
 * dual_timer_programmers_model.control_response_properties.dual_timer_intclr_clear.
 * No RTL read. Backup of the previous version: *.c.bak_20261123 (it stopped the
 * counter before checking the SPIs, never checked SPI 73/74 pending, and had no
 * ICFGR precondition).
 *
 * vplan: MEGASOC-DTMR-002 (dual_timer_intclr_ris_mis_clear_cycle)
 *
 * Polling only; SPIs 73/74/75 disabled at the distributor (GICD_CTLR=1) so no
 * handler can acknowledge them; GICD_ICPENDR written only in the baseline set-up.
 *  P. GICD_ICFGR4 Int_config[1] = 0 (level) for SPIs 73/74/75 (bits 19/21/23)
 *                                                -> icfgr_level_confirmed:BOTH
 *  Per timer x (the other timer stopped, RIS=0):
 *  1. LOAD=0x1000, CONTROL=0xE2; poll MIS=1 with RIS=1 -> mis_asserts_with_inten
 *  2. SPI 73/74 and SPI 75 pending (<= 100 reads)   -> spi_pending_at_expiry
 *     SPI 75 pending while only this timer's MIS=1  -> spi75_pending_with_one
 *  3. CONTROL=0x62 (ENABLE=0, INTEN=1, no INTCLR): MIS still 1, SPI x and 75
 *     still pending                                  -> spi_held_after_enable0
 *  4. Write INTCLR: MIS=0 and RIS=0 on the next read -> intclr_clears_ris_mis
 *  5. Poll SPI x until 0 (<= 100 reads, no ICPENDR)  -> spi_depend_no_icpendr
 *     (SPI 75 must also de-pend, the other timer being idle; checked, no bin)
 *  C. Both timers pending: SPI 73/74/75 pending; stop both (INTEN=1); INTCLR
 *     Timer 1: SPI 73 de-pends, SPI 75 stays pending (Timer 2 MIS=1); INTCLR
 *     Timer 2: SPI 74 and 75 de-pend (no ICPENDR)    -> spi75_depend_no_icpendr:BOTH
 * Markers: DTMRCOV:INTCLR:<bin>:<TIMER1|TIMER2|BOTH>. Expected sim length < 0.5 ms.
 *
 * Sweep knobs: TEST_VERBOSITY=1 (unused, kept for the common makefile).
 *============================================================================*/

#include "uart_stdout.h"
#include "system.h"
#include "tmr_common.h"

#define V "MEGASOC-DTMR-002"

#define LOAD_EXPIRY   0x1000u
#define POLL_TIMEOUT  200000u
#define HOLD_READS    20u
#define CTRL_RUN      (DT_ENABLE | DT_MODE | DT_INTEN | DT_SIZE32)   /* 0xE2 */
#define CTRL_HALT     (DT_MODE | DT_INTEN | DT_SIZE32)               /* 0x62 */

enum { B_MIS = 0, B_SPI, B_75ONE, B_HELD, B_CLR, B_DEPEND, B_N };
static const char *k_bin[B_N] = {
  "mis_asserts_with_inten", "spi_pending_at_expiry", "spi75_pending_with_one",
  "spi_held_after_enable0", "intclr_clears_ris_mis", "spi_depend_no_icpendr" };

static int poll_mis(int i)
{
  uint32_t n;
  for (n = 0; n < POLL_TIMEOUT; n++)
    if (dt_rd(i, DT_MIS) & 1u) return 1;
  return 0;
}

static void baseline(void)
{
  dt_stop(0);
  dt_stop(1);
  gic_clrpend_setup_only(DT_SPI(0));
  gic_clrpend_setup_only(DT_SPI(1));
  gic_clrpend_setup_only(DT_SPI_C);
}

static int run_instance(int i)
{
  int e = 0, k, pass[B_N], c75 = 0;
  unsigned spi = DT_SPI(i);
  const char *n = DT_NAME(i);
  uint32_t ris, mis, other;

  for (k = 0; k < B_N; k++) pass[k] = 0;
  printf("[%s] === %s (SPI %u, combined SPI 75) ===\n", V, n, spi);
  baseline();
  if (!gic_wait(spi, 0u, GIC_POLL_READS) || !gic_wait(DT_SPI_C, 0u, GIC_POLL_READS)) {
    printf("[%s] %s FAIL baseline: SPI %u or 75 pending with both timers idle\n", V, n, spi);
    return 1;
  }

  /* --- stimulus: no print and no GICD_ICPENDR write until step 5 is done --- */
  dt_wr(i, DT_LOAD, LOAD_EXPIRY);
  dt_wr(i, DT_CTRL, CTRL_RUN);
  /* 1 */
  if (poll_mis(i)) {
    ris = dt_rd(i, DT_RIS) & 1u;
    pass[B_MIS] = (ris == 1u);
  }
  /* 2 */
  pass[B_SPI] = pass[B_MIS] && gic_wait(spi, 1u, GIC_POLL_READS) &&
                gic_wait(DT_SPI_C, 1u, GIC_POLL_READS);
  other = dt_rd(i ^ 1, DT_MIS) & 1u;
  pass[B_75ONE] = pass[B_SPI] && other == 0u;
  /* 3 */
  dt_wr(i, DT_CTRL, CTRL_HALT);
  mis = dt_rd(i, DT_MIS) & 1u;
  pass[B_HELD] = pass[B_SPI] && mis == 1u && gic_stays(spi, 1u, HOLD_READS) &&
                 gic_stays(DT_SPI_C, 1u, HOLD_READS);
  /* 4 */
  dt_wr(i, DT_INTCLR, 1u);
  mis = dt_rd(i, DT_MIS) & 1u;
  ris = dt_rd(i, DT_RIS) & 1u;
  pass[B_CLR] = pass[B_MIS] && mis == 0u && ris == 0u;
  /* 5 */
  pass[B_DEPEND] = pass[B_SPI] && gic_wait(spi, 0u, GIC_POLL_READS);
  c75 = gic_wait(DT_SPI_C, 0u, GIC_POLL_READS);
  /* --- end of no-print window --- */

  for (k = 0; k < B_N; k++)
    if (!pass[k]) { printf("[%s] %s FAIL %s\n", V, n, k_bin[k]); e++; }
  if (pass[B_MIS] && !pass[B_CLR])
    printf("[%s] %s after INTCLR: MIS=%u RIS=%u (expected 0/0)\n", V, n, (unsigned)mis,
           (unsigned)ris);
  if (!c75) { printf("[%s] %s FAIL SPI 75 still pending with both MIS=0\n", V, n); e++; }
  for (k = 0; k < B_N; k++)
    if (pass[k]) printf("DTMRCOV:INTCLR:%s:%s\n", k_bin[k], n);

  dt_stop(i);
  printf("[%s] %s errors: %d\n", V, n, e);
  return e;
}

static int run_both(void)
{
  int e = 0, ok_pend, ok73, held75, ok74, ok75;
  printf("[%s] === BOTH: SPI 75 = OR of the masked outputs ===\n", V);
  baseline();
  if (!gic_wait(DT_SPI_C, 0u, GIC_POLL_READS)) {
    printf("[%s] BOTH FAIL baseline: SPI 75 pending with both timers idle\n", V);
    return 1;
  }
  dt_wr(0, DT_LOAD, LOAD_EXPIRY);
  dt_wr(1, DT_LOAD, LOAD_EXPIRY);
  dt_wr(0, DT_CTRL, CTRL_RUN);
  dt_wr(1, DT_CTRL, CTRL_RUN);
  ok_pend = poll_mis(0) && poll_mis(1);
  ok_pend = ok_pend && gic_wait(DT_SPI(0), 1u, GIC_POLL_READS) &&
            gic_wait(DT_SPI(1), 1u, GIC_POLL_READS) && gic_wait(DT_SPI_C, 1u, GIC_POLL_READS);
  dt_wr(0, DT_CTRL, CTRL_HALT);
  dt_wr(1, DT_CTRL, CTRL_HALT);
  dt_wr(0, DT_INTCLR, 1u);
  ok73 = gic_wait(DT_SPI(0), 0u, GIC_POLL_READS);
  held75 = (dt_rd(1, DT_MIS) & 1u) && gic_stays(DT_SPI_C, 1u, HOLD_READS);
  dt_wr(1, DT_INTCLR, 1u);
  ok74 = gic_wait(DT_SPI(1), 0u, GIC_POLL_READS);
  ok75 = gic_wait(DT_SPI_C, 0u, GIC_POLL_READS);

  e += ck_true(V, "BOTH", "both MIS=1 with SPI 73/74/75 pending", ok_pend);
  e += ck_true(V, "BOTH", "SPI 73 de-pend after TIMER1INTCLR", ok73);
  e += ck_true(V, "BOTH", "SPI 75 held while only TIMER2MIS=1", held75);
  e += ck_true(V, "BOTH", "SPI 74 de-pend after TIMER2INTCLR", ok74);
  e += ck_true(V, "BOTH", "SPI 75 de-pend after both INTCLR (no ICPENDR)", ok75);
  if (e == 0) printf("DTMRCOV:INTCLR:spi75_depend_no_icpendr:BOTH\n");
  dt_stop(0);
  dt_stop(1);
  return e;
}

int main(void)
{
  int errors = 0, k;
  uint32_t saved_ctlr;
  static const unsigned ids[3] = { 73u, 74u, 75u };

  UartStdOutInit();
  printf("MegaSoC Dual Timer INTCLR/RIS/MIS + level SPI 73/74/75 test, vplan %s\n", V);
  printf("spec_ref: megasoc_spec.md 5.10 property 2, 5.10.1 T9, 5.10.3, 5.4.3 Q4\n");

  for (k = 0; k < 3; k++)
    if (gic_icfgr_edge(ids[k])) {
      printf("[%s] FAIL GICD_ICFGR: SPI %u is edge, expected level\n", V, ids[k]);
      errors++;
    }
  if (errors == 0) printf("DTMRCOV:INTCLR:icfgr_level_confirmed:BOTH\n");

  saved_ctlr = rd32(GICD_BASE + GICD_CTLR_OFF);
  wr32(GICD_BASE + GICD_CTLR_OFF, 0x1u);
  for (k = 0; k < 3; k++) gic_disable(ids[k]);

  if (errors == 0) {
    errors += run_instance(0);
    errors += run_instance(1);
    errors += run_both();
  }

  dt_stop(0);
  dt_stop(1);
  dt_wr(0, DT_LOAD, 0u);
  dt_wr(1, DT_LOAD, 0u);
  for (k = 0; k < 3; k++) gic_clrpend_setup_only(ids[k]);
  wr32(GICD_BASE + GICD_CTLR_OFF, saved_ctlr);

  printf("Total number of dual timer INTCLR/RIS/MIS errors: %d\n", errors);
  if (errors == 0) { printf("TEST PASSED\n"); TEST_PASS(); }
  else             { printf("TEST FAILED\n"); TEST_FAIL(); }
  while (1) { }
}
