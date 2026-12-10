//==============================================================================
// usrt_bauddiv_spacing_tests.c -- MegaSoC USRT TX beat spacing versus BAUDDIV
//                                 (clock half of the clock_power path,
//                                 characterisation only, A35), batch B
//
// Written 2026-11-25 by test-agent from verif/spec/megasoc_spec.md 5.15.2
// (BAUDDIV row: software writes 3, below the CMSDK minimum of 16), 5.15.3 D2,
// 5.15.7 (Clock: PCLK = SYS_CLK, no gating; the only clock property is the
// effect of BAUDDIV on byte pacing), 5.15.9 clock_power row, 11 A35, the
// contract usrt_programmers_model.registers.BAUDDIV and BENCH.md "USRT bench
// support". USRT/ADP/EXTIO are black boxes; no RTL read.
//
// Plusargs (manifest run line): +EXTIO_CH1_LOG +EXTIO_CH0_LOG
//   (one "[EXTIO_STALL] chN beat 0x<hh> idx <i> cyc <c>" line per byte
//   accepted at the bench target, COM_CLK cycles; no stall plusargs, sinks
//   always ready). The harness-agent's new beat-spacing monitor (summary of
//   cycles between ch1/ch0 outbound beats) is the primary bench record once it
//   exists; until then the beat lines are reduced offline (manifest notes).
//
// Bursts (16 bytes each, TXFULL poll before every write, bounded):
//   USRT1 (ch1, CTRL=0x01): BAUDDIV 0x00000 bytes 0x30..0x3F, 0x00001 0x40..0x4F,
//     0x00003 0x50..0x5F, 0x00010 0x60..0x6F, 0x00100 0x70..0x7F
//     (no 0xA5/0xC3: no bench trigger in use, still kept clear).
//   USRT0 (ch0, console, CTRL=0x03): BAUDDIV 0x10 bytes 'A'..'P' after the marker
//     "USRT017_U0_BD16<", then BAUDDIV 3 bytes 'a'..'p' after "USRT017_U0_BD03<".
//     BAUDDIV is changed only with the console drained and is back at 3
//     (read back, asserted) before the next printf. 0x04 never sent.
//
// vplan MEGASOC-USRT-017 (record only; "Required only: one record per listed
//   BAUDDIV and instance"):
//   ASSERTED: one USRT_REC line per (instance, BAUDDIV) with the burst done or
//     a bounded stall recorded; after a stall the link recovers once BAUDDIV is
//     set to 0x10 (otherwise the remaining records cannot be produced); USRT0
//     console restored (CTRL=0x03, BAUDDIV=3).
//   RECORDED: per burst the software view (TIMER1 PCLK): total time, min/max
//     gap between successive DATA writes, max TXFULL poll count, stalled flag.
//     The bench view (beat spacing in COM_CLK) is offline / harness summary.
// Expected sim length: boot + ~1 ms (+ 1 ms per stalled burst).
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "sys_memory_map.h"
#include "irq.h"
#include "usrt_common.h"
#include "usrt0_common.h"

#define V17 "MEGASOC-USRT-017"

#define NB         16
#define STALL_WAIT 100000u     // 1 ms per byte: longer = stalled (recorded)

typedef struct {
  uint32_t bauddiv, base, total, gmin, gmax, polls_max, rb;
  int n, stalled, recovered;
} burst_t;

// Burst on instance i; no printf inside (USRT0 is the console).
static void burst(int i, uint32_t base, burst_t *b)
{
  uint32_t t0, tprev = 0, tn, polls, g;
  int k;

  b->n = 0; b->stalled = 0; b->recovered = 1; b->gmin = 0xFFFFFFFFu; b->gmax = 0; b->polls_max = 0;
  b->base = base;
  t0 = tmr_now();
  for (k = 0; k < NB; k++) {
    uint32_t ts = tmr_now();
    polls = 0;
    while (u_rd(i, U_STATE) & ST_TXFULL) {
      polls++;
      if ((uint32_t)(tmr_now() - ts) > STALL_WAIT) { b->stalled = 1; break; }
    }
    if (b->stalled) break;
    tn = tmr_now();
    u_wr(i, U_DATA, base + (uint32_t)k);
    if (k) {
      g = tn - tprev;
      if (g < b->gmin) b->gmin = g;
      if (g > b->gmax) b->gmax = g;
    }
    tprev = tn;
    if (polls > b->polls_max) b->polls_max = polls;
    b->n++;
  }
  if (!b->stalled && !u_wait(i, U_STATE, ST_TXFULL, 0u, STALL_WAIT)) b->stalled = 1;
  b->total = tmr_now() - t0;
  if (b->stalled) {
    u_wr(i, U_BAUD, (i == 0) ? U0_CON_BAUD : BAUD_USE);   // release a BAUDDIV-caused hold
    b->recovered = u_wait(i, U_STATE, ST_TXFULL, 0u, TX_WAIT);
  }
  if (b->gmin == 0xFFFFFFFFu) b->gmin = 0;
}

static void rec(const char *inst, const burst_t *b)
{
  printf("USRT_REC: %s inst=%s bauddiv=0x%05x rb=0x%05x beats=%d stalled=%d bytes=0x%02x..0x%02x\n", V17, inst,
         (unsigned)b->bauddiv, (unsigned)b->rb, b->n, b->stalled, (unsigned)b->base, (unsigned)(b->base + NB - 1));
  printf("USRT_REC: %s inst=%s bd=0x%05x sw_total=%u gap_min=%u gap_max=%u polls_max=%u (PCLK)\n",
         V17, inst, (unsigned)b->bauddiv, (unsigned)b->total, (unsigned)b->gmin, (unsigned)b->gmax,
         (unsigned)b->polls_max);
}

static void check(const char *inst, const burst_t *b)
{
  char w[96];
  if (b->stalled) {
    printf("USRT_REC: %s inst=%s bauddiv=0x%05x tx_stalled_after=%d_bytes recovered_with_default=%d\n", V17,
           inst, (unsigned)b->bauddiv, b->n, b->recovered);
    snprintf(w, sizeof(w), "%s BAUDDIV 0x%05x: link recovers after BAUDDIV reprogrammed", inst, (unsigned)b->bauddiv);
    ck(V17, w, 1, (unsigned)b->recovered);
  } else {
    snprintf(w, sizeof(w), "%s BAUDDIV 0x%05x: record produced, 16 bytes sent", inst, (unsigned)b->bauddiv);
    ck(V17, w, NB, (unsigned)b->n);
  }
}

int main(void)
{
  static const uint32_t bd1[5] = { 0x0u, 0x1u, 0x3u, 0x10u, 0x100u };
  burst_t b;
  int j, ok, dead = 0;
  char w[80];

  UartStdOutInit();
  g_tag = "MEGASOC_USRT_CLK";
  printf("MegaSoC USRT BAUDDIV vs TX beat spacing (record), vplan %s\n", V17);
  disable_irq();
  tmr_start();

  // ---- USRT1, ch1 ----
  for (j = 0; j < 5; j++) {
    if (dead) { snprintf(w, sizeof(w), "U1 BAUDDIV 0x%05x record skipped (link dead)", (unsigned)bd1[j]); fail(V17, w); continue; }
    u1_quiesce();
    u_wr(1, U_BAUD, bd1[j]);
    b.bauddiv = bd1[j];
    b.rb = u_rd(1, U_BAUD) & BAUD_MASK;
    u_wr(1, U_CTRL, CT_TXEN);
    delay_cyc(SETTLE);                       // separate bursts in the beat log
    burst(1, 0x30u + 0x10u * (uint32_t)j, &b);
    rec("U1", &b);
    check("U1", &b);
    if (b.stalled && !b.recovered) dead = 1;
  }
  u1_quiesce();
  u_wr(1, U_BAUD, 0u);

  // ---- USRT0, ch0 (console): BAUDDIV 16 then 3 ----
  for (j = 0; j < 2; j++) {
    uint32_t bd = j ? 0x3u : 0x10u;
    printf("\nUSRT017_U0_BD%02u<", (unsigned)bd);
    (void)u0_idle();
    // ---- no printf until u0_restore ----
    u_wr(0, U_BAUD, bd);
    b.bauddiv = bd;
    b.rb = u_rd(0, U_BAUD) & BAUD_MASK;
    burst(0, j ? 'a' : 'A', &b);
    (void)u_wait(0, U_STATE, ST_TXFULL, 0u, TX_WAIT);
    delay_cyc(CON_SETTLE);
    ok = u0_restore();
    // ---- printing allowed ----
    printf(">\n");
    ck(V17, "U0 console restored (CTRL=0x03, BAUDDIV=3) before printing", 1, (unsigned)ok);
    rec("U0", &b);
    check("U0", &b);
  }

  tmr_restore();
  printf("USRT_REC: %s bench spacing: harness beat-spacing summary or offline [EXTIO_STALL] chN beat lines\n", V17);
  printf("MEGASOC_USRT_CLK: errors %d\n", g_errors);
  if (g_errors == 0) TEST_PASS();
  else               TEST_FAIL();
  while (1) { }
  return 0;
}
