//==============================================================================
// dtmr_data_integrity_tests.c -- MegaSoC CMSDK Dual Timer register data
//                                integrity (tc_dual_timer_data_integrity)
//
// Written 2026-11-23 (Dual-Timer 8-path close-out, Phase 4) by test-agent from
// verif/spec/megasoc_spec.md 5.10 (register + TIMERCONTROL tables), 5.10.1
// (T6, T8, T11, data-integrity view Q2, 16-bit SIZE answer), 5.10.2 C1,
// 5.10.3 data_integrity/register rows, 11 A21, and the contract
// dual_timer_programmers_model (data_integrity, integration_test.TIMERITCR,
// mode_semantics.load_bgload_readback). No RTL read.
//
// vplan: MEGASOC-DTMR-006 (dual_timer_register_data_integrity)
//
// Per timer (Timer 1, Timer 2), CONTROL ENABLE=0, SPIs 73-75 disabled at the
// distributor:
//  (a) SIZE=1: LOAD = 0, ~0, 0xAAAAAAAA, 0x55555555, 0xA5A5A5A5, 0x5A5A5A5A,
//      walking-1 (32), walking-0 (32): LOAD and BGLOAD both read the value (T6).
//      Record: VALUE == LOAD after each LOAD write (SP804 only; DDI0479D silent).
//  (b) LOAD=P1 then BGLOAD=P2 (4 pairs): LOAD and BGLOAD both read P2 (T6).
//  (c) CONTROL, ENABLE=0: all 48 combinations of MODE, INTEN, PRESCALE in
//      {00,01,10}, SIZE, ONESHOT: bits [7:5] and [3:0] read back; bit 4 written
//      0 and ignored; [31:8] recorded. PRESCALE=11 is never written (A21).
//  Record: SIZE=0, LOAD=0xFFFFFFFF: upper 16 bits of LOAD/BGLOAD read back.
//  (d) once: TIMERITOP=0, TIMERITCR=1 reads bit0=1, TIMERITCR=0 reads bit0=0.
//  Restore: TIMERITCR=0, CONTROL=0x20, LOAD=0x100, INTCLR, RIS recorded.
// Markers: DTMRCOV:DATA:{load_patterns,bgload_write_sets_load,control_bits}:<TIMER1|TIMER2>,
//          DTMRCOV:DATA:itcr_bit:BOTH
// Records: DTMRREC:VALUE_AFTER_LOAD:<inst>:<matches>/<total>,
//          DTMRREC:LOAD16_UPPER:<inst>:<load[31:16]>:<bgload[31:16]>,
//          DTMRREC:CTRL_UPPER:<inst>:<or of [31:8]>, DTMRREC:ITCR_UPPER:BOTH:<or of [31:1]>,
//          DTMRREC:RESTORE_RIS:<inst>:<ris>
// Expected sim length: ~900 APB accesses, well under 2 ms.
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "tmr_common.h"

#define V "MEGASOC-DTMR-006"
#define NPAT 70

static uint32_t pattern(int k)
{
  static const uint32_t fixed[6] = { 0x00000000u, 0xFFFFFFFFu, 0xAAAAAAAAu,
                                     0x55555555u, 0xA5A5A5A5u, 0x5A5A5A5Au };
  if (k < 6) return fixed[k];
  if (k < 38) return 1u << (k - 6);
  return ~(1u << (k - 38));
}

static int run_instance(int i)
{
  int e = 0, ea = 0, eb = 0, ec = 0, k, nval = 0;
  uint32_t p, l, b, v, w, r, upper = 0, mode, inten, pre, size, os;
  const char *n = DT_NAME(i);
  static const uint32_t pairs[4][2] = { { 0x11111111u, 0x22222222u }, { 0xFFFFFFFFu, 0x0u },
                                        { 0x0u, 0xFFFFFFFFu }, { 0xA5A5A5A5u, 0x5A5A5A5Au } };

  printf("[%s] === %s ===\n", V, n);
  dt_wr(i, DT_CTRL, DT_SIZE32);          // ENABLE=0, INTEN=0, 32-bit
  dt_wr(i, DT_INTCLR, 1u);

  // (a) LOAD patterns
  for (k = 0; k < NPAT; k++) {
    p = pattern(k);
    dt_wr(i, DT_LOAD, p);
    l = dt_rd(i, DT_LOAD);
    b = dt_rd(i, DT_BGLOAD);
    v = dt_rd(i, DT_VALUE);
    if (v == p) nval++;
    if (l != p || b != p) {
      if (ea < 4)
        printf("[%s] %s FAIL LOAD pattern %d: wrote 0x%08x LOAD 0x%08x BGLOAD 0x%08x\n", V, n,
               k, (unsigned)p, (unsigned)l, (unsigned)b);
      ea++;
    }
  }
  printf("DTMRREC:VALUE_AFTER_LOAD:%s:%d/%d\n", n, nval, NPAT);
  if (ea == 0) printf("DTMRCOV:DATA:load_patterns:%s\n", n);
  else printf("[%s] %s LOAD patterns: %d/%d mismatched\n", V, n, ea, NPAT);
  e += ea;

  // (b) LOAD then BGLOAD: both read the BGLOAD value
  for (k = 0; k < 4; k++) {
    dt_wr(i, DT_LOAD, pairs[k][0]);
    dt_wr(i, DT_BGLOAD, pairs[k][1]);
    l = dt_rd(i, DT_LOAD);
    b = dt_rd(i, DT_BGLOAD);
    if (l != pairs[k][1] || b != pairs[k][1]) {
      printf("[%s] %s FAIL LOAD=0x%08x BGLOAD=0x%08x: read LOAD 0x%08x BGLOAD 0x%08x\n", V, n,
             (unsigned)pairs[k][0], (unsigned)pairs[k][1], (unsigned)l, (unsigned)b);
      eb++;
    }
  }
  if (eb == 0) printf("DTMRCOV:DATA:bgload_write_sets_load:%s\n", n);
  e += eb;

  // (c) CONTROL combinations with ENABLE=0 (PRESCALE 11 never written)
  dt_wr(i, DT_INTCLR, 1u);
  for (mode = 0; mode < 2u; mode++)
    for (inten = 0; inten < 2u; inten++)
      for (pre = 0; pre < 3u; pre++)
        for (size = 0; size < 2u; size++)
          for (os = 0; os < 2u; os++) {
            w = (mode << 6) | (inten << 5) | (pre << 2) | (size << 1) | os;
            dt_wr(i, DT_CTRL, w);
            r = dt_rd(i, DT_CTRL);
            upper |= r & 0xFFFFFF00u;
            if ((r & 0xEFu) != w) {
              if (ec < 4)
                printf("[%s] %s FAIL CONTROL wrote 0x%02x read 0x%08x\n", V, n, (unsigned)w,
                       (unsigned)r);
              ec++;
            }
          }
  printf("DTMRREC:CTRL_UPPER:%s:0x%08x\n", n, (unsigned)upper);
  if (ec == 0) printf("DTMRCOV:DATA:control_bits:%s\n", n);
  else printf("[%s] %s CONTROL: %d/48 mismatched\n", V, n, ec);
  e += ec;

  // Record only: 16-bit mode LOAD/BGLOAD upper half readback
  dt_wr(i, DT_CTRL, 0u);                 // SIZE=0, ENABLE=0, INTEN=0
  dt_wr(i, DT_LOAD, 0xFFFFFFFFu);
  l = dt_rd(i, DT_LOAD);
  b = dt_rd(i, DT_BGLOAD);
  printf("DTMRREC:LOAD16_UPPER:%s:0x%04x:0x%04x\n", n, (unsigned)(l >> 16), (unsigned)(b >> 16));

  // Restore
  dt_wr(i, DT_CTRL, DT_CTRL_RST);
  dt_wr(i, DT_LOAD, 0x100u);
  dt_wr(i, DT_INTCLR, 1u);
  printf("DTMRREC:RESTORE_RIS:%s:%u\n", n, (unsigned)(dt_rd(i, DT_RIS) & 1u));
  printf("[%s] %s errors: %d\n", V, n, e);
  return e;
}

static int run_itcr(void)
{
  int e = 0;
  uint32_t r1, r0;
  printf("[%s] === TIMERITCR ===\n", V);
  wr32(DUALTIMER_BASE + DT_ITOP, 0u);
  wr32(DUALTIMER_BASE + DT_ITCR, 1u);
  r1 = rd32(DUALTIMER_BASE + DT_ITCR);
  wr32(DUALTIMER_BASE + DT_ITCR, 0u);
  r0 = rd32(DUALTIMER_BASE + DT_ITCR);
  e += ck(V, "BOTH", "TIMERITCR[0] after write 1", 1u, r1 & 1u);
  e += ck(V, "BOTH", "TIMERITCR[0] after write 0", 0u, r0 & 1u);
  printf("DTMRREC:ITCR_UPPER:BOTH:0x%08x\n", (unsigned)((r1 | r0) & ~1u));
  if (e == 0) printf("DTMRCOV:DATA:itcr_bit:BOTH\n");
  return e;
}

int main(void)
{
  int errors = 0;
  UartStdOutInit();
  printf("MegaSoC CMSDK Dual Timer register data integrity test, vplan %s\n", V);
  printf("spec_ref: megasoc_spec.md 5.10, 5.10.1 T6/T8/T11 + data-integrity view\n");

  gic_disable(DT_SPI(0));
  gic_disable(DT_SPI(1));
  gic_disable(DT_SPI_C);

  errors += run_instance(0);
  errors += run_instance(1);
  errors += run_itcr();
  wr32(DUALTIMER_BASE + DT_ITCR, 0u);

  printf("Total number of dual timer data integrity errors: %d\n", errors);
  if (errors == 0) { printf("TEST PASSED\n"); TEST_PASS(); }
  else             { printf("TEST FAILED\n"); TEST_FAIL(); }
  while (1) { }
}
