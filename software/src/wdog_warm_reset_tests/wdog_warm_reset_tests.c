//==============================================================================
// wdog_warm_reset_tests.c -- MegaSoC CMSDK APB watchdog register values after
//                            POR, SWRESET and a watchdog reset
//                            (tc_wdog_warm_reset)
//
// Written 2026-11-24 (Watchdog 8-path close-out, Phase 3, test-agent) from
// verif/spec/megasoc_spec.md 5.3.1 W1 reset column, W6, W7 (reset unlocks),
// 5.3.3 R1, R2 (SWRESET and watchdog reset reach the watchdog PRESETn), R3,
// R8 (bootloader does not touch the watchdog), post-reset list (Q2), H1, H4,
// 3.1 RESET_REQ / RESET_STATUS, 11 A33(f). Multi-boot pattern of
// timer_warm_reset_tests / wdog_resen_reset_tests. No RTL read.
//
// vplan: MEGASOC-WDOG-007 (wdog_reset_values_por_and_warm_reset)
//
// Expected after each reset (Q2): LOAD=0xFFFFFFFF, VALUE=0xFFFFFFFF and two
// reads >= 1000 SYS_CLK apart equal, CONTROL[1:0]=0, RIS[0]=0, MIS[0]=0,
// ITCR[0]=0, LOCK=0x00000000. Read first in main(), before any watchdog write.
//  boot 1 POR (PORESET set, no SW/WDOG/DBG): values -> por_values. Program
//    LOAD=0x12345678, CONTROL=0x1, ITOP=0 then ITCR=1 (H1), LOCK=1; read back
//    (checked + WDOGREC:PRE_RESET:swreset); W1C 0x1F; RESET_REQ[0]=1.
//  boot 2 RESET_STATUS = 0x01: values -> swreset_values (incl. lock cleared).
//    W1C; LOAD=L (0x40000, H4), CONTROL=0x3, ITCR stays 0 (W6), LOCK=1 so the
//    watchdog reset must also unlock; readback WDOGREC:PRE_RESET:wdog; no kick.
//  boot 3 RESET_STATUS = 0x02: values -> wdog_reset_values; W1C; verdict.
// FAIL if an expected reboot does not happen within the bound.
// Records: WDOGREC:PRE_RESET:<swreset|wdog>:<load>:<control>:<ris>:<itcr>:<lock>,
//          WDOGREC:RESET_UPPER:<por|swreset|wdog>:<control>:<ris>:<mis>:<itcr>,
//          WDOGREC:RESET_STATUS_AT_BOOT:<por|swreset|wdog>:<word>
// UART drained before each reset (bench ADP buffer survives warm resets).
// Knobs: TEST_VERBOSITY=1, WDOG_RESET_LOAD=<L>. Expected sim: 3 boots + ~5 ms.
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "wdog_common.h"

#define V   "MEGASOC-WDOG-007"
#define CP  "RESET"

#ifndef WDOG_RESET_LOAD
#define WDOG_RESET_LOAD 0x00040000u
#endif
#define L WDOG_RESET_LOAD
#define POR_LOAD 0x12345678u

enum { R_LOAD = 0, R_VAL1, R_CTRL, R_RIS, R_MIS, R_ITCR, R_LOCK, R_VAL2, R_N };
static uint32_t g_r[R_N];

static void fail_stop(const char *why, int errors)
{
  printf("[%s] FAIL: %s\n", V, why);
  printf("Total errors: %d\n", errors ? errors : 1);
  printf("TEST FAILED\n");
  TEST_FAIL();
  while (1) { }
}

static void read_first(void)
{
  g_r[R_LOAD] = wd_rd(WD_LOAD);
  g_r[R_VAL1] = wd_rd(WD_VALUE);
  g_r[R_CTRL] = wd_rd(WD_CTRL);
  g_r[R_RIS]  = wd_rd(WD_RIS);
  g_r[R_MIS]  = wd_rd(WD_MIS);
  g_r[R_ITCR] = wd_rd(WD_ITCR);
  g_r[R_LOCK] = wd_rd(WD_LOCK);
  ref_wait(2000u);
  g_r[R_VAL2] = wd_rd(WD_VALUE);
}

static int check_values(const char *tag)
{
  int e = 0;
  printf("[%s] after %s: LOAD=0x%08x VALUE=0x%08x/0x%08x\n", V, tag, (unsigned)g_r[R_LOAD],
         (unsigned)g_r[R_VAL1], (unsigned)g_r[R_VAL2]);
  printf("[%s] after %s: CTRL=0x%x RIS=0x%x MIS=0x%x ITCR=0x%x LOCK=0x%x\n", V, tag,
         (unsigned)g_r[R_CTRL], (unsigned)g_r[R_RIS], (unsigned)g_r[R_MIS], (unsigned)g_r[R_ITCR],
         (unsigned)g_r[R_LOCK]);
  printf("WDOGREC:RESET_UPPER:%s:0x%08x:0x%08x:0x%08x:0x%08x\n", tag, (unsigned)g_r[R_CTRL],
         (unsigned)g_r[R_RIS], (unsigned)g_r[R_MIS], (unsigned)g_r[R_ITCR]);
  e += ck(V, "WDOGLOAD reset value", 0xFFFFFFFFu, g_r[R_LOAD]);
  e += ck(V, "WDOGVALUE reset value", 0xFFFFFFFFu, g_r[R_VAL1]);
  e += ck(V, "WDOGVALUE not counting (2000 cycles apart)", g_r[R_VAL1], g_r[R_VAL2]);
  e += ck(V, "WDOGCONTROL[1:0] reset value", 0u, g_r[R_CTRL] & 3u);
  e += ck(V, "WDOGRIS[0] reset value", 0u, g_r[R_RIS] & 1u);
  e += ck(V, "WDOGMIS[0] reset value", 0u, g_r[R_MIS] & 1u);
  e += ck(V, "WDOGITCR[0] reset value", 0u, g_r[R_ITCR] & 1u);
  e += ck(V, "WDOGLOCK reset value (unlocked)", 0u, g_r[R_LOCK]);
  return e;
}

static void pre_reset_record(const char *tag, uint32_t exp_load, uint32_t exp_ctl, uint32_t exp_itcr)
{
  int e = 0;
  uint32_t ld = wd_rd(WD_LOAD), ct = wd_rd(WD_CTRL), ri = wd_rd(WD_RIS), it = wd_rd(WD_ITCR);
  uint32_t lk = wd_rd(WD_LOCK);
  printf("WDOGREC:PRE_RESET:%s:0x%08x:0x%08x:0x%08x:0x%08x:0x%08x\n", tag, (unsigned)ld, (unsigned)ct,
         (unsigned)ri, (unsigned)it, (unsigned)lk);
  // Non-default state must really be in place, or the next boot's check is vacuous.
  e += ck(V, "pre-reset WDOGLOAD readback", exp_load, ld);
  e += ck(V, "pre-reset WDOGCONTROL[1:0]", exp_ctl, ct & 3u);
  e += ck(V, "pre-reset WDOGITCR[0]", exp_itcr, it & 1u);
  e += ck(V, "pre-reset WDOGLOCK locked", 1u, lk);
  if (e) {
    wd_quiesce();
    fail_stop("pre-reset state not programmed (no reset done)", e);
  }
}

int main(void)
{
  int errors = 0;
  uint32_t entry, st, t0;

  entry = rs_status();
  ref_start();
  read_first();                       // first watchdog accesses of this boot
  UartStdOutInit();
  printf("MegaSoC Watchdog warm reset values test (tc_wdog_warm_reset), vplan %s\n", V);
  printf("[%s] entry RESET_STATUS=0x%08x\n", V, (unsigned)entry);
  st = entry & RESET_STATUS_ALL_Msk;

  if (st == RESET_STATUS_SWRESET_Msk) {                       // boot 2
    printf("WDOGREC:RESET_STATUS_AT_BOOT:swreset:0x%08x\n", (unsigned)entry);
    errors = check_values("swreset");
    if (errors) fail_stop("watchdog values after SWRESET wrong", errors);
    cov(CP, "swreset_values");
    if (rs_clear(RESET_STATUS_ALL_Msk)) fail_stop("RESET_STATUS not cleared", 1);
    printf("[%s] SWRESET boot: arming WDOGLOAD=0x%x CONTROL=0x3, locked, no kick\n", V, (unsigned)L);
    wd_uart_drain();
    wd_wr(WD_LOAD, L);
    wd_wr(WD_CTRL, WD_INTEN | WD_RESEN);
    wd_wr(WD_LOCK, 0x00000001u);
    t0 = ref_now();
    pre_reset_record("wdog", L, WD_INTEN | WD_RESEN, 0u);
    wd_uart_drain();
    while ((uint32_t)(ref_now() - t0) < 4u * (L + 1u) + 100000u) { }
    fail_stop("no watchdog reset within 4*(L+1) cycles", 1);
  }
  if (st == RESET_STATUS_WDOG_Msk) {                          // boot 3
    printf("WDOGREC:RESET_STATUS_AT_BOOT:wdog:0x%08x\n", (unsigned)entry);
    errors = check_values("wdog");
    if (errors == 0) cov(CP, "wdog_reset_values");
    errors += ck(V, "RESET_STATUS W1C clear", 0u, (uint32_t)rs_clear(RESET_STATUS_ALL_Msk));
    ref_stop();
    printf("Total errors: %d\n", errors);
    if (errors == 0) { printf("[%s] PASS: POR, SWRESET and watchdog reset values\n", V);
                       printf("TEST PASSED\n"); TEST_PASS(); }
    else             { printf("TEST FAILED\n"); TEST_FAIL(); }
    while (1) { }
  }
  if ((st & RESET_STATUS_POR_Msk) &&
      !(st & (RESET_STATUS_SWRESET_Msk | RESET_STATUS_WDOG_Msk | RESET_STATUS_DBG_Msk))) {
    printf("WDOGREC:RESET_STATUS_AT_BOOT:por:0x%08x\n", (unsigned)entry);  // boot 1
    errors = check_values("por");
    if (errors) fail_stop("watchdog POR values wrong", errors);
    cov(CP, "por_values");
    wd_wr(WD_LOAD, POR_LOAD);
    wd_wr(WD_CTRL, WD_INTEN);                                 // counting, RESEN=0
    wd_wr(WD_ITOP, 0u);                                       // H1: ITOP=0 before ITCR=1
    wd_wr(WD_ITCR, 1u);
    wd_wr(WD_LOCK, 0x00000001u);
    pre_reset_record("swreset", POR_LOAD, WD_INTEN, 1u);
    if (rs_clear(RESET_STATUS_ALL_Msk)) fail_stop("RESET_STATUS not cleared", 1);
    printf("[%s] POR boot: RESET_REQ.SWRESET\n", V);
    wd_uart_drain();
    MEGASOC_RESETCTRL->RESET_REQ = RESET_REQ_SWRESET_Msk;
    ref_wait(1000000u);
    fail_stop("execution continued after RESET_REQ.SWRESET", 1);
  }
  fail_stop("unexpected entry RESET_STATUS", 1);
  return 0;
}
