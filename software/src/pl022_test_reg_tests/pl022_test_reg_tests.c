//==============================================================================
// pl022_test_reg_tests.c -- MegaSoC PL022 SSP integration test registers:
//                           per-line interrupt routing through SSPITOP[9:5]
//                           and SSPITIP input readback (tc_pl022_test_reg)
//
// Written 2026-11-22 (PL022 8-path close-out) by test-agent from
// verif/spec/megasoc_spec.md 5.5.2 (SSPTCR / SSPITIP / SSPITOP rows and the
// test-register rules), 5.5.5 (routing table, last bullets: ITEN=1 +
// SSPITOP[9:5] routing check, GIC level config), 5.5.8 interrupt_closed_loop
// row ("Optional"), 11 A32(5), the contract
// pl022_programmers_model.test_registers and BENCH.md "PL022 SPI responder
// and pad checker". No RTL read.
//
// vplan: MEGASOC-PL022-012 (pl022_test_register_irq_line_toggle)
//
// This is the ONLY PL022 test that writes the test-register range
// 0x080-0x08C; SSPTCR and SSPITOP are returned to 0 at the end. SSPTDR /
// TESTFIFO are not used, SSPITIP is only read.
// GIC (fixed 2026-11-23): SPIs 98-102 level-sensitive (GICD_ICFGR6) and
// enabled, GICD_CTLR.Enable=1, GICC_PMR=0xFF, GICC_CTLR.Enable=1, PSTATE.I
// masked for the whole test (nothing taken, no IAR read), so the pending bits
// follow the line levels (2 SYS_CLK irq_sync latency, spec 5.5.5). A disabled
// SPI / GICD_CTLR.Enable=0 does not show the level in this integration.
// Every pending wait counts a failure on timeout. GIC and DAIF restored.
//   1. GIC live probe, ITEN=0, SSE=0: SSPIMSC=TXIM (TXRIS=1 at idle) -> SPI
//      98+100 pending; SSPIMSC=0 -> SPI 98-102 not pending. SSPITIP read
//      with ITEN=0 recorded (A32(5)).
//   2. SSPTCR = ITEN (readback 0x1). SSPITOP=0: no line pending.
//   3. For SSPITOP bit 9 (SSPINTR), 8 (SSPTXINTR), 7 (SSPRXINTR),
//      6 (SSPRTINTR), 5 (SSPRORINTR) set alone: exactly SPI 98, 100, 99,
//      102, 101 pending and the other four not; SSPITOP=0: none pending.
//      SSPITOP readback recorded.
//   4. SSPITIP[0] follows the MISO pad P1[7]: PL022RESP:FORCE:0 -> bit0=0,
//      PL022RESP:FORCE:1 -> bit0=1 (hard; each command followed by one more
//      line before the read). Bits 1 (SSPFSSIN tie, expected 1), 2 (SSPCLKIN
//      tie, expected 0) and 4:3 (DMA clears) recorded, not asserted.
//   5. SSPITOP=0, SSPTCR=0 (readback 0 asserted), PL022RESP:OFF; with
//      ITEN=0 and IMSC=0 no SPI 98-102 pending.
// Markers: PL022COV:ITOP:<ITOP9_SPI98|ITOP8_SPI100|ITOP7_SPI99|ITOP6_SPI102|
//   ITOP5_SPI101>, PL022COV:ITIP:<ITIP_FSSIN_RECORDED|ITIP_CLKIN_RECORDED|
//   ITIP_DMACLR_RECORDED>, PL022REC:ITIP / ITOP_RB.
// Knobs: TEST_VERBOSITY=1. Expected sim length: boot ~6.5 ms + ~25 lines
//   (~4 ms), about 11 ms.
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "sys_memory_map.h"
#include "irq.h"
#include "pl022_common.h"

#define V "MEGASOC-PL022-012"

int main(void)
{
  static const unsigned int k_bit[5] = { 9u, 8u, 7u, 6u, 5u };
  static const unsigned int k_spi[5] = { SPI_COMB, SPI_TXI, SPI_RXI, SPI_RTI, SPI_ROR };
  int errors = 0, i, e, live;
  uint32_t v, itip0, itip_f0, itip_f1;
  uint64_t daif0;
  char w[88];

  UartStdOutInit();
  printf("MegaSoC PL022 test-register line toggle test (tc_pl022_test_reg)\n");
  printf("vplan: %s\n", V);
  tmr_start();
  daif0 = read_daif();
  disable_irq();            // PSTATE.I masked for the whole GIC-polling test
  p22_gic_level_cfg();
  errors += ck(V, "GICD_ICFGR6: SPIs 98-102 level-sensitive", 0, rd32(P22_ICFGR_ADDR) & P22_ICFGR_EDGE_BITS);

  // 1. idle, ITEN=0; GIC live probe first so the "not pending" checks are not vacuous
  p22_disable_drain();
  p22_wr(P22_IMSC, INT_TX);
  live = p22_pend_expect(V, "GIC live: ITEN=0 IMSC=TXIM at idle: SPI 98+100 pending",
                         PEND_BIT(SPI_COMB) | PEND_BIT(SPI_TXI), 2000u);
  p22_wr(P22_IMSC, 0u);
  live += p22_pend_expect(V, "SSE=0 IMSC=0: SPI 98-102 not pending", 0u, 2000u);
  errors += live;
  errors += ck(V, "SSPTCR reads 0 before the test", 0, p22_rd(P22_TCR) & 0x3u);
  itip0 = p22_rd(P22_ITIP);
  printf("PL022REC:ITIP:iten0:0x%x\n", (unsigned)itip0);

  // 2. ITEN=1
  p22_wr(P22_ITOP, 0u);
  p22_wr(P22_TCR, 0x1u);
  errors += ck(V, "SSPTCR = ITEN readback", 0x1u, p22_rd(P22_TCR) & 0x3u);
  errors += p22_pend_expect(V, "ITEN=1 SSPITOP=0: SPI 98-102 not pending", 0u, 2000u);

  // 3. one line at a time
  for (i = 0; i < 5; i++) {
    p22_wr(P22_ITOP, 1u << k_bit[i]);
    snprintf(w, sizeof(w), "SSPITOP[%u]=1 alone: only SPI %u pending (bit0=98..bit4=102)", k_bit[i], k_spi[i]);
    e = p22_pend_expect(V, w, PEND_BIT(k_spi[i]), 2000u);
    v = p22_rd(P22_ITOP);
    p22_wr(P22_ITOP, 0u);
    snprintf(w, sizeof(w), "SSPITOP[%u] cleared: SPI %u de-asserts (level)", k_bit[i], k_spi[i]);
    e += p22_pend_expect(V, w, 0u, 2000u);
    if (((v & 0x3FFFu) != (1u << k_bit[i])) || (v >> 16))
      printf("PL022REC:ITOP_RB:bit%u:0x%x\n", k_bit[i], (unsigned)v);
    errors += e;
    if (!e && !live) printf("PL022COV:ITOP:ITOP%u_SPI%u\n", k_bit[i], k_spi[i]);
  }

  // 4. SSPITIP with ITEN=1: bit 0 = MISO pad (responder forced level)
  printf("PL022RESP:FORCE:0\n");                         // SSE=0
  printf("[%s] MISO forced 0, reading SSPITIP\n", V);
  itip_f0 = p22_rd(P22_ITIP);
  printf("PL022RESP:FORCE:1\n");
  printf("[%s] MISO forced 1, reading SSPITIP\n", V);
  itip_f1 = p22_rd(P22_ITIP);
  errors += ck(V, "SSPITIP[0] follows MISO forced 0", 0, itip_f0 & 1u);
  errors += ck(V, "SSPITIP[0] follows MISO forced 1", 1, itip_f1 & 1u);
  errors += ck(V, "SSPITIP read [31:16] (tie)", 0, (itip_f0 | itip_f1) >> 16);
  printf("PL022REC:ITIP:iten1:miso0=0x%x:miso1=0x%x\n", (unsigned)itip_f0, (unsigned)itip_f1);
  printf("PL022REC:ITIP_BITS:fssin=%u:clkin=%u:dmaclr=%u\n", (unsigned)((itip_f1 >> 1) & 1u),
         (unsigned)((itip_f1 >> 2) & 1u), (unsigned)((itip_f1 >> 3) & 3u));
  printf("PL022COV:ITIP:ITIP_FSSIN_RECORDED\n");
  printf("PL022COV:ITIP:ITIP_CLKIN_RECORDED\n");
  printf("PL022COV:ITIP:ITIP_DMACLR_RECORDED\n");

  // 5. restore
  p22_wr(P22_ITOP, 0u);
  p22_wr(P22_TCR, 0u);
  errors += ck(V, "SSPTCR restored to 0", 0, p22_rd(P22_TCR) & 0x3u);
  printf("PL022RESP:OFF\n");
  printf("[%s] test registers restored, responder off\n", V);
  errors += p22_pend_expect(V, "ITEN=0 IMSC=0: SPI 98-102 not pending", 0u, 2000u);
  errors += ck(V, "SSPSR quiet at the end", SR_IDLE, p22_quiet_sr());
  p22_gic_level_restore();
  if (((daif0 >> 7) & 1u) == 0u) enable_irq();
  errors += ck(V, "DAIF restored", daif0, read_daif());
  tmr_restore();

  printf("Total number of pl022_test_reg errors: %d\n", errors);
  if (errors == 0) { printf("TEST PASSED\n"); TEST_PASS(); }
  else             { printf("TEST FAILED\n"); TEST_FAIL(); }
  while (1) { }
  return 0;
}
