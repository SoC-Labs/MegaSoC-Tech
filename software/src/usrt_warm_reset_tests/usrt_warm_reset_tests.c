//==============================================================================
// usrt_warm_reset_tests.c -- MegaSoC USRT reset path: USRT1 back to its reset
//                            values after SWRESET and watchdog reset (R1), and
//                            channel-1 link recovery after a SWRESET taken
//                            while a USRT1 byte is pending under a ch1 stall
//                            (R2), batch B
//
// Written 2026-11-25 by test-agent from verif/spec/megasoc_spec.md 5.15.2
// (register table, reset column, U-A), 5.15.6 (reset table, R1, R2, sequencing),
// 5.15.9 (reset row, bench gap G2), 11 A34/A41, 3.1 RESET_REQ/RESET_STATUS,
// 5.3 (watchdog RESEN), 6.2 (SRAM contents survive SW/WDOG reset), the contract
// usrt_programmers_model and BENCH.md "USRT bench support". Reset trigger and
// boot detection reused from timer_warm_reset_tests (RESET_STATUS sticky,
// W1C; SWRESET = RESET_REQ[0]; WDOG = real expiry with INTEN|RESEN). USRT,
// ADP, EXTIO and the watchdog are black boxes; no RTL read.
//
// Plusargs (manifest run line):
//   +EXTIO_CH1_STALL_TRIGGER=C3 +EXTIO_CH1_STALL_CYCLES=200000 +EXTIO_CH1_LOG
// (200000 COM_CLK = 800 us; nRESET (POR) ends a stall, a warm reset does not.)
//
// Boot sequence (RESET_STATUS cause + a phase word in SRAM at 0x0080_E000,
// written back with dc cvac before every reset; on POR the word is not read):
//   boot 1 POR      : record; Phase A(013, SWRESET).
//   boot 2 SWRESET  : Phase B(013, swreset); Phase A(015): ch1 stall, USRT1
//                     byte pending (TXFULL=1), SWRESET during the stall.
//   boot 3 SWRESET  : 015 checks; Phase A(013, WDOG).
//   boot 4 WDOG     : Phase B(013, wdogreset); verdict over all boots.
// The first thing main() does is read USRT1 and USRT0 STATE/CTRL/INTSTATUS/
// BAUDDIV (no USRT1 write before; the boot code writes only USRT0, 5.15.2).
//
// vplan:
//   MEGASOC-USRT-013 ASSERTED: Phase A readback non-zero (CTRL[6:0]=0x3F,
//     BAUDDIV=0x5A5A5, INTSTATUS[0]=1 after one TX byte 0x13/0x14 with CTRL[2]=1);
//     Phase B: RESET_STATUS = exactly the cause bit, W1C clears it; USRT1
//     STATE[3:0]=0, CTRL[6:0]=0, INTSTATUS[3:0]=0, BAUDDIV[19:0]=0 for SWRESET
//     and WDOG. RECORDED: upper bits, USRT0 boot values after each cause.
//     (BAUDDIV 0x5A5A5 is written after the TX byte so a possible BAUDDIV
//     pacing, A35, cannot slow the byte.)
//   MEGASOC-USRT-015 ASSERTED: stall trigger left USRT1; TXFULL=1 read before
//     the reset (pending byte, precondition); after reboot USRT1 STATE[0]=0 at
//     main and stays clearable: 8 bytes 0x81..0x88 written with the TXFULL
//     poll in bound, TXFULL clears. RECORDED: bytes accepted before TXFULL=1,
//     pending byte fate = OFFLINE check of logs/extdat_out.log (manifest notes:
//     13 C3 <in-order prefix of 71..> 81..88 14 expected; prints USRT015_OFFLINE).
// Expected sim length: 4 boots (~5 ms each to main) + < 2 ms.
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "sys_memory_map.h"
#include "megasoc_resetctrl.h"
#include "CMSDK.h"
#include "irq.h"
#include "usrt_common.h"
#include "usrt0_common.h"

#define V13 "MEGASOC-USRT-013"
#define V15 "MEGASOC-USRT-015"

#define PW_BASE       0x0080E000UL      // phase word block (SRAM, unused by images)
#define PW_PHASE      (PW_BASE + 0x0UL)
#define PW_ERRORS     (PW_BASE + 0x4UL)
#define PW_N015       (PW_BASE + 0x8UL)
#define PW_ST015      (PW_BASE + 0xCUL)
#define PW_MAGIC      0x05A7B000u
#define PH(n)         (PW_MAGIC | (uint32_t)(n))

#define A_CTRL        0x3Fu
#define A_BAUD        0x5A5A5u
#define WDOG_LOAD_RES 0x100u
#define SPIN_NO_RESET 4000000u
#define POLL_TIMEOUT  200000u
#define N_PEND_MAX    8

enum { R_ST = 0, R_CT, R_IS, R_BD, R_N };
static uint32_t g_u1[R_N], g_u0[R_N];   // read at main() entry, before any write

static void spin(uint32_t n) { volatile uint32_t k; for (k = 0; k < n; k++) { } }

static int total_errors(void) { return (int)mem_rd(PW_ERRORS) + g_errors; }

static void fail_and_stop(const char *why)
{
  printf("MEGASOC_USRT_RST: RESULT=FAIL [%s] %s\n", V13, why);
  printf("MEGASOC_USRT_RST: errors %d\n", total_errors() + 1);
  TEST_FAIL();
  while (1) { }
}

static int clear_status(uint32_t mask)
{
  uint32_t n;
  MEGASOC_RESETCTRL->RESET_STATUS = mask;
  for (n = 0; n < POLL_TIMEOUT; n++)
    if ((MEGASOC_RESETCTRL->RESET_STATUS & mask) == 0u) return 0;
  return 1;
}

static void save_errors(void) { mem_wr(PW_ERRORS, (uint32_t)total_errors()); g_errors = 0; }

static void rec_entry(const char *cause)
{
  printf("USRT_REC: %s cause=%s inst=usrt1 state=0x%08x ctrl=0x%08x intstatus=0x%08x bauddiv=0x%08x\n", V13,
         cause, (unsigned)g_u1[R_ST], (unsigned)g_u1[R_CT], (unsigned)g_u1[R_IS], (unsigned)g_u1[R_BD]);
  printf("USRT_REC: %s cause=%s inst=usrt0 state=0x%08x ctrl=0x%08x intstatus=0x%08x bauddiv=0x%08x\n", V13,
         cause, (unsigned)g_u0[R_ST], (unsigned)g_u0[R_CT], (unsigned)g_u0[R_IS], (unsigned)g_u0[R_BD]);
}

// ---------------------------------------------------------------- 013 Phase A
static void phase_a_013(int wdog, uint32_t next_phase)
{
  uint32_t ct, bd, is;
  int ok;

  printf("[%s] Phase-A for %s: program USRT1 non-zero, set INTSTATUS[0], then reset\n", V13,
         wdog ? "watchdog reset" : "SWRESET");
  u1_quiesce();
  u_wr(1, U_BAUD, BAUD_USE);
  u_wr(1, U_CTRL, A_CTRL);
  u_wr(1, U_INT, IS_MASK);
  ok = tx1(wdog ? 0x14u : 0x13u);
  ok = ok && u_wait(1, U_STATE, ST_TXFULL, 0u, TX_WAIT) && u_wait(1, U_INT, IS_TX, IS_TX, TX_WAIT);
  u_wr(1, U_BAUD, A_BAUD);
  ct = u_rd(1, U_CTRL);
  bd = u_rd(1, U_BAUD);
  is = u_rd(1, U_INT);
  printf("USRT_REC: %s pre_reset cause=%s pre_ctrl=0x%x pre_bauddiv=0x%x pre_intstatus=0x%x pre_state=0x%x\n",
         V13, wdog ? "wdogreset" : "swreset", (unsigned)ct, (unsigned)bd, (unsigned)is, (unsigned)u_rd(1, U_STATE));
  ck(V13, "Phase A: TX byte sent and INTSTATUS[0] set", 1, (unsigned)ok);
  ck(V13, "Phase A: USRT1 CTRL[6:0] readback 0x3F (non-zero)", A_CTRL, ct & CT_MASK);
  ck(V13, "Phase A: USRT1 BAUDDIV[19:0] readback 0x5A5A5 (non-zero)", A_BAUD, bd & BAUD_MASK);
  ck(V13, "Phase A: USRT1 INTSTATUS[0]=1 (non-zero status)", IS_TX, is & IS_TX);
  if (g_errors) fail_and_stop("Phase A precondition failed (no reset done)");
  if (clear_status(RESET_STATUS_ALL_Msk)) fail_and_stop("RESET_STATUS not cleared before the request");
  mem_wr(PW_PHASE, next_phase);
  save_errors();

  if (!wdog) {
    printf("[%s] Phase-A: RESET_REQ.SWRESET\n", V13);
    (void)u_wait(0, U_STATE, ST_TXFULL, 0u, TX_WAIT);
    MEGASOC_RESETCTRL->RESET_REQ = RESET_REQ_SWRESET_Msk;
    spin(SPIN_NO_RESET);
    fail_and_stop("execution continued after RESET_REQ.SWRESET");
  }
  printf("[%s] Phase-A: watchdog INTEN|RESEN, WDOGLOAD=0x%x, no WDOGINTCLR\n", V13, (unsigned)WDOG_LOAD_RES);
  (void)u_wait(0, U_STATE, ST_TXFULL, 0u, TX_WAIT);
  CMSDK_WDOG->WDOGCONTROL = 0x0u;
  CMSDK_WDOG->WDOGINTCLR  = 1u;
  CMSDK_WDOG->WDOGLOAD    = WDOG_LOAD_RES;
  CMSDK_WDOG->WDOGCONTROL = CMSDK_WDOG_CONTROL_INTEN_Msk | CMSDK_WDOG_CONTROL_RESEN_Msk;
  spin(SPIN_NO_RESET);
  fail_and_stop("no watchdog reset within the wait");
}

// ---------------------------------------------------------------- 013 Phase B
static void phase_b_013(uint32_t entry, uint32_t cause_msk, const char *cause)
{
  char w[80];
  printf("[%s] Phase-B after %s: entry RESET_STATUS=0x%08x\n", V13, cause, (unsigned)entry);
  rec_entry(cause);
  ck(V13, "RESET_STATUS = exactly the cause bit", cause_msk, entry & RESET_STATUS_ALL_Msk);
  ck(V13, "RESET_STATUS cause bit W1C clear (0 = cleared)", 0u, (uint32_t)clear_status(cause_msk));
  snprintf(w, sizeof(w), "U1 STATE[3:0] after %s", cause);
  ck(V13, w, 0, g_u1[R_ST] & ST_MASK);
  snprintf(w, sizeof(w), "U1 CTRL[6:0] after %s", cause);
  ck(V13, w, 0, g_u1[R_CT] & CT_MASK);
  snprintf(w, sizeof(w), "U1 INTSTATUS[3:0] after %s", cause);
  ck(V13, w, 0, g_u1[R_IS] & IS_MASK);
  snprintf(w, sizeof(w), "U1 BAUDDIV[19:0] after %s", cause);
  ck(V13, w, 0, g_u1[R_BD] & BAUD_MASK);
  printf("USRT_REC: %s cause=%s inst=usrt1 upper state=0x%x ctrl=0x%x int=0x%x baud=0x%x\n", V13, cause,
         (unsigned)(g_u1[R_ST] & ~ST_MASK), (unsigned)(g_u1[R_CT] & ~CT_MASK), (unsigned)(g_u1[R_IS] & ~IS_MASK),
         (unsigned)(g_u1[R_BD] & ~BAUD_MASK));
  printf("USRT_REC: %s cause=%s inst=usrt0 boot_ctrl_0x03=%u boot_bauddiv_3=%u (record, boot-written)\n", V13,
         cause, (unsigned)((g_u0[R_CT] & CT_MASK) == U0_CON_CTRL), (unsigned)((g_u0[R_BD] & BAUD_MASK) == U0_CON_BAUD));
}

// ---------------------------------------------------------------- 015 Phase A
static void phase_a_015(void)
{
  uint32_t st = 0;
  int ok, n = 0;

  printf("[%s] Phase-A: ch1 stall (0xC3, 800 us), USRT1 byte pending, SWRESET in the stall\n", V15);
  u1_quiesce();
  u_wr(1, U_BAUD, BAUD_USE);
  u_wr(1, U_CTRL, CT_TXEN);
  if (clear_status(RESET_STATUS_ALL_Msk)) fail_and_stop("RESET_STATUS not cleared before the request");
  mem_wr(PW_PHASE, PH(2));
  save_errors();
  (void)u_wait(0, U_STATE, ST_TXFULL, 0u, TX_WAIT);
  // ---- no printf from the trigger to the reset ----
  ok = tx1(STALL_TRIG) && u_wait(1, U_STATE, ST_TXFULL, 0u, TX_WAIT);
  if (ok) {
    delay_cyc(2000u);                       // 20 us: trigger accepted, stall running
    while (n < N_PEND_MAX) {
      st = u_rd(1, U_STATE);
      if (st & ST_TXFULL) break;
      u_wr(1, U_DATA, 0x71u + (uint32_t)n);
      n++;
    }
    st = u_rd(1, U_STATE);
  }
  mem_wr(PW_N015, (uint32_t)n | (ok ? 0x100u : 0u));
  mem_wr(PW_ST015, st);
  if (!ok || !(st & ST_TXFULL)) {
    printf("USRT_REC: %s trigger_ok=%d accepted=%d state=0x%x\n", V15, ok, n, (unsigned)st);
    fail_and_stop("015 precondition: no USRT1 byte pending (TXFULL=1) before the reset");
  }
  MEGASOC_RESETCTRL->RESET_REQ = RESET_REQ_SWRESET_Msk;
  spin(SPIN_NO_RESET);
  fail_and_stop("execution continued after RESET_REQ.SWRESET (015)");
}

// ---------------------------------------------------------------- 015 checks
static void check_015(uint32_t entry)
{
  uint32_t n015 = mem_rd(PW_N015), st015 = mem_rd(PW_ST015);
  int k, nw = 0, clr;

  printf("[%s] after SWRESET with a pending ch1 byte: entry RESET_STATUS=0x%08x\n", V15, (unsigned)entry);
  rec_entry("swreset_pending_ch1");
  printf("USRT_REC: %s pre_reset trigger_ok=%u accepted_before_txfull=%u state_at_reset=0x%x bytes=0x71..\n",
         V15, (unsigned)((n015 >> 8) & 1u), (unsigned)(n015 & 0xFFu), (unsigned)st015);
  ck(V15, "pre-reset: stall trigger 0xC3 left USRT1", 1, (n015 >> 8) & 1u);
  ck(V15, "pre-reset: USRT1 TXFULL=1 (byte pending at the reset)", ST_TXFULL, st015 & ST_TXFULL);
  ck(V15, "RESET_STATUS = exactly SWRESET", RESET_STATUS_SWRESET_Msk, entry & RESET_STATUS_ALL_Msk);
  ck(V15, "RESET_STATUS SWRESET W1C clear (0 = cleared)", 0u, (uint32_t)clear_status(RESET_STATUS_SWRESET_Msk));
  ck(V15, "U1 STATE[0] TXFULL = 0 at main after the reset (not stuck)", 0, g_u1[R_ST] & ST_TXFULL);
  ck(V15, "U1 STATE[3:0] = 0 at main after the reset", 0, g_u1[R_ST] & ST_MASK);
  ck(V15, "U1 CTRL[6:0] = 0 at main after the reset", 0, g_u1[R_CT] & CT_MASK);
  u1_quiesce();
  u_wr(1, U_BAUD, BAUD_USE);
  u_wr(1, U_CTRL, CT_TXEN);
  for (k = 0; k < 8; k++) if (tx1(0x81u + (uint32_t)k)) nw++; else break;
  clr = u_wait(1, U_STATE, ST_TXFULL, 0u, TX_WAIT);
  ck(V15, "post-reboot: 8 bytes 0x81..0x88 written with the TXFULL poll in bound", 8, (unsigned)nw);
  ck(V15, "post-reboot: USRT1 TXFULL clears after the sequence", 1, (unsigned)clr);
  ck(V15, "post-reboot: STATE[2] TX overrun = 0", 0, u_rd(1, U_STATE) & ST_TXO);
  printf("USRT_REC: %s pending_byte_fate=offline (extdat_out.log: 13 C3 <prefix of 71..> 81..88 14)\n", V15);
  u1_quiesce();
}

int main(void)
{
  uint32_t entry, st, ph;
  int k;

  // FIRST: USRT1 and USRT0 registers before any write or print.
  for (k = 0; k < 2; k++) {
    uint32_t *d = k ? g_u0 : g_u1;
    int i = k ? 0 : 1;
    d[R_ST] = u_rd(i, U_STATE);
    d[R_CT] = u_rd(i, U_CTRL);
    d[R_IS] = u_rd(i, U_INT);
    d[R_BD] = u_rd(i, U_BAUD);
  }
  entry = MEGASOC_RESETCTRL->RESET_STATUS;

  UartStdOutInit();
  g_tag = "MEGASOC_USRT_RST";
  printf("MegaSoC USRT warm reset test, vplan %s %s; entry RESET_STATUS=0x%08x\n", V13, V15, (unsigned)entry);
  disable_irq();
  tmr_start();
  st = entry & RESET_STATUS_ALL_Msk;

  if ((st & RESET_STATUS_POR_Msk) &&
      !(st & (RESET_STATUS_SWRESET_Msk | RESET_STATUS_WDOG_Msk | RESET_STATUS_DBG_Msk))) {   // boot 1
    mem_wr(PW_ERRORS, 0u);
    mem_wr(PW_PHASE, PH(1));
    rec_entry("por");
    phase_a_013(0, PH(1));                                    // does not return
  }
  ph = mem_rd(PW_PHASE);
  printf("USRT_REC: %s phase_word=0x%08x\n", V13, (unsigned)ph);
  if (st == RESET_STATUS_SWRESET_Msk && ph == PH(1)) {        // boot 2
    phase_b_013(entry, RESET_STATUS_SWRESET_Msk, "swreset");
    phase_a_015();                                            // does not return
  }
  if (st == RESET_STATUS_SWRESET_Msk && ph == PH(2)) {        // boot 3
    check_015(entry);
    phase_a_013(1, PH(3));                                    // does not return
  }
  if (st == RESET_STATUS_WDOG_Msk && ph == PH(3)) {           // boot 4
    phase_b_013(entry, RESET_STATUS_WDOG_Msk, "wdogreset");
    tmr_restore();
    u1_quiesce();
    u_wr(1, U_BAUD, 0u);
    k = total_errors();
    mem_wr(PW_PHASE, 0u);
    printf("MEGASOC_USRT_RST: errors %d (all boots)\n", k);
    if (k == 0) TEST_PASS();
    else        TEST_FAIL();
    while (1) { }
  }
  fail_and_stop("unexpected entry RESET_STATUS / phase word combination");
  return 0;
}
