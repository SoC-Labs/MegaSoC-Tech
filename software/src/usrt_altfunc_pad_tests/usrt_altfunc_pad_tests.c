//==============================================================================
// usrt_altfunc_pad_tests.c -- MegaSoC EXTIO pads P1[14:8]: GPIO1 ALTFUNC clear
//                             stops the USRT1 link (bytes held, TXFULL=1) and
//                             setting it again resumes it in order; pad-level
//                             records for the EXTIO handshake, batch B
//
// Written 2026-11-25 by test-agent from verif/spec/megasoc_spec.md 5.11 (GPIO1
// register map, ALTFUNCSET/ALTFUNCCLR, GPIO1 alternate-function reset note:
// ALTFUNC must stay 0xFFFF on the console pads, 0 kills the debug link),
// 5.15.1 (EXTIO on P1[14:8]), 5.15.8 (pads: iodata4[0..3] <-> P1[8..11],
// ioreq1 -> P1[12], ioreq2 -> P1[13], ioack <- P1[14]; alt-function select:
// ALTFUNC bit n = 0 -> alt input reads 0, pad follows GPIO), 5.15.9 pad row,
// the contract usrt_programmers_model.pads. USRT/EXTIO/GPIO are black boxes;
// the bench (megasoc_tb.sv) was read for wiring only: P1[14:8] have no pull,
// P1[12]/P1[13] are only read by the bench target, P1[14] is driven by it.
//
// Plusargs (manifest run line): +EXTIO_CH1_LOG (beat order/timing on ch1).
//
// Console safety: clearing ALTFUNC[14:8] also cuts the console (ch0 shares the
// pads). The clear is made only with the console drained (u0_idle), lasts a
// bounded time (< 1 ms), and nothing is printed until ALTFUNC[14:8] is set
// again and USRT0 TXFULL has cleared. P1[12]/P1[13] (request pads, outputs of
// the SoC, read by the bench target) would float while in GPIO mode, so they
// are driven by GPIO1 at the level sampled just before the clear (8 stable
// samples), like a board keeper; this choice is recorded. If the console does
// not come back, the report goes to UART0 (logs/uart.log) and the run ends by
// timeout (USRT0 TXFULL stuck = FAIL, see manifest notes).
//
// Phases:
//  P0 (CONN-012 record) ALTFUNC readback; 32 USRT1 bytes 0x20..0x3F with
//     GPIO1 DATA[14:8] sampled around every write: which pad bits were seen
//     at 0 and 1 (toggle evidence), RECORDED only (sampling is ~1 us coarse
//     and whether DATA shows alt-mode pads is not specified).
//  P1 (USRT-023) ALTFUNCCLR 0x7F00; USRT1 bytes 0x40.. written while TXFULL
//     clears within 20 us; then 200 us of STATE samples; ALTFUNCSET 0x7F00;
//     the rest of 0x40..0x4F written; console checked.
//
// vplan:
//   MEGASOC-USRT-023 ASSERTED: ALTFUNC[14:8]=1 before; readback [14:8]=0 after
//     the clear; USRT1 TXFULL becomes 1 with fewer than 16 bytes accepted and
//     stays 1 for all 200 us samples (link stopped, bytes held); ALTFUNC[14:8]
//     readback 1 after the set; TXFULL clears and all 16 bytes are written
//     (link resumed); console alive (USRT0 TXFULL clears, this report prints).
//     OFFLINE (manifest notes, prints USRT023_OFFLINE PASS): logs/extdat_out.log
//     is exactly 0x20..0x3F then 0x40..0x4F (no byte missing, duplicated or
//     reordered). RECORDED: bytes accepted before the hold, P1[14:8] levels
//     while cleared, request-pad keeper level.
//   MEGASOC-CONN-012 RECORDED only (P0): pad toggle evidence from GPIO1 DATA.
//     The item's explicit handshake / iodata4-direction check needs a bench
//     pad monitor on P1[14:8] (reported as a bench need).
// Expected sim length: boot + < 1 ms.
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "sys_memory_map.h"
#include "CMSDK.h"
#include "irq.h"
#include "usrt_common.h"
#include "usrt0_common.h"

#define V23 "MEGASOC-USRT-023"
#define VC  "MEGASOC-CONN-012"

#define G1_DATA      (GPIO_1_BASE + 0x000UL)
#define G1_DATAOUT   (GPIO_1_BASE + 0x004UL)
#define G1_OUTENSET  (GPIO_1_BASE + 0x010UL)
#define G1_OUTENCLR  (GPIO_1_BASE + 0x014UL)
#define G1_ALTSET    (GPIO_1_BASE + 0x018UL)
#define G1_ALTCLR    (GPIO_1_BASE + 0x01CUL)
#define EXTIO_PINS   0x7F00u       // P1[14:8]
#define REQ_PINS     0x3000u       // P1[13:12] ioreq2/ioreq1
#define HOLD_PROBE   2000u         // 20 us: a byte still leaving would clear TXFULL
#define HOLD_WIN     20000u        // 200 us of TXFULL samples while cleared
#define NSEQ         16

// Console did not come back: report on UART0 (logs/uart.log), then FAIL.
static void console_dead(void)
{
  CMSDK_UART0->CTRL = 0x01u;          // UART0 TX enable (BAUDDIV from UartStdOutInit)
  u_wr(0, U_CTRL, 0u);                // UartPutc falls back to UART0 when USRT0 CTRL[0]=0
  fail(V23, "console (USRT0/EXTIO ch0) did not resume after ALTFUNC[14:8] was set again");
  printf("MEGASOC_USRT_PAD: errors %d\n", g_errors);
  TEST_FAIL();
  while (1) { }
}

int main(void)
{
  uint32_t alt0, alt_clr, alt_set, or_s = 0, and_s = 0xFFFFu, s, idle = 0, dout, pads_clr, st, t0;
  uint32_t n_txfull0 = 0, n_samp = 0;
  int k, n0 = 0, stable = 0, tries, n_acc = 0, held, resumed, n_rest = 0, con_ok;

  UartStdOutInit();
  g_tag = "MEGASOC_USRT_PAD";
  printf("MegaSoC EXTIO pad / GPIO1 ALTFUNC test, vplan %s %s\n", V23, VC);
  disable_irq();
  tmr_start();

  // ---------------- P0: CONN-012 record ----------------
  alt0 = rd32(G1_ALTSET) & 0xFFFFu;
  ck(V23, "GPIO1 ALTFUNC[14:8] = 1 before the test (EXTIO pads in alt mode)", EXTIO_PINS, alt0 & EXTIO_PINS);
  if (g_errors) { printf("MEGASOC_USRT_PAD: errors %d\n", g_errors); TEST_FAIL(); while (1) { } }
  u1_quiesce();
  u_wr(1, U_BAUD, BAUD_USE);
  u_wr(1, U_CTRL, CT_TXEN);
  for (k = 0; k < 32; k++) {
    s = rd32(G1_DATA); or_s |= s; and_s &= s;
    if (tx1(0x20u + (uint32_t)k)) n0++;
    s = rd32(G1_DATA); or_s |= s; and_s &= s;
  }
  (void)u_wait(1, U_STATE, ST_TXFULL, 0u, TX_WAIT);
  ck(V23, "P0: 32 USRT1 bytes 0x20..0x3F written (link up)", 32, (unsigned)n0);
  printf("USRT_REC: %s P0 alt=0x%04x pads_seen_1=0x%04x pads_seen_0=0x%04x toggled=0x%04x (P1[14:8], 64 samples)\n",
         VC, (unsigned)alt0, (unsigned)(or_s & EXTIO_PINS), (unsigned)(~and_s & EXTIO_PINS),
         (unsigned)(or_s & ~and_s & EXTIO_PINS));
  printf("USRT_REC: %s P0 ioreq1_toggle_seen=%u ioreq2_toggle_seen=%u ioack_toggle_seen=%u (not asserted)\n", VC,
         (unsigned)(((or_s & ~and_s) >> 12) & 1u), (unsigned)(((or_s & ~and_s) >> 13) & 1u),
         (unsigned)(((or_s & ~and_s) >> 14) & 1u));

  // ---------------- P1: USRT-023 ----------------
  delay_cyc(SETTLE);
  for (tries = 0; tries < 5 && !stable; tries++) {
    (void)u0_idle();
    idle = rd32(G1_DATA) & REQ_PINS;
    stable = 1;
    for (k = 0; k < 8; k++) { delay_cyc(100u); if ((rd32(G1_DATA) & REQ_PINS) != idle) stable = 0; }
  }
  ck(V23, "P1 precondition: request pads P1[13:12] stable before the clear", 1, (unsigned)stable);
  if (!stable) { printf("MEGASOC_USRT_PAD: errors %d\n", g_errors); TEST_FAIL(); while (1) { } }
  dout = rd32(G1_DATAOUT) & 0xFFFFu;
  wr32(G1_DATAOUT, (dout & ~REQ_PINS) | idle);   // keeper level for ioreq1/2 while in GPIO mode
  wr32(G1_OUTENSET, REQ_PINS);
  (void)u0_idle();

  // ---- no printf from here until ALTFUNC is set again and the console is back ----
  wr32(G1_ALTCLR, EXTIO_PINS);
  alt_clr = rd32(G1_ALTSET) & 0xFFFFu;
  pads_clr = rd32(G1_DATA) & EXTIO_PINS;
  for (k = 0; k < NSEQ; k++) {
    if (!u_wait(1, U_STATE, ST_TXFULL, 0u, HOLD_PROBE)) break;
    u_wr(1, U_DATA, 0x40u + (uint32_t)k);
    n_acc++;
  }
  held = (u_rd(1, U_STATE) & ST_TXFULL) != 0u;
  t0 = tmr_now();
  while ((uint32_t)(tmr_now() - t0) < HOLD_WIN && n_samp < HOLD_WIN) {
    st = u_rd(1, U_STATE);
    n_samp++;
    if (!(st & ST_TXFULL)) n_txfull0++;
  }
  wr32(G1_ALTSET, EXTIO_PINS);
  alt_set = rd32(G1_ALTSET) & 0xFFFFu;
  wr32(G1_OUTENCLR, REQ_PINS);
  resumed = u_wait(1, U_STATE, ST_TXFULL, 0u, TX_WAIT);
  for (k = n_acc; k < NSEQ && resumed; k++) if (tx1(0x40u + (uint32_t)k)) n_rest++; else break;
  (void)u_wait(1, U_STATE, ST_TXFULL, 0u, TX_WAIT);
  con_ok = u_wait(0, U_STATE, ST_TXFULL, 0u, TX_WAIT);
  if (!con_ok) console_dead();
  // ---- printing allowed ----

  printf("USRT_REC: %s keeper ioreq_level=0x%04x driven=1 (P1[13:12] by GPIO1 while ALTFUNC clear)\n", V23,
         (unsigned)idle);
  printf("USRT_REC: %s bytes_before_hold=%d pad_levels_cleared=0x%04x (P1[14:8]) hold_samples=%u txfull0=%u\n",
         V23, n_acc, (unsigned)pads_clr, (unsigned)n_samp, (unsigned)n_txfull0);
  ck(V23, "ALTFUNC[14:8] readback 0 after ALTFUNCCLR 0x7F00", 0, alt_clr & EXTIO_PINS);
  ck(V23, "ALTFUNC other bits unchanged by the clear", alt0 & ~EXTIO_PINS, alt_clr & ~EXTIO_PINS);
  ck(V23, "link stopped: USRT1 TXFULL=1 with fewer than 16 bytes accepted", 1, (unsigned)(held && n_acc < NSEQ));
  ck(V23, "link stopped: TXFULL stays 1 for 200 us (samples with TXFULL=0)", 0, n_txfull0);
  ck(V23, "ALTFUNC[14:8] readback 1 after ALTFUNCSET 0x7F00", EXTIO_PINS, alt_set & EXTIO_PINS);
  ck(V23, "link resumed: USRT1 TXFULL clears after ALTFUNC set", 1, (unsigned)resumed);
  ck(V23, "link resumed: all 16 bytes 0x40..0x4F written", NSEQ, (unsigned)(n_acc + n_rest));
  ck(V23, "console alive: USRT0 TXFULL clears after ALTFUNC set", 1, (unsigned)con_ok);
  ck(V23, "USRT1 STATE[2] = 0 at the end", 0, u_rd(1, U_STATE) & ST_TXO);
  printf("USRT_REC: %s offline: extdat_out.log must be 0x20..0x3F then 0x40..0x4F (48 bytes)\n", V23);

  u1_quiesce();
  u_wr(1, U_BAUD, 0u);
  wr32(G1_DATAOUT, dout);
  tmr_restore();
  printf("MEGASOC_USRT_PAD: errors %d\n", g_errors);
  if (g_errors == 0) TEST_PASS();
  else               TEST_FAIL();
  while (1) { }
  return 0;
}
