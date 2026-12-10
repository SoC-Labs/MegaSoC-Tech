//==============================================================================
// pl022_irq_handler_tests.c -- MegaSoC PL022 SSP interrupts SPIs 98-102 to a
//                              real CPU IRQ handler, traffic over the pads
//                              (tc_pl022_irq_handler)
//
// Written 2026-11-22 (PL022 8-path close-out) by test-agent from
// verif/spec/megasoc_spec.md 5 (rows 98-102), 5.5.5 (source table, routing,
// naming trap, ROR needs 9 frames, receive timeout, GIC level config, handler
// outline, "enable either 98 or 99-102"), 5.5.8 interrupt_closed_loop row,
// 11 A32(8),(9), the contract pl022_programmers_model.interrupt_handler and
// BENCH.md "PL022 SPI responder and pad checker". Real-handler scaffolding
// from pl011_irq_handler_tests (vect_64.s -> irq_handler() in gic400.c reads
// GICC_IAR, calls the installed handler with the IAR id, writes GICC_EOIR,
// loops until IAR = 1023). No RTL read.
//
// vplan: MEGASOC-PL022-009 (pl022_real_cpu_irq_handler_spis_98_102)
//
// Setup: SPIs 98-102 level-sensitive in GICD_ICFGR6, pending/active cleared;
//   handler installed for every id (unexpected ids are counted). Motorola
//   mode 0 (SPH=0: no SSn-continuity rule, so refill gaps are legal), DSS=8,
//   LBM=0, responder on P1[7], T_SCLK = IRQ_CPS*(1+IRQ_SCR) = 1000 PCLK (one
//   word ~100 us, so the handler latency of an XIP CPU does not overrun RX).
// Phase A: only SPIs 99, 100, 101, 102 enabled. Phase B: only SPI 98.
// Handler: reads SSPMIS first. Phase A services only the source of its IAR id
//   (99 RX, 100 TX, 101 ROR, 102 RT); Phase B (98) services every source in
//   SSPMIS. TX: write the next words of the 24-word buffer while TNF=1; when
//   the buffer is exhausted clear TXIM (and read IMSC back). RX: read SSPDR
//   while RNE=1. RT: read SSPDR until RNE=0, then SSPICR.RTIC=1. ROR:
//   SSPICR.RORIC=1. Returning lets irq_handler() EOI and re-read IAR.
// Main never polls PL022 or GIC status while waiting (only the handler's
//   counters and TIMER1); it writes SSPIMSC / SSPDR to start each step:
//   step 1  IMSC=TX|RX|RT with SSE=1 and the TX FIFO empty: the handler sends
//           24 words, RX/RT receive them.
//   step 2  2 tail words written by main (below the RX level of 4): only the
//           receive timeout can deliver them (RT entry required).
//   step 3  IMSC=0, SSE=0, SSPCR0 rewritten, 8 words primed, IMSC=RORIM,
//           SSE=1, after the 8 frames the 9th word: RX FIFO full -> ROR; the
//           handler clears it with RORIC (RX handling disabled).
// Checks per phase ([MEGASOC-PL022-009]): each step completed in time; the 26
//   received words == the responder sequence (seed, then ~TX(k-1)), which
//   also proves the 24 + 2 TX words appeared on MOSI in order; the handler
//   wrote all 24 buffer words and cleared TXIM (IMSC.TXIM=0 read back); ROR
//   seen and the RX FIFO afterwards holds exactly R1..R8 (R9 lost) then
//   RNE=0; handler entered for each expected id with its source in SSPMIS
//   (A: 99 RX, 100 TX, 101 ROR, 102 RT; B: 98 with TX, RX, RT and ROR);
//   never an id outside the phase's set; after the phase no SPI 98-102
//   pending or active, GICC_IAR = 1023, no CPU abort, PSTATE.I restored.
//   Entries that found no source in SSPMIS (level edge after EOI, 2-cycle
//   irq_sync lag, spec 5.5.5) are recorded, not failed. The RT start point
//   (A32(8)) is the bench's MEGASOC_PL022_IRQ since_last_frame record.
// Markers (printed by main after the phase, using the ids the handler got
//   from GICC_IAR): PL022COV:IRQH:SPI<id>:<TX|RX|RT|ROR>,
//   PL022COV:IRQH_TX_END:TXIM_CLEARED_AT_END, PL022COV:IRQH_RT:RT_31_33_RECORDED.
// Knobs: PL022_SEED (hex), IRQ_CPS (10), IRQ_SCR (99), IRQ_WAIT_CYC
//   (3000000 PCLK per wait), TEST_VERBOSITY=1.
// Expected sim length: boot ~6.5 ms + 2 x ~4.5 ms traffic + ~30 lines
//   (~5 ms), about 21 ms.
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "sys_memory_map.h"
#include "sys_intr_map.h"
#include "gic400.h"
#include "irq.h"
#include "pl022_common.h"

#define V "MEGASOC-PL022-009"

#ifndef PL022_SEED
#define PL022_SEED 0xA5C3u
#endif
#ifndef IRQ_CPS
#define IRQ_CPS 10u
#endif
#ifndef IRQ_SCR
#define IRQ_SCR 99u
#endif
#ifndef IRQ_WAIT_CYC
#define IRQ_WAIT_CYC 3000000u
#endif
#define IRQ_T       P22_T(IRQ_CPS, IRQ_SCR)
#define RUNAWAY     3000
#define MAX_IRQ_ID  512u
#define N_TXH       24u          // words sent by the handler
#define N_TOT       26u          // + 2 tail words sent by main
#define RX_MAX      40u

static const uint32_t k_src_of[5] = { 0u, INT_RX, INT_TX, INT_ROR, INT_RT };   // 98..102
static const char *k_src_nm[4] = { "ROR", "RT", "RX", "TX" };                  // bit 0..3

// ---- handler state -----------------------------------------------------------
static volatile int      g_comb;                 // 1: phase B (SPI 98 services all)
static volatile uint32_t g_allowed;              // bit i: SPI 98+i enabled this phase
static volatile int      g_calls, g_calls_id[5], g_unexpected, g_unexp_id, g_empty;
static volatile uint32_t g_src_seen[5];
static volatile uint32_t g_txbuf[N_TOT];
static volatile unsigned int g_txi, g_rxcnt;
static volatile uint32_t g_rx[RX_MAX];
static volatile int      g_txim_cleared;
static volatile uint32_t g_imsc_after_clear;
static volatile int      g_rt_cnt, g_ror_cnt;
static volatile int      g_abort_count;

void abort_handler(void) { g_abort_count++; }

static void rx_drain(void)
{
  unsigned int g;
  uint32_t v;
  for (g = 0; g < 16u; g++) {
    if (!(p22_rd(P22_SR) & SR_RNE)) break;
    v = p22_rd(P22_DR);
    if (g_rxcnt < RX_MAX) g_rx[g_rxcnt] = v;
    g_rxcnt++;
  }
}

static void tx_service(void)
{
  while (g_txi < N_TXH && (p22_rd(P22_SR) & SR_TNF)) {
    p22_wr(P22_DR, g_txbuf[g_txi]);
    g_txi++;
  }
  if (g_txi >= N_TXH) {
    p22_wr(P22_IMSC, p22_rd(P22_IMSC) & ~INT_TX);   // else the TX line stays HIGH forever
    g_imsc_after_clear = p22_rd(P22_IMSC);
    g_txim_cleared = 1;
  }
}

static void p22_irq(int num, int source)
{
  int idx, i;
  uint32_t mis, svc;
  (void)source;

  g_calls++;
  idx = num - 98;
  if (idx < 0 || idx > 4 || !(g_allowed & (1u << idx))) {
    g_unexpected++;
    g_unexp_id = num;
    gicd_set(GICD_ICENABLER_OFF, (unsigned int)num);   // stop a storm; FAIL later
    return;
  }
  g_calls_id[idx]++;
  mis = p22_rd(P22_MIS) & 0xFu;
  svc = g_comb ? mis : (mis & k_src_of[idx]);
  if (!svc) g_empty++;
  if (svc & INT_TX) { tx_service(); g_src_seen[idx] |= INT_TX; }
  if (svc & INT_RX) { rx_drain(); g_src_seen[idx] |= INT_RX; }
  if (svc & INT_RT) { rx_drain(); p22_wr(P22_ICR, INT_RT); g_src_seen[idx] |= INT_RT; g_rt_cnt++; }
  if (svc & INT_ROR) { p22_wr(P22_ICR, INT_ROR); g_src_seen[idx] |= INT_ROR; g_ror_cnt++; }
  if (g_calls >= RUNAWAY)
    for (i = 98; i <= 102; i++) gicd_set(GICD_ICENABLER_OFF, (unsigned int)i);
}

static void reset_state(uint32_t allowed, int comb)
{
  int i;
  g_allowed = allowed; g_comb = comb;
  g_calls = 0; g_unexpected = 0; g_unexp_id = -1; g_empty = 0;
  for (i = 0; i < 5; i++) { g_calls_id[i] = 0; g_src_seen[i] = 0; }
  g_txi = 0; g_rxcnt = 0; g_txim_cleared = 0; g_imsc_after_clear = 0xFFu;
  g_rt_cnt = 0; g_ror_cnt = 0; g_abort_count = 0;
  for (i = 0; i < (int)RX_MAX; i++) g_rx[i] = 0xDEADu;
}

// Main-side wait on a handler counter (no PL022/GIC reads).
static int wait_cnt(volatile unsigned int *c, unsigned int target, uint32_t max_cyc)
{
  uint32_t t0 = tmr_now(), it = 0;
  while (*c < target) {
    if ((uint32_t)(tmr_now() - t0) > max_cyc || it++ > max_cyc) return 0;
  }
  return 1;
}
static int wait_icnt(volatile int *c, int target, uint32_t max_cyc)
{
  uint32_t t0 = tmr_now(), it = 0;
  while (*c < target) {
    if ((uint32_t)(tmr_now() - t0) > max_cyc || it++ > max_cyc) return 0;
  }
  return 1;
}

static int run_phase(const char *tag, uint32_t allowed, int comb)
{
  uint32_t exp[N_TOT], rtx[9], rexp[9], v, cr0 = P22_CR0V(IRQ_SCR, 0, 0, FRF_MOTO, 8);
  int e = 0, i, k, rt0, mism = 0, ok;
  unsigned int n;
  char w[96];

  printf("[%s] phase %s: SPIs enabled mask 0x%x (bit0=98..bit4=102), T_SCLK=%u PCLK\n", V, tag,
         (unsigned)allowed, (unsigned)IRQ_T);
  disable_irq();
  p22_disable_drain();
  snprintf(w, sizeof(w), "%s: SSPSR quiet before the phase", tag);
  e += ck(V, w, SR_IDLE, p22_quiet_sr());
  p22_wr(P22_IMSC, 0u);
  p22_wr(P22_ICR, INT_RT | INT_ROR);
  for (i = 98; i <= 102; i++) {
    gicd_set(GICD_ICENABLER_OFF, (unsigned int)i);
    gicd_set(GICD_ICPENDR_OFF, (unsigned int)i);
    gicd_set(GICD_ICACTIVER_OFF, (unsigned int)i);
  }
  snprintf(w, sizeof(w), "%s: SPI 98-102 idle before the stimulus", tag);
  e += ck(V, w, 1, (unsigned)p22_pend_wait(0u, 2000u));
  reset_state(allowed, comb);
  for (i = 0; i < (int)N_TOT; i++) g_txbuf[i] = (0x3Bu + 0x45u * (uint32_t)i + (comb ? 0x80u : 0u)) & 0xFFu;
  p22_wr(P22_CR0, cr0);                        // resets the responder chain
  p22_wr(P22_CPSR, IRQ_CPS);
  p22_chain_reset();
  for (i = 0; i < (int)N_TOT; i++) exp[i] = p22_chain_next(g_txbuf[i], 8u);
  for (i = 0; i < 5; i++) if (allowed & (1u << i)) gicd_set(GICD_ISENABLER_OFF, 98u + (unsigned int)i);
  p22_wr(P22_CR1, CR1_SSE);                    // TX FIFO empty: no frame yet
  enable_irq();
  snprintf(w, sizeof(w), "%s: PSTATE.I unmasked", tag);
  e += ck(V, w, 0, (read_daif() >> 7) & 1u);

  // step 1: handler-driven TX (24 words) + RX/RT receive
  p22_wr(P22_IMSC, INT_TX | INT_RX | INT_RT);
  snprintf(w, sizeof(w), "%s: step 1, 24 handler TX words received", tag);
  e += ck(V, w, 1, (unsigned)wait_cnt(&g_rxcnt, N_TXH, IRQ_WAIT_CYC));
  // step 2: 2 tail words below the RX level -> receive timeout only
  rt0 = g_rt_cnt;
  p22_wr(P22_DR, g_txbuf[N_TXH]);
  p22_wr(P22_DR, g_txbuf[N_TXH + 1u]);
  snprintf(w, sizeof(w), "%s: step 2, tail received", tag);
  e += ck(V, w, 1, (unsigned)wait_cnt(&g_rxcnt, N_TOT, IRQ_WAIT_CYC));
  snprintf(w, sizeof(w), "%s: step 2, tail delivered by an RT entry", tag);
  e += ck(V, w, 1, (unsigned)wait_icnt(&g_rt_cnt, rt0 + 1, IRQ_WAIT_CYC));
  // step 3: ROR, RX handling disabled
  p22_wr(P22_IMSC, 0u);
  delay_cyc(40u * IRQ_T);
  p22_wr(P22_CR1, 0u);
  for (i = 0; i < 9; i++) rtx[i] = (0xC1u + 0x1Du * (uint32_t)i) & 0xFFu;
  p22_wr(P22_CR0, cr0);
  p22_chain_reset();
  for (i = 0; i < 9; i++) rexp[i] = p22_chain_next(rtx[i], 8u);   // R1..R9
  for (i = 0; i < 8; i++) p22_wr(P22_DR, rtx[i]);
  p22_wr(P22_ICR, INT_RT | INT_ROR);
  p22_wr(P22_IMSC, INT_ROR);
  p22_wr(P22_CR1, CR1_SSE);
  delay_cyc(8u * 14u * IRQ_T + 20000u);        // the 8 primed frames
  p22_wr(P22_DR, rtx[8]);                      // 9th frame -> overrun
  snprintf(w, sizeof(w), "%s: step 3, ROR handled", tag);
  e += ck(V, w, 1, (unsigned)wait_icnt(&g_ror_cnt, 1, IRQ_WAIT_CYC));
  delay_cyc(4u * IRQ_T);
  disable_irq();

  // ---- data ----
  snprintf(w, sizeof(w), "%s: received word count", tag);
  e += ck(V, w, N_TOT, g_rxcnt);
  snprintf(w, sizeof(w), "%s: handler wrote all 24 TX buffer words", tag);
  e += ck(V, w, N_TXH, g_txi);
  for (n = 0; n < N_TOT && n < g_rxcnt && n < RX_MAX; n++) {
    if ((g_rx[n] & 0xFFu) != exp[n]) {
      if (mism++ < 4) printf("[%s] %s: RX word %u expected 0x%02x got 0x%02x\n", V, tag, n,
                             (unsigned)exp[n], (unsigned)g_rx[n]);
    }
    if (g_rx[n] >> 16) mism++;
  }
  snprintf(w, sizeof(w), "%s: RX words == responder sequence (proves MOSI order)", tag);
  e += ck(V, w, 0, (unsigned)mism);
  snprintf(w, sizeof(w), "%s: handler cleared TXIM at the end of the data", tag);
  e += ck(V, w, 1, (unsigned)g_txim_cleared);
  snprintf(w, sizeof(w), "%s: SSPIMSC.TXIM read back 0 after the handler clear", tag);
  e += ck(V, w, 0, g_imsc_after_clear & INT_TX);
  // ROR sub-step: RX FIFO holds R1..R8
  k = 0;
  p22_wr(P22_CR1, 0u);
  snprintf(w, sizeof(w), "%s: ROR: RX FIFO full (RFF=1)", tag);
  k += ck(V, w, SR_RFF, p22_rd(P22_SR) & SR_RFF);
  for (i = 0; i < 8; i++) {
    if (!(p22_rd(P22_SR) & SR_RNE)) { snprintf(w, sizeof(w), "%s: ROR: R%d present", tag, i + 1); k += ck(V, w, 1, 0); break; }
    v = p22_rd(P22_DR);
    snprintf(w, sizeof(w), "%s: ROR: RX word %d == R%d", tag, i, i + 1);
    k += ck(V, w, rexp[i], v & 0xFFFFu);
  }
  snprintf(w, sizeof(w), "%s: ROR: RNE=0 after 8 reads (R9 lost)", tag);
  k += ck(V, w, 0, p22_rd(P22_SR) & SR_RNE);
  e += k;

  // ---- handler accounting ----
  printf("[%s] %s: entries %d (98:%d 99:%d 100:%d 101:%d 102:%d) empty %d\n", V, tag, g_calls,
         g_calls_id[0], g_calls_id[1], g_calls_id[2], g_calls_id[3], g_calls_id[4], g_empty);
  printf("PL022REC:IRQH_EMPTY_ENTRIES:%s:%d\n", tag, g_empty);
  snprintf(w, sizeof(w), "%s: no IRQ id outside the enabled set (last %d)", tag, g_unexp_id);
  e += ck(V, w, 0, (unsigned)g_unexpected);
  for (i = 0; i < 5; i++) {
    if (!(allowed & (1u << i))) {
      snprintf(w, sizeof(w), "%s: no entry for disabled SPI %d", tag, 98 + i);
      e += ck(V, w, 0, (unsigned)g_calls_id[i]);
      continue;
    }
    if (comb) {
      for (k = 0; k < 4; k++) {
        snprintf(w, sizeof(w), "%s: SPI 98 entry saw %s in SSPMIS", tag, k_src_nm[k]);
        e += ck(V, w, 1u << k, g_src_seen[0] & (1u << k));
      }
    } else {
      snprintf(w, sizeof(w), "%s: SPI %d entry saw its source %s in SSPMIS", tag, 98 + i,
               k_src_of[i] == INT_RX ? "RX" : k_src_of[i] == INT_TX ? "TX" : k_src_of[i] == INT_ROR ? "ROR" : "RT");
      e += ck(V, w, k_src_of[i], g_src_seen[i] & k_src_of[i]);
    }
  }

  // ---- state after return ----
  p22_wr(P22_IMSC, 0u);
  p22_wr(P22_ICR, INT_RT | INT_ROR);
  ok = p22_pend_wait(0u, 2000u);
  snprintf(w, sizeof(w), "%s: SPI 98-102 not pending after the last EOI", tag);
  e += ck(V, w, 0, p22_gic_pend());
  snprintf(w, sizeof(w), "%s: SPI 98-102 not active after the last EOI", tag);
  e += ck(V, w, 0, p22_gic_active());
  v = rd32(GICC_BASE + GICC_IAR_OFF) & IAR_ID_MASK;
  if (v != SPURIOUS_ID) wr32(GICC_BASE + GICC_EOIR_OFF, v);
  snprintf(w, sizeof(w), "%s: GICC_IAR spurious (1023) after the phase", tag);
  e += ck(V, w, SPURIOUS_ID, v);
  snprintf(w, sizeof(w), "%s: no CPU abort", tag);
  e += ck(V, w, 0, (unsigned)g_abort_count);
  (void)ok;
  for (i = 98; i <= 102; i++) gicd_set(GICD_ICENABLER_OFF, (unsigned int)i);
  p22_disable_drain();

  // ---- markers (ids from GICC_IAR via the handler) ----
  for (i = 0; i < 5; i++) {
    if (!(allowed & (1u << i)) || g_calls_id[i] == 0) continue;
    for (k = 0; k < 4; k++)
      if (g_src_seen[i] & (1u << k)) printf("PL022COV:IRQH:SPI%d:%s\n", 98 + i, k_src_nm[k]);
  }
  if (!comb && g_txim_cleared && (g_imsc_after_clear & INT_TX) == 0u)
    printf("PL022COV:IRQH_TX_END:TXIM_CLEARED_AT_END\n");
  if (g_rt_cnt > rt0) printf("PL022COV:IRQH_RT:RT_31_33_RECORDED\n");
  printf("[%s] phase %s: %d errors\n", V, tag, e);
  return e;
}

int main(void)
{
  int errors = 0;
  unsigned int i;
  uint64_t daif0;
  uint32_t o_dct, o_cct, o_pmr;

  UartStdOutInit();
  printf("MegaSoC PL022 pad traffic -> GIC -> CPU IRQ handler test (tc_pl022_irq_handler)\n");
  printf("vplan: %s\n", V);
  daif0 = read_daif();
  disable_irq();
  tmr_start();
  g_p22_seed = PL022_SEED & 0xFFFFu;

  errors += ck(V, "SPI_COMB_INTR == 98", 98, SPI_COMB_INTR);
  errors += ck(V, "SPI_RX_INTR == 99", 99, SPI_RX_INTR);
  errors += ck(V, "SPI_TX_INTR == 100", 100, SPI_TX_INTR);
  errors += ck(V, "SPI_RX_OVERR_INTR == 101", 101, SPI_RX_OVERR_INTR);
  errors += ck(V, "SPI_TX_TO_INTR (receive timeout) == 102", 102, SPI_TX_TO_INTR);
  errors += ck(V, "GPIO1 ALTFUNC[7:4] selects the PL022 on P1[7:4]", 0xF, p22_altfunc_7_4());

  o_dct = rd32(GICD_BASE + GICD_CTLR_OFF);
  o_cct = rd32(GICC_BASE + GICC_CTLR_OFF);
  o_pmr = rd32(GICC_BASE + GICC_PMR_OFF);
  p22_gic_level_cfg();
  errors += ck(V, "GICD_ICFGR6: SPIs 98-102 level-sensitive", 0, rd32(P22_ICFGR_ADDR) & P22_ICFGR_EDGE_BITS);
  for (i = 0; i < MAX_IRQ_ID; i++) gic_install_handler(i, &p22_irq);
  wr32(GICD_BASE + GICD_CTLR_OFF, o_dct | 1u);
  wr32(GICC_BASE + GICC_CTLR_OFF, o_cct | 1u);
  wr32(GICC_BASE + GICC_PMR_OFF, 0xFFu);

  p22_disable_drain();
  printf("PL022RESP:ON:%X\n", (unsigned)g_p22_seed);         // SSE=0 here
  printf("[%s] responder on, seed 0x%x\n", V, (unsigned)g_p22_seed);

  errors += run_phase("A", 0x1Eu, 0);    // SPIs 99..102
  errors += run_phase("B", 0x01u, 1);    // SPI 98 only

  // Restore
  disable_irq();
  p22_disable_drain();
  p22_wr(P22_IMSC, 0u);
  p22_wr(P22_ICR, INT_RT | INT_ROR);
  p22_wr(P22_CR0, 0u);
  p22_wr(P22_CPSR, 0u);
  p22_gic_level_restore();
  for (i = 0; i < MAX_IRQ_ID; i++) gic_install_handler(i, 0);
  wr32(GICC_BASE + GICC_PMR_OFF, o_pmr);
  wr32(GICC_BASE + GICC_CTLR_OFF, o_cct);
  wr32(GICD_BASE + GICD_CTLR_OFF, o_dct);
  printf("PL022RESP:OFF\n");
  tmr_restore();
  if (((daif0 >> 7) & 1u) == 0u) enable_irq();
  errors += ck(V, "DAIF restored", daif0, read_daif());

  printf("Total number of pl022_irq_handler errors: %d\n", errors);
  if (errors == 0) { printf("TEST PASSED\n"); TEST_PASS(); }
  else             { printf("TEST FAILED\n"); TEST_FAIL(); }
  while (1) { }
  return 0;
}
