//==============================================================================
// rtc_match_alarm_tests.c -- MegaSoC PL031 RTC match-alarm interrupt
//                             register/GIC control-response cycle test
//                             (tc_rtc_match_alarm_cycle)
//
// Written by test-agent from verif/spec/megasoc_spec.md SS5.9 property 1 and
// verif/spec/megasoc_interface_contract.yaml pl031_programmers_model
// .control_response_properties.pl031_match_alarm_interrupt ONLY. PL031 RTC
// is genuine Arm vendor IP (verif/spec/megasoc_ip_blackboxes.yaml
// rtl_access: forbidden, verify_internals: false) -- no RTL was read.
//
// Targeted vplan item (verif/vplan/megasoc_vplan.yaml):
//   MEGASOC-RTC-001  pl031_match_alarm_interrupt_cycle -- P0
//     "Write RTCMR to (current RTCDR + small offset in RT_CLK ticks). Write
//      RTCIMSC[0]=1. Ensure RTCCR.START=1 (write once per reset cycle).
//      Wait for RTCDR to reach RTCMR. Confirm: RTCRIS[0]=1 (raw, independent
//      of mask), RTCMIS[0]=1 (= RTCRIS and RTCIMSC=1), and GIC400 SPI 97
//      pending. Write RTCICR[0]=1; confirm RTCMIS[0]=0 and SPI 97 de-pends
//      in next read."
//
// -----------------------------------------------------------------------------
// Why this test REQUIRES SIM_FAST_RTC=yes at compile time, and why that is
// the honest/legitimate way to close this item (not a workaround)
// -----------------------------------------------------------------------------
// The vplan item's own text estimates "~32us per tick at 32kHz RT_CLK" for
// the RTCDR-reaches-RTCMR wait. That estimate is now known to be based on
// the same misunderstanding already reclassified for MEGASOC-IRQ-008 (see
// verif/vplan/megasoc_vplan.yaml MEGASOC-IRQ-008 blocked_reason, and
// verif/spec/megasoc_interface_contract.yaml pl031_programmers_model
// .control_response_properties.pl031_rt_clk_domain_crossing, added
// 2026-09-02): the PL031's CLK1HZ counter-clock input is fed via
// megasoc_peripheral_subsystem's rt_clk_div[14] (project-owned integration
// RTL), i.e. RT_CLK already divided by 2^15 to a genuine ~1Hz signal, NOT
// the raw ~32.768kHz RT_CLK rate directly. A real (non-sped-up) RTCDR tick
// therefore needs ~1 second of simulated time (~10^8 cycles at 100MHz) --
// already documented as impractical for a full cycle-accurate SoC
// simulation in verif/reports/megasoc/gic_and_uart_boundary_read_hangs.md
// SS3. SIM_FAST_RTC (opt-in, +define+SIM_FAST_RTC, VCS-only, never defined
// for ASIC/FPGA synthesis -- top-level `makefile` SIM_FAST_RTC knob)
// substitutes a dedicated PCLK-clocked counter for CLK1HZ ONLY, giving a
// CLK1HZ-equivalent tick every 2^15 PCLK cycles (~327.68us simulated time)
// -- the SAME real PL031 vendor IP and the SAME register-level match/
// interrupt contract, just proportionally faster, exactly the established,
// already-proven mechanism rtc_cdc_tests.c (MEGASOC-CRP-008) and
// rtc_fast_speedup_probe.c (MEGASOC-IRQ-008 timing probe) already use for
// this identical problem. This test's own `run:` command (see
// verif/tests/megasoc/manifest.yaml) passes SIM_FAST_RTC=yes at both
// `make compile` and `make run_vcs` time, with a dedicated SIM_TOP_DIR so
// it never silently changes the shared default (non-SIM_FAST_RTC) build
// every other regression test uses.
//
// -----------------------------------------------------------------------------
// Register sequence and helper functions
// -----------------------------------------------------------------------------
// The GIC helper functions and the RTCDR-match wait discipline (no printf
// between reading RTCDR and writing RTCMR -- a single UART printf's own
// cycle cost is enough, at the sped-up CLK1HZ rate, for RTCDR to blow past
// a small match delta before RTCMR is even written) are the SAME pattern
// already proven to work by rtc_fast_speedup_probe.c (a diagnostic probe
// for MEGASOC-IRQ-008, not itself a vplan-covering regression test). This
// file re-derives that same register sequence directly from
// MEGASOC-RTC-001's own vplan text and the pl031_programmers_model interface
// contract, targeting MEGASOC-RTC-001 specifically (not MEGASOC-IRQ-008,
// which remains untouched and out of scope for this batch).
//
// Self-checking: every check prints the vplan id + exp/got on failure.
// Unambiguous end-of-test result via TEST_PASS()/TEST_FAIL().
//
// Config knobs: TEST_VERBOSITY=1 (verbose per-access prints).
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "sys_memory_map.h"
#include "sys_intr_map.h"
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

/* ---- PL031 RTC register offsets (spec SS5.9; pl031_programmers_model) ---- */
#define RTCDR_OFF     0x000UL
#define RTCMR_OFF     0x004UL
#define RTCCR_OFF     0x00CUL
#define RTCIMSC_OFF   0x010UL
#define RTCRIS_OFF    0x014UL
#define RTCMIS_OFF    0x018UL
#define RTCICR_OFF    0x01CUL

/* ---- GIC400 distributor helpers (same shape as other integration tests) -- */
#define GICD_BASE           GIC_DISTRIBUTOR_BASE
#define GICC_BASE           GIC_CPU_INTERFACE_BASE
#define GICD_CTLR_OFF       0x000UL
#define GICC_CTLR_OFF       0x000UL
#define GICD_ISENABLER_OFF  0x100UL
#define GICD_ICENABLER_OFF  0x180UL
#define GICD_ISPENDR_OFF    0x200UL
#define GICD_ICPENDR_OFF    0x280UL
#define GICD_ICFGR_OFF      0xC00UL
#define GIC_WAIT_DEFAULT    200UL

static inline unsigned long gicd_1bpi_addr(unsigned long reg_off, unsigned int id)
{ return GICD_BASE + reg_off + ((unsigned long)(id / 32U) * 4UL); }
static inline uint32_t gicd_read_bit(unsigned long reg_off, unsigned int id)
{ return (rd32(gicd_1bpi_addr(reg_off, id)) >> (id % 32U)) & 0x1UL; }
static inline void gicd_set_bit(unsigned long reg_off, unsigned int id)
{ wr32(gicd_1bpi_addr(reg_off, id), 1UL << (id % 32U)); }

static inline unsigned long gicd_icfgr_addr(unsigned int id)
{ return GICD_BASE + GICD_ICFGR_OFF + ((unsigned long)(id / 16U) * 4UL); }
static inline unsigned int gicd_icfgr_shift(unsigned int id)
{ return (id % 16U) * 2U; }
static inline uint32_t gicd_read_icfgr(unsigned int id)
{ return (rd32(gicd_icfgr_addr(id)) >> gicd_icfgr_shift(id)) & 0x3UL; }
static inline void gicd_write_icfgr(unsigned int id, uint32_t cfg)
{
  unsigned long addr = gicd_icfgr_addr(id);
  unsigned int shift = gicd_icfgr_shift(id);
  uint32_t v = rd32(addr);
  v &= ~(0x3UL << shift);
  v |= ((cfg & 0x3UL) << shift);
  wr32(addr, v);
}

typedef struct { unsigned int id; uint32_t enable; uint32_t icfgr; } gic_spi_save_t;

static void gic_spi_enable_clean(unsigned int id, gic_spi_save_t *s)
{
  s->id     = id;
  s->enable = gicd_read_bit(GICD_ISENABLER_OFF, id);
  s->icfgr  = gicd_read_icfgr(id);
  gicd_set_bit(GICD_ICENABLER_OFF, id);
  gicd_set_bit(GICD_ICPENDR_OFF, id);
  gicd_write_icfgr(id, s->icfgr & ~0x2UL);  /* level-sensitive, per RTCINTR polarity */
  gicd_set_bit(GICD_ISENABLER_OFF, id);
}

static void gic_spi_restore(const gic_spi_save_t *s)
{
  gicd_set_bit(GICD_ICPENDR_OFF, s->id);
  gicd_set_bit(GICD_ICENABLER_OFF, s->id);
  gicd_write_icfgr(s->id, s->icfgr);
  if (s->enable) gicd_set_bit(GICD_ISENABLER_OFF, s->id);
}

static int wait_reg(unsigned long addr, uint32_t mask, uint32_t expect,
                    unsigned long max_iters)
{
  unsigned long i;
  for (i = 0; i < max_iters; i++)
    if ((rd32(addr) & mask) == expect) return 1;
  return 0;
}

static int wait_gic_pending(unsigned int id, uint32_t expect, unsigned long max_iters)
{
  unsigned long i;
  for (i = 0; i < max_iters; i++)
    if (gicd_read_bit(GICD_ISPENDR_OFF, id) == expect) return 1;
  return 0;
}

/* RT_CLK-tick-unit delta for RTCMR, and poll bound, sized identically to
 * rtc_fast_speedup_probe.c's own empirically-confirmed working values
 * (SIM_FAST_RTC CLK1HZ-equivalent tick = 2^15 PCLK cycles ~= 327.68us). */
#define RTC_MATCH_DELTA     20UL
#define RTC_POLL_TIMEOUT     150000UL
#define RTC_TICK_SYNC        20000UL  /* ~3 ms of reads, ~10 sped-up ticks */

/* cg_rtc_control.cp_alarm_cycle marker (MEGASOC-RTC-001, 2026-11-16):
 * printed only when that step's check passed, so a failing check can never
 * mark its bin (same rule as GICCOV/ADDRCOV). */
static void alarm_mark(int checks_ok, const char *bin)
{
  if (checks_ok)
    printf("RTCCOV:ALARM:%s\n", bin);
  else
    printf("[note] marker withheld (check failed): RTCCOV:ALARM:%s\n", bin);
}

static int test_rtc001_match_alarm_cycle(void)
{
  const char *V = "MEGASOC-RTC-001";
  int errors = 0;
  int ok;
  uint32_t rtccr, r0, target;
  gic_spi_save_t s;
  int e0;

  printf("[%s] PL031 RTC match-alarm interrupt register/GIC cycle "
         "(SPI %u); requires SIM_FAST_RTC=yes\n", V, (unsigned)RTC_INTR);

  /* Pre-check: this test's own first RTCCR access -- confirms fresh reset
   * state before the write-once RTCCR.START write below. */
  rtccr = rd32(SYS_RTC_BASE + RTCCR_OFF);
  errors += check_eq(V, "RTCCR reads 0 before this test's own write "
                     "(DDI0224C reset value)", 0, rtccr);

  wr32(SYS_RTC_BASE + RTCIMSC_OFF, 0UL);
  wr32(SYS_RTC_BASE + RTCICR_OFF, 1UL);

  gic_spi_enable_clean(RTC_INTR, &s);

  /* RTCCR.START=1, write-once per reset cycle (DDI0224C SS3.3.4). */
  wr32(SYS_RTC_BASE + RTCCR_OFF, 1UL);
  errors += check_eq(V, "RTCCR.START readback == 1 (write-once enable)",
                     1, rd32(SYS_RTC_BASE + RTCCR_OFF) & 1UL);

  /* NO printf between this RTCDR read and the RTCMR write below -- a single
   * UART printf's own cycle cost is enough, at the SIM_FAST_RTC sped-up
   * CLK1HZ rate, for RTCDR to blow past a small match delta before RTCMR
   * even gets written (a "match already in the past" PL031 hardware race
   * that is an instrumentation artifact, not a real defect -- see
   * rtc_fast_speedup_probe.c's own note on this exact hazard). */
  /* Sync to a tick first (fix 2026-11-14). Right after the RTCCR.START
   * write, RTCDR can still read 0 until the next CLK1HZ tick updates it,
   * although the counter is already ~20+ (it counts from reset). The
   * 2026-11-14 run read 0, set target 20, and the counter was really ~28, so
   * the match was already in the past and never fired (RTCDR 103 at the end
   * of the poll); the 11-12 run happened to read a fresh 23. Wait until
   * RTCDR changes, then use that value. Still no printf before RTCMR. */
  {
    uint32_t first = rd32(SYS_RTC_BASE + RTCDR_OFF);
    unsigned long i;
    r0 = first;
    for (i = 0; i < RTC_TICK_SYNC && r0 == first; i++)
      r0 = rd32(SYS_RTC_BASE + RTCDR_OFF);
    if (r0 == first)
      errors += check_eq(V, "RTCDR ticks after RTCCR.START (SIM_FAST_RTC build?)",
                         1, 0);
  }
  target = r0 + (uint32_t)RTC_MATCH_DELTA;
  wr32(SYS_RTC_BASE + RTCMR_OFF, target);
  wr32(SYS_RTC_BASE + RTCIMSC_OFF, 1UL);

  printf("[%s] RTCDR was %u, RTCMR target %u (delta %u); polling for match "
         "(max_iters=%lu)\n",
         V, (unsigned)r0, (unsigned)target, (unsigned)RTC_MATCH_DELTA,
         (unsigned long)RTC_POLL_TIMEOUT);

  /* Wait for RTCDR to reach RTCMR: RTCRIS[0]=1 (raw, independent of mask). */
  ok = wait_reg(SYS_RTC_BASE + RTCRIS_OFF, 1UL, 1UL, RTC_POLL_TIMEOUT);
  printf("[%s] match wait returned %d, RTCDR now = %u\n",
         V, ok, (unsigned)rd32(SYS_RTC_BASE + RTCDR_OFF));
  e0 = errors;
  errors += check_eq(V, "RTCRIS[0]=1 at RTCDR==RTCMR match (raw, "
                     "independent of mask)", 1, (unsigned long long)ok);
  alarm_mark(errors == e0, "RTCRIS_ASSERTS_AT_MATCH");

  /* RTCMIS[0] = RTCRIS[0] & RTCIMSC[0] = 1 & 1 = 1. */
  e0 = errors;
  errors += check_eq(V, "RTCMIS[0]=1 (= RTCRIS & RTCIMSC, RTCIMSC[0]=1)",
                     1, rd32(SYS_RTC_BASE + RTCMIS_OFF) & 1UL);
  alarm_mark(errors == e0, "RTCMIS_GATED_BY_RTCIMSC");

  /* GIC400 SPI 97 pending at RTC match. */
  ok = wait_gic_pending(RTC_INTR, 1, GIC_WAIT_DEFAULT * 100UL);
  if (!ok) {
    printf("[%s] diag SPI97: ISEN=%u ISPEND=%u ICFGR=0x%x RTCRIS=%u RTCMIS=%u\n",
           V,
           (unsigned)gicd_read_bit(GICD_ISENABLER_OFF, RTC_INTR),
           (unsigned)gicd_read_bit(GICD_ISPENDR_OFF, RTC_INTR),
           (unsigned)gicd_read_icfgr(RTC_INTR),
           (unsigned)(rd32(SYS_RTC_BASE + RTCRIS_OFF) & 1UL),
           (unsigned)(rd32(SYS_RTC_BASE + RTCMIS_OFF) & 1UL));
  }
  e0 = errors;
  errors += check_eq(V, "GIC400 SPI 97 pending at RTC match", 1,
                     (unsigned long long)ok);
  alarm_mark(errors == e0, "SPI97_PENDING_AT_MATCH");

  /* Write RTCICR[0]=1: confirm RTCMIS[0]=0 and SPI 97 de-pends in next read. */
  wr32(SYS_RTC_BASE + RTCICR_OFF, 1UL);
  e0 = errors;
  errors += check_eq(V, "RTCMIS[0]=0 after RTCICR write",
                     0, rd32(SYS_RTC_BASE + RTCMIS_OFF) & 1UL);
  errors += check_eq(V, "RTCRIS[0]=0 after RTCICR write",
                     0, rd32(SYS_RTC_BASE + RTCRIS_OFF) & 1UL);
  alarm_mark(errors == e0, "RTCICR_CLEARS_RTCMIS");

  e0 = errors;
  ok = wait_gic_pending(RTC_INTR, 0, GIC_WAIT_DEFAULT);
  errors += check_eq(V, "GIC400 SPI 97 de-pends after RTCICR", 1,
                     (unsigned long long)ok);
  alarm_mark(errors == e0, "SPI97_DE_PENDS_AFTER_RTCICR");

  wr32(SYS_RTC_BASE + RTCIMSC_OFF, 0UL);
  gic_spi_restore(&s);

  printf("[%s] errors: %d\n", V, errors);
  return errors;
}

int main(void)
{
  int errors;

  UartStdOutInit();
  printf("[RTC-MATCH-ALARM] start (tc_rtc_match_alarm_cycle, "
         "MEGASOC-RTC-001)\n");

  /* GIC distributor + CPU interface on for the test (fix 2026-11-14, RTC
   * plan step 2). Both reset to 0. With GICD_CTLR.Enable=0 a level SPI does
   * not show as pending in GICD_ISPENDRn even while its line is high: the
   * 11-12 nightly saw the RTC line high at the GIC input for ~4 ms
   * (RTC_IRQ_PATH trace) with ISPEND=0, and gic_control_response_tests saw
   * the same on SPI 118 (2026-11-13). Same root cause as the 2026-09-24
   * rtc_fast_speedup_probe finding. Other CTLR bits are kept; both registers
   * are restored afterwards. */
  {
    uint32_t orig_gicd_ctlr = rd32(GICD_BASE + GICD_CTLR_OFF);
    uint32_t orig_gicc_ctlr = rd32(GICC_BASE + GICC_CTLR_OFF);
    wr32(GICD_BASE + GICD_CTLR_OFF, orig_gicd_ctlr | 1UL);
    wr32(GICC_BASE + GICC_CTLR_OFF, orig_gicc_ctlr | 1UL);
    printf("[RTC-MATCH-ALARM] GICD_CTLR=0x%x GICC_CTLR=0x%x (enabled for test)\n",
           (unsigned)rd32(GICD_BASE + GICD_CTLR_OFF), (unsigned)rd32(GICC_BASE + GICC_CTLR_OFF));

    errors = test_rtc001_match_alarm_cycle();

    wr32(GICD_BASE + GICD_CTLR_OFF, orig_gicd_ctlr);
    wr32(GICC_BASE + GICC_CTLR_OFF, orig_gicc_ctlr);
  }

  printf("[RTC-MATCH-ALARM] main() reached end, %d error(s)\n", errors);
  if (errors == 0) {
    printf("TEST PASSED\n");
    TEST_PASS();
  } else {
    printf("TEST FAILED\n");
    TEST_FAIL();
  }
  return 0;
}
