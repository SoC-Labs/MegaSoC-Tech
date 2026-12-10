//==============================================================================
// timer_data_integrity_tests.c -- MegaSoC CMSDK Timer TIMER0/TIMER1 register
//                                 data integrity (tc_timer_data_integrity)
//
// Written 2026-11-23 (Timer 8-path close-out, Phase 4) by test-agent from
// verif/spec/megasoc_spec.md 5.4.1 (Table 4-4 widths, data-integrity view Q2),
// 5.4.3 data_integrity row, and the contract timer_programmers_model
// (data_integrity, register_widths_trm). No RTL read.
//
// vplan: MEGASOC-TIMER-006 (timer_register_data_integrity)
//
// Per instance, CTRL.EN=0, CTRL.IRQEN=0, SPI 71/72 disabled at the distributor:
//  (a) RELOAD: 0, ~0, 0xAAAAAAAA, 0x55555555, 0xA5A5A5A5, 0x5A5A5A5A, walking-1
//      (32), walking-0 (32): write then read, equal.
//  (b) VALUE: same 70 patterns with EN=0: write then read, equal (spec 5.4.1:
//      expected from Figure 4-3 EN gating, not TRM prose -- asserted, first run
//      recorded).
//  (c) VALUE = RELOAD = 0xFFFFFFFF, then CTRL = 0x0..0xF: CTRL[3:0] reads back;
//      CTRL[31:4] recorded (TIMERREC:CTRL_UPPER).
//  Restore: CTRL=0, INTCLEAR=1, VALUE=0, RELOAD=0, INTSTATUS[0]=0 asserted.
// Markers: TIMERCOV:DATA:{reload_patterns,value_patterns,ctrl_bits}:<TIMER0|TIMER1>
// Expected sim length: ~600 APB accesses, well under 2 ms.
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "tmr_common.h"

#define V "MEGASOC-TIMER-006"
#define NPAT 70

static uint32_t pattern(int k)
{
  static const uint32_t fixed[6] = { 0x00000000u, 0xFFFFFFFFu, 0xAAAAAAAAu,
                                     0x55555555u, 0xA5A5A5A5u, 0x5A5A5A5Au };
  if (k < 6) return fixed[k];
  if (k < 38) return 1u << (k - 6);
  return ~(1u << (k - 38));
}

// Write/read every pattern at offset off; print up to 4 mismatches.
static int pattern_sweep(int i, unsigned long off, const char *reg)
{
  int e = 0, k;
  uint32_t p, r;
  for (k = 0; k < NPAT; k++) {
    p = pattern(k);
    t_wr(i, off, p);
    r = t_rd(i, off);
    if (r != p) {
      if (e < 4)
        printf("[%s] %s FAIL %s pattern %d: wrote 0x%08x read 0x%08x\n", V, T_NAME(i), reg,
               k, (unsigned)p, (unsigned)r);
      e++;
    }
  }
  if (e) printf("[%s] %s %s: %d/%d patterns mismatched\n", V, T_NAME(i), reg, e, NPAT);
  return e;
}

static int run_instance(int i)
{
  int e = 0, ea, eb, ec = 0;
  uint32_t w, r, upper = 0, st;

  printf("[%s] === %s ===\n", V, T_NAME(i));
  t_stop(i);
  gic_disable(T_SPI(i));

  // (a) RELOAD patterns (EN=0, IRQEN=0)
  ea = pattern_sweep(i, T_RELOAD, "RELOAD");
  if (ea == 0) printf("TIMERCOV:DATA:reload_patterns:%s\n", T_NAME(i));
  e += ea;

  // (b) VALUE patterns (EN=0)
  eb = pattern_sweep(i, T_VALUE, "VALUE(EN=0)");
  printf("[%s] %s VALUE write/read with EN=0: %d/%d mismatched (first-run record)\n", V,
         T_NAME(i), eb, NPAT);
  if (eb == 0) printf("TIMERCOV:DATA:value_patterns:%s\n", T_NAME(i));
  e += eb;

  // (c) CTRL[3:0] all 16 values with VALUE = RELOAD = 0xFFFFFFFF (no expiry)
  t_wr(i, T_CTRL, 0u);
  t_wr(i, T_RELOAD, 0xFFFFFFFFu);
  t_wr(i, T_VALUE, 0xFFFFFFFFu);
  for (w = 0; w < 16u; w++) {
    t_wr(i, T_CTRL, w);
    r = t_rd(i, T_CTRL);
    upper |= r & ~0xFu;
    if ((r & 0xFu) != w) {
      printf("[%s] %s FAIL CTRL wrote 0x%x read 0x%08x\n", V, T_NAME(i), (unsigned)w,
             (unsigned)r);
      ec++;
    }
  }
  t_wr(i, T_CTRL, 0u);
  printf("TIMERREC:CTRL_UPPER:%s:0x%08x\n", T_NAME(i), (unsigned)upper);
  if (ec == 0) printf("TIMERCOV:DATA:ctrl_bits:%s\n", T_NAME(i));
  e += ec;

  // Restore
  t_wr(i, T_CTRL, 0u);
  t_wr(i, T_INT, 1u);
  t_wr(i, T_VALUE, 0u);
  t_wr(i, T_RELOAD, 0u);
  st = t_rd(i, T_INT) & 1u;
  e += ck(V, T_NAME(i), "INTSTATUS[0] after restore", 0u, st);
  e += ck(V, T_NAME(i), "CTRL after restore", 0u, t_rd(i, T_CTRL) & 0xFu);
  printf("[%s] %s errors: %d\n", V, T_NAME(i), e);
  return e;
}

int main(void)
{
  int errors = 0;
  UartStdOutInit();
  printf("MegaSoC CMSDK Timer register data integrity test, vplan %s\n", V);
  printf("spec_ref: megasoc_spec.md 5.4.1 data-integrity view, 5.4.3\n");

  errors += run_instance(0);
  errors += run_instance(1);

  printf("Total number of timer data integrity errors: %d\n", errors);
  if (errors == 0) { printf("TEST PASSED\n"); TEST_PASS(); }
  else             { printf("TEST FAILED\n"); TEST_FAIL(); }
  while (1) { }
}
