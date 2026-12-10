//==============================================================================
// usrt_reg_access_tests.c -- MegaSoC USRT register / bus-path tests, batch A
//
// Written 2026-11-25 by test-agent from verif/spec/megasoc_spec.md 5.15.2
// (register table, ID rows, U-A), 5.15.3 D1/D2/D6, 5.15.6 R1, 5.15.7 (bus
// error), 5.15.9 (reachability, register, error rows), 11 A34/A35/A39 and the
// contract usrt_programmers_model. USRT is a black box; no RTL read.
// No plusargs needed (G1/G2 stay inert).
//
// vplan:
//   MEGASOC-USRT-002  USRT1 POR reset values (read FIRST in main, before any
//                     USRT1 write): STATE[3:0]=0, CTRL[6:0]=0, INTSTATUS[3:0]=0,
//                     BAUDDIV[19:0]=0 asserted; full 32-bit values recorded.
//   MEGASOC-USRT-001  12 ID offsets x USRT0/USRT1: [7:0] asserted, no CPU abort
//                     asserted; [31:8] RECORDED; read time RECORDED (A39).
//   MEGASOC-USRT-004  USRT1 CTRL 0x7F, walking one b0..b6, 0x00 readback
//                     asserted; 0xFFFFFFFF readback and CTRL[6] presence RECORDED.
//                     (USRT0 half: batch B, USRT0 not reconfigured in batch A.)
//   MEGASOC-USRT-005  USRT1 BAUDDIV 0xFFFFF, 0xAAAAA, 0x55555, walking one
//                     b0..b19, 0x00010 readback asserted; 0xFFFFFFFF RECORDED.
//                     (USRT0 half: batch B.)
//   MEGASOC-USRT-006  INTSTATUS[0] cell only (TX byte, CTRL[2]=1): write 0
//                     keeps it, write 1 clears only it, STATE[1:0] read-only.
//                     Bits 1-3 / STATE[3:2]: usrt1_overrun_tests.
//   MEGASOC-USRT-018  reserved offsets 0x014,0x018,0x100,0x800,0xFCC read then
//                     write 0xA5A5A5A5, plus a write of ID offset 0xFE0, on
//                     USRT1 and USRT0. Asserted: every access completes (a hang
//                     = no TEST PASSED), USRT0 CTRL=0x03/BAUDDIV restored before
//                     any print. RECORDED: read data, CPU aborts (PSLVERR path),
//                     read time, snapshot change of CTRL/BAUDDIV/STATE/INT/IDs.
//                     USRT0 writes are justified: under U-A reserved writes are
//                     ignored; if one aliased CTRL/BAUDDIV/DATA it is undone
//                     (CTRL/BAUDDIV re-written, W1C) before the next print, and
//                     0xA5 is not the end-of-simulation byte 0x04.
//
// Expected logs/extdat_out.log: one byte 0x3A (USRT-006 cause), plus 0xA5 only
// if a reserved write aliases DATA (recorded finding).
// Knobs: none. Expected sim length: boot + < 1 ms.
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "sys_memory_map.h"
#include "usrt_common.h"

#define V1  "MEGASOC-USRT-001"
#define V2  "MEGASOC-USRT-002"
#define V4  "MEGASOC-USRT-004"
#define V5  "MEGASOC-USRT-005"
#define V6  "MEGASOC-USRT-006"
#define V18 "MEGASOC-USRT-018"

#define N_ID 12
static const unsigned long k_id_off[N_ID] = {
  0xFD0UL, 0xFD4UL, 0xFD8UL, 0xFDCUL, 0xFE0UL, 0xFE4UL, 0xFE8UL, 0xFECUL,
  0xFF0UL, 0xFF4UL, 0xFF8UL, 0xFFCUL };
static const char *k_id_name[N_ID] = {
  "PID4", "PID5", "PID6", "PID7", "PID0", "PID1", "PID2", "PID3",
  "CID0", "CID1", "CID2", "CID3" };
// spec 5.15.2 ID rows / 5.15.9 reachability row (CMSDK APB UART values)
static const uint32_t k_id_exp[N_ID] = {
  0x04u, 0x00u, 0x00u, 0x00u, 0x21u, 0xB8u, 0x1Bu, 0x00u,
  0x0Du, 0xF0u, 0x05u, 0xB1u };

#define N_RSVD 5
static const unsigned long k_rsvd[N_RSVD] = { 0x014UL, 0x018UL, 0x100UL, 0x800UL, 0xFCCUL };

#define N_SNAP 16
static const unsigned long k_snap[N_SNAP] = {
  U_CTRL, U_BAUD, U_STATE, U_INT,
  0xFD0UL, 0xFD4UL, 0xFD8UL, 0xFDCUL, 0xFE0UL, 0xFE4UL, 0xFE8UL, 0xFECUL,
  0xFF0UL, 0xFF4UL, 0xFF8UL, 0xFFCUL };

static void snap(int i, uint32_t *s)
{
  int k;
  for (k = 0; k < N_SNAP; k++) s[k] = u_rd(i, k_snap[k]);
}

// ---------------------------------------------------------------- USRT-002
static void t_reset(uint32_t st, uint32_t ct, uint32_t is, uint32_t bd)
{
  printf("USRT_REC: %s cause=por inst=usrt1 state=0x%08x ctrl=0x%08x intstatus=0x%08x bauddiv=0x%08x\n",
         V2, (unsigned)st, (unsigned)ct, (unsigned)is, (unsigned)bd);
  ck(V2, "U1 STATE[3:0] after POR", 0, st & ST_MASK);
  ck(V2, "U1 CTRL[6:0] after POR", 0, ct & CT_MASK);
  ck(V2, "U1 INTSTATUS[3:0] after POR", 0, is & IS_MASK);
  ck(V2, "U1 BAUDDIV[19:0] after POR", 0, bd & BAUD_MASK);
  printf("USRT_REC: %s upper_bits state=0x%x ctrl=0x%x intstatus=0x%x bauddiv=0x%x\n", V2,
         (unsigned)(st & ~ST_MASK), (unsigned)(ct & ~CT_MASK), (unsigned)(is & ~IS_MASK),
         (unsigned)(bd & ~BAUD_MASK));
}

// ---------------------------------------------------------------- USRT-001
static void t_id(int i)
{
  uint32_t v[N_ID], t0, dt;
  int k, a0 = g_abort_count;
  char w[64];

  t0 = tmr_now();
  for (k = 0; k < N_ID; k++) v[k] = u_rd(i, k_id_off[k]);
  dt = tmr_now() - t0;
  for (k = 0; k < N_ID; k++) {
    snprintf(w, sizeof(w), "%s %s 0x%03x [7:0]", U_NAME(i), k_id_name[k], (unsigned)k_id_off[k]);
    ck(V1, w, k_id_exp[k], v[k] & 0xFFu);
    printf("USRT_REC: %s inst=%s reg=%s val=0x%08x upper=0x%06x\n", V1, U_NAME(i), k_id_name[k],
           (unsigned)v[k], (unsigned)(v[k] >> 8));
  }
  snprintf(w, sizeof(w), "%s 12 ID reads complete without CPU abort", U_NAME(i));
  ck(V1, w, 0, (unsigned)(g_abort_count - a0));
  printf("USRT_REC: %s inst=%s id_read_pclk_total=%u (12 reads, incl. CPU/bus overhead)\n",
         V1, U_NAME(i), (unsigned)dt);
}

// ---------------------------------------------------------------- USRT-004
static void t_ctrl(void)
{
  static const uint32_t pat[9] = { 0x7Fu, 0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u, 0x00u };
  uint32_t r, r6 = 0;
  int k;
  char w[64];

  u1_quiesce();
  u_wr(1, U_BAUD, BAUD_USE);               // BAUDDIV programmed first, no DATA write
  for (k = 0; k < 9; k++) {
    u_wr(1, U_CTRL, pat[k]);
    r = u_rd(1, U_CTRL);
    if (pat[k] == 0x40u) r6 = r;
    snprintf(w, sizeof(w), "U1 CTRL write 0x%02x readback [6:0]", (unsigned)pat[k]);
    ck(V4, w, pat[k], r & CT_MASK);
  }
  printf("USRT_REC: %s inst=U1 ctrl6_present=%u (readback 0x%x after writing 0x40)\n",
         V4, (unsigned)((r6 >> 6) & 1u), (unsigned)r6);
  u_wr(1, U_CTRL, 0xFFFFFFFFu);
  r = u_rd(1, U_CTRL);
  u_wr(1, U_CTRL, 0u);
  printf("USRT_REC: %s inst=U1 ctrl_all_ones_readback=0x%08x upper[31:7]=0x%x\n",
         V4, (unsigned)r, (unsigned)(r >> 7));
  ck(V4, "U1 CTRL back to 0x00 after all-ones write", 0, u_rd(1, U_CTRL) & CT_MASK);
  u1_quiesce();
}

// ---------------------------------------------------------------- USRT-005
static void t_baud(void)
{
  uint32_t pat[24], r;
  int k, n = 0;
  char w[64];

  pat[n++] = 0xFFFFFu; pat[n++] = 0xAAAAAu; pat[n++] = 0x55555u;
  for (k = 0; k < 20; k++) pat[n++] = 1u << k;
  pat[n++] = 0x00010u;
  u1_quiesce();                             // CTRL=0: no TX/RX while BAUDDIV changes
  for (k = 0; k < n; k++) {
    u_wr(1, U_BAUD, pat[k]);
    r = u_rd(1, U_BAUD);
    snprintf(w, sizeof(w), "U1 BAUDDIV write 0x%05x readback [19:0]", (unsigned)pat[k]);
    ck(V5, w, pat[k], r & BAUD_MASK);
  }
  u_wr(1, U_BAUD, 0xFFFFFFFFu);
  r = u_rd(1, U_BAUD);
  printf("USRT_REC: %s inst=U1 bauddiv_all_ones_readback=0x%08x upper[31:20]=0x%x\n",
         V5, (unsigned)r, (unsigned)(r >> 20));
  u_wr(1, U_BAUD, BAUD_USE);
  ck(V5, "U1 BAUDDIV 0x10 after all-ones write", BAUD_USE, u_rd(1, U_BAUD) & BAUD_MASK);
}

// ---------------------------------------------------------------- USRT-006 (bit 0)
static void t_w1c_tx(void)
{
  uint32_t is0, st0, st1;
  int ok;

  u1_quiesce();
  u_wr(1, U_BAUD, BAUD_USE);
  u_wr(1, U_CTRL, CT_TXEN | CT_TXIE);
  u_wr(1, U_INT, IS_MASK);
  ck(V6, "U1 INTSTATUS = 0 before the TX byte", 0, u_rd(1, U_INT) & IS_MASK);
  ok = tx1(0x3Au);
  ck(V6, "U1 TX byte 0x3A written (TXFULL=0 in bound)", 1, (unsigned)ok);
  ok = ok && u_wait(1, U_STATE, ST_TXFULL, 0u, TX_WAIT);
  ok = ok && u_wait(1, U_INT, IS_TX, IS_TX, TX_WAIT);
  ck(V6, "U1 INTSTATUS[0] set by one TX byte with CTRL[2]=1", 1, (unsigned)ok);
  if (!ok) { fail(V6, "INTSTATUS[0] W1C checks skipped (bit never set)"); u1_quiesce(); return; }

  is0 = u_rd(1, U_INT);
  st0 = u_rd(1, U_STATE);
  u_wr(1, U_INT, 0u);                        // (a) write 0
  ck(V6, "U1 INTSTATUS[0] w0: INTSTATUS unchanged", is0 & IS_MASK, u_rd(1, U_INT) & IS_MASK);
  u_wr(1, U_STATE, ST_TXFULL | ST_RXFULL);   // (c) STATE[1:0] read-only
  st1 = u_rd(1, U_STATE);
  ck(V6, "U1 STATE[1:0] unchanged by a write of 0x3 (RO)", st0 & 0x3u, st1 & 0x3u);
  ck(V6, "U1 STATE[3:2] unchanged by a write of 0x3", st0 & 0xCu, st1 & 0xCu);
  u_wr(1, U_INT, IS_TX);                     // (b) write 1 to bit 0 only
  ck(V6, "U1 INTSTATUS[0] w1: only bit 0 cleared", is0 & IS_MASK & ~IS_TX, u_rd(1, U_INT) & IS_MASK);
  ck(V6, "U1 STATE unchanged by INTCLEAR[0]", st0 & 0xCu, u_rd(1, U_STATE) & 0xCu);
  printf("USRT_REC: %s inst=U1 bit=intstatus0 is_before=0x%x st_before=0x%x\n", V6,
         (unsigned)is0, (unsigned)st0);
  u1_quiesce();
}

// ---------------------------------------------------------------- USRT-018
static void t_rsvd(int i)
{
  uint32_t s1[N_SNAP], s2[N_SNAP], rd[N_RSVD], diff = 0, t0, dt_r, dt_c;
  uint32_t sv_ctrl = 0, sv_baud = 0, ct_after = 0, bd_after = 0;
  int ab_r[N_RSVD], ab_w[N_RSVD], ab_id, k, a0, restored = 0;
  char w[80];

  if (i == 1) {
    // Non-zero, idle programming so an alias write into CTRL/BAUDDIV is visible.
    u1_quiesce();
    u_wr(1, U_BAUD, 0x12345u);
    u_wr(1, U_CTRL, CT_TXIE | CT_RXIE | CT_TXOIE | CT_RXOIE);   // 0x3C: no TX/RX enable
  } else {
    // USRT0 is the console: no reprogramming; let the console byte in flight leave.
    (void)u_wait(0, U_STATE, ST_TXFULL, 0u, TX_WAIT);
    sv_ctrl = u_rd(0, U_CTRL);
    sv_baud = u_rd(0, U_BAUD);
  }
  snap(i, s1);

  // ---- no printf from here until the USRT0 restore below ----
  t0 = tmr_now();
  for (k = 0; k < 8; k++) (void)u_rd(i, 0x014UL);
  dt_r = tmr_now() - t0;
  t0 = tmr_now();
  for (k = 0; k < 8; k++) (void)u_rd(i, U_CTRL);
  dt_c = tmr_now() - t0;
  for (k = 0; k < N_RSVD; k++) {             // reads first
    a0 = g_abort_count;
    rd[k] = u_rd(i, k_rsvd[k]);
    ab_r[k] = g_abort_count - a0;
  }
  for (k = 0; k < N_RSVD; k++) {             // then writes
    a0 = g_abort_count;
    u_wr(i, k_rsvd[k], 0xA5A5A5A5u);
    ab_w[k] = g_abort_count - a0;
  }
  a0 = g_abort_count;
  u_wr(i, 0xFE0UL, 0xA5A5A5A5u);             // write to an ID (RO) offset
  ab_id = g_abort_count - a0;
  snap(i, s2);
  if (i == 0) {
    // Undo any alias effect before the console is used again.
    if ((s2[0] & CT_MASK) != (sv_ctrl & CT_MASK)) { u_wr(0, U_CTRL, sv_ctrl); restored |= 1; }
    if ((s2[1] & BAUD_MASK) != (sv_baud & BAUD_MASK)) { u_wr(0, U_BAUD, sv_baud); restored |= 2; }
    if (s2[2] & (ST_TXO | ST_RXO)) { u_wr(0, U_STATE, s2[2] & (ST_TXO | ST_RXO)); restored |= 4; }
    if ((s2[3] & IS_MASK) != (s1[3] & IS_MASK)) { u_wr(0, U_INT, (s2[3] & ~s1[3]) & IS_MASK); restored |= 8; }
    ct_after = u_rd(0, U_CTRL);
    bd_after = u_rd(0, U_BAUD);
  }
  // ---- printing allowed again ----

  for (k = 0; k < N_SNAP; k++) if (s1[k] != s2[k]) diff |= 1u << k;
  for (k = 0; k < N_RSVD; k++) {
    printf("USRT_REC: %s inst=%s off=0x%03x dir=read rdata=0x%08x cpu_abort=%d\n", V18, U_NAME(i),
           (unsigned)k_rsvd[k], (unsigned)rd[k], ab_r[k]);
    snprintf(w, sizeof(w), "%s read 0x%03x completed (abort recorded=%d)", U_NAME(i), (unsigned)k_rsvd[k], ab_r[k]);
    ck(V18, w, 1, 1);
  }
  for (k = 0; k < N_RSVD; k++) {
    printf("USRT_REC: %s inst=%s off=0x%03x dir=write wdata=0xa5a5a5a5 cpu_abort=%d\n", V18, U_NAME(i),
           (unsigned)k_rsvd[k], ab_w[k]);
    snprintf(w, sizeof(w), "%s write 0x%03x completed (abort recorded=%d)", U_NAME(i), (unsigned)k_rsvd[k], ab_w[k]);
    ck(V18, w, 1, 1);
  }
  printf("USRT_REC: %s inst=%s off=0xfe0 dir=write wdata=0xa5a5a5a5 cpu_abort=%d\n", V18, U_NAME(i), ab_id);
  snprintf(w, sizeof(w), "%s ID write 0xFE0 completed (abort recorded=%d)", U_NAME(i), ab_id);
  ck(V18, w, 1, 1);
  printf("USRT_REC: %s inst=%s rd8_pclk rsvd014=%u ctrl=%u (wait-state proxy, A39)\n", V18, U_NAME(i),
         (unsigned)dt_r, (unsigned)dt_c);
  printf("USRT_REC: %s inst=%s snapshot_changed=%u diff_mask=0x%04x (CTRL BAUD STATE INT PID4..CID3)\n",
         V18, U_NAME(i), diff ? 1u : 0u, (unsigned)diff);
  printf("USRT_REC: %s inst=%s ctrl 0x%x->0x%x baud 0x%x->0x%x state 0x%x->0x%x int 0x%x->0x%x pid0 0x%x->0x%x\n",
         V18, U_NAME(i), (unsigned)s1[0], (unsigned)s2[0], (unsigned)s1[1], (unsigned)s2[1],
         (unsigned)s1[2], (unsigned)s2[2], (unsigned)s1[3], (unsigned)s2[3], (unsigned)s1[8], (unsigned)s2[8]);
  if (i == 0) {
    printf("USRT_REC: %s inst=U0 restore_mask=0x%x (1 CTRL 2 BAUDDIV 4 STATE 8 INT)\n", V18, (unsigned)restored);
    ck(V18, "U0 CTRL = 0x03 before the next print", 0x03u, ct_after & CT_MASK);
    ck(V18, "U0 BAUDDIV = boot value before the next print", sv_baud & BAUD_MASK, bd_after & BAUD_MASK);
  } else {
    u1_quiesce();
  }
}

int main(void)
{
  uint32_t r_st, r_ct, r_is, r_bd, a_total;

  // MEGASOC-USRT-002: the very first USRT1 accesses of the program are these
  // reads (boot code writes only USRT0, spec 5.15.2 / 5.15.6 R1).
  r_st = rd32(U1_BASE + U_STATE);
  r_ct = rd32(U1_BASE + U_CTRL);
  r_is = rd32(U1_BASE + U_INT);
  r_bd = rd32(U1_BASE + U_BAUD);

  UartStdOutInit();
  g_tag = "MEGASOC_USRT_REG";
  printf("MegaSoC USRT register/bus test, vplan %s %s %s %s %s %s\n", V1, V2, V4, V5, V6, V18);
  tmr_start();

  t_reset(r_st, r_ct, r_is, r_bd);
  t_id(1);
  t_id(0);
  t_ctrl();
  t_baud();
  t_w1c_tx();
  t_rsvd(1);
  t_rsvd(0);

  // Leave USRT1 at its reset values.
  u1_quiesce();
  u_wr(1, U_BAUD, 0u);
  tmr_restore();
  a_total = (uint32_t)g_abort_count;
  printf("USRT_REC: %s total_cpu_aborts=%u\n", V18, (unsigned)a_total);
  printf("MEGASOC_USRT_REG: errors %d\n", g_errors);
  if (g_errors == 0) TEST_PASS();
  else               TEST_FAIL();
  while (1) { }
  return 0;
}
