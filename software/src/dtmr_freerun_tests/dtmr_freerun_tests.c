//==============================================================================
// dtmr_freerun_tests.c -- MegaSoC CMSDK Dual Timer 32-bit free-running mode:
//                         wrap to maximum, LOAD restarts, BGLOAD does not
//                         (tc_dual_timer_freerun)
//
// Written 2026-11-23 (Dual-Timer 8-path close-out, Phase 4) by test-agent from
// verif/spec/megasoc_spec.md 5.10 MODE and TIMER1BGLOAD rows, 5.10.1 T2 (wrap to
// maximum, SP804 0xFFFFFFFF), T5 (LOAD write restarts, BGLOAD write does not),
// T6 (LOAD/BGLOAD readback), A22 answer, 5.10.2 C2/C5, and the contract
// dual_timer_programmers_model.mode_semantics.free_running/load_write/bgload_write.
// No RTL read.
//
// vplan: MEGASOC-DTMR-009 (dual_timer_free_running_wrap)
//
// Per timer, CONTROL MODE=0, ONESHOT=0, SIZE=1, PRESCALE=00, INTEN=1, SPIs
// 73-75 disabled at the distributor:
//  (a) LOAD=N=0x100, ENABLE=1, poll RIS=1, read VALUE at once: >= 0xFFFF0000
//      and > N -> freerun32_wraps_to_max (value recorded).
//  (b) Running near 0xFFFFFFFF: write LOAD=M=0x1000; next VALUE read <= M
//      -> freerun_load_write_restarts.
//  (c) INTCLR, poll RIS=1 again (wrap after M), so the count is near the
//      maximum; write BGLOAD=M2=0x800: next VALUE read > M2; LOAD and BGLOAD
//      read M2 -> freerun_bgload_no_restart.
// Markers: DTMRCOV:MODE:{freerun32_wraps_to_max,freerun_load_write_restarts,
//          freerun_bgload_no_restart}:<TIMER1|TIMER2>
// Record:  DTMRREC:FREERUN32_WRAP_VALUE:<TIMER1|TIMER2>:<value>
// Expected sim length: < 0.5 ms.
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "tmr_common.h"

#define V "MEGASOC-DTMR-009"

#define N_LOAD      0x100u
#define M_LOAD      0x1000u
#define M2_BGLOAD   0x800u
#define POLL_READS  20000u

static int poll_ris(int i)
{
  uint32_t n;
  for (n = 0; n < POLL_READS; n++)
    if (dt_rd(i, DT_RIS) & 1u) return 1;
  return 0;
}

static int run_instance(int i)
{
  int e = 0, ok, okr;
  uint32_t v = 0, vb, l = 0, b = 0;
  const char *n = DT_NAME(i);
  const uint32_t cfr = DT_INTEN | DT_SIZE32;     // MODE=0 free-running, ONESHOT=0

  printf("[%s] === %s ===\n", V, n);
  dt_wr(i, DT_CTRL, cfr);                        // ENABLE=0
  dt_wr(i, DT_INTCLR, 1u);
  dt_wr(i, DT_LOAD, N_LOAD);
  dt_wr(i, DT_CTRL, cfr | DT_ENABLE);

  // (a) wrap to maximum
  if (!poll_ris(i)) {
    e += ck_true(V, n, "RIS never set in free-running mode", 0);
    dt_stop(i);
    return e;
  }
  v = dt_rd(i, DT_VALUE);
  printf("DTMRREC:FREERUN32_WRAP_VALUE:%s:0x%08x\n", n, (unsigned)v);
  ok = (v >= 0xFFFF0000u && v > N_LOAD);
  e += ck_true(V, n, "VALUE after 32-bit free-running wrap not >= 0xFFFF0000", ok);
  if (ok) printf("DTMRCOV:MODE:freerun32_wraps_to_max:%s\n", n);

  // (b) LOAD write restarts the count (still running near the maximum).
  //     No print between (b) and (c): the restarted count wraps after M cycles.
  dt_wr(i, DT_INTCLR, 1u);
  dt_wr(i, DT_LOAD, M_LOAD);
  vb = dt_rd(i, DT_VALUE);
  // (c) BGLOAD write does not restart: wait for the next wrap (near the maximum)
  okr = poll_ris(i);
  if (okr) {
    dt_wr(i, DT_BGLOAD, M2_BGLOAD);
    v = dt_rd(i, DT_VALUE);
    l = dt_rd(i, DT_LOAD);
    b = dt_rd(i, DT_BGLOAD);
  }
  ok = (vb <= M_LOAD);
  if (!ok) printf("[%s] %s VALUE after LOAD=0x%x write: 0x%08x\n", V, n, (unsigned)M_LOAD,
                  (unsigned)vb);
  e += ck_true(V, n, "LOAD write while running did not restart the count", ok);
  if (ok) printf("DTMRCOV:MODE:freerun_load_write_restarts:%s\n", n);
  if (!okr) {
    e += ck_true(V, n, "RIS never set after the LOAD restart", 0);
    dt_stop(i);
    return e;
  }
  ok = (v > M2_BGLOAD);
  if (!ok) printf("[%s] %s VALUE after BGLOAD=0x%x write: 0x%08x\n", V, n,
                  (unsigned)M2_BGLOAD, (unsigned)v);
  e += ck_true(V, n, "BGLOAD write restarted the count", ok);
  e += ck(V, n, "LOAD after BGLOAD write", M2_BGLOAD, l);
  e += ck(V, n, "BGLOAD after BGLOAD write", M2_BGLOAD, b);
  if (ok && l == M2_BGLOAD && b == M2_BGLOAD)
    printf("DTMRCOV:MODE:freerun_bgload_no_restart:%s\n", n);

  dt_stop(i);
  dt_wr(i, DT_LOAD, 0u);
  printf("[%s] %s errors: %d\n", V, n, e);
  return e;
}

int main(void)
{
  int errors = 0;
  UartStdOutInit();
  printf("MegaSoC CMSDK Dual Timer free-running mode test, vplan %s\n", V);
  printf("spec_ref: megasoc_spec.md 5.10 MODE/BGLOAD rows, 5.10.1 T2/T5/T6, A22\n");

  gic_disable(DT_SPI(0));
  gic_disable(DT_SPI(1));
  gic_disable(DT_SPI_C);
  dt_stop(0);
  dt_stop(1);

  errors += run_instance(0);
  errors += run_instance(1);

  printf("Total number of dual timer free-running errors: %d\n", errors);
  if (errors == 0) { printf("TEST PASSED\n"); TEST_PASS(); }
  else             { printf("TEST FAILED\n"); TEST_FAIL(); }
  while (1) { }
}
