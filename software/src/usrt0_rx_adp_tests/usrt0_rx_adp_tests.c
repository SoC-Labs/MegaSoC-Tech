//==============================================================================
// usrt0_rx_adp_tests.c -- MegaSoC USRT0 RX fed by the ADP "S" command (A40):
//                         in-order delivery, RX overrun or backpressure, RX
//                         interrupt (polled + real handler), ADP pass-through
//                         after leaving the monitor, batch B
//
// Written 2026-11-25 by test-agent from verif/spec/megasoc_spec.md 5.15.2
// (STATE/CTRL/INTSTATUS rows), 5.15.3 D4/D5/D7, 5.15.4 (USRT0 RX row and "ADP
// forwarding of host bytes into USRT0 RX" research result: "S <hex>: send
// 8-bit char to SoC stdin", ESC enters the monitor, console output shown in
// <..> between commands), 5.15.5, 5.15.9, 11 A37/A38/A40, the contract
// usrt_programmers_model and the ADP command style proven by
// adp_target_matrix_tests / rom_adp_write_tests (a/m/v/p/w/X). ADP, USRT and
// EXTIO are black boxes; no RTL read.
//
// adp.cmd (this directory, copied to the sim dir by make run_vcs) drives every
// phase. Handshake through two SRAM words no image uses (as the ADP tests):
//   MB_TOK 0x0080_F000  CPU writes TOK(k) = 0x5AC0DE0k to start phase k
//   MB_ACK 0x0080_F004  ADP writes TOK(k) after its S commands of phase k
// The ADP waits for TOK(k) with "p" polls, sends the phase bytes with S, then
// writes MB_ACK. While the ADP is in monitor mode the console drains one
// character per ADP command, so this program prints NOTHING until phase 7 has
// seen its ACK (the ADP then leaves the monitor with X). All results are
// stored and checked/printed at the end. Every wait is bounded by TIMER1.
// Byte 0x04 is never sent by S (an echo of it on ch0 would end the run, the
// ADP echo format is unknown) and never written to USRT0 DATA.
//
// Phases (ADP bytes in brackets):
//  P1 CTRL=0x03  [41 42 43 00 7F 80 FF 5A] CPU reads each byte after RXFULL.
//  P2 CTRL=0x23  [51 52]    no DATA read until ACK or 1 ms; SPI 79/80 sampled.
//  P3 CTRL=0x23  [61 62 63] same as P2.
//  P4 CTRL=0x0B  [71]       polled RXINT: SPI 77/80, INTSTATUS[1] W1C cell.
//  P5 CTRL=0x0B  [72]       real handler, SPI 77 alone.
//  P6 CTRL=0x23  [73 74]    real handler, SPI 79 alone (RX overrun).
//  P7 CTRL=0x03  ADP ACK, X (leave monitor), then raw "pt\n": bytes reaching
//                USRT0 RX outside the monitor are RECORDED (pass-through).
//
// vplan:
//   MEGASOC-USRT-010 (P1) ASSERTED: 8 bytes read = bytes sent, in order, none
//     missing/duplicated; ADP ACK seen. RECORDED: ADP responses (offline, the
//     "]S" lines of logs/extadp_out.log), pass-through outside monitor (P7).
//   MEGASOC-USRT-021 (P2/P3) ASSERTED, one of two outcomes per burst:
//     (a) STATE[3]=1 -> INTSTATUS[3]=1 (CTRL[5]=1), SPI 79 + 80 pending, both
//     clear by W1C; or (b) STATE[3]=0 -> bytes read after DATA reads are an
//     in-order, duplicate-free subsequence of the bytes sent, STATE[3] stays 0,
//     ADP ACK arrives (ADP not wedged). RECORDED: rx_outcome, ack before/after
//     the reads (stall vs error-and-drop), bytes received.
//   MEGASOC-IRQ-005 (U0 RX SPI 77, P4; RXO SPI 79, P2/P3 if reachable).
//   MEGASOC-USRT-006 U0 cells: INTSTATUS[1] (P4) ASSERTED; INTSTATUS[3]/STATE[3]
//     (P2/P3) ASSERTED only if RX overrun occurs, else RESULT=NA (A37).
//   MEGASOC-USRT-011 U0 RX (P5) and RXO (P6) handler checks as batch A; RXO
//     RESULT=NA with a USRT_REC finding if no overrun (A37 backpressure).
//   MEGASOC-USRT-012 RECORDED: RXINT/RXOVRINT level (pending 20 us after cause,
//     after IAR, after clear), COMB with the cause, INTSTATUS after DATA read.
// Expected sim length: boot (~5 ms) + ~3 ms.
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "sys_memory_map.h"
#include "sys_intr_map.h"
#include "gic400.h"
#include "irq.h"
#include "usrt_common.h"
#include "usrt0_common.h"

#define V6  "MEGASOC-USRT-006"
#define V10 "MEGASOC-USRT-010"
#define V11 "MEGASOC-USRT-011"
#define V12 "MEGASOC-USRT-012"
#define V21 "MEGASOC-USRT-021"
#define VI  "MEGASOC-IRQ-005"

#define MB_TOK      0x0080F000UL
#define MB_ACK      0x0080F004UL
#define TOK(k)      (0x5AC0DE00u | (uint32_t)(k))
#define NPH         7
#define ACK_WAIT    200000u      // 2 ms for the ADP to finish a phase
#define ACK_EARLY   100000u      // 1 ms: phase 2/3/6 "no read" window
#define RXB_WAIT    200000u      // 2 ms for one S byte
#define P1_FIRST    1000000u     // 10 ms: first S byte (ADP runs its spare boot polls first)
#define DRAIN_SET   50000u       // 500 us: next byte after a DATA read
#define MAX_IRQ_ID  512u
#define RUNAWAY     20
#define MAXB        16

static const uint8_t k_p1[8] = { 0x41, 0x42, 0x43, 0x00, 0x7F, 0x80, 0xFF, 0x5A };
static const uint8_t k_p2[2] = { 0x51, 0x52 };
static const uint8_t k_p3[3] = { 0x61, 0x62, 0x63 };
static const uint8_t k_p6[2] = { 0x73, 0x74 };

static uint32_t g_seq_got[NPH + 1];   // MB_ACK seen when phase k was started
static int g_ack[NPH + 1];            // ACK of phase k seen (bounded)

// ------------------------------------------------------------ mailbox
static void go(int k)
{
  g_seq_got[k] = mem_rd(MB_ACK);
  mem_wr(MB_TOK, TOK(k));
}
static int wait_ack(int k, uint32_t max_cyc)
{
  uint32_t t0 = tmr_now(), it = 0;
  for (;;) {
    if (mem_rd(MB_ACK) == TOK(k)) return 1;
    if ((uint32_t)(tmr_now() - t0) > max_cyc || it++ > max_cyc) return 0;
  }
}
static int u0_drain(uint8_t *buf, int max, uint32_t settle)
{
  int n = 0;
  while (n < max) {
    if (!u_wait(0, U_STATE, ST_RXFULL, ST_RXFULL, settle)) break;
    buf[n++] = (uint8_t)(u_rd(0, U_DATA) & 0xFFu);
  }
  return n;
}
// 1 if got[0..n) is an in-order, duplicate-free subsequence of exp[0..m).
static int in_order_subseq(const uint8_t *got, int n, const uint8_t *exp, int m)
{
  int i, j = 0;
  for (i = 0; i < n; i++) {
    while (j < m && exp[j] != got[i]) j++;
    if (j >= m) return 0;
    j++;
  }
  return 1;
}
static void prep(uint32_t ctrl)
{
  disable_irq();
  gic_u0_clear_all();
  u_wr(0, U_CTRL, ctrl);
  u_wr(0, U_STATE, ST_TXO | ST_RXO);
  u_wr(0, U_INT, IS_MASK);
}

// ------------------------------------------------------------ P1 (USRT-010)
static uint8_t p1_got[8];
static int p1_n;
static void run_p1(void)
{
  prep(U0_CON_CTRL);
  go(1);
  for (p1_n = 0; p1_n < 8; p1_n++) {
    if (!u_wait(0, U_STATE, ST_RXFULL, ST_RXFULL, p1_n ? RXB_WAIT : P1_FIRST)) break;
    p1_got[p1_n] = (uint8_t)(u_rd(0, U_DATA) & 0xFFu);
  }
  g_ack[1] = wait_ack(1, ACK_WAIT);
}

// ------------------------------------------------------------ P2/P3 (USRT-021)
typedef struct {
  int nsent, ack_early, ack_late, got, p79, p80, d79, lvl79;
  uint32_t st, is, st_after_w1c, is_after_w1c, w0_reg, w1_reg, oth0, oth1, st_end;
  uint8_t buf[MAXB];
} rxb_t;
static rxb_t p2, p3;

static void run_rxb(int k, rxb_t *r, int n)
{
  int extra;
  unsigned long reg = (k == 2) ? U_INT : U_STATE, oth = (k == 2) ? U_STATE : U_INT;
  r->nsent = n;
  prep(CT_TXEN | CT_RXEN | CT_RXOIE);              // 0x23
  gicd_set(GICD_ISENABLER_OFF, 79u);
  gicd_set(GICD_ISENABLER_OFF, 80u);
  go(k);
  if (u_wait(0, U_STATE, ST_RXFULL, ST_RXFULL, RXB_WAIT))   // first byte in
    r->ack_early = wait_ack(k, ACK_EARLY);                    // no DATA read yet
  delay_cyc(SETTLE);
  r->st = u_rd(0, U_STATE);
  r->is = u_rd(0, U_INT);
  r->p79 = gicd_bit(GICD_ISPENDR_OFF, 79u);
  r->p80 = gicd_bit(GICD_ISPENDR_OFF, 80u);
  delay_cyc(2000u);
  r->lvl79 = gicd_bit(GICD_ISPENDR_OFF, 79u);
  if (r->st & ST_RXO) {                                       // outcome (a): W1C cell
    r->w0_reg = u_rd(0, reg) & 0xFu;
    r->oth0 = u_rd(0, oth) & 0xFu;
    u_wr(0, reg, 0u);
    r->w0_reg = (r->w0_reg << 8) | (u_rd(0, reg) & 0xFu);   // [15:8] before, [7:0] after w0
    u_wr(0, reg, ST_RXO);
    r->w1_reg = u_rd(0, reg) & 0xFu;
    r->oth1 = u_rd(0, oth) & 0xFu;
    u_wr(0, oth, ST_RXO);
    r->st_after_w1c = u_rd(0, U_STATE) & 0xFu;
    r->is_after_w1c = u_rd(0, U_INT) & 0xFu;
    r->d79 = spi_pend_wait(79u, 0, 50000u);
  }
  r->got = u0_drain(r->buf, MAXB, DRAIN_SET);
  if (!r->ack_early) r->ack_late = wait_ack(k, ACK_WAIT);
  extra = u0_drain(r->buf + r->got, MAXB - r->got, DRAIN_SET);   // a byte posted after the ACK
  r->got += extra;
  r->st_end = u_rd(0, U_STATE);
  g_ack[k] = r->ack_early || r->ack_late;
  gic_u0_clear_all();
}

// ------------------------------------------------------------ P4 (polled RX int)
static struct {
  int rx, isset, p77, p80, lvl77, d77, d80;
  uint32_t is0, is_w0, is_w1, st_w1, is_after_data, data;
} p4;
static void run_p4(void)
{
  prep(CT_TXEN | CT_RXEN | CT_RXIE);               // 0x0B
  gicd_set(GICD_ISENABLER_OFF, 77u);
  gicd_set(GICD_ISENABLER_OFF, 80u);
  go(4);
  p4.rx = u_wait(0, U_STATE, ST_RXFULL, ST_RXFULL, RXB_WAIT);
  p4.data = 0x100u;
  if (p4.rx) {
    p4.isset = u_wait(0, U_INT, IS_RX, IS_RX, SETTLE);
    p4.p77 = spi_pend_wait(77u, 1, 50000u);
    p4.p80 = spi_pend_wait(80u, 1, 50000u);
    delay_cyc(2000u);
    p4.lvl77 = gicd_bit(GICD_ISPENDR_OFF, 77u);
    p4.is0 = u_rd(0, U_INT) & IS_MASK;
    u_wr(0, U_INT, 0u);
    p4.is_w0 = u_rd(0, U_INT) & IS_MASK;
    u_wr(0, U_INT, IS_RX);
    p4.is_w1 = u_rd(0, U_INT) & IS_MASK;
    p4.st_w1 = u_rd(0, U_STATE);
    p4.d77 = spi_pend_wait(77u, 0, 50000u);
    p4.d80 = (p4.is_w1 == 0u) ? spi_pend_wait(80u, 0, 50000u) : -1;
    p4.data = u_rd(0, U_DATA) & 0xFFu;
    p4.is_after_data = u_rd(0, U_INT) & IS_MASK;
  }
  g_ack[4] = wait_ack(4, ACK_WAIT);
  gic_u0_clear_all();
}

// ------------------------------------------------------------ P5/P6 (handler)
static volatile int      g_hph;   // 5 = RX, 6 = RXO
static volatile unsigned g_expect_id;
static volatile int      g_calls, g_unexpected, g_unexp_id;
static volatile uint32_t g_pend_entry, g_own_after_iar, g_is_entry, g_st_entry, g_is_mid;
static volatile uint32_t g_data, g_is_after, g_st_after, g_own_after_clr;

static void u0_irq(int num, int source)
{
  uint32_t pend, is, st, d, mid = 0xFFu;
  (void)source;
  g_calls++;
  if ((unsigned)num != g_expect_id) {
    g_unexpected++;
    g_unexp_id = num;
    gicd_set(GICD_ICENABLER_OFF, (unsigned)num);
    return;
  }
  pend = gic_u0_pend();
  is = u_rd(0, U_INT);
  st = u_rd(0, U_STATE);
  d = (st & ST_RXFULL) ? (u_rd(0, U_DATA) & 0xFFu) : 0x100u;
  if (g_hph == 5) {
    u_wr(0, U_INT, IS_RX);
  } else {
    u_wr(0, U_STATE, ST_RXO);
    mid = u_rd(0, U_INT);
    u_wr(0, U_INT, IS_RXO);
  }
  if (g_calls == 1) {
    g_pend_entry = pend;
    g_own_after_iar = (pend >> (g_expect_id % 32u)) & 1u;
    g_is_entry = is; g_st_entry = st; g_is_mid = mid; g_data = d;
    g_is_after = u_rd(0, U_INT);
    g_st_after = u_rd(0, U_STATE);
    g_own_after_clr = gicd_bit(GICD_ISPENDR_OFF, g_expect_id);
  }
  if (g_calls >= RUNAWAY) gicd_set(GICD_ICENABLER_OFF, (unsigned)num);
}

typedef struct {
  int entered, calls, unexpected, unexp_id, aborts, daif_i, got, ack_in, ack_late;
  uint32_t pend_pre, is_entry, st_entry, is_mid, data, is_after, st_after, own_iar, own_clr, comb_entry;
  uint32_t is_end, st_end, pnd, act, iar;
  uint8_t buf[MAXB];
} hp_t;
static hp_t p5, p6;

static int wait_calls(int n, uint32_t max_cyc)
{
  uint32_t t0 = tmr_now(), it = 0;
  while (g_calls < n) {
    if ((uint32_t)(tmr_now() - t0) > max_cyc || it++ > max_cyc) return 0;
  }
  return 1;
}

static void run_handler(int k, hp_t *h)
{
  unsigned id = (k == 5) ? 77u : 79u;
  int a0;
  prep((k == 5) ? (CT_TXEN | CT_RXEN | CT_RXIE) : (CT_TXEN | CT_RXEN | CT_RXOIE));
  delay_cyc(200u);
  h->pend_pre = gic_u0_pend();
  g_hph = k; g_expect_id = id; g_calls = 0; g_unexpected = 0; g_unexp_id = -1;
  g_pend_entry = 0; g_own_after_iar = 0; g_is_entry = 0; g_st_entry = 0; g_is_mid = 0xFFu;
  g_data = 0x100u; g_is_after = 0xFFu; g_st_after = 0xFFu; g_own_after_clr = 0xFFu;
  a0 = g_abort_count;
  gicd_set(GICD_ISENABLER_OFF, id);
  enable_irq();
  h->daif_i = (int)((read_daif() >> 7) & 1u);
  go(k);
  h->entered = wait_calls(1, (k == 5) ? RXB_WAIT : ACK_EARLY);
  if (k == 6 && !h->entered) h->ack_in = wait_ack(k, 1000u);   // record only
  delay_cyc(SETTLE);
  disable_irq();
  h->calls = g_calls; h->unexpected = g_unexpected; h->unexp_id = g_unexp_id;
  h->aborts = g_abort_count - a0;
  h->is_entry = g_is_entry; h->st_entry = g_st_entry; h->is_mid = g_is_mid; h->data = g_data;
  h->is_after = g_is_after; h->st_after = g_st_after; h->own_iar = g_own_after_iar;
  h->own_clr = g_own_after_clr; h->comb_entry = (g_pend_entry >> (80u % 32u)) & 1u;
  h->is_end = u_rd(0, U_INT) & IS_MASK;
  h->st_end = u_rd(0, U_STATE);
  h->pnd = gicd_bit(GICD_ISPENDR_OFF, id);
  h->act = gicd_bit(GICD_ISACTIVER_OFF, id);
  h->iar = rd32(GICC_BASE + GICC_IAR_OFF) & IAR_ID_MASK;
  if (h->iar != SPURIOUS_ID) wr32(GICC_BASE + GICC_EOIR_OFF, h->iar);
  gic_u0_clear_all();
  u_wr(0, U_STATE, ST_RXO);
  u_wr(0, U_INT, IS_MASK);
  h->got = u0_drain(h->buf, MAXB, DRAIN_SET);
  h->ack_late = wait_ack(k, ACK_WAIT);
  h->got += u0_drain(h->buf + h->got, MAXB - h->got, DRAIN_SET);
  g_ack[k] = h->ack_late;
}

// ------------------------------------------------------------ P7 (pass-through)
static uint8_t p7_buf[MAXB];
static int p7_n;
static void run_p7(void)
{
  prep(U0_CON_CTRL);
  go(7);
  g_ack[7] = wait_ack(7, ACK_WAIT);
  p7_n = u0_drain(p7_buf, MAXB, RXB_WAIT);
}

// ============================================================ reports (console free)
static void rep_seq(void)
{
  int k;
  char w[80];
  for (k = 1; k <= NPH; k++) {
    snprintf(w, sizeof(w), "CPU/ADP phase sequence intact at start of phase %d (MB_ACK)", k);
    ck(V10, w, (k == 1) ? 0u : TOK(k - 1), g_seq_got[k]);
  }
}

static void rep_p1(void)
{
  int k, mism = 0;
  for (k = 0; k < p1_n; k++) {
    printf("USRT_REC: %s P1 read[%d]=0x%02x exp 0x%02x\n", V10, k, (unsigned)p1_got[k], (unsigned)k_p1[k]);
    if (p1_got[k] != k_p1[k]) mism++;
  }
  ck(V10, "P1 ADP S bytes read from USRT0 DATA (count)", 8, (unsigned)p1_n);
  ck(V10, "P1 bytes equal the S sequence, in order (mismatches)", 0, (unsigned)mism);
  ck(V10, "P1 ADP ACK after the S commands", 1, (unsigned)g_ack[1]);
  printf("USRT_REC: %s P1 skipped=0x04 reason=ch0_eof_risk_if_echoed adp_responses=offline(']S' lines)\n", V10);
}

static void rep_rxb(int k, const rxb_t *r, const uint8_t *exp)
{
  int i;
  char w[96];
  const char *bn = (k == 2) ? "INTSTATUS[3]" : "STATE[3]";
  for (i = 0; i < r->got; i++)
    printf("USRT_REC: %s P%d read[%d]=0x%02x\n", V21, k, i, (unsigned)r->buf[i]);
  printf("USRT_REC: %s P%d sent=%d state=0x%x intstatus=0x%x ack_before_read=%d ack_after_read=%d got=%d\n",
         V21, k, r->nsent, (unsigned)r->st, (unsigned)r->is, r->ack_early, r->ack_late, r->got);
  if (r->st & ST_RXO) {
    printf("USRT_REC: %s P%d rx_outcome=a_overrun\n", V21, k);
    snprintf(w, sizeof(w), "P%d (a) INTSTATUS[3]=1 with STATE[3]=1 and CTRL[5]=1", k);
    ck(V21, w, IS_RXO, r->is & IS_RXO);
    snprintf(w, sizeof(w), "P%d (a) SPI 79 pending with RX overrun", k);
    ck(VI, w, 1, (unsigned)r->p79);
    snprintf(w, sizeof(w), "P%d (a) COMB SPI 80 pending with RX overrun", k);
    ck(VI, w, 1, (unsigned)r->p80);
    snprintf(w, sizeof(w), "U0 %s w0: register unchanged", bn);
    ck(V6, w, (r->w0_reg >> 8) & 0xFu, r->w0_reg & 0xFu);
    snprintf(w, sizeof(w), "U0 %s w1: only its own bit cleared", bn);
    ck(V6, w, ((r->w0_reg >> 8) & 0xFu) & ~ST_RXO, r->w1_reg);
    printf("USRT_REC: %s inst=U0 cell=%s other_before=0x%x other_after=0x%x (coupling)\n", V6, bn,
           (unsigned)r->oth0, (unsigned)r->oth1);
    snprintf(w, sizeof(w), "P%d (a) STATE[3] and INTSTATUS[3] both clear after W1C", k);
    ck(V21, w, 0, (r->st_after_w1c | r->is_after_w1c) & ST_RXO);
    snprintf(w, sizeof(w), "P%d (a) SPI 79 de-pends after the W1C", k);
    ck(VI, w, 1, (unsigned)r->d79);
    printf("USRT_REC: %s P%d data_after_overrun=0x%x\n", V21, k, r->got ? (unsigned)r->buf[0] : 0x100u);
  } else {
    printf("USRT_REC: %s P%d rx_outcome=b_backpressure_or_adp_refusal ack_before_read=%d (0 = ADP stalled)\n",
           V21, k, r->ack_early);
    snprintf(w, sizeof(w), "P%d (b) at least one S byte reached USRT0 RX", k);
    ck(V21, w, 1, (unsigned)(r->got > 0));
    snprintf(w, sizeof(w), "P%d (b) bytes read are in order, no duplicate, all from the S sequence", k);
    ck(V21, w, 1, (unsigned)in_order_subseq(r->buf, r->got, exp, r->nsent));
    snprintf(w, sizeof(w), "P%d (b) STATE[3] stays 0", k);
    ck(V21, w, 0, r->st_end & ST_RXO);
    snprintf(w, sizeof(w), "P%d (b) ADP ACK arrives (ADP not wedged)", k);
    ck(V21, w, 1, (unsigned)g_ack[k]);
    printf("USRT_REC: %s P%d bytes_lost=%d (dropped by ADP refusal if >0)\n", V21, k, r->nsent - r->got);
    na(V6, (k == 2) ? "U0 INTSTATUS[3] W1C cell (no RX overrun, A37)" : "U0 STATE[3] W1C cell (no RX overrun, A37)");
    na(VI, "U0 RXO SPI 79 not fired (no RX overrun, A37)");
  }
  printf("USRT_REC: %s inst=U0 signal=rxovrint pend_at_settle=%u pend_20us_later=%u comb=%u\n", V12,
         (unsigned)r->p79, (unsigned)r->lvl79, (unsigned)r->p80);
}

static void rep_p4(void)
{
  ck(VI, "P4 U0 RX byte arrived (RXFULL)", 1, (unsigned)p4.rx);
  if (!p4.rx) { fail(V6, "U0 INTSTATUS[1] cell skipped (no RX byte)"); return; }
  ck(VI, "P4 U0 INTSTATUS[1] set by one RX byte with CTRL[3]=1", 1, (unsigned)p4.isset);
  ck(VI, "P4 SPI 77 pending at the GIC", 1, (unsigned)p4.p77);
  ck(VI, "P4 COMB SPI 80 pending with RX", 1, (unsigned)p4.p80);
  ck(V6, "U0 INTSTATUS[1] w0: INTSTATUS unchanged", p4.is0, p4.is_w0);
  ck(V6, "U0 INTSTATUS[1] w1: only bit 1 cleared", p4.is0 & ~IS_RX, p4.is_w1);
  ck(V6, "U0 STATE[1] RXFULL unchanged by the INTCLEAR writes", ST_RXFULL, p4.st_w1 & ST_RXFULL);
  ck(VI, "P4 SPI 77 de-pends after INTCLEAR[1]", 1, (unsigned)p4.d77);
  if (p4.d80 >= 0) ck(VI, "P4 SPI 80 de-pends (RX was the sole source)", 1, (unsigned)p4.d80);
  else printf("USRT_REC: %s P4 residual intstatus=0x%x, COMB de-pend not checked\n", V12, (unsigned)p4.is_w1);
  ck(VI, "P4 DATA = S byte 0x71", 0x71u, p4.data);
  ck(VI, "P4 ADP ACK", 1, (unsigned)g_ack[4]);
  printf("USRT_REC: %s inst=U0 signal=rxint pend_20us_after_cause=%u intstatus_after_data_read=0x%x\n", V12,
         (unsigned)p4.lvl77, (unsigned)p4.is_after_data);
}

static void rep_handler(int k, const hp_t *h)
{
  unsigned id = (k == 5) ? 77u : 79u;
  uint32_t bit = (k == 5) ? IS_RX : IS_RXO, en = (k == 5) ? IS_RX : IS_RXO;
  const char *ph = (k == 5) ? "RX" : "RXO";
  char w[96];
  int i;

  for (i = 0; i < h->got; i++)
    printf("USRT_REC: %s P%d drained_after_phase[%d]=0x%02x\n", V11, k, i, (unsigned)h->buf[i]);
  printf("[%s] U0 %s SPI %u: calls=%d is=0x%x st=0x%x mid=0x%x after is=0x%x st=0x%x d=0x%x\n", V11, ph, id,
         h->calls, (unsigned)h->is_entry, (unsigned)h->st_entry, (unsigned)h->is_mid, (unsigned)h->is_after,
         (unsigned)h->st_after, (unsigned)h->data);
  snprintf(w, sizeof(w), "handler U0 %s: SPIs 76-80 idle before stimulus", ph);
  ck(V11, w, 0, h->pend_pre);
  snprintf(w, sizeof(w), "handler U0 %s: PSTATE.I unmasked", ph);
  ck(V11, w, 0, (unsigned)h->daif_i);
  if (k == 6 && !h->entered && !(h->st_end & ST_RXO) && !(h->is_end & IS_RXO) && h->calls == 0) {
    printf("USRT_REC: %s RXO A37_finding=rx_backpressure_or_adp_refusal ack_while_unread=%d\n", V11, h->ack_in);
    na(V11, "U0 RXO: no RX overrun with 2 S bytes and no DATA read (A37), SPI 79 not fired");
    snprintf(w, sizeof(w), "handler U0 RXO: drained bytes in order from [73 74]");
    ck(V11, w, 1, (unsigned)in_order_subseq(h->buf, h->got, k_p6, 2));
    ck(V11, "handler U0 RXO: ADP ACK after the drain", 1, (unsigned)h->ack_late);
    return;
  }
  snprintf(w, sizeof(w), "handler U0 %s: entered via the vector (SPI %u)", ph, id);
  ck(V11, w, 1, (unsigned)h->entered);
  snprintf(w, sizeof(w), "handler U0 %s: no unexpected IAR id (last %d)", ph, h->unexp_id);
  ck(V11, w, 0, (unsigned)h->unexpected);
  snprintf(w, sizeof(w), "handler U0 %s: entries for one event", ph);
  ck(V11, w, 1, (unsigned)h->calls);
  snprintf(w, sizeof(w), "handler U0 %s: INTSTATUS bit seen at handler entry", ph);
  ck(V11, w, bit, h->is_entry & bit);
  if (k == 5) ck(V11, "handler U0 RX: DATA read in the handler = S byte 0x72", 0x72u, h->data);
  else printf("USRT_REC: %s RXO data_read_in_handler=0x%x\n", V11, (unsigned)h->data);
  snprintf(w, sizeof(w), "handler U0 %s: INTSTATUS bit 0 after the handler clear", ph);
  ck(V11, w, 0, h->is_after & bit);
  snprintf(w, sizeof(w), "handler U0 %s: INTSTATUS bit of the enabled source = 0 after return", ph);
  ck(V11, w, 0, h->is_end & en);
  snprintf(w, sizeof(w), "handler U0 %s: STATE[3:2] = 0 after return", ph);
  ck(V11, w, 0, h->st_end & (ST_TXO | ST_RXO));
  snprintf(w, sizeof(w), "handler U0 %s: SPI %u not pending after return", ph, id);
  ck(V11, w, 0, h->pnd);
  snprintf(w, sizeof(w), "handler U0 %s: SPI %u not active after return", ph, id);
  ck(V11, w, 0, h->act);
  snprintf(w, sizeof(w), "handler U0 %s: GICC_IAR spurious after return", ph);
  ck(V11, w, SPURIOUS_ID, h->iar);
  snprintf(w, sizeof(w), "handler U0 %s: no CPU abort", ph);
  ck(V11, w, 0, (unsigned)h->aborts);
  snprintf(w, sizeof(w), "handler U0 %s: ADP ACK", ph);
  ck(V11, w, 1, (unsigned)h->ack_late);
  printf("USRT_REC: %s inst=U0 signal=%s own_pend_after_iar=%u own_pend_after_clr=%u comb_pend_at_entry=%u\n",
         V12, (k == 5) ? "rxint" : "rxovrint", (unsigned)h->own_iar, (unsigned)h->own_clr, (unsigned)h->comb_entry);
  if (k == 6) printf("USRT_REC: %s RXO intstatus_after_state_w1c=0x%x (coupling)\n", V11, (unsigned)h->is_mid);
}

static void rep_p7(void)
{
  int k;
  ck(V10, "P7 ADP ACK before leaving the monitor (X)", 1, (unsigned)g_ack[7]);
  for (k = 0; k < p7_n; k++)
    printf("USRT_REC: %s P7 passthrough_byte[%d]=0x%02x\n", V10, k, (unsigned)p7_buf[k]);
  printf("USRT_REC: %s passthrough_outside_monitor=%u bytes=%d (adp.cmd sends \"pt\\n\" after X)\n", V10,
         (unsigned)(p7_n > 0), p7_n);
}

int main(void)
{
  uint32_t o_dct, o_cct, o_pmr, sv_en = 0;
  uint64_t daif0;
  int id, ok;

  UartStdOutInit();                  // same values as the boot code: CTRL=0x03, BAUDDIV=3
  g_tag = "MEGASOC_USRT_U0RX";
  daif0 = read_daif();
  disable_irq();
  tmr_start();
  mem_wr(MB_ACK, 0u);

  o_dct = rd32(GICD_BASE + GICD_CTLR_OFF);
  o_cct = rd32(GICC_BASE + GICC_CTLR_OFF);
  o_pmr = rd32(GICC_BASE + GICC_PMR_OFF);
  for (id = 76; id <= 80; id++) sv_en |= gicd_bit(GICD_ISENABLER_OFF, (unsigned)id) << (id - 76);
  for (id = 0; id < (int)MAX_IRQ_ID; id++) gic_install_handler((unsigned)id, &u0_irq);
  wr32(GICD_BASE + GICD_CTLR_OFF, o_dct | 1u);
  wr32(GICC_BASE + GICC_CTLR_OFF, o_cct | 1u);
  wr32(GICC_BASE + GICC_PMR_OFF, 0xFFu);

  // ---- ADP in monitor mode: no printf until P7 has its ACK ----
  run_p1();
  run_rxb(2, &p2, 2);
  run_rxb(3, &p3, 3);
  run_p4();
  run_handler(5, &p5);
  run_handler(6, &p6);
  run_p7();

  disable_irq();
  gic_u0_clear_all();
  for (id = 76; id <= 80; id++)
    if (sv_en & (1u << (id - 76))) gicd_set(GICD_ISENABLER_OFF, (unsigned)id);
  for (id = 0; id < (int)MAX_IRQ_ID; id++) gic_install_handler((unsigned)id, 0);
  wr32(GICC_BASE + GICC_PMR_OFF, o_pmr);
  wr32(GICC_BASE + GICC_CTLR_OFF, o_cct);
  wr32(GICD_BASE + GICD_CTLR_OFF, o_dct);
  ok = u0_restore();
  // ---- console free again ----
  printf("\nMegaSoC USRT0 RX via ADP S test, vplan %s %s %s %s %s %s\n", V10, V21, V6, VI, V11, V12);
  ck(V10, "U0 console restored (CTRL=0x03, BAUDDIV=3) before printing", 1, (unsigned)ok);
  rep_seq();
  rep_p1();
  rep_rxb(2, &p2, k_p2);
  rep_rxb(3, &p3, k_p3);
  rep_p4();
  rep_handler(5, &p5);
  rep_handler(6, &p6);
  rep_p7();

  tmr_restore();
  if (((daif0 >> 7) & 1u) == 0u) enable_irq();
  printf("MEGASOC_USRT_U0RX: errors %d\n", g_errors);
  if (g_errors == 0) TEST_PASS();
  else               TEST_FAIL();
  while (1) { }
  return 0;
}
