//==============================================================================
// rtc_cdc_tests.c -- MegaSoC PL031 RTC RT_CLK -> PCLK clock-domain-crossing
//                     boundary test (tc_rtc_cdc)
//
// Written by test-agent from verif/spec/megasoc_spec.md SS1 clock table +
// SS5.9 clock/power path subsection, and
// verif/spec/megasoc_interface_contract.yaml pl031_programmers_model
// .control_response_properties.pl031_rt_clk_domain_crossing ONLY. PL031 RTC
// is genuine Arm vendor IP (verif/spec/megasoc_ip_blackboxes.yaml
// rtl_access: forbidden, verify_internals: false) -- no RTL was read. The
// register-boundary wiring fact this test relies on (CLK1HZ fed by
// rt_clk_div[14]/sim_fast_rtc_div[14], no project-owned synchronizer) is
// cited directly from megasoc_spec.md SS5.9 and MEGASOC-CRP-008's own vplan
// text, not independently re-derived from RTL.
//
// Targeted vplan item (verif/vplan/megasoc_vplan.yaml):
//   MEGASOC-CRP-008  rtc_rt_clk_domain -- FULL
//     "explicit monotonic-read check in tc_rtc_cdc: read RTCDR repeatedly
//      across at least one full RT_CLK tick period ... and confirm strictly
//      non-decreasing, non-X values across the CLK1HZ-domain boundary; no
//      assertion on the internal CLK1HZ->PCLK synchronizer mechanism itself
//      (vendor-internal)."
//   No covergroup/assertion is named by this item's own `cover` field
//   (confirmed against verif/testbench/megasoc/BENCH.md's own "MEGASOC-CRP-008
//   ... no new bench infra needed" section) -- this is a plain,
//   self-contained software directed test with no bench dependency.
//
// -----------------------------------------------------------------------------
// Why this is a SEPARATE binary, not an addition to rtc_fast_speedup_probe.c
// -----------------------------------------------------------------------------
// rtc_fast_speedup_probe.c's test_rtc_routing() (MEGASOC-IRQ-008) already
// writes RTCCR.START=1 once, and its own first check
// ("RTCCR reads 0 before any test write") assumes it is the FIRST code in
// its binary to touch RTCCR. RTCCR is a write-once register per DDI0224C
// SS3.3.4 (pl031_programmers_model.registers.RTCCR): ANY second write resets
// RTCDR to near-zero. Adding a second RTCCR-enabling test into the SAME
// binary would either (a) break test_rtc_routing()'s own reset-value
// precheck if this test's RTCCR write ran first, or (b) force this test to
// silently reuse an already-running counter mid-count if it ran second,
// neither of which is a "natural fit" extension -- so this is a small,
// standalone binary instead, re-using rtc_fast_speedup_probe.c's established
// register-offset/rd32/wr32/SIM_FAST_RTC conventions as closely as possible.
//
// -----------------------------------------------------------------------------
// Why this test REQUIRES SIM_FAST_RTC=yes at compile time
// -----------------------------------------------------------------------------
// CLK1HZ = RT_CLK/2^15 ~= 1 Hz genuinely (RT_CLK ~32.768 kHz). At PCLK=100MHz
// that is a ~10^8-PCLK-cycle period -- verif/reports/megasoc/
// gic_and_uart_boundary_read_hangs.md SS3 already documents this exact
// wait as impractical in a full cycle-accurate SoC simulation (~hours of
// wall-clock for a handful of ticks). SIM_FAST_RTC (opt-in,
// +define+SIM_FAST_RTC, VCS-only, never defined for ASIC/FPGA synthesis --
// megasoc_spec.md SS5.9, top-level `makefile` SIM_FAST_RTC knob) substitutes
// a dedicated PCLK-clocked counter for CLK1HZ ONLY (kept deliberately
// separate from rt_clk_div, so it does not perturb TIMER0/TIMER1's EXTIN --
// megasoc_spec.md SS5.9), giving a CLK1HZ-equivalent tick every 2^15 PCLK
// cycles (~327.68us simulated time) instead of ~1 real second -- a ~3051x
// reduction, matching rtc_fast_speedup_probe.c's own documented measurement.
// This test's own `run:` command (see verif/tests/megasoc/manifest.yaml)
// therefore passes SIM_FAST_RTC=yes at `make compile`/`make run_vcs` time,
// and uses a dedicated SIM_TOP_DIR so it does not overwrite the shared
// default (non-SIM_FAST_RTC) build other regression tests use.
//
// -----------------------------------------------------------------------------
// What is/isn't asserted
// -----------------------------------------------------------------------------
// ASSERTED (real, can-fail checks):
//   1. RTCCR reads 0 before this test's own (only) write -- DDI0224C reset
//      value, confirms a fresh reset state.
//   2. RTCCR.START readback == 1 after the write-once enable.
//   3. Across the captured sample trace (spanning >= 2 real CLK1HZ ticks,
//      i.e. >= 2 full RT_CLK/2^15 periods under SIM_FAST_RTC), every
//      consecutive pair of DISTINCT RTCDR samples is strictly increasing
//      (v[i+1] > v[i]) -- the CDC-boundary coherency property this item's
//      `cover` text calls "strictly non-decreasing" (distinct-value framing
//      makes "non-decreasing" equivalent to "strictly increasing" here,
//      since a genuinely torn/incoherent synchronizer read would be the only
//      way to observe two DIFFERENT values where the second is smaller).
//   4. At least 2 distinct-value transitions are observed within a bounded
//      poll window -- proves the window genuinely spanned live CLK1HZ ticks
//      (not just a constant value that would vacuously satisfy check 3).
// NOT ASSERTED (out of scope, vendor-internal, per this item's own text):
//   The internal CLK1HZ->PCLK synchronizer mechanism inside the vendor PL031
//   IP itself.
// "non-X": this software vantage point cannot directly observe HDL 4-state
//   X on the CLK1HZ/PCLK boundary -- every value this test reads via a
//   normal LDR is, by construction, a concrete two-state value. The strict-
//   monotonic check above is the practical, honest proxy available from
//   software: a genuinely X-corrupted or torn intermediate read would need
//   to coincidentally still satisfy strict monotonic increase to go
//   undetected, which is exactly the coherency property DDI0224C's
//   PCLK>3xCLK1HZ margin exists to guarantee.
//
// Self-checking: every check prints the vplan id + exp/got on failure.
// Unambiguous end-of-test result via TEST_PASS()/TEST_FAIL().
//
// Config knobs: TEST_VERBOSITY=1 (verbose per-sample prints, AFTER capture
//   only -- no printf during the timed capture loop, same discipline
//   rtc_fast_speedup_probe.c already established: a UART printf's own
//   cycle cost can itself perturb small RTC-relative timing windows).
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "sys_memory_map.h"
#include <stdio.h>
#include <stdint.h>

static inline uint32_t rd32(unsigned long a)
{ uint32_t v; __asm__ volatile ("ldr %w0, [%1]" : "=r"(v) : "r"(a) : "memory"); return v; }
static inline void wr32(unsigned long a, uint32_t v)
{ __asm__ volatile ("str %w0, [%1]" : : "r"(v), "r"(a) : "memory");
  __asm__ volatile ("dsb sy" ::: "memory"); }

static int check_eq(const char *vplan_id, const char *what,
                    unsigned long long expected, unsigned long long got)
{
  if (expected != got) {
    printf("[%s] %s: exp 0x%llx got 0x%llx\n", vplan_id, what, expected, got);
    return 1;
  }
  return 0;
}

/* -- verbatim register offsets, same shape as rtc_fast_speedup_probe.c -- */
#define RTCDR_OFF     0x000UL
#define RTCCR_OFF     0x00CUL

/* Minimum distinct-value transitions to capture before concluding the
 * window genuinely spanned live CLK1HZ ticks (see file header check 4). */
#define CDC_MIN_TRANSITIONS   2
#define CDC_MAX_SAMPLES       8

/* Poll ceiling per transition-wait: generous safety margin above the
 * expected SIM_FAST_RTC CLK1HZ-equivalent period (2^15 = 32768 PCLK
 * cycles, ~327.68us simulated time -- rtc_fast_speedup_probe.c's own
 * documented figure). The success path exits far earlier (as soon as a
 * change is observed); this ceiling only bounds the genuine-failure/
 * SIM_FAST_RTC-not-actually-active case. */
#define CDC_POLL_MAX_ITERS_PER_TRANSITION  20000UL

static int test_rtc_cdc(void)
{
  const char *V = "MEGASOC-CRP-008";
  int errors = 0;
  uint32_t rtccr;
  uint32_t samples[CDC_MAX_SAMPLES];
  int n_samples = 0;
  int transitions = 0;
  unsigned long i;

  printf("[%s] PL031 RTC RT_CLK->PCLK clock-domain-crossing monotonic-read "
         "check (tc_rtc_cdc)\n", V);

  /* -- Pre-check: fresh reset state, this test's own first RTC access --- */
  rtccr = rd32(SYS_RTC_BASE + RTCCR_OFF);
  errors += check_eq(V, "RTCCR reads 0 before this test's own write "
                     "(DDI0224C reset value)", 0, rtccr);

  /* -- Write-once enable (exactly once in this binary) -------------------- */
  wr32(SYS_RTC_BASE + RTCCR_OFF, 1UL);
  errors += check_eq(V, "RTCCR.START readback == 1 (write-once enable)",
                     1, rd32(SYS_RTC_BASE + RTCCR_OFF) & 1UL);

  /* -- Timed capture loop: NO printf here (see file header discipline) --- */
  samples[n_samples++] = rd32(SYS_RTC_BASE + RTCDR_OFF);

  while (transitions < CDC_MIN_TRANSITIONS && n_samples < CDC_MAX_SAMPLES) {
    uint32_t v;
    int changed = 0;

    for (i = 0; i < CDC_POLL_MAX_ITERS_PER_TRANSITION; i++) {
      v = rd32(SYS_RTC_BASE + RTCDR_OFF);
      if (v != samples[n_samples - 1]) { changed = 1; break; }
    }

    if (!changed) break; /* timeout for this transition-wait; stop capturing */

    samples[n_samples++] = v;
    transitions++;
  }

  /* -- Post-capture reporting (timing no longer matters) ------------------ */
  for (i = 0; i < (unsigned long)n_samples; i++) {
    printf("[%s] sample[%lu] RTCDR=0x%08x\n", V, i, (unsigned)samples[i]);
  }
  printf("[%s] captured %d sample(s), %d transition(s) "
         "(need >= %d transitions)\n",
         V, n_samples, transitions, (int)CDC_MIN_TRANSITIONS);

  /* EXPLICIT CHECK: at least CDC_MIN_TRANSITIONS distinct-value changes
   * observed within the bounded poll window -- proves the window genuinely
   * spanned live CLK1HZ ticks (see file header check 4). */
  if (transitions < CDC_MIN_TRANSITIONS) {
    printf("[%s] FAIL: only %d transition(s) observed within the bounded "
           "poll window (need >= %d) -- CLK1HZ-domain boundary does not "
           "appear live within this run (SIM_FAST_RTC not active, or a "
           "genuine boundary stall)\n", V, transitions, (int)CDC_MIN_TRANSITIONS);
    errors++;
  } else {
    printf("[%s] OK: %d transitions observed -- CLK1HZ-domain boundary is "
           "live\n", V, transitions);
  }

  /* EXPLICIT CHECK: strict monotonic increase across all captured DISTINCT
   * samples (see file header check 3). */
  for (i = 1; i < (unsigned long)n_samples; i++) {
    if (samples[i] <= samples[i - 1]) {
      printf("[%s] FAIL: sample[%lu]=0x%08x is not strictly greater than "
             "sample[%lu]=0x%08x -- non-monotonic read across the "
             "CLK1HZ-domain boundary\n",
             V, i, (unsigned)samples[i], i - 1, (unsigned)samples[i - 1]);
      errors++;
    }
  }
  if (errors == 0 && n_samples >= 2) {
    printf("[%s] OK: all %d captured samples strictly non-decreasing "
           "across the CLK1HZ-domain boundary\n", V, n_samples);
  }

  printf("[%s] errors: %d\n", V, errors);
  return errors;
}

int main(void)
{
  int errors;

  UartStdOutInit();
  printf("[RTC-CDC] start (tc_rtc_cdc, MEGASOC-CRP-008)\n");

  errors = test_rtc_cdc();

  printf("[RTC-CDC] main() reached end, %d error(s)\n", errors);
  if (errors == 0) {
    printf("TEST PASSED\n");
    TEST_PASS();
  } else {
    printf("TEST FAILED\n");
    TEST_FAIL();
  }
  return 0;
}
