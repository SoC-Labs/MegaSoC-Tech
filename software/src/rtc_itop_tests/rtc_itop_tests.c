//==============================================================================
// rtc_itop_tests.c -- MegaSoC PL031 integration test registers RTCITCR /
//                     RTCITOP: forced RTCINTR seen at GIC SPI 97
//                     (tc_rtc_itop)
//
// Written 2026-11-25 (RTC 8-path close-out, Phase 3, test-agent) from
// verif/spec/megasoc_spec.md 5.9.3 (RTCITCR 0x080 / RTCITOP 0x088, hazards
// T1-T4), 5.3.3 R6 (SPI banks level), 11 A43 and the vplan item. No RTL read.
//
// vplan: MEGASOC-RTC-006 (pl031_integration_test_mode_itcr_itop)
//
// Set-up: PSTATE.I masked, RTCIMSC=0 (normal RTCINTR = RIS AND IMSC = 0),
// GICD_CTLR.Enable=1 (a level SPI shows pending only with the distributor on),
// SPI 97 DISABLED at the distributor (no handler acknowledges it), GICD_ICFGR6
// bit 3 = 0 (level, checked), no GICD_ICPENDR write. RTCCR untouched (START=0;
// the ITOP steps do not depend on CLK1HZ). RTCITCR[2:1] always written 0 (T2).
//  (1) itcr_iten_readback: ITOP=0, ITCR=1 -> ITCR[2:0]=1, SPI 97 stays clear
//      (no pulse, T1); ITCR=0 -> ITCR[0]=0.
//  (2) itop_forces_spi97_pending: ITOP=0, ITCR=1, ITOP=1 -> GICD_ISPENDR3 bit 1
//      polls to 1 (<= 100 reads).
//  (3) itop_readback_iten1: with ITEN=1, ITOP[0] reads 1 after writing 1 (step 2)
//      and 0 after writing 0 (step 4) (T4).
//  (4) itop_zero_depends_spi97: ITOP=0 -> bit 1 polls to 0 (<= 100 reads).
//  (5) itcr0_restores_normal: ITOP=1 (pending again), then ITCR=0 with ITOP=1
//      left (deliberate exception to the T1 order, vplan): SPI 97 de-pends and
//      stays clear, ITCR[0] reads 0.
//  Clean-up: ITOP=0 written with ITEN=0, its read recorded (T4), SPI 97 not
//  pending; exit with RTCITCR=0, RTCITOP=0 (TRM 2.2.7/4.3).
// Markers: RTCCOV:ITOP:{itcr_iten_readback,itop_forces_spi97_pending,
//          itop_readback_iten1,itop_zero_depends_spi97,itcr0_restores_normal}
// Records: RTCREC:ITOP_RIS_MIS:<itop>:<ris>:<mis> (A43/T3, itop=1 and itop=0),
//          RTCREC:ITOP_READ_ITEN0:<value>, RTCREC:ITCR_UPPER:<bits_31_1>
// Knobs: TEST_VERBOSITY=1. Expected sim length: boot + < 0.1 ms. Valid in the
// default and SIM_FAST_RTC builds (no CLK1HZ dependence).
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "sys_intr_map.h"
#include "irq.h"
#include "rtc_common.h"

#define V   "MEGASOC-RTC-006"
#define CP  "ITOP"
#define STAY_READS 50u

int main(void)
{
  int errors = 0, e;
  uint32_t o_dct, n, r, ris, mis, itop1, itop0, itcr_up;
  uint32_t was_en;

  UartStdOutInit();
  printf("MegaSoC PL031 RTCITCR/RTCITOP test (tc_rtc_itop), vplan %s\n", V);
  disable_irq();
  errors += ck(V, "RTC_INTR (sys_intr_map.h) = 97", RTC_SPI, (uint32_t)RTC_INTR);

  // ---- set-up ----
  rtc_wr(RTC_IMSC, 0u);
  o_dct = rd32(GICD_BASE + GICD_CTLR_OFF);
  was_en = gicd_bit(GICD_ISENABLER_OFF, RTC_SPI);
  gic_disable(RTC_SPI);
  wr32(GICD_BASE + GICD_CTLR_OFF, o_dct | 1u);
  errors += ck(V, "GICD_ICFGR6 bit 3 = 0 (SPI 97 level)", 0u, gic_icfgr_edge(RTC_SPI));
  errors += ck(V, "SPI 97 disabled at the distributor", 0u, gicd_bit(GICD_ISENABLER_OFF, RTC_SPI));
  errors += ck(V, "RTCITCR[0] = 0 at entry (reset value)", 0u, rtc_rd(RTC_ITCR) & 1u);
  errors += ck(V, "RTCIMSC[0] = 0", 0u, rtc_rd(RTC_IMSC) & 1u);
  errors += ck(V, "SPI 97 not pending before the stimulus", 0u, gic_pend(RTC_SPI));
  if (errors) {
    printf("[%s] FAIL: set-up checks failed, stimulus not applied\n", V);
    goto restore;
  }

  // ---- (1) ITCR.ITEN read-back ----
  e = 0;
  rtc_wr(RTC_ITOP, 0u);                                     // T1: ITOP=0 before ITEN=1
  rtc_wr(RTC_ITCR, 1u);                                     // T2: [2:1]=0
  r = rtc_rd(RTC_ITCR);
  itcr_up = r >> 1;
  e += ck(V, "(1) RTCITCR[0] after writing 0x1", 1u, r & 1u);
  e += ck(V, "(1) RTCITCR[2:1] = 0 after writing 0x1 (T2)", 0u, (r >> 1) & 3u);
  e += ck_true(V, "(1) SPI 97 stays not pending with ITEN=1, ITOP=0 (T1)",
               gic_stays(RTC_SPI, 0u, STAY_READS));
  rtc_wr(RTC_ITCR, 0u);
  r = rtc_rd(RTC_ITCR);
  itcr_up |= r >> 1;
  e += ck(V, "(1) RTCITCR[0] after writing 0x0", 0u, r & 1u);
  printf("RTCREC:ITCR_UPPER:0x%08x\n", (unsigned)itcr_up);
  errors += e;
  cov(CP, "itcr_iten_readback", e);

  // ---- (2) ITOP forces SPI 97 pending ----
  e = 0;
  rtc_wr(RTC_ITOP, 0u);
  rtc_wr(RTC_ITCR, 1u);
  rtc_wr(RTC_ITOP, 1u);
  n = gic_wait(RTC_SPI, 1u, GIC_POLL_READS);
  itop1 = rtc_rd(RTC_ITOP);                                 // T4, ITEN=1
  ris = rtc_rd(RTC_RIS);
  mis = rtc_rd(RTC_MIS);
  printf("RTCREC:ITOP_RIS_MIS:1:0x%x:0x%x\n", (unsigned)ris, (unsigned)mis);
  printf("[%s] (2) ITOP=1: SPI 97 pending after %u read(s) (0 = never)\n", V, (unsigned)n);
  e += ck_true(V, "(2) SPI 97 pending within 100 reads of RTCITOP=1", n != 0u);
  errors += e;
  cov(CP, "itop_forces_spi97_pending", e);

  // ---- (4) ITOP=0 de-pends SPI 97 (and the second half of (3)) ----
  e = 0;
  rtc_wr(RTC_ITOP, 0u);
  n = gic_wait(RTC_SPI, 0u, GIC_POLL_READS);
  itop0 = rtc_rd(RTC_ITOP);
  ris = rtc_rd(RTC_RIS);
  mis = rtc_rd(RTC_MIS);
  printf("RTCREC:ITOP_RIS_MIS:0:0x%x:0x%x\n", (unsigned)ris, (unsigned)mis);
  printf("[%s] (4) ITOP=0: SPI 97 clear after %u read(s) (0 = never)\n", V, (unsigned)n);

  {
    int e3 = 0;
    e3 += ck(V, "(3) RTCITOP[0] reads 1 after writing 1 (ITEN=1, T4)", 1u, itop1 & 1u);
    e3 += ck(V, "(3) RTCITOP[0] reads 0 after writing 0 (ITEN=1, T4)", 0u, itop0 & 1u);
    errors += e3;
    cov(CP, "itop_readback_iten1", e3);
  }

  e += ck_true(V, "(4) SPI 97 not pending within 100 reads of RTCITOP=0", n != 0u);
  e += ck_true(V, "(4) SPI 97 stays not pending", gic_stays(RTC_SPI, 0u, STAY_READS));
  errors += e;
  cov(CP, "itop_zero_depends_spi97", e);

  // ---- (5) ITCR=0 releases the mux with ITOP=1 still written ----
  e = 0;
  rtc_wr(RTC_ITOP, 1u);
  n = gic_wait(RTC_SPI, 1u, GIC_POLL_READS);
  e += ck_true(V, "(5) SPI 97 pending again after RTCITOP=1", n != 0u);
  rtc_wr(RTC_ITCR, 0u);                                     // ITOP left 1 (vplan step 5)
  n = gic_wait(RTC_SPI, 0u, GIC_POLL_READS);
  e += ck_true(V, "(5) SPI 97 not pending within 100 reads of RTCITCR=0", n != 0u);
  e += ck_true(V, "(5) SPI 97 stays not pending (normal RTCINTR = RIS AND IMSC = 0)",
               gic_stays(RTC_SPI, 0u, STAY_READS));
  e += ck(V, "(5) RTCITCR[0] reads 0", 0u, rtc_rd(RTC_ITCR) & 1u);
  printf("[%s] info: RTCITOP read with ITEN=0 and ITOP[0] written 1 = 0x%x (T4, not asserted)\n",
         V, (unsigned)rtc_rd(RTC_ITOP));
  errors += e;
  cov(CP, "itcr0_restores_normal", e);

  // ---- clean-up (TRM 2.2.7 / 4.3: leave ITCR=0, ITOP=0) ----
  rtc_wr(RTC_ITOP, 0u);                                     // written with ITEN=0
  printf("RTCREC:ITOP_READ_ITEN0:0x%x\n", (unsigned)rtc_rd(RTC_ITOP));
  errors += ck(V, "clean-up: SPI 97 not pending", 0u, gic_pend(RTC_SPI));
  errors += ck(V, "clean-up: RTCITCR[0] = 0", 0u, rtc_rd(RTC_ITCR) & 1u);
  if (errors == 0) printf("[%s] PASS: RTCITOP forces/releases SPI 97, ITCR=0 restores normal\n", V);

restore:
  rtc_wr(RTC_ITOP, 0u);                                     // T1 order on every exit
  rtc_wr(RTC_ITCR, 0u);
  wr32(GICD_BASE + GICD_CTLR_OFF, o_dct);
  if (was_en) gic_enable(RTC_SPI);

  printf("Total number of rtc itop errors: %d\n", errors);
  if (errors == 0) { printf("TEST PASSED\n"); TEST_PASS(); }
  else             { printf("TEST FAILED\n"); TEST_FAIL(); }
  while (1) { }
  return 0;
}
