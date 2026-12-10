//==============================================================================
// wdog_no_reset_tests.c -- MegaSoC CMSDK APB watchdog negative reset checks:
//                          a kicked watchdog or RESEN without INTEN never
//                          resets the chip (tc_wdog_no_reset)
//
// Written 2026-11-24 (Watchdog 8-path close-out, Phase 3, test-agent) from
// verif/spec/megasoc_spec.md 5.3.1 W3 (RESEN without INTEN cannot reset),
// W5 (a kick before the second zero prevents WDOGRES), 5.3.3 H4, reset row,
// 3.1 RESET_STATUS. No RTL read.
//
// vplan: MEGASOC-WDOG-008 (wdog_no_reset_when_kicked_or_inten0)
//
// Single boot. Entry RESET_STATUS[4:0] must be exactly 0x10 (POR only); any
// boot with WDOG=1 or SWRESET=1 (an unexpected reset / reboot) prints FAIL
// and stops. WDOGLOAD = L (default 0x8000, H4). Elapsed SYS_CLK cycles from
// TIMER0 (counts PCLK).
//  a1 kick_before_expiry_no_reset: CONTROL=0x3; WDOGINTCLR whenever VALUE
//     < L/4 (RIS[0] must read 0 at every kick); >= 6 kicks and >= 4*(L+1) cycles.
//  a2 kick_after_first_expiry_no_reset: CONTROL=0x3; per period wait RIS[0]=1,
//     kick at once, RIS[0] reads 0; 4 periods.
//  b  resen_inten0_no_reset: WDOGINTCLR, CONTROL=0x2; wait 4*(L+1) cycles;
//     VALUE unchanged, RIS[0]=0.
// Each sub-test ends with CONTROL=0 and RESET_STATUS.WDOG=0 read in this boot.
// No printf inside a sub-test (results latched).
// Markers: WDOGCOV:NO_RESET:{kick_before_expiry_no_reset,
//          kick_after_first_expiry_no_reset,resen_inten0_no_reset}
// Record:  WDOGREC:NO_RESET_RUN:<bin>:<load>:<kicks>:<elapsed>
// Knobs: TEST_VERBOSITY=1, WDOG_NR_LOAD=<L>. Expected sim: boot + ~4 ms.
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "wdog_common.h"

#define V   "MEGASOC-WDOG-008"
#define CP  "NO_RESET"

#ifndef WDOG_NR_LOAD
#define WDOG_NR_LOAD 0x00008000u
#endif
#define L WDOG_NR_LOAD

static void fail_stop(const char *why)
{
  wd_wr(WD_CTRL, 0u);
  printf("[%s] FAIL: %s\n", V, why);
  printf("Total errors: 1\n");
  printf("TEST FAILED\n");
  TEST_FAIL();
  while (1) { }
}

static int end_subtest(const char *bin, uint32_t kicks, uint32_t elapsed, int e)
{
  uint32_t st;
  wd_wr(WD_CTRL, 0u);
  st = rs_status();
  printf("WDOGREC:NO_RESET_RUN:%s:0x%x:%u:%u\n", bin, (unsigned)L, (unsigned)kicks, (unsigned)elapsed);
  e += ck(V, "WDOGCONTROL reads 0 at sub-test end", 0u, wd_rd(WD_CTRL) & 3u);
  e += ck(V, "RESET_STATUS.WDOG = 0 in this boot", 0u, st & RESET_STATUS_WDOG_Msk);
  e += ck(V, "RESET_STATUS.SWRESET = 0 in this boot", 0u, st & RESET_STATUS_SWRESET_Msk);
  if (e == 0) {
    printf("[%s] PASS %s\n", V, bin);
    cov(CP, bin);
  }
  return e;
}

static int sub_a1(void)
{
  int e = 0;
  uint32_t t0, el = 0, kicks = 0, late = 0;
  wd_wr(WD_INTCLR, 1u);
  wd_wr(WD_LOAD, L);
  wd_wr(WD_CTRL, WD_INTEN | WD_RESEN);
  t0 = ref_now();
  while (1) {
    el = ref_now() - t0;
    if (kicks >= 6u && el >= 4u * (L + 1u)) break;
    if (el > 32u * (L + 1u)) break;
    if (wd_rd(WD_VALUE) < L / 4u) {
      if (wd_rd(WD_RIS) & 1u) late++;
      wd_wr(WD_INTCLR, 1u);
      kicks++;
    }
  }
  e += ck(V, "a1 RIS[0] read 0 at every kick (kicked before the first zero)", 0u, late);
  e += ck_true(V, "a1 >= 6 kicks and >= 4*(L+1) cycles", kicks >= 6u && el >= 4u * (L + 1u));
  return end_subtest("kick_before_expiry_no_reset", kicks, el, e);
}

static int sub_a2(void)
{
  int e = 0;
  uint32_t t0, tp, el, p, kicks = 0, miss = 0, still = 0;
  wd_wr(WD_INTCLR, 1u);
  wd_wr(WD_LOAD, L);
  wd_wr(WD_CTRL, WD_INTEN | WD_RESEN);
  t0 = ref_now();
  for (p = 0; p < 4u; p++) {
    int got = 0;
    tp = ref_now();
    while ((uint32_t)(ref_now() - tp) < 2u * (L + 1u))
      if (wd_rd(WD_RIS) & 1u) { got = 1; break; }
    if (!got) { miss++; break; }
    wd_wr(WD_INTCLR, 1u);                 // before the second zero (W5)
    kicks++;
    if (wd_rd(WD_RIS) & 1u) still++;
  }
  el = ref_now() - t0;
  e += ck(V, "a2 first expiry seen in every period", 0u, miss);
  e += ck(V, "a2 periods", 4u, kicks);
  e += ck(V, "a2 RIS[0] reads 0 after each kick", 0u, still);
  return end_subtest("kick_after_first_expiry_no_reset", kicks, el, e);
}

static int sub_b(void)
{
  int e = 0;
  uint32_t t0, v0, v1, ris, el;
  wd_wr(WD_INTCLR, 1u);
  wd_wr(WD_LOAD, L);
  wd_wr(WD_CTRL, WD_RESEN);              // RESEN=1, INTEN=0
  t0 = ref_now();
  v0 = wd_rd(WD_VALUE);
  ref_wait(4u * (L + 1u));
  v1 = wd_rd(WD_VALUE);
  ris = wd_rd(WD_RIS);
  el = ref_now() - t0;
  e += ck(V, "b WDOGCONTROL = 0x2 during the wait", WD_RESEN, wd_rd(WD_CTRL) & 3u);
  e += ck(V, "b VALUE unchanged (counter stopped, INTEN=0)", v0, v1);
  e += ck(V, "b WDOGRIS[0] = 0 (no expiry)", 0u, ris & 1u);
  return end_subtest("resen_inten0_no_reset", 0u, el, e);
}

int main(void)
{
  int errors = 0;
  uint32_t entry = rs_status();

  UartStdOutInit();
  printf("MegaSoC Watchdog no-reset negative test (tc_wdog_no_reset), vplan %s\n", V);
  printf("[%s] entry RESET_STATUS=0x%08x L=0x%x\n", V, (unsigned)entry, (unsigned)L);
  if ((entry & RESET_STATUS_ALL_Msk) != RESET_STATUS_POR_Msk)
    fail_stop("entry RESET_STATUS is not POR-only: an unexpected reset/reboot happened");

  ref_start();
  wd_quiesce();
  gic_disable(WD_SPI);

  errors += sub_a1();
  errors += sub_a2();
  errors += sub_b();

  wd_quiesce();
  wd_wr(WD_LOAD, 0xFFFFFFFFu);
  ref_stop();
  errors += ck(V, "final RESET_STATUS still POR-only", RESET_STATUS_POR_Msk, rs_status() & RESET_STATUS_ALL_Msk);

  printf("Total errors: %d\n", errors);
  if (errors == 0) { printf("TEST PASSED\n"); TEST_PASS(); }
  else             { printf("TEST FAILED\n"); TEST_FAIL(); }
  while (1) { }
  return 0;
}
