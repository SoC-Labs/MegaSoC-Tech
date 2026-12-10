//==============================================================================
// cmsdk_uart_hstest_tests.c -- MegaSoC CMSDK APB UART0/UART1 CTRL[6] HSTEST:
//                              presence, TX-only high-speed mode, RX unaffected
//                              (tc_cmsdk_uart_hstest)
//
// Written 2026-11-22 (CMSDK UART close-out, Phase 4) by test-agent from
// verif/spec/megasoc_spec.md 5.12.1 (Table 4-7 CTRL[6] "for TX only", T6, H2
// verdict), 5.12.2 C2, 5.12.3 (register and clock_power rows), 11 A31 (8) and
// the contract uart_cmsdk_programmers_model (registers.CTRL.HSTEST,
// frame_and_baud.hstest_bit_period, uart_cmsdk_hstest_tx_only). No RTL read.
//
// vplan: MEGASOC-CUART-012 (cmsdk_uart_hstest_tx_only_characterisation)
//
// Per UART i (partner p), BAUDDIV=16 on both:
// (a) presence (recorded, A31(8)): CTRL_i = 0x40 (TX_EN=0), read CTRL,
//     hstest_present = CTRL[6]; CTRL[5:0] must read 0; then CTRL_i = 0x00.
// (b) present only: partner CTRL=0x03 (normal receiver), CTRL_i = 0x41
//     (readback 0x41), send 0x55; required: the byte leaves (TXFULL=0); the
//     bench measures 1 PCLK per bit / 9-cycle span (TX_1PCLK_PER_BIT marker
//     check). The partner is not expected to capture this frame: its STATE
//     (and DATA if RXFULL) is recorded (HSTEST_PARTNER_STATE). HSTEST is not a
//     loopback (C2): nothing is expected on UART i's own RX.
// (c) present only: CTRL_i = 0x42 (RX_EN=1, HSTEST=1), partner CTRL=0x01
//     sends 0xC3 at BAUDDIV 16 with HSTEST=0; required: STATE_i[1]=1 and DATA
//     = 0xC3 (CTRL[6] is TX only and does not change reception).
// absent: CTRL_i = 0x41, partner CTRL=0x03, send 0x55; required: partner
//     receives 0x55 (normal-speed frame); the bench checks BAUDDIV PCLK per bit
//     (ABSENT_BIT_PERIOD_BAUDDIV marker check).
//
// Markers: CUARTCOV:HSTEST:CTRL6_READBACK_RECORDED:<Ux>, TX_1PCLK_PER_BIT:<Ux>,
//   RX_UNAFFECTED_BY_CTRL6:<Ux> (receiver), ABSENT_BIT_PERIOD_BAUDDIV:<Ux>;
//   CUARTREC:HSTEST_PRESENT, CUARTREC:HSTEST_PARTNER_STATE.
// Knobs: TEST_VERBOSITY=1. Expected sim length: boot + well under 1 ms.
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "sys_memory_map.h"
#include "cuart_common.h"

#define V "MEGASOC-CUART-012"
#define BD 16u
#define RX_WAIT (40u * FRAME_CYC(BD) + 20000u)

static int run_inst(int i)
{
  int e = 0, eb, p = CU_PARTNER(i);
  uint32_t rb, present, pst, pd = 0x100u, ok, d;

  // (a) presence
  cu_prep(BD);
  cu_wr(i, CU_CTRL, CT_HST);
  rb = cu_rd(i, CU_CTRL);
  present = (rb >> 6) & 1u;
  cu_wr(i, CU_CTRL, 0u);
  eb = cki(V, i, "CTRL=0x40 readback, bits [5:0]", 0, rb & 0x3Fu);
  e += eb;
  printf("[%s] %s CTRL=0x40 reads 0x%x: hstest_present=%u\n", V, CU_NAME(i), (unsigned)rb,
         (unsigned)present);
  printf("CUARTREC:HSTEST_PRESENT:%s:%u:0x%x\n", CU_NAME(i), (unsigned)present, (unsigned)rb);
  if (eb == 0) printf("CUARTCOV:HSTEST:CTRL6_READBACK_RECORDED:%s\n", CU_NAME(i));

  if (present) {
    // (b) TX at 1 PCLK per bit
    cu_prep(BD);
    cu_wr(p, CU_CTRL, CT_TXEN);
    cu_wr(p, CU_CTRL, CT_TXEN | CT_RXEN);
    cu_wr(i, CU_CTRL, CT_HST | CT_TXEN);
    eb = cki(V, i, "CTRL=0x41 readback", 0x41u, cu_rd(i, CU_CTRL) & CT_MASK);
    cu_wr(i, CU_DATA, 0x55u);
    delay_cyc(2000u);
    eb += cki(V, i, "HSTEST frame sent (TXFULL=0)", 0, cu_rd(i, CU_STATE) & ST_TXFULL);
    cu_wait_quiet(BD);
    pst = cu_rd(p, CU_STATE);
    if (pst & ST_RXFULL) pd = cu_rd(p, CU_DATA) & 0xFFu;
    printf("CUARTREC:HSTEST_PARTNER_STATE:%s:0x%x:0x%x\n", CU_NAME(p), (unsigned)pst, (unsigned)pd);
    e += eb;
    if (eb == 0) printf("CUARTCOV:HSTEST:TX_1PCLK_PER_BIT:%s\n", CU_NAME(i));

    // (c) RX with CTRL[6]=1 still receives a normal-speed byte
    cu_prep(BD);
    cu_wr(p, CU_CTRL, CT_TXEN);
    cu_wr(i, CU_CTRL, CT_HST | CT_RXEN);
    eb = cki(V, i, "CTRL=0x42 readback", 0x42u, cu_rd(i, CU_CTRL) & CT_MASK);
    cu_wr(p, CU_DATA, 0xC3u);
    ok = (uint32_t)cu_wait(i, CU_STATE, ST_RXFULL, ST_RXFULL, RX_WAIT);
    d = ok ? (cu_rd(i, CU_DATA) & 0xFFu) : 0x100u;
    cu_wait_quiet(BD);
    eb += cki(V, i, "HSTEST=1 receiver: STATE[1]=1 for a normal-speed byte", 1, ok);
    eb += cki(V, i, "HSTEST=1 receiver: DATA", 0xC3u, d);
    e += eb;
    if (eb == 0) printf("CUARTCOV:HSTEST:RX_UNAFFECTED_BY_CTRL6:%s\n", CU_NAME(i));
  } else {
    // absent: CTRL=0x41 must still send at BAUDDIV PCLK per bit
    cu_prep(BD);
    cu_wr(p, CU_CTRL, CT_TXEN);
    cu_wr(p, CU_CTRL, CT_TXEN | CT_RXEN);
    cu_wr(i, CU_CTRL, CT_HST | CT_TXEN);
    eb = cki(V, i, "CTRL=0x41 readback (bit 6 absent)", 0x01u, cu_rd(i, CU_CTRL) & CT_MASK);
    cu_wr(i, CU_DATA, 0x55u);
    ok = (uint32_t)cu_wait(p, CU_STATE, ST_RXFULL, ST_RXFULL, RX_WAIT);
    d = ok ? (cu_rd(p, CU_DATA) & 0xFFu) : 0x100u;
    cu_wait_quiet(BD);
    eb += cki(V, p, "partner STATE[1]=1 (CTRL[6] absent, normal frame)", 1, ok);
    eb += cki(V, p, "partner DATA (CTRL[6] absent)", 0x55u, d);
    e += eb;
    if (eb == 0) printf("CUARTCOV:HSTEST:ABSENT_BIT_PERIOD_BAUDDIV:%s\n", CU_NAME(i));
  }
  cu_quiesce(i);
  cu_quiesce(p);
  return e;
}

int main(void)
{
  int errors = 0, i;

  UartStdOutInit();
  printf("MegaSoC CMSDK UART HSTEST test (tc_cmsdk_uart_hstest), vplan %s\n", V);
  cu_save();
  tmr_start();
  errors += ck(V, "GPIO1 ALTFUNC[3:0] selects UART0/UART1 on P1[3:0]", 0xF, cu_altfunc());
  for (i = 0; i < 2; i++) errors += run_inst(i);
  cu_restore();
  tmr_restore();
  printf("Total number of cmsdk_uart_hstest errors: %d\n", errors);
  if (errors == 0) { printf("TEST PASSED\n"); TEST_PASS(); }
  else             { printf("TEST FAILED\n"); TEST_FAIL(); }
  while (1) { }
  return 0;
}
