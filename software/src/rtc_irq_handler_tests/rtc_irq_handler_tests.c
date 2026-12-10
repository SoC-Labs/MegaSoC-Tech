//==============================================================================
// rtc_irq_handler_tests.c -- MegaSoC PL031 RTCINTR (GIC SPI 97) taken as a
//                            real asynchronous CPU IRQ (tc_rtc_irq_handler)
//
// Written 2026-11-25 (RTC 8-path close-out, Phase 3, test-agent) from
// verif/spec/megasoc_spec.md 5.9.5 D1/D2, 5.9.3 (forced RTCINTR, T1-T4), 5.9
// interrupt cycle (RTCINTR level held until RTCICR), 5.9.1 guidance 3/4,
// 5.3.3 R6 (level), 11 A43, and the vplan item. No RTL read.
//
// vplan: MEGASOC-IRQ-008 (rtc_irq), vehicle of MEGASOC-IRQ-025 /
// wdog_irq_handler_tests (MEGASOC-IRQ-007).
//
// Vector path (reused, nothing shared modified): vect_64.s IRQ slot ->
// gic400.c irq_handler() reads GICC_IAR, calls the handler registered with
// gic_install_handler() with the IAR id, then writes GICC_EOIR with the IAR
// value (so every handler-side write below happens BEFORE the EOI), loops until
// GICC_IAR is spurious, eret. PSTATE.I unmasked with enable_irq().
//
// REQUIRES SIM_FAST_RTC=yes for half (b) (CLK1HZ tick = 2^15 PCLK).
// Set-up: GICD_CTLR=1, GICC_CTLR=1, PMR=0xFF; GICD_ICFGR6 bit 3 = 0 (level,
// checked); SPI 97 priority (read) < PMR; SPI 97 enabled; IPRIORITYR /
// ITARGETSR only read; no GICD_ICPENDR write anywhere. Main waits on a
// handler-set flag bounded with TIMER0 and never reads GIC or RTC while waiting.
//  Half (a), forced: RTCIMSC=0, RTCITOP=0, RTCITCR=0x1 (T1, T2), RTCITOP=0x1.
//    Handler: IAR id, SPI 97 active bit, RTCRIS/RTCMIS (record, A43), writes
//    RTCITOP=0 (drops the forced level) and reads it back 0, returns -> EOIR.
//    After return: re-entry window, entries, pending/active; then RTCITOP=0,
//    RTCITCR=0 (T1 order).
//  Half (b), real match: RTCITCR=0; RTCCR=1; first non-zero RTCDR (<= 1 tick
//    + slack), then the next tick boundary R (fresh value, as
//    rtc_match_alarm_tests); RTCMR=R+K (K=3, relative to the read, guidance 3);
//    RTCICR=1; RTCIMSC=1. No printf in this sequence. Handler: IAR id, active
//    bit, RTCDR, RTCRIS/RTCMIS at entry (must be 1: real match), writes
//    RTCICR=1, reads RTCRIS[0]=0 and RTCMIS[0]=0, returns -> EOIR. Re-entry
//    window of 1.25 ticks (covers the rest of the matching tick).
//  Both halves: exactly one handler entry and SPI 97 not pending (GICD_ISPENDR3
//  bit 1) after return; not active after return (EOI done); PSTATE.I still
//  unmasked; no abort. At the end GICC_IAR must read spurious.
// Markers RTCCOV:IRQH:{itop_handler_entered,itop_iar_id_97,itop_eoi_clean_return,
//   match_handler_entered,match_iar_id_97,match_icr_clears_in_handler,
//   match_eoi_clean_return,spi97_no_reentry} (latched in the handler, printed
//   after return, each only after its check passed).
// Records: RTCREC:IRQH_ITOP_RIS_MIS:<ris>:<mis>, IRQH_MATCH_TARGET:<rtcdr>:<rtcmr>,
//   IRQH_MATCH_RTCDR:<rtcdr>, IRQH_ENTRIES:<itop_count>:<match_count>.
// Knobs: TEST_VERBOSITY=1, RTC_IRQH_K=<ticks> (default 3), RTC_TICK, RTC_LAG_SLACK.
// Expected sim length: boot (~4.4 ms) + ~7 ticks (~2.5 ms) in SIM_FAST_RTC.
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "sys_intr_map.h"
#include "gic400.h"
#include "irq.h"
#include "rtc_common.h"

#define V   "MEGASOC-IRQ-008"
#define CP  "IRQH"
#ifndef RTC_IRQH_K
#define RTC_IRQH_K    3u
#endif
#define MAX_IRQ_ID    512u
#define RUNAWAY_LIMIT 20
#define ITOP_WAIT     200000u                    // PCLK, forced half (no CLK1HZ)
#define ITOP_REENTRY  20000u                     // PCLK re-entry window, forced half
#define MATCH_REENTRY (RTC_TICK + RTC_TICK / 4u) // rest of the matching tick

enum { PH_NONE = 0, PH_ITOP = 1, PH_MATCH = 2 };

static volatile int      g_phase, g_flag, g_unexpected, g_unexp_id, g_abort_count;
static volatile int      g_cnt[3];
static volatile uint32_t g_iar[3], g_act[3];
static volatile uint32_t g_itop_ris, g_itop_mis, g_itop_rb;
static volatile uint32_t g_m_dr, g_m_ris0, g_m_mis0, g_m_ris1, g_m_mis1;

void abort_handler(void) { g_abort_count++; }

static void rtc_irq(int num, int source)
{
  int ph = g_phase;
  (void)source;
  if ((unsigned)num != RTC_SPI) {
    g_unexpected++;
    g_unexp_id = num;
    gic_disable((unsigned)num);
    return;
  }
  if (ph != PH_ITOP && ph != PH_MATCH) {               // SPI 97 outside a half
    g_unexpected++;
    g_unexp_id = num;
    rtc_wr(RTC_ITOP, 0u);
    rtc_wr(RTC_IMSC, 0u);
    rtc_wr(RTC_ICR, 1u);
    return;
  }
  g_cnt[ph]++;
  if (g_cnt[ph] == 1) {
    g_iar[ph] = (uint32_t)num;                         // GICC_IAR id from irq_handler()
    g_act[ph] = gicd_bit(GICD_ISACTIVER_OFF, RTC_SPI);
    if (ph == PH_ITOP) {
      g_itop_ris = rtc_rd(RTC_RIS);                    // A43: record only
      g_itop_mis = rtc_rd(RTC_MIS);
      rtc_wr(RTC_ITOP, 0u);                            // drop the forced level before EOI
      g_itop_rb = rtc_rd(RTC_ITOP);
    } else {
      g_m_dr = rtc_rd(RTC_DR);
      g_m_ris0 = rtc_rd(RTC_RIS);
      g_m_mis0 = rtc_rd(RTC_MIS);
      rtc_wr(RTC_ICR, 1u);                             // RTCINTR level held until RTCICR
      g_m_ris1 = rtc_rd(RTC_RIS);
      g_m_mis1 = rtc_rd(RTC_MIS);
    }
    g_flag = 1;
  } else {                                             // re-entry: stop a storm
    if (ph == PH_ITOP) rtc_wr(RTC_ITOP, 0u);
    else { rtc_wr(RTC_ICR, 1u); rtc_wr(RTC_IMSC, 0u); }
  }
  if (g_cnt[ph] >= RUNAWAY_LIMIT) gic_disable(RTC_SPI);
}

// Wait for the handler flag (TIMER0 only), then a re-entry window with IRQs open.
static int wait_flag(uint32_t max_cyc, uint32_t reentry)
{
  uint32_t t0 = ref_now();
  while (!g_flag && (uint32_t)(ref_now() - t0) < max_cyc) { }
  if (!g_flag) return 0;
  ref_wait(reentry);
  return 1;
}

int main(void)
{
  int errors = 0, e, entered_a = 0, entered_b = 0, setup_b = 0;
  unsigned id;
  uint64_t daif0, daif_a = 0, daif_b = 0;
  uint32_t o_dct, o_cct, o_pmr, pmr, prio, tgt, edge, iar;
  uint32_t pend_a = 1, act_a = 1, pend_b = 1, act_b = 1, calls_a = 0, calls_b = 0;
  uint32_t r0 = 0, r = 0, t_w, t_nz, t_r, target = 0, mr = 0;

  UartStdOutInit();
  printf("MegaSoC PL031 RTC real IRQ handler test (tc_rtc_irq_handler), vplan %s\n", V);
  printf("[%s] requires SIM_FAST_RTC=yes (tick=%u PCLK), K=%u\n", V, (unsigned)RTC_TICK,
         (unsigned)RTC_IRQH_K);
  daif0 = read_daif();
  disable_irq();
  ref_start();
  errors += ck(V, "RTC_INTR (sys_intr_map.h) = 97", RTC_SPI, (uint32_t)RTC_INTR);

  // ---- RTC quiet state (first RTC accesses of this boot) ----
  errors += ck(V, "RTCCR = 0 at entry", 0u, rtc_rd(RTC_CR) & 1u);
  errors += ck(V, "RTCITCR[0] = 0 at entry", 0u, rtc_rd(RTC_ITCR) & 1u);
  rtc_wr(RTC_IMSC, 0u);
  rtc_wr(RTC_ITOP, 0u);

  // ---- GIC set-up (no ICPENDR / IPRIORITYR / ITARGETSR writes) ----
  o_dct = rd32(GICD_BASE + GICD_CTLR_OFF);
  o_cct = rd32(GICC_BASE + GICC_CTLR_OFF);
  o_pmr = rd32(GICC_BASE + GICC_PMR_OFF);
  for (id = 0; id < MAX_IRQ_ID; id++) gic_install_handler(id, &rtc_irq);
  wr32(GICD_BASE + GICD_CTLR_OFF, o_dct | 1u);
  wr32(GICC_BASE + GICC_CTLR_OFF, o_cct | 1u);
  wr32(GICC_BASE + GICC_PMR_OFF, 0xFFu);
  pmr = rd32(GICC_BASE + GICC_PMR_OFF) & 0xFFu;
  prio = gic_byte(GICD_IPRIORITYR_OFF, RTC_SPI);
  tgt = gic_byte(GICD_ITARGETSR_OFF, RTC_SPI);
  edge = gic_icfgr_edge(RTC_SPI);
  printf("[%s] set-up: PMR=0x%x prio97=0x%x itargets97=0x%x (info) icfgr_edge=%u\n", V,
         (unsigned)pmr, (unsigned)prio, (unsigned)tgt, (unsigned)edge);
  errors += ck(V, "GICD_ICFGR6 bit 3 = 0 (SPI 97 level)", 0u, edge);
  errors += ck_true(V, "SPI 97 priority above GICC_PMR (prio < PMR)", prio < pmr);
  errors += ck(V, "SPI 97 not pending before the stimulus", 0u, gic_pend(RTC_SPI));
  gic_enable(RTC_SPI);
  errors += ck(V, "SPI 97 enabled", 1u, gicd_bit(GICD_ISENABLER_OFF, RTC_SPI));
  if (errors) {
    printf("[%s] FAIL: set-up checks failed, stimulus not applied\n", V);
    goto restore;
  }
  g_unexpected = 0; g_unexp_id = -1; g_abort_count = 0;
  g_cnt[PH_ITOP] = 0; g_cnt[PH_MATCH] = 0;
  g_iar[PH_ITOP] = 0xFFFFu; g_iar[PH_MATCH] = 0xFFFFu;
  g_itop_rb = 0xFFu; g_m_ris1 = 0xFFu; g_m_mis1 = 0xFFu;
  enable_irq();
  errors += ck(V, "PSTATE.I unmasked", 0u, (uint32_t)((read_daif() >> 7) & 1u));

  // ================= half (a): forced RTCINTR via RTCITCR/RTCITOP =================
  g_flag = 0;
  g_phase = PH_ITOP;
  rtc_wr(RTC_ITCR, 1u);                                // ITEN only, [2:1]=0 (T1: ITOP=0 above)
  rtc_wr(RTC_ITOP, 1u);
  entered_a = wait_flag(ITOP_WAIT, ITOP_REENTRY);
  calls_a = (uint32_t)g_cnt[PH_ITOP];
  daif_a = read_daif();
  pend_a = gic_pend(RTC_SPI);
  act_a = gicd_bit(GICD_ISACTIVER_OFF, RTC_SPI);
  rtc_wr(RTC_ITOP, 0u);                                // T1: ITOP first, then ITCR
  rtc_wr(RTC_ITCR, 0u);
  g_phase = PH_NONE;

  printf("RTCREC:IRQH_ITOP_RIS_MIS:0x%x:0x%x\n", (unsigned)g_itop_ris, (unsigned)g_itop_mis);
  printf("[%s] (a) calls=%u iar=%u act_in=%u itop_rb=0x%x | after: pend=%u act=%u\n", V,
         (unsigned)calls_a, (unsigned)g_iar[PH_ITOP], (unsigned)g_act[PH_ITOP],
         (unsigned)g_itop_rb, (unsigned)pend_a, (unsigned)act_a);
  e  = ck(V, "(a) handler entered after RTCITOP=1 (main polled TIMER0 only)", 1u, (uint32_t)entered_a);
  errors += e;
  cov(CP, "itop_handler_entered", e);
  e  = ck(V, "(a) GICC_IAR id in handler", RTC_SPI, g_iar[PH_ITOP]);
  e += ck(V, "(a) no unexpected IRQ id", 0u, (uint32_t)g_unexpected);
  errors += e;
  cov(CP, "itop_iar_id_97", e);
  e  = ck(V, "(a) SPI 97 active inside the handler (acknowledged)", 1u, g_act[PH_ITOP]);
  e += ck(V, "(a) RTCITOP[0] reads 0 after the handler write (before EOI)", 0u, g_itop_rb & 1u);
  e += ck(V, "(a) SPI 97 not active after return (GICC_EOIR 97 written)", 0u, act_a);
  e += ck(V, "(a) PSTATE.I still unmasked after eret", 0u, (uint32_t)((daif_a >> 7) & 1u));
  e += ck(V, "(a) no CPU abort", 0u, (uint32_t)g_abort_count);
  e += ck_true(V, "(a) handler was entered", entered_a);
  errors += e;
  cov(CP, "itop_eoi_clean_return", e);

  // ================= half (b): real RTCDR == RTCMR match =================
  // No printf from the RTCCR write to the RTCIMSC write (guidance 3).
  rtc_wr(RTC_ITCR, 0u);
  t_w = ref_now();
  rtc_wr(RTC_CR, 1u);
  r0 = rtc_wait_nonzero(2u * RTC_TICK + RTC_LAG_SLACK, &t_nz);
  if (r0 != 0u) {
    r = rtc_wait_change(r0, RTC_TICK + RTC_LAG_SLACK, &t_r);   // fresh tick boundary
    if (r != r0) {
      target = r + RTC_IRQH_K;
      rtc_wr(RTC_MR, target);
      rtc_wr(RTC_ICR, 1u);                             // clear any stale RIS
      g_flag = 0;
      g_phase = PH_MATCH;
      rtc_wr(RTC_IMSC, 1u);
      setup_b = 1;
      entered_b = wait_flag((RTC_IRQH_K + 3u) * RTC_TICK, MATCH_REENTRY);
    }
  }
  calls_b = (uint32_t)g_cnt[PH_MATCH];
  daif_b = read_daif();
  pend_b = gic_pend(RTC_SPI);
  act_b = gicd_bit(GICD_ISACTIVER_OFF, RTC_SPI);
  mr = rtc_rd(RTC_MR);
  rtc_wr(RTC_IMSC, 0u);
  g_phase = PH_NONE;

  printf("[%s] (b) first non-zero RTCDR %u after %u PCLK; tick boundary -> %u\n", V,
         (unsigned)r0, (unsigned)(t_nz - t_w), (unsigned)r);
  printf("RTCREC:IRQH_MATCH_TARGET:%u:%u\n", (unsigned)r, (unsigned)mr);
  if (entered_b) printf("RTCREC:IRQH_MATCH_RTCDR:%u\n", (unsigned)g_m_dr);
  printf("[%s] (b) calls=%u iar=%u act_in=%u ris/mis entry=0x%x/0x%x after icr=0x%x/0x%x\n", V,
         (unsigned)calls_b, (unsigned)g_iar[PH_MATCH], (unsigned)g_act[PH_MATCH],
         (unsigned)g_m_ris0, (unsigned)g_m_mis0, (unsigned)g_m_ris1, (unsigned)g_m_mis1);
  printf("[%s] (b) after: pend=%u act=%u\n", V, (unsigned)pend_b, (unsigned)act_b);

  e  = ck_true(V, "(b) RTCDR non-zero within 2 ticks of RTCCR=1 (SIM_FAST_RTC build?)", r0 != 0u);
  e += ck_true(V, "(b) RTCDR ticked (tick boundary found)", setup_b);
  e += ck(V, "(b) RTCMR reads the programmed target", target, mr);
  e += ck(V, "(b) handler entered within K+3 ticks (main polled TIMER0 only)", 1u, (uint32_t)entered_b);
  e += ck(V, "(b) RTCRIS[0]=1 at handler entry (real match)", 1u, g_m_ris0 & 1u);
  e += ck(V, "(b) RTCMIS[0]=1 at handler entry", 1u, g_m_mis0 & 1u);
  errors += e;
  cov(CP, "match_handler_entered", e);
  e  = ck(V, "(b) GICC_IAR id in handler", RTC_SPI, g_iar[PH_MATCH]);
  e += ck(V, "(b) no unexpected IRQ id", 0u, (uint32_t)g_unexpected);
  errors += e;
  cov(CP, "match_iar_id_97", e);
  e  = ck(V, "(b) RTCRIS[0]=0 after RTCICR in handler", 0u, g_m_ris1 & 1u);
  e += ck(V, "(b) RTCMIS[0]=0 after RTCICR in handler", 0u, g_m_mis1 & 1u);
  e += ck_true(V, "(b) handler was entered", entered_b);
  errors += e;
  cov(CP, "match_icr_clears_in_handler", e);
  e  = ck(V, "(b) SPI 97 active inside the handler (acknowledged)", 1u, g_act[PH_MATCH]);
  e += ck(V, "(b) SPI 97 not active after return (GICC_EOIR 97 written)", 0u, act_b);
  e += ck(V, "(b) PSTATE.I still unmasked after eret", 0u, (uint32_t)((daif_b >> 7) & 1u));
  e += ck(V, "(b) no CPU abort", 0u, (uint32_t)g_abort_count);
  e += ck_true(V, "(b) handler was entered", entered_b);
  errors += e;
  cov(CP, "match_eoi_clean_return", e);

  // ================= both halves: no re-entry =================
  printf("RTCREC:IRQH_ENTRIES:%u:%u\n", (unsigned)calls_a, (unsigned)calls_b);
  e  = ck(V, "(a) handler entries (forced half)", 1u, calls_a);
  e += ck(V, "(a) SPI 97 not pending after return (GICD_ISPENDR3 bit 1)", 0u, pend_a);
  e += ck(V, "(b) handler entries (match half, incl. 1.25-tick window)", 1u, calls_b);
  e += ck(V, "(b) SPI 97 not pending after return (GICD_ISPENDR3 bit 1)", 0u, pend_b);
  errors += e;
  cov(CP, "spi97_no_reentry", e);

  disable_irq();
  iar = rd32(GICC_BASE + GICC_IAR_OFF) & IAR_ID_MASK;
  if (iar != SPURIOUS_ID) wr32(GICC_BASE + GICC_EOIR_OFF, iar);
  errors += ck(V, "GICC_IAR spurious at the end (nothing left pending)", SPURIOUS_ID, iar);
  if (errors == 0) printf("[%s] PASS: SPI 97 taken as IRQ (forced and real match), cleared, EOI\n", V);

restore:
  disable_irq();
  g_phase = PH_NONE;
  rtc_wr(RTC_IMSC, 0u);
  rtc_wr(RTC_ICR, 1u);
  rtc_wr(RTC_ITOP, 0u);
  rtc_wr(RTC_ITCR, 0u);
  gic_disable(RTC_SPI);
  for (id = 0; id < MAX_IRQ_ID; id++) gic_install_handler(id, 0);
  wr32(GICC_BASE + GICC_PMR_OFF, o_pmr);
  wr32(GICC_BASE + GICC_CTLR_OFF, o_cct);
  wr32(GICD_BASE + GICD_CTLR_OFF, o_dct);
  ref_stop();
  if (((daif0 >> 7) & 1u) == 0u) enable_irq();

  printf("Total number of rtc irq handler errors: %d\n", errors);
  if (errors == 0) { printf("TEST PASSED\n"); TEST_PASS(); }
  else             { printf("TEST FAILED\n"); TEST_FAIL(); }
  while (1) { }
  return 0;
}
