//==============================================================================
// usrt_irq_tests.c -- MegaSoC USRT1 interrupts: every cause routed to its SPI
//                     (polled, INTCLEAR) and taken by a real IRQ handler, batch A
//
// Written 2026-11-25 by test-agent from verif/spec/megasoc_spec.md 5.15.2
// (STATE/CTRL/INTSTATUS rows), 5.15.3 D3-D5, 5.15.5 (SPI map, handler
// property), 5.15.9 interrupt_closed_loop row, 11 A36/A37/A38, the contract
// usrt_programmers_model (instances[].gic_spi_map) and BENCH.md "USRT bench
// support". USRT and GIC-400 are black boxes; only USRT registers and GICD/GICC
// registers are used. No RTL read. Handler set-up reused from
// cmsdk_uart_irq_handler_tests (gic_install_handler for every id; reached only
// through vect_64.s -> gic400.c irq_handler(), which reads GICC_IAR, calls the
// handler with the IAR id and writes GICC_EOIR).
//
// Plusargs (manifest run line):
//   +USRT1_RX_FILE=$SOCLABS_MEGASOC_TECH_DIR/software/src/usrt_irq_tests/usrt1_irq_rx.hex
//   +USRT1_RX_TRIGGER=A5 +USRT1_RX_BURST=1
//   +EXTIO_CH1_STALL_TRIGGER=C3 +EXTIO_CH1_STALL_CYCLES=20000 +EXTIO_CH1_LOG
//
// Part A, polled (PSTATE.I masked), MEGASOC-IRQ-005 remaining USRT1 causes
// (+ TX again for completeness). Per cause, only that CTRL enable set, the
// cause SPI and COMB SPI 85 enabled at the GICD:
//   TX  CTRL=0x05, one byte                         -> SPI 81 + 85
//   RX  CTRL=0x0B, one sync -> one RX byte [82]     -> SPI 82 + 85 (DATA read, then INTCLEAR[1])
//   TXO CTRL=0x11, 0xC3 stall + writes until a write
//       with TXFULL=1                               -> SPI 83 + 85
//   RXO CTRL=0x23, 2 syncs, no DATA read [84 48]    -> SPI 84 + 85
//   Asserted: SPIs 81-85 idle before, INTSTATUS bit set, cause SPI and COMB
//   pending, INTSTATUS bit cleared by INTCLEAR alone, cause SPI de-pends, COMB
//   de-pends when INTSTATUS is 0. RX byte value checked.
//   RECORDED: STATE overrun bit after INTCLEAR (coupling), SPI still pending
//   20 us after the cause (level indicator), COMB with residual status (A38).
// Part B, real handler, MEGASOC-USRT-011 (USRT1 half): one SPI enabled, only
//   the matching CTRL enable set, PSTATE.I unmasked; main waits on the
//   handler's entry count and TIMER1 only:
//   TX 0x05 -> 81; RX 0x0B [92] -> 82; TXO 0x11 -> 83; RXO 0x23 [94 49] -> 84;
//   COMB 0x0B [95], SPI 85 enabled alone -> 85.
//   Handler: IAR id = expected SPI, INTSTATUS has the bit; service: TX W1C;
//   RX read DATA (checked) + W1C; TXO W1C STATE[2] then INTCLEAR[2]; RXO read
//   DATA (recorded), W1C STATE[3] then INTCLEAR[3]; COMB read DATA if RX, W1C
//   what it found. Asserted after return: exactly one entry, no unexpected id,
//   source bit cleared, INTSTATUS bits of ENABLED sources = 0, STATE[3:2] = 0,
//   SPI neither pending nor active, GICC_IAR spurious, no CPU abort.
//   INTSTATUS bits of disabled sources are RECORDED (A38: whether status sets
//   with its enable at 0; the sync bytes on TX set the TX cause).
// TXO / RXO not reachable (A36 no overrun on a write while TXFULL=1; A37 RX
//   backpressure) -> RESULT=NA with a USRT_REC finding, not a failure.
// MEGASOC-USRT-012 (RECORD only): per signal, own SPI pending right after IAR
//   and after the clear (level vs pulse), COMB pending at entry with each
//   cause (UARTINT = OR), polled pending 20 us after the cause.
// USRT0 halves of IRQ-005 / USRT-011 / USRT-012 are batch B (USRT0 is the
// console and is not reconfigured in batch A; USRT0 RX needs A40).
//
// Knobs: none. Expected sim length: boot + ~1.5 ms (2 stalls of 80 us).
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "sys_memory_map.h"
#include "sys_intr_map.h"
#include "gic400.h"
#include "irq.h"
#include "usrt_common.h"

#define VI  "MEGASOC-IRQ-005"
#define V11 "MEGASOC-USRT-011"
#define V12 "MEGASOC-USRT-012"

#define MAX_IRQ_ID    512u
#define RUNAWAY_LIMIT 20
#define DRAIN_SETTLE  50000u

enum { PH_TX = 0, PH_RX, PH_TXO, PH_RXO, PH_COMB, PH_N };
static const char *k_ph[PH_N]  = { "TX", "RX", "TXO", "RXO", "COMB" };
static const char *k_sig[PH_N] = { "txint", "rxint", "txovrint", "rxovrint", "uartint" };
static const uint32_t k_ctrl[PH_N] = {
  CT_TXEN | CT_TXIE,                  // 0x05
  CT_TXEN | CT_RXEN | CT_RXIE,        // 0x0B
  CT_TXEN | CT_TXOIE,                 // 0x11
  CT_TXEN | CT_RXEN | CT_RXOIE,       // 0x23
  CT_TXEN | CT_RXEN | CT_RXIE };      // 0x0B, SPI 85 alone
static const uint32_t k_bit[PH_N] = { IS_TX, IS_RX, IS_TXO, IS_RXO, IS_RX };

// RX file (usrt1_irq_rx.hex), consumed one byte per 0xA5 sync in phase order.
#define N_RX 7
static const uint8_t k_rx[N_RX] = { 0x82, 0x84, 0x48, 0x92, 0x94, 0x49, 0x95 };
static int g_rx_idx, g_tx_dead, g_rx_dead;

static inline uint32_t rx_exp(int k) { return (k < N_RX) ? k_rx[k] : 0x100u; }
static inline unsigned spi_of(int ph) { return (ph == PH_COMB) ? 85u : 81u + (unsigned)ph; }
static inline uint32_t en_bits(uint32_t ctrl) { return (ctrl >> 2) & IS_MASK; }   // CTRL[5:2] -> INTSTATUS[3:0]

// ------------------------------------------------------------ handler state
static volatile int      g_phase;
static volatile unsigned g_expect_id;
static volatile int      g_calls, g_unexpected, g_unexp_id;
static volatile uint32_t g_pend_entry, g_own_after_iar, g_is_entry, g_st_entry, g_is_mid;
static volatile uint32_t g_data, g_is_after, g_st_after, g_own_after_clr;

static void usrt_irq(int num, int source)
{
  int ph = g_phase;
  uint32_t pend, is, st, d = 0x100u, mid = 0xFFu;
  (void)source;

  g_calls++;
  if ((unsigned)num != g_expect_id) {
    g_unexpected++;
    g_unexp_id = num;
    gicd_set(GICD_ICENABLER_OFF, (unsigned)num);
    return;
  }
  pend = gic_u1_pend();
  is = u_rd(1, U_INT);
  st = u_rd(1, U_STATE);
  switch (ph) {
  case PH_TX:  u_wr(1, U_INT, IS_TX); break;
  case PH_RX:  d = u_rd(1, U_DATA) & 0xFFu; u_wr(1, U_INT, IS_RX); break;
  case PH_TXO: u_wr(1, U_STATE, ST_TXO); mid = u_rd(1, U_INT); u_wr(1, U_INT, IS_TXO); break;
  case PH_RXO: d = u_rd(1, U_DATA) & 0xFFu;
               u_wr(1, U_STATE, ST_RXO); mid = u_rd(1, U_INT); u_wr(1, U_INT, IS_RXO); break;
  default:     if (is & IS_RX) d = u_rd(1, U_DATA) & 0xFFu;
               if (is & (IS_TXO | IS_RXO)) u_wr(1, U_STATE, is & (ST_TXO | ST_RXO));
               u_wr(1, U_INT, is & IS_MASK);
               break;
  }
  if (g_calls == 1) {
    g_pend_entry = pend;
    g_own_after_iar = (pend >> (g_expect_id % 32u)) & 1u;
    g_is_entry = is;
    g_st_entry = st;
    g_is_mid = mid;
    g_data = d;
    g_is_after = u_rd(1, U_INT);
    g_st_after = u_rd(1, U_STATE);
    g_own_after_clr = gicd_bit(GICD_ISPENDR_OFF, g_expect_id);
  }
  if (g_calls >= RUNAWAY_LIMIT) gicd_set(GICD_ICENABLER_OFF, (unsigned)num);
}

static void reset_state(int ph, unsigned id)
{
  g_phase = ph; g_expect_id = id;
  g_calls = 0; g_unexpected = 0; g_unexp_id = -1;
  g_pend_entry = 0; g_own_after_iar = 0; g_is_entry = 0; g_st_entry = 0; g_is_mid = 0xFFu;
  g_data = 0x100u; g_is_after = 0xFFu; g_st_after = 0xFFu; g_own_after_clr = 0xFFu;
}

static int wait_calls(int n, uint32_t max_cyc)
{
  uint32_t t0 = tmr_now(), it = 0;
  while (g_calls < n) {
    if ((uint32_t)(tmr_now() - t0) > max_cyc || it++ > max_cyc) return 0;
  }
  return 1;
}

// Common stimulus. Returns 0 on a dead link (fatal for later RX/TX phases).
static int stimulus(int ph, txo_t *r, uint32_t *exp)
{
  *exp = 0x100u;
  switch (ph) {
  case PH_TX:
    if (!tx1(0x6Du)) { g_tx_dead = 1; return 0; }
    return 1;
  case PH_RX:
  case PH_COMB:
    *exp = rx_exp(g_rx_idx++);
    if (!tx1(RX_TRIG)) { g_tx_dead = 1; return 0; }
    return 1;
  case PH_TXO:
    txo_stim((g_phase == PH_TXO) ? 0x51u : 0x31u, r);   // handler phase 0x51.., polled 0x31..
    if (!r->ok_trig) { g_tx_dead = 1; return 0; }
    return 1;
  default:   // PH_RXO: two syncs back to back, no DATA read
    g_rx_idx += 2;
    if (!tx1(RX_TRIG) || !tx1(RX_TRIG)) { g_tx_dead = 1; return 0; }
    if (!u_wait(1, U_STATE, ST_RXFULL, ST_RXFULL, RX_WAIT)) { g_rx_dead = 1; return 0; }
    delay_cyc(SETTLE);
    return 1;
  }
}

static void prep(uint32_t ctrl)
{
  disable_irq();
  u1_quiesce();
  u_wr(1, U_BAUD, BAUD_USE);
  gic_u1_clear_all();
  u_wr(1, U_CTRL, ctrl);
  u_wr(1, U_INT, IS_MASK);
  delay_cyc(200u);
}

static void cleanup(int ph, const char *vid)
{
  uint8_t buf[8];
  int n, k;
  if (ph == PH_TXO) { (void)u_wait(1, U_STATE, ST_TXFULL, 0u, TX_WAIT); delay_cyc(2000u); }
  n = u1_drain(buf, 8, (ph == PH_RXO) ? DRAIN_SETTLE : SETTLE);
  for (k = 0; k < n; k++) printf("USRT_REC: %s %s drained_after_phase[%d]=0x%02x\n", vid, k_ph[ph], k, (unsigned)buf[k]);
  gic_u1_clear_all();
  u1_quiesce();
}

// Returns 1 if an overrun phase found its cause not reachable (A36/A37) -> NA.
static int ovr_not_reached(int ph, const char *vid, const txo_t *r)
{
  uint32_t st = u_rd(1, U_STATE), is = u_rd(1, U_INT);
  if (ph == PH_TXO && !(st & ST_TXO) && !(is & IS_TXO)) {
    printf("USRT_REC: %s TXO A36_finding=no_txo tx_depth=%d ovr_write=%d state=0x%x intstatus=0x%x\n",
           vid, r->n_before, r->ovr_write, (unsigned)st, (unsigned)is);
    if (!r->ovr_write) fail(vid, "TXO stimulus: no write was made while TXFULL=1 (stall not seen)");
    else na(vid, "TXO: no TX overrun on a write while TXFULL=1 (A36 finding), SPI 83 not fired");
    return 1;
  }
  if (ph == PH_RXO && !(st & ST_RXO) && !(is & IS_RXO)) {
    printf("USRT_REC: %s RXO A37_finding=rx_backpressure state=0x%x intstatus=0x%x\n", vid, (unsigned)st, (unsigned)is);
    na(vid, "RXO: no RX overrun with 2 bytes and no DATA read (A37 backpressure), SPI 84 not fired");
    return 1;
  }
  return 0;
}

// ------------------------------------------------------------ Part A (polled)
static void poll_phase(int ph)
{
  unsigned id = spi_of(ph);
  uint32_t bit = k_bit[ph], ctrl = k_ctrl[ph], exp, v, is, lvl, st_ovr;
  txo_t r;
  int ok;
  char w[96];

  if (g_tx_dead || ((ph == PH_RX || ph == PH_RXO) && g_rx_dead)) {
    snprintf(w, sizeof(w), "polled %s skipped (USRT1 link dead)", k_ph[ph]);
    fail(VI, w);
    return;
  }
  g_phase = -1;
  prep(ctrl);
  snprintf(w, sizeof(w), "polled %s: SPIs 81-85 idle before stimulus", k_ph[ph]);
  ck(VI, w, 0, gic_u1_pend());
  gicd_set(GICD_ISENABLER_OFF, id);
  gicd_set(GICD_ISENABLER_OFF, 85u);
  if (!stimulus(ph, &r, &exp)) {
    snprintf(w, sizeof(w), "polled %s: stimulus failed (TXFULL stuck / no RX byte)", k_ph[ph]);
    fail(VI, w);
    cleanup(ph, VI);
    return;
  }
  ok = u_wait(1, U_INT, bit, bit, (ph == PH_RXO) ? SETTLE : RX_WAIT);
  if (!ok && (ph == PH_TXO || ph == PH_RXO) && ovr_not_reached(ph, VI, &r)) { cleanup(ph, VI); return; }
  snprintf(w, sizeof(w), "polled %s: INTSTATUS bit set by its real cause", k_ph[ph]);
  ck(VI, w, bit, u_rd(1, U_INT) & bit);
  snprintf(w, sizeof(w), "polled %s: SPI %u pending at the GIC", k_ph[ph], id);
  ck(VI, w, 1, (unsigned)spi_pend_wait(id, 1, 50000u));
  snprintf(w, sizeof(w), "polled %s: COMB SPI 85 pending with the cause", k_ph[ph]);
  ck(VI, w, 1, (unsigned)spi_pend_wait(85u, 1, 50000u));
  delay_cyc(2000u);
  lvl = gicd_bit(GICD_ISPENDR_OFF, id);
  st_ovr = u_rd(1, U_STATE);
  if (ph == PH_RX) {
    v = u_rd(1, U_DATA) & 0xFFu;
    ck(VI, "polled RX: DATA = file byte", exp, v);
    printf("USRT_REC: %s polled RX intstatus_after_data_read=0x%x\n", V12, (unsigned)(u_rd(1, U_INT) & IS_MASK));
  }
  u_wr(1, U_INT, bit);                                   // INTCLEAR of the cause bit only
  is = u_rd(1, U_INT) & IS_MASK;
  snprintf(w, sizeof(w), "polled %s: INTSTATUS bit cleared by INTCLEAR", k_ph[ph]);
  ck(VI, w, 0, is & bit);
  if (ph == PH_TXO || ph == PH_RXO)
    printf("USRT_REC: %s polled %s state_before_intclear=0x%x state_after_intclear=0x%x (coupling)\n",
           VI, k_ph[ph], (unsigned)st_ovr, (unsigned)u_rd(1, U_STATE));
  snprintf(w, sizeof(w), "polled %s: SPI %u de-pends after INTCLEAR", k_ph[ph], id);
  ck(VI, w, 1, (unsigned)spi_pend_wait(id, 0, 50000u));
  if (is == 0u) {
    snprintf(w, sizeof(w), "polled %s: COMB SPI 85 de-pends (cause was the sole source)", k_ph[ph]);
    ck(VI, w, 1, (unsigned)spi_pend_wait(85u, 0, 50000u));
  } else {
    delay_cyc(2000u);
    printf("USRT_REC: %s polled %s comb_pend_with_residual_intstatus=0x%x comb=%u\n", V12, k_ph[ph],
           (unsigned)is, (unsigned)gicd_bit(GICD_ISPENDR_OFF, 85u));
  }
  printf("USRT_REC: %s inst=U1 signal=%s polled_pending_20us_after_cause=%u comb_with_cause=1\n",
         V12, k_sig[ph], (unsigned)lvl);
  u_wr(1, U_STATE, ST_TXO | ST_RXO);
  cleanup(ph, VI);
}

// ------------------------------------------------------------ Part B (handler)
static void handler_phase(int ph)
{
  unsigned id = spi_of(ph), iar;
  uint32_t bit = k_bit[ph], ctrl = k_ctrl[ph], exp, en = en_bits(ctrl), is_end;
  txo_t r;
  int entered, a0, okst;
  char w[96];

  if (g_tx_dead || ((ph == PH_RX || ph == PH_RXO || ph == PH_COMB) && g_rx_dead)) {
    snprintf(w, sizeof(w), "handler %s skipped (USRT1 link dead)", k_ph[ph]);
    fail(V11, w);
    return;
  }
  g_phase = ph;
  prep(ctrl);
  snprintf(w, sizeof(w), "handler %s: SPIs 81-85 idle before stimulus", k_ph[ph]);
  ck(V11, w, 0, gic_u1_pend());
  reset_state(ph, id);
  a0 = g_abort_count;
  gicd_set(GICD_ISENABLER_OFF, id);
  enable_irq();
  snprintf(w, sizeof(w), "handler %s: PSTATE.I unmasked", k_ph[ph]);
  ck(V11, w, 0, (read_daif() >> 7) & 1u);

  okst = stimulus(ph, &r, &exp);
  entered = okst ? wait_calls(1, TX_WAIT) : 0;
  delay_cyc(SETTLE);                     // late or repeated entries show up here
  disable_irq();

  if (!okst) {
    snprintf(w, sizeof(w), "handler %s: stimulus failed (TXFULL stuck / no RX byte)", k_ph[ph]);
    fail(V11, w);
    cleanup(ph, V11);
    return;
  }
  if (!entered && (ph == PH_TXO || ph == PH_RXO) && ovr_not_reached(ph, V11, &r)) { cleanup(ph, V11); return; }

  printf("[%s] U1 %s SPI %u: calls=%d is=0x%x st=0x%x pend=0x%x mid=0x%x after is=0x%x st=0x%x d=0x%x\n",
         V11, k_ph[ph], id, g_calls, (unsigned)g_is_entry, (unsigned)g_st_entry, (unsigned)g_pend_entry,
         (unsigned)g_is_mid, (unsigned)g_is_after, (unsigned)g_st_after, (unsigned)g_data);
  snprintf(w, sizeof(w), "handler %s: entered via the vector (SPI %u)", k_ph[ph], id);
  ck(V11, w, 1, (unsigned)entered);
  snprintf(w, sizeof(w), "handler %s: no unexpected IAR id (last %d)", k_ph[ph], g_unexp_id);
  ck(V11, w, 0, (unsigned)g_unexpected);
  snprintf(w, sizeof(w), "handler %s: entries for one event", k_ph[ph]);
  ck(V11, w, 1, (unsigned)g_calls);
  snprintf(w, sizeof(w), "handler %s: INTSTATUS bit seen at handler entry", k_ph[ph]);
  ck(V11, w, bit, g_is_entry & bit);
  if (ph == PH_RX || ph == PH_COMB) {
    snprintf(w, sizeof(w), "handler %s: DATA read in the handler = file byte", k_ph[ph]);
    ck(V11, w, exp, g_data);
  }
  snprintf(w, sizeof(w), "handler %s: INTSTATUS source bit 0 after the handler clear", k_ph[ph]);
  ck(V11, w, 0, g_is_after & bit);
  is_end = u_rd(1, U_INT) & IS_MASK;
  snprintf(w, sizeof(w), "handler %s: INTSTATUS bits of enabled sources = 0 after return", k_ph[ph]);
  ck(V11, w, 0, is_end & en);
  snprintf(w, sizeof(w), "handler %s: STATE[3:2] = 0 after return", k_ph[ph]);
  ck(V11, w, 0, u_rd(1, U_STATE) & (ST_TXO | ST_RXO));
  snprintf(w, sizeof(w), "handler %s: SPI %u not pending after return", k_ph[ph], id);
  ck(V11, w, 0, gicd_bit(GICD_ISPENDR_OFF, id));
  snprintf(w, sizeof(w), "handler %s: SPI %u not active after return", k_ph[ph], id);
  ck(V11, w, 0, gicd_bit(GICD_ISACTIVER_OFF, id));
  iar = rd32(GICC_BASE + GICC_IAR_OFF) & IAR_ID_MASK;
  if (iar != SPURIOUS_ID) wr32(GICC_BASE + GICC_EOIR_OFF, iar);
  snprintf(w, sizeof(w), "handler %s: GICC_IAR spurious after return", k_ph[ph]);
  ck(V11, w, SPURIOUS_ID, iar);
  snprintf(w, sizeof(w), "handler %s: no CPU abort", k_ph[ph]);
  ck(V11, w, 0, (unsigned)(g_abort_count - a0));

  printf("USRT_REC: %s inst=U1 signal=%s own_pend_after_iar=%u own_pend_after_clr=%u comb_pend_at_entry=%u\n",
         V12, k_sig[ph], (unsigned)g_own_after_iar, (unsigned)g_own_after_clr,
         (unsigned)((g_pend_entry >> (85u % 32u)) & 1u));
  printf("USRT_REC: %s inst=U1 signal=%s intstatus_disabled_sources_after_return=0x%x (ctrl 0x%02x)\n",
         V12, k_sig[ph], (unsigned)(is_end & ~en), (unsigned)ctrl);
  if (ph == PH_TXO || ph == PH_RXO)
    printf("USRT_REC: %s %s intstatus_after_state_w1c=0x%x (coupling STATE->INTSTATUS)\n", V11, k_ph[ph],
           (unsigned)g_is_mid);
  if (ph == PH_RXO) printf("USRT_REC: %s RXO data_read_in_handler=0x%x\n", V11, (unsigned)g_data);
  if (ph == PH_COMB) printf("USRT_REC: %s COMB cause_bits_at_entry=0x%x\n", V12, (unsigned)g_is_entry);
  cleanup(ph, V11);
}

int main(void)
{
  int ph;
  unsigned id;
  uint64_t daif0;
  uint32_t o_dct, o_cct, o_pmr, sv_en = 0;

  UartStdOutInit();
  g_tag = "MEGASOC_USRT_IRQ";
  printf("MegaSoC USRT1 interrupt test, vplan %s %s %s\n", VI, V11, V12);
  daif0 = read_daif();
  disable_irq();
  tmr_start();
  ck(VI, "USRT1 TX/RX/TXO/RXO/COMB SPI ids (sys_intr_map.h)", 0x5554535251ull,
     ((unsigned long long)USRT1_COMB_INTR << 32) | ((unsigned long long)USRT1_RX_OVR_INTR << 24) |
     ((unsigned long long)USRT1_TX_OVR_INTR << 16) | ((unsigned long long)USRT1_RX_INTR << 8) |
     (unsigned long long)USRT1_TX_INTR);

  o_dct = rd32(GICD_BASE + GICD_CTLR_OFF);
  o_cct = rd32(GICC_BASE + GICC_CTLR_OFF);
  o_pmr = rd32(GICC_BASE + GICC_PMR_OFF);
  for (id = 81u; id <= 85u; id++) sv_en |= gicd_bit(GICD_ISENABLER_OFF, id) << (id - 81u);
  for (id = 0; id < MAX_IRQ_ID; id++) gic_install_handler(id, &usrt_irq);
  wr32(GICD_BASE + GICD_CTLR_OFF, o_dct | 1u);
  wr32(GICC_BASE + GICC_CTLR_OFF, o_cct | 1u);
  wr32(GICC_BASE + GICC_PMR_OFF, 0xFFu);

  printf("USRT_IRQ: part A, polled routing (IRQ-005)\n");
  for (ph = PH_TX; ph <= PH_RXO; ph++) poll_phase(ph);
  printf("USRT_IRQ: part B, real handler (USRT-011)\n");
  for (ph = PH_TX; ph < PH_N; ph++) handler_phase(ph);

  // Restore
  disable_irq();
  gic_u1_clear_all();
  u1_quiesce();
  u_wr(1, U_BAUD, 0u);
  for (id = 81u; id <= 85u; id++)
    if (sv_en & (1u << (id - 81u))) gicd_set(GICD_ISENABLER_OFF, id);
  for (id = 0; id < MAX_IRQ_ID; id++) gic_install_handler(id, 0);
  wr32(GICC_BASE + GICC_PMR_OFF, o_pmr);
  wr32(GICC_BASE + GICC_CTLR_OFF, o_cct);
  wr32(GICD_BASE + GICD_CTLR_OFF, o_dct);
  tmr_restore();
  if (((daif0 >> 7) & 1u) == 0u) enable_irq();
  ck(V11, "DAIF restored", daif0, read_daif());

  printf("MEGASOC_USRT_IRQ: errors %d\n", g_errors);
  if (g_errors == 0) TEST_PASS();
  else               TEST_FAIL();
  while (1) { }
  return 0;
}
