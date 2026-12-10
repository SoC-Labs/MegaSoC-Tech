//==============================================================================
// usrt0_console_tests.c -- MegaSoC USRT0 (console) register path, TX interrupt
//                          handler, and marker-framed TX byte sweep, batch B
//
// Written 2026-11-25 by test-agent from verif/spec/megasoc_spec.md 5.15.2
// (register table, "What software does today"), 5.15.3 D1/D2/D5, 5.15.4
// (USRT0 TX row, ADP banner), 5.15.5 (SPI 76-80, handler property), 5.15.6 R1,
// 5.15.9 (register, data_integrity, interrupt_closed_loop rows), 11 A34/A35/
// A38, the contract usrt_programmers_model. USRT/ADP are black boxes; no RTL.
// No plusargs; adp.cmd empty (no ADP traffic, so ch0 carries only the boot
// text, the ADP banner and this program's console output).
//
// USRT0 is the console: every USRT0 change below is made with the console
// drained (u0_idle), no printf until u0_restore() has put back BAUDDIV=3 and
// CTRL=0x03 and the restore is read back (asserted). Byte 0x04 is never sent.
//
// vplan:
//   MEGASOC-USRT-003  U0 STATE/CTRL/INTSTATUS/BAUDDIV read FIRST in main
//     (nothing written): record line "BOOT_VALUES:U0" + no CPU abort ASSERTED;
//     CTRL=0x03, BAUDDIV=3, STATE[3:1]=0, INTSTATUS=0 compared: PASS on match,
//     RESULT=NA + USRT_REC finding on a difference (vplan: spec question, A34/A35).
//   MEGASOC-USRT-004 (U0 half) CTRL 0x7F, 0x07, 0x0B, 0x13, 0x23, 0x43 (walking
//     one over [6:2] with [1:0]=11b), then 0x03: readback [6:0] ASSERTED;
//     ctrl6_present RECORDED.
//   MEGASOC-USRT-005 (U0 half) BAUDDIV 0x00010 then 0x00003 readback ASSERTED,
//     ends at 3.
//   MEGASOC-USRT-006 (U0 INTSTATUS[0] cell) one console byte with CTRL[2]=1:
//     write 0 keeps INTSTATUS, write 1 clears only bit 0, STATE[1:0] RO,
//     STATE[3:2] unchanged ASSERTED.
//   MEGASOC-IRQ-005 (U0 TX/COMB, again for completeness; RX/TXO/RXO are in
//     usrt0_rx_adp_tests / usrt0_txo_stall_tests) polled: SPI 76 and 80 pend
//     after one byte with CTRL=0x07, INTCLEAR[0] alone de-pends both.
//   MEGASOC-USRT-011 (U0 TX + COMB) real handler through the vector: TX (SPI
//     76 alone) and COMB (SPI 80 alone, TX cause): IAR id, INTSTATUS bit at
//     entry, one entry per event, bit 0 after the handler clear, SPI neither
//     pending nor active, GICC_IAR spurious, no abort ASSERTED.
//   MEGASOC-USRT-012 (U0 TXINT/UARTINT) RECORDED: own SPI pending after IAR
//     and after the clear, COMB pending at entry, pending 20 us after cause.
//   MEGASOC-USRT-008  start marker "USRT008_BEGIN>", 255 bytes 0x00..0xFF
//     except 0x04 written to U0 DATA with the TXFULL poll, end marker
//     "<USRT008_END". Software ASSERTS 255 writes in bound, STATE[2]=0, CTRL
//     still 0x03; 0x04 skip RECORDED. Item PASS also needs the OFFLINE check of
//     logs/extadp_out.log (manifest notes, prints USRT008_OFFLINE PASS).
//
// Expected sim length: boot + ~1.5 ms.
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "sys_memory_map.h"
#include "sys_intr_map.h"
#include "gic400.h"
#include "irq.h"
#include "usrt_common.h"
#include "usrt0_common.h"

#define V3  "MEGASOC-USRT-003"
#define V4  "MEGASOC-USRT-004"
#define V5  "MEGASOC-USRT-005"
#define V6  "MEGASOC-USRT-006"
#define V8  "MEGASOC-USRT-008"
#define VI  "MEGASOC-IRQ-005"
#define V11 "MEGASOC-USRT-011"
#define V12 "MEGASOC-USRT-012"

#define MAX_IRQ_ID    512u
#define RUNAWAY_LIMIT 20


// Stop: the console could not be restored. Print is still attempted (the
// console may work with the values written), then TEST_FAIL.
static void con_check(const char *vid, int ok)
{
  if (ok) return;
  (void)u0_restore();
  fail(vid, "USRT0 console restore readback (CTRL=0x03, BAUDDIV=3) failed");
  printf("MEGASOC_USRT_U0: errors %d\n", g_errors);
  TEST_FAIL();
  while (1) { }
}

// ---------------------------------------------------------------- USRT-003
static void t_boot(uint32_t st, uint32_t ct, uint32_t is, uint32_t bd, int ab)
{
  int same;
  printf("USRT_REC: %s BOOT_VALUES:U0 state=0x%08x ctrl=0x%08x intstatus=0x%08x bauddiv=0x%08x\n",
         V3, (unsigned)st, (unsigned)ct, (unsigned)is, (unsigned)bd);
  ck(V3, "U0 boot-value reads complete without CPU abort", 0, (unsigned)ab);
  same = ((ct & CT_MASK) == U0_CON_CTRL) && ((bd & BAUD_MASK) == U0_CON_BAUD) &&
         ((st & 0xEu) == 0u) && ((is & IS_MASK) == 0u);
  if (same) {
    ck(V3, "U0 CTRL[6:0] at main = boot value 0x03", U0_CON_CTRL, ct & CT_MASK);
    ck(V3, "U0 BAUDDIV[19:0] at main = boot value 3", U0_CON_BAUD, bd & BAUD_MASK);
    ck(V3, "U0 STATE[3:1] at main = 0", 0, st & 0xEu);
    ck(V3, "U0 INTSTATUS[3:0] at main = 0", 0, is & IS_MASK);
  } else {
    printf("USRT_REC: %s finding=boot_values_differ exp ctrl=0x03 bauddiv=3 state[3:1]=0 int=0 (A34/A35)\n", V3);
    na(V3, "U0 boot values differ from U-A expectation: recorded finding, spec question");
  }
  printf("USRT_REC: %s U0 txfull_at_main=%u ctrl6..2=0x%x upper ctrl=0x%x baud=0x%x\n", V3,
         (unsigned)(st & ST_TXFULL), (unsigned)((ct >> 2) & 0x1Fu), (unsigned)(ct >> 7), (unsigned)(bd >> 20));
}

// ---------------------------------------------------------------- USRT-004 U0
static void t_ctrl0(void)
{
  static const uint32_t pat[7] = { 0x7Fu, 0x07u, 0x0Bu, 0x13u, 0x23u, 0x43u, 0x03u };
  uint32_t rb[7];
  int k, ok;
  char w[64];

  (void)u0_idle();
  // ---- no printf until u0_restore ----
  for (k = 0; k < 7; k++) {
    u_wr(0, U_CTRL, pat[k]);
    rb[k] = u_rd(0, U_CTRL);
  }
  ok = u0_restore();
  // ---- printing allowed ----
  con_check(V4, ok);
  for (k = 0; k < 7; k++) {
    snprintf(w, sizeof(w), "U0 CTRL write 0x%02x readback [6:0]", (unsigned)pat[k]);
    ck(V4, w, pat[k], rb[k] & CT_MASK);
  }
  printf("USRT_REC: %s inst=U0 ctrl6_present=%u (readback 0x%x after writing 0x43)\n",
         V4, (unsigned)((rb[5] >> 6) & 1u), (unsigned)rb[5]);
  ck(V4, "U0 CTRL restored to 0x03 before printing", U0_CON_CTRL, u_rd(0, U_CTRL) & CT_MASK);
}

// ---------------------------------------------------------------- USRT-005 U0
static void t_baud0(void)
{
  uint32_t r16, r3;
  int ok;

  (void)u0_idle();
  // ---- no printf until u0_restore ----
  u_wr(0, U_BAUD, 0x00010u);
  r16 = u_rd(0, U_BAUD);
  u_wr(0, U_BAUD, 0x00003u);
  r3 = u_rd(0, U_BAUD);
  ok = u0_restore();
  con_check(V5, ok);
  ck(V5, "U0 BAUDDIV write 0x00010 readback [19:0]", 0x10u, r16 & BAUD_MASK);
  ck(V5, "U0 BAUDDIV write 0x00003 readback [19:0]", 0x3u, r3 & BAUD_MASK);
  printf("USRT_REC: %s inst=U0 w16_readback=0x%08x w3_readback=0x%08x\n", V5, (unsigned)r16, (unsigned)r3);
}

// ---------------------------------------------------------------- USRT-006 U0 bit 0
static void t_w1c_tx0(void)
{
  uint32_t is_pre, is0 = 0, st0 = 0, is_w0 = 0, st1 = 0, is_w1 = 0, st_w1 = 0;
  int okb, okset = 0, ok;

  (void)u0_idle();
  // ---- no printf until u0_restore ----
  u_wr(0, U_CTRL, CT_TXEN | CT_RXEN | CT_TXIE);    // 0x07
  u_wr(0, U_INT, IS_MASK);
  is_pre = u_rd(0, U_INT) & IS_MASK;
  okb = tx0('#');
  if (okb) okset = u_wait(0, U_STATE, ST_TXFULL, 0u, TX_WAIT) && u_wait(0, U_INT, IS_TX, IS_TX, TX_WAIT);
  if (okset) {
    is0 = u_rd(0, U_INT) & IS_MASK;
    st0 = u_rd(0, U_STATE);
    u_wr(0, U_INT, 0u);                              // (a) write 0
    is_w0 = u_rd(0, U_INT) & IS_MASK;
    u_wr(0, U_STATE, ST_TXFULL | ST_RXFULL);         // (c) STATE[1:0] RO
    st1 = u_rd(0, U_STATE);
    u_wr(0, U_INT, IS_TX);                           // (b) write 1 to bit 0
    is_w1 = u_rd(0, U_INT) & IS_MASK;
    st_w1 = u_rd(0, U_STATE);
  }
  ok = u0_restore();
  con_check(V6, ok);
  ck(V6, "U0 INTSTATUS = 0 before the TX byte (CTRL=0x07)", 0, is_pre);
  ck(V6, "U0 console byte '#' written (TXFULL=0 in bound)", 1, (unsigned)okb);
  ck(V6, "U0 INTSTATUS[0] set by one TX byte with CTRL[2]=1", 1, (unsigned)okset);
  if (!okset) { fail(V6, "U0 INTSTATUS[0] W1C checks skipped (bit never set)"); return; }
  ck(V6, "U0 INTSTATUS[0] w0: INTSTATUS unchanged", is0, is_w0);
  ck(V6, "U0 STATE[1:0] unchanged by a write of 0x3 (RO)", st0 & 0x3u, st1 & 0x3u);
  ck(V6, "U0 STATE[3:2] unchanged by a write of 0x3", st0 & 0xCu, st1 & 0xCu);
  ck(V6, "U0 INTSTATUS[0] w1: only bit 0 cleared", is0 & ~IS_TX, is_w1);
  ck(V6, "U0 STATE[3:2] unchanged by INTCLEAR[0]", st0 & 0xCu, st_w1 & 0xCu);
  printf("USRT_REC: %s inst=U0 bit=intstatus0 is_before=0x%x st_before=0x%x\n", V6, (unsigned)is0, (unsigned)st0);
}

// ---------------------------------------------------------------- IRQ handler
static volatile unsigned g_expect_id;
static volatile int      g_calls, g_unexpected, g_unexp_id;
static volatile uint32_t g_pend_entry, g_own_after_iar, g_is_entry, g_is_after, g_own_after_clr;

static void u0_irq(int num, int source)
{
  uint32_t pend, is;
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
  u_wr(0, U_INT, is & IS_MASK);              // TX: nothing more to send; W1C what was found
  if (g_calls == 1) {
    g_pend_entry = pend;
    g_own_after_iar = (pend >> (g_expect_id % 32u)) & 1u;
    g_is_entry = is;
    g_is_after = u_rd(0, U_INT);
    g_own_after_clr = gicd_bit(GICD_ISPENDR_OFF, g_expect_id);
  }
  if (g_calls >= RUNAWAY_LIMIT) gicd_set(GICD_ICENABLER_OFF, (unsigned)num);
}

static int wait_calls(int n, uint32_t max_cyc)
{
  uint32_t t0 = tmr_now(), it = 0;
  while (g_calls < n) {
    if ((uint32_t)(tmr_now() - t0) > max_cyc || it++ > max_cyc) return 0;
  }
  return 1;
}

// ---------------------------------------------------------------- IRQ-005 polled TX
static void t_irq_polled_tx(void)
{
  uint32_t pend_pre, is_set = 0, lvl = 0, is_clr = 0;
  int okb, p76 = 0, p80 = 0, d76 = 0, d80 = 0, ok;

  disable_irq();
  gic_u0_clear_all();
  (void)u0_idle();
  // ---- no printf until u0_restore ----
  u_wr(0, U_CTRL, CT_TXEN | CT_RXEN | CT_TXIE);    // 0x07
  u_wr(0, U_INT, IS_MASK);
  pend_pre = gic_u0_pend();
  gicd_set(GICD_ISENABLER_OFF, 76u);
  gicd_set(GICD_ISENABLER_OFF, 80u);
  okb = tx0('$');
  if (okb && u_wait(0, U_INT, IS_TX, IS_TX, TX_WAIT)) {
    is_set = u_rd(0, U_INT) & IS_MASK;
    p76 = spi_pend_wait(76u, 1, 50000u);
    p80 = spi_pend_wait(80u, 1, 50000u);
    delay_cyc(2000u);
    lvl = gicd_bit(GICD_ISPENDR_OFF, 76u);
    u_wr(0, U_INT, IS_TX);
    is_clr = u_rd(0, U_INT) & IS_MASK;
    d76 = spi_pend_wait(76u, 0, 50000u);
    d80 = spi_pend_wait(80u, 0, 50000u);
  }
  gic_u0_clear_all();
  ok = u0_restore();
  con_check(VI, ok);
  ck(VI, "polled U0 TX: SPIs 76-80 idle before stimulus", 0, pend_pre);
  ck(VI, "polled U0 TX: console byte written", 1, (unsigned)okb);
  ck(VI, "polled U0 TX: INTSTATUS[0] set by its real cause", IS_TX, is_set & IS_TX);
  ck(VI, "polled U0 TX: SPI 76 pending at the GIC", 1, (unsigned)p76);
  ck(VI, "polled U0 TX: COMB SPI 80 pending with the cause", 1, (unsigned)p80);
  ck(VI, "polled U0 TX: INTSTATUS[0] cleared by INTCLEAR", 0, is_clr & IS_TX);
  ck(VI, "polled U0 TX: SPI 76 de-pends after INTCLEAR", 1, (unsigned)d76);
  ck(VI, "polled U0 TX: SPI 80 de-pends after INTCLEAR", 1, (unsigned)d80);
  printf("USRT_REC: %s inst=U0 signal=txint polled_pending_20us_after_cause=%u\n", V12, (unsigned)lvl);
}

// ---------------------------------------------------------------- USRT-011 U0 TX / COMB
static void t_irq_handler(int comb)
{
  unsigned id = comb ? 80u : 76u, iar;
  uint32_t pend_pre, is_end, st_end, pnd, act;
  int okb, entered, a0, daif_i, ok;
  char w[96];
  const char *ph = comb ? "COMB" : "TX";

  disable_irq();
  gic_u0_clear_all();
  (void)u0_idle();
  // ---- no printf until u0_restore ----
  u_wr(0, U_CTRL, CT_TXEN | CT_RXEN | CT_TXIE);    // 0x07: TX cause only
  u_wr(0, U_INT, IS_MASK);
  delay_cyc(200u);
  pend_pre = gic_u0_pend();
  g_expect_id = id; g_calls = 0; g_unexpected = 0; g_unexp_id = -1;
  g_pend_entry = 0; g_own_after_iar = 0; g_is_entry = 0; g_is_after = 0xFFu; g_own_after_clr = 0xFFu;
  a0 = g_abort_count;
  gicd_set(GICD_ISENABLER_OFF, id);
  enable_irq();
  daif_i = (int)((read_daif() >> 7) & 1u);
  okb = tx0(comb ? '%' : '&');
  entered = okb ? wait_calls(1, TX_WAIT) : 0;
  delay_cyc(SETTLE);                          // late or repeated entries show up here
  disable_irq();
  is_end = u_rd(0, U_INT) & IS_MASK;
  st_end = u_rd(0, U_STATE);
  pnd = gicd_bit(GICD_ISPENDR_OFF, id);
  act = gicd_bit(GICD_ISACTIVER_OFF, id);
  iar = rd32(GICC_BASE + GICC_IAR_OFF) & IAR_ID_MASK;
  if (iar != SPURIOUS_ID) wr32(GICC_BASE + GICC_EOIR_OFF, iar);
  gic_u0_clear_all();
  ok = u0_restore();
  con_check(V11, ok);

  printf("[%s] U0 %s SPI %u: calls=%d is=0x%x pend=0x%x after is=0x%x\n", V11, ph, id, g_calls,
         (unsigned)g_is_entry, (unsigned)g_pend_entry, (unsigned)g_is_after);
  snprintf(w, sizeof(w), "handler U0 %s: SPIs 76-80 idle before stimulus", ph);
  ck(V11, w, 0, pend_pre);
  snprintf(w, sizeof(w), "handler U0 %s: PSTATE.I unmasked", ph);
  ck(V11, w, 0, (unsigned)daif_i);
  snprintf(w, sizeof(w), "handler U0 %s: console byte written", ph);
  ck(V11, w, 1, (unsigned)okb);
  snprintf(w, sizeof(w), "handler U0 %s: entered via the vector (SPI %u)", ph, id);
  ck(V11, w, 1, (unsigned)entered);
  snprintf(w, sizeof(w), "handler U0 %s: no unexpected IAR id (last %d)", ph, g_unexp_id);
  ck(V11, w, 0, (unsigned)g_unexpected);
  snprintf(w, sizeof(w), "handler U0 %s: entries for one event", ph);
  ck(V11, w, 1, (unsigned)g_calls);
  snprintf(w, sizeof(w), "handler U0 %s: INTSTATUS[0] seen at handler entry", ph);
  ck(V11, w, IS_TX, g_is_entry & IS_TX);
  snprintf(w, sizeof(w), "handler U0 %s: INTSTATUS[0] = 0 after the handler clear", ph);
  ck(V11, w, 0, g_is_after & IS_TX);
  snprintf(w, sizeof(w), "handler U0 %s: INTSTATUS[0] (only enabled source) = 0 after return", ph);
  ck(V11, w, 0, is_end & IS_TX);
  snprintf(w, sizeof(w), "handler U0 %s: STATE[3:2] = 0 after return", ph);
  ck(V11, w, 0, st_end & (ST_TXO | ST_RXO));
  snprintf(w, sizeof(w), "handler U0 %s: SPI %u not pending after return", ph, id);
  ck(V11, w, 0, pnd);
  snprintf(w, sizeof(w), "handler U0 %s: SPI %u not active after return", ph, id);
  ck(V11, w, 0, act);
  snprintf(w, sizeof(w), "handler U0 %s: GICC_IAR spurious after return", ph);
  ck(V11, w, SPURIOUS_ID, iar);
  snprintf(w, sizeof(w), "handler U0 %s: no CPU abort", ph);
  ck(V11, w, 0, (unsigned)(g_abort_count - a0));
  printf("USRT_REC: %s inst=U0 signal=%s own_pend_after_iar=%u own_pend_after_clr=%u comb_pend_at_entry=%u\n",
         V12, comb ? "uartint" : "txint", (unsigned)g_own_after_iar, (unsigned)g_own_after_clr,
         (unsigned)((g_pend_entry >> (80u % 32u)) & 1u));
  printf("USRT_REC: %s inst=U0 signal=%s intstatus_after_return=0x%x (ctrl 0x07)\n", V12,
         comb ? "uartint" : "txint", (unsigned)is_end);
}

// ---------------------------------------------------------------- USRT-008
static void t_sweep(void)
{
  int k, n = 0, bad = 0, nb, ne;
  uint32_t st, ct;

  (void)u0_idle();
  // Bench marker lines for megasoc_usrt_boundary_monitor (cg_usrt_data usrt0_tx
  // is sampled only between a line starting USRT0_SWEEP_BEGIN and one starting
  // USRT0_SWEEP_END). The offline check keys on USRT008_BEGIN>/<USRT008_END.
  (void)u0_puts("\nUSRT0_SWEEP_BEGIN\n");
  nb = u0_puts("\nUSRT008_BEGIN>");
  for (k = 0; k < 256; k++) {
    if (k == (int)EOS_BYTE) continue;             // 0x04 ends the simulation: skipped
    if (tx0((uint32_t)k)) n++; else { bad = k; break; }
  }
  ne = u0_puts("<USRT008_END\n");
  (void)u0_puts("USRT0_SWEEP_END\n");
  (void)u_wait(0, U_STATE, ST_TXFULL, 0u, TX_WAIT);
  st = u_rd(0, U_STATE);
  ct = u_rd(0, U_CTRL);
  printf("USRT_REC: %s skipped=0x04 reason=ch0_eof_ends_simulation sent=%d first_fail=0x%x\n", V8, n, (unsigned)bad);
  ck(V8, "U0 start marker written (15 bytes)", 15, (unsigned)nb);
  ck(V8, "U0 sweep: 255 bytes 0x00..0xFF except 0x04 written in bound", 255, (unsigned)n);
  ck(V8, "U0 end marker written (13 bytes)", 13, (unsigned)ne);
  ck(V8, "U0 STATE[2] TX overrun = 0 after the sweep", 0, st & ST_TXO);
  ck(V8, "U0 CTRL stays 0x03 through the sweep", U0_CON_CTRL, ct & CT_MASK);
  printf("USRT_REC: %s offline check: extadp_out.log between markers = 255 bytes (see manifest)\n", V8);
}

int main(void)
{
  uint32_t r_st, r_ct, r_is, r_bd, o_dct, o_cct, o_pmr, sv_en = 0;
  int ab, id;
  uint64_t daif0;

  // MEGASOC-USRT-003: first accesses of the program, nothing written to USRT0.
  ab = g_abort_count;
  r_st = rd32(U0_BASE + U_STATE);
  r_ct = rd32(U0_BASE + U_CTRL);
  r_is = rd32(U0_BASE + U_INT);
  r_bd = rd32(U0_BASE + U_BAUD);
  ab = g_abort_count - ab;

  UartStdOutInit();
  g_tag = "MEGASOC_USRT_U0";
  printf("MegaSoC USRT0 console test, vplan %s %s %s %s %s %s %s %s\n", V3, V4, V5, V6, V8, VI, V11, V12);
  daif0 = read_daif();
  disable_irq();
  tmr_start();

  t_boot(r_st, r_ct, r_is, r_bd, ab);
  t_ctrl0();
  t_baud0();
  t_w1c_tx0();

  ck(VI, "USRT0 TX/RX/TXO/RXO/COMB SPI ids (sys_intr_map.h)", 0x504F4E4D4Cull,
     ((unsigned long long)USRT0_COMB_INTR << 32) | ((unsigned long long)USRT0_RX_OVR_INTR << 24) |
     ((unsigned long long)USRT0_TX_OVR_INTR << 16) | ((unsigned long long)USRT0_RX_INTR << 8) |
     (unsigned long long)USRT0_TX_INTR);
  o_dct = rd32(GICD_BASE + GICD_CTLR_OFF);
  o_cct = rd32(GICC_BASE + GICC_CTLR_OFF);
  o_pmr = rd32(GICC_BASE + GICC_PMR_OFF);
  for (id = 76; id <= 80; id++) sv_en |= gicd_bit(GICD_ISENABLER_OFF, (unsigned)id) << (id - 76);
  for (id = 0; id < (int)MAX_IRQ_ID; id++) gic_install_handler((unsigned)id, &u0_irq);
  wr32(GICD_BASE + GICD_CTLR_OFF, o_dct | 1u);
  wr32(GICC_BASE + GICC_CTLR_OFF, o_cct | 1u);
  wr32(GICC_BASE + GICC_PMR_OFF, 0xFFu);

  t_irq_polled_tx();
  t_irq_handler(0);
  t_irq_handler(1);

  disable_irq();
  gic_u0_clear_all();
  for (id = 76; id <= 80; id++)
    if (sv_en & (1u << (id - 76))) gicd_set(GICD_ISENABLER_OFF, (unsigned)id);
  for (id = 0; id < (int)MAX_IRQ_ID; id++) gic_install_handler((unsigned)id, 0);
  wr32(GICC_BASE + GICC_PMR_OFF, o_pmr);
  wr32(GICC_BASE + GICC_CTLR_OFF, o_cct);
  wr32(GICD_BASE + GICD_CTLR_OFF, o_dct);
  if (((daif0 >> 7) & 1u) == 0u) enable_irq();

  t_sweep();

  tmr_restore();
  ck(V4, "U0 CTRL = 0x03 and BAUDDIV = 3 at the end", 0x0303u,
     ((u_rd(0, U_CTRL) & CT_MASK) << 8) | (u_rd(0, U_BAUD) & BAUD_MASK));
  printf("MEGASOC_USRT_U0: errors %d\n", g_errors);
  if (g_errors == 0) TEST_PASS();
  else               TEST_FAIL();
  while (1) { }
  return 0;
}
