//==============================================================================
// cmsdk_uart_overrun_w1c_tests.c -- MegaSoC CMSDK APB UART0/UART1 TX and RX
//                                   overrun, single-W1C clear on either route
//                                   (tc_cmsdk_uart_overrun)
//
// Written 2026-11-22 (CMSDK UART close-out, Phase 4) by test-agent from
// verif/spec/megasoc_spec.md 5.12.1 (T2/T4/T5, H1 verdict), 5.12.2 (C1/C3/C4/
// C6), 5.12.3 (interrupt_closed_loop and error rows), 11 A31 (2)(4) and the
// contract uart_cmsdk_programmers_model (registers.STATE, INTSTATUS_INTCLEAR,
// tx_path.third_write_sets_txoverrun, interrupts.overrun_interrupts,
// uart_cmsdk_tx_overrun, uart_cmsdk_rx_overrun). No RTL read.
//
// vplan: MEGASOC-CUART-003 (cmsdk_uart_rxoverrun_state_w1c), TX and RX halves.
// cmsdk_uart_rxoverrun_tests (older RX-only test) is left unchanged.
//
// (a) TX overrun, sender UART0 then UART1, BAUDDIV=0x1000 on both (frame
//     40960 PCLK, ~410 us): sender CTRL=TX_EN|TXO_INTEN, partner CTRL=0x03.
//     Write byte 1, (wait until it has left the buffer), write byte 2, read
//     STATE: TXFULL=1 required, then write byte 3 while TXFULL=1. Required:
//     STATE[2]=1, INTSTATUS[2]=1, SPI 88 (UART0) / 93 (UART1) pending.
//     Run A clears with INTCLEAR[2]=1 only, run B with STATE[2]=1 only; each
//     time STATE[2] and INTSTATUS[2] both read 0 and the SPI leaves pending
//     (TRM p.4-10, C3). Run C (TXO_INTEN=0) records STATE[2]/INTSTATUS[2]
//     (A31(4)). The partner's received bytes are recorded (A31(2)).
//     The A sequence for UART0 is run once first as an I-cache warm-up.
// (b) RX overrun, receiver UART0 then UART1, BAUDDIV=16: receiver CTRL =
//     TX_EN|RX_EN|RXO_INTEN, the partner sends 2 bytes and the receiver DATA
//     is not read in between. Required: STATE[3]=1, INTSTATUS[3]=1, SPI 89 /
//     94 pending; run A INTCLEAR[3]=1 only, run B STATE[3]=1 only, each time
//     both bits 0 and the SPI not pending. Run C (RXO_INTEN=0) recorded.
//     The byte DATA holds after the overrun is recorded (A31(2)).
//
// GIC is observed through GICD_ISPENDR with PSTATE.I masked (polling; the
// real-handler loop is cmsdk_uart_irq_handler_tests / MEGASOC-CUART-010).
// No GICD_IPRIORITYR/IGROUPR access. GIC, TIMER1 and UART state restored.
//
// Markers: CUARTCOV:OVR:<TXFULL_1_BEFORE_3RD_WRITE|TXO_STATE2_SET|
//   TXO_INTSTATUS2_SET|TXO_SPI_PENDING|TXO_CLEARED_BY_INTCLEAR|
//   TXO_CLEARED_BY_STATE|RXO_STATE3_SET|RXO_INTSTATUS3_SET|RXO_SPI_PENDING|
//   RXO_CLEARED_BY_INTCLEAR|RXO_CLEARED_BY_STATE>:<Ux>
//   CUARTREC:TXO_PARTNER_BYTES / RXO_DATA_AFTER_OVERRUN / TXO_STATE_WITH_INTEN0
//   / RXO_STATE_WITH_INTEN0
//
// Knobs: TEST_VERBOSITY=1. Expected sim length: boot + ~11 ms (7 TX-overrun
// runs at ~1.5 ms each) + <1 ms RX part.
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "sys_memory_map.h"
#include "irq.h"
#include "cuart_common.h"

#define V "MEGASOC-CUART-003"

#define BD_TXO  0x1000u
#define BD_RXO  16u
#define SPI_WAIT_CYC 4000u

enum { CLR_INTCLEAR = 0, CLR_STATE = 1, CLR_NONE_INTEN0 = 2 };
static const char *k_run[3] = { "A(INTCLEAR)", "B(STATE)", "C(INTEN=0)" };

typedef struct {
  uint32_t s0, pre_to, s2, wrote3, s3, i3;
} txo_seq_t;

// 3-write TX overrun sequence. No prints inside (window ~410 us).
static __attribute__((noinline)) void txo_seq(int s, txo_seq_t *r)
{
  uint32_t t0;
  r->s0 = cu_rd(s, CU_STATE);
  cu_wr(s, CU_DATA, 0x11u);
  t0 = tmr_now();
  while ((cu_rd(s, CU_STATE) & ST_TXFULL) && (uint32_t)(tmr_now() - t0) < 2u * BD_TXO) { }
  r->pre_to = cu_rd(s, CU_STATE) & ST_TXFULL;
  cu_wr(s, CU_DATA, 0x22u);
  r->s2 = cu_rd(s, CU_STATE);
  r->wrote3 = 0;
  if (r->s2 & ST_TXFULL) {
    cu_wr(s, CU_DATA, 0x33u);
    r->wrote3 = 1;
  }
  r->s3 = cu_rd(s, CU_STATE);
  r->i3 = cu_rd(s, CU_INT);
}

static int tx_overrun_run(int s, int mode, int warmup)
{
  int e = 0, p = CU_PARTNER(s);
  unsigned int spi = CU_SPI_TXO(s);
  uint32_t ctrl = CT_TXEN | (mode == CLR_NONE_INTEN0 ? 0u : CT_TXOIE);
  uint32_t pend_set = 0, st_c = 0, is_c = 0, pend_clr = 0, n = 0, rb[3] = {0, 0, 0};
  int e_pre, e_st, e_is, e_spi, e_clr;
  txo_seq_t r;
  char w[96];

  cu_prep(BD_TXO);
  if (s == 0) cu_enable(ctrl, CT_TXEN | CT_RXEN);
  else        cu_enable(CT_TXEN | CT_RXEN, ctrl);
  gicd_set(GICD_ICPENDR_OFF, spi);
  e += cki(V, s, "TX overrun SPI idle before stimulus", 0, gicd_bit(GICD_ISPENDR_OFF, spi));

  txo_seq(s, &r);
  // --- no prints until the partner bytes are collected (2 frames) ---
  if (mode != CLR_NONE_INTEN0) {
    pend_set = (uint32_t)spi_pend_wait(spi, 1, SPI_WAIT_CYC);
    if (mode == CLR_INTCLEAR) cu_wr(s, CU_INT, IS_TXO);
    else                      cu_wr(s, CU_STATE, ST_TXO);
    st_c = cu_rd(s, CU_STATE);
    is_c = cu_rd(s, CU_INT);
    pend_clr = (uint32_t)spi_pend_wait(spi, 0, SPI_WAIT_CYC);
  } else {
    pend_set = gicd_bit(GICD_ISPENDR_OFF, spi);
  }
  // Up to 3 bytes: 3 frames for each of the first two, 1.2 frames for a 3rd.
  while (n < 3u && cu_wait(p, CU_STATE, ST_RXFULL, ST_RXFULL,
                           n < 2u ? 3u * FRAME_CYC(BD_TXO) : 12u * BD_TXO))
    rb[n++] = cu_rd(p, CU_DATA) & 0xFFu;
  cu_wait_quiet(BD_TXO);
  if (mode == CLR_NONE_INTEN0) {
    st_c = cu_rd(s, CU_STATE);
    is_c = cu_rd(s, CU_INT);
  }

  if (warmup) {
    printf("[%s] warm-up %s: s2=0x%x s3=0x%x i3=0x%x (info only)\n", V, CU_NAME(s),
           (unsigned)r.s2, (unsigned)r.s3, (unsigned)r.i3);
    cu_quiesce(s);
    return 0;
  }
  printf("[%s] TXO %s run %s: s0=0x%x s2=0x%x w3=%u s3=0x%x is3=0x%x pend=%u after=0x%x/0x%x\n",
         V, CU_NAME(s), k_run[mode], (unsigned)r.s0, (unsigned)r.s2, (unsigned)r.wrote3,
         (unsigned)r.s3, (unsigned)r.i3, (unsigned)pend_set, (unsigned)st_c, (unsigned)is_c);
  printf("CUARTREC:TXO_PARTNER_BYTES:%s:%s:%u:0x%02x:0x%02x:0x%02x\n", CU_NAME(s),
         mode == CLR_INTCLEAR ? "A" : (mode == CLR_STATE ? "B" : "C"), (unsigned)n,
         (unsigned)rb[0], (unsigned)rb[1], (unsigned)rb[2]);

  e += cki(V, s, "TX idle before byte 1: STATE.TXFULL", 0, r.s0 & ST_TXFULL);
  e += cki(V, s, "precondition: byte 1 left the buffer before byte 2", 0, r.pre_to);
  e_pre = cki(V, s, "STATE.TXFULL=1 before the 3rd write", ST_TXFULL, r.s2 & ST_TXFULL);
  e += e_pre;
  if (mode == CLR_NONE_INTEN0) {
    printf("CUARTREC:TXO_STATE_WITH_INTEN0:%s:%u:%u:%u\n", CU_NAME(s),
           (unsigned)((r.s3 & ST_TXO) >> 2), (unsigned)((r.i3 & IS_TXO) >> 2),
           (unsigned)pend_set);
    cu_wr(s, CU_STATE, ST_TXO);
    cu_wr(s, CU_INT, IS_MASK);
    e += cki(V, s, "INTEN=0 run: STATE[2] after STATE W1C", 0, cu_rd(s, CU_STATE) & ST_TXO);
    if (e_pre == 0) printf("CUARTCOV:OVR:TXFULL_1_BEFORE_3RD_WRITE:%s\n", CU_NAME(s));
    cu_quiesce(s);
    gicd_set(GICD_ICPENDR_OFF, spi);
    return e;
  }
  e_st = cki(V, s, "STATE[2] TX overrun after 3rd write", ST_TXO, r.s3 & ST_TXO);
  e_is = cki(V, s, "INTSTATUS[2] TX overrun int after 3rd write", IS_TXO, r.i3 & IS_TXO);
  snprintf(w, sizeof(w), "SPI %u pending after TX overrun", spi);
  e_spi = cki(V, s, w, 1, pend_set);
  snprintf(w, sizeof(w), "run %s: STATE[2] after the single W1C", k_run[mode]);
  e_clr = cki(V, s, w, 0, st_c & ST_TXO);
  snprintf(w, sizeof(w), "run %s: INTSTATUS[2] after the single W1C", k_run[mode]);
  e_clr += cki(V, s, w, 0, is_c & IS_TXO);
  snprintf(w, sizeof(w), "run %s: SPI %u not pending after the W1C", k_run[mode], spi);
  e_clr += cki(V, s, w, 1, pend_clr);
  e += e_st + e_is + e_spi + e_clr;
  e += cki(V, s, "STATE[2] still 0 after the frames", 0, cu_rd(s, CU_STATE) & ST_TXO);
  e += cki(V, s, "partner received at least 2 bytes", 1, n >= 2u);
  if (n >= 1u) e += cki(V, p, "partner first byte = byte 1", 0x11u, rb[0]);

  if (e_pre == 0) printf("CUARTCOV:OVR:TXFULL_1_BEFORE_3RD_WRITE:%s\n", CU_NAME(s));
  if (e_pre == 0 && e_st == 0) printf("CUARTCOV:OVR:TXO_STATE2_SET:%s\n", CU_NAME(s));
  if (e_pre == 0 && e_is == 0) printf("CUARTCOV:OVR:TXO_INTSTATUS2_SET:%s\n", CU_NAME(s));
  if (e_pre == 0 && e_spi == 0) printf("CUARTCOV:OVR:TXO_SPI_PENDING:%s\n", CU_NAME(s));
  if (e_st == 0 && e_is == 0 && e_clr == 0)
    printf("CUARTCOV:OVR:%s:%s\n",
           mode == CLR_INTCLEAR ? "TXO_CLEARED_BY_INTCLEAR" : "TXO_CLEARED_BY_STATE", CU_NAME(s));
  cu_quiesce(s);
  gicd_set(GICD_ICPENDR_OFF, spi);
  return e;
}

static int rx_overrun_run(int rcv, int mode)
{
  int e = 0, snd = CU_PARTNER(rcv);
  unsigned int spi = CU_SPI_RXO(rcv);
  uint32_t ctrl = CT_TXEN | CT_RXEN | (mode == CLR_NONE_INTEN0 ? 0u : CT_RXOIE);
  uint32_t ok1, ok2, st, is, pend_set, st_c = 0, is_c = 0, pend_clr = 0, d;
  int e_st, e_is, e_spi, e_clr = 0;
  char w[96];

  cu_prep(BD_RXO);
  if (rcv == 0) cu_enable(ctrl, CT_TXEN);
  else          cu_enable(CT_TXEN, ctrl);
  gicd_set(GICD_ICPENDR_OFF, spi);
  e += cki(V, rcv, "RX overrun SPI idle before stimulus", 0, gicd_bit(GICD_ISPENDR_OFF, spi));

  cu_wr(snd, CU_DATA, 0x5Au);
  ok1 = (uint32_t)cu_wait(rcv, CU_STATE, ST_RXFULL, ST_RXFULL, 40u * FRAME_CYC(BD_RXO) + 20000u);
  cu_wr(snd, CU_DATA, 0xA6u);                 // receiver DATA not read
  ok2 = (uint32_t)cu_wait(rcv, CU_STATE, ST_RXO, ST_RXO, 40u * FRAME_CYC(BD_RXO) + 20000u);
  cu_wait_quiet(BD_RXO);
  st = cu_rd(rcv, CU_STATE);
  is = cu_rd(rcv, CU_INT);
  if (mode != CLR_NONE_INTEN0) {
    pend_set = (uint32_t)spi_pend_wait(spi, 1, SPI_WAIT_CYC);
    if (mode == CLR_INTCLEAR) cu_wr(rcv, CU_INT, IS_RXO);
    else                      cu_wr(rcv, CU_STATE, ST_RXO);
    st_c = cu_rd(rcv, CU_STATE);
    is_c = cu_rd(rcv, CU_INT);
    pend_clr = (uint32_t)spi_pend_wait(spi, 0, SPI_WAIT_CYC);
  } else {
    pend_set = gicd_bit(GICD_ISPENDR_OFF, spi);
  }
  d = cu_rd(rcv, CU_DATA) & 0xFFu;

  printf("[%s] RXO %s run %s: ok=%u/%u st=0x%x is=0x%x pend=%u after=0x%x/0x%x data=0x%02x\n",
         V, CU_NAME(rcv), k_run[mode], (unsigned)ok1, (unsigned)ok2, (unsigned)st,
         (unsigned)is, (unsigned)pend_set, (unsigned)st_c, (unsigned)is_c, (unsigned)d);
  printf("CUARTREC:RXO_DATA_AFTER_OVERRUN:%s:%s:0x%02x\n", CU_NAME(rcv),
         mode == CLR_INTCLEAR ? "A" : (mode == CLR_STATE ? "B" : "C"), (unsigned)d);
  e += cki(V, rcv, "receiver RXFULL=1 after byte 1", 1, ok1);
  if (mode == CLR_NONE_INTEN0) {
    printf("CUARTREC:RXO_STATE_WITH_INTEN0:%s:%u:%u:%u\n", CU_NAME(rcv),
           (unsigned)((st & ST_RXO) >> 3), (unsigned)((is & IS_RXO) >> 3), (unsigned)pend_set);
    cu_quiesce(rcv);
    gicd_set(GICD_ICPENDR_OFF, spi);
    return e;
  }
  e_st = cki(V, rcv, "STATE[3] RX overrun after 2nd byte unread", ST_RXO, st & ST_RXO);
  e_st += cki(V, rcv, "STATE[3] seen within the wait", 1, ok2);
  e_is = cki(V, rcv, "INTSTATUS[3] RX overrun int", IS_RXO, is & IS_RXO);
  snprintf(w, sizeof(w), "SPI %u pending after RX overrun", spi);
  e_spi = cki(V, rcv, w, 1, pend_set);
  snprintf(w, sizeof(w), "run %s: STATE[3] after the single W1C", k_run[mode]);
  e_clr += cki(V, rcv, w, 0, st_c & ST_RXO);
  snprintf(w, sizeof(w), "run %s: INTSTATUS[3] after the single W1C", k_run[mode]);
  e_clr += cki(V, rcv, w, 0, is_c & IS_RXO);
  snprintf(w, sizeof(w), "run %s: SPI %u not pending after the W1C", k_run[mode], spi);
  e_clr += cki(V, rcv, w, 1, pend_clr);
  e += e_st + e_is + e_spi + e_clr;
  if (e_st == 0) printf("CUARTCOV:OVR:RXO_STATE3_SET:%s\n", CU_NAME(rcv));
  if (e_st == 0 && e_is == 0) printf("CUARTCOV:OVR:RXO_INTSTATUS3_SET:%s\n", CU_NAME(rcv));
  if (e_st == 0 && e_spi == 0) printf("CUARTCOV:OVR:RXO_SPI_PENDING:%s\n", CU_NAME(rcv));
  if (e_st == 0 && e_is == 0 && e_clr == 0)
    printf("CUARTCOV:OVR:%s:%s\n",
           mode == CLR_INTCLEAR ? "RXO_CLEARED_BY_INTCLEAR" : "RXO_CLEARED_BY_STATE",
           CU_NAME(rcv));
  cu_quiesce(rcv);
  gicd_set(GICD_ICPENDR_OFF, spi);
  return e;
}

static const unsigned int k_spis[4] = { 88u, 89u, 93u, 94u };

int main(void)
{
  int errors = 0, i, m;
  uint64_t daif0;
  uint32_t o_dct, o_cct, o_pmr, sv_en[4];

  UartStdOutInit();
  printf("MegaSoC CMSDK UART TX/RX overrun W1C test (tc_cmsdk_uart_overrun), vplan %s\n", V);
  daif0 = read_daif();
  disable_irq();
  cu_save();
  tmr_start();
  errors += ck(V, "GPIO1 ALTFUNC[3:0] selects UART0/UART1 on P1[3:0]", 0xF, cu_altfunc());

  o_dct = rd32(GICD_BASE + GICD_CTLR_OFF);
  o_cct = rd32(GICC_BASE + GICC_CTLR_OFF);
  o_pmr = rd32(GICC_BASE + GICC_PMR_OFF);
  for (i = 0; i < 4; i++) sv_en[i] = gicd_bit(GICD_ISENABLER_OFF, k_spis[i]);
  wr32(GICD_BASE + GICD_CTLR_OFF, o_dct | 1u);
  for (i = 0; i < 4; i++) gicd_set(GICD_ISENABLER_OFF, k_spis[i]);
  wr32(GICC_BASE + GICC_PMR_OFF, 0xFFu);
  wr32(GICC_BASE + GICC_CTLR_OFF, o_cct | 1u);

  (void)tx_overrun_run(0, CLR_INTCLEAR, 1);   // I-cache warm-up of txo_seq
  for (i = 0; i < 2; i++)
    for (m = 0; m < 3; m++) errors += tx_overrun_run(i, m, 0);
  for (i = 0; i < 2; i++)
    for (m = 0; m < 3; m++) errors += rx_overrun_run(i, m);

  // Restore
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

  printf("Total number of cmsdk_uart_overrun errors: %d\n", errors);
  if (errors == 0) { printf("TEST PASSED\n"); TEST_PASS(); }
  else             { printf("TEST FAILED\n"); TEST_FAIL(); }
  while (1) { }
  return 0;
}
