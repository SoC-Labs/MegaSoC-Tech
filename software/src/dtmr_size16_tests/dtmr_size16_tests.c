//==============================================================================
// dtmr_size16_tests.c -- MegaSoC CMSDK Dual Timer 16-bit (SIZE=0) mode
//                        characterisation (tc_dual_timer_size16)
//
// Written 2026-11-23 (Dual-Timer 8-path close-out, Phase 4) by test-agent from
// verif/spec/megasoc_spec.md 5.10 SIZE row, 5.10.1 T2 (free-running wraps to the
// maximum of the selected size; SP804: 0xFFFF), T3 (periodic reloads LOAD), T12
// (SP804 16-bit notes), the 16-bit SIZE answer (VALUE[31:16] and the interrupt
// point are OPEN), 5.10.2 C4, and the contract
// dual_timer_programmers_model.mode_semantics.size_16bit. No RTL read.
//
// vplan: MEGASOC-DTMR-011 (dual_timer_16bit_mode_characterization)
//
// Per timer, INTEN=1, PRESCALE=00, SPIs 73-75 disabled at the distributor.
// Setup (ENABLE=0): CONTROL SIZE=1, LOAD written with upper half 0, then SIZE=0.
// Asserts are on VALUE[15:0] only:
//  (a) free-running, LOAD=N=0x2000: two reads, VALUE[15:0] decreases
//      -> size16_low_half_counts.
//  (b) free-running: poll until VALUE[15:0] increases between two reads (wrap);
//      post-wrap VALUE[15:0] >= 0xFF00 and > N -> size16_freerun_wraps_to_ffff.
//  (c) periodic (MODE=1), same setup: post-wrap VALUE[15:0] <= N (and > 0)
//      -> size16_periodic_reloads_load.
// Record only (spec OPEN): VALUE[31:16] at the reads (DTMRREC:SIZE16_UPPER) and
// the VALUE read right after RIS is first seen set with LOAD=0x100 in 16-bit
// free-running mode (DTMRREC:SIZE16_IRQ_POINT, "none" if RIS never set).
// Expected sim length: < 1 ms.
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "tmr_common.h"

#define V "MEGASOC-DTMR-011"

#define N_LOAD      0x2000u
#define N_IRQ       0x100u
#define POLL_READS  20000u

// Setup: 32-bit LOAD write with upper half 0, then SIZE=0, then enable.
static void start16(int i, uint32_t load, uint32_t mode)
{
  dt_wr(i, DT_CTRL, DT_INTEN | DT_SIZE32);       // ENABLE=0, 32-bit
  dt_wr(i, DT_INTCLR, 1u);
  dt_wr(i, DT_LOAD, load);
  dt_wr(i, DT_CTRL, DT_INTEN | mode);            // SIZE=0, ENABLE=0
  dt_wr(i, DT_CTRL, DT_INTEN | mode | DT_ENABLE);
}

// Poll until VALUE[15:0] increases between two consecutive reads.
// Returns 1 and the post-wrap VALUE in *post.
static int wait_wrap16(int i, uint32_t *post)
{
  uint32_t prev = dt_rd(i, DT_VALUE), cur, n;
  for (n = 0; n < POLL_READS; n++) {
    cur = dt_rd(i, DT_VALUE);
    if ((cur & 0xFFFFu) > (prev & 0xFFFFu)) { *post = cur; return 1; }
    prev = cur;
  }
  return 0;
}

static int run_instance(int i)
{
  int e = 0, ok, okw;
  uint32_t v1, v2, post = 0, n, irqv = 0, got = 0;
  const char *nm = DT_NAME(i);

  printf("[%s] === %s ===\n", V, nm);

  // Record: interrupt point in 16-bit free-running mode
  start16(i, N_IRQ, 0u);
  for (n = 0; n < POLL_READS; n++)
    if (dt_rd(i, DT_RIS) & 1u) { irqv = dt_rd(i, DT_VALUE); got = 1; break; }
  dt_stop(i);
  if (got) printf("DTMRREC:SIZE16_IRQ_POINT:%s:0x%08x\n", nm, (unsigned)irqv);
  else     printf("DTMRREC:SIZE16_IRQ_POINT:%s:none\n", nm);

  // (a) + (b) free-running
  start16(i, N_LOAD, 0u);
  v1 = dt_rd(i, DT_VALUE);
  v2 = dt_rd(i, DT_VALUE);
  okw = wait_wrap16(i, &post);
  dt_stop(i);
  printf("DTMRREC:SIZE16_UPPER:%s:0x%04x\n", nm, (unsigned)(v1 >> 16));
  printf("DTMRREC:SIZE16_UPPER:%s:0x%04x\n", nm, (unsigned)(post >> 16));
  ok = ((v2 & 0xFFFFu) < (v1 & 0xFFFFu));
  if (!ok) printf("[%s] %s 16-bit v1=0x%08x v2=0x%08x\n", V, nm, (unsigned)v1, (unsigned)v2);
  e += ck_true(V, nm, "VALUE[15:0] did not decrease in 16-bit mode", ok);
  if (ok) printf("DTMRCOV:MODE:size16_low_half_counts:%s\n", nm);
  ok = okw && (post & 0xFFFFu) >= 0xFF00u && (post & 0xFFFFu) > N_LOAD;
  if (!ok) printf("[%s] %s free-run wrap seen=%d post=0x%08x\n", V, nm, okw, (unsigned)post);
  e += ck_true(V, nm, "16-bit free-running wrap not to 0xFFxx (>= 0xFF00)", ok);
  if (ok) printf("DTMRCOV:MODE:size16_freerun_wraps_to_ffff:%s\n", nm);

  // (c) periodic
  post = 0;
  start16(i, N_LOAD, DT_MODE);
  okw = wait_wrap16(i, &post);
  dt_stop(i);
  printf("DTMRREC:SIZE16_UPPER:%s:0x%04x\n", nm, (unsigned)(post >> 16));
  ok = okw && (post & 0xFFFFu) <= N_LOAD && (post & 0xFFFFu) > 0u;
  if (!ok) printf("[%s] %s periodic wrap seen=%d post=0x%08x\n", V, nm, okw, (unsigned)post);
  e += ck_true(V, nm, "16-bit periodic reload not from LOAD[15:0]", ok);
  if (ok) printf("DTMRCOV:MODE:size16_periodic_reloads_load:%s\n", nm);

  dt_wr(i, DT_LOAD, 0u);
  printf("[%s] %s errors: %d\n", V, nm, e);
  return e;
}

int main(void)
{
  int errors = 0;
  UartStdOutInit();
  printf("MegaSoC CMSDK Dual Timer 16-bit mode characterisation, vplan %s\n", V);
  printf("spec_ref: megasoc_spec.md 5.10 SIZE row, 5.10.1 T2/T12, 16-bit SIZE answer\n");

  gic_disable(DT_SPI(0));
  gic_disable(DT_SPI(1));
  gic_disable(DT_SPI_C);
  dt_stop(0);
  dt_stop(1);

  errors += run_instance(0);
  errors += run_instance(1);

  printf("Total number of dual timer 16-bit mode errors: %d\n", errors);
  if (errors == 0) { printf("TEST PASSED\n"); TEST_PASS(); }
  else             { printf("TEST FAILED\n"); TEST_FAIL(); }
  while (1) { }
}
