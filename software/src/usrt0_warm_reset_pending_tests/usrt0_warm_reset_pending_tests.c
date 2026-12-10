//==============================================================================
// usrt0_warm_reset_pending_tests.c -- MegaSoC USRT0 (console, EXTIO ch0) link
//                                     recovery after a SWRESET taken while a
//                                     console byte is pending under a bounded
//                                     ch0 stall (R2 on channel 0), batch B
//
// Written 2026-11-25 by test-agent from verif/spec/megasoc_spec.md 5.15.4 (USRT0
// TX row, ADP banner after SYS_HRESETn release), 5.15.6 (R2, reset table,
// sequencing: ADP/EXTIO leave reset ~4 cycles before the USRTs), 5.15.9 (reset
// row, bench gap G2), 11 A41, 3.1 RESET_REQ/RESET_STATUS, 6.2 (SRAM survives a
// SW reset), the contract usrt_programmers_model and BENCH.md "USRT bench
// support" (ch0 stall). Black boxes: USRT, ADP, EXTIO; no RTL read.
//
// Plusargs (manifest run line):
//   +EXTIO_CH0_STALL_TRIGGER=01 +EXTIO_CH0_STALL_CYCLES=200000 +EXTIO_CH0_LOG
// Trigger 0x01: ch0 carries boot text, ADP banner/responses (none: adp.cmd is
// empty) and printf text, all printable ASCII + CR/LF, so 0x01 appears only
// when this program writes it. The stall (800 us) is ended by nRESET only, so
// it outlives the SW reset; the reboot's boot banner simply waits for it.
//
//  boot 1 POR     : console drained; 0x01 straight to DATA; after it left USRT0
//                   + 20 us, the bytes "<PND>abc..." are written until a read of
//                   STATE before a write shows TXFULL=1 (no overrun write); the
//                   count and STATE go to SRAM 0x0080_E100 (dc cvac); RESET_STATUS
//                   W1C; RESET_REQ.SWRESET. No printf from the trigger on.
//  boot 2 SWRESET : checks + known sequence "USRT014_SEQ[" '0'..'Z' "]USRT014_END".
//
// vplan MEGASOC-USRT-014:
//   ASSERTED (software): pre-reset trigger left USRT0 and TXFULL=1 was read
//     (pending byte, precondition carried in SRAM); RESET_STATUS = exactly
//     SWRESET; after reboot USRT0 TXFULL clears within 4 ms (not stuck) and the
//     whole marker sequence is written with the TXFULL poll in bound; STATE[2]=0.
//   ASSERTED (OFFLINE, manifest notes, prints USRT014_OFFLINE PASS): in
//     logs/extadp_out.log the sequence "USRT014_SEQ[0..Z]USRT014_END" appears
//     exactly once and in order, and the boot banner "***SoCLabs MegaSoC***"
//     appears twice (console works after the reboot).
//   RECORDED: bytes accepted before TXFULL=1, USRT0 registers at main after the
//     reset, pending byte fate (which "<PND>..." bytes reached the log, A41),
//     ADP banner " 0x50c1ab04" count/position (interleave, A41).
// Expected sim length: 2 boots (~5 ms each) + 1 ms.
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "sys_memory_map.h"
#include "megasoc_resetctrl.h"
#include "irq.h"
#include "usrt_common.h"
#include "usrt0_common.h"

#define V14 "MEGASOC-USRT-014"

#define PW_BASE       0x0080E100UL
#define PW_PHASE      (PW_BASE + 0x0UL)
#define PW_N          (PW_BASE + 0x4UL)
#define PW_ST         (PW_BASE + 0x8UL)
#define PH1           0x05A7B141u
#define CH0_TRIG      0x01u
#define SPIN_NO_RESET 4000000u
#define POLL_TIMEOUT  200000u

static const char k_pend[] = "<PND>abcdefghijklmnopqrstuvwxyz0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";

static void spin(uint32_t n) { volatile uint32_t k; for (k = 0; k < n; k++) { } }

static int clear_status(uint32_t mask)
{
  uint32_t n;
  MEGASOC_RESETCTRL->RESET_STATUS = mask;
  for (n = 0; n < POLL_TIMEOUT; n++)
    if ((MEGASOC_RESETCTRL->RESET_STATUS & mask) == 0u) return 0;
  return 1;
}

static void stop(void)
{
  printf("MEGASOC_USRT_U0RST: errors %d\n", g_errors);
  if (g_errors == 0) TEST_PASS();
  else               TEST_FAIL();
  while (1) { }
}

static void boot1(void)
{
  uint32_t st = 0;
  int ok, n = 0, lim = (int)sizeof(k_pend) - 1;

  printf("[%s] boot 1 (POR): ch0 stall, console byte pending, SWRESET in the stall\n", V14);
  if (clear_status(RESET_STATUS_ALL_Msk)) { fail(V14, "RESET_STATUS not cleared before the request"); stop(); }
  mem_wr(PW_PHASE, PH1);
  (void)u0_idle();
  // ---- no printf from the trigger to the reset ----
  ok = tx0(CH0_TRIG) && u_wait(0, U_STATE, ST_TXFULL, 0u, TX_WAIT);
  if (ok) {
    delay_cyc(2000u);                     // 20 us: trigger through ADP + EXTIO, stall running
    while (n < lim) {
      st = u_rd(0, U_STATE);
      if (st & ST_TXFULL) break;
      u_wr(0, U_DATA, (uint8_t)k_pend[n]);
      n++;
    }
    st = u_rd(0, U_STATE);
  }
  mem_wr(PW_N, (uint32_t)n | (ok ? 0x100u : 0u));
  mem_wr(PW_ST, st);
  if (!ok || !(st & ST_TXFULL)) {
    // Precondition failed; wait for the stall to end before printing.
    (void)u_wait(0, U_STATE, ST_TXFULL, 0u, TX_WAIT);
    printf("USRT_REC: %s trigger_ok=%d accepted=%d state=0x%x\n", V14, ok, n, (unsigned)st);
    fail(V14, "precondition: no USRT0 byte pending (TXFULL=1) before the reset");
    mem_wr(PW_PHASE, 0u);
    stop();
  }
  MEGASOC_RESETCTRL->RESET_REQ = RESET_REQ_SWRESET_Msk;
  spin(SPIN_NO_RESET);
  (void)u_wait(0, U_STATE, ST_TXFULL, 0u, TX_WAIT);
  fail(V14, "execution continued after RESET_REQ.SWRESET");
  stop();
}

static void boot2(uint32_t entry, const uint32_t *u0)
{
  uint32_t pn = mem_rd(PW_N), pst = mem_rd(PW_ST), t0, hold;
  int clr, nb, k;
  char seq[44];

  mem_wr(PW_PHASE, 0u);
  t0 = tmr_now();
  clr = u_wait(0, U_STATE, ST_TXFULL, 0u, TX_WAIT);
  hold = tmr_now() - t0;
  printf("[%s] boot 2 (SWRESET): entry RESET_STATUS=0x%08x\n", V14, (unsigned)entry);
  printf("USRT_REC: %s pre_reset trigger_ok=%u accepted_before_txfull=%u state_at_reset=0x%x\n", V14,
         (unsigned)((pn >> 8) & 1u), (unsigned)(pn & 0xFFu), (unsigned)pst);
  printf("USRT_REC: %s at_main state=0x%x ctrl=0x%x intstatus=0x%x bauddiv=0x%x txfull_clear_pclk=%u\n", V14,
         (unsigned)u0[0], (unsigned)u0[1], (unsigned)u0[2], (unsigned)u0[3], (unsigned)hold);
  ck(V14, "pre-reset: stall trigger 0x01 left USRT0", 1, (pn >> 8) & 1u);
  ck(V14, "pre-reset: USRT0 TXFULL=1 (console byte pending at the reset)", ST_TXFULL, pst & ST_TXFULL);
  ck(V14, "RESET_STATUS = exactly SWRESET", RESET_STATUS_SWRESET_Msk, entry & RESET_STATUS_ALL_Msk);
  ck(V14, "RESET_STATUS SWRESET W1C clear (0 = cleared)", 0u, (uint32_t)clear_status(RESET_STATUS_SWRESET_Msk));
  ck(V14, "after reboot: USRT0 TXFULL clears within 4 ms (not stuck)", 1, (unsigned)clr);
  for (k = 0; k < 43; k++) seq[k] = (char)(0x30 + k);   // '0'..'Z'
  seq[43] = '\0';
  nb = u0_puts("\nUSRT014_SEQ[");
  nb += u0_puts(seq);
  nb += u0_puts("]USRT014_END\n");
  clr = u_wait(0, U_STATE, ST_TXFULL, 0u, TX_WAIT);
  ck(V14, "after reboot: known console sequence written in bound (13+43+13 bytes)", 69, (unsigned)nb);
  ck(V14, "after reboot: TXFULL clears after the sequence", 1, (unsigned)clr);
  ck(V14, "after reboot: USRT0 STATE[2] = 0", 0, u_rd(0, U_STATE) & ST_TXO);
  printf("USRT_REC: %s pending_byte_fate=offline (which of \"<PND>abc..\" reached extadp_out.log)\n", V14);
  printf("USRT_REC: %s banner_interleave=offline (position of \" 0x50c1ab04\" vs console bytes)\n", V14);
  stop();
}

int main(void)
{
  uint32_t entry, st, u0[4];

  u0[0] = u_rd(0, U_STATE);
  u0[1] = u_rd(0, U_CTRL);
  u0[2] = u_rd(0, U_INT);
  u0[3] = u_rd(0, U_BAUD);
  entry = MEGASOC_RESETCTRL->RESET_STATUS;
  UartStdOutInit();
  g_tag = "MEGASOC_USRT_U0RST";
  disable_irq();
  tmr_start();
  st = entry & RESET_STATUS_ALL_Msk;

  if ((st & RESET_STATUS_POR_Msk) &&
      !(st & (RESET_STATUS_SWRESET_Msk | RESET_STATUS_WDOG_Msk | RESET_STATUS_DBG_Msk))) {
    printf("MegaSoC USRT0 warm reset with a pending console byte, vplan %s\n", V14);
    boot1();
  }
  if (st == RESET_STATUS_SWRESET_Msk && mem_rd(PW_PHASE) == PH1) boot2(entry, u0);
  printf("MegaSoC USRT0 warm reset test: entry RESET_STATUS=0x%08x\n", (unsigned)entry);
  fail(V14, "unexpected entry RESET_STATUS / phase word combination");
  stop();
  return 0;
}
