//==============================================================================
// dtmr_warm_reset_tests.c -- MegaSoC CMSDK Dual Timer reset values after POR,
//                            SWRESET and watchdog reset (tc_dual_timer_warm_reset)
//
// Written 2026-11-23 (Dual-Timer 8-path close-out, Phase 4) by test-agent from
// verif/spec/megasoc_spec.md 5.10.3 (PRESETn row, bootloader row, Q3 reset
// list, reset path row), 5.4.3 reset-source row, 5.10.1 T7, 3.1 RESET_REQ/
// RESET_STATUS, 3.1.2, 5.3 (watchdog RESEN) and the contract
// dual_timer_programmers_model.reset_values. No RTL read.
//
// vplan: MEGASOC-DTMR-007 (dual_timer_reset_values_por_and_warm_reset)
//
// Boot detection (reused from cmsdk_uart_soft_reset_tests / wdog_resen_reset_tests):
// the reset controller's sticky RESET_STATUS cause register at main() entry.
//   boot 1, POR (PORESET set, no SW/WDOG/DBG bit): POR full list, Phase A SWRESET.
//   boot 2, exactly 0x01: Phase B checks, Phase A WDOG.   boot 3, exactly 0x02: Phase B, verdict.
// main() first reads, per timer, LOAD, VALUE, CONTROL, RIS, MIS, BGLOAD, VALUE
// (2nd read) and TIMERITCR, before any write or print (no boot code touches the
// dual timer, spec 5.10.3).
// POR: LOAD=0, VALUE=0xFFFFFFFF, CONTROL=0x20, RIS=0, MIS=0, BGLOAD=0; ITCR=0.
// Phase A: SPIs 73/74/75 enabled at the distributor (CPU IRQs masked, GICC at
//   reset), both timers LOAD=0x100, CONTROL=0xE2 (ENABLE|MODE|INTEN|SIZE); wait
//   RIS=1 on both and SPIs 73/74/75 pending (no INTCLR); leave counting; log
//   DTMRREC:PRE_RESET; RESET_STATUS W1C; SWRESET = RESET_REQ[0]; WDOG = watchdog
//   expiry with RESEN (WDOGCONTROL=INTEN|RESEN, WDOGLOAD=0x100), recorded as
//   DTMRREC:WDOG_RESET_SOURCE:WDOG_EXPIRY_RESEN.
// Phase B: RESET_STATUS == exactly the cause bit (W1C clears it); per timer
//   CONTROL=0x20, VALUE=0xFFFFFFFF twice (stopped), LOAD=0, BGLOAD=0, RIS=MIS=0;
//   then GICD_CTLR + SPIs 73-75 re-enabled (the GIC is reset by these causes too)
//   and 100 consecutive ISPENDR reads must show 73, 74, 75 clear.
// Markers: DTMRCOV:RESET:{por_full_values,swreset_values,wdog_values}:<TIMER1|TIMER2>,
//          DTMRCOV:RESET:{por_itcr_zero,swreset_spis_not_pending,wdog_spis_not_pending}:BOTH
// Records: DTMRREC:PRE_RESET:<inst>:<control>:<ris>:<mis>:<spi_pending>,
//          DTMRREC:PRE_RESET_SPI75:BOTH:<p>, DTMRREC:WDOG_RESET_SOURCE:WDOG_EXPIRY_RESEN
// Expected sim length: 3 boots (~5 ms each to main) + < 0.5 ms per phase.
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "megasoc_resetctrl.h"
#include "CMSDK.h"
#include "irq.h"
#include "tmr_common.h"

#define V "MEGASOC-DTMR-007"

#define PRE_LOAD      0x100u
#define WDOG_LOAD_RES 0x100u
#define SPIN_NO_RESET 4000000u
#define POLL_TIMEOUT  200000u
#define CTRL_RUN      (DT_ENABLE | DT_MODE | DT_INTEN | DT_SIZE32)   // 0xE2

enum { CAUSE_SW = 0, CAUSE_WDOG = 1 };
enum { R_LOAD = 0, R_VAL1, R_CTRL, R_RIS, R_MIS, R_BG, R_VAL2, R_N };

static uint32_t g_r[2][R_N];
static uint32_t g_itcr;

static void spin(uint32_t n) { volatile uint32_t k; for (k = 0; k < n; k++) { } }

static void fail_and_stop(const char *why, int errors)
{
  printf("[%s] FAIL: %s\n", V, why);
  printf("Total number of dual timer warm reset errors: %d\n", errors ? errors : 1);
  printf("TEST FAILED\n");
  TEST_FAIL();
  while (1) { }
}

static int clear_status(uint32_t mask)
{
  uint32_t n;
  MEGASOC_RESETCTRL->RESET_STATUS = mask;
  for (n = 0; n < POLL_TIMEOUT; n++)
    if ((MEGASOC_RESETCTRL->RESET_STATUS & mask) == 0u) return 0;
  return 1;
}

static void gic_setup_spis(void)
{
  disable_irq();
  wr32(GICD_BASE + GICD_CTLR_OFF, 0x1u);
  gic_enable(DT_SPI(0));
  gic_enable(DT_SPI(1));
  gic_enable(DT_SPI_C);
}

static int check_values(int i, const char *cause, int por)
{
  int e = 0;
  const char *n = DT_NAME(i);
  printf("[%s] %s after %s: LOAD=0x%x VALUE=0x%x/0x%x BGLOAD=0x%x\n", V, n, cause,
         (unsigned)g_r[i][R_LOAD], (unsigned)g_r[i][R_VAL1], (unsigned)g_r[i][R_VAL2],
         (unsigned)g_r[i][R_BG]);
  printf("[%s] %s after %s: CTRL=0x%x RIS=0x%x MIS=0x%x\n", V, n, cause,
         (unsigned)g_r[i][R_CTRL], (unsigned)g_r[i][R_RIS], (unsigned)g_r[i][R_MIS]);
  e += ck(V, n, "LOAD reset value", 0u, g_r[i][R_LOAD]);
  e += ck(V, n, "VALUE reset value", 0xFFFFFFFFu, g_r[i][R_VAL1]);
  e += ck(V, n, "CONTROL reset value", DT_CTRL_RST, g_r[i][R_CTRL]);
  e += ck(V, n, "RIS reset value", 0u, g_r[i][R_RIS]);
  e += ck(V, n, "MIS reset value", 0u, g_r[i][R_MIS]);
  e += ck(V, n, "BGLOAD reset value", 0u, g_r[i][R_BG]);
  if (!por)
    e += ck(V, n, "VALUE 2nd read (counter stopped)", 0xFFFFFFFFu, g_r[i][R_VAL2]);
  return e;
}

static void phase_a(int cause)
{
  int i;
  uint32_t n, ok, ctrl[2], ris[2], mis[2], spi[2], spic;

  printf("[%s] Phase-A for %s: start both timers, pend SPI 73/74/75, then reset\n", V,
         cause == CAUSE_SW ? "SWRESET" : "watchdog reset");
  gic_setup_spis();
  for (i = 0; i < 2; i++) dt_stop(i);
  gic_clrpend_setup_only(DT_SPI(0));      // baseline only, before the stimulus
  gic_clrpend_setup_only(DT_SPI(1));
  gic_clrpend_setup_only(DT_SPI_C);
  for (i = 0; i < 2; i++) {
    dt_wr(i, DT_LOAD, PRE_LOAD);
    dt_wr(i, DT_CTRL, CTRL_RUN);
  }
  for (i = 0; i < 2; i++) {
    ok = 0;
    for (n = 0; n < POLL_TIMEOUT; n++)
      if (dt_rd(i, DT_RIS) & 1u) { ok = 1; break; }
    if (!ok) fail_and_stop("RIS never set before the reset (no reset done)", 1);
    if (!gic_wait(DT_SPI(i), 1u, GIC_POLL_READS))
      fail_and_stop("SPI 73/74 not pending before the reset (no reset done)", 1);
  }
  if (!gic_wait(DT_SPI_C, 1u, GIC_POLL_READS))
    fail_and_stop("SPI 75 not pending before the reset (no reset done)", 1);
  for (i = 0; i < 2; i++) {
    ctrl[i] = dt_rd(i, DT_CTRL);
    ris[i] = dt_rd(i, DT_RIS);
    mis[i] = dt_rd(i, DT_MIS);
    spi[i] = gic_pend(DT_SPI(i));
  }
  spic = gic_pend(DT_SPI_C);
  for (i = 0; i < 2; i++)
    printf("DTMRREC:PRE_RESET:%s:0x%x:%u:%u:%u\n", DT_NAME(i), (unsigned)ctrl[i],
           (unsigned)(ris[i] & 1u), (unsigned)(mis[i] & 1u), (unsigned)spi[i]);
  printf("DTMRREC:PRE_RESET_SPI75:BOTH:%u\n", (unsigned)spic);
  for (i = 0; i < 2; i++)
    if ((ctrl[i] & 0xFFu) != CTRL_RUN || !(ris[i] & 1u) || !(mis[i] & 1u) || !spi[i])
      fail_and_stop("pre-reset state not running+pending (no reset done)", 1);
  if (!spic) fail_and_stop("pre-reset SPI 75 not pending (no reset done)", 1);
  for (i = 0; i < 2; i++)
    if (!(dt_rd(i, DT_MIS) & 1u) || !gic_pend(DT_SPI(i)))
      fail_and_stop("pre-reset MIS/SPI dropped without INTCLR (no reset done)", 1);

  if (clear_status(RESET_STATUS_ALL_Msk))
    fail_and_stop("RESET_STATUS not cleared before the request", 1);

  if (cause == CAUSE_SW) {
    printf("[%s] Phase-A: RESET_REQ.SWRESET\n", V);
    MEGASOC_RESETCTRL->RESET_REQ = RESET_REQ_SWRESET_Msk;
    spin(SPIN_NO_RESET);
    fail_and_stop("execution continued after RESET_REQ.SWRESET", 1);
  }
  printf("DTMRREC:WDOG_RESET_SOURCE:WDOG_EXPIRY_RESEN\n");
  printf("[%s] Phase-A: watchdog INTEN|RESEN, WDOGLOAD=0x%x, no WDOGINTCLR\n", V,
         (unsigned)WDOG_LOAD_RES);
  CMSDK_WDOG->WDOGCONTROL = 0x0u;
  CMSDK_WDOG->WDOGINTCLR  = 1u;
  CMSDK_WDOG->WDOGLOAD    = WDOG_LOAD_RES;
  CMSDK_WDOG->WDOGCONTROL = CMSDK_WDOG_CONTROL_INTEN_Msk | CMSDK_WDOG_CONTROL_RESEN_Msk;
  spin(SPIN_NO_RESET);
  fail_and_stop("no watchdog reset within the wait", 1);
}

static int phase_b(uint32_t entry, uint32_t cause_msk, const char *cause, const char *tag)
{
  int e = 0, ev, i, okp;
  printf("[%s] Phase-B after %s: entry RESET_STATUS=0x%08x\n", V, cause, (unsigned)entry);
  e += ck(V, "RESETCTRL", "RESET_STATUS = exactly the cause bit", cause_msk,
          entry & RESET_STATUS_ALL_Msk);
  e += ck(V, "RESETCTRL", "RESET_STATUS cause bit W1C clear", 0u,
          (uint32_t)clear_status(cause_msk));
  for (i = 0; i < 2; i++) {
    ev = check_values(i, cause, 0);
    if (ev == 0) printf("DTMRCOV:RESET:%s_values:%s\n", tag, DT_NAME(i));
    e += ev;
  }
  gic_setup_spis();
  okp = gic_stays(DT_SPI(0), 0u, GIC_POLL_READS);
  okp &= gic_stays(DT_SPI(1), 0u, GIC_POLL_READS);
  okp &= gic_stays(DT_SPI_C, 0u, GIC_POLL_READS);
  e += ck_true(V, "BOTH", "SPI 73/74/75 pending after reboot + distributor re-enable", okp);
  if (okp) printf("DTMRCOV:RESET:%s_spis_not_pending:BOTH\n", tag);
  gic_disable(DT_SPI(0));
  gic_disable(DT_SPI(1));
  gic_disable(DT_SPI_C);
  return e;
}

int main(void)
{
  int errors = 0, i, ev;
  uint32_t entry, st;

  // FIRST: dual-timer registers before any write or print.
  for (i = 0; i < 2; i++) {
    g_r[i][R_LOAD] = dt_rd(i, DT_LOAD);
    g_r[i][R_VAL1] = dt_rd(i, DT_VALUE);
    g_r[i][R_CTRL] = dt_rd(i, DT_CTRL);
    g_r[i][R_RIS] = dt_rd(i, DT_RIS);
    g_r[i][R_MIS] = dt_rd(i, DT_MIS);
    g_r[i][R_BG] = dt_rd(i, DT_BGLOAD);
    g_r[i][R_VAL2] = dt_rd(i, DT_VALUE);
  }
  g_itcr = rd32(DUALTIMER_BASE + DT_ITCR);
  entry = MEGASOC_RESETCTRL->RESET_STATUS;

  UartStdOutInit();
  printf("MegaSoC CMSDK Dual Timer warm reset test (tc_dual_timer_warm_reset), vplan %s\n", V);
  printf("[%s] entry RESET_STATUS=0x%08x\n", V, (unsigned)entry);
  st = entry & RESET_STATUS_ALL_Msk;

  if (st == RESET_STATUS_SWRESET_Msk) {                 // boot 2
    errors = phase_b(entry, RESET_STATUS_SWRESET_Msk, "SWRESET", "swreset");
    if (errors) fail_and_stop("checks after SWRESET failed", errors);
    phase_a(CAUSE_WDOG);                                // does not return
  }
  if (st == RESET_STATUS_WDOG_Msk) {                    // boot 3
    errors = phase_b(entry, RESET_STATUS_WDOG_Msk, "WDOGRESET", "wdog");
    printf("Total number of dual timer warm reset errors: %d\n", errors);
    if (errors == 0) { printf("TEST PASSED\n"); TEST_PASS(); }
    else             { printf("TEST FAILED\n"); TEST_FAIL(); }
    while (1) { }
  }
  if ((st & RESET_STATUS_POR_Msk) &&
      !(st & (RESET_STATUS_SWRESET_Msk | RESET_STATUS_WDOG_Msk | RESET_STATUS_DBG_Msk))) {
    for (i = 0; i < 2; i++) {                           // boot 1
      ev = check_values(i, "POR", 1);
      if (ev == 0) printf("DTMRCOV:RESET:por_full_values:%s\n", DT_NAME(i));
      errors += ev;
    }
    ev = ck(V, "BOTH", "TIMERITCR[0] POR value", 0u, g_itcr & 1u);
    printf("[%s] POR TIMERITCR=0x%x\n", V, (unsigned)g_itcr);
    if (ev == 0) printf("DTMRCOV:RESET:por_itcr_zero:BOTH\n");
    errors += ev;
    if (errors) fail_and_stop("POR values wrong", errors);
    phase_a(CAUSE_SW);                                  // does not return
  }
  fail_and_stop("unexpected entry RESET_STATUS", 1);
  return 0;
}
