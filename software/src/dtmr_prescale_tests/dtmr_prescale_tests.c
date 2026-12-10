//==============================================================================
// dtmr_prescale_tests.c -- MegaSoC CMSDK Dual Timer PRESCALE rates /1, /16,
//                          /256 (tc_dual_timer_prescale)
//
// Written 2026-11-23 (Dual-Timer 8-path close-out, Phase 4) by test-agent from
// verif/spec/megasoc_spec.md 5.10 PRESCALE row (corrected 2026-11-23), 5.10.1
// T1/T8/T10 and A21 answer (11 UNDEFINED, never written), 5.10.2 C1, 5.10.3
// (TIMCLK = PCLK, TIMCLKEN tied 1), and the contract
// dual_timer_programmers_model.mode_semantics.prescale / config_change_rule.
// No RTL read.
//
// vplan: MEGASOC-DTMR-010 (dual_timer_prescale_rates)
//
// Per timer, 32-bit, INTEN=0, for PRESCALE = 00, 01, 10 in turn (field changed
// only with ENABLE=0): LOAD=0xFFFFFFFF, ENABLE=1, v0=VALUE, wait a fixed
// interval W = 32768 PCLK (= 256 x 128, so /256 sees >= 128 ticks; the same
// wait loop for all three settings, timed on TIMER0 counting PCLK), v1=VALUE,
// ENABLE=0; delta = v0 - v1.
// Asserts: delta(00) > 0; delta(00)/delta(01) in 16 +/- 10 %;
//          delta(00)/delta(10) in 256 +/- 10 %.
// Markers: DTMRCOV:MODE:{prescale_div1,prescale_div16,prescale_div256}:<TIMER1|TIMER2>
// Record:  DTMRREC:PRESCALE_DELTA:<TIMER1|TIMER2>:<00|01|10>:<delta>
// Expected sim length: 6 x 32768 PCLK plus overhead, about 2.5 ms.
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "tmr_common.h"

#define V "MEGASOC-DTMR-010"
#define W_PCLK 32768u

static const char *k_pre[3] = { "00", "01", "10" };

static uint32_t measure(int i, uint32_t pre)
{
  uint32_t c = DT_SIZE32 | (pre << 2), v0, v1;     // INTEN=0, MODE=0, ONESHOT=0
  dt_wr(i, DT_CTRL, c);                             // ENABLE=0 while PRESCALE changes
  dt_wr(i, DT_LOAD, 0xFFFFFFFFu);
  dt_wr(i, DT_CTRL, c | DT_ENABLE);
  v0 = dt_rd(i, DT_VALUE);
  ref_wait(W_PCLK);
  v1 = dt_rd(i, DT_VALUE);
  dt_wr(i, DT_CTRL, c);
  return v0 - v1;
}

// ratio = a/b within target +/- 10 %  <=>  0.9*t*b <= a <= 1.1*t*b
static int ratio_ok(uint32_t a, uint32_t b, uint32_t t)
{
  uint64_t A = (uint64_t)a * 10u, B = (uint64_t)b * t;
  if (b == 0u) return 0;
  return (A >= B * 9u) && (A <= B * 11u);
}

static int run_instance(int i)
{
  int e = 0;
  uint32_t d[3], p;
  const char *n = DT_NAME(i);

  printf("[%s] === %s (W=%u PCLK) ===\n", V, n, (unsigned)W_PCLK);
  dt_stop(i);
  for (p = 0; p < 3u; p++) d[p] = measure(i, p);
  for (p = 0; p < 3u; p++)
    printf("DTMRREC:PRESCALE_DELTA:%s:%s:%u\n", n, k_pre[p], (unsigned)d[p]);

  if (d[0] > 0u) printf("DTMRCOV:MODE:prescale_div1:%s\n", n);
  else e += ck_true(V, n, "delta(00) > 0", 0);

  if (d[0] > 0u && ratio_ok(d[0], d[1], 16u)) printf("DTMRCOV:MODE:prescale_div16:%s\n", n);
  else {
    printf("[%s] %s delta00=%u delta01=%u: ratio not 16 +/- 10%%\n", V, n, (unsigned)d[0],
           (unsigned)d[1]);
    e++;
  }
  if (d[0] > 0u && ratio_ok(d[0], d[2], 256u)) printf("DTMRCOV:MODE:prescale_div256:%s\n", n);
  else {
    printf("[%s] %s delta00=%u delta10=%u: ratio not 256 +/- 10%%\n", V, n, (unsigned)d[0],
           (unsigned)d[2]);
    e++;
  }
  dt_stop(i);
  dt_wr(i, DT_LOAD, 0u);
  printf("[%s] %s errors: %d\n", V, n, e);
  return e;
}

int main(void)
{
  int errors = 0;
  UartStdOutInit();
  printf("MegaSoC CMSDK Dual Timer prescale rate test, vplan %s\n", V);
  printf("spec_ref: megasoc_spec.md 5.10 PRESCALE row, 5.10.1 T8, A21 (11 never written)\n");

  gic_disable(DT_SPI(0));
  gic_disable(DT_SPI(1));
  gic_disable(DT_SPI_C);
  ref_start();

  errors += run_instance(0);
  errors += run_instance(1);

  ref_stop();
  printf("Total number of dual timer prescale errors: %d\n", errors);
  if (errors == 0) { printf("TEST PASSED\n"); TEST_PASS(); }
  else             { printf("TEST FAILED\n"); TEST_FAIL(); }
  while (1) { }
}
