/*=============================================================================
 * wdog_resen_reset_tests.c -- MegaSoC CMSDK APB watchdog RESEN reset-request
 *                             path (tc_wdog_resen_reset)
 *
 * Rewritten 2026-11-24 (Watchdog 8-path close-out, Phase 3, test-agent) from
 * verif/spec/megasoc_spec.md 5.3 property 4, 3.1 RESET_STATUS, 5.3.1 W2/W3/W5,
 * 5.3.2 WC1 (no reset loop: edge-detected request, watchdog reset by the
 * sequence), 5.3.3 R2-R4, R7, H4, H6, 11 A33(a). Original kept as
 * .c.bak_20261124. No RTL read.
 *
 * vplan: MEGASOC-WDOG-003 (wdog_resen_reset_path_observable)
 *
 * Two boots, phase from RESET_STATUS (PORESETn domain, survives, R3):
 *  Phase 1 (RESET_STATUS.WDOG=0): W1C 0x1F; WDOGLOAD=L (default 0x40000, H4),
 *   WDOGCONTROL=0x3, no WDOGINTCLR / WDOGLOCK. Poll WDOGRIS[0]=1 and
 *   WDOGMIS[0]=1 with the CPU running -> first_expiry_no_reset (two-expiry
 *   reading, W2, A33(a)). Then poll VALUE without kicking, printing
 *   WDOGREC:RESEN_POLL lines; FAIL if no reboot within 4*(L+1) SYS_CLK after
 *   the first expiry.
 *  Phase 2 (RESET_STATUS.WDOG=1): bit 1 read before any write
 *   -> reset_status_wdog_set; W1C 0x02 reads bit 1 = 0 -> reset_status_w1c_clears;
 *   WDOGCONTROL reads 0 and after >= 2*(L+1) cycles RESET_STATUS.WDOG still 0
 *   -> no_second_reset (WC1); GIC re-initialised (H6, R7), ICFGR6 bit 1 = 0,
 *   SPI 96 enabled, 100 ISPENDR3 reads all 0 -> gic_reinit_spi96_not_pending.
 * Records: WDOGREC:RESEN_POLL:<i>:<value>, WDOGREC:RESET_STATUS_AT_BOOT:<phase>:<word>
 * Bench note: the ADP line buffer survives warm resets, so the UART is
 * drained before the watchdog is armed.
 * Knobs: TEST_VERBOSITY=1, WDOG_RESEN_LOAD=<L> (default 0x40000).
 *============================================================================*/

#include "uart_stdout.h"
#include "system.h"
#include "irq.h"
#include "wdog_common.h"

#define V   "MEGASOC-WDOG-003"
#define CP  "RESEN_RESET"

#ifndef WDOG_RESEN_LOAD
#define WDOG_RESEN_LOAD 0x00040000u
#endif
#define L WDOG_RESEN_LOAD

static void fail_stop(const char *why, int errors)
{
  printf("[%s] FAIL: %s\n", V, why);
  printf("Total errors: %d\n", errors ? errors : 1);
  printf("TEST FAILED\n");
  TEST_FAIL();
  while (1) { }
}

static void phase1(uint32_t entry)
{
  uint32_t t0, t_exp, ris = 0, mis = 0, got = 0, i;

  printf("WDOGREC:RESET_STATUS_AT_BOOT:phase1:0x%08x\n", (unsigned)entry);
  printf("[%s] Phase-A: clearing RESET_STATUS, arming INTEN|RESEN, WDOGLOAD=0x%x\n", V, (unsigned)L);
  if (rs_clear(RESET_STATUS_ALL_Msk)) fail_stop("RESET_STATUS not cleared before arming", 1);
  wd_wr(WD_CTRL, 0u);
  wd_wr(WD_INTCLR, 1u);
  wd_wr(WD_LOAD, L);
  wd_uart_drain();
  wd_wr(WD_CTRL, WD_INTEN | WD_RESEN);           // no WDOGINTCLR from here on
  t0 = ref_now();
  while ((uint32_t)(ref_now() - t0) < 2u * (L + 1u) + 20000u) {
    ris = wd_rd(WD_RIS);
    if (ris & 1u) { got = 1; break; }
  }
  t_exp = ref_now();
  mis = wd_rd(WD_MIS);
  if (!got) fail_stop("WDOGRIS[0] never set (first expiry) within 2*(L+1) cycles", 1);
  if (!(mis & 1u)) fail_stop("WDOGMIS[0]=0 at the first expiry", 1);
  // CPU still running after the first zero: interrupt only, no reset (W2, A33(a))
  cov(CP, "first_expiry_no_reset");
  printf("[%s] Phase-A: first expiry RIS=1 MIS=1, CPU running; no kick, waiting for WDOGRES\n", V);
  for (i = 0; (uint32_t)(ref_now() - t_exp) < 4u * (L + 1u); i++) {
    printf("WDOGREC:RESEN_POLL:%u:0x%08x\n", (unsigned)i, (unsigned)wd_rd(WD_VALUE));
    ref_wait(L / 8u);
  }
  fail_stop("no reboot within 4*(L+1) SYS_CLK cycles after the first expiry", 1);
}

static int phase2(uint32_t entry)
{
  int e = 0, e1;
  uint32_t ctl, st, edge;

  printf("WDOGREC:RESET_STATUS_AT_BOOT:phase2:0x%08x\n", (unsigned)entry);
  printf("[%s] Phase-B: verifying RESET_STATUS.WDOG and W1C clear\n", V);
  // step 1: bit 1 read before any write (entry word read first in main)
  if ((entry & RESET_STATUS_WDOG_Msk) == 0u) {
    printf("[%s] FAIL Phase-B step-1: RESET_STATUS.WDOG not set (0x%08x)\n", V, (unsigned)entry);
    e++;
  } else {
    printf("[%s] PASS Phase-B step-1: RESET_STATUS.WDOG=1 observed (0x%08x)\n", V, (unsigned)entry);
    cov(CP, "reset_status_wdog_set");
  }
  // step 2: W1C
  MEGASOC_RESETCTRL->RESET_STATUS = RESET_STATUS_WDOG_Msk;
  st = rs_status();
  if (st & RESET_STATUS_WDOG_Msk) {
    printf("[%s] FAIL Phase-B step-2: RESET_STATUS.WDOG still set after W1C (0x%08x)\n", V,
           (unsigned)st);
    e++;
  } else {
    printf("[%s] PASS Phase-B step-2: RESET_STATUS.WDOG cleared by W1C write (final status=0x%08x)\n",
           V, (unsigned)st);
    cov(CP, "reset_status_w1c_clears");
  }
  // step 3: watchdog reset by the sequence, no second reset (WC1)
  ctl = wd_rd(WD_CTRL);
  ref_wait(2u * (L + 1u) + 10000u);
  st = rs_status();
  e1  = ck(V, "Phase-B WDOGCONTROL reads 0 after the watchdog reset", 0u, ctl);
  e1 += ck(V, "Phase-B RESET_STATUS.WDOG still 0 after 2*(L+1) cycles", 0u, st & RESET_STATUS_WDOG_Msk);
  if (e1 == 0) {
    printf("[%s] PASS Phase-B step-3: no second reset (CONTROL=0, STATUS=0x%08x)\n", V, (unsigned)st);
    cov(CP, "no_second_reset");
  }
  e += e1;
  // step 4: GIC was reset with the CPU (R7): re-init, SPI 96 not pending (H6)
  disable_irq();
  wr32(GICD_BASE + GICD_CTLR_OFF, 1u);
  wr32(GICC_BASE + GICC_PMR_OFF, 0xFFu);
  wr32(GICC_BASE + GICC_CTLR_OFF, 1u);
  edge = gic_icfgr_edge(WD_SPI);
  gic_enable(WD_SPI);
  e1  = ck(V, "Phase-B GICD_ICFGR6 bit 1 = 0 (level) after reboot", 0u, edge);
  e1 += ck(V, "Phase-B SPI 96 enabled after re-init", 1u, gicd_bit(GICD_ISENABLER_OFF, WD_SPI));
  e1 += ck_true(V, "Phase-B SPI 96 not pending (100 ISPENDR3 reads)", gic_stays(WD_SPI, 0u, GIC_POLL_READS));
  if (e1 == 0) {
    printf("[%s] PASS Phase-B step-4: GIC re-initialised, SPI 96 not pending\n", V);
    cov(CP, "gic_reinit_spi96_not_pending");
  }
  e += e1;
  gic_disable(WD_SPI);
  wr32(GICC_BASE + GICC_CTLR_OFF, 0u);
  wr32(GICD_BASE + GICD_CTLR_OFF, 0u);
  return e;
}

int main(void)
{
  int errors;
  uint32_t entry = rs_status();     // before any write

  ref_start();
  UartStdOutInit();
  printf("MegaSoC Watchdog RESEN reset-path test [MEGASOC-WDOG-003]\n");
  printf("spec_ref: megasoc_spec.md s5.3 p4, s3.1, s5.3.1 W2/W5, s5.3.2 WC1, s5.3.3 R4/R7/H6\n");
  printf("Entry RESET_STATUS = 0x%08x\n", (unsigned)entry);

  if (entry & RESET_STATUS_WDOG_Msk) {
    errors = phase2(entry);
    ref_stop();
    printf("Total errors: %d\n", errors);
    if (errors == 0) { printf("TEST PASSED\n"); TEST_PASS(); }
    else             { printf("TEST FAILED\n"); TEST_FAIL(); }
    while (1) { }
  }
  phase1(entry);                    // does not return
  return 0;
}
