/*=============================================================================
 * timer_intclear_intstatus_tests.c -- MegaSoC CMSDK Timer0/Timer1
 *                                     INTSTATUS/INTCLEAR clear cycle and
 *                                     level-sensitive GIC SPI de-pend
 *                                     (tc_timer_intclear_intstatus)
 *
 * REWRITTEN 2026-11-23 (test-agent, Timer 8-path close-out Phase 4) from
 * verif/spec/megasoc_spec.md 5.4 property 2 and INTSTATUS/INTCLEAR rows,
 * 5.4.1 T1/T2 and Table 4-4, 5.4.2 C3, 5.4.3 (TIMERINT -> SPI 71/72; GIC
 * trigger type Q4: GICD_ICFGR reset = level for SPIs 71-75) and the contract
 * timer_programmers_model.control_response_properties.intclear_to_intstatus_clear.
 * No RTL read. Backup of the previous version: *.c.bak_20261123.
 *
 * Why rewritten: the previous version stopped the timer with timer_safe_stop()
 * (CTRL=0 + INTCLEAR) and then wrote GICD_ICPENDR before polling ISPENDR, so the
 * "SPI de-pends after INTCLEAR" check was satisfied by software clearing the
 * GIC, not by the level dropping (self-fulfilling).
 *
 * vplan: MEGASOC-TIMER-002 (timer_intstatus_intclear_spi_depend)
 *
 * Per instance (TIMER0 / SPI 71, TIMER1 / SPI 72), polling only, SPI disabled
 * at the distributor (GICD_CTLR=1) so no handler can acknowledge it:
 *  0. GICD_ICFGR4 (0xC10) Int_config[1] of the SPI (bit 15 / 17) reads 0
 *     (level)                                           -> icfgr_level_confirmed
 *  1. Baseline (set-up only): CTRL=0, INTCLEAR, GICD_ICPENDR, SPI not pending.
 *  2. RELOAD=VALUE=0x200, CTRL=IRQEN|EN; poll INTSTATUS[0]=1 -> intstatus_set_at_expiry
 *  3. Poll ISPENDR2 bit set (<= 100 reads)               -> spi_pending_at_expiry
 *  4. CTRL = IRQEN only (EN=0, no INTCLEAR): INTSTATUS[0] still 1 and the SPI
 *     still pending (20 reads)                           -> spi_held_after_en0
 *  5. Write 0 to 0x00C: INTSTATUS[0] and SPI pending unchanged -> intclear_write0_no_effect
 *  6. Write 1 to 0x00C: INTSTATUS[0]=0 on the next read  -> intstatus_cleared
 *  7. Poll ISPENDR2 bit until 0 (<= 100 reads, fail otherwise), with NO
 *     GICD_ICPENDR write anywhere after step 1          -> spi_depend_no_icpendr
 * Markers: TIMERCOV:INTCLEAR:<bin>:<TIMER0|TIMER1> (printed after the sequence,
 * only for the checks that passed). Expected sim length: < 0.5 ms.
 *
 * Config knobs: TEST_VERBOSITY=1 (unused, kept for the common makefile).
 *============================================================================*/

#include "uart_stdout.h"
#include "system.h"
#include "tmr_common.h"

#define V "MEGASOC-TIMER-002"

#define TIMER_RELOAD_SMALL  0x200u
#define POLL_TIMEOUT        200000u
#define HOLD_READS          20u

enum { B_ICFGR = 0, B_SET, B_SPI, B_HELD, B_W0, B_CLR, B_DEPEND, B_N };
static const char *k_bin[B_N] = {
  "icfgr_level_confirmed", "intstatus_set_at_expiry", "spi_pending_at_expiry",
  "spi_held_after_en0", "intclear_write0_no_effect", "intstatus_cleared",
  "spi_depend_no_icpendr" };

static int run_instance(int i)
{
  int e = 0, k, pass[B_N];
  unsigned spi = T_SPI(i);
  const char *n = T_NAME(i);
  uint32_t t, st, saved_en;

  for (k = 0; k < B_N; k++) pass[k] = 0;
  printf("[%s] === %s (SPI %u) ===\n", V, n, spi);

  /* 0. trigger type precondition */
  if (gic_icfgr_edge(spi)) {
    printf("[%s] %s FAIL GICD_ICFGR: SPI %u is edge, expected level (reset value)\n", V, n, spi);
    return 1;
  }
  pass[B_ICFGR] = 1;

  /* 1. baseline (set-up; the only GICD_ICPENDR write of the sequence) */
  saved_en = gic_enabled(spi);
  wr32(GICD_BASE + GICD_CTLR_OFF, 0x1u);
  gic_disable(spi);
  t_stop(i);
  gic_clrpend_setup_only(spi);
  if (!gic_wait(spi, 0u, GIC_POLL_READS)) {
    printf("[%s] %s FAIL baseline: SPI %u pending with timer stopped\n", V, n, spi);
    return 1;
  }

  /* --- stimulus: no print and no GICD_ICPENDR write until step 7 is done --- */
  t_wr(i, T_RELOAD, TIMER_RELOAD_SMALL);
  t_wr(i, T_VALUE, TIMER_RELOAD_SMALL);
  t_wr(i, T_CTRL, T_IRQEN | T_EN);

  /* 2. expiry */
  for (t = 0; t < POLL_TIMEOUT; t++)
    if (t_rd(i, T_INT) & 1u) break;
  pass[B_SET] = (t < POLL_TIMEOUT);
  /* 3. SPI pending (level) */
  pass[B_SPI] = pass[B_SET] && gic_wait(spi, 1u, GIC_POLL_READS);
  /* 4. stop with EN=0, IRQEN=1, no INTCLEAR: status and SPI held */
  t_wr(i, T_CTRL, T_IRQEN);
  st = t_rd(i, T_INT) & 1u;
  pass[B_HELD] = pass[B_SPI] && st == 1u && gic_stays(spi, 1u, HOLD_READS);
  /* 5. write 0 to INTCLEAR: no effect */
  t_wr(i, T_INT, 0u);
  st = t_rd(i, T_INT) & 1u;
  pass[B_W0] = pass[B_HELD] && st == 1u && gic_stays(spi, 1u, HOLD_READS);
  /* 6. write 1 to INTCLEAR: INTSTATUS[0] = 0 on the next read */
  t_wr(i, T_INT, 1u);
  st = t_rd(i, T_INT) & 1u;
  pass[B_CLR] = pass[B_SET] && st == 0u;
  /* 7. SPI de-pends by the level dropping alone (no ICPENDR since step 1) */
  pass[B_DEPEND] = pass[B_SPI] && gic_wait(spi, 0u, GIC_POLL_READS);
  /* --- end of no-print window --- */

  for (k = 1; k < B_N; k++)
    if (!pass[k]) {
      printf("[%s] %s FAIL %s\n", V, n, k_bin[k]);
      e++;
    }
  if (!pass[B_SET])
    printf("[%s] %s INTSTATUS[0] never set (RELOAD=0x%x, IRQEN=1)\n", V, n,
           (unsigned)TIMER_RELOAD_SMALL);
  if (pass[B_SET] && !pass[B_CLR])
    printf("[%s] %s INTSTATUS[0] still 1 after INTCLEAR write 1\n", V, n);
  if (pass[B_SPI] && !pass[B_DEPEND])
    printf("[%s] %s SPI %u still pending after %u reads, no ICPENDR written\n", V, n, spi,
           (unsigned)GIC_POLL_READS);
  for (k = 0; k < B_N; k++)
    if (pass[k]) printf("TIMERCOV:INTCLEAR:%s:%s\n", k_bin[k], n);

  /* restore */
  t_stop(i);
  t_wr(i, T_RELOAD, 0u);
  t_wr(i, T_VALUE, 0u);
  gic_clrpend_setup_only(spi);
  if (saved_en) gic_enable(spi);
  printf("[%s] %s errors: %d\n", V, n, e);
  return e;
}

int main(void)
{
  int errors = 0;
  uint32_t saved_ctlr;

  UartStdOutInit();
  printf("MegaSoC TIMER INTSTATUS/INTCLEAR + level SPI de-pend test, vplan %s\n", V);
  printf("spec_ref: megasoc_spec.md 5.4 property 2, 5.4.1 T1, 5.4.2 C3, 5.4.3 Q4\n");

  saved_ctlr = rd32(GICD_BASE + GICD_CTLR_OFF);
  errors += run_instance(0);
  errors += run_instance(1);
  wr32(GICD_BASE + GICD_CTLR_OFF, saved_ctlr);

  printf("Total errors: %d\n", errors);
  if (errors == 0) { printf("TEST PASSED\n"); TEST_PASS(); }
  else             { printf("TEST FAILED\n"); TEST_FAIL(); }
  while (1) { }
}
