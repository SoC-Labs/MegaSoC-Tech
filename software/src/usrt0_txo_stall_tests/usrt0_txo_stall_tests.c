//==============================================================================
// usrt0_txo_stall_tests.c -- MegaSoC USRT0 (console) TX overrun under a bounded
//                            EXTIO ch0 outbound stall (G2): polled SPI 78/80,
//                            real handler SPI 78, W1C cells, batch B
//
// Written 2026-11-25 by test-agent from verif/spec/megasoc_spec.md 5.15.2
// (STATE/INTSTATUS rows), 5.15.3 D3/D5, 5.15.5, 5.15.7 (protocol errors),
// 5.15.9 (error, interrupt_closed_loop rows, bench gap G2), 11 A36/A38, the
// contract usrt_programmers_model and BENCH.md "USRT bench support"
// (megasoc_extio_sink_stall ch0). USRT/ADP/EXTIO are black boxes; no RTL read.
//
// Plusargs (manifest run line):
//   +EXTIO_CH0_STALL_TRIGGER=01 +EXTIO_CH0_STALL_CYCLES=200000 +EXTIO_CH0_LOG
// Trigger byte 0x01: the ch0 outbound stream carries the boot text, the ADP
// banner " 0x50c1ab04\n", ADP responses (none here: adp.cmd is empty) and this
// program's printf text. All of those are printable ASCII plus CR/LF, so 0x01
// is seen only when this program writes it to USRT0 DATA (BENCH.md also
// suggests 01). 200000 COM_CLK = 800 us per stall (batch A: 20000 was too
// short for the cold first loop). Each phase writes 0x01 straight to DATA,
// waits until it has left USRT0 plus 20 us, then writes console letters while
// reading STATE before and STATE/INTSTATUS after each write; the first write
// made while STATE.TXFULL=1 is the overrun write (last write, <= 64 writes).
// No printf from the trigger until TXFULL=0 after the stall and u0_restore()
// has put back CTRL=0x03 / BAUDDIV=3 (read back, asserted). 0x04 never sent.
//
// Phases:
//  P1 CTRL=0x13 polled: SPI 78 + 80 enabled (PSTATE.I masked). W1C via STATE[2].
//  P2 CTRL=0x13 real handler, SPI 78 alone.
//  P3 CTRL=0x13 polled, W1C via INTSTATUS[2].
//  P4 CTRL=0x03 (CTRL[4]=0) RECORD only (A38).
//
// vplan:
//   MEGASOC-USRT-019 (U0 half) ASSERTED: trigger leaves USRT0; a write is made
//     while TXFULL=1; TXFULL clears after the stall; IF STATE[2] sets:
//     INTSTATUS[2]=1 (CTRL[4]=1) and both clear by W1C. No STATE[2] on a write
//     while TXFULL=1 = A36 finding: RESULT=NA + USRT_REC (spec question).
//     RECORDED: tx_depth, STATE/INTSTATUS per write, TXFULL hold, bytes after
//     release (offline: "[EXTIO_STALL] ch0 beat" lines). DATA write with
//     CTRL[0]=0 is NOT done on USRT0 (it would redirect printf to UART0;
//     covered on USRT1 by usrt1_overrun_tests).
//   MEGASOC-IRQ-005 (U0 TXO): SPI 78 and COMB 80 pending, INTCLEAR[2] alone
//     de-pends SPI 78 (P1).
//   MEGASOC-USRT-006 U0 cells STATE[2] (P1) and INTSTATUS[2] (P3): write 0
//     keeps, write 1 clears only its own bit, STATE[1:0] RO; coupling RECORDED.
//   MEGASOC-USRT-011 (U0 TXO, P2) handler checks as batch A.
//   MEGASOC-USRT-012 RECORDED: TXOVRINT level, COMB with TXO, STATE[2] with
//     CTRL[4]=0 (P4).
// Expected sim length: boot + ~4 ms (4 stalls of 800 us).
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
#define V11 "MEGASOC-USRT-011"
#define V12 "MEGASOC-USRT-012"
#define V19 "MEGASOC-USRT-019"
#define VI  "MEGASOC-IRQ-005"

#define CH0_TRIG    0x01u
#define U0_MAXW     64
#define MAX_IRQ_ID  512u
#define RUNAWAY     20
#define CT_TXO_SET  (CT_TXEN | CT_RXEN | CT_TXOIE)   // 0x13

typedef struct {
  int ok_trig, n_before, ovr_write, n_writes, txfull_clear, p78, p80, lvl78, d78, d80;
  uint32_t hold, st_after[U0_MAXW], is_after[U0_MAXW], st, is;
  uint32_t c_r0, c_r_w0, c_st_ro, c_r_w1, c_o0, c_o1, both_after;
} u0txo_t;

static int g_dead;

// Trigger + writes until one is made with TXFULL=1. No printf inside.
static void u0_txo_stim(uint32_t base, u0txo_t *r)
{
  int k;
  r->ok_trig = 0; r->n_before = 0; r->ovr_write = 0; r->n_writes = 0;
  if (!tx0(CH0_TRIG)) return;
  if (!u_wait(0, U_STATE, ST_TXFULL, 0u, TX_WAIT)) return;
  r->ok_trig = 1;
  delay_cyc(2000u);            // 20 us: trigger through ADP + EXTIO, stall running (800 us)
  for (k = 0; k < U0_MAXW; k++) {
    uint32_t st_b = u_rd(0, U_STATE);
    u_wr(0, U_DATA, base + (uint32_t)(k % 26));
    r->st_after[k] = u_rd(0, U_STATE);
    r->is_after[k] = u_rd(0, U_INT);
    r->n_writes = k + 1;
    if (st_b & ST_TXFULL) { r->ovr_write = 1; r->n_before = k; return; }
  }
  r->n_before = U0_MAXW;
}

// W1C cell for STATE[2] (via_state=1) or INTSTATUS[2], stored for the report.
static void w1c_cell(int via_state, u0txo_t *r)
{
  unsigned long reg = via_state ? U_STATE : U_INT, oth = via_state ? U_INT : U_STATE;
  r->c_r0 = u_rd(0, reg) & 0xFu;
  r->c_o0 = u_rd(0, oth) & 0xFu;
  u_wr(0, reg, 0u);
  r->c_r_w0 = u_rd(0, reg) & 0xFu;
  if (via_state) { u_wr(0, U_STATE, ST_TXFULL | ST_RXFULL); r->c_st_ro = u_rd(0, U_STATE) & 0xFu; }
  u_wr(0, reg, ST_TXO);
  r->c_r_w1 = u_rd(0, reg) & 0xFu;
  r->c_o1 = u_rd(0, oth) & 0xFu;
  if (r->c_o1 & ST_TXO) u_wr(0, oth, ST_TXO);
  r->both_after = (u_rd(0, U_STATE) | u_rd(0, U_INT)) & ST_TXO;
}

// After the stimulus: wait for the stall to end, then restore the console.
static int finish(u0txo_t *r)
{
  uint32_t t0 = tmr_now();
  r->txfull_clear = u_wait(0, U_STATE, ST_TXFULL, 0u, TX_WAIT);
  r->hold = tmr_now() - t0;
  delay_cyc(CON_SETTLE);
  return u0_restore();
}

static void con_check(const char *vid, int ok)
{
  if (ok) return;
  (void)u0_restore();
  fail(vid, "USRT0 console restore readback (CTRL=0x03, BAUDDIV=3) failed");
  printf("MEGASOC_USRT_U0TXO: errors %d\n", g_errors);
  TEST_FAIL();
  while (1) { }
}

static void rep_stim(const char *lbl, uint32_t base, const u0txo_t *r)
{
  int k;
  printf("USRT_REC: %s %s tx_depth=%d writes=%d ovr_write=%d txfull_hold_after_last_write_pclk=%u\n",
         V19, lbl, r->n_before, r->n_writes, r->ovr_write, (unsigned)r->hold);
  for (k = 0; k < r->n_writes; k++)
    if (k < 4 || k >= r->n_writes - 3)
      printf("USRT_REC: %s %s write[%d]=0x%02x state_after=0x%x intstatus_after=0x%x\n", V19, lbl, k,
             (unsigned)(base + (uint32_t)(k % 26)), (unsigned)r->st_after[k], (unsigned)r->is_after[k]);
}

// Common asserts; returns 1 if TX overrun was set (cells may follow).
static int rep_common(const char *lbl, const u0txo_t *r)
{
  char w[96];
  uint32_t st_last;
  snprintf(w, sizeof(w), "%s stall trigger 0x01 written and left USRT0", lbl);
  if (ck(V19, w, 1, (unsigned)r->ok_trig)) { g_dead = 1; return 0; }
  snprintf(w, sizeof(w), "%s a DATA write was made while STATE.TXFULL=1 (stall held)", lbl);
  ck(V19, w, 1, (unsigned)r->ovr_write);
  snprintf(w, sizeof(w), "%s TXFULL clears after the stall (no hang)", lbl);
  if (ck(V19, w, 1, (unsigned)r->txfull_clear)) g_dead = 1;
  if (!r->ovr_write) return 0;
  st_last = r->st_after[r->n_writes - 1];
  if (!((r->st | st_last) & ST_TXO)) {
    printf("USRT_REC: %s %s A36_finding=no_txo_on_write_while_txfull state_after_ovr_write=0x%x\n",
           V19, lbl, (unsigned)st_last);
    na(V19, "U0 STATE[2] not set by a write while TXFULL=1: A36 finding, spec question");
    return 0;
  }
  snprintf(w, sizeof(w), "%s U0 STATE[2]=1 after the write while TXFULL=1", lbl);
  ck(V19, w, ST_TXO, r->st & ST_TXO);
  snprintf(w, sizeof(w), "%s U0 INTSTATUS[2]=1 with STATE[2]=1 and CTRL[4]=1", lbl);
  ck(V19, w, IS_TXO, r->is & IS_TXO);
  return 1;
}

static void rep_cell(int via_state, const u0txo_t *r)
{
  const char *bn = via_state ? "STATE[2]" : "INTSTATUS[2]";
  char w[96];
  snprintf(w, sizeof(w), "U0 %s w0: register unchanged", bn);
  ck(V6, w, r->c_r0, r->c_r_w0);
  if (via_state) ck(V6, "U0 STATE write 0x3 (RO [1:0]) with STATE[2] set: unchanged", r->c_r0, r->c_st_ro);
  snprintf(w, sizeof(w), "U0 %s w1: only its own bit cleared", bn);
  ck(V6, w, r->c_r0 & ~ST_TXO, r->c_r_w1);
  printf("USRT_REC: %s inst=U0 cell=%s reg_before=0x%x other_before=0x%x other_after=0x%x coupled=%u\n", V6, bn,
         (unsigned)r->c_r0, (unsigned)r->c_o0, (unsigned)r->c_o1,
         (unsigned)(((r->c_o0 & ST_TXO) != 0u) && ((r->c_o1 & ST_TXO) == 0u)));
  ck(V19, "U0 STATE[2] and INTSTATUS[2] both clear after W1C", 0, r->both_after);
}

// ---------------------------------------------------------------- P1 / P3 polled
static void p_polled(int ph)
{
  u0txo_t r = { 0 };
  uint32_t base = (ph == 1) ? 'A' : '0';
  const char *lbl = (ph == 1) ? "TXO#1" : "TXO#3";
  int ok, set;

  if (g_dead) { fail(V19, "U0 TXO phase skipped (console TX dead earlier)"); return; }
  disable_irq();
  gic_u0_clear_all();
  (void)u0_idle();
  // ---- no printf until finish() ----
  u_wr(0, U_CTRL, CT_TXO_SET);
  u_wr(0, U_INT, IS_MASK);
  if (ph == 1) { gicd_set(GICD_ISENABLER_OFF, 78u); gicd_set(GICD_ISENABLER_OFF, 80u); }
  u0_txo_stim(base, &r);
  r.st = u_rd(0, U_STATE);
  r.is = u_rd(0, U_INT);
  r.p78 = r.p80 = r.lvl78 = r.d78 = r.d80 = 0;
  set = r.ovr_write && (r.st & ST_TXO);
  if (ph == 1 && set) {
    r.p78 = spi_pend_wait(78u, 1, 50000u);
    r.p80 = spi_pend_wait(80u, 1, 50000u);
    delay_cyc(2000u);
    r.lvl78 = gicd_bit(GICD_ISPENDR_OFF, 78u);
  }
  if (set) w1c_cell(ph == 1, &r);
  if (ph == 1 && set) {
    r.d78 = spi_pend_wait(78u, 0, 50000u);
    r.d80 = spi_pend_wait(80u, 0, 50000u);
  }
  gic_u0_clear_all();
  ok = finish(&r);
  // ---- printing allowed ----
  con_check(V19, ok);
  rep_stim(lbl, base, &r);
  if (rep_common(lbl, &r)) {
    if (ph == 1) {
      ck(VI, "TXO#1 polled: SPI 78 pending at the GIC", 1, (unsigned)r.p78);
      ck(VI, "TXO#1 polled: COMB SPI 80 pending with TXO", 1, (unsigned)r.p80);
      ck(VI, "TXO#1 polled: SPI 78 de-pends after the W1C", 1, (unsigned)r.d78);
      ck(VI, "TXO#1 polled: SPI 80 de-pends (TXO was the sole source)", 1, (unsigned)r.d80);
      printf("USRT_REC: %s inst=U0 signal=txovrint polled_pending_20us_after_cause=%u\n", V12, (unsigned)r.lvl78);
    }
    rep_cell(ph == 1, &r);
  } else if (r.ok_trig) {
    na(V6, (ph == 1) ? "U0 STATE[2] W1C cell (TXO not set)" : "U0 INTSTATUS[2] W1C cell (TXO not set)");
    if (ph == 1) na(VI, "U0 TXO SPI 78 not fired (TXO not set)");
  }
}

// ---------------------------------------------------------------- P2 handler
static volatile unsigned g_expect_id;
static volatile int      g_calls, g_unexpected, g_unexp_id;
static volatile uint32_t g_pend_entry, g_own_after_iar, g_is_entry, g_st_entry, g_is_mid;
static volatile uint32_t g_is_after, g_st_after, g_own_after_clr;

static void u0_irq(int num, int source)
{
  uint32_t pend, is, st, mid;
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
  u_wr(0, U_STATE, ST_TXO);          // service: clear the overrun status
  mid = u_rd(0, U_INT);
  u_wr(0, U_INT, IS_TXO);
  if (g_calls == 1) {
    g_pend_entry = pend;
    g_own_after_iar = (pend >> (g_expect_id % 32u)) & 1u;
    g_is_entry = is; g_st_entry = st; g_is_mid = mid;
    g_is_after = u_rd(0, U_INT);
    g_st_after = u_rd(0, U_STATE);
    g_own_after_clr = gicd_bit(GICD_ISPENDR_OFF, g_expect_id);
  }
  if (g_calls >= RUNAWAY) gicd_set(GICD_ICENABLER_OFF, (unsigned)num);
}

static int wait_calls(int n, uint32_t max_cyc)
{
  uint32_t t0 = tmr_now(), it = 0;
  while (g_calls < n) {
    if ((uint32_t)(tmr_now() - t0) > max_cyc || it++ > max_cyc) return 0;
  }
  return 1;
}

static void p_handler(void)
{
  u0txo_t r = { 0 };
  uint32_t base = 'a', pend_pre, is_end, st_end, pnd, act, iar;
  int entered = 0, a0, daif_i, ok, aborts;
  char w[96];

  if (g_dead) { fail(V11, "U0 TXO handler phase skipped (console TX dead earlier)"); return; }
  disable_irq();
  gic_u0_clear_all();
  (void)u0_idle();
  // ---- no printf until finish() ----
  u_wr(0, U_CTRL, CT_TXO_SET);
  u_wr(0, U_INT, IS_MASK);
  delay_cyc(200u);
  pend_pre = gic_u0_pend();
  g_expect_id = 78u; g_calls = 0; g_unexpected = 0; g_unexp_id = -1;
  g_pend_entry = 0; g_own_after_iar = 0; g_is_entry = 0; g_st_entry = 0; g_is_mid = 0xFFu;
  g_is_after = 0xFFu; g_st_after = 0xFFu; g_own_after_clr = 0xFFu;
  a0 = g_abort_count;
  gicd_set(GICD_ISENABLER_OFF, 78u);
  enable_irq();
  daif_i = (int)((read_daif() >> 7) & 1u);
  u0_txo_stim(base, &r);
  if (r.ok_trig) entered = wait_calls(1, TX_WAIT / 4u);
  delay_cyc(SETTLE);
  disable_irq();
  r.st = u_rd(0, U_STATE);
  r.is = u_rd(0, U_INT);
  is_end = r.is & IS_MASK;
  st_end = r.st;
  pnd = gicd_bit(GICD_ISPENDR_OFF, 78u);
  act = gicd_bit(GICD_ISACTIVER_OFF, 78u);
  iar = rd32(GICC_BASE + GICC_IAR_OFF) & IAR_ID_MASK;
  if (iar != SPURIOUS_ID) wr32(GICC_BASE + GICC_EOIR_OFF, iar);
  aborts = g_abort_count - a0;
  gic_u0_clear_all();
  ok = finish(&r);
  con_check(V11, ok);

  rep_stim("TXO#2h", base, &r);
  printf("[%s] U0 TXO SPI 78: calls=%d is=0x%x st=0x%x mid=0x%x after is=0x%x st=0x%x\n", V11, g_calls,
         (unsigned)g_is_entry, (unsigned)g_st_entry, (unsigned)g_is_mid, (unsigned)g_is_after, (unsigned)g_st_after);
  ck(V11, "handler U0 TXO: SPIs 76-80 idle before stimulus", 0, pend_pre);
  ck(V11, "handler U0 TXO: PSTATE.I unmasked", 0, (unsigned)daif_i);
  if (ck(V19, "TXO#2h stall trigger 0x01 written and left USRT0", 1, (unsigned)r.ok_trig)) { g_dead = 1; return; }
  ck(V19, "TXO#2h a DATA write was made while STATE.TXFULL=1", 1, (unsigned)r.ovr_write);
  if (ck(V19, "TXO#2h TXFULL clears after the stall (no hang)", 1, (unsigned)r.txfull_clear)) g_dead = 1;
  if (!entered && g_calls == 0 && !((r.st | r.st_after[r.n_writes ? r.n_writes - 1 : 0]) & ST_TXO)) {
    printf("USRT_REC: %s TXO A36_finding=no_txo tx_depth=%d ovr_write=%d\n", V11, r.n_before, r.ovr_write);
    if (r.ovr_write) na(V11, "U0 TXO: no TX overrun on a write while TXFULL=1 (A36), SPI 78 not fired");
    return;
  }
  ck(V11, "handler U0 TXO: entered via the vector (SPI 78)", 1, (unsigned)entered);
  snprintf(w, sizeof(w), "handler U0 TXO: no unexpected IAR id (last %d)", g_unexp_id);
  ck(V11, w, 0, (unsigned)g_unexpected);
  ck(V11, "handler U0 TXO: entries for one event", 1, (unsigned)g_calls);
  ck(V11, "handler U0 TXO: INTSTATUS[2] seen at handler entry", IS_TXO, g_is_entry & IS_TXO);
  ck(V11, "handler U0 TXO: INTSTATUS[2] = 0 after the handler clear", 0, g_is_after & IS_TXO);
  ck(V11, "handler U0 TXO: INTSTATUS[2] (enabled source) = 0 after return", 0, is_end & IS_TXO);
  ck(V11, "handler U0 TXO: STATE[3:2] = 0 after return", 0, st_end & (ST_TXO | ST_RXO));
  ck(V11, "handler U0 TXO: SPI 78 not pending after return", 0, pnd);
  ck(V11, "handler U0 TXO: SPI 78 not active after return", 0, act);
  ck(V11, "handler U0 TXO: GICC_IAR spurious after return", SPURIOUS_ID, iar);
  ck(V11, "handler U0 TXO: no CPU abort", 0, (unsigned)aborts);
  printf("USRT_REC: %s inst=U0 signal=txovrint own_pend_after_iar=%u own_pend_after_clr=%u comb_pend_at_entry=%u\n",
         V12, (unsigned)g_own_after_iar, (unsigned)g_own_after_clr, (unsigned)((g_pend_entry >> (80u % 32u)) & 1u));
  printf("USRT_REC: %s TXO intstatus_after_state_w1c=0x%x (coupling)\n", V11, (unsigned)g_is_mid);
}

// ---------------------------------------------------------------- P4 record
static void p_ctrl4_0(void)
{
  u0txo_t r = { 0 };
  uint32_t st_last, is_last;
  int ok;

  if (g_dead) { fail(V19, "U0 TXO CTRL[4]=0 phase skipped (console TX dead earlier)"); return; }
  (void)u0_idle();
  u_wr(0, U_CTRL, U0_CON_CTRL);      // CTRL[4]=0
  u_wr(0, U_STATE, ST_TXO | ST_RXO);
  u_wr(0, U_INT, IS_MASK);
  u0_txo_stim('k', &r);
  r.st = u_rd(0, U_STATE);
  r.is = u_rd(0, U_INT);
  ok = finish(&r);
  con_check(V19, ok);
  rep_stim("TXO#4", 'k', &r);
  st_last = r.n_writes ? r.st_after[r.n_writes - 1] : 0u;
  is_last = r.n_writes ? r.is_after[r.n_writes - 1] : 0u;
  printf("USRT_REC: %s inst=U0 txo_state2_with_ctrl4_0=%u txo_intstatus2_with_ctrl4_0=%u\n", V12,
         (unsigned)(((st_last | r.st) & ST_TXO) != 0u), (unsigned)(((is_last | r.is) & IS_TXO) != 0u));
  ck(V19, "TXO#4 (CTRL[4]=0) stall trigger written and TXFULL clears after the stall", 1,
     (unsigned)(r.ok_trig && r.txfull_clear));
}

int main(void)
{
  uint32_t o_dct, o_cct, o_pmr, sv_en = 0;
  uint64_t daif0;
  int id;

  UartStdOutInit();
  g_tag = "MEGASOC_USRT_U0TXO";
  printf("MegaSoC USRT0 TX overrun (ch0 stall) test, vplan %s %s %s %s %s\n", V19, VI, V6, V11, V12);
  daif0 = read_daif();
  disable_irq();
  tmr_start();
  o_dct = rd32(GICD_BASE + GICD_CTLR_OFF);
  o_cct = rd32(GICC_BASE + GICC_CTLR_OFF);
  o_pmr = rd32(GICC_BASE + GICC_PMR_OFF);
  for (id = 76; id <= 80; id++) sv_en |= gicd_bit(GICD_ISENABLER_OFF, (unsigned)id) << (id - 76);
  for (id = 0; id < (int)MAX_IRQ_ID; id++) gic_install_handler((unsigned)id, &u0_irq);
  wr32(GICD_BASE + GICD_CTLR_OFF, o_dct | 1u);
  wr32(GICC_BASE + GICC_CTLR_OFF, o_cct | 1u);
  wr32(GICC_BASE + GICC_PMR_OFF, 0xFFu);

  p_polled(1);
  p_handler();
  p_polled(3);
  p_ctrl4_0();

  disable_irq();
  gic_u0_clear_all();
  for (id = 76; id <= 80; id++)
    if (sv_en & (1u << (id - 76))) gicd_set(GICD_ISENABLER_OFF, (unsigned)id);
  for (id = 0; id < (int)MAX_IRQ_ID; id++) gic_install_handler((unsigned)id, 0);
  wr32(GICC_BASE + GICC_PMR_OFF, o_pmr);
  wr32(GICC_BASE + GICC_CTLR_OFF, o_cct);
  wr32(GICD_BASE + GICD_CTLR_OFF, o_dct);
  if (((daif0 >> 7) & 1u) == 0u) enable_irq();
  tmr_restore();
  ck(V19, "U0 CTRL = 0x03 and BAUDDIV = 3 at the end", 0x0303u,
     ((u_rd(0, U_CTRL) & CT_MASK) << 8) | (u_rd(0, U_BAUD) & BAUD_MASK));
  printf("MEGASOC_USRT_U0TXO: errors %d\n", g_errors);
  if (g_errors == 0) TEST_PASS();
  else               TEST_FAIL();
  while (1) { }
  return 0;
}
