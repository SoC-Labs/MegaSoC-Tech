/*=============================================================================
 * wdog_load_countdown_tests.c -- MegaSoC CMSDK APB watchdog load and
 *                                countdown control (tc_wdog_load_countdown)
 *
 * Rewritten 2026-11-24 (Watchdog 8-path close-out, Phase 3, test-agent) from
 * verif/spec/megasoc_spec.md 5.3 property 1, 5.3.1 W3 (INTEN runs/stops the
 * counter, re-enable reloads), W4 (LOAD write restarts the count, is not a
 * kick), W5 (kick reloads; VALUE window), 5.3.3 H4/H5, 11 A33(e)/(g).
 * Original 2026-07 version kept as .c.bak_20261124. No RTL read.
 * 2026-11-25 FIX (triage: test timing bug, not RTL; pre-fix copy kept as
 * .c.bak_20261125): the first execution of a write->read pair can stall the
 * CPU for thousands of cycles (subtest-A 3283, subtest-F 6538 cycles below
 * LOAD, while B/D/E measured 17-18). Every reload write->VALUE read now runs
 * in one cache-line-aligned helper bracketed by TIMER0 (t0 just before the
 * write, t1 just after the read); the H5 window is LOAD-(t1-t0)-WIN <= VALUE
 * <= LOAD ("LOAD minus the read latency", the latency now measured). The
 * helper is executed once untimed (harmless CONTROL=0 write) before A.
 * Discriminators keep the reload provable however large the stall: A v2<v1,
 * B VALUE after kick > VALUE before, D VALUE > frozen+WIN, E VALUE > N1,
 * F VALUE > N3_EXP; elapsed must also be <= WDOG_EL_MAX (validity guard).
 * 2026-11-25 FIX 2 (second triage, test design bug; previous copy kept as
 * .c.bak_20261125b): the B and D discriminators (VALUE > before) only prove a
 * reload when the pre-write value is further below LOAD than the largest
 * accepted elapsed. The run had B before=LOAD-566 / elapsed 3299 and D
 * frozen=LOAD-2507 / elapsed 4507: genuine reloads that read below the old
 * value. B and D now wait (bounded, TIMER0) until VALUE < LOAD - WDOG_GAP,
 * WDOG_GAP = WDOG_EL_MAX + 4*WDOG_WIN, and check that as a precondition. Then
 * window (VALUE >= LOAD-el-WIN, el <= WDOG_EL_MAX) implies VALUE > before+WIN,
 * so the explicit "> before + WIN" check always discriminates. E and F have
 * N2-N1 and N3-N3_EXP > WDOG_GAP (compile-time asserted).
 *
 * vplan: MEGASOC-WDOG-001 (wdog_load_countdown_control)
 *
 * Throughout: WDOGCONTROL.RESEN=0, SPI 96 disabled at the distributor, LOAD
 * values >= 0x10000. VALUE after a reload is checked with the window
 * LOAD - elapsed - WDOG_WIN <= VALUE <= LOAD (H5), never equality, where
 * elapsed = TIMER0 cycles from just before the write to just after the read.
 * No printf between a reload write and its VALUE read.
 *   A value_decrements       LOAD=N, CONTROL=1: v1 in window of N, later v2 < v1
 *   C inten0_freezes         CONTROL=0: two VALUE reads >= 1000 SYS_CLK apart equal
 *   D inten_reenable_reloads frozen < N-GAP, CONTROL=1: next VALUE in window of N
 *   B intclr_reload_window   running, VALUE < N-GAP, WDOGINTCLR: VALUE in window
 *   E load_write_restarts    LOAD=N1, VALUE < N1/2, LOAD=N2>N1: VALUE in window of N2
 *   F load_write_keeps_ris   expiry once (RIS=MIS=1), LOAD=N3: RIS=MIS=1, VALUE in window
 * Cycle waits use TIMER0 as a SYS_CLK reference (counts PCLK, spec 5.4.3).
 * Markers: WDOGCOV:COUNTDOWN:{value_decrements,inten0_freezes,
 *          inten_reenable_reloads,intclr_reload_window,load_write_restarts,
 *          load_write_keeps_ris}
 * Records: WDOGREC:KICK_DELTA / LOAD_DELTA / REENABLE_DELTA:<load_minus_value>
 *          WDOGREC:<A|B|D|E|F>_ELAPSED:<cycles> (write->read bracket)
 * Knobs: TEST_VERBOSITY=1, WDOG_WIN=<cycles> (default 256),
 *        WDOG_EL_MAX=<cycles> (default 16384, max accepted bracket).
 *============================================================================*/

#include "uart_stdout.h"
#include "system.h"
#include "wdog_common.h"

#define V   "MEGASOC-WDOG-001"
#define CP  "COUNTDOWN"

#define N_MAIN  0x00100000u
#define N1      0x00020000u
#define N2      0x00080000u
#define N3_EXP  0x00010000u
#define N3      0x00040000u

#ifndef WDOG_EL_MAX
#define WDOG_EL_MAX 16384u
#endif

/* Minimum distance below the reload value of the pre-write VALUE (B, D) and
 * minimum new-minus-old LOAD (E, F) so that "reloaded > old + WIN" is implied
 * by the elapsed window for any accepted elapsed (<= WDOG_EL_MAX). */
#define WDOG_GAP (WDOG_EL_MAX + 4u * WDOG_WIN)

typedef char wdog_gap_main_ok[(N_MAIN > 2u * WDOG_GAP) ? 1 : -1];
typedef char wdog_gap_e_ok[(N2 - N1 > WDOG_GAP) ? 1 : -1];
typedef char wdog_gap_f_ok[(N3 - N3_EXP > WDOG_GAP) ? 1 : -1];

static void wd_stop(void) { wd_wr(WD_CTRL, 0u); wd_wr(WD_INTCLR, 1u); }

// Poll VALUE until it is below limit; bounded by max_cyc SYS_CLK cycles.
static int wait_value_below(uint32_t limit, uint32_t max_cyc)
{
  uint32_t t0 = ref_now();
  while ((uint32_t)(ref_now() - t0) < max_cyc)
    if (wd_rd(WD_VALUE) < limit) return 1;
  return 0;
}

/* Write woff=wval, then read WDOGVALUE into *value; returns the SYS_CLK
 * cycles from just before the write to just after the read (TIMER0). Kept
 * out of line and cache-line aligned so the timed window is one piece of
 * code that the warm-up call has already fetched. */
static uint32_t __attribute__((noinline, aligned(64)))
wd_wr_rd_timed(unsigned long woff, uint32_t wval, uint32_t *value)
{
  uint32_t t0, t1, v;
  t0 = ref_now();
  wd_wr(woff, wval);
  v = wd_rd(WD_VALUE);
  t1 = ref_now();
  *value = v;
  return t1 - t0;
}

/* H5 window grown by the measured write->read elapsed cycles:
 * load - el - WDOG_WIN <= value <= load. */
static int wd_in_window_elapsed(uint32_t load, uint32_t value, uint32_t el)
{
  return el <= WDOG_EL_MAX && wd_in_window(load, value, WDOG_WIN + el);
}

/* A, C, D: decrement, freeze, re-enable reload */
static int test_a_c_d(void)
{
  int e = 0, ea, ec, ed, okd;
  uint32_t v1, v2, f1, f2, r, el_a, el_d;

  wd_stop();
  wd_wr(WD_LOAD, N_MAIN);
  el_a = wd_wr_rd_timed(WD_CTRL, WD_INTEN, &v1);
  ref_wait(1000u);
  v2 = wd_rd(WD_VALUE);
  // frozen value must be below N - WDOG_GAP (~17.4k cycles at defaults;
  // bound 200000 cycles < N_MAIN = 1M, so the counter cannot expire)
  okd = wait_value_below(N_MAIN - WDOG_GAP, 200000u);
  wd_wr(WD_CTRL, 0u);
  f1 = wd_rd(WD_VALUE);
  ref_wait(2000u);
  f2 = wd_rd(WD_VALUE);
  el_d = wd_wr_rd_timed(WD_CTRL, WD_INTEN, &r);   // INTEN 0->1 reloads (W3)
  wd_stop();

  printf("WDOGREC:A_ELAPSED:%u\n", (unsigned)el_a);
  printf("WDOGREC:D_ELAPSED:%u\n", (unsigned)el_d);
  ea  = ck_true(V, "subtest-A elapsed write->read <= WDOG_EL_MAX", el_a <= WDOG_EL_MAX);
  ea += ck_true(V, "subtest-A first VALUE in window LOAD-elapsed-WIN..LOAD after CONTROL=1",
                wd_in_window_elapsed(N_MAIN, v1, el_a));
  ea += ck_true(V, "subtest-A VALUE strictly decreasing (v2 < v1)", v2 < v1);
  printf("[%s] subtest-A: N=0x%08x v1=0x%08x v2=0x%08x\n", V, (unsigned)N_MAIN,
         (unsigned)v1, (unsigned)v2);
  if (ea == 0) {
    printf("[%s] PASS subtest-A: v1=0x%08x<=N v2=0x%08x<v1\n", V, (unsigned)v1, (unsigned)v2);
    cov(CP, "value_decrements");
  }
  e += ea;

  ec  = ck(V, "subtest-C VALUE frozen with INTEN=0 (2000 cycles apart)", f1, f2);
  ec += ck_true(V, "subtest-C frozen VALUE below the first read (counter had run)", f1 < v2);
  if (ec == 0) {
    printf("[%s] PASS subtest-C: WDOGVALUE frozen at 0x%08x with INTEN=0\n", V, (unsigned)f1);
    cov(CP, "inten0_freezes");
  }
  e += ec;

  printf("WDOGREC:REENABLE_DELTA:%u\n", (unsigned)(N_MAIN - r));
  printf("[%s] subtest-D precondition: frozen=0x%08x limit=0x%08x (LOAD-EL_MAX-4*WIN)\n", V,
         (unsigned)f1, (unsigned)(N_MAIN - WDOG_GAP));
  ed  = ck_true(V, "subtest-D precondition frozen < LOAD - WDOG_EL_MAX - 4*WIN",
                okd && f1 < N_MAIN - WDOG_GAP);
  ed += ck_true(V, "subtest-D elapsed write->read <= WDOG_EL_MAX", el_d <= WDOG_EL_MAX);
  ed += ck_true(V, "subtest-D VALUE after INTEN 0->1 in window LOAD-elapsed-WIN..LOAD",
                wd_in_window_elapsed(N_MAIN, r, el_d));
  ed += ck_true(V, "subtest-D VALUE after INTEN 0->1 above frozen + WIN (reloaded)", r > f1 + WDOG_WIN);
  printf("[%s] subtest-D: frozen=0x%08x after re-enable=0x%08x\n", V, (unsigned)f1, (unsigned)r);
  if (ed == 0) {
    printf("[%s] PASS subtest-D: INTEN 0->1 reloaded from WDOGLOAD\n", V);
    cov(CP, "inten_reenable_reloads");
  }
  e += ed;
  return e;
}

/* B: WDOGINTCLR reload window (W5) */
static int test_b_intclr(void)
{
  int e = 0, ok;
  uint32_t vb, va, el;

  wd_stop();
  wd_wr(WD_LOAD, N_MAIN);
  wd_wr(WD_CTRL, WD_INTEN);
  ok = wait_value_below(N_MAIN - WDOG_GAP, 200000u);   // never near expiry
  vb = wd_rd(WD_VALUE);
  el = wd_wr_rd_timed(WD_INTCLR, 1u, &va);
  wd_stop();

  printf("WDOGREC:KICK_DELTA:%u\n", (unsigned)(N_MAIN - va));
  printf("WDOGREC:B_ELAPSED:%u\n", (unsigned)el);
  printf("[%s] subtest-B precondition: before=0x%08x limit=0x%08x (LOAD-EL_MAX-4*WIN)\n", V,
         (unsigned)vb, (unsigned)(N_MAIN - WDOG_GAP));
  e += ck_true(V, "subtest-B precondition VALUE < LOAD - WDOG_EL_MAX - 4*WIN before the kick",
               ok && vb < N_MAIN - WDOG_GAP);
  e += ck_true(V, "subtest-B elapsed write->read <= WDOG_EL_MAX", el <= WDOG_EL_MAX);
  e += ck_true(V, "subtest-B VALUE after WDOGINTCLR in window LOAD-elapsed-WIN..LOAD",
               wd_in_window_elapsed(N_MAIN, va, el));
  e += ck_true(V, "subtest-B VALUE after WDOGINTCLR above VALUE before + WIN (reloaded)",
               va > vb + WDOG_WIN);
  if (e == 0) {
    printf("[%s] PASS subtest-B: WDOGINTCLR reloaded counter from 0x%08x to 0x%08x\n", V,
           (unsigned)vb, (unsigned)va);
    cov(CP, "intclr_reload_window");
  } else {
    printf("[%s] FAIL subtest-B: before=0x%08x after=0x%08x LOAD=0x%08x\n", V,
           (unsigned)vb, (unsigned)va, (unsigned)N_MAIN);
  }
  return e;
}

/* E: LOAD write restarts the count from the new value (W4) */
static int test_e_load_restarts(void)
{
  int e = 0, ok;
  uint32_t vb, va, ld, el;

  wd_stop();
  wd_wr(WD_LOAD, N1);
  wd_wr(WD_CTRL, WD_INTEN);
  ok = wait_value_below(N1 / 2u, 4u * N1);
  vb = wd_rd(WD_VALUE);
  el = wd_wr_rd_timed(WD_LOAD, N2, &va);
  ld = wd_rd(WD_LOAD);
  wd_stop();

  printf("WDOGREC:LOAD_DELTA:%u\n", (unsigned)(N2 - va));
  printf("WDOGREC:E_ELAPSED:%u\n", (unsigned)el);
  e += ck_true(V, "subtest-E precondition VALUE < N1/2 before the LOAD write", ok && vb < N1 / 2u);
  e += ck(V, "subtest-E WDOGLOAD readback", N2, ld);
  e += ck_true(V, "subtest-E elapsed write->read <= WDOG_EL_MAX", el <= WDOG_EL_MAX);
  e += ck_true(V, "subtest-E VALUE after LOAD=N2 in window N2-elapsed-WIN..N2",
               wd_in_window_elapsed(N2, va, el));
  e += ck_true(V, "subtest-E VALUE after LOAD=N2 above old LOAD N1 (restarted)", va > N1);
  printf("[%s] subtest-E: N1=0x%x before=0x%08x N2=0x%x after=0x%08x\n", V, (unsigned)N1,
         (unsigned)vb, (unsigned)N2, (unsigned)va);
  if (e == 0) {
    printf("[%s] PASS subtest-E: WDOGLOAD write restarted the count from N2\n", V);
    cov(CP, "load_write_restarts");
  }
  return e;
}

/* F: LOAD write is not a kick: RIS/MIS stay set (W4 [SP805-only], A33(g)) */
static int test_f_load_keeps_ris(void)
{
  int e = 0, got = 0;
  uint32_t t0, ris0 = 0, mis0 = 0, ris1, mis1, va, ris_end, el;

  wd_stop();
  wd_wr(WD_LOAD, N3_EXP);
  wd_wr(WD_CTRL, WD_INTEN);            // RESEN=0
  t0 = ref_now();
  while ((uint32_t)(ref_now() - t0) < 4u * (N3_EXP + 1u))
    if (wd_rd(WD_RIS) & 1u) { got = 1; break; }
  if (got) { ris0 = wd_rd(WD_RIS); mis0 = wd_rd(WD_MIS); }
  el = wd_wr_rd_timed(WD_LOAD, N3, &va);
  ris1 = wd_rd(WD_RIS);
  mis1 = wd_rd(WD_MIS);
  wd_wr(WD_INTCLR, 1u);                // clean-up
  wd_wr(WD_CTRL, 0u);
  ris_end = wd_rd(WD_RIS);

  printf("WDOGREC:F_ELAPSED:%u\n", (unsigned)el);
  e += ck_true(V, "subtest-F first expiry seen (WDOGRIS[0]=1) within 4*(LOAD+1) cycles", got);
  e += ck(V, "subtest-F WDOGRIS[0] at expiry", 1u, ris0 & 1u);
  e += ck(V, "subtest-F WDOGMIS[0] at expiry", 1u, mis0 & 1u);
  if (e) return e;
  e += ck(V, "subtest-F WDOGRIS[0] still 1 after LOAD write (spec question if fails, A33(g))",
          1u, ris1 & 1u);
  e += ck(V, "subtest-F WDOGMIS[0] still 1 after LOAD write (spec question if fails, A33(g))",
          1u, mis1 & 1u);
  e += ck_true(V, "subtest-F elapsed write->read <= WDOG_EL_MAX", el <= WDOG_EL_MAX);
  e += ck_true(V, "subtest-F VALUE after LOAD=N3 in window N3-elapsed-WIN..N3",
               wd_in_window_elapsed(N3, va, el));
  e += ck_true(V, "subtest-F VALUE after LOAD=N3 above old LOAD N3_EXP (restarted)", va > N3_EXP);
  e += ck(V, "subtest-F clean-up WDOGRIS[0] after WDOGINTCLR", 0u, ris_end & 1u);
  printf("[%s] subtest-F: RIS/MIS after LOAD write %u/%u VALUE=0x%08x\n", V, (unsigned)(ris1 & 1u),
         (unsigned)(mis1 & 1u), (unsigned)va);
  if (e == 0) {
    printf("[%s] PASS subtest-F: LOAD write kept RIS/MIS and restarted the count\n", V);
    cov(CP, "load_write_keeps_ris");
  }
  return e;
}

int main(void)
{
  int errors = 0;
  UartStdOutInit();
  printf("MegaSoC Watchdog load/countdown control test [MEGASOC-WDOG-001]\n");
  printf("spec_ref: megasoc_spec.md s5.3 property 1, s5.3.1 W3-W5, s5.3.3 H5 (WIN=%u)\n",
         (unsigned)WDOG_WIN);

  gic_disable(WD_SPI);                 // SPI 96 disabled at the distributor
  ref_start();
  wd_quiesce();
  errors += ck(V, "WDOGCONTROL reads 0 (RESEN=0) after set-up", 0u, wd_rd(WD_CTRL) & 3u);
  {                                    // warm-up of the timed helper, untimed:
    uint32_t dummy;                    // CONTROL=0 while already 0, result unused
    (void)wd_wr_rd_timed(WD_CTRL, 0u, &dummy);
  }

  errors += test_a_c_d();
  errors += test_b_intclr();
  errors += test_e_load_restarts();
  errors += test_f_load_keeps_ris();

  wd_stop();
  errors += ck(V, "final WDOGRIS[0]", 0u, wd_rd(WD_RIS) & 1u);
  wd_wr(WD_LOAD, 0xFFFFFFFFu);
  ref_stop();

  printf("Total errors: %d\n", errors);
  if (errors == 0) { printf("TEST PASSED\n"); TEST_PASS(); }
  else             { printf("TEST FAILED\n"); TEST_FAIL(); }
  while (1) { }
}
