//==============================================================================
// timer_warm_reset_tests.c -- MegaSoC CMSDK Timer TIMER0/TIMER1 reset values
//                             after POR, SWRESET and watchdog reset
//                             (tc_timer_warm_reset)
//
// Written 2026-11-23 (Timer 8-path close-out, Phase 4) by test-agent from
// verif/spec/megasoc_spec.md 5.4 reset bullet, 5.4.1 Table 4-4 reset column,
// 5.4.3 (PRESETn row, reset-source row, bootloader row, Q3 reset list, reset
// path row), 3.1 RESET_REQ/RESET_STATUS, 3.1.2, 5.3 (watchdog RESEN) and the
// contract timer_programmers_model.reset_values. No RTL read.
//
// vplan: MEGASOC-TIMER-007 (timer_reset_values_por_and_warm_reset)
//
// Boot detection (reused from cmsdk_uart_soft_reset_tests / wdog_resen_reset_tests):
// the reset controller's sticky RESET_STATUS cause register, read at main()
// entry. Phase A clears it (W1C) before requesting the next reset.
//   boot 1, POR (PORESET set, no SW/WDOG/DBG bit): POR checks, Phase A cause SWRESET.
//   boot 2, exactly 0x01 (SWRESET): Phase B checks, Phase A cause WDOG.
//   boot 3, exactly 0x02 (WDOG):    Phase B checks, verdict.
// The first thing main() does is read CTRL, VALUE (twice), RELOAD, INTSTATUS
// of both timers (the bootloader and UartStdOutInit write no timer, 5.4.3).
//
// Phase A (both timers): SPI 71/72 enabled at the distributor (CPU IRQs masked,
//   GICC left at reset: no handler can acknowledge), RELOAD=VALUE=0x100,
//   CTRL=IRQEN|EN; wait INTSTATUS[0]=1 and SPI 71/72 pending; leave counting,
//   no INTCLEAR; log TIMERREC:PRE_RESET; RESET_STATUS W1C; then the reset:
//   SWRESET = RESET_REQ[0]=1; WDOG = real watchdog expiry with RESEN
//   (WDOGCONTROL=INTEN|RESEN, WDOGLOAD=0x100, no WDOGINTCLR) -- recorded as
//   TIMERREC:WDOG_RESET_SOURCE:WDOG_EXPIRY_RESEN.
// Phase B: RESET_STATUS == exactly the cause bit (W1C clears it); CTRL/VALUE/
//   RELOAD/INTSTATUS == 0 on both, VALUE read twice equal. Then, because the GIC
//   is also reset by these causes (spec 3.1 / 6.2), the test re-enables
//   GICD_CTLR and SPI 71/72 at the distributor (same set-up as Phase A, where
//   the SPIs were seen pending) and requires 100 consecutive ISPENDR reads with
//   the bit clear: a still-high level output would re-pend the level SPI.
// Markers: TIMERCOV:RESET:{por_values,swreset_values,swreset_spi_not_pending,
//          wdog_values,wdog_spi_not_pending}:<TIMER0|TIMER1>
// Records: TIMERREC:PRE_RESET:<inst>:<ctrl>:<value>:<intstatus>:<spi_pending>,
//          TIMERREC:WDOG_RESET_SOURCE:WDOG_EXPIRY_RESEN.
// Expected sim length: 3 boots (~5 ms each to main) + < 0.5 ms per phase.
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "megasoc_resetctrl.h"
#include "CMSDK.h"
#include "irq.h"
#include "tmr_common.h"

#define V "MEGASOC-TIMER-007"

#define PRE_RELOAD    0x100u
#define WDOG_LOAD_RES 0x100u
#define SPIN_NO_RESET 4000000u
#define POLL_TIMEOUT  200000u

enum { CAUSE_SW = 0, CAUSE_WDOG = 1 };
enum { R_CTRL = 0, R_VAL1, R_VAL2, R_RELOAD, R_INT, R_N };

static uint32_t g_r[2][R_N];   // registers at main() entry, before any write

static void spin(uint32_t n) { volatile uint32_t k; for (k = 0; k < n; k++) { } }

static void fail_and_stop(const char *why, int errors)
{
  printf("[%s] FAIL: %s\n", V, why);
  printf("Total number of timer warm reset errors: %d\n", errors ? errors : 1);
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
  int i;
  disable_irq();
  wr32(GICD_BASE + GICD_CTLR_OFF, 0x1u);
  for (i = 0; i < 2; i++) gic_enable(T_SPI(i));
}

// All four registers at their Table 4-4 reset value; VALUE read twice equal.
static int check_values(int i, const char *cause, int check_stopped)
{
  int e = 0;
  const char *n = T_NAME(i);
  printf("[%s] %s after %s: CTRL=0x%x VALUE=0x%x/0x%x RELOAD=0x%x INTSTATUS=0x%x\n", V, n,
         cause, (unsigned)g_r[i][R_CTRL], (unsigned)g_r[i][R_VAL1], (unsigned)g_r[i][R_VAL2],
         (unsigned)g_r[i][R_RELOAD], (unsigned)g_r[i][R_INT]);
  e += ck(V, n, "CTRL reset value", 0u, g_r[i][R_CTRL]);
  e += ck(V, n, "VALUE reset value", 0u, g_r[i][R_VAL1]);
  e += ck(V, n, "RELOAD reset value", 0u, g_r[i][R_RELOAD]);
  e += ck(V, n, "INTSTATUS reset value", 0u, g_r[i][R_INT]);
  if (check_stopped)
    e += ck(V, n, "VALUE 2nd read equal (counter stopped)", g_r[i][R_VAL1], g_r[i][R_VAL2]);
  return e;
}

static void phase_a(int cause)
{
  int i;
  uint32_t ok, ctrl[2], val[2], ist[2], spi[2];

  printf("[%s] Phase-A for %s: start both timers, pend SPI 71/72, then reset\n", V,
         cause == CAUSE_SW ? "SWRESET" : "watchdog reset");
  gic_setup_spis();
  for (i = 0; i < 2; i++) {
    t_stop(i);
    gic_clrpend_setup_only(T_SPI(i));     // baseline only, before the stimulus
    t_wr(i, T_RELOAD, PRE_RELOAD);
    t_wr(i, T_VALUE, PRE_RELOAD);
    t_wr(i, T_CTRL, T_IRQEN | T_EN);
  }
  for (i = 0; i < 2; i++) {
    uint32_t n;
    ok = 0;
    for (n = 0; n < POLL_TIMEOUT; n++)
      if (t_rd(i, T_INT) & 1u) { ok = 1; break; }
    if (!ok) fail_and_stop("INTSTATUS[0] never set before the reset (no reset done)", 1);
    if (!gic_wait(T_SPI(i), 1u, GIC_POLL_READS))
      fail_and_stop("SPI not pending before the reset (no reset done)", 1);
  }
  // Pre-reset state, both still counting (no INTCLEAR)
  for (i = 0; i < 2; i++) {
    ctrl[i] = t_rd(i, T_CTRL);
    val[i] = t_rd(i, T_VALUE);
    ist[i] = t_rd(i, T_INT);
    spi[i] = gic_pend(T_SPI(i));
  }
  for (i = 0; i < 2; i++)
    printf("TIMERREC:PRE_RESET:%s:0x%x:0x%x:0x%x:%u\n", T_NAME(i), (unsigned)ctrl[i],
           (unsigned)val[i], (unsigned)ist[i], (unsigned)spi[i]);
  for (i = 0; i < 2; i++)
    if ((ctrl[i] & 0xFu) != (T_IRQEN | T_EN) || !(ist[i] & 1u) || !spi[i])
      fail_and_stop("pre-reset state not running+pending (no reset done)", 1);
  // Still pending after the prints (level held until INTCLEAR, T1)
  for (i = 0; i < 2; i++)
    if (!(t_rd(i, T_INT) & 1u) || !gic_pend(T_SPI(i)))
      fail_and_stop("pre-reset INTSTATUS/SPI dropped without INTCLEAR (no reset done)", 1);

  if (clear_status(RESET_STATUS_ALL_Msk))
    fail_and_stop("RESET_STATUS not cleared before the request", 1);

  if (cause == CAUSE_SW) {
    printf("[%s] Phase-A: RESET_REQ.SWRESET\n", V);
    MEGASOC_RESETCTRL->RESET_REQ = RESET_REQ_SWRESET_Msk;
    spin(SPIN_NO_RESET);
    fail_and_stop("execution continued after RESET_REQ.SWRESET", 1);
  }
  printf("TIMERREC:WDOG_RESET_SOURCE:WDOG_EXPIRY_RESEN\n");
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
  int e = 0, ev, i;
  printf("[%s] Phase-B after %s: entry RESET_STATUS=0x%08x\n", V, cause, (unsigned)entry);
  e += ck(V, "RESETCTRL", "RESET_STATUS = exactly the cause bit", cause_msk,
          entry & RESET_STATUS_ALL_Msk);
  e += ck(V, "RESETCTRL", "RESET_STATUS cause bit W1C clear", 0u,
          (uint32_t)clear_status(cause_msk));
  for (i = 0; i < 2; i++) {
    ev = check_values(i, cause, 1);
    if (ev == 0) printf("TIMERCOV:RESET:%s_values:%s\n", tag, T_NAME(i));
    e += ev;
  }
  // GIC was reset too: re-enable, then the level SPI must not re-pend.
  gic_setup_spis();
  for (i = 0; i < 2; i++) {
    int okp = gic_stays(T_SPI(i), 0u, GIC_POLL_READS);
    e += ck_true(V, T_NAME(i), "SPI pending after reboot + distributor re-enable", okp);
    if (okp) printf("TIMERCOV:RESET:%s_spi_not_pending:%s\n", tag, T_NAME(i));
  }
  for (i = 0; i < 2; i++) gic_disable(T_SPI(i));
  return e;
}

int main(void)
{
  int errors = 0, i;
  uint32_t entry, st;

  // FIRST: timer registers before any write or print.
  for (i = 0; i < 2; i++) {
    g_r[i][R_CTRL] = t_rd(i, T_CTRL);
    g_r[i][R_VAL1] = t_rd(i, T_VALUE);
    g_r[i][R_RELOAD] = t_rd(i, T_RELOAD);
    g_r[i][R_INT] = t_rd(i, T_INT);
    g_r[i][R_VAL2] = t_rd(i, T_VALUE);
  }
  entry = MEGASOC_RESETCTRL->RESET_STATUS;

  UartStdOutInit();
  printf("MegaSoC CMSDK Timer warm reset test (tc_timer_warm_reset), vplan %s\n", V);
  printf("[%s] entry RESET_STATUS=0x%08x\n", V, (unsigned)entry);
  st = entry & RESET_STATUS_ALL_Msk;

  if (st == RESET_STATUS_SWRESET_Msk) {                 // boot 2
    errors = phase_b(entry, RESET_STATUS_SWRESET_Msk, "SWRESET", "swreset");
    if (errors) fail_and_stop("checks after SWRESET failed", errors);
    phase_a(CAUSE_WDOG);                                // does not return
  }
  if (st == RESET_STATUS_WDOG_Msk) {                    // boot 3
    errors = phase_b(entry, RESET_STATUS_WDOG_Msk, "WDOGRESET", "wdog");
    printf("Total number of timer warm reset errors: %d\n", errors);
    if (errors == 0) { printf("TEST PASSED\n"); TEST_PASS(); }
    else             { printf("TEST FAILED\n"); TEST_FAIL(); }
    while (1) { }
  }
  if ((st & RESET_STATUS_POR_Msk) &&
      !(st & (RESET_STATUS_SWRESET_Msk | RESET_STATUS_WDOG_Msk | RESET_STATUS_DBG_Msk))) {
    for (i = 0; i < 2; i++) {                           // boot 1
      int ev = check_values(i, "POR", 0);
      if (ev == 0) printf("TIMERCOV:RESET:por_values:%s\n", T_NAME(i));
      errors += ev;
    }
    if (errors) fail_and_stop("POR values wrong", errors);
    phase_a(CAUSE_SW);                                  // does not return
  }
  fail_and_stop("unexpected entry RESET_STATUS", 1);
  return 0;
}
