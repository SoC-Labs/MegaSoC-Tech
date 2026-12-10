//==============================================================================
// cmsdk_uart_tx_interrupt_tests.c -- MegaSoC CMSDK APB UART0/UART1 TX
//                                    interrupt: INTSTATUS[0] W1C and TX SPI
//                                    86 / 91 (tc_cmsdk_uart_tx_interrupt)
//
// UPDATED 2026-11-22 (CMSDK UART close-out, Phase 4) by test-agent from
// verif/spec/megasoc_spec.md 5 (rows 86-95), 5.12.1 (Table 4-7 INTSTATUS/
// INTCLEAR), 5.12.2 (C4, C8), 5.12.3 (interrupt facts, interrupt_closed_loop
// row), 11 A31 (3) and the contract uart_cmsdk_programmers_model
// (registers.INTSTATUS_INTCLEAR, interrupts, uart_cmsdk_tx_interrupt_w1c).
// No RTL read.
//
// vplan: MEGASOC-CUART-002 (cmsdk_uart_tx_interrupt_intstatus_w1c)
//
// Changes against the 2026-07-27 version: the combined SPI 90/95 co-assert /
// co-deassert checks are now RECORDED only (UARTINT = OR of the four is not
// stated by the TRM, A31(3)); the trigger "STATE.TXFULL 1->0" is no longer
// assumed; CUARTCOV markers and CUARTREC records added; BAUDDIV=0x100 (frame
// 2560 PCLK) so the TX_INT set point can be told apart (buffer free = right
// after the write vs line idle = about one frame later).
//
// Per UART (UART0 then UART1): BAUDDIV programmed first, CTRL = TX_EN |
// TX_INTEN (other enables 0, HSTEST=0), INTSTATUS cleared. Write one byte.
// Required: INTSTATUS[0]=1 after the byte is sent and SPI 86 (UART0) / 91
// (UART1) pending at the GIC; write INTSTATUS[0]=1 (INTCLEAR): INTSTATUS[0]
// reads 0 and the SPI is no longer pending.
// Recorded only (A31(3), C8): PCLK from the DATA write to INTSTATUS[0]=1 and
// STATE at that moment (TX_INT_SET_POINT); whether INTSTATUS[0] and the SPI
// are still 1 two frames later without a clear (TX_INT_LEVEL_OR_PULSE);
// combined SPI 90/95 pending with TX_INT and after the W1C
// (COMB_SPI_WITH_TX_INT); INTSTATUS[0] / SPI after a byte sent with
// TX_INTEN=0 (TX_INT_WITH_INTEN0).
//
// GIC: GICD_CTLR=1, SPIs 86/90/91/95 enabled, GICC_PMR=0xFF, GICC_CTLR=1,
// PSTATE.I masked (polling GICD_ISPENDR). GIC, TIMER1 and UART state restored.
// Markers: CUARTCOV:IRQ:TX_INT_SET_AFTER_SEND|TX_SPI_PENDING|
//          INTCLEAR_W1C_CLEARS_INTSTATUS0|TX_SPI_IDLE_AFTER_W1C:<Ux>
// Knobs: TEST_VERBOSITY=1. Expected sim length: boot + well under 1 ms.
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "sys_memory_map.h"
#include "sys_intr_map.h"
#include "irq.h"
#include "cuart_common.h"

#define V "MEGASOC-CUART-002"
#define BD 0x100u
#define SPI_WAIT_CYC 4000u

static int tx_int_inst(int i)
{
  int e = 0, e_set, e_spi, e_w1c, e_idle;
  unsigned spi = CU_SPI_TX(i), comb = CU_SPI_COMB(i);
  uint32_t t0, set_cyc = 0, st_at_set = 0, ok_set, ok_spi, comb_with, is_late, spi_late,
           is_after, ok_idle, comb_after, is0_pre, is_inten0, spi_inten0, is_preclr, spi_pre;

  printf("[%s] %s: TX interrupt, SPI %u (combined %u recorded only)\n", V, CU_LONG(i), spi, comb);
  cu_prep(BD);
  cu_wr(i, CU_CTRL, CT_TXEN | CT_TXIE);
  is0_pre = cu_rd(i, CU_INT) & IS_TX;          // before any byte (recorded)
  cu_wr(i, CU_INT, IS_MASK);
  gicd_set(GICD_ICPENDR_OFF, spi);
  gicd_set(GICD_ICPENDR_OFF, comb);
  // Before the byte (TX idle, after the clear): recorded, what sets TX_INT is
  // not stated (A31(3)).
  is_preclr = cu_rd(i, CU_INT) & IS_TX;
  spi_pre = gicd_bit(GICD_ISPENDR_OFF, spi);

  t0 = tmr_now();
  cu_wr(i, CU_DATA, 0x55u);
  ok_set = 0;
  while ((uint32_t)(tmr_now() - t0) < 3u * FRAME_CYC(BD) + 20000u) {
    if (cu_rd(i, CU_INT) & IS_TX) {
      set_cyc = tmr_now() - t0;
      st_at_set = cu_rd(i, CU_STATE);
      ok_set = 1;
      break;
    }
  }
  ok_spi = (uint32_t)spi_pend_wait(spi, 1, SPI_WAIT_CYC);
  comb_with = gicd_bit(GICD_ISPENDR_OFF, comb);
  delay_cyc(2u * FRAME_CYC(BD) + QUIET_CYC(BD));   // byte fully out, no clear yet
  is_late = cu_rd(i, CU_INT) & IS_TX;
  spi_late = gicd_bit(GICD_ISPENDR_OFF, spi);

  cu_wr(i, CU_INT, IS_TX);                         // INTCLEAR, write 1 to clear
  is_after = cu_rd(i, CU_INT) & IS_TX;
  ok_idle = (uint32_t)spi_pend_wait(spi, 0, SPI_WAIT_CYC);
  comb_after = gicd_bit(GICD_ISPENDR_OFF, comb);

  e_set = cki(V, i, "INTSTATUS[0] TX_INT=1 after the byte is sent", 1, ok_set);
  e_spi = cki(V, i, "TX SPI pending with TX_INT", 1, ok_spi);
  e_w1c = cki(V, i, "INTSTATUS[0]=0 after INTCLEAR[0]=1", 0, is_after);
  e_idle = cki(V, i, "TX SPI not pending after the W1C", 1, ok_idle);
  e += e_set + e_spi + e_w1c + e_idle;

  printf("CUARTREC:TX_INT_SET_POINT:%s:%u:0x%x:frame=%u\n", CU_NAME(i), (unsigned)set_cyc,
         (unsigned)st_at_set, (unsigned)FRAME_CYC(BD));
  printf("CUARTREC:TX_INT_LEVEL_OR_PULSE:%s:%u:%u\n", CU_NAME(i), (unsigned)is_late,
         (unsigned)spi_late);
  printf("CUARTREC:COMB_SPI_WITH_TX_INT:%s:%u:%u\n", CU_NAME(i), (unsigned)comb_with,
         (unsigned)comb_after);
  if (e_set == 0) printf("CUARTCOV:IRQ:TX_INT_SET_AFTER_SEND:%s\n", CU_NAME(i));
  if (e_spi == 0) printf("CUARTCOV:IRQ:TX_SPI_PENDING:%s\n", CU_NAME(i));
  if (e_set == 0 && e_w1c == 0) printf("CUARTCOV:IRQ:INTCLEAR_W1C_CLEARS_INTSTATUS0:%s\n", CU_NAME(i));
  if (e_spi == 0 && e_idle == 0) printf("CUARTCOV:IRQ:TX_SPI_IDLE_AFTER_W1C:%s\n", CU_NAME(i));

  // TX_INTEN=0: record whether INTSTATUS[0] / the SPI set (no claim made)
  cu_wr(i, CU_CTRL, CT_TXEN);
  cu_wr(i, CU_INT, IS_MASK);
  gicd_set(GICD_ICPENDR_OFF, spi);
  cu_wr(i, CU_DATA, 0xA5u);
  delay_cyc(2u * FRAME_CYC(BD) + QUIET_CYC(BD));
  is_inten0 = cu_rd(i, CU_INT) & IS_TX;
  spi_inten0 = gicd_bit(GICD_ISPENDR_OFF, spi);
  printf("CUARTREC:TX_INT_WITH_INTEN0:%s:%u:%u\n", CU_NAME(i), (unsigned)is_inten0,
         (unsigned)spi_inten0);
  printf("[%s] %s before the byte: INTSTATUS[0]=%u at enable, %u after clear, SPI pend %u\n", V,
         CU_NAME(i), (unsigned)is0_pre, (unsigned)is_preclr, (unsigned)spi_pre);

  cu_quiesce(i);
  gicd_set(GICD_ICPENDR_OFF, spi);
  gicd_set(GICD_ICPENDR_OFF, comb);
  printf("[%s] %s: sub-errors=%d\n", V, CU_LONG(i), e);
  return e;
}

static const unsigned k_spis[4] = { 86u, 90u, 91u, 95u };

int main(void)
{
  int errors = 0, i;
  uint64_t daif0;
  uint32_t o_dct, o_cct, o_pmr, sv_en[4];

  UartStdOutInit();
  printf("MegaSoC CMSDK UART TX interrupt W1C test (tc_cmsdk_uart_tx_interrupt), vplan %s\n", V);
  daif0 = read_daif();
  disable_irq();
  cu_save();
  tmr_start();
  errors += ck(V, "UART0 TX SPI id", 86, UART0_TX_INTR);
  errors += ck(V, "UART1 TX SPI id", 91, UART1_TX_INTR);

  o_dct = rd32(GICD_BASE + GICD_CTLR_OFF);
  o_cct = rd32(GICC_BASE + GICC_CTLR_OFF);
  o_pmr = rd32(GICC_BASE + GICC_PMR_OFF);
  for (i = 0; i < 4; i++) sv_en[i] = gicd_bit(GICD_ISENABLER_OFF, k_spis[i]);
  wr32(GICD_BASE + GICD_CTLR_OFF, o_dct | 1u);
  for (i = 0; i < 4; i++) gicd_set(GICD_ISENABLER_OFF, k_spis[i]);
  wr32(GICC_BASE + GICC_PMR_OFF, 0xFFu);
  wr32(GICC_BASE + GICC_CTLR_OFF, o_cct | 1u);

  for (i = 0; i < 2; i++) errors += tx_int_inst(i);

  cu_restore();
  for (i = 0; i < 4; i++) {
    gicd_set(GICD_ICENABLER_OFF, k_spis[i]);
    gicd_set(GICD_ICPENDR_OFF, k_spis[i]);
    if (sv_en[i]) gicd_set(GICD_ISENABLER_OFF, k_spis[i]);
  }
  wr32(GICC_BASE + GICC_PMR_OFF, o_pmr);
  wr32(GICC_BASE + GICC_CTLR_OFF, o_cct);
  wr32(GICD_BASE + GICD_CTLR_OFF, o_dct);
  tmr_restore();
  if (((daif0 >> 7) & 1u) == 0u) enable_irq();
  errors += ck(V, "DAIF restored", daif0, read_daif());
  errors += ck(V, "UART0 BAUDDIV restored", g_cu_sv_baud[0], cu_rd(0, CU_BAUD) & BAUD_MASK);

  printf("Total number of cmsdk uart tx interrupt errors: %d\n", errors);
  if (errors == 0) { printf("TEST PASSED\n"); TEST_PASS(); }
  else             { printf("TEST FAILED\n"); TEST_FAIL(); }
  while (1) { }
  return 0;
}
