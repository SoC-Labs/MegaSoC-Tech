//==============================================================================
// cmsdk_uart_irq_handler_tests.c -- MegaSoC CMSDK APB UART0/UART1 interrupts
//                                   to a real CPU IRQ handler, all five
//                                   sources per UART (tc_cmsdk_uart_irq_handler)
//
// Written 2026-11-22 (CMSDK UART close-out, Phase 4) by test-agent from
// verif/spec/megasoc_spec.md 5 (rows 86-95), 5.12.1 (T2/T4/T5/T13, H1 verdict),
// 5.12.2 (C1/C3/C6), 5.12.3 (interrupt facts, interrupt_closed_loop and error
// rows), 11 A31 (2)(3) and the contract uart_cmsdk_programmers_model
// (instances[].gic_spi_map, interrupts, uart_cmsdk_tx_interrupt_w1c,
// uart_cmsdk_tx_overrun, uart_cmsdk_rx_overrun). No RTL read. Handler set-up
// reused from pl011_irq_handler_tests / gpio_irq_handler_tests: the handler is
// registered with gic_install_handler() for every id and is reached only
// through the vector table (vect_64.s -> gic400.c irq_handler(), which reads
// GICC_IAR, calls the handler with the IAR id, writes GICC_EOIR).
//
// vplan: MEGASOC-CUART-010 (cmsdk_uart_irq_real_handler_all_sources)
//        MEGASOC-ERR-003   (uart_rx_overrun_injection: RX overrun SPI 89/94
//                           taken at the CPU, cleared by INTCLEAR on UART0 and
//                           by STATE on UART1)
//        MEGASOC-IRQ-006   (cited: SPIs 86-95, incl. TX overrun 88/93 by the
//                           3-write stimulus; at handler entry no other UART
//                           SPI is pending except the combined one and, in the
//                           combined phase, the cause)
//
// One phase per source and UART (UART0 then UART1), only that SPI enabled at
// the GIC and only the matching CTRL enable set; PSTATE.I unmasked during
// the phase; main waits on the handler's entry count and TIMER1 only:
//   TX   CTRL=0x05, send one byte                       -> SPI 86 / 91
//   RX   CTRL=0x0B, partner sends one byte              -> SPI 87 / 92
//   TXO  CTRL=0x11, BAUDDIV=0x1000, 3 writes, the 3rd
//        while STATE.TXFULL=1                           -> SPI 88 / 93
//   RXO  CTRL=0x23, partner sends 2 bytes, no DATA read -> SPI 89 / 94
//   COMB CTRL=0x0B (RX_INTEN), SPI 90 / 95 enabled alone -> SPI 90 / 95
// The partner has CTRL=0x01 (TX_EN only). BAUDDIV=16 except TXO.
// Handler: IAR id must be the expected SPI; INTSTATUS must have the expected
//   bit; clear: TX INTCLEAR[0]; RX read DATA (checked) then INTCLEAR[1]; TXO /
//   RXO INTCLEAR[2]/[3] on UART0 and STATE[2]/[3] on UART1 (both single-W1C
//   routes, C3), RXO also reads DATA (recorded); COMB W1C of the bits it finds
//   (DATA read first if RX). After the phase: exactly one entry, no
//   unexpected id, INTSTATUS = 0, STATE[3:2] = 0, the SPI neither pending nor
//   active, GICC_IAR spurious. Recorded only (A31(3), A31(2)): own SPI pending
//   right after IAR and after the clear (level vs pulse), COMB cause bits,
//   combined SPI pending with the RX overrun, the byte DATA held after RXO.
//
// Markers: CUARTCOV:IRQH:SPI86..SPI95:<Ux> (from the handler, IAR value),
//   CUARTCOV:IRQH:TXO_BY_INTCLEAR|TXO_BY_STATE|RXO_BY_INTCLEAR|RXO_BY_STATE:<Ux>,
//   CUARTCOV:OVR_HANDLER:U0_SPI89_TAKEN:U0|U1_SPI94_TAKEN:U1|CLEARED_BY_INTCLEAR:U0|
//   CLEARED_BY_STATE:U1; CUARTREC:HANDLER_LINE_LEVEL / COMB_CAUSE /
//   COMB_SPI_WITH_RXO / RXO_DATA_BYTE.
// No GICD_IPRIORITYR / IGROUPR access (reset defaults, as gpio_irq_handler_tests).
// Knobs: TEST_VERBOSITY=1. Expected sim length: boot + ~5 ms (TXO phases
//   ~1.3 ms each, the others ~0.1 ms).
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "sys_memory_map.h"
#include "sys_intr_map.h"
#include "gic400.h"
#include "irq.h"
#include "cuart_common.h"

#define V     "MEGASOC-CUART-010"
#define V_ERR "MEGASOC-ERR-003"
#define V_IRQ "MEGASOC-IRQ-006"

#define MAX_IRQ_ID    512u
#define RUNAWAY_LIMIT 20
#define BD_FAST       16u
#define BD_TXO        0x1000u

enum { PH_TX = 0, PH_RX, PH_TXO, PH_RXO, PH_COMB, PH_N };
static const char *k_ph[PH_N] = { "TX", "RX", "TXO", "RXO", "COMB" };
static const uint32_t k_ctrl[PH_N] = { 0x05u, 0x0Bu, 0x11u, 0x23u, 0x0Bu };
static const uint32_t k_bit[PH_N]  = { IS_TX, IS_RX, IS_TXO, IS_RXO, IS_RX };

// ------------------------------------------------------------ handler state
static volatile int      g_inst, g_phase;
static volatile unsigned g_expect_id;
static volatile int      g_calls, g_unexpected, g_unexp_id;
static volatile uint32_t g_pend_entry, g_own_after_iar, g_is_entry, g_st_entry;
static volatile uint32_t g_data, g_is_after, g_st_after, g_own_after_clr;
static volatile int      g_abort_count;

void abort_handler(void) { g_abort_count++; }

static void cuart_irq(int num, int source)
{
  int i = g_inst, ph = g_phase;
  uint32_t pend, is, st, d = 0x100u;
  (void)source;

  g_calls++;
  if ((unsigned)num != g_expect_id) {
    g_unexpected++;
    g_unexp_id = num;
    gicd_set(GICD_ICENABLER_OFF, (unsigned)num);
    return;
  }
  pend = gic_uart_pend();
  is = cu_rd(i, CU_INT);
  st = cu_rd(i, CU_STATE);
  switch (ph) {
  case PH_TX:  cu_wr(i, CU_INT, IS_TX); break;
  case PH_RX:  d = cu_rd(i, CU_DATA) & 0xFFu; cu_wr(i, CU_INT, IS_RX); break;
  case PH_TXO: if (i == 0) cu_wr(i, CU_INT, IS_TXO); else cu_wr(i, CU_STATE, ST_TXO); break;
  case PH_RXO: d = cu_rd(i, CU_DATA) & 0xFFu;
               if (i == 0) cu_wr(i, CU_INT, IS_RXO); else cu_wr(i, CU_STATE, ST_RXO);
               break;
  default:     if (is & IS_RX) d = cu_rd(i, CU_DATA) & 0xFFu;
               cu_wr(i, CU_INT, is & IS_MASK);
               break;
  }
  if (g_calls == 1) {
    g_pend_entry = pend;
    g_own_after_iar = (pend >> (g_expect_id % 32u)) & 1u;
    g_is_entry = is;
    g_st_entry = st;
    g_data = d;
    g_is_after = cu_rd(i, CU_INT);
    g_st_after = cu_rd(i, CU_STATE);
    g_own_after_clr = gicd_bit(GICD_ISPENDR_OFF, g_expect_id);
    if (is & k_bit[ph]) printf("CUARTCOV:IRQH:SPI%u:%s\n", (unsigned)num, CU_NAME(i));
  }
  if (g_calls >= RUNAWAY_LIMIT) gicd_set(GICD_ICENABLER_OFF, (unsigned)num);
}

static void reset_state(int i, int ph, unsigned id)
{
  g_inst = i; g_phase = ph; g_expect_id = id;
  g_calls = 0; g_unexpected = 0; g_unexp_id = -1;
  g_pend_entry = 0; g_own_after_iar = 0; g_is_entry = 0; g_st_entry = 0;
  g_data = 0x100u; g_is_after = 0xFFu; g_st_after = 0xFFu; g_own_after_clr = 0xFFu;
  g_abort_count = 0;
}

static void gic_uart_clear_all(void)
{
  unsigned id;
  for (id = 86u; id <= 95u; id++) {
    gicd_set(GICD_ICENABLER_OFF, id);
    gicd_set(GICD_ICPENDR_OFF, id);
    gicd_set(GICD_ICACTIVER_OFF, id);
  }
}

static int wait_calls(int n, uint32_t max_cyc)
{
  uint32_t t0 = tmr_now(), it = 0;
  while (g_calls < n) {
    if ((uint32_t)(tmr_now() - t0) > max_cyc || it++ > max_cyc) return 0;
  }
  return 1;
}

static int run_phase(int i, int ph)
{
  int e = 0, e_core, p = CU_PARTNER(i);
  unsigned id = (ph == PH_TX) ? CU_SPI_TX(i) : (ph == PH_RX) ? CU_SPI_RX(i) :
                (ph == PH_TXO) ? CU_SPI_TXO(i) : (ph == PH_RXO) ? CU_SPI_RXO(i) : CU_SPI_COMB(i);
  unsigned cause_id = (ph == PH_COMB) ? CU_SPI_RX(i) : id;
  uint32_t bd = (ph == PH_TXO) ? BD_TXO : BD_FAST;
  uint32_t allowed = (1u << (id % 32u)) | (1u << (CU_SPI_COMB(i) % 32u)) | (1u << (cause_id % 32u));
  uint32_t sent = 0x100u, s2 = 0, iar, entered;
  char w[96];

  disable_irq();
  cu_prep(bd);
  if (i == 0) cu_enable(k_ctrl[ph], CT_TXEN);
  else        cu_enable(CT_TXEN, k_ctrl[ph]);
  cu_wr(0, CU_INT, IS_MASK);
  cu_wr(1, CU_INT, IS_MASK);
  gic_uart_clear_all();
  delay_cyc(200u);
  snprintf(w, sizeof(w), "%s: UART SPIs 86-95 idle before stimulus", k_ph[ph]);
  e += cki(V, i, w, 0, gic_uart_pend());
  reset_state(i, ph, id);
  gicd_set(GICD_ISENABLER_OFF, id);
  enable_irq();
  snprintf(w, sizeof(w), "%s: PSTATE.I unmasked", k_ph[ph]);
  e += cki(V, i, w, 0, (read_daif() >> 7) & 1u);

  // ---- stimulus ----
  switch (ph) {
  case PH_TX:
    cu_wr(i, CU_DATA, 0x6Du);
    break;
  case PH_RX:
  case PH_COMB:
    sent = (ph == PH_RX) ? 0x2Bu : 0xD4u;
    cu_wr(p, CU_DATA, sent);
    break;
  case PH_TXO: {
    uint32_t t0;
    cu_wr(i, CU_DATA, 0x11u);
    t0 = tmr_now();
    while ((cu_rd(i, CU_STATE) & ST_TXFULL) && (uint32_t)(tmr_now() - t0) < 2u * BD_TXO) { }
    cu_wr(i, CU_DATA, 0x22u);
    s2 = cu_rd(i, CU_STATE);
    if (s2 & ST_TXFULL) cu_wr(i, CU_DATA, 0x33u);
    break; }
  default: {   // PH_RXO: partner sends 2 bytes back to back, receiver DATA not read
    uint32_t t0;
    cu_wr(p, CU_DATA, 0x5Au);
    t0 = tmr_now();
    while ((cu_rd(p, CU_STATE) & ST_TXFULL) && (uint32_t)(tmr_now() - t0) < 2u * FRAME_CYC(BD_FAST)) { }
    cu_wr(p, CU_DATA, 0xA6u);
    break; }
  }
  entered = (uint32_t)wait_calls(1, (ph == PH_TXO ? 3u : 80u) * FRAME_CYC(bd) + 50000u);
  // Late or repeated entries show up here; TXO also lets both frames finish.
  delay_cyc((ph == PH_TXO ? 3u : 8u) * FRAME_CYC(bd) + QUIET_CYC(bd) + 20000u);
  disable_irq();

  // ---- checks ----
  printf("[%s] %s %s SPI %u: calls=%d is=0x%x st=0x%x pend=0x%x after is=0x%x st=0x%x d=0x%x\n",
         V, CU_NAME(i), k_ph[ph], id, g_calls, (unsigned)g_is_entry, (unsigned)g_st_entry,
         (unsigned)g_pend_entry, (unsigned)g_is_after, (unsigned)g_st_after, (unsigned)g_data);
  if (ph == PH_TXO) {
    snprintf(w, sizeof(w), "TXO: STATE.TXFULL=1 before the 3rd write");
    e += cki(V, i, w, ST_TXFULL, s2 & ST_TXFULL);
  }
  e_core = 0;
  snprintf(w, sizeof(w), "%s: handler entered via vector (SPI %u)", k_ph[ph], id);
  e_core += cki(V, i, w, 1, entered);
  snprintf(w, sizeof(w), "%s: no unexpected IRQ id (last %d)", k_ph[ph], g_unexp_id);
  e_core += cki(V, i, w, 0, (unsigned)g_unexpected);
  snprintf(w, sizeof(w), "%s: handler entries for one event", k_ph[ph]);
  e_core += cki(V, i, w, 1, (unsigned)g_calls);
  snprintf(w, sizeof(w), "%s: INTSTATUS bit seen at handler entry", k_ph[ph]);
  e_core += cki(V, i, w, k_bit[ph], g_is_entry & k_bit[ph]);
  if (ph == PH_RX || ph == PH_COMB) {
    snprintf(w, sizeof(w), "%s: handler DATA read = byte sent by partner", k_ph[ph]);
    e_core += cki(V, i, w, sent, g_data);
  }
  snprintf(w, sizeof(w), "%s: INTSTATUS source bit 0 after handler clear", k_ph[ph]);
  e_core += cki(V, i, w, 0, g_is_after & k_bit[ph]);
  snprintf(w, sizeof(w), "%s: INTSTATUS = 0 after return", k_ph[ph]);
  e_core += cki(V, i, w, 0, cu_rd(i, CU_INT) & IS_MASK);
  snprintf(w, sizeof(w), "%s: STATE[3:2] = 0 after return", k_ph[ph]);
  e_core += cki(V, i, w, 0, cu_rd(i, CU_STATE) & (ST_TXO | ST_RXO));
  snprintf(w, sizeof(w), "%s: SPI %u not pending after return", k_ph[ph], id);
  e_core += cki(V, i, w, 0, gicd_bit(GICD_ISPENDR_OFF, id));
  snprintf(w, sizeof(w), "%s: SPI %u not active after return", k_ph[ph], id);
  e_core += cki(V, i, w, 0, gicd_bit(GICD_ISACTIVER_OFF, id));
  iar = rd32(GICC_BASE + GICC_IAR_OFF) & IAR_ID_MASK;
  if (iar != SPURIOUS_ID) wr32(GICC_BASE + GICC_EOIR_OFF, iar);
  snprintf(w, sizeof(w), "%s: GICC_IAR spurious after return", k_ph[ph]);
  e_core += cki(V, i, w, SPURIOUS_ID, iar);
  snprintf(w, sizeof(w), "%s: no CPU abort", k_ph[ph]);
  e_core += cki(V, i, w, 0, (unsigned)g_abort_count);
  e += e_core;
  // IRQ-006: no other UART SPI pending at handler entry
  snprintf(w, sizeof(w), "%s SPI %u: other UART SPIs pending at handler entry", k_ph[ph], id);
  e += cki(V_IRQ, i, w, 0, g_pend_entry & ~allowed);

  printf("CUARTREC:HANDLER_LINE_LEVEL:%s:SPI%u:%u:%u\n", CU_NAME(i), id,
         (unsigned)g_own_after_iar, (unsigned)g_own_after_clr);
  if (ph == PH_COMB)
    printf("CUARTREC:COMB_CAUSE:%s:0x%x\n", CU_NAME(i), (unsigned)g_is_entry);
  if (ph == PH_RXO) {
    printf("CUARTREC:COMB_SPI_WITH_RXO:%s:%u\n", CU_NAME(i),
           (unsigned)((g_pend_entry >> (CU_SPI_COMB(i) % 32u)) & 1u));
    printf("CUARTREC:RXO_DATA_BYTE:%s:0x%02x\n", CU_NAME(i), (unsigned)g_data);
  }
  if (e_core == 0 && ph == PH_TXO)
    printf("CUARTCOV:IRQH:%s:%s\n", i == 0 ? "TXO_BY_INTCLEAR" : "TXO_BY_STATE", CU_NAME(i));
  if (e_core == 0 && ph == PH_RXO) {
    printf("CUARTCOV:IRQH:%s:%s\n", i == 0 ? "RXO_BY_INTCLEAR" : "RXO_BY_STATE", CU_NAME(i));
    printf("CUARTCOV:OVR_HANDLER:%s:%s\n", i == 0 ? "U0_SPI89_TAKEN" : "U1_SPI94_TAKEN", CU_NAME(i));
    printf("CUARTCOV:OVR_HANDLER:%s:%s\n", i == 0 ? "CLEARED_BY_INTCLEAR" : "CLEARED_BY_STATE",
           CU_NAME(i));
  }
  if (ph == PH_RXO && e_core) {
    printf("[%s] %s RX overrun SPI %u handler loop failed (see CUART-010 lines above)\n",
           V_ERR, CU_NAME(i), id);
    e++;
  }

  // ---- cleanup ----
  gic_uart_clear_all();
  cu_quiesce(0);
  cu_quiesce(1);
  return e;
}

int main(void)
{
  int errors = 0, i, ph;
  unsigned id;
  uint64_t daif0;
  uint32_t o_dct, o_cct, o_pmr, sv_en = 0;

  UartStdOutInit();
  printf("MegaSoC CMSDK UART IRQ handler test, vplan %s %s %s\n",
         V, V_ERR, V_IRQ);
  daif0 = read_daif();
  disable_irq();
  cu_save();
  tmr_start();
  errors += ck(V, "GPIO1 ALTFUNC[3:0] selects UART0/UART1 on P1[3:0]", 0xF, cu_altfunc());
  errors += ck(V, "UART0 TX/RX/TXO/RXO/COMB SPI ids", 0x5A59585756ull,
               ((unsigned long long)UART0_COMB_INTR << 32) | ((unsigned long long)UART0_RX_OVR_INTR << 24) |
               ((unsigned long long)UART0_TX_OVR_INTR << 16) | (UART0_RX_INTR << 8) | UART0_TX_INTR);
  errors += ck(V, "UART1 TX/RX/TXO/RXO/COMB SPI ids", 0x5F5E5D5C5Bull,
               ((unsigned long long)UART1_COMB_INTR << 32) | ((unsigned long long)UART1_RX_OVR_INTR << 24) |
               ((unsigned long long)UART1_TX_OVR_INTR << 16) | (UART1_RX_INTR << 8) | UART1_TX_INTR);

  o_dct = rd32(GICD_BASE + GICD_CTLR_OFF);
  o_cct = rd32(GICC_BASE + GICC_CTLR_OFF);
  o_pmr = rd32(GICC_BASE + GICC_PMR_OFF);
  for (id = 86u; id <= 95u; id++) sv_en |= gicd_bit(GICD_ISENABLER_OFF, id) << (id - 86u);
  for (id = 0; id < MAX_IRQ_ID; id++) gic_install_handler(id, &cuart_irq);
  wr32(GICD_BASE + GICD_CTLR_OFF, o_dct | 1u);
  wr32(GICC_BASE + GICC_CTLR_OFF, o_cct | 1u);
  wr32(GICC_BASE + GICC_PMR_OFF, 0xFFu);

  for (i = 0; i < 2; i++)
    for (ph = 0; ph < PH_N; ph++) errors += run_phase(i, ph);

  // Restore
  disable_irq();
  cu_restore();
  gic_uart_clear_all();
  for (id = 86u; id <= 95u; id++)
    if (sv_en & (1u << (id - 86u))) gicd_set(GICD_ISENABLER_OFF, id);
  for (id = 0; id < MAX_IRQ_ID; id++) gic_install_handler(id, 0);
  wr32(GICC_BASE + GICC_PMR_OFF, o_pmr);
  wr32(GICC_BASE + GICC_CTLR_OFF, o_cct);
  wr32(GICD_BASE + GICD_CTLR_OFF, o_dct);
  tmr_restore();
  if (((daif0 >> 7) & 1u) == 0u) enable_irq();
  errors += ck(V, "DAIF restored", daif0, read_daif());

  printf("Total number of cmsdk_uart_irq_handler errors: %d\n", errors);
  if (errors == 0) { printf("TEST PASSED\n"); TEST_PASS(); }
  else             { printf("TEST FAILED\n"); TEST_FAIL(); }
  while (1) { }
  return 0;
}
