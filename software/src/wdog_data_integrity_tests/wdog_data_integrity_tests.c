//==============================================================================
// wdog_data_integrity_tests.c -- MegaSoC CMSDK APB watchdog WDOGLOAD 32-bit
//                                data integrity (tc_wdog_data_integrity)
//
// Written 2026-11-24 (Watchdog 8-path close-out, Phase 3, test-agent) from
// verif/spec/megasoc_spec.md 5.3.1 W3 (INTEN=0 stops the counter), W4
// (WDOGLOAD 32-bit RW, any value reads back), 5.3.3 H4, data_integrity row,
// 11 A33(c)/(d). No RTL read.
//
// vplan: MEGASOC-WDOG-006 (wdog_load_data_integrity)
//
// WDOGCONTROL=0 (INTEN=0, RESEN=0), SPI 96 disabled at the distributor.
// 32-bit write then read of WDOGLOAD:
//   all_ones    0xFFFFFFFF
//   alternating 0xAAAAAAAA, 0x55555555
//   walking_one 0x00000001 .. 0x80000000 (32 values)
// Every read must equal the written value; 0 is not in the asserted set
// (H4, A33(c)). After the sweep WDOGRIS[0] reads 0. Record only: WDOGVALUE
// after each LOAD write (A33(d)) and the optional LOAD=0 step (A33(c)).
// Restore: WDOGLOAD=0xFFFFFFFF, WDOGINTCLR, WDOGRIS[0] reads 0.
// Markers: WDOGCOV:DATA:{load_all_ones,load_alternating,load_walking_one}
// Records: WDOGREC:VALUE_AFTER_LOAD:<matches>/<total>,
//          WDOGREC:LOAD_ZERO:<load>:<value>:<ris>:<mis>
// Knobs: TEST_VERBOSITY=1. Expected sim length: boot + < 0.2 ms.
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "wdog_common.h"

#define V   "MEGASOC-WDOG-006"
#define CP  "DATA"

static uint32_t g_vmatch, g_vtotal;

static int one(uint32_t pat)
{
  uint32_t r, v;
  wd_wr(WD_LOAD, pat);
  r = wd_rd(WD_LOAD);
  v = wd_rd(WD_VALUE);
  g_vtotal++;
  if (v == pat) g_vmatch++;
#ifdef TEST_VERBOSITY_HIGH
  printf("[%s] LOAD pattern 0x%08x read 0x%08x VALUE 0x%08x\n", V, (unsigned)pat, (unsigned)r,
         (unsigned)v);
#endif
  if (r != pat) {
    printf("[%s] FAIL WDOGLOAD pattern 0x%08x read 0x%08x\n", V, (unsigned)pat, (unsigned)r);
    return 1;
  }
  return 0;
}

int main(void)
{
  int errors = 0, e, i;
  uint32_t l0, v0, r0, m0, ris;

  UartStdOutInit();
  printf("MegaSoC Watchdog WDOGLOAD data integrity test, vplan %s\n", V);
  printf("spec_ref: megasoc_spec.md s5.3.1 W3/W4, s5.3.3 H4, s11 A33(c)/(d)\n");

  gic_disable(WD_SPI);
  wd_quiesce();
  errors += ck(V, "WDOGCONTROL = 0 (INTEN=0, RESEN=0)", 0u, wd_rd(WD_CTRL) & 3u);

  e = one(0xFFFFFFFFu);
  if (e == 0) cov(CP, "load_all_ones");
  errors += e;

  e = one(0xAAAAAAAAu);
  e += one(0x55555555u);
  if (e == 0) cov(CP, "load_alternating");
  errors += e;

  e = 0;
  for (i = 0; i < 32; i++) e += one(1u << i);
  if (e == 0) cov(CP, "load_walking_one");
  errors += e;

  ris = wd_rd(WD_RIS);
  errors += ck(V, "WDOGRIS[0] = 0 after the sweep (no expiry with INTEN=0)", 0u, ris & 1u);
  printf("WDOGREC:VALUE_AFTER_LOAD:%u/%u\n", (unsigned)g_vmatch, (unsigned)g_vtotal);

  // Optional A33(c) step, record only: LOAD=0 with INTEN=0, RESEN=0
  wd_wr(WD_LOAD, 0u);
  l0 = wd_rd(WD_LOAD);
  v0 = wd_rd(WD_VALUE);
  r0 = wd_rd(WD_RIS);
  m0 = wd_rd(WD_MIS);
  wd_wr(WD_INTCLR, 1u);
  printf("WDOGREC:LOAD_ZERO:0x%08x:0x%08x:0x%x:0x%x\n", (unsigned)l0, (unsigned)v0, (unsigned)r0,
         (unsigned)m0);

  // Restore
  wd_wr(WD_LOAD, 0xFFFFFFFFu);
  wd_wr(WD_INTCLR, 1u);
  errors += ck(V, "restore WDOGLOAD = 0xFFFFFFFF", 0xFFFFFFFFu, wd_rd(WD_LOAD));
  errors += ck(V, "restore WDOGRIS[0] = 0", 0u, wd_rd(WD_RIS) & 1u);
  errors += ck(V, "WDOGCONTROL still 0", 0u, wd_rd(WD_CTRL) & 3u);

  printf("Total errors: %d\n", errors);
  if (errors == 0) { printf("[%s] PASS: 35 WDOGLOAD patterns read back exactly\n", V);
                     printf("TEST PASSED\n"); TEST_PASS(); }
  else             { printf("TEST FAILED\n"); TEST_FAIL(); }
  while (1) { }
  return 0;
}
