//==============================================================================
// rtc_warm_reset_tests.c -- MegaSoC PL031 RTC state across a software warm
//                           reset, TRM 2.3.1 expectations (tc_rtc_warm_reset)
//
// 2026-11-25 evening REWRITE (RTC TRM-following decision, test-agent).
// Backup of the previous version (which asserted the measured "everything
// cleared by a warm reset" behaviour of spec 5.9.4 RR1-RR5): .c.bak_20261125_trm.
//
// USER DECISION 2026-11-25: the Arm PL031 is treated as correct and the test
// FOLLOWS THE TRM (DDI0224C r1p3, verif/spec_sources/arm_docs/extracted/
// ddi0224c_raw.txt):
//   2.3.1  nRTCRST must only be generated from nPOR, not a soft reset (else the
//          RTC value is lost); nPOR resets the Match Register and the offset
//          register; PRESETn may come from a soft reset. A soft (warm) reset
//          therefore must KEEP the RTC value, the match value and the counter.
//   3.3.4  RTCCR[0]: after the RTC is enabled, do not write to it -> RTCCR is
//          written once (boot 1) and never in boot 2.
//   2.2.4  RTCDR = RTC value (counter + offset); 2.2.6 free-running counter.
//
// EXPECTED RESULT ON THE CURRENT MegaSoC GLUE: FAIL. nPOR and nRTCRST are tied
// to the warm-reset PRESETn (spec 5.9.4 glue finding G-RTC-1, fix decision
// pending), so the warm reset clears the RTC value, RTCMR and RTCCR. The
// warm_rtc_value_kept / warm_match_reg_kept / warm_counter_still_running
// checks are the intended TRM-based detection of that glue bug; they should
// pass once the G-RTC-1 fix is applied. Boot 2 is bounded (no wait on RTC
// state), so it reaches a clean verdict when RTCDR reads 0 / RTCCR is 0.
//
// vplan: MEGASOC-RTC-007. PL031 is Arm IP: register boundary only, no RTL.
//
// REQUIRES SIM_FAST_RTC=yes (CLK1HZ tick = 2^15 PCLK). Boot is selected from
// RESET_STATUS (on PORESETn, survives the warm reset).
//  Boot 1 (POR boot, PORESET set, no SW/WDOG/DBG): SPI 97 disabled at the
//    distributor; RTCIMSC=0; RTCCR=1 (the only RTCCR write of the test); wait
//    for the first non-zero RTCDR; RTCLR=0x00100000 (wait until RTCDR >= LOAD);
//    RTCMR = RTCDR + 0x1000 (about 4096 ticks ahead: no match before the
//    reset); RTCICR=1. Read back and check (no reset if not in place), record
//    WARM_PRE. After the UART drain: read RTCDR as P1 and save P1 and M1 in
//    SRAM at 0x0080_C000 (retained across warm reset) with a magic and
//    complements. W1C RESET_STATUS, RESET_REQ[0]=1 (SWRESET); FAIL if
//    execution continues. (TIMER0 is reset by the warm reset; no time
//    reference crosses the reset, only P1/M1.)
//  Boot 2 (RESET_STATUS = SWRESET only). RTC registers are read first in
//    main(); RTCCR, RTCLR and RTCMR are never written in boot 2.
//    warm_rtc_value_kept        RTCDR (first read) >= P1      (2.3.1)
//    warm_match_reg_kept        RTCMR == M1                   (2.3.1, nPOR)
//    warm_counter_still_running RTCDR +1 per tick over >= 2 ticks, no RTCCR
//                               write                         (2.3.1, 2.2.6)
//    warm_spi97_not_pending     GICD_CTLR=1, SPI 97 disabled, level
//                               (ICFGR6 bit 3 = 0), not pending over 100 reads
// Records: RTCREC:RESET_STATUS_AT_BOOT:<por|swreset>:<word>,
//   RTCREC:WARM_PRE:<rtcdr>:<rtcmr>:<rtccr>, RTCREC:WARM_SNAP:<p1>:<m1>:<ok>,
//   RTCREC:WARM_POST_RTCDR:<v>, RTCREC:WARM_POST_RTCCR/RTCIMSC/RTCRIS/RTCMIS:<v>
// Knobs: TEST_VERBOSITY=1, RTC_TICK, RTC_SAMPLE_DIV, RTC_LAG_SLACK.
// Expected sim length: boot 1 (~4.4 ms) + ~2 ticks + drain + boot 2 (~4.4 ms)
// + ~2 ticks: about 11 ms simulated.
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "sys_intr_map.h"
#include "irq.h"
#include "rtc_common.h"

#define V   "MEGASOC-RTC-007"
#define CP  "WARM"
#define LR_VALUE    0x00100000u
#define MR_AHEAD    0x1000u
#define RUN_TICKS   2u
#ifndef RTC_SAMPLE_DIV
#define RTC_SAMPLE_DIV  8u
#endif
#define MAX_SAMPLES 64u
#define G_RTC_1_MSG "RTC value lost across warm reset -- TRM 2.3.1 violation, see spec G-RTC-1"

// Boot-1 record in SRAM (retained across the warm reset)
#define SNAP_ADDR  0x0080C000UL
#define SNAP_MAGIC 0x52545732u                   // "RTW2"
typedef struct { uint32_t magic, p1, p1_inv, m1, m1_inv; } snap_t;
#define SNAP ((volatile snap_t *)SNAP_ADDR)

static inline void dsb_isb(void)
{ __asm__ volatile ("dsb sy" ::: "memory"); __asm__ volatile ("isb" ::: "memory"); }
static void snap_clean(void)
{ __asm__ volatile ("dc cvac, %0" : : "r"(SNAP_ADDR) : "memory"); dsb_isb(); }
static void snap_invalidate(void)
{ __asm__ volatile ("dc civac, %0" : : "r"(SNAP_ADDR) : "memory"); dsb_isb(); }

static void fail_stop(const char *why, int errors)
{
  printf("[%s] FAIL: %s\n", V, why);
  printf("Total errors: %d\n", errors ? errors : 1);
  printf("TEST FAILED\n");
  TEST_FAIL();
  while (1) { }
}

// ---------------------------------------------------------------- boot 1
static void boot1(uint32_t entry)
{
  int e = 0;
  uint32_t v1, cur, m1, p1, t, t0, cr, mr, dr;

  printf("RTCREC:RESET_STATUS_AT_BOOT:por:0x%08x\n", (unsigned)entry);
  gic_disable(RTC_SPI);                                // no handler, no IRQ
  rtc_wr(RTC_IMSC, 0u);

  rtc_wr(RTC_CR, 1u);                                  // the ONLY RTCCR write (3.3.4)
  v1 = rtc_wait_nonzero(2u * RTC_TICK + RTC_LAG_SLACK, &t);
  if (v1 == 0u) fail_stop("RTCDR still 0 after RTCCR=1 (SIM_FAST_RTC build?), no reset done", 1);

  rtc_wr(RTC_LR, LR_VALUE);
  t0 = ref_now();
  do { cur = rtc_rd(RTC_DR); }
  while (cur < LR_VALUE && (uint32_t)(ref_now() - t0) < RTC_TICK);
  m1 = cur + MR_AHEAD;
  rtc_wr(RTC_MR, m1);
  rtc_wr(RTC_ICR, 1u);

  cr = rtc_rd(RTC_CR); mr = rtc_rd(RTC_MR); dr = rtc_rd(RTC_DR);
  printf("RTCREC:WARM_PRE:0x%x:0x%x:0x%x\n", (unsigned)dr, (unsigned)mr, (unsigned)cr);
  // The non-default state must be in place, or the boot-2 checks are vacuous.
  e += ck(V, "pre-reset RTCCR[0]", 1u, cr & 1u);
  e += ck(V, "pre-reset RTCMR readback", m1, mr);
  e += ck(V, "pre-reset RTCLR readback", LR_VALUE, rtc_rd(RTC_LR));
  e += ck_true(V, "pre-reset RTCDR >= RTCLR value and < RTCMR",
               dr >= LR_VALUE && dr < m1);
  if (e) fail_stop("pre-reset RTC state not programmed (no reset done)", e);

  if (rs_clear(RESET_STATUS_ALL_Msk)) fail_stop("RESET_STATUS not cleared", 1);
  printf("[%s] POR boot: RTC loaded 0x%x, match 0x%x; RESET_REQ.SWRESET\n", V,
         (unsigned)LR_VALUE, (unsigned)m1);
  rtc_uart_drain();
  p1 = rtc_rd(RTC_DR);                                 // latest RTC value before the reset
  SNAP->magic = SNAP_MAGIC;
  SNAP->p1 = p1;  SNAP->p1_inv = ~p1;
  SNAP->m1 = m1;  SNAP->m1_inv = ~m1;
  snap_clean();
  MEGASOC_RESETCTRL->RESET_REQ = RESET_REQ_SWRESET_Msk;
  ref_wait(1000000u);
  fail_stop("execution continued after RESET_REQ.SWRESET", 1);
}

// ---------------------------------------------------------------- boot 2
static void boot2(uint32_t entry, const uint32_t *f)
{
  int errors = 0, e;
  uint32_t snap_ok, p1 = 0, m1 = 0, o_dct, dct, t0, now, span, inc, ok;
  uint32_t tv[MAX_SAMPLES], vv[MAX_SAMPLES];
  unsigned n = 0, i, bad = 0;

  printf("RTCREC:RESET_STATUS_AT_BOOT:swreset:0x%08x\n", (unsigned)entry);
  printf("RTCREC:WARM_POST_RTCDR:%u\n", (unsigned)f[6]);
  printf("RTCREC:WARM_POST_RTCCR:0x%x\n", (unsigned)f[0]);
  printf("RTCREC:WARM_POST_RTCIMSC:0x%x\n", (unsigned)f[3]);
  printf("RTCREC:WARM_POST_RTCRIS:0x%x\n", (unsigned)f[4]);
  printf("RTCREC:WARM_POST_RTCMIS:0x%x\n", (unsigned)f[5]);
  printf("[%s] after SWRESET: CR=0x%x MR=0x%x LR=0x%x IMSC=0x%x RIS=0x%x MIS=0x%x DR=0x%x\n", V,
         (unsigned)f[0], (unsigned)f[1], (unsigned)f[2], (unsigned)f[3], (unsigned)f[4],
         (unsigned)f[5], (unsigned)f[6]);

  snap_invalidate();
  snap_ok = (SNAP->magic == SNAP_MAGIC) && (SNAP->p1_inv == ~SNAP->p1) &&
            (SNAP->m1_inv == ~SNAP->m1);
  if (snap_ok) { p1 = SNAP->p1; m1 = SNAP->m1; }
  printf("RTCREC:WARM_SNAP:0x%x:0x%x:%u\n", (unsigned)p1, (unsigned)m1, (unsigned)snap_ok);

  // warm_rtc_value_kept (TRM 2.3.1: soft reset must not lose the RTC value)
  e = ck_true(V, "boot-1 P1/M1 retained in SRAM (magic + complement)", snap_ok);
  if (snap_ok && f[6] < p1) {
    printf("[%s] FAIL warm_rtc_value_kept: RTCDR 0x%x < pre-reset 0x%x\n", V,
           (unsigned)f[6], (unsigned)p1);
    printf("[%s] FAIL %s\n", V, G_RTC_1_MSG);
    e++;
  }
  errors += e;
  cov(CP, "warm_rtc_value_kept", e);

  // warm_match_reg_kept (TRM 2.3.1: Match Register is on nPOR only)
  e = snap_ok ? 0 : 1;
  if (snap_ok && f[1] != m1) {
    printf("[%s] FAIL warm_match_reg_kept: RTCMR 0x%x, expected 0x%x (boot-1 value)\n", V,
           (unsigned)f[1], (unsigned)m1);
    printf("[%s] FAIL %s (match register reset)\n", V, G_RTC_1_MSG);
    e++;
  }
  if (!snap_ok) printf("[%s] FAIL warm_match_reg_kept: no boot-1 snapshot\n", V);
  errors += e;
  cov(CP, "warm_match_reg_kept", e);

  // warm_counter_still_running: sample RTCDR (no RTCCR write), bounded by TIMER0
  t0 = ref_now();
  for (;;) {
    now = ref_now();
    if (n == MAX_SAMPLES) n--;
    tv[n] = now; vv[n] = rtc_rd(RTC_DR); n++;
    if ((uint32_t)(now - t0) >= RUN_TICKS * RTC_TICK) break;
    ref_wait(RTC_TICK / RTC_SAMPLE_DIV);
  }
  span = tv[n - 1] - tv[0];
  inc = vv[n - 1] - vv[0];
  for (i = 1; i < n; i++)
    if (vv[i] < vv[i - 1] || vv[i] > vv[i - 1] + 1u) { bad = i; break; }
  printf("[%s] RTCDR without RTCCR write: %u samples, %u @0 .. %u @%u PCLK\n", V, n,
         (unsigned)vv[0], (unsigned)vv[n - 1], (unsigned)span);
  e = 0;
  if (bad) {
    printf("[%s] FAIL warm_counter_still_running: step %u -> %u (sample %u) not 0 or +1\n", V,
           (unsigned)vv[bad - 1], (unsigned)vv[bad], bad);
    e++;
  }
  ok = vv[0] != 0u && vv[n - 1] >= vv[0] &&
       (uint64_t)inc * RTC_TICK + RTC_TICK >= span &&
       (uint64_t)inc * RTC_TICK <= (uint64_t)span + RTC_TICK;
  if (!ok) {
    printf("[%s] FAIL warm_counter_still_running: %u increments over %u PCLK, first %u\n", V,
           (unsigned)inc, (unsigned)span, (unsigned)vv[0]);
    printf("[%s] FAIL %s (counter not running)\n", V, G_RTC_1_MSG);
    e++;
  }
  e += ck_true(V, "run window >= 2 ticks", span >= RUN_TICKS * RTC_TICK);
  errors += e;
  cov(CP, "warm_counter_still_running", e);

  // warm_spi97_not_pending (GIC is reset too: re-enable the distributor)
  o_dct = rd32(GICD_BASE + GICD_CTLR_OFF);
  wr32(GICD_BASE + GICD_CTLR_OFF, o_dct | 1u);
  dct = rd32(GICD_BASE + GICD_CTLR_OFF);
  gic_disable(RTC_SPI);
  e  = ck(V, "GICD_CTLR[0] = 1", 1u, dct & 1u);
  e += ck(V, "SPI 97 disabled (GICD_ISENABLER3 bit 1)", 0u, gicd_bit(GICD_ISENABLER_OFF, RTC_SPI));
  e += ck(V, "GICD_ICFGR6 bit 3 = 0 (SPI 97 level)", 0u, gic_icfgr_edge(RTC_SPI));
  e += ck_true(V, "SPI 97 not pending over 100 reads after GIC re-init",
               gic_stays(RTC_SPI, 0u, GIC_POLL_READS));
  wr32(GICD_BASE + GICD_CTLR_OFF, o_dct);
  errors += e;
  cov(CP, "warm_spi97_not_pending", e);

  SNAP->magic = 0u;
  snap_clean();
  errors += ck(V, "RESET_STATUS W1C clear", 0u, (uint32_t)rs_clear(RESET_STATUS_ALL_Msk));
  ref_stop();
  printf("Total errors: %d\n", errors);
  if (errors == 0) { printf("[%s] PASS: RTC value, match and counter kept over SWRESET (TRM 2.3.1)\n", V);
                     printf("TEST PASSED\n"); TEST_PASS(); }
  else             { printf("[%s] note: FAIL is expected until the G-RTC-1 glue fix\n", V);
                     printf("TEST FAILED\n"); TEST_FAIL(); }
  while (1) { }
}

int main(void)
{
  uint32_t entry, st, f[7];

  entry = rs_status();
  // First RTC accesses of this boot (bootloader does not touch the RTC, RR5).
  f[0] = rtc_rd(RTC_CR);   f[1] = rtc_rd(RTC_MR);  f[2] = rtc_rd(RTC_LR);
  f[3] = rtc_rd(RTC_IMSC); f[4] = rtc_rd(RTC_RIS); f[5] = rtc_rd(RTC_MIS);
  f[6] = rtc_rd(RTC_DR);
  ref_start();
  disable_irq();
  UartStdOutInit();
  printf("\nMegaSoC PL031 RTC warm reset test (tc_rtc_warm_reset, TRM 2.3.1), vplan %s\n", V);
  printf("[%s] entry RESET_STATUS=0x%08x; requires SIM_FAST_RTC=yes (tick=%u PCLK)\n", V,
         (unsigned)entry, (unsigned)RTC_TICK);
  st = entry & RESET_STATUS_ALL_Msk;

  if (st == RESET_STATUS_SWRESET_Msk) boot2(entry, f);
  if ((st & RESET_STATUS_POR_Msk) &&
      !(st & (RESET_STATUS_SWRESET_Msk | RESET_STATUS_WDOG_Msk | RESET_STATUS_DBG_Msk)))
    boot1(entry);
  fail_stop("unexpected entry RESET_STATUS", 1);
  return 0;
}
