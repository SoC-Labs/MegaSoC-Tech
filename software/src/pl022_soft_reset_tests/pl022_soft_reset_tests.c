//==============================================================================
// pl022_soft_reset_tests.c -- MegaSoC PL022 SSP warm resets from a dirty
//                             state: RESET_REQ.SWRESET (mid-frame on the pads)
//                             and watchdog reset (LBM=1 traffic)
//                             (tc_pl022_soft_reset)
//
// Written 2026-11-22 (PL022 8-path close-out) by test-agent from
// verif/spec/megasoc_spec.md 5.5.2 (reset column), 5.5.4 (reset table: cold,
// warm and soft reset all reach the block as SYS_PRESETn), 5.5.8 reset row,
// 3.1 RESET_REQ / RESET_STATUS, 3.1.2, 6.2, 5.3 (watchdog RESEN), 11 A32(6),
// the contract pl022_programmers_model and BENCH.md "PL022 SPI responder and
// pad checker". No RTL read. Two-phase structure reused from
// cmsdk_uart_soft_reset_tests / pl011_soft_reset_tests (sticky RESET_STATUS).
//
// vplan: MEGASOC-PL022-002 (b) dirty state then reset, causes WDOG and SWRESET
//
// Boot chain (entry RESET_STATUS decides the phase; any other value fails):
//   boot 1, POR: reset values checked as precondition (no marker, the cold
//     marker belongs to pl022_reg_reset_tests), PL022RESP:ON, Phase A cause
//     SWRESET with frames ON THE PADS (LBM=0, responder; the optional
//     mid-frame variant of the vplan item).
//   boot 2, exactly SWRESET: Phase B checks, then Phase A cause WDOG with
//     LBM=1 traffic (the vplan Phase A as written).
//   boot 3, exactly WDOG: Phase B checks, PL022RESP:OFF -> verdict.
// Phase A (both causes): SSE=0; SSPCR0=0xA5C7 (SCR=0xA5, SPH=1, SPO=1, FRF=00,
//   DSS=0111: one SCLK = 12*166 = 1992 PCLK, one 8-bit word ~16k PCLK),
//   SSPCPSR=0x0C, SSPIMSC=0xF, SSPDMACR=0x3, 8 TX words primed, SSPCR1 =
//   SSE (+LBM for WDOG). Wait for RNE=1, then ~2 more word times. Pre-reset
//   reads (the bench's pre_* values) must show CR0=0xA5C7, CPSR=0x0C,
//   IMSC=0xF, DMACR=0x3, CR1 as written, SR.TFE=0 (TX still queued),
//   SR.RNE=1 (>=1, about 3 unread RX words), SR.BSY=1 (frame in progress).
//   Then PL022COV:RESET_DIRTY:FIFOS_NONEMPTY_BEFORE_RESET, one more line, and
//   the reset (no SSPDR read; TX traffic still running: ~5 words = ~0.8 ms
//   left when the reset hits).
// Phase B: FIRST action of main() reads the 9 registers (CR0, CR1, SR, CPSR,
//   IMSC, RIS, MIS, DMACR, TCR) before any PL022 write or print. Required:
//   RESET_STATUS == exactly the cause bit, W1C clears it; every register at
//   its reset value (0x0000, 0x0, 0x03, 0x00, 0x0, 0x8, 0x0, 0x0, 0x0),
//   [31:16]=0. SSPDR is never read after a reset (contents undefined).
//
// Markers: PL022COV:RESET_DIRTY:FIFOS_NONEMPTY_BEFORE_RESET (twice),
//   PL022COV:RESET:SWRESET:ALL, PL022COV:RESET:WDOG:ALL,
//   PL022COV:RESET_CHAR:MIDFRAME_PAD_STATE_RECORDED (boot 2: the pad state
//   after the mid-frame reset is the bench's MEGASOC_PL022_IDLE record).
// Knobs: TEST_VERBOSITY=1. Expected sim length: 3 boots (~6.5 ms each to
//   main) + ~0.5 ms of PL022 traffic per Phase A + ~30 lines, about 25 ms.
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "sys_memory_map.h"
#include "megasoc_resetctrl.h"
#include "CMSDK.h"
#include "pl022_common.h"

#define V "MEGASOC-PL022-002"

#define PA_CR0   0xA5C7u
#define PA_CPSR  0x0Cu
#define PA_IMSC  0xFu
#define PA_DMACR 0x3u
#define PA_T     (12u * 166u)            // PCLK per SCLK period
#define PA_WORD  (9u * PA_T)             // one SPH=1 word, PCLK (8 bits + margin)

#define WDOG_LOAD_RES 0x100u
#define SPIN_NO_RESET 4000000u
#define SETTLE_CYC    2000u
#define POLL_TIMEOUT  500000u

enum { CAUSE_SW = 0, CAUSE_WDOG = 1 };

#define N_RST 9
static const unsigned long k_off[N_RST] = {
  P22_CR0, P22_CR1, P22_SR, P22_CPSR, P22_IMSC, P22_RIS, P22_MIS, P22_DMACR, P22_TCR };
static const char *k_nm[N_RST] = { "CR0", "CR1", "SR", "CPSR", "IMSC", "RIS", "MIS", "DMACR", "TCR" };
static const uint32_t k_msk[N_RST] = { 0xFFFFu, 0xFu, 0x1Fu, 0xFFu, 0xFu, 0xFu, 0xFu, 0x3u, 0x3u };
static const uint32_t k_val[N_RST] = { 0x0000u, 0x0u, 0x03u, 0x00u, 0x0u, 0x8u, 0x0u, 0x0u, 0x0u };

static uint32_t g_v[N_RST];

static void fail_and_stop(const char *why, int errors)
{
  printf("[%s] FAIL: %s\n", V, why);
  printf("Total number of pl022_soft_reset errors: %d\n", errors);
  printf("TEST FAILED\n");
  TEST_FAIL();
  while (1) { }
}

static int check_reset_values(const char *cause)
{
  int e = 0, k;
  char w[64];
  printf("[%s] after %s: CR0=%x CR1=%x SR=%x CPSR=%x IMSC=%x RIS=%x MIS=%x DMACR=%x TCR=%x\n",
         V, cause, (unsigned)g_v[0], (unsigned)g_v[1], (unsigned)g_v[2], (unsigned)g_v[3],
         (unsigned)g_v[4], (unsigned)g_v[5], (unsigned)g_v[6], (unsigned)g_v[7], (unsigned)g_v[8]);
  for (k = 0; k < N_RST; k++) {
    snprintf(w, sizeof(w), "after %s: %s reset value", cause, k_nm[k]);
    e += ck(V, w, k_val[k], g_v[k] & k_msk[k]);
    snprintf(w, sizeof(w), "after %s: %s [31:16]", cause, k_nm[k]);
    e += ck(V, w, 0, g_v[k] >> 16);
  }
  return e;
}

static int clear_status(uint32_t mask)
{
  unsigned int n;
  MEGASOC_RESETCTRL->RESET_STATUS = mask;
  delay_cyc(SETTLE_CYC);
  for (n = 0; n < POLL_TIMEOUT; n++)
    if ((MEGASOC_RESETCTRL->RESET_STATUS & mask) == 0u) return 0;
  return 1;
}

static void phase_a(int cause)
{
  static const uint32_t k_tx[8] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88 };
  uint32_t cr1 = CR1_SSE | (cause == CAUSE_WDOG ? CR1_LBM : 0u);
  uint32_t pv[N_RST], f = 0;
  unsigned int i;
  int e = 0, rne;

  disable_irq();
  printf("[%s] Phase-A for %s: program, prime 8 words, enable, reset mid-traffic\n", V,
         cause == CAUSE_SW ? "SWRESET (LBM=0, pads, mid-frame)" : "watchdog reset (LBM=1)");
  if (cause == CAUSE_SW)
    e += ck(V, "GPIO1 ALTFUNC[7:4] selects the PL022 on P1[7:4]", 0xF, p22_altfunc_7_4());
  if (clear_status(RESET_STATUS_ALL_Msk))
    fail_and_stop("RESET_STATUS not cleared before the request", 1);

  p22_disable_drain();
  p22_wr(P22_CR0, PA_CR0);
  p22_wr(P22_CPSR, PA_CPSR);
  p22_wr(P22_IMSC, PA_IMSC);
  p22_wr(P22_DMACR, PA_DMACR);
  if (cause == CAUSE_WDOG) p22_wr(P22_CR1, CR1_LBM);   // LBM written while SSE=0
  for (i = 0; i < 8u; i++) p22_wr(P22_DR, k_tx[i]);
  e += ck(V, "Phase-A 8 words primed: SSPSR.TNF=0", 0, p22_rd(P22_SR) & SR_TNF);
  if (e) fail_and_stop("Phase-A precondition failed, no reset", e);
  // A full line after the last command line (none here) and before SSE=1.
  printf("[%s] Phase-A: SSE=1 now, CR1=0x%x\n", V, (unsigned)cr1);

  // --- critical: no prints from here until the pre-reset checks ---
  p22_wr(P22_CR1, cr1);
  rne = wait_reg(P22_BASE + P22_SR, SR_RNE, SR_RNE, 4u * PA_WORD + 20000u);
  delay_cyc(2u * PA_WORD);
  for (i = 0; i < N_RST; i++) pv[i] = p22_rd(k_off[i]);   // the bench's pre_* reads
  if (!rne)                                   f |= 0x001u;
  if ((pv[0] & 0xFFFFu) != PA_CR0)            f |= 0x002u;
  if ((pv[1] & 0xFu) != cr1)                  f |= 0x004u;
  if ((pv[3] & 0xFFu) != PA_CPSR)             f |= 0x008u;
  if ((pv[4] & 0xFu) != PA_IMSC)              f |= 0x010u;
  if ((pv[7] & 0x3u) != PA_DMACR)             f |= 0x020u;
  if (pv[2] & SR_TFE)                         f |= 0x040u;   // TX must still be queued
  if (!(pv[2] & SR_RNE))                      f |= 0x080u;   // unread RX words
  if (!(pv[2] & SR_BSY))                      f |= 0x100u;   // frame in progress
  if (f) {
    printf("[%s] pre-reset CR0=%x CR1=%x SR=%x CPSR=%x IMSC=%x RIS=%x DMACR=%x fails=0x%x\n", V,
           (unsigned)pv[0], (unsigned)pv[1], (unsigned)pv[2], (unsigned)pv[3], (unsigned)pv[4],
           (unsigned)pv[5], (unsigned)pv[7], (unsigned)f);
    printf("[%s] fails: 1 no RX 2 CR0 4 CR1 8 CPSR 10 IMSC 20 DMACR 40 TFE=1 80 RNE=0 100 BSY=0\n", V);
    fail_and_stop("Phase-A dirty state not as programmed, no reset", 1);
  }
  printf("PL022COV:RESET_DIRTY:FIFOS_NONEMPTY_BEFORE_RESET\n");
  printf("[%s] pre-reset SR=0x%x RIS=0x%x MIS=0x%x (TFE=0 RNE=1 BSY=1)\n", V,
         (unsigned)pv[2], (unsigned)pv[5], (unsigned)pv[6]);

  if (cause == CAUSE_SW) {
    // spec 3.1: RESET_REQ.SWRESET -> reset FSM -> SYS_PRESETn (PL022 PRESETn = nSSPRST)
    MEGASOC_RESETCTRL->RESET_REQ = RESET_REQ_SWRESET_Msk;
    delay_cyc(SPIN_NO_RESET);
    fail_and_stop("execution continued after RESET_REQ.SWRESET", 1);
  }
  CMSDK_WDOG->WDOGCONTROL = 0x0u;
  CMSDK_WDOG->WDOGINTCLR  = 1u;
  CMSDK_WDOG->WDOGLOAD    = WDOG_LOAD_RES;
  CMSDK_WDOG->WDOGCONTROL = CMSDK_WDOG_CONTROL_INTEN_Msk | CMSDK_WDOG_CONTROL_RESEN_Msk;
  delay_cyc(SPIN_NO_RESET);
  fail_and_stop("no watchdog reset (WDOGRES) within the wait", 1);
}

static int phase_b(uint32_t entry, uint32_t cause_msk, const char *cause)
{
  int e = 0, ec;
  printf("[%s] Phase-B after %s: RESET_STATUS=0x%08x\n", V, cause, (unsigned)entry);
  e += ck(V, "RESET_STATUS = exactly the cause bit", cause_msk, entry & RESET_STATUS_ALL_Msk);
  e += ck(V, "RESET_STATUS cause bit W1C clear", 0, (uint32_t)clear_status(cause_msk));
  ec = check_reset_values(cause);
  e += ec;
  if (ec == 0) printf("PL022COV:RESET:%s:ALL\n", cause);
  return e;
}

int main(void)
{
  int errors = 0, k;
  uint32_t entry, st;

  // FIRST: PL022 registers before any PL022 write or print.
  for (k = 0; k < N_RST; k++) g_v[k] = p22_rd(k_off[k]);
  entry = MEGASOC_RESETCTRL->RESET_STATUS;

  UartStdOutInit();
  printf("MegaSoC PL022 warm reset test (tc_pl022_soft_reset), vplan %s(b)\n", V);
  printf("[%s] entry RESET_STATUS=0x%08x\n", V, (unsigned)entry);
  tmr_start();
  st = entry & RESET_STATUS_ALL_Msk;

  if (st == RESET_STATUS_SWRESET_Msk) {            // boot 2
    errors = phase_b(entry, RESET_STATUS_SWRESET_Msk, "SWRESET");
    if (errors) fail_and_stop("checks after SWRESET failed", errors);
    // Boot 1 only requests the SWRESET after checking TFE=0, RNE=1, BSY=1 with
    // the frames on the pads, so this reset was mid-frame.
    printf("PL022COV:RESET_CHAR:MIDFRAME_PAD_STATE_RECORDED\n");
    phase_a(CAUSE_WDOG);                           // does not return
  }
  if (st == RESET_STATUS_WDOG_Msk) {               // boot 3
    errors = phase_b(entry, RESET_STATUS_WDOG_Msk, "WDOG");
    printf("PL022RESP:OFF\n");
    tmr_restore();
    printf("Total number of pl022_soft_reset errors: %d\n", errors);
    if (errors == 0) { printf("TEST PASSED\n"); TEST_PASS(); }
    else             { printf("TEST FAILED\n"); TEST_FAIL(); }
    while (1) { }
  }
  if ((st & RESET_STATUS_POR_Msk) &&
      !(st & (RESET_STATUS_SWRESET_Msk | RESET_STATUS_WDOG_Msk | RESET_STATUS_DBG_Msk))) {
    errors = check_reset_values("POR");            // precondition only
    if (errors) fail_and_stop("POR precondition: PL022 registers not at reset values", errors);
    printf("PL022RESP:ON:%X\n", (unsigned)g_p22_seed);  // SSE=0 here; responder stays ON across resets
    printf("[%s] responder on, seed 0x%x\n", V, (unsigned)g_p22_seed);
    phase_a(CAUSE_SW);                             // does not return
  }
  fail_and_stop("unexpected entry RESET_STATUS", 1);
  return 0;
}
