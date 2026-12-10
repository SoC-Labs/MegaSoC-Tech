//==============================================================================
// rtc_rtclr_propagation_tests.c -- MegaSoC PL031 RTC RTCLR offset-load
//                                   propagation test
//                                   (tc_rtc_rtclr_propagation)
//
// Written by test-agent from verif/spec/megasoc_spec.md SS5.9 property 2 and
// verif/spec/megasoc_interface_contract.yaml pl031_programmers_model
// .control_response_properties.pl031_load_offset_propagation ONLY. PL031
// RTC is genuine Arm vendor IP (verif/spec/megasoc_ip_blackboxes.yaml
// rtl_access: forbidden) -- no RTL was read.
//
// Targeted vplan item (verif/vplan/megasoc_vplan.yaml):
//   MEGASOC-RTC-002  pl031_rtclr_offset_propagation -- P1
//     "With RTCCR.START=1 and the counter running: read RTCDR (R0), then
//      write RTCLR = R0 + 0x100. Wait at least 3 PCLK cycles (update takes
//      ~2 PCLK rising edges per DDI0224C SS2.2.4, p.2-3). Read RTCDR;
//      confirm the value is >= (R0 + 0x100). A read of RTCDR within less
//      than 2 PCLK of the RTCLR write may return the pre-update value --
//      characterize but do not fail on the pre-update immediate read."
//
// -----------------------------------------------------------------------------
// Why this test does NOT require SIM_FAST_RTC (unlike rtc_match_alarm_tests.c
// / rtc_cdc_tests.c)
// -----------------------------------------------------------------------------
// The propagation delay this item checks is explicitly PCLK-domain only
// ("~2 PCLK rising edges", DDI0224C SS2.2.4 p.2-3) -- RTCLR just programs an
// OFFSET applied to the free-running counter, and that offset write's own
// propagation is gated by PCLK (100MHz), not by the much slower CLK1HZ
// counter-increment domain that MEGASOC-RTC-001/MEGASOC-CRP-008 need
// SIM_FAST_RTC to make tractable. A "wait >= 3 PCLK cycles" is trivially
// satisfied by ordinary APB read/write bus latency through the full
// CPU_AXI -> NIC400 -> APB path (each rd32()/wr32() already costs many more
// than 3 PCLK cycles), so this test runs on the shared DEFAULT
// (non-SIM_FAST_RTC) build like the majority of this project's regression.
//
// What IS and is NOT asserted, per the vplan item's own text:
//   ASSERTED: RTCDR after the >=3 PCLK settle is >= (R0 + 0x100).
//   CHARACTERIZED (recorded, NOT asserted): the immediate (<2 PCLK) RTCDR
//     read right after the RTCLR write may show the pre-update value --
//     logged for evidence, no pass/fail verdict placed on it either way.
//
// Self-checking: every check prints the vplan id + exp/got on failure.
// Unambiguous end-of-test result via TEST_PASS()/TEST_FAIL().
//
// Config knobs: TEST_VERBOSITY=1 (verbose per-access prints).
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
    printf("[%s] FAIL %s: exp 0x%llx got 0x%llx\n", vplan_id, what, expected, got);
    return 1;
  }
  printf("[%s] OK %s: 0x%llx\n", vplan_id, what, got);
  return 0;
}

/* ---- PL031 RTC register offsets (spec SS5.9) ---- */
#define RTCDR_OFF     0x000UL
#define RTCLR_OFF     0x008UL
#define RTCCR_OFF     0x00CUL

#define RTCLR_OFFSET_DELTA   0x100UL

/* >=3 PCLK settle: a small busy-wait loop. Each loop iteration is many
 * SYS_CLK cycles on its own once instruction fetch/decode is accounted for;
 * the preceding wr32() (with its own `dsb sy` barrier) and rd32() already
 * cost far more than 3 PCLK cycles through the CPU_AXI -> NIC400 -> APB
 * path. This loop is retained for explicit documentation/margin, not
 * because the bus latency alone would be insufficient. */
#define RTCLR_SETTLE_ITERS   64UL

static int test_rtc002_rtclr_propagation(void)
{
  const char *V = "MEGASOC-RTC-002";
  int errors = 0;
  uint32_t rtccr, r0, target, immediate, settled;
  unsigned long i;

  printf("[%s] PL031 RTC RTCLR offset-load propagation (tc_rtc_rtclr_"
         "propagation)\n", V);

  /* Pre-check: this test's own first RTCCR access -- confirms fresh reset
   * state before the write-once RTCCR.START write below. */
  rtccr = rd32(SYS_RTC_BASE + RTCCR_OFF);
  errors += check_eq(V, "RTCCR reads 0 before this test's own write "
                     "(DDI0224C reset value)", 0, rtccr);

  /* RTCCR.START=1, write-once per reset cycle (DDI0224C SS3.3.4) -- counter
   * running is a precondition for this item's own text. */
  wr32(SYS_RTC_BASE + RTCCR_OFF, 1UL);
  errors += check_eq(V, "RTCCR.START readback == 1 (write-once enable, "
                     "counter running)", 1, rd32(SYS_RTC_BASE + RTCCR_OFF) & 1UL);

  /* R0 = current RTCDR. */
  r0 = rd32(SYS_RTC_BASE + RTCDR_OFF);
  target = r0 + (uint32_t)RTCLR_OFFSET_DELTA;
  printf("[%s] R0 (RTCDR before RTCLR write) = %u, target (R0+0x100) = %u\n",
         V, (unsigned)r0, (unsigned)target);

  /* Write RTCLR = R0 + 0x100. */
  wr32(SYS_RTC_BASE + RTCLR_OFF, target);

  /* Characterize (do NOT fail on) the immediate, sub-2-PCLK read. */
  immediate = rd32(SYS_RTC_BASE + RTCDR_OFF);
  printf("[%s] characterization (not asserted): immediate RTCDR read right "
         "after RTCLR write = %u (per DDI0224C SS2.2.4, a read within <2 PCLK "
         "of the RTCLR write may still show the pre-update value; this is "
         "expected/documented behavior, not a failure either way)\n",
         V, (unsigned)immediate);

  /* Explicit >=3 PCLK settle margin (see macro comment above). */
  for (i = 0; i < RTCLR_SETTLE_ITERS; i++) {
    __asm__ volatile ("" ::: "memory");
  }

  /* ASSERTED: after the settle, RTCDR must be >= (R0 + 0x100). */
  settled = rd32(SYS_RTC_BASE + RTCDR_OFF);
  printf("[%s] RTCDR after >=3 PCLK settle = %u (expect >= %u)\n",
         V, (unsigned)settled, (unsigned)target);

  if (settled < target) {
    printf("[%s] FAIL: RTCDR=%u after settle is < target (R0+0x100)=%u -- "
           "RTCLR offset did not propagate within the settle window\n",
           V, (unsigned)settled, (unsigned)target);
    errors++;
  } else {
    printf("[%s] OK: RTCDR=%u >= target=%u -- RTCLR offset applied and "
           "counter running\n", V, (unsigned)settled, (unsigned)target);
  }

  printf("[%s] errors: %d\n", V, errors);
  return errors;
}

int main(void)
{
  int errors;

  UartStdOutInit();
  printf("[RTC-RTCLR-PROP] start (tc_rtc_rtclr_propagation, "
         "MEGASOC-RTC-002)\n");

  errors = test_rtc002_rtclr_propagation();

  printf("[RTC-RTCLR-PROP] main() reached end, %d error(s)\n", errors);
  if (errors == 0) {
    printf("TEST PASSED\n");
    TEST_PASS();
  } else {
    printf("TEST FAILED\n");
    TEST_FAIL();
  }
  return 0;
}
