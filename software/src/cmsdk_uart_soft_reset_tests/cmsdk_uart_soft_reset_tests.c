//==============================================================================
// cmsdk_uart_soft_reset_tests.c -- MegaSoC CMSDK APB UART0/UART1 warm reset:
//                                  SWRESET (mid-frame) and watchdog reset
//                                  (tc_cmsdk_uart_soft_reset)
//
// Written 2026-11-22 (CMSDK UART close-out, Phase 4) by test-agent from
// verif/spec/megasoc_spec.md 5.12.1 (Table 4-7 reset column, T9), 5.12.3
// (PRESETn fact, reset row), 3.1 RESET_REQ/RESET_STATUS, 3.1.2, 6.2 reset FSM,
// 5.3 (watchdog RESEN) and the contract uart_cmsdk_programmers_model
// (registers, clock_reset_power_integration.presetn). No RTL read.
// Two-phase structure reused from pl011_soft_reset_tests /
// gic_reset_cause_sweep_tests: the retained marker is the reset controller's
// sticky RESET_STATUS cause register; the watchdog arming is the one of
// wdog_resen_reset_tests.
//
// vplan: MEGASOC-CUART-007 (cmsdk_uart_warm_reset_returns_to_reset_values)
//
// Boot chain (entry RESET_STATUS decides the phase; any other value fails):
//   boot 1, POR (0x10): POR values checked as a precondition, then Phase A,
//           cause SWRESET, with BOTH UARTs MID-FRAME at the reset.
//   boot 2, SWRESET (exactly 0x01): Phase B checks, then Phase A, cause WDOG
//           (real watchdog, WDOGCONTROL=INTEN|RESEN, no WDOGINTCLR), both
//           UARTs idle at the reset.
//   boot 3, WDOG (exactly 0x02): Phase B checks -> TEST PASSED/FAILED.
// Phase A, both UARTs: CTRL=0, BAUDDIV = 0x5A5A5 / 0xA5A5A (readback), then
//   BAUDDIV=0x1000 (usable, frame ~410 us; readback); TX_EN on both, then
//   CTRL=0x3F on both (readback); each UART sends one byte to the other and it
//   is left unread (STATE[1]=1); TX overrun by 3 writes (2nd-write TXFULL=1
//   required before the 3rd), UART1 first. Before the reset the four registers
//   are read back (these reads are the bench's pre_* values) and must be:
//   CTRL[6:0]=0x3F, BAUDDIV=0x1000, STATE[1]=1, STATE[2]=1, INTSTATUS[2]=1.
//   Mid-frame variant: RESET_STATUS is cleared, then the UART0 and the UART1
//   3-write sequences are followed at once by the pre reads of both and
//   RESET_REQ.SWRESET (no prints in between: both UARTs still shift the
//   ~820 us of their two frames). The mid-frame verdict is judged on UART1
//   (see the boot-vehicle note below); UART0 still transmits mid-frame.
// Phase B: the FIRST thing main() does (before UartStdOutInit, which writes
//   UART0) is to read STATE, CTRL, INTSTATUS, BAUDDIV of both UARTs (DATA not
//   read, C5). Required: RESET_STATUS = exactly the cause bit, W1C clears it;
//   STATE[3:0]=0, CTRL[6:0]=0 (so TXEN=CTRL[0]=0 disables the TXD pad, T9),
//   INTSTATUS[3:0]=0, BAUDDIV[19:0]=0. Upper bits recorded.
// Boot-vehicle limit (fix 2026-11-22, closure-run triage): on EVERY boot (POR,
//   SWRESET, watchdog) the bootloader (software/src/bootloader/bootloader.c)
//   calls UartStdOutInit() before this main(). That writes UART0 CTRL=0x00,
//   BAUDDIV=BAUDCLKDIV (100 MHz / 3125000 = 32 = 0x20, sw_lib
//   uart_stdout.c:33-41), CTRL=0x00. UART1 is never written before main().
//   So after each reset cause:
//   - UART1 proves the reset values (all four registers above) and is the
//     only instance with a CUARTCOV:RESET marker (the bench needs zero writes
//     before the reads);
//   - UART0 STATE/INTSTATUS must be at reset values and CTRL=0 (boot value =
//     reset value; TXEN=0); UART0 BAUDDIV must hold the boot value 0x20 and is
//     recorded as CUARTREC:RESET_BOOT_WRITTEN:U0:BAUDDIV:<val>:<cause>.
//
// Markers: CUARTCOV:RESET:SWRESET:U1:MID_FRAME, CUARTCOV:RESET:WDOGRESET:U1:IDLE;
//          CUARTREC:RESET_UPPER_BITS, CUARTREC:RESET_BOOT_WRITTEN.
// Knobs: TEST_VERBOSITY=1. Expected sim length: 3 boots (~5 ms each to main)
//   + ~2-3 ms of Phase A UART traffic per reset, about 20 ms in total.
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "sys_memory_map.h"
#include "megasoc_resetctrl.h"
#include "CMSDK.h"
#include "irq.h"
#include "cuart_common.h"

#define V "MEGASOC-CUART-007"

#define BD_A          0x1000u
#define WDOG_LOAD_RES 0x100u
#define SPIN_NO_RESET 2000000u
#define SETTLE_CYC    2000u
#define POLL_TIMEOUT  500000u

// UART0 BAUDDIV left by the bootloader's UartStdOutInit() on every boot:
// BAUDCLKDIV = 100000000 / 3125000 = 32 (sw_lib uart_stdout.c:33-35).
#define CU0_BOOT_BAUDDIV 0x20u

enum { CAUSE_SW = 0, CAUSE_WDOG = 1 };

static uint32_t g_v[2][4];    // STATE, CTRL, INTSTATUS, BAUDDIV at main() entry
static const unsigned long k_off[4] = { CU_STATE, CU_CTRL, CU_INT, CU_BAUD };
static const uint32_t k_msk[4] = { ST_MASK, CT_MASK, IS_MASK, BAUD_MASK };
static const char *k_nm[4] = { "STATE", "CTRL", "INTSTATUS", "BAUDDIV" };

static void fail_and_stop(const char *why, int errors)
{
  printf("[%s] FAIL: %s\n", V, why);
  printf("Total number of cmsdk_uart_soft_reset errors: %d\n", errors);
  printf("TEST FAILED\n");
  TEST_FAIL();
  while (1) { }
}

static int check_reset_values(const char *cause)
{
  int e = 0, i, k;
  char w[64];
  for (i = 0; i < 2; i++) {
    for (k = 0; k < 4; k++) {
      if (i == 0 && k_off[k] == CU_BAUD) {
        // UART0 BAUDDIV re-written by the bootloader on this boot (see header).
        snprintf(w, sizeof(w), "after %s: BAUDDIV = bootloader boot value", cause);
        e += cki(V, i, w, CU0_BOOT_BAUDDIV, g_v[i][k] & k_msk[k]);
        printf("CUARTREC:RESET_BOOT_WRITTEN:%s:BAUDDIV:0x%x:%s\n", CU_NAME(i),
               (unsigned)(g_v[i][k] & k_msk[k]), cause);
        continue;
      }
      snprintf(w, sizeof(w), "after %s: %s %s", cause, k_nm[k],
               (i == 0 && k_off[k] == CU_CTRL) ? "boot(=reset) value" : "reset value");
      e += cki(V, i, w, 0, g_v[i][k] & k_msk[k]);
    }
    e += cki(V, i, "TXEN = CTRL[0] = 0 (TXD pad disabled)", 0, g_v[i][1] & CT_TXEN);
    printf("CUARTREC:RESET_UPPER_BITS:%s:%s:0x%x:0x%x:0x%x:0x%x\n", CU_NAME(i), cause,
           (unsigned)(g_v[i][0] & ~ST_MASK), (unsigned)(g_v[i][1] & ~CT_MASK),
           (unsigned)(g_v[i][2] & ~IS_MASK), (unsigned)(g_v[i][3] & ~BAUD_MASK));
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

typedef struct { uint32_t s0, pre_to, s2, wrote3; } txo_seq_t;

// 3-write TX overrun (no prints inside).
static __attribute__((noinline)) void txo_seq(int s, txo_seq_t *r)
{
  uint32_t t0;
  r->s0 = cu_rd(s, CU_STATE);
  cu_wr(s, CU_DATA, 0x11u);
  t0 = tmr_now();
  while ((cu_rd(s, CU_STATE) & ST_TXFULL) && (uint32_t)(tmr_now() - t0) < 2u * BD_A) { }
  r->pre_to = cu_rd(s, CU_STATE) & ST_TXFULL;
  cu_wr(s, CU_DATA, 0x22u);
  r->s2 = cu_rd(s, CU_STATE);
  r->wrote3 = 0;
  if (r->s2 & ST_TXFULL) { cu_wr(s, CU_DATA, 0x33u); r->wrote3 = 1; }
}

// Pre-reset readback of the four registers (the bench's pre_* reads).
// Returns a bit mask of failed conditions (no prints, safe mid-frame).
static uint32_t pre_read(int i, uint32_t *pv, const txo_seq_t *r)
{
  uint32_t f = 0;
  int k;
  for (k = 0; k < 4; k++) pv[k] = cu_rd(i, k_off[k]);
  if ((pv[1] & CT_MASK) != 0x3Fu)        f |= 0x01u;
  if ((pv[3] & BAUD_MASK) != BD_A)       f |= 0x02u;
  if (!(pv[0] & ST_RXFULL))              f |= 0x04u;
  if (!(pv[0] & ST_TXO))                 f |= 0x08u;
  if (!(pv[2] & IS_TXO))                 f |= 0x10u;
  if (!(r->s2 & ST_TXFULL) || r->pre_to) f |= 0x20u;
  return f;
}

static void print_pre(int i, const uint32_t *pv, uint32_t f)
{
  printf("[%s] %s pre-reset: STATE=0x%x CTRL=0x%x INTSTATUS=0x%x BAUDDIV=0x%x fails=0x%x\n",
         V, CU_NAME(i), (unsigned)pv[0], (unsigned)pv[1], (unsigned)pv[2], (unsigned)pv[3],
         (unsigned)f);
  if (f) printf("[%s] fails: 1 CTRL!=3F 2 BAUDDIV!=1000 4 STATE[1]=0 8 STATE[2]=0 "
                "10 INTSTATUS[2]=0 20 TXFULL=0 at 3rd write\n", V);
}

static void phase_a(int cause)
{
  int e = 0, i;
  uint32_t pv0[4], pv1[4], f0, f1, ok0, ok1;
  txo_seq_t r0, r1;
  static const uint32_t k_pat[2][2] = { { 0x5A5A5u, 0xA5A5Au }, { 0xA5A5Au, 0x5A5A5u } };

  disable_irq();
  tmr_start();
  printf("[%s] Phase-A for %s: program, perturb, then reset\n", V,
         cause == CAUSE_SW ? "SWRESET (UART0 mid-frame)" : "watchdog reset (idle)");
  e += ck(V, "GPIO1 ALTFUNC[3:0] selects UART0/UART1 on P1[3:0]", 0xF, cu_altfunc());

  for (i = 0; i < 2; i++) {
    cu_quiesce(i);
    cu_wr(i, CU_BAUD, k_pat[cause][i]);
    e += cki(V, i, "BAUDDIV pattern write/readback", k_pat[cause][i], cu_rd(i, CU_BAUD) & BAUD_MASK);
    cu_wr(i, CU_BAUD, BD_A);
    e += cki(V, i, "BAUDDIV usable value write/readback", BD_A, cu_rd(i, CU_BAUD) & BAUD_MASK);
  }
  cu_enable(0x3Fu, 0x3Fu);
  for (i = 0; i < 2; i++) e += cki(V, i, "CTRL=0x3F write/readback", 0x3Fu, cu_rd(i, CU_CTRL) & CT_MASK);
  if (e) fail_and_stop("Phase-A register programming failed, no reset", e);

  // One byte each way, left unread.
  cu_wr(0, CU_DATA, 0x3Cu);
  cu_wr(1, CU_DATA, 0xC3u);
  ok1 = (uint32_t)cu_wait(1, CU_STATE, ST_RXFULL, ST_RXFULL, 3u * FRAME_CYC(BD_A));
  ok0 = (uint32_t)cu_wait(0, CU_STATE, ST_RXFULL, ST_RXFULL, 3u * FRAME_CYC(BD_A));
  cu_wait_quiet(BD_A);
  e += cki(V, 1, "received the byte from UART0 (RXFULL)", 1, ok1);
  e += cki(V, 0, "received the byte from UART1 (RXFULL)", 1, ok0);
  if (e) fail_and_stop("Phase-A RX byte not received, no reset", e);

  if (cause == CAUSE_SW) {
    if (clear_status(RESET_STATUS_ALL_Msk))
      fail_and_stop("RESET_STATUS not cleared before the request", 1);
    printf("[%s] Phase-A: UART0+UART1 3-write overrun then RESET_REQ.SWRESET at once\n", V);
    // --- critical: no prints from here to the reset (both UARTs mid-frame;
    //     UART1 mid-frame is the judged one, see header) ---
    txo_seq(0, &r0);
    txo_seq(1, &r1);
    f0 = pre_read(0, pv0, &r0);
    f1 = pre_read(1, pv1, &r1);
    if (f0 | f1) {
      print_pre(0, pv0, f0);
      print_pre(1, pv1, f1);
      fail_and_stop("Phase-A readback not as programmed, no reset", 1);
    }
    MEGASOC_RESETCTRL->RESET_REQ = RESET_REQ_SWRESET_Msk;
    delay_cyc(SPIN_NO_RESET);
    fail_and_stop("execution continued after RESET_REQ.SWRESET", 1);
  }

  // Watchdog: UART1 then UART0 overrun, then let both UARTs go idle.
  txo_seq(1, &r1);
  txo_seq(0, &r0);
  delay_cyc(2u * FRAME_CYC(BD_A) + QUIET_CYC(BD_A));
  f1 = pre_read(1, pv1, &r1);
  f0 = pre_read(0, pv0, &r0);
  print_pre(0, pv0, f0);
  print_pre(1, pv1, f1);
  if (f0 | f1) fail_and_stop("Phase-A readback not as programmed, no reset", 1);
  if (clear_status(RESET_STATUS_ALL_Msk))
    fail_and_stop("RESET_STATUS not cleared before the request", 1);
  printf("[%s] Phase-A: arming watchdog INTEN|RESEN, WDOGLOAD=0x%x, no WDOGINTCLR\n", V,
         (unsigned)WDOG_LOAD_RES);
  CMSDK_WDOG->WDOGCONTROL = 0x0u;
  CMSDK_WDOG->WDOGINTCLR  = 1u;
  CMSDK_WDOG->WDOGLOAD    = WDOG_LOAD_RES;
  CMSDK_WDOG->WDOGCONTROL = CMSDK_WDOG_CONTROL_INTEN_Msk | CMSDK_WDOG_CONTROL_RESEN_Msk;
  delay_cyc(SPIN_NO_RESET);
  fail_and_stop("no watchdog reset (WDOGRES) within the wait", 1);
}

static int phase_b(uint32_t entry, uint32_t cause_msk, const char *cause, const char *act1)
{
  int e = 0, ec, i;
  tmr_start();
  printf("[%s] Phase-B after %s: RESET_STATUS=0x%08x\n", V, cause, (unsigned)entry);
  for (i = 0; i < 2; i++)
    printf("[%s] %s after %s: STATE=0x%x CTRL=0x%x INTSTATUS=0x%x BAUDDIV=0x%x\n", V,
           CU_NAME(i), cause, (unsigned)g_v[i][0], (unsigned)g_v[i][1], (unsigned)g_v[i][2],
           (unsigned)g_v[i][3]);
  e += ck(V, "RESET_STATUS = exactly the cause bit", cause_msk, entry & RESET_STATUS_ALL_Msk);
  e += ck(V, "RESET_STATUS cause bit W1C clear", 0, (uint32_t)clear_status(cause_msk));
  ec = check_reset_values(cause);
  e += ec;
  // U1 only: UART0 was written by the bootloader before these reads (header).
  if (e == 0) printf("CUARTCOV:RESET:%s:U1:%s\n", cause, act1);
  return e;
}

int main(void)
{
  int errors = 0, i, k;
  uint32_t entry, st;

  // FIRST: UART registers before any UART write or print.
  for (i = 0; i < 2; i++)
    for (k = 0; k < 4; k++) g_v[i][k] = cu_rd(i, k_off[k]);
  entry = MEGASOC_RESETCTRL->RESET_STATUS;

  UartStdOutInit();
  printf("MegaSoC CMSDK UART warm reset test (tc_cmsdk_uart_soft_reset), vplan %s\n", V);
  printf("[%s] entry RESET_STATUS=0x%08x\n", V, (unsigned)entry);
  st = entry & RESET_STATUS_ALL_Msk;

  if (st == RESET_STATUS_SWRESET_Msk) {           // boot 2
    errors = phase_b(entry, RESET_STATUS_SWRESET_Msk, "SWRESET", "MID_FRAME");
    if (errors) fail_and_stop("checks after SWRESET failed", errors);
    phase_a(CAUSE_WDOG);                          // does not return
  }
  if (st == RESET_STATUS_WDOG_Msk) {              // boot 3
    errors = phase_b(entry, RESET_STATUS_WDOG_Msk, "WDOGRESET", "IDLE");
    printf("Total number of cmsdk_uart_soft_reset errors: %d\n", errors);
    if (errors == 0) { printf("TEST PASSED\n"); TEST_PASS(); }
    else             { printf("TEST FAILED\n"); TEST_FAIL(); }
    while (1) { }
  }
  if ((st & RESET_STATUS_POR_Msk) &&
      !(st & (RESET_STATUS_SWRESET_Msk | RESET_STATUS_WDOG_Msk | RESET_STATUS_DBG_Msk))) {
    tmr_start();
    errors = check_reset_values("POR");           // precondition only
    if (errors) fail_and_stop("POR precondition: UART registers not at reset values", errors);
    phase_a(CAUSE_SW);                            // does not return
  }
  fail_and_stop("unexpected entry RESET_STATUS", 1);
  return 0;
}
