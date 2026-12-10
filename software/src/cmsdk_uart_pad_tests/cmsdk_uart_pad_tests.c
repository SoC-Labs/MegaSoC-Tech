//==============================================================================
// cmsdk_uart_pad_tests.c -- MegaSoC CMSDK APB UART0/UART1 pad boundary: TXEN
//                           vs CTRL[0], pad data both ways, TXD bit period
//                           (tc_cmsdk_uart_pad / tc_cmsdk_uart_clk)
//
// Written 2026-11-22 (CMSDK UART close-out, Phase 4) by test-agent from
// verif/spec/megasoc_spec.md 5.12.1 (T1, T7, T8, T9, T12, T14), 5.12.3 (pads,
// bench cross loopback, PCLK/PCLKG/BAUDTICK facts, pad and clock_power rows),
// 11 A31 (6)(9)(12) and the contract uart_cmsdk_programmers_model
// (instances[].pads, registers.CTRL.TX_EN, bench_wiring.pad_loopback,
// frame_and_baud, clock_reset_power_integration.pclk/pclkg). No RTL read.
// Bench: megasoc_cmsdk_uart_pad_checker.sv (BENCH.md "CMSDK UART pad checker").
//
// vplan: MEGASOC-CONN-006 (uart0_uart1_pads)
//        MEGASOC-CUART-008 (cmsdk_uart_tx_bit_period_equals_bauddiv_pclk)
//
// CONN-006 (a) TXEN: per UART, partner held at CTRL=0x01, BAUDDIV=16 on both;
//   write CTRL = 0x00, 0x01, 0x3E, 0x3F (HSTEST=0), check the CTRL readback,
//   wait >> lag+3 PCLK; the bench checks that the TXD pad (P1[1] / P1[3]) is
//   strongly driven exactly when CTRL[0]=1 (a_cuart_txen_eq_ctrl0,
//   a_cuart_pad_oe_eq_ctrl0). Status raised by the enables is cleared after.
// CONN-006 (b) pad path: BAUDDIV=16, TX_EN on both then CTRL=0x03 on both;
//   UART0 sends 0x1E (P1[1] -> UART1), UART1 sends 0x87 (P1[3] -> UART0); the
//   partner must have STATE[1]=1 and DATA = the byte. Both bytes are not bit
//   palindromes, so the bench's LSB/MSB-first decodes differ (A31(9) record).
// CUART-008: for BAUDDIV 16, 32, 256 (exact) and 24 (tolerance), per sender:
//   one 0xA5 frame, quiet, then one 0x55 frame, quiet (each a separate bench
//   burst; the newest burst is the 0x55 one, bit 7 = 0 for TEN_BIT_PERIODS).
//   Software checks: the partner receives 0xA5 and 0x55 (16/32/256); at 24
//   the partner result is recorded only (A31(6)) and only the sender TX
//   completion (TXFULL=0) is checked. The bit-period / frame check itself is
//   the bench's MEGASOC_CUART_CLK line for each marker.
//
// Markers: CUARTCOV:PAD:CTRL_0X00_OE0|CTRL_0X01_OE1|CTRL_0X3E_OE0|CTRL_0X3F_OE1:<Ux>
//          CUARTCOV:PAD:U0_TXD_P1_1_TO_U1_RXD_P1_2:U0:<byte>, ..._P1_3_TO_..._P1_0:U1:<byte>
//          CUARTCOV:CLK:DIV16_EXACT|DIV32_EXACT|DIV256_EXACT|DIV24_TOLERANCE:<Ux>
//          CUARTCOV:CLK:TEN_BIT_PERIODS:<Ux>; CUARTREC:DIV24_PARTNER_RX
// Knobs: TEST_VERBOSITY=1. Expected sim length: boot + well under 1 ms.
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "sys_memory_map.h"
#include "cuart_common.h"

#define V_PAD "MEGASOC-CONN-006"
#define V_CLK "MEGASOC-CUART-008"

#define OE_SETTLE_CYC 200u
#define RX_WAIT(bd)   (40u * FRAME_CYC(bd) + 20000u)

static int txen_part(int i)
{
  static const uint32_t k_ctrl[4] = { 0x00u, 0x01u, 0x3Eu, 0x3Fu };
  static const char *k_bin[4] = { "CTRL_0X00_OE0", "CTRL_0X01_OE1", "CTRL_0X3E_OE0", "CTRL_0X3F_OE1" };
  int e = 0, k, ek, p = CU_PARTNER(i);
  char w[64];

  cu_prep(BAUD_MIN);
  cu_wr(p, CU_CTRL, CT_TXEN);           // partner drives the RXD of the UART under test
  for (k = 0; k < 4; k++) {
    cu_wr(i, CU_CTRL, k_ctrl[k]);
    delay_cyc(OE_SETTLE_CYC);
    snprintf(w, sizeof(w), "CTRL=0x%02x readback", (unsigned)k_ctrl[k]);
    ek = cki(V_PAD, i, w, k_ctrl[k], cu_rd(i, CU_CTRL) & CT_MASK);
    e += ek;
    if (ek == 0) printf("CUARTCOV:PAD:%s:%s\n", k_bin[k], CU_NAME(i));
  }
  cu_quiesce(i);
  cu_quiesce(p);
  return e;
}

// s sends b at BAUDDIV bd; partner must receive it. Returns errors.
static int send_check(const char *vid, int s, uint32_t b, uint32_t bd, int check_rx,
                      uint32_t *got)
{
  int e = 0, p = CU_PARTNER(s);
  uint32_t ok, d = 0x100u;
  char w[64];

  e += cki(vid, s, "TX idle before write (TXFULL=0)", 1,
           (uint32_t)cu_wait(s, CU_STATE, ST_TXFULL, 0u, RX_WAIT(bd)));
  cu_wr(s, CU_DATA, b);
  ok = (uint32_t)cu_wait(p, CU_STATE, ST_RXFULL, ST_RXFULL, RX_WAIT(bd));
  if (ok) d = cu_rd(p, CU_DATA) & 0xFFu;
  cu_wait_quiet(bd);
  e += cki(vid, s, "TX done (TXFULL=0)", 0, cu_rd(s, CU_STATE) & ST_TXFULL);
  if (check_rx) {
    snprintf(w, sizeof(w), "partner STATE[1]=1 for 0x%02x (BAUDDIV %u)", (unsigned)b, (unsigned)bd);
    e += cki(vid, p, w, 1, ok);
    snprintf(w, sizeof(w), "partner DATA (BAUDDIV %u)", (unsigned)bd);
    e += cki(vid, p, w, b, d);
  }
  if (got) *got = ok ? d : 0x100u;
  return e;
}

static int pad_path_part(void)
{
  int e = 0, e0, e1;
  cu_prep(BAUD_MIN);
  cu_enable(CT_TXEN | CT_RXEN, CT_TXEN | CT_RXEN);
  e0 = send_check(V_PAD, 0, 0x1Eu, BAUD_MIN, 1, 0);
  e1 = send_check(V_PAD, 1, 0x87u, BAUD_MIN, 1, 0);
  if (e0 == 0) printf("CUARTCOV:PAD:U0_TXD_P1_1_TO_U1_RXD_P1_2:U0:0x1E\n");
  if (e1 == 0) printf("CUARTCOV:PAD:U1_TXD_P1_3_TO_U0_RXD_P1_0:U1:0x87\n");
  e += e0 + e1;
  e += ck(V_PAD, "no RX overrun on either UART", 0,
          (cu_rd(0, CU_STATE) | cu_rd(1, CU_STATE)) & ST_RXO);
  return e;
}

static int clk_part(uint32_t bd, int s)
{
  int e = 0, exact = (bd % 16u) == 0u;
  uint32_t g1 = 0, g2 = 0;
  const char *bin = bd == 16u ? "DIV16_EXACT" : bd == 32u ? "DIV32_EXACT" :
                    bd == 256u ? "DIV256_EXACT" : "DIV24_TOLERANCE";

  cu_prep(bd);
  cu_enable(CT_TXEN | CT_RXEN, CT_TXEN | CT_RXEN);
  e += cki(V_CLK, s, "BAUDDIV readback", bd, cu_rd(s, CU_BAUD) & BAUD_MASK);
  e += send_check(V_CLK, s, 0xA5u, bd, exact, &g1);
  e += send_check(V_CLK, s, 0x55u, bd, exact, &g2);
  if (!exact)
    printf("CUARTREC:DIV24_PARTNER_RX:%s:0x%x:0x%x\n", CU_NAME(s), (unsigned)g1, (unsigned)g2);
  if (e == 0) {
    printf("CUARTCOV:CLK:%s:%s\n", bin, CU_NAME(s));
    if (exact) printf("CUARTCOV:CLK:TEN_BIT_PERIODS:%s\n", CU_NAME(s));
  }
  return e;
}

int main(void)
{
  int errors = 0, i, k;
  static const uint32_t k_bd[4] = { 16u, 32u, 256u, 24u };

  UartStdOutInit();
  printf("MegaSoC CMSDK UART pad test (tc_cmsdk_uart_pad), vplan %s %s\n", V_PAD, V_CLK);
  cu_save();
  tmr_start();
  errors += ck(V_PAD, "GPIO1 ALTFUNC[3:0] selects UART0/UART1 on P1[3:0]", 0xF, cu_altfunc());

  printf("[%s] (a) TXEN vs CTRL[0], CTRL = 0x00/0x01/0x3E/0x3F\n", V_PAD);
  for (i = 0; i < 2; i++) errors += txen_part(i);
  printf("[%s] (b) pad path both ways at BAUDDIV=16\n", V_PAD);
  errors += pad_path_part();
  printf("[%s] TXD bit period at BAUDDIV 16/32/256 (exact) and 24 (tolerance)\n", V_CLK);
  for (k = 0; k < 4; k++)
    for (i = 0; i < 2; i++) errors += clk_part(k_bd[k], i);

  cu_restore();
  tmr_restore();
  printf("Total number of cmsdk_uart_pad errors: %d\n", errors);
  if (errors == 0) { printf("TEST PASSED\n"); TEST_PASS(); }
  else             { printf("TEST FAILED\n"); TEST_FAIL(); }
  while (1) { }
  return 0;
}
