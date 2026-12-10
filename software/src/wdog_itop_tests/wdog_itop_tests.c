//==============================================================================
// wdog_itop_tests.c -- MegaSoC CMSDK APB watchdog integration test mode:
//                      WDOGITCR / WDOGITOP force WDOGINT (SPI 96) and WDOGRES
//                      (full-chip warm reset) (tc_wdog_itop)
//
// Written 2026-11-24 (Watchdog 8-path close-out, Phase 3, test-agent) from
// verif/spec/megasoc_spec.md 5.3 integration test registers paragraph, 5.3.1
// W6 (forced outputs bypass INTEN/RESEN), W7, 5.3.2 WC4/WC6, 5.3.3 R2, R4
// (any 0->1 on WDOGRES = warm reset, RESET_STATUS.WDOG=1), R5, R6, H1, H2,
// 11 A33(b)/(f). Pattern of dtmr_itop_tests (SPI poll) and
// wdog_resen_reset_tests (two boots). No RTL read.
//
// vplan: MEGASOC-WDOG-009 (wdog_integration_test_mode_itcr_itop)
//
// Rules: WDOGITOP=0 always written before WDOGITCR=1 (H1); WDOGCONTROL=0x0
// throughout (counter cannot expire or reset, W3); GICD_CTLR=1 with SPI 96
// disabled at the distributor and PSTATE.I masked; ICFGR6 bit 1 = 0 (level);
// no GICD_ICPENDR write; WDOGITCR left 0.
//  Phase 1 (POR boot):
//   1 itcr_rw               ITOP=0, ITCR=1 reads bit0=1; ITCR=0 reads bit0=0
//   2 itop_int_forces_spi96 ITOP=0, ITCR=1, ITOP=0x2: SPI 96 pending (<=100 reads)
//   3 itop_int_zero_depends ITOP=0: SPI 96 polls back to 0
//   4 itcr0_restores_normal ITOP=0x2 (pending again), ITCR=0: SPI 96 de-pends; ITOP=0
//   5 arm: W1C 0x1F, ITOP=0, ITCR=1, ITOP=0x1 -> chip resets; FAIL if no reboot
//  Phase 2 (RESET_STATUS.WDOG=1):
//   6 itop_res_forced_reset  RESET_STATUS[1]=1 and main reached; W1C bit 1 reads 0
//   7 itcr_zero_after_reboot WDOGITCR[0] reads 0 (first watchdog access)
// Records: WDOGREC:ITOP_RIS_MIS:<itop>:<ris>:<mis>, WDOGREC:ITOP_READ:<value>,
//          WDOGREC:ITCR_UPPER:<bits_31_1>
// UART drained before the forced reset (bench ADP buffer survives warm resets).
// Knobs: TEST_VERBOSITY=1. Expected sim: 2 boots + < 0.5 ms.
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "irq.h"
#include "wdog_common.h"

#define V   "MEGASOC-WDOG-009"
#define CP  "ITOP"

static void fail_stop(const char *why, int errors)
{
  wd_wr(WD_ITOP, 0u);
  wd_wr(WD_ITCR, 0u);
  printf("[%s] FAIL: %s\n", V, why);
  printf("Total errors: %d\n", errors ? errors : 1);
  printf("TEST FAILED\n");
  TEST_FAIL();
  while (1) { }
}

static void itop(uint32_t v) { wd_wr(WD_ITOP, v); }
static void itcr(uint32_t v) { wd_wr(WD_ITCR, v); }

static int phase1(uint32_t entry)
{
  int e = 0, ex;
  uint32_t r1, r0, p, ris, mis, itop_rd;

  printf("WDOGREC:RESET_STATUS_AT_BOOT:phase1:0x%08x\n", (unsigned)entry);
  disable_irq();
  wr32(GICD_BASE + GICD_CTLR_OFF, 1u);
  gic_disable(WD_SPI);
  wd_wr(WD_CTRL, 0u);
  wd_wr(WD_INTCLR, 1u);
  e += ck(V, "GICD_ICFGR6 bit 1 = 0 (SPI 96 level)", 0u, gic_icfgr_edge(WD_SPI));
  e += ck(V, "WDOGCONTROL = 0 (INTEN=0, RESEN=0)", 0u, wd_rd(WD_CTRL) & 3u);
  e += ck(V, "SPI 96 not pending at start", 0u, gic_pend(WD_SPI));
  if (e) return e;

  // 1 itcr_rw
  itop(0u);
  itcr(1u);
  r1 = wd_rd(WD_ITCR);
  itcr(0u);
  r0 = wd_rd(WD_ITCR);
  printf("WDOGREC:ITCR_UPPER:0x%08x\n", (unsigned)(r1 >> 1));
  ex  = ck(V, "1 WDOGITCR[0] after write 1", 1u, r1 & 1u);
  ex += ck(V, "1 WDOGITCR[0] after write 0", 0u, r0 & 1u);
  if (ex == 0) cov(CP, "itcr_rw");
  e += ex;

  // 2 itop_int_forces_spi96 (INTEN=0, H2)
  itop(0u);
  itcr(1u);
  itop(0x2u);
  p = gic_wait(WD_SPI, 1u, GIC_POLL_READS);
  ris = wd_rd(WD_RIS);
  mis = wd_rd(WD_MIS);
  itop_rd = wd_rd(WD_ITOP);
  printf("WDOGREC:ITOP_RIS_MIS:0x2:0x%x:0x%x\n", (unsigned)ris, (unsigned)mis);
  printf("WDOGREC:ITOP_READ:0x%08x\n", (unsigned)itop_rd);
  ex  = ck_true(V, "2 SPI 96 pending within 100 reads with ITOP=0x2, INTEN=0", p != 0u);
  ex += ck(V, "2 WDOGCONTROL still 0", 0u, wd_rd(WD_CTRL) & 3u);
  if (ex == 0) cov(CP, "itop_int_forces_spi96");
  e += ex;

  // 3 itop_int_zero_depends
  itop(0u);
  p = gic_wait(WD_SPI, 0u, GIC_POLL_READS);
  ex = ck_true(V, "3 SPI 96 de-pends within 100 reads after ITOP=0 (no ICPENDR)", p != 0u);
  if (ex == 0) cov(CP, "itop_int_zero_depends");
  e += ex;

  // 4 itcr0_restores_normal
  itop(0x2u);
  p = gic_wait(WD_SPI, 1u, GIC_POLL_READS);
  ex = ck_true(V, "4 SPI 96 pending again with ITOP=0x2", p != 0u);
  itcr(0u);
  p = gic_wait(WD_SPI, 0u, GIC_POLL_READS);
  ex += ck_true(V, "4 SPI 96 de-pends after ITCR=0 (normal WDOGINT=0, INTEN=0)", p != 0u);
  ex += ck(V, "4 WDOGITCR[0] reads 0", 0u, wd_rd(WD_ITCR) & 1u);
  itop(0u);
  if (ex == 0) cov(CP, "itcr0_restores_normal");
  e += ex;

  if (e) return e;

  // 5 arm the forced WDOGRES (H1: real full-chip warm reset)
  printf("[%s] Phase-1 checks passed; forcing WDOGRES via WDOGITOP[0] (H1)\n", V);
  if (rs_clear(RESET_STATUS_ALL_Msk)) fail_stop("RESET_STATUS not cleared before the forced reset", 1);
  wd_uart_drain();
  itop(0u);
  itcr(1u);
  itop(0x1u);
  ref_wait(1000000u);
  fail_stop("no reboot within 1e6 SYS_CLK cycles after WDOGITOP=0x1", 1);
  return 1;
}

static int phase2(uint32_t entry, uint32_t itcr_first)
{
  int e = 0, ex;
  uint32_t st;
  printf("WDOGREC:RESET_STATUS_AT_BOOT:phase2:0x%08x\n", (unsigned)entry);
  printf("WDOGREC:ITCR_UPPER:0x%08x\n", (unsigned)(itcr_first >> 1));
  // 6 forced reset: WDOG cause set (CONTROL was 0 in phase 1, so the counter
  // could not cause it, W3) and main reached again
  ex = ck(V, "6 RESET_STATUS[1] (WDOG) after the forced WDOGRES", RESET_STATUS_WDOG_Msk,
          entry & RESET_STATUS_WDOG_Msk);
  MEGASOC_RESETCTRL->RESET_STATUS = RESET_STATUS_WDOG_Msk;
  st = rs_status();
  ex += ck(V, "6 RESET_STATUS[1] W1C clear", 0u, st & RESET_STATUS_WDOG_Msk);
  if (ex == 0) cov(CP, "itop_res_forced_reset");
  e += ex;
  // 7 ITCR reset with the chip (R2)
  ex = ck(V, "7 WDOGITCR[0] after reboot", 0u, itcr_first & 1u);
  if (ex == 0) cov(CP, "itcr_zero_after_reboot");
  e += ex;
  return e;
}

int main(void)
{
  int errors;
  uint32_t entry = rs_status();
  uint32_t itcr_first = wd_rd(WD_ITCR);        // first watchdog access of the boot

  ref_start();
  UartStdOutInit();
  printf("MegaSoC Watchdog ITCR/ITOP test (tc_wdog_itop), vplan %s\n", V);
  printf("[%s] entry RESET_STATUS=0x%08x\n", V, (unsigned)entry);

  if (entry & RESET_STATUS_WDOG_Msk) {
    errors = phase2(entry, itcr_first);
  } else if ((entry & RESET_STATUS_POR_Msk) &&
             !(entry & (RESET_STATUS_SWRESET_Msk | RESET_STATUS_DBG_Msk))) {
    errors = phase1(entry);                      // returns only on failure
    if (errors == 0) errors = 1;
  } else {
    fail_stop("unexpected entry RESET_STATUS", 1);
    errors = 1;
  }

  itop(0u);
  itcr(0u);
  gic_disable(WD_SPI);
  ref_stop();
  printf("Total errors: %d\n", errors);
  if (errors == 0) { printf("[%s] PASS: ITCR/ITOP forced WDOGINT and WDOGRES\n", V);
                     printf("TEST PASSED\n"); TEST_PASS(); }
  else             { printf("TEST FAILED\n"); TEST_FAIL(); }
  while (1) { }
  return 0;
}
