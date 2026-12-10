//==============================================================================
// rtc_rtccr_write_once_tests.c -- MegaSoC PL031 RTCCR / RTCDR / RTCLR test,
//                                  TRM-compliant single-start sequence
//                                  (tc_rtc_rtccr_write_once)
//
// 2026-11-25 evening REWRITE (RTC TRM-following decision, test-agent).
// Backups: .c.bak_20261125 (original), .c.bak_20261125b (Phase 1
// characterization A-E), .c.bak_20261125_trm (Phase 3 measured-contract
// version with rewrite / RTCCR=0 / re-enable phases C, C2, D, E).
//
// USER DECISION 2026-11-25: the Arm PL031 is treated as correct and the test
// FOLLOWS THE TRM (DDI0224C r1p3, verif/spec_sources/arm_docs/extracted/
// ddi0224c_raw.txt):
//   3.3.4 Table 3-5  RTCCR[0]: "After the RTC is enabled, do not write to this
//                    bit" -> this test writes RTCCR exactly ONCE in the whole
//                    boot (value 1). No rewrite, no RTCCR=0, no re-enable.
//   Table 3-1        reset values 0 (RTCCR, RTCDR read before START).
//   2.2.4            RTCDR returns the RTC value (counter + offset); an RTCLR
//                    write applies an update value (about two PCLK edges).
//   2.2.6            counter free-running from reset, +1 per CLK1HZ edge.
//   2.3.3            RTC operation (load / match after reset, +1 per tick).
// The rewrite behaviour (spec 11 A42: a second RTCCR=1 does NOT reset the RTC
// value in r1p3, a TRM/RTL mismatch) is DELIBERATELY NOT EXERCISED here,
// because the TRM forbids that write. Its history and evidence live in
// rtc_rtclr_rewrite_probe (megasoc_tech/software/src/rtc_rtclr_rewrite_probe/)
// and in spec 5.9.1 M3/M6. PL031 is Arm IP: register boundary only, no RTL.
// vplan MEGASOC-RTC-003; spec 5.9.4 RR5 (bootloader does not touch the RTC:
// this test makes the first RTC access).
//
// REQUIRES SIM_FAST_RTC=yes: one CLK1HZ tick = 2^15 PCLK. Tick intervals come
// from TIMER0 counting PCLK (ref_*), never from RTCDR. No printf inside any
// timed sequence.
//
// Sequence and bins (RTCCOV:RTCCR:<bin>, printed only after the check passed):
//  1 before any RTCCR write: RTCCR[0] = 0                -> rtccr_zero_at_reset
//  2 before START: RTCDR reads 0 on every sample over >= 2 ticks
//                                                        -> rtcdr_zero_at_reset
//  3 the single RTCCR=1: RTCDR non-zero within 1 tick (+RTC_LAG_SLACK), then
//    +1 per tick over >= 4 ticks                         -> single_start_counts_up
//  4 RTCLR = 0x00100000: RTCDR >= LOAD and < LOAD+2 within RTC_LAG_SLACK PCLK,
//    then +1 per tick over >= 4 ticks from the load value, RTCLR reads LOAD
//                                                        -> rtclr_load_reflected
//  5 RTCCR[0] reads 1 right after the write and again at the end
//                                                        -> rtccr_readback_one
// Records (RTCREC, never asserted): FIRST_START_VALUE, FIRST_START_LAG,
//   LOAD_FIRST (first RTCDR read >= LOAD), LOAD_LAG (PCLK from the RTCLR write
//   to that read), RTCCR_UPPER (OR of RTCCR[31:1] reads, reserved).
// Knobs: RTC_TICK (default 32768 PCLK), RTC_SAMPLE_DIV (samples per tick,
//   default 8), RTC_LAG_SLACK (PCLK, default 2048), TEST_VERBOSITY=1 (prints
//   every trajectory change). Expected sim length: boot (~4.4 ms) + ~11 ticks
//   (~3.7 ms) + prints: about 9-10 ms simulated.
//==============================================================================
#include "uart_stdout.h"
#include "system.h"
#include "rtc_common.h"

#define V   "MEGASOC-RTC-003"
#define CP  "RTCCR"

#ifndef RTC_SAMPLE_DIV
#define RTC_SAMPLE_DIV  8u
#endif
#define ZERO_TICKS      2u
#define MIN_TICKS       4u
#define MAX_SAMPLES     96u
#define RTC003_LOAD     0x00100000u     // RTCLR update value

typedef struct { uint32_t t[MAX_SAMPLES]; uint32_t v[MAX_SAMPLES]; unsigned n; } traj_t;

// Sample RTCDR every RTC_TICK/RTC_SAMPLE_DIV PCLK until dur PCLK have passed
// since the first sample (the last sample is taken at or after dur).
static void capture(traj_t *tr, uint32_t dur)
{
  uint32_t t0 = ref_now(), now, v;
  unsigned n = 0;
  for (;;) {
    now = ref_now();
    v = rtc_rd(RTC_DR);
    if (n == MAX_SAMPLES) n--;          // keep the last sample (not reached at 8/tick)
    tr->t[n] = now; tr->v[n] = v; n++;
    if ((uint32_t)(now - t0) >= dur) break;
    ref_wait(RTC_TICK / RTC_SAMPLE_DIV);
  }
  tr->n = n;
}

static void dump(const char *tag, const traj_t *tr, uint32_t t_ref)
{
#ifdef TEST_VERBOSITY_HIGH
  unsigned i;
  for (i = 0; i < tr->n; i++)
    if (i == 0 || i == tr->n - 1 || tr->v[i] != tr->v[i - 1])
      printf("[%s] %s[%u] RTCDR=%u @%u\n", V, tag, i, (unsigned)tr->v[i],
             (unsigned)(uint32_t)(tr->t[i] - t_ref));
#else
  printf("[%s] %s: %u samples, RTCDR %u @%u .. %u @%u\n", V, tag, tr->n, (unsigned)tr->v[0],
         (unsigned)(uint32_t)(tr->t[0] - t_ref), (unsigned)tr->v[tr->n - 1],
         (unsigned)(uint32_t)(tr->t[tr->n - 1] - t_ref));
#endif
}

static int all_zero(const char *what, const traj_t *tr)
{
  unsigned i;
  for (i = 0; i < tr->n; i++)
    if (tr->v[i] != 0u) {
      printf("[%s] FAIL %s: sample %u RTCDR=%u, expected 0\n", V, what, i, (unsigned)tr->v[i]);
      return 1;
    }
  return 0;
}

static int span_ok(const char *what, const traj_t *tr, uint32_t min_cyc)
{
  uint32_t span = tr->t[tr->n - 1] - tr->t[0];
  if (span < min_cyc) {
    printf("[%s] FAIL %s: sampled span %u PCLK < %u\n", V, what, (unsigned)span, (unsigned)min_cyc);
    return 1;
  }
  return 0;
}

// Counter runs +1 per tick: no drop, no step > 1, and the total increment over
// the sampled span S satisfies |inc*T - S| <= T.
static int counts_up(const char *what, const traj_t *tr)
{
  unsigned i;
  int e = 0;
  uint32_t span = tr->t[tr->n - 1] - tr->t[0], inc;
  for (i = 1; i < tr->n; i++) {
    if (tr->v[i] < tr->v[i - 1] || tr->v[i] > tr->v[i - 1] + 1u) {
      printf("[%s] FAIL %s: RTCDR step %u -> %u (sample %u) is not 0 or +1\n", V, what,
             (unsigned)tr->v[i - 1], (unsigned)tr->v[i], i);
      e++;
      break;
    }
  }
  inc = tr->v[tr->n - 1] - tr->v[0];
  if (tr->v[tr->n - 1] < tr->v[0] || (uint64_t)inc * RTC_TICK + RTC_TICK < span ||
      (uint64_t)inc * RTC_TICK > (uint64_t)span + RTC_TICK) {
    printf("[%s] FAIL %s: %u increments over %u PCLK (%u ticks), expected 1 per tick +-1\n", V,
           what, (unsigned)inc, (unsigned)span, (unsigned)rtc_ticks(span));
    e++;
  }
  e += span_ok(what, tr, MIN_TICKS * RTC_TICK);
  return e;
}

static void rec(const char *name, uint32_t v) { printf("RTCREC:%s:%u\n", name, (unsigned)v); }

static int test_rtc003(void)
{
  int errors = 0, e;
  uint32_t cr0, cr1, cr_end, cr_up, t_w, t_nz, lag, v1, lr, ld, t_ld, now;
  static traj_t A, B, L;

  printf("[%s] PL031 single-START sequence (DDI0224C 3.3.4: RTCCR written once); "
         "requires SIM_FAST_RTC=yes, tick=%u PCLK\n", V, (unsigned)RTC_TICK);
  ref_start();

  // ---------------- 1/2: reset values before any RTCCR write (Table 3-1) ----------------
  cr0 = rtc_rd(RTC_CR);
  cr_up = cr0 >> 1;
  t_w = ref_now();
  capture(&A, ZERO_TICKS * RTC_TICK);
  dump("reset", &A, t_w);
  e = ck(V, "RTCCR[0] before the first write (Table 3-1 reset 0)", 0u, cr0 & 1u);
  errors += e;
  cov(CP, "rtccr_zero_at_reset", e);

  e  = all_zero("RTCDR before START (Table 3-1 reset 0)", &A);
  e += span_ok("RTCDR zero window", &A, ZERO_TICKS * RTC_TICK);
  errors += e;
  cov(CP, "rtcdr_zero_at_reset", e);

  // ---------------- 3: the single RTCCR=1 (3.3.4, 2.2.6, 2.3.3) ----------------
  t_w = ref_now();
  rtc_wr(RTC_CR, 1u);                                 // the ONLY RTCCR write of this boot
  cr1 = rtc_rd(RTC_CR);
  v1 = rtc_wait_nonzero(2u * RTC_TICK + RTC_LAG_SLACK, &t_nz);
  capture(&B, MIN_TICKS * RTC_TICK);
  lag = t_nz - t_w;
  cr_up |= cr1 >> 1;
  rec("FIRST_START_VALUE", v1);
  rec("FIRST_START_LAG", lag);
  dump("start", &B, t_w);
  e  = ck_true(V, "RTCDR non-zero after the single RTCCR=1", v1 != 0u);
  e += ck_true(V, "first non-zero RTCDR within 1 tick (+slack) of RTCCR=1",
               v1 != 0u && lag <= RTC_TICK + RTC_LAG_SLACK);
  e += ck_true(V, "first capture sample is the first value or +1",
               B.v[0] >= v1 && B.v[0] <= v1 + 1u);
  e += counts_up("RTCDR after the single START", &B);
  errors += e;
  cov(CP, "single_start_counts_up", e);

  // ---------------- 4: RTCLR update value reflected in RTCDR (2.2.4) ----------------
  t_w = ref_now();
  rtc_wr(RTC_LR, RTC003_LOAD);
  do {                                                // bounded tight poll, no printf
    now = ref_now();
    ld = rtc_rd(RTC_DR);
  } while (ld < RTC003_LOAD && (uint32_t)(now - t_w) <= RTC_LAG_SLACK);
  t_ld = now;
  capture(&L, MIN_TICKS * RTC_TICK);
  lr = rtc_rd(RTC_LR);
  rec("LOAD_FIRST", ld);
  rec("LOAD_LAG", t_ld - t_w);
  dump("load", &L, t_w);
  e  = ck_true(V, "RTCDR >= LOAD and < LOAD+2 within RTC_LAG_SLACK PCLK of the RTCLR write",
               ld >= RTC003_LOAD && ld < RTC003_LOAD + 2u);
  e += ck_true(V, "first capture sample after the load in [LOAD, LOAD+2]",
               L.v[0] >= RTC003_LOAD && L.v[0] <= RTC003_LOAD + 2u);
  e += counts_up("RTCDR after the RTCLR load", &L);
  e += ck(V, "RTCLR readback", RTC003_LOAD, lr);
  errors += e;
  cov(CP, "rtclr_load_reflected", e);

  // ---------------- 5: RTCCR read-back (no further write) ----------------
  cr_end = rtc_rd(RTC_CR);
  cr_up |= cr_end >> 1;
  printf("RTCREC:RTCCR_UPPER:0x%08x\n", (unsigned)cr_up);
  e  = ck(V, "RTCCR[0] right after the single write of 1", 1u, cr1 & 1u);
  e += ck(V, "RTCCR[0] at the end of the test", 1u, cr_end & 1u);
  errors += e;
  cov(CP, "rtccr_readback_one", e);

  ref_stop();
  printf("[%s] errors: %d\n", V, errors);
  return errors;
}

int main(void)
{
  int errors;
  UartStdOutInit();
  printf("[RTC-RTCCR-WRITE-ONCE] start (tc_rtc_rtccr_write_once, MEGASOC-RTC-003, TRM single START)\n");
  errors = test_rtc003();
  printf("[RTC-RTCCR-WRITE-ONCE] main() reached end, %d error(s)\n", errors);
  if (errors == 0) {
    printf("TEST PASSED\n");
    TEST_PASS();
  } else {
    printf("TEST FAILED\n");
    TEST_FAIL();
  }
  return 0;
}
