//==============================================================================
// dtmr_itop_tests.c -- MegaSoC CMSDK Dual Timer integration test registers
//                      TIMERITCR/TIMERITOP force SPIs 73/74/75
//                      (tc_dual_timer_itop)
//
// Written 2026-11-23 (Dual-Timer 8-path close-out, Phase 4) by test-agent from
// verif/spec/megasoc_spec.md 5.10 TIMERITCR/TIMERITOP rows, 5.10.1 T11 and the
// TIMERITCR/TIMERITOP answer (Q6), 5.10.2 C6, 5.10.3 (TIMINT1/2/C -> PERI_IRQS
// [36]/[37]/[38] -> SPI 73/74/75; level-sensitive row), 5.4.3 GIC trigger-type
// row, and the contract dual_timer_programmers_model.integration_test. No RTL read.
//
// vplan: MEGASOC-DTMR-012 (dual_timer_integration_test_forces_spis)
//
// Precondition: GICD_ICFGR4 Int_config[1] = 0 (level) for SPIs 73/74/75.
// Both counters stopped (ENABLE=0, CONTROL=0x20), INTCLR so RIS=0, SPIs 73-75
// disabled at the distributor (GICD_CTLR=1). No GICD_ICPENDR write after the
// baseline set-up.
//  TIMERITOP=0, TIMERITCR=1, then TIMERITOP = 01, 10, 11, 00; after each write poll
//  ISPENDR (<= 100 reads) for the exact expected set:
//    01 -> 73,75 ; 10 -> 74,75 ; 11 -> 73,74,75 ; 00 -> none.
//  TIMERITOP=11, TIMERITCR=0 -> none pending (ITOP ignored with ITCR[0]=0); TIMERITOP=0.
//  Normal operation: Timer 1 LOAD=0x200, CONTROL=0xE2: MIS=1 pends SPI 73; stop
//  (ENABLE=0), TIMER1INTCLR de-pends SPI 73 (no ICPENDR).
// Record only (spec OPEN): RIS/MIS while ITOP is set, the TIMERITOP read value
// (WO), and the forced SPI state with INTEN=0 on both timers.
// Markers: DTMRCOV:ITOP:itop_forces_spi73:TIMER1, DTMRCOV:ITOP:itop_forces_spi74:TIMER2,
//          DTMRCOV:ITOP:{itop_forces_spi75_or,itop_zero_depends,itcr0_ignores_itop,
//          itcr0_normal_expiry}:BOTH
// Records: DTMRREC:ITOP_RIS_MIS:<itop>:<ris1>:<mis1>:<ris2>:<mis2>,
//          DTMRREC:ITOP_READ:<value>, DTMRREC:ITOP_INTEN0:<itop>:<spi73>:<spi74>:<spi75>
// Expected sim length: < 0.5 ms.
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "tmr_common.h"

#define V "MEGASOC-DTMR-012"
#define POLL_READS 20000u

static uint32_t spi_set(void)
{
  return gic_pend(DT_SPI(0)) | (gic_pend(DT_SPI(1)) << 1) | (gic_pend(DT_SPI_C) << 2);
}

// Poll (<= GIC_POLL_READS reads of the three bits) until the set equals want.
static int wait_set(uint32_t want, uint32_t *last)
{
  uint32_t n, s = 0;
  for (n = 0; n < GIC_POLL_READS; n++) {
    s = spi_set();
    if (s == want) break;
  }
  *last = s;
  return s == want;
}

static void itop(uint32_t v) { wr32(DUALTIMER_BASE + DT_ITOP, v); }
static void itcr(uint32_t v) { wr32(DUALTIMER_BASE + DT_ITCR, v); }

int main(void)
{
  int errors = 0, ok, ok75 = 1, k;
  uint32_t s, n, rdv = 0;
  // expected set bits: [0]=SPI73 [1]=SPI74 [2]=SPI75
  static const uint32_t seq[4] = { 1u, 2u, 3u, 0u };
  static const uint32_t exp[4] = { 0x5u, 0x6u, 0x7u, 0x0u };

  UartStdOutInit();
  printf("MegaSoC CMSDK Dual Timer TIMERITCR/TIMERITOP SPI forcing test, vplan %s\n", V);
  printf("spec_ref: megasoc_spec.md 5.10 ITCR/ITOP rows, 5.10.1 T11, 5.10.3\n");

  // Precondition: level-sensitive SPIs 73-75
  for (k = 0; k < 3; k++) {
    unsigned id = (k < 2) ? DT_SPI(k) : DT_SPI_C;
    if (gic_icfgr_edge(id)) {
      printf("[%s] FAIL GICD_ICFGR: SPI %u configured edge, expected level\n", V, id);
      errors++;
    }
  }
  if (errors) goto done;

  // Set-up (baseline only)
  wr32(GICD_BASE + GICD_CTLR_OFF, 0x1u);
  for (k = 0; k < 2; k++) { dt_stop(k); gic_disable(DT_SPI(k)); }
  gic_disable(DT_SPI_C);
  itop(0u);
  itcr(0u);
  for (k = 0; k < 2; k++) gic_clrpend_setup_only(DT_SPI(k));
  gic_clrpend_setup_only(DT_SPI_C);
  if (!wait_set(0u, &s)) {
    printf("[%s] FAIL baseline: SPI set 0x%x pending before ITCR=1\n", V, (unsigned)s);
    errors++;
    goto done;
  }

  // --- No GICD_ICPENDR write from here on ---
  itcr(1u);
  for (k = 0; k < 4; k++) {
    uint32_t r1, m1, r2, m2;
    itop(seq[k]);
    ok = wait_set(exp[k], &s);
    r1 = dt_rd(0, DT_RIS) & 1u;  m1 = dt_rd(0, DT_MIS) & 1u;
    r2 = dt_rd(1, DT_RIS) & 1u;  m2 = dt_rd(1, DT_MIS) & 1u;
    if (seq[k] == 3u) rdv = rd32(DUALTIMER_BASE + DT_ITOP);
    printf("DTMRREC:ITOP_RIS_MIS:%u:%u:%u:%u:%u\n", (unsigned)seq[k], (unsigned)r1,
           (unsigned)m1, (unsigned)r2, (unsigned)m2);
    if (!ok) {
      printf("[%s] FAIL ITOP=%u: SPI set (b0=73 b1=74 b2=75) exp 0x%x got 0x%x\n", V,
             (unsigned)seq[k], (unsigned)exp[k], (unsigned)s);
      errors++;
      if (seq[k] != 0u) ok75 = 0;
      continue;
    }
    if (seq[k] == 1u) printf("DTMRCOV:ITOP:itop_forces_spi73:TIMER1\n");
    if (seq[k] == 2u) printf("DTMRCOV:ITOP:itop_forces_spi74:TIMER2\n");
    if (seq[k] == 3u && ok75) printf("DTMRCOV:ITOP:itop_forces_spi75_or:BOTH\n");
    if (seq[k] == 0u) printf("DTMRCOV:ITOP:itop_zero_depends:BOTH\n");
  }
  printf("DTMRREC:ITOP_READ:0x%08x\n", (unsigned)rdv);

  // ITCR=0: ITOP must not drive the outputs
  itop(3u);
  itcr(0u);
  ok = wait_set(0u, &s);
  if (ok) printf("DTMRCOV:ITOP:itcr0_ignores_itop:BOTH\n");
  else { printf("[%s] FAIL ITCR=0 ITOP=3: SPI set 0x%x, expected none\n", V, (unsigned)s); errors++; }
  itop(0u);

  // Record only: forced result with INTEN=0 on both timers
  for (k = 0; k < 2; k++) dt_wr(k, DT_CTRL, 0u);
  itcr(1u);
  for (k = 0; k < 3; k++) {
    itop((uint32_t)k + 1u);
    for (n = 0; n < 20u; n++) s = spi_set();
    printf("DTMRREC:ITOP_INTEN0:%u:%u:%u:%u\n", (unsigned)(k + 1), (unsigned)(s & 1u),
           (unsigned)((s >> 1) & 1u), (unsigned)((s >> 2) & 1u));
  }
  itop(0u);
  itcr(0u);
  for (k = 0; k < 2; k++) dt_stop(k);
  if (!wait_set(0u, &s)) {
    printf("[%s] FAIL after ITCR=0 ITOP=0 (INTEN=0 record): SPI set 0x%x\n", V, (unsigned)s);
    errors++;
  }

  // Normal operation restored: Timer 1 expiry pends SPI 73, INTCLR de-pends it
  dt_wr(0, DT_LOAD, 0x200u);
  dt_wr(0, DT_CTRL, DT_ENABLE | DT_MODE | DT_INTEN | DT_SIZE32);
  ok = 0;
  for (n = 0; n < POLL_READS; n++)
    if (dt_rd(0, DT_MIS) & 1u) { ok = 1; break; }
  ok = ok && gic_wait(DT_SPI(0), 1u, GIC_POLL_READS);
  dt_wr(0, DT_CTRL, DT_MODE | DT_INTEN | DT_SIZE32);      // ENABLE=0, INTEN=1
  dt_wr(0, DT_INTCLR, 1u);
  k = gic_wait(DT_SPI(0), 0u, GIC_POLL_READS);
  if (ok && k) printf("DTMRCOV:ITOP:itcr0_normal_expiry:BOTH\n");
  else {
    printf("[%s] FAIL normal expiry after ITCR=0: pend=%d depend=%d\n", V, ok, k);
    errors++;
  }
  dt_stop(0);
  dt_wr(0, DT_LOAD, 0u);

done:
  itop(0u);
  itcr(0u);
  printf("Total number of dual timer ITCR/ITOP errors: %d\n", errors);
  if (errors == 0) { printf("TEST PASSED\n"); TEST_PASS(); }
  else             { printf("TEST FAILED\n"); TEST_FAIL(); }
  while (1) { }
}
