/*=============================================================================
 * wdog_ris_mis_intclr_tests.c -- MegaSoC CMSDK APB watchdog raw/masked
 *                                interrupt status, WDOGINTCLR and level
 *                                SPI 96 de-pend (tc_wdog_ris_mis_intclr)
 *
 * Rewritten 2026-11-24 (Watchdog 8-path close-out, Phase 3, test-agent) from
 * verif/spec/megasoc_spec.md 5.3 properties 2-3, 5.3.1 W1 (MIS = RIS AND
 * INTEN), W5 (kick clears the interrupt, WDOGINT drops), 5.3.3 R5 (WDOGINT ->
 * PERI_IRQS[59] -> ID 96), R6 (SPI 96 level-sensitive, GICD_ICFGR6), 5 SPI 96
 * row. Original kept as .c.bak_20261124. No RTL read.
 *
 * vplan: MEGASOC-WDOG-002 (wdog_ris_mis_intclr_cycle). The manifest also maps
 * MEGASOC-IRQ-007 here for the older poll-level routing evidence (subtest-A);
 * the IRQ-007 IRQH markers come from wdog_irq_handler_tests.
 *
 * Set-up: PSTATE.I masked (no handler can acknowledge), GICD_CTLR=1, SPI 96
 * enabled at the distributor (same proven vehicle as the 2026-08-18 run),
 * GICC_CTLR=1, PMR=0xFF. GICD_ICPENDR is written only in the final restore,
 * after every check. RESEN=0 throughout; WDOGLOAD = L = 0x20000.
 *   pre  ICFGR6 bit 1 (ID 96 Int_config[1]) reads 0 = level      icfgr_level_confirmed
 *   A    first expiry: RIS=MIS=1, MIS == RIS & INTEN (same reads) ris_mis_set_at_expiry
 *        SPI 96 pending within 100 ISPENDR3 reads                spi96_pending_at_expiry
 *   B    CONTROL still 0x1, WDOGINTCLR: RIS=MIS=0                 intclr_clears_ris_mis_inten1
 *        ISPENDR3 bit 0 polls to 0 (<= 100 reads), no ICPENDR   spi96_depend_no_icpendr
 *        RIS still 0 after the poll
 *   C    second expiry, CONTROL=0: RIS=1, MIS=0 (= RIS & INTEN)   mis_zero_when_inten0
 *        SPI 96 pending at that point recorded
 * Records: WDOGREC:DEPEND_POLLS:<reads>, WDOGREC:SPI96_INTEN0:<0|1>
 * Timing: no printf between the expiry and the de-pend poll (results latched,
 * printed afterwards). Knobs: TEST_VERBOSITY=1.
 *============================================================================*/

#include "uart_stdout.h"
#include "system.h"
#include "irq.h"
#include "wdog_common.h"

#define V   "MEGASOC-WDOG-002"
#define CP  "RIS_MIS"
#define L   0x00020000u

static uint32_t saved_gicd_ctlr, saved_gicc_ctlr, saved_gicc_pmr, saved_en;

static void gic_setup(void)
{
  saved_gicd_ctlr = rd32(GICD_BASE + GICD_CTLR_OFF);
  saved_gicc_ctlr = rd32(GICC_BASE + GICC_CTLR_OFF);
  saved_gicc_pmr  = rd32(GICC_BASE + GICC_PMR_OFF);
  saved_en        = gicd_bit(GICD_ISENABLER_OFF, WD_SPI);
  disable_irq();
  wr32(GICD_BASE + GICD_CTLR_OFF, saved_gicd_ctlr | 1u);
  gic_enable(WD_SPI);
  wr32(GICC_BASE + GICC_PMR_OFF, 0xFFu);
  wr32(GICC_BASE + GICC_CTLR_OFF, saved_gicc_ctlr | 1u);
}

static void gic_restore(void)
{
  // After all checks only: quiesce SPI 96 and restore.
  wr32(gicd_1bpi(GICD_ICPENDR_OFF, WD_SPI), 1u << (WD_SPI % 32u));
  gic_disable(WD_SPI);
  if (saved_en) gic_enable(WD_SPI);
  wr32(GICC_BASE + GICC_PMR_OFF, saved_gicc_pmr);
  wr32(GICC_BASE + GICC_CTLR_OFF, saved_gicc_ctlr);
  wr32(GICD_BASE + GICD_CTLR_OFF, saved_gicd_ctlr);
}

static int wait_ris(uint32_t max_cyc)
{
  uint32_t t0 = ref_now();
  while ((uint32_t)(ref_now() - t0) < max_cyc)
    if (wd_rd(WD_RIS) & 1u) return 1;
  return 0;
}

int main(void)
{
  int errors = 0, ea, eb, ec;
  uint32_t edge, gotA, risA, misA, ctlA, pendA;
  uint32_t ctlB, risB, misB, polls, risB2;
  uint32_t gotC, risC, misC, ctlC, pendC, risEnd;

  UartStdOutInit();
  printf("MegaSoC Watchdog RIS/MIS/INTCLR cycle test [MEGASOC-WDOG-002]\n");
  printf("spec_ref: megasoc_spec.md s5.3 p2-3, s5.3.1 W1/W5, s5.3.3 R5/R6\n");

  ref_start();
  wd_quiesce();
  gic_setup();

  // ---- precondition: SPI 96 level-sensitive (R6) ----
  edge = gic_icfgr_edge(WD_SPI);
  if (ck(V, "GICD_ICFGR6 bit 1 (ID 96 Int_config[1]) = 0 level", 0u, edge) == 0)
    cov(CP, "icfgr_level_confirmed");
  else
    errors++;
  errors += ck(V, "SPI 96 not pending before the stimulus", 0u, gic_pend(WD_SPI));

  // ---- timing-critical sequence: no printf until the poll is over ----
  wd_wr(WD_LOAD, L);
  wd_wr(WD_CTRL, WD_INTEN);                       // RESEN=0
  gotA = (uint32_t)wait_ris(4u * (L + 1u));
  risA = wd_rd(WD_RIS);
  misA = wd_rd(WD_MIS);
  ctlA = wd_rd(WD_CTRL);
  pendA = gic_wait(WD_SPI, 1u, GIC_POLL_READS);
  // B: clear with INTEN=1 (no CONTROL write between expiry and clear)
  ctlB = wd_rd(WD_CTRL);
  wd_wr(WD_INTCLR, 1u);
  risB = wd_rd(WD_RIS);
  misB = wd_rd(WD_MIS);
  polls = gic_wait(WD_SPI, 0u, GIC_POLL_READS);   // no GICD_ICPENDR write anywhere here
  risB2 = wd_rd(WD_RIS);
  // C: second expiry, then INTEN 1->0
  gotC = (uint32_t)wait_ris(4u * (L + 1u));
  wd_wr(WD_CTRL, 0u);
  risC = wd_rd(WD_RIS);
  misC = wd_rd(WD_MIS);
  ctlC = wd_rd(WD_CTRL);
  pendC = gic_pend(WD_SPI);
  wd_wr(WD_INTCLR, 1u);                           // clean-up
  risEnd = wd_rd(WD_RIS);

  // ---- A ----
  printf("[%s] subtest-A: RIS/MIS assert at expiry + GIC SPI 96 pending\n", V);
  ea  = ck(V, "subtest-A expiry seen within 4*(L+1) cycles", 1u, gotA);
  ea += ck(V, "subtest-A WDOGRIS[0] at expiry", 1u, risA & 1u);
  ea += ck(V, "subtest-A WDOGMIS[0] at expiry", 1u, misA & 1u);
  ea += ck(V, "subtest-A MIS == RIS & INTEN (same reads)", (risA & ctlA) & 1u, misA & 1u);
  if (ea == 0) cov(CP, "ris_mis_set_at_expiry");
  if (ck_true(V, "subtest-A SPI 96 pending within 100 ISPENDR3 reads", pendA != 0u) == 0) {
    cov(CP, "spi96_pending_at_expiry");
    if (ea == 0) printf("[%s] PASS subtest-A: WDOGRIS[0]=1 WDOGMIS[0]=1 GIC SPI 96 pending\n", V);
  } else ea++;
  errors += ea;

  // ---- B ----
  printf("[%s] subtest-B: WDOGINTCLR (INTEN=1) clears RIS/MIS, SPI 96 de-pends (level)\n", V);
  eb = ck(V, "subtest-B WDOGCONTROL read 0x1 just before WDOGINTCLR", WD_INTEN, ctlB);
  if (eb == 0) {
    int e1 = ck(V, "subtest-B WDOGRIS[0] after WDOGINTCLR", 0u, risB & 1u);
    e1 += ck(V, "subtest-B WDOGMIS[0] after WDOGINTCLR", 0u, misB & 1u);
    if (e1 == 0) cov(CP, "intclr_clears_ris_mis_inten1");
    eb += e1;
  }
  printf("WDOGREC:DEPEND_POLLS:%u\n", (unsigned)polls);
  {
    int e2 = ck_true(V, "subtest-B SPI 96 de-pended within 100 reads, no ICPENDR", polls != 0u);
    e2 += ck(V, "subtest-B WDOGRIS[0] still 0 after the poll", 0u, risB2 & 1u);
    if (e2 == 0 && pendA != 0u) cov(CP, "spi96_depend_no_icpendr");
    eb += e2;
  }
  if (eb == 0)
    printf("[%s] PASS subtest-B: WDOGRIS[0]=0 WDOGMIS[0]=0 GIC SPI 96 de-pended after WDOGINTCLR\n", V);
  errors += eb;

  // ---- C ----
  printf("WDOGREC:SPI96_INTEN0:%u\n", (unsigned)pendC);
  ec  = ck(V, "subtest-C second expiry seen", 1u, gotC);
  ec += ck(V, "subtest-C WDOGCONTROL[0] after write 0", 0u, ctlC & 1u);
  ec += ck(V, "subtest-C WDOGRIS[0] with INTEN=0", 1u, risC & 1u);
  ec += ck(V, "subtest-C WDOGMIS[0] with INTEN=0", 0u, misC & 1u);
  ec += ck(V, "subtest-C MIS == RIS & INTEN", (risC & ctlC) & 1u, misC & 1u);
  if (ec == 0) {
    cov(CP, "mis_zero_when_inten0");
    printf("[%s] PASS subtest-C: INTEN=0 masks MIS (RIS=1 MIS=0)\n", V);
  }
  errors += ec;
  errors += ck(V, "clean-up WDOGRIS[0] after WDOGINTCLR", 0u, risEnd & 1u);

  gic_restore();
  wd_quiesce();
  ref_stop();

  printf("Total errors: %d\n", errors);
  if (errors == 0) { printf("TEST PASSED\n"); TEST_PASS(); }
  else             { printf("TEST FAILED\n"); TEST_FAIL(); }
  while (1) { }
}
