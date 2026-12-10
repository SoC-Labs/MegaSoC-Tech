//==============================================================================
// dtmr_oneshot_tests.c -- MegaSoC CMSDK Dual Timer one-shot mode
//                         (tc_dual_timer_oneshot)
//
// Written 2026-11-23 (Dual-Timer 8-path close-out, Phase 4) by test-agent from
// verif/spec/megasoc_spec.md 5.10 ONESHOT row, 5.10.1 T4 (one interrupt, halt at
// 0 until ONESHOT cleared or LOAD written), T9 (interrupt held until INTCLR),
// A20 answer, 5.10.2 C3, 5.10.3 functional-modes row, and the contract
// dual_timer_programmers_model.mode_semantics.oneshot. No RTL read.
//
// vplan: MEGASOC-DTMR-008 (dual_timer_oneshot_mode)
//
// Per timer, SPIs 73-75 disabled at the distributor, TIMER0 used only as a PCLK
// reference counter for the waits:
//  1. ENABLE=0: CONTROL = ONESHOT|SIZE|INTEN (PRESCALE=00), INTCLR, LOAD=N, ENABLE=1.
//  2. Poll RIS=1 (bounded); MIS=1.
//  3. Wait W > 2N PCLK: VALUE reads 0 at 16 samples over W (halted at 0)
//     -> oneshot_halts_at_zero. RIS/MIS still 1 after W -> then INTCLR ->
//     RIS=MIS=0 -> oneshot_irq_held_until_intclr.
//  4. Wait W again: RIS stays 0 (16 samples) -> oneshot_single_interrupt.
//     Record CONTROL[7] after the halt (A20, open).
//  5. RIS=0 confirmed; LOAD=N again: next VALUE read in (0, N], or VALUE=0
//     with RIS=1 (re-expired after a CPU stall); RIS sets again (bounded)
//     -> oneshot_restart_by_load.
//  6. With the counter halted at 0: INTCLR, CONTROL = ENABLE|MODE|INTEN|SIZE
//     (ONESHOT=0, periodic): VALUE leaves 0, samples <= N, one decreasing pair
//     -> oneshot_restart_by_clear.
// Markers: DTMRCOV:MODE:{oneshot_single_interrupt,oneshot_halts_at_zero,
//          oneshot_irq_held_until_intclr,oneshot_restart_by_load,
//          oneshot_restart_by_clear}:<TIMER1|TIMER2>
// Record:  DTMRREC:ONESHOT_ENABLE_AFTER_HALT:<TIMER1|TIMER2>:<0|1>
// Expected sim length: < 1 ms (N = 0x400 PCLK, waits 3N).
//
// 2026-11-23b (test-agent, triage = TEST bug, timing assumption): step 5
// required the first VALUE read after the LOAD write to be in (0,N]; on TIMER1
// a CPU stall > N ticks let the restarted one-shot count reach 0 and halt
// again (VALUE=0). Step 5 now confirms RIS=0 before the LOAD write and also
// passes on VALUE=0 with RIS=1 (re-expiry proves the restart). Step 6's v2<v1
// check had the same exposure (periodic period N+1): it now needs one strictly
// decreasing pair in up to 16 samples, all <= N. Backup: *.c.bak_20261123b.
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "tmr_common.h"

#define V "MEGASOC-DTMR-008"

#define N_LOAD      0x400u
#define W_WAIT      (3u * N_LOAD)           // > 2N PCLK cycles
#define NSAMPLE     16u
#define POLL_READS  20000u

static int poll_ris(int i, uint32_t want)
{
  uint32_t n;
  for (n = 0; n < POLL_READS; n++)
    if ((dt_rd(i, DT_RIS) & 1u) == want) return 1;
  return 0;
}

// Sample reg NSAMPLE times spread over at least W_WAIT PCLK; 1 if all == want.
static int stays(int i, unsigned long off, uint32_t mask, uint32_t want)
{
  uint32_t k, ok = 1;
  for (k = 0; k < NSAMPLE; k++) {
    if ((dt_rd(i, off) & mask) != want) ok = 0;
    ref_wait(W_WAIT / NSAMPLE + 1u);
  }
  return (int)ok;
}

static int run_instance(int i)
{
  int e = 0, ok;
  uint32_t r, m, v1, v2, k, en;
  const char *n = DT_NAME(i);
  const uint32_t cos = DT_ONESHOT | DT_SIZE32 | DT_INTEN;

  printf("[%s] === %s (N=0x%x) ===\n", V, n, (unsigned)N_LOAD);
  dt_wr(i, DT_CTRL, cos);                         // ENABLE=0
  dt_wr(i, DT_INTCLR, 1u);
  dt_wr(i, DT_LOAD, N_LOAD);
  dt_wr(i, DT_CTRL, cos | DT_ENABLE);

  if (!poll_ris(i, 1u)) {
    e += ck_true(V, n, "RIS never set in one-shot mode", 0);
    dt_stop(i);
    return e;
  }
  e += ck(V, n, "MIS at one-shot expiry (INTEN=1)", 1u, dt_rd(i, DT_MIS) & 1u);

  // halted at 0
  ok = stays(i, DT_VALUE, 0xFFFFFFFFu, 0u);
  e += ck_true(V, n, "VALUE not held at 0 over >2N cycles after one-shot expiry", ok);
  if (ok) printf("DTMRCOV:MODE:oneshot_halts_at_zero:%s\n", n);

  // A20 record: ENABLE bit after the halt
  en = (dt_rd(i, DT_CTRL) >> 7) & 1u;
  printf("DTMRREC:ONESHOT_ENABLE_AFTER_HALT:%s:%u\n", n, (unsigned)en);

  // held until INTCLR
  r = dt_rd(i, DT_RIS) & 1u;
  m = dt_rd(i, DT_MIS) & 1u;
  ok = (r == 1u && m == 1u);
  dt_wr(i, DT_INTCLR, 1u);
  r = dt_rd(i, DT_RIS) & 1u;
  m = dt_rd(i, DT_MIS) & 1u;
  e += ck_true(V, n, "RIS/MIS not held until INTCLR", ok);
  e += ck(V, n, "RIS after INTCLR", 0u, r);
  e += ck(V, n, "MIS after INTCLR", 0u, m);
  if (ok && r == 0u && m == 0u) printf("DTMRCOV:MODE:oneshot_irq_held_until_intclr:%s\n", n);

  // no second interrupt
  ok = stays(i, DT_RIS, 1u, 0u);
  e += ck_true(V, n, "second interrupt (RIS=1) after INTCLR in one-shot mode", ok);
  if (ok && e == 0) printf("DTMRCOV:MODE:oneshot_single_interrupt:%s\n", n);

  // restart by LOAD write (2026-11-23b stall-tolerant). RIS must be 0 just
  // before the write; after it, either VALUE is in (0,N] (still counting), or
  // VALUE==0 with RIS==1: the restarted count already expired again during a
  // CPU stall (>N ticks), which also proves the LOAD write restarted it (T4).
  r = dt_rd(i, DT_RIS) & 1u;
  e += ck(V, n, "RIS before the restart-by-LOAD write", 0u, r);
  dt_wr(i, DT_LOAD, N_LOAD);
  v1 = dt_rd(i, DT_VALUE);
  m = dt_rd(i, DT_RIS) & 1u;
  if (r == 0u && v1 > 0u && v1 <= N_LOAD) {
    ok = 1;
    printf("[%s] %s restart-by-LOAD: VALUE=0x%08x in (0,N], restart observed while counting\n",
           V, n, (unsigned)v1);
  } else if (r == 0u && v1 == 0u && m == 1u) {
    ok = 1;
    printf("[%s] %s restart-by-LOAD: VALUE=0 RIS=1, restart observed via re-expiry\n", V, n);
  } else {
    ok = 0;
    printf("[%s] %s restart-by-LOAD: VALUE=0x%08x RIS before=%u after=%u (en_after_halt=%u)\n",
           V, n, (unsigned)v1, (unsigned)r, (unsigned)m, (unsigned)en);
  }
  e += ck_true(V, n, "no restart after LOAD write at the halt (VALUE in (0,N] or VALUE=0+RIS=1)",
               ok);
  k = (uint32_t)poll_ris(i, 1u);
  e += ck(V, n, "RIS set again after the restart by LOAD", 1u, k);
  if (ok && k) printf("DTMRCOV:MODE:oneshot_restart_by_load:%s\n", n);
  dt_wr(i, DT_INTCLR, 1u);                        // clean up RIS for step 6

  // restart by clearing ONESHOT (counter halted at 0 again)
  ref_wait(W_WAIT);
  e += ck(V, n, "VALUE halted at 0 before ONESHOT clear", 0u, dt_rd(i, DT_VALUE));
  dt_wr(i, DT_INTCLR, 1u);
  dt_wr(i, DT_CTRL, DT_ENABLE | DT_MODE | DT_INTEN | DT_SIZE32);
  v1 = 0;
  for (k = 0; k < POLL_READS && v1 == 0u; k++) v1 = dt_rd(i, DT_VALUE);
  // 2026-11-23b stall-tolerant decrement proof: periodic period is N+1 ticks,
  // so a CPU stall between two reads can show a reload (v2 > v1). Take up to
  // NSAMPLE further reads; every sample must be <= N and at least one
  // consecutive pair must strictly decrease.
  ok = (v1 != 0u && v1 <= N_LOAD);
  {
    uint32_t prev = v1, dec = 0;
    v2 = v1;
    for (k = 0; k < NSAMPLE && ok && !dec; k++) {
      v2 = dt_rd(i, DT_VALUE);
      if (v2 > N_LOAD) ok = 0;
      else if (v2 < prev) dec = 1;
      prev = v2;
    }
    if (!dec) ok = 0;
  }
  if (!ok) printf("[%s] %s restart-by-clear: v1=0x%08x last=0x%08x\n", V, n, (unsigned)v1,
                  (unsigned)v2);
  e += ck_true(V, n, "counting did not resume (periodic) after ONESHOT=0", ok);
  if (ok) printf("DTMRCOV:MODE:oneshot_restart_by_clear:%s\n", n);

  dt_stop(i);
  dt_wr(i, DT_LOAD, 0u);
  printf("[%s] %s errors: %d\n", V, n, e);
  return e;
}

int main(void)
{
  int errors = 0;
  UartStdOutInit();
  printf("MegaSoC CMSDK Dual Timer one-shot mode test, vplan %s\n", V);
  printf("spec_ref: megasoc_spec.md 5.10 ONESHOT row, 5.10.1 T4/T9, A20\n");

  gic_disable(DT_SPI(0));
  gic_disable(DT_SPI(1));
  gic_disable(DT_SPI_C);
  ref_start();
  dt_stop(0);
  dt_stop(1);

  errors += run_instance(0);
  errors += run_instance(1);

  ref_stop();
  printf("Total number of dual timer one-shot errors: %d\n", errors);
  if (errors == 0) { printf("TEST PASSED\n"); TEST_PASS(); }
  else             { printf("TEST FAILED\n"); TEST_FAIL(); }
  while (1) { }
}
