//==============================================================================
// cmsdk_uart_bauddiv_min_tests.c -- MegaSoC CMSDK APB UART0/UART1 BAUDDIV
//                                   minimum (16) both directions, BAUDDIV=15
//                                   characterised (tc_cmsdk_uart_bauddiv_min)
//
// UPDATED 2026-11-22 (CMSDK UART close-out, Phase 4) by test-agent from
// verif/spec/megasoc_spec.md 5.12.1 (Table 4-7 BAUDDIV, minimum 16; T7),
// 5.12.2 C6, 11 A31 (5)(10) and the contract uart_cmsdk_programmers_model
// (registers.BAUDDIV, frame_and_baud.bauddiv_minimum,
// uart_cmsdk_bauddiv_minimum). No RTL read.
//
// vplan: MEGASOC-CUART-004 (cmsdk_uart_bauddiv_minimum_characterization)
//
// Changes against the 2026-07-27 version: BAUDDIV=16 is now checked in BOTH
// directions through the cross loopback (RXFULL/DATA on the PARTNER, C6); the
// same BAUDDIV on both UARTs, programmed before enabling, TX_EN on both then
// RX_EN on both (HSTEST=0); the "RXFULL clears after DATA read" hard check
// is dropped (only implied by the TRM, A31(5)); the TXFULL-after-single-write
// prints are dropped (C1); GPIO1 ALTFUNC is only checked, never written.
//
// (a) BAUDDIV=16, required: UART0 -> UART1 byte read from UART1 DATA with
//     UART1 STATE[1]=1, and UART1 -> UART0 the same. BAUDDIV readback [19:0].
// (b) BAUDDIV=15, recorded only (behaviour below 16 not stated, A31(10)):
//     whether the partner receives the byte and its value, both directions.
//     The BAUDDIV=15 register readback is still checked (BAUDDIV is RW, 20 bits).
//
// Markers: CUARTCOV:BAUDDIV:AT_MINIMUM_BAUDDIV16_TX_RX_OK:<sender>,
//          CUARTCOV:BAUDDIV:BELOW_MINIMUM_BAUDDIV15_RECORDED:<sender>;
//          CUARTREC:BAUDDIV15_OUTCOME:<sender>:<rxfull>:<data>:<match>
// Knobs: TEST_VERBOSITY=1. Expected sim length: boot + well under 1 ms.
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "sys_memory_map.h"
#include "cuart_common.h"

#define V "MEGASOC-CUART-004"
#define RX_WAIT (40u * FRAME_CYC(16u) + 20000u)

static const uint32_t k_byte[2] = { 0xA5u, 0x3Cu };   // sent by UART0 / UART1

static int dir_run(int s, uint32_t bd, uint32_t *ok, uint32_t *d)
{
  int e = 0, p = CU_PARTNER(s);
  e += cki(V, s, "TX idle before write (TXFULL=0)", 1,
           (uint32_t)cu_wait(s, CU_STATE, ST_TXFULL, 0u, RX_WAIT));
  cu_wr(s, CU_DATA, k_byte[s]);
  *ok = (uint32_t)cu_wait(p, CU_STATE, ST_RXFULL, ST_RXFULL, RX_WAIT);
  *d = *ok ? (cu_rd(p, CU_DATA) & 0xFFu) : 0x100u;
  cu_wait_quiet(bd);
  return e;
}

static int run_bauddiv(uint32_t bd)
{
  int e = 0, s, i, ed;
  uint32_t ok, d;

  cu_prep(bd);
  for (i = 0; i < 2; i++) e += cki(V, i, "BAUDDIV write/readback", bd, cu_rd(i, CU_BAUD) & BAUD_MASK);
  cu_enable(CT_TXEN | CT_RXEN, CT_TXEN | CT_RXEN);
  for (s = 0; s < 2; s++) {
    ed = dir_run(s, bd, &ok, &d);
    if (bd == 16u) {
      ed += cki(V, CU_PARTNER(s), "BAUDDIV=16: partner STATE[1]=1", 1, ok);
      ed += cki(V, CU_PARTNER(s), "BAUDDIV=16: partner DATA", k_byte[s], d);
      if (ed == 0 && e == 0)
        printf("CUARTCOV:BAUDDIV:AT_MINIMUM_BAUDDIV16_TX_RX_OK:%s\n", CU_NAME(s));
    } else {
      printf("[%s] BAUDDIV=15 %s->%s: rxfull=%u data=0x%x (sent 0x%02x), recorded only\n", V,
             CU_NAME(s), CU_NAME(CU_PARTNER(s)), (unsigned)ok, (unsigned)d, (unsigned)k_byte[s]);
      printf("CUARTREC:BAUDDIV15_OUTCOME:%s:%u:0x%x:%u\n", CU_NAME(s), (unsigned)ok, (unsigned)d,
             (unsigned)(d == k_byte[s]));
      if (ed == 0 && e == 0)
        printf("CUARTCOV:BAUDDIV:BELOW_MINIMUM_BAUDDIV15_RECORDED:%s\n", CU_NAME(s));
    }
    e += ed;
  }
  cu_quiesce(0);
  cu_quiesce(1);
  return e;
}

int main(void)
{
  int errors = 0;

  UartStdOutInit();
  printf("MegaSoC CMSDK UART BAUDDIV minimum test (tc_cmsdk_uart_bauddiv_min), vplan %s\n", V);
  cu_save();
  tmr_start();
  errors += ck(V, "GPIO1 ALTFUNC[3:0] selects UART0/UART1 on P1[3:0]", 0xF, cu_altfunc());

  printf("[%s] (a) BAUDDIV=16 (minimum), both directions, required\n", V);
  errors += run_bauddiv(16u);
  printf("[%s] (b) BAUDDIV=15 (below minimum), both directions, recorded only\n", V);
  errors += run_bauddiv(15u);

  cu_restore();
  tmr_restore();
  printf("Total cmsdk_uart_bauddiv_min errors: %d\n", errors);
  if (errors == 0) { printf("TEST PASSED\n"); TEST_PASS(); }
  else             { printf("TEST FAILED\n"); TEST_FAIL(); }
  while (1) { }
  return 0;
}
