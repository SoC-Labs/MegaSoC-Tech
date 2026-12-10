//==============================================================================
// usrt1_overrun_tests.c -- MegaSoC USRT1 TX overrun under a ch1 stall (G2) and
//                          RX overrun / backpressure with RX bursts (G1), plus
//                          the W1C cells of INTSTATUS[3:0] / STATE[3:2], batch A
//
// Written 2026-11-25 by test-agent from verif/spec/megasoc_spec.md 5.15.2
// (STATE, INTSTATUS rows), 5.15.3 D3/D4/D5, 5.15.7 (protocol errors), 5.15.9
// (register, interrupt_closed_loop, error rows; bench gaps G1/G2), 11 A34,
// A36, A37, A38, the contract usrt_programmers_model and BENCH.md "USRT bench
// support". USRT is a black box; no RTL read.
//
// Plusargs (manifest run line):
//   +USRT1_RX_FILE=$SOCLABS_MEGASOC_TECH_DIR/software/src/usrt1_overrun_tests/usrt1_ovr_rx.hex
//   +USRT1_RX_TRIGGER=A5 +USRT1_RX_BURST=1
//   +EXTIO_CH1_STALL_TRIGGER=C3 +EXTIO_CH1_STALL_CYCLES=20000 +EXTIO_CH1_LOG
// RX bursts: with BURST=1 the stim's credits add up, so k back-to-back 0xA5
// writes release k bytes back to back with no DATA read in between. This is
// the same stimulus as BURST=k and lets one plusarg set serve single-byte and
// burst phases (the stim's "trigger seen #k credits c" lines show it).
//
// Phases (USRT1, BAUDDIV=0x10, RX file bytes in brackets):
//  P1 TXO#1  CTRL=0x3F. Write 0xC3 (80 us stall), then 0x11.. reading STATE /
//            INTSTATUS after each write; the first write made with TXFULL=1 is
//            the overrun write (last write). W1C cell via STATE[2].
//  P2 RXB2   CTRL=0x3F. 2 syncs, no DATA read [31 32]. W1C cell via INTSTATUS[3].
//  P3 RXB3   CTRL=0x3F. 3 syncs, no DATA read [41 42 43]. W1C cell via STATE[3].
//  P4 TXO#2  CTRL=0x3F. As P1 with 0x21... W1C cell via INTSTATUS[2].
//  P5 INT01  CTRL=0x3F. 1 sync [51]: INTSTATUS[0] (TX) and [1] (RX) set; W1C
//            cells for bits 0 and 1 before DATA is read; then DATA = 0x51.
//  P6 TXO#3  CTRL=0x01 (CTRL[4]=0). As P1 with 0xE1... RECORD only (A38).
//  P7 RXB2'  CTRL=0x03 (CTRL[5]=0). 2 syncs [61 62]. RECORD only (A38).
//  P8 RXEN0  CTRL=0x01 (RX_EN=0). 1 sync [71]; RECORD whether the byte is
//            taken, held until RX_EN=1, or dropped (A37).
//  P9 ALIVE  CTRL=0x03. 1 sync [7A]; RX link still delivers (no hang).
//
// vplan:
//   MEGASOC-USRT-019 (P1/P4) Asserted: the stall trigger leaves the USRT; a
//     write is made while STATE.TXFULL=1; TXFULL clears after the stall (no
//     hang); IF STATE[2] sets: INTSTATUS[2]=1 (CTRL[4]=1) and both clear by
//     W1C. If no write while TXFULL=1 sets STATE[2], that is an A36 finding:
//     RESULT=NA + USRT_REC (vplan: spec question, not a design bug).
//     RECORDED: tx_depth (writes accepted before TXFULL), STATE/INTSTATUS after
//     each write, TXFULL hold time, DATA write with CTRL[0]=0 (P6 tail), bytes
//     after release (offline: [EXTIO_STALL] ch1 beat lines / extdat_out.log).
//   MEGASOC-USRT-020 (P2/P3) Asserted, one of two outcomes per burst:
//     (a) STATE[3]=1 -> INTSTATUS[3]=1 (CTRL[5]=1) and both clear by W1C; or
//     (b) STATE[3]=0 -> after DATA reads every byte of the burst arrives in
//     order and STATE[3] stays 0. Neither = FAIL. RECORDED: rx_outcome, DATA
//     after overrun, bytes drained; bench-side inbound tready = the stim's
//     "sent ... wait_cycles" lines (offline). Also P5/P9: the next file byte
//     still arrives in order after the burst phases.
//   MEGASOC-USRT-006 W1C cells on USRT1: INTSTATUS[0] (P5), [1] (P5), [2] (P4),
//     [3] (P2), STATE[2] (P1), STATE[3] (P3): write 0 keeps, write 1 clears only
//     its own bit, STATE[1:0] unchanged by writes. Coupling STATE<->INTSTATUS
//     RECORDED. Cells whose overrun is not reachable (A36/A37) are RESULT=NA.
//   MEGASOC-USRT-012 (P6/P7) RECORD only: whether STATE[2]/[3] set with
//     CTRL[4]/[5]=0.
//
// Knobs: none. Expected sim length: boot + ~1.5 ms (3 stalls of 80 us).
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "sys_memory_map.h"
#include "usrt_common.h"

#define V6  "MEGASOC-USRT-006"
#define V12 "MEGASOC-USRT-012"
#define V19 "MEGASOC-USRT-019"
#define V20 "MEGASOC-USRT-020"

#define CT_ALL (CT_TXEN | CT_RXEN | CT_TXIE | CT_RXIE | CT_TXOIE | CT_RXOIE)   // 0x3F
#define DRAIN_SETTLE 50000u      // 500 us: a byte held in the link after a DATA read

static int g_tx_dead, g_rx_dead;

static const uint8_t k_b2[2]  = { 0x31, 0x32 };
static const uint8_t k_b3[3]  = { 0x41, 0x42, 0x43 };
static const uint8_t k_b2n[2] = { 0x61, 0x62 };

static const char *bitname(unsigned long reg, uint32_t b)
{
  if (reg == U_STATE) return (b == ST_TXO) ? "STATE[2]" : "STATE[3]";
  return (b == IS_TXO) ? "INTSTATUS[2]" : "INTSTATUS[3]";
}

// MEGASOC-USRT-006 cell for overrun bit b (0x4 or 0x8) cleared first through
// 'reg', then the coupling to the other register is recorded and both are
// made clear (019/020: "both clear with a W1C").
static void w1c_ovr(const char *vid, unsigned long reg, uint32_t b)
{
  unsigned long oth = (reg == U_STATE) ? U_INT : U_STATE;
  uint32_t r0, o0, r1, o1;
  char w[96];

  r0 = u_rd(1, reg) & 0xFu;
  o0 = u_rd(1, oth) & 0xFu;
  u_wr(1, reg, 0u);                                          // (a)
  r1 = u_rd(1, reg) & 0xFu;
  snprintf(w, sizeof(w), "U1 %s w0: register unchanged", bitname(reg, b));
  ck(V6, w, r0, r1);
  if (reg == U_STATE) {                                      // (c)
    u_wr(1, U_STATE, ST_TXFULL | ST_RXFULL);
    snprintf(w, sizeof(w), "U1 STATE write 0x3 (RO [1:0]) with %s set: unchanged", bitname(reg, b));
    ck(V6, w, r0, u_rd(1, U_STATE) & 0xFu);
  }
  u_wr(1, reg, b);                                           // (b)
  r1 = u_rd(1, reg) & 0xFu;
  o1 = u_rd(1, oth) & 0xFu;
  snprintf(w, sizeof(w), "U1 %s w1: only its own bit cleared", bitname(reg, b));
  ck(V6, w, r0 & ~b, r1);
  printf("USRT_REC: %s inst=U1 cell=%s reg_before=0x%x reg_after=0x%x other_before=0x%x other_after=0x%x"
         " coupled=%u\n", V6, bitname(reg, b), (unsigned)r0, (unsigned)r1, (unsigned)o0, (unsigned)o1,
         (unsigned)(((o0 & b) != 0u) && ((o1 & b) == 0u)));
  if (o1 & b) u_wr(1, oth, b);
  snprintf(w, sizeof(w), "U1 STATE[%u] and INTSTATUS[%u] both clear after W1C",
           (b == ST_TXO) ? 2u : 3u, (b == ST_TXO) ? 2u : 3u);
  ck(vid, w, 0, (u_rd(1, U_STATE) | u_rd(1, U_INT)) & b);
}

// ---------------------------------------------------------------- TX overrun
// mode: 0 = P1 (W1C via STATE), 1 = P4 (W1C via INTSTATUS), 2 = P6 (CTRL[4]=0, record)
static void p_txo(int mode, uint32_t base)
{
  txo_t r;
  uint32_t ctrl = (mode == 2) ? CT_TXEN : CT_ALL, st, is, t0, hold, st_last, is_last;
  int k, ok;
  const char *lbl = (mode == 0) ? "TXO#1" : (mode == 1) ? "TXO#2" : "TXO#3";
  char w[96];

  if (g_tx_dead) { fail(V19, "TX overrun phase skipped (USRT1 TX link dead)"); return; }
  u1_quiesce();
  u_wr(1, U_BAUD, BAUD_USE);
  u_wr(1, U_CTRL, ctrl);
  u_wr(1, U_INT, IS_MASK);
  txo_stim(base, &r);
  t0 = tmr_now();
  ok = u_wait(1, U_STATE, ST_TXFULL, 0u, TX_WAIT);
  hold = tmr_now() - t0;
  st = u_rd(1, U_STATE);
  is = u_rd(1, U_INT);

  printf("USRT_REC: %s %s ctrl=0x%02x tx_depth=%d writes=%d ovr_write=%d txfull_hold_after_last_write_pclk=%u\n",
         V19, lbl, (unsigned)ctrl, r.n_before, r.n_writes, r.ovr_write, (unsigned)hold);
  for (k = 0; k < r.n_writes; k++)
    printf("USRT_REC: %s %s write[%d]=0x%02x state_after=0x%x intstatus_after=0x%x\n", V19, lbl, k,
           (unsigned)((base + (uint32_t)k) & 0xFFu), (unsigned)r.st_after[k], (unsigned)r.is_after[k]);

  if (mode == 2) {
    if (ck(V19, "TXO#3 stall trigger 0xC3 written and left the USRT", 1, (unsigned)r.ok_trig)) {
      g_tx_dead = 1; u1_quiesce(); return;
    }
    st_last = r.n_writes ? r.st_after[r.n_writes - 1] : 0u;
    is_last = r.n_writes ? r.is_after[r.n_writes - 1] : 0u;
    printf("USRT_REC: %s inst=U1 txo_state2_with_ctrl4_0=%u txo_intstatus2_with_ctrl4_0=%u (after stall: st=0x%x is=0x%x)\n",
           V12, (unsigned)(((st_last | st) & ST_TXO) != 0u), (unsigned)(((is_last | is) & IS_TXO) != 0u),
           (unsigned)st, (unsigned)is);
    ck(V19, "TXO#3 (CTRL[4]=0) TXFULL clears after the stall", 1, (unsigned)ok);
    // DATA write with CTRL[0]=0 (A36 record): byte 0x7E, TX disabled.
    u_wr(1, U_STATE, ST_TXO | ST_RXO);
    u_wr(1, U_INT, IS_MASK);
    u_wr(1, U_CTRL, 0u);
    u_wr(1, U_DATA, 0x7Eu);
    delay_cyc(SETTLE);
    st = u_rd(1, U_STATE);
    u_wr(1, U_CTRL, CT_TXEN);
    ok = u_wait(1, U_STATE, ST_TXFULL, 0u, TX_WAIT);
    printf("USRT_REC: %s write_with_txen0 byte=0x7e state_txen0=0x%x txfull_clear_on_txen1=%d"
           " (see extdat_out.log after 0x%02x..)\n", V19, (unsigned)st, ok, (unsigned)(base & 0xFFu));
    ck(V19, "TXFULL clears after TX_EN=1 following a write with TX_EN=0", 1, (unsigned)ok);
    u1_quiesce();
    return;
  }

  snprintf(w, sizeof(w), "%s stall trigger 0xC3 written and left the USRT", lbl);
  if (ck(V19, w, 1, (unsigned)r.ok_trig)) { g_tx_dead = 1; u1_quiesce(); return; }
  snprintf(w, sizeof(w), "%s a DATA write was made while STATE.TXFULL=1 (stall held)", lbl);
  ck(V19, w, 1, (unsigned)r.ovr_write);
  snprintf(w, sizeof(w), "%s TXFULL clears after the stall (no hang)", lbl);
  if (ck(V19, w, 1, (unsigned)ok)) g_tx_dead = 1;
  delay_cyc(2000u);

  if (!r.ovr_write) {
    na(V6, "TX overrun W1C cell (no write while TXFULL=1)");
    u1_quiesce();
    return;
  }
  st_last = r.st_after[r.n_writes - 1];
  if (!((st | st_last) & ST_TXO)) {
    printf("USRT_REC: %s %s A36_finding=no_txo_on_write_while_txfull state_after_ovr_write=0x%x now=0x%x\n",
           V19, lbl, (unsigned)st_last, (unsigned)st);
    na(V19, "STATE[2] not set by a write while TXFULL=1: A36 finding, spec question");
    na(V6, (mode == 0) ? "STATE[2] W1C cell (TXO not set, A36)" : "INTSTATUS[2] W1C cell (TXO not set, A36)");
    u1_quiesce();
    return;
  }
  snprintf(w, sizeof(w), "%s STATE[2]=1 after the write while TXFULL=1 (still set)", lbl);
  ck(V19, w, ST_TXO, st & ST_TXO);
  snprintf(w, sizeof(w), "%s INTSTATUS[2]=1 with STATE[2]=1 and CTRL[4]=1", lbl);
  ck(V19, w, IS_TXO, is & IS_TXO);
  w1c_ovr(V19, (mode == 0) ? U_STATE : U_INT, ST_TXO);
  // P1 keeps INTSTATUS[0]/[1] etc. for later cells; only the overrun bits are touched.
}

// ---------------------------------------------------------------- RX bursts
// mode: 0 = P2 (W1C via INTSTATUS), 1 = P3 (W1C via STATE), 2 = P7 (CTRL[5]=0, record)
static void p_rxb(int mode, int n, const uint8_t *exp)
{
  uint32_t ctrl = (mode == 2) ? (CT_TXEN | CT_RXEN) : CT_ALL, st, is;
  uint8_t buf[8];
  int k, got = 0, mism = 0;
  const char *lbl = (mode == 0) ? "RXB2" : (mode == 1) ? "RXB3" : "RXB2_ctrl5_0";
  char w[96];

  if (g_tx_dead || g_rx_dead) { fail(V20, "RX burst phase skipped (USRT1 link dead)"); return; }
  if (u_rd(1, U_STATE) & ST_RXFULL) { (void)u1_drain(buf, 8, SETTLE); }
  u_wr(1, U_STATE, ST_TXO | ST_RXO);
  u_wr(1, U_INT, IS_TXO | IS_RXO);
  u_wr(1, U_BAUD, BAUD_USE);
  u_wr(1, U_CTRL, ctrl);
  for (k = 0; k < n; k++)
    if (!tx1(RX_TRIG)) { g_tx_dead = 1; fail(V20, "sync byte not written (TXFULL stuck)"); return; }
  if (!u_wait(1, U_STATE, ST_RXFULL, ST_RXFULL, RX_WAIT)) {
    g_rx_dead = 1;
    snprintf(w, sizeof(w), "%s no RX byte after %d syncs (RXFULL never 1)", lbl, n);
    fail(V20, w);
    return;
  }
  delay_cyc(SETTLE);                   // let byte 2..n arrive or be held off
  st = u_rd(1, U_STATE);
  is = u_rd(1, U_INT);
  printf("USRT_REC: %s %s ctrl=0x%02x syncs=%d state=0x%x intstatus=0x%x (no DATA read yet)\n",
         V20, lbl, (unsigned)ctrl, n, (unsigned)st, (unsigned)is);

  if (mode == 2) {
    printf("USRT_REC: %s inst=U1 rxo_state3_with_ctrl5_0=%u rxo_intstatus3_with_ctrl5_0=%u\n", V12,
           (unsigned)((st & ST_RXO) != 0u), (unsigned)((is & IS_RXO) != 0u));
    u_wr(1, U_STATE, ST_RXO);
    u_wr(1, U_INT, IS_RXO);
    got = u1_drain(buf, 8, DRAIN_SETTLE);
    for (k = 0; k < got; k++) printf("USRT_REC: %s %s drained[%d]=0x%02x\n", V20, lbl, k, (unsigned)buf[k]);
    ck(V20, "RXB2_ctrl5_0 STATE[3] and INTSTATUS[3] clear after W1C", 0,
       (u_rd(1, U_STATE) | u_rd(1, U_INT)) & ST_RXO);
    return;
  }

  if (st & ST_RXO) {
    // Outcome (a): overrun.
    printf("USRT_REC: %s %s rx_outcome=a_overrun\n", V20, lbl);
    snprintf(w, sizeof(w), "%s (a) INTSTATUS[3]=1 with STATE[3]=1 and CTRL[5]=1", lbl);
    ck(V20, w, IS_RXO, is & IS_RXO);
    w1c_ovr(V20, (mode == 0) ? U_INT : U_STATE, ST_RXO);
    got = u1_drain(buf, 8, DRAIN_SETTLE);
    printf("USRT_REC: %s %s data_after_overrun=0x%02x drained=%d\n", V20, lbl,
           got ? (unsigned)buf[0] : 0x100u, got);
    for (k = 0; k < got; k++) printf("USRT_REC: %s %s drained[%d]=0x%02x\n", V20, lbl, k, (unsigned)buf[k]);
    snprintf(w, sizeof(w), "%s (a) STATE[3] stays clear after the drain", lbl);
    ck(V20, w, 0, u_rd(1, U_STATE) & ST_RXO);
  } else {
    // Outcome (b) candidate: backpressure, every byte must arrive in order.
    printf("USRT_REC: %s %s rx_outcome=b_backpressure_candidate\n", V20, lbl);
    got = u1_drain(buf, 8, DRAIN_SETTLE);
    for (k = 0; k < got; k++) {
      printf("USRT_REC: %s %s read[%d]=0x%02x exp 0x%02x\n", V20, lbl, k, (unsigned)buf[k],
             (k < n) ? (unsigned)exp[k] : 0x100u);
      if (k >= n || buf[k] != exp[k]) mism++;
    }
    snprintf(w, sizeof(w), "%s (b) bytes received after DATA reads", lbl);
    ck(V20, w, (unsigned)n, (unsigned)got);
    snprintf(w, sizeof(w), "%s (b) bytes in order, none missing or duplicated (mismatches)", lbl);
    ck(V20, w, 0, (unsigned)mism);
    snprintf(w, sizeof(w), "%s (b) STATE[3] stays 0", lbl);
    ck(V20, w, 0, u_rd(1, U_STATE) & ST_RXO);
    na(V6, (mode == 0) ? "INTSTATUS[3] W1C cell (RX backpressure, no overrun, A37)"
                       : "STATE[3] W1C cell (RX backpressure, no overrun, A37)");
  }
}

// ---------------------------------------------------------------- P5 INTSTATUS[0]/[1]
static void p_int01(void)
{
  uint32_t is0, v;
  int ok_rx, ok_tx;
  uint8_t buf[8];

  if (g_tx_dead || g_rx_dead) { fail(V6, "INTSTATUS[0]/[1] W1C phase skipped (link dead)"); return; }
  if (u_rd(1, U_STATE) & ST_RXFULL) (void)u1_drain(buf, 8, SETTLE);
  u_wr(1, U_CTRL, CT_ALL);
  u_wr(1, U_STATE, ST_TXO | ST_RXO);
  u_wr(1, U_INT, IS_MASK);
  ck(V6, "U1 INTSTATUS = 0 before the INTSTATUS[0]/[1] phase", 0, u_rd(1, U_INT) & IS_MASK);
  if (!tx1(RX_TRIG)) { g_tx_dead = 1; fail(V6, "sync byte not written (TXFULL stuck)"); return; }
  ok_rx = u_wait(1, U_STATE, ST_RXFULL, ST_RXFULL, RX_WAIT);
  if (!ok_rx) { g_rx_dead = 1; fail(V6, "no RX byte for the INTSTATUS[1] cell"); return; }
  ok_rx = u_wait(1, U_INT, IS_RX, IS_RX, SETTLE);
  ok_tx = u_wait(1, U_INT, IS_TX, IS_TX, SETTLE);
  ck(V6, "U1 INTSTATUS[1] set by one RX byte with CTRL[3]=1 (DATA not read)", 1, (unsigned)ok_rx);
  ck(V6, "U1 INTSTATUS[0] set by one TX byte with CTRL[2]=1", 1, (unsigned)ok_tx);
  is0 = u_rd(1, U_INT) & IS_MASK;
  if (ok_rx && ok_tx) {
    u_wr(1, U_INT, 0u);
    ck(V6, "U1 INTSTATUS[1:0] w0: INTSTATUS unchanged", is0, u_rd(1, U_INT) & IS_MASK);
    u_wr(1, U_INT, IS_TX);
    ck(V6, "U1 INTSTATUS[0] w1: only bit 0 cleared (bit 1 kept)", is0 & ~IS_TX, u_rd(1, U_INT) & IS_MASK);
    u_wr(1, U_INT, IS_RX);
    ck(V6, "U1 INTSTATUS[1] w1: only bit 1 cleared (RXFULL=1)", is0 & ~(IS_TX | IS_RX), u_rd(1, U_INT) & IS_MASK);
    ck(V6, "U1 STATE[1] RXFULL unchanged by the INTCLEAR writes", ST_RXFULL, u_rd(1, U_STATE) & ST_RXFULL);
  }
  v = u_rd(1, U_DATA) & 0xFFu;
  ck(V20, "next file byte 0x51 arrives in order after the burst phases", 0x51u, v);
  printf("USRT_REC: %s inst=U1 cell=intstatus01 is_before=0x%x intstatus_after_data_read=0x%x\n", V6,
         (unsigned)is0, (unsigned)(u_rd(1, U_INT) & IS_MASK));
  u_wr(1, U_INT, IS_MASK);
}

// ---------------------------------------------------------------- P8 / P9
static void p_rxen0_alive(void)
{
  uint32_t st0, st1, v0 = 0x100u, v1 = 0x100u;
  int taken0, held, ok;
  uint8_t buf[8];

  if (g_tx_dead || g_rx_dead) { fail(V20, "RX_EN=0 / alive phases skipped (link dead)"); return; }
  if (u_rd(1, U_STATE) & ST_RXFULL) (void)u1_drain(buf, 8, SETTLE);
  u_wr(1, U_STATE, ST_TXO | ST_RXO);
  u_wr(1, U_INT, IS_MASK);
  u_wr(1, U_CTRL, CT_TXEN);                       // RX_EN=0
  if (!tx1(RX_TRIG)) { g_tx_dead = 1; fail(V20, "sync byte not written (TXFULL stuck)"); return; }
  delay_cyc(SETTLE);
  st0 = u_rd(1, U_STATE);
  taken0 = (st0 & ST_RXFULL) != 0u;
  if (taken0) v0 = u_rd(1, U_DATA) & 0xFFu;
  u_wr(1, U_CTRL, CT_TXEN | CT_RXEN);
  held = u_wait(1, U_STATE, ST_RXFULL, ST_RXFULL, DRAIN_SETTLE);
  if (held) v1 = u_rd(1, U_DATA) & 0xFFu;
  st1 = u_rd(1, U_STATE);
  printf("USRT_REC: %s rx_en0_behaviour=%s state_rxen0=0x%x data_rxen0=0x%x data_after_enable=0x%x state_end=0x%x\n",
         V20, taken0 ? "accepted_while_disabled" : (held ? "held_until_enable" : "dropped"),
         (unsigned)st0, (unsigned)v0, (unsigned)v1, (unsigned)st1);

  // P9: link alive.
  if (!tx1(RX_TRIG)) { g_tx_dead = 1; fail(V20, "sync byte not written (TXFULL stuck)"); return; }
  ok = u_wait(1, U_STATE, ST_RXFULL, ST_RXFULL, RX_WAIT);
  ck(V20, "RX link still delivers a byte after the RX_EN=0 phase (no hang)", 1, (unsigned)ok);
  if (ok) {
    v1 = u_rd(1, U_DATA) & 0xFFu;
    printf("USRT_REC: %s alive_byte=0x%02x (file 0x7a; 0x71 = RX_EN=0 byte delivered late)\n", V20, (unsigned)v1);
  }
}

int main(void)
{
  UartStdOutInit();
  g_tag = "MEGASOC_USRT_OVR";
  printf("MegaSoC USRT1 overrun test, vplan %s %s %s %s\n", V19, V20, V6, V12);
  tmr_start();
  u1_quiesce();
  u_wr(1, U_BAUD, BAUD_USE);

  p_txo(0, 0x11u);               // P1
  p_rxb(0, 2, k_b2);             // P2
  p_rxb(1, 3, k_b3);             // P3
  p_txo(1, 0x21u);               // P4
  p_int01();                     // P5
  p_txo(2, 0xE1u);               // P6 (+ write with TX_EN=0)
  p_rxb(2, 2, k_b2n);            // P7
  p_rxen0_alive();               // P8, P9

  u1_quiesce();
  u_wr(1, U_BAUD, 0u);
  tmr_restore();
  printf("MEGASOC_USRT_OVR: errors %d\n", g_errors);
  if (g_errors == 0) TEST_PASS();
  else               TEST_FAIL();
  while (1) { }
  return 0;
}
