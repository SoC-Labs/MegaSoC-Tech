//==============================================================================
// pl011_soft_reset_tests.c -- MegaSoC PL011 reset path, RESET_REQ.SWRESET
//                             half (tc_pl011_soft_reset)
//
// Written by test-agent from verif/spec/megasoc_spec.md §5.2.1 (reset table,
// UARTFR 0x090 derivation), §5.2.2 (reset row), §3.1/§3.1.2 (RESET_REQ /
// RESET_STATUS) and verif/spec/megasoc_interface_contract.yaml
// pl011_programmers_model (registers.*.reset, UARTFR.reset_expected_megasoc_
// bench, megasoc_integration.resets, eight_path_integration_boundary.reset)
// ONLY. No RTL was read. PL011 is Arm vendor IP: only software-visible
// register behaviour is checked.
//
// Targeted vplan item (verif/vplan/megasoc_vplan.yaml):
//   MEGASOC-PL011-002 (b) pl011_reset_values_por_and_soft_reset
//     Program non-reset values, leave TX mid-frame with more bytes queued and
//     an unread byte in the RX FIFO, trigger RESET_REQ.SWRESET (every request
//     cause runs ASSERT_ALL and releases SYS_PRESETn, which drives PL011
//     PRESETn and nUARTRST together, MEGASOC-CRP-002), and after the re-boot
//     check every register reads its reset value again, including UARTFR =
//     0x090 (FIFOs empty after a mid-frame reset, modem outputs back HIGH).
//
// TWO-PHASE STRUCTURE (same mechanism as soft_reset_tests.c, MEGASOC-CRP-001):
// the retained marker is the reset controller's own sticky cause register.
// RESET_STATUS is not in the SYS_PRESETn-reset PL011 domain's register set and
// soft_reset_tests.c / gic_reset_cause_sweep_tests.c already rely on
// RESET_STATUS.SWRESET surviving the SWRESET it records (spec §3.1.2).
//
//   Phase A (entry RESET_STATUS.SWRESET=0, i.e. POR boot):
//     1. Read all architected PL011 registers before any write and check them
//        against the reset table (POR precondition, so Phase B's result is
//        a genuine reset->perturb->reset sequence).
//     2. UARTEN=0; program ILPR=0x10, IBRD=8, FBRD=5, LCR_H=0x70 (FEN=1,
//        8N1; written after IBRD/FBRD so it latches them), IFLS=0x09,
//        IMSC=0x7F0, DMACR=0x3; then UARTCR=0x3F01 (UARTEN, TXE, RXE, DTR,
//        RTS, Out1, Out2; LBE=0 so data goes TXD pad -> bench loop -> RXD).
//        Confirm every write landed and that the looped modem inputs now
//        read CTS/DSR/DCD/RI=1 (UARTFR bits 0,1,2,8).
//     3. W1C-clear stale RESET_STATUS cause bits (as soft_reset_tests.c).
//     4. Queue 16 bytes, wait (bounded) until the first one is received
//        (RXFE=0), then without printing check BUSY=1 and TXFE=0 (TX is
//        mid-stream: at IBRD=8,FBRD=5 one 8N1 frame is ~1293 PCLK, so ~15
//        frames, ~190 us, remain) and write RESET_REQ.SWRESET=1. Bounded
//        spin; falling out of it is a FAIL (no reset).
//   Phase B (entry RESET_STATUS.SWRESET=1):
//     1. Read all PL011 registers FIRST (before UartStdOutInit/prints).
//     2. Check RESET_STATUS.SWRESET=1, then W1C-clear it and confirm.
//     3. Check every register against the reset table: RSR 0x0, FR 0x090,
//        ILPR 0x00, IBRD 0x0000, FBRD 0x00, LCR_H 0x00, CR 0x0300, IFLS 0x12,
//        IMSC 0x000, RIS[10:4]=0, MIS[10:4]=0 (bits[3:0] masked), DMACR 0x00.
//        UARTDR, UARTICR and the test registers are not read.
//   The UARTTXD pad level during/after reset is a bench observation (A30
//   item 3), not checked by software here.
//
// Self-checking: check_eq() silent on pass; "[MEGASOC-PL011-002] <what>:
// expected 0x.. got 0x.." on failure; TEST_PASS()/TEST_FAIL() in Phase B.
// printf strings kept short (c_print 160-byte buffer).
//
// Config knobs (build-time): TEST_VERBOSITY=1 (verbose per-check prints).
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "sys_memory_map.h"
#include "megasoc_resetctrl.h"
#include <stdio.h>
#include <stdint.h>

#define V "MEGASOC-PL011-002"

#define UART_BASE 0x4000A000UL   // contract block_base (= SYS_PL011_UART)

#define UARTDR_OFF     0x00UL
#define UARTRSR_OFF    0x04UL
#define UARTFR_OFF     0x18UL
#define UARTILPR_OFF   0x20UL
#define UARTIBRD_OFF   0x24UL
#define UARTFBRD_OFF   0x28UL
#define UARTLCR_H_OFF  0x2CUL
#define UARTCR_OFF     0x30UL
#define UARTIFLS_OFF   0x34UL
#define UARTIMSC_OFF   0x38UL
#define UARTRIS_OFF    0x3CUL
#define UARTMIS_OFF    0x40UL
#define UARTDMACR_OFF  0x48UL

#define UARTFR_CTS   (1UL << 0)
#define UARTFR_DSR   (1UL << 1)
#define UARTFR_DCD   (1UL << 2)
#define UARTFR_BUSY  (1UL << 3)
#define UARTFR_RXFE  (1UL << 4)
#define UARTFR_TXFE  (1UL << 7)
#define UARTFR_RI    (1UL << 8)
#define UARTFR_MODEM (UARTFR_CTS | UARTFR_DSR | UARTFR_DCD | UARTFR_RI)

#define UARTCR_RESET   0x0300UL
#define UARTIFLS_RESET 0x12UL

// Phase A non-reset values (vplan PL011-002 (b) example set).
#define PA_ILPR   0x10UL
#define PA_IBRD   8UL
#define PA_FBRD   5UL
#define PA_LCRH   0x70UL     // FEN=1, WLEN=8, 1 stop, no parity
#define PA_IFLS   0x09UL
#define PA_IMSC   0x7F0UL
#define PA_DMACR  0x3UL
#define PA_CR     0x3F01UL   // UARTEN,TXE,RXE,DTR,RTS,Out1,Out2; LBE=0
#define PA_NBYTES 16U

#define WAIT_ITERS_BYTE 20000UL   // first frame through the pad loop (~1.3k PCLK)
#define SETTLE_CYCLES   2000u
#define POLL_TIMEOUT    500000u
#define SPIN_NO_RESET   1000000u  // >> reset latency; only reached if no reset

static inline uint32_t rd32(unsigned long a)
{ uint32_t v; __asm__ volatile ("ldr %w0, [%1]" : "=r"(v) : "r"(a) : "memory"); return v; }
static inline void wr32(unsigned long a, uint32_t v)
{ __asm__ volatile ("str %w0, [%1]" : : "r"(v), "r"(a) : "memory");
  __asm__ volatile ("dsb sy" ::: "memory"); }

static int check_eq(const char *what, unsigned long long expected, unsigned long long got)
{
  if (expected != got) {
    printf("[%s] %s: expected 0x%llx got 0x%llx\n", V, what, expected, got);
    return 1;
  }
#ifdef TEST_VERBOSITY_HIGH
  printf("[%s] %s: OK (0x%llx)\n", V, what, got);
#endif
  return 0;
}

static void short_settle(uint32_t loops)
{
  for (volatile uint32_t i = 0u; i < loops; i++) { }
}

//------------------------------------------------------------------------------
// Reset-value table (contract registers.*.reset; spec §5.2.1). mask =
// implemented / checked bits.
//------------------------------------------------------------------------------
typedef struct {
  const char   *name;
  unsigned long off;
  uint32_t      mask;
  uint32_t      reset;
} pl011_reg_t;

#define N_RESET_REGS 12U
static const pl011_reg_t k_reset_regs[N_RESET_REGS] = {
  { "UARTRSR",   UARTRSR_OFF,   0x00FUL, 0x000UL },
  { "UARTFR",    UARTFR_OFF,    0x1FFUL, 0x090UL },  // bench-derived 0x090
  { "UARTILPR",  UARTILPR_OFF,  0x0FFUL, 0x000UL },
  { "UARTIBRD",  UARTIBRD_OFF,  0xFFFFUL, 0x0000UL },
  { "UARTFBRD",  UARTFBRD_OFF,  0x03FUL, 0x000UL },
  { "UARTLCR_H", UARTLCR_H_OFF, 0x0FFUL, 0x000UL },
  { "UARTCR",    UARTCR_OFF,    0xFF87UL, UARTCR_RESET }, // [6:3] reserved
  { "UARTIFLS",  UARTIFLS_OFF,  0x03FUL, UARTIFLS_RESET },
  { "UARTIMSC",  UARTIMSC_OFF,  0x7FFUL, 0x000UL },
  { "UARTRIS",   UARTRIS_OFF,   0x7F0UL, 0x000UL },  // [3:0] modem, masked
  { "UARTMIS",   UARTMIS_OFF,   0x7F0UL, 0x000UL },  // [3:0] masked
  { "UARTDMACR", UARTDMACR_OFF, 0x007UL, 0x000UL },
};
#define IDX_FR 1U

static void read_reset_table(uint32_t *vals)
{
  unsigned int i;
  for (i = 0; i < N_RESET_REGS; i++)
    vals[i] = rd32(UART_BASE + k_reset_regs[i].off);
}

static int check_reset_table(const uint32_t *vals, const char *tag)
{
  int errors = 0;
  unsigned int i;
  for (i = 0; i < N_RESET_REGS; i++) {
    uint32_t got = vals[i] & k_reset_regs[i].mask;
    if (got != k_reset_regs[i].reset) {
      printf("[%s] %s %s reset value: expected 0x%x got 0x%x (raw 0x%x)\n", V, tag,
             k_reset_regs[i].name, (unsigned)k_reset_regs[i].reset, (unsigned)got,
             (unsigned)vals[i]);
      errors++;
    }
  }
  return errors;
}

static void print_table(const uint32_t *vals, const char *tag)
{
  printf("[%s] %s RSR=%x FR=%x ILPR=%x IBRD=%x FBRD=%x LCRH=%x\n", V, tag,
         (unsigned)vals[0], (unsigned)vals[1], (unsigned)vals[2], (unsigned)vals[3],
         (unsigned)vals[4], (unsigned)vals[5]);
  printf("[%s] %s CR=%x IFLS=%x IMSC=%x RIS=%x MIS=%x DMACR=%x\n", V, tag,
         (unsigned)vals[6], (unsigned)vals[7], (unsigned)vals[8], (unsigned)vals[9],
         (unsigned)vals[10], (unsigned)vals[11]);
}

static void fail_and_stop(int errors)
{
  printf("Total number of pl011 soft-reset errors: %d\n", errors);
  TEST_FAIL();
  while (1) { }
}

//==============================================================================
// Phase A
//==============================================================================
static void phase_a(const uint32_t *por)
{
  int errors = 0;
  uint32_t fr;
  unsigned int i;
  int ok;

  printf("[%s] Phase-A: POR precondition, perturb, mid-frame SWRESET\n", V);
  print_table(por, "POR");
  errors += check_reset_table(por, "Phase-A POR:");

  // Program non-reset values with UARTEN=0; LCR_H after IBRD/FBRD.
  wr32(UART_BASE + UARTCR_OFF, 0UL);
  wr32(UART_BASE + UARTILPR_OFF, PA_ILPR);
  wr32(UART_BASE + UARTIBRD_OFF, PA_IBRD);
  wr32(UART_BASE + UARTFBRD_OFF, PA_FBRD);
  wr32(UART_BASE + UARTLCR_H_OFF, PA_LCRH);
  wr32(UART_BASE + UARTIFLS_OFF, PA_IFLS);
  wr32(UART_BASE + UARTIMSC_OFF, PA_IMSC);
  wr32(UART_BASE + UARTDMACR_OFF, PA_DMACR);
  wr32(UART_BASE + UARTCR_OFF, PA_CR);

  errors += check_eq("perturb ILPR",  PA_ILPR,  rd32(UART_BASE + UARTILPR_OFF) & 0xFFUL);
  errors += check_eq("perturb IBRD",  PA_IBRD,  rd32(UART_BASE + UARTIBRD_OFF) & 0xFFFFUL);
  errors += check_eq("perturb FBRD",  PA_FBRD,  rd32(UART_BASE + UARTFBRD_OFF) & 0x3FUL);
  errors += check_eq("perturb LCR_H", PA_LCRH,  rd32(UART_BASE + UARTLCR_H_OFF) & 0xFFUL);
  errors += check_eq("perturb IFLS",  PA_IFLS,  rd32(UART_BASE + UARTIFLS_OFF) & 0x3FUL);
  errors += check_eq("perturb IMSC",  PA_IMSC,  rd32(UART_BASE + UARTIMSC_OFF) & 0x7FFUL);
  errors += check_eq("perturb DMACR", PA_DMACR, rd32(UART_BASE + UARTDMACR_OFF) & 0x7UL);
  errors += check_eq("perturb CR",    PA_CR,    rd32(UART_BASE + UARTCR_OFF) & 0xFF87UL);
  // DTR/RTS/Out1/Out2=1 drive the outputs LOW; the bench loops them to
  // DSR/CTS/DCD/RI, which now read 1 (contract UARTFR reset_expected note).
  errors += check_eq("modem outputs looped: FR CTS/DSR/DCD/RI=1", UARTFR_MODEM,
                     rd32(UART_BASE + UARTFR_OFF) & UARTFR_MODEM);

  // Clear stale cause bits so Phase B sees only this event's SWRESET bit.
  MEGASOC_RESETCTRL->RESET_STATUS = RESET_STATUS_ALL_Msk;
  short_settle(SETTLE_CYCLES);
  for (i = 0; i < POLL_TIMEOUT; i++)
    if ((MEGASOC_RESETCTRL->RESET_STATUS & RESET_STATUS_ALL_Msk) == 0u) break;
  errors += check_eq("RESET_STATUS cleared before request", 0,
                     MEGASOC_RESETCTRL->RESET_STATUS & RESET_STATUS_ALL_Msk);

  if (errors != 0) {
    printf("[%s] FAIL Phase-A: precondition/perturb failed, no SWRESET\n", V);
    fail_and_stop(errors);
  }
  printf("[%s] Phase-A: perturb landed; queue %u bytes then SWRESET\n", V, PA_NBYTES);

  // Stimulus: no prints from here until the reset (keep TX mid-stream).
  for (i = 0; i < PA_NBYTES; i++)
    wr32(UART_BASE + UARTDR_OFF, 0xA0UL + i);
  ok = 0;
  for (i = 0; i < WAIT_ITERS_BYTE; i++) {
    if ((rd32(UART_BASE + UARTFR_OFF) & UARTFR_RXFE) == 0UL) { ok = 1; break; }
  }
  fr = rd32(UART_BASE + UARTFR_OFF);
  if (!ok || (fr & UARTFR_BUSY) == 0UL || (fr & UARTFR_TXFE) != 0UL) {
    printf("[%s] FAIL Phase-A: not mid-frame before reset, rx_ok=%d FR=0x%x\n", V, ok,
           (unsigned)fr);
    fail_and_stop(1);
  }

  // spec §3.1: RESET_REQ.SWRESET -> reset FSM -> SYS_RESETn_int and the
  // staged AHB/APB release (SYS_PRESETn) re-run; the system re-boots.
  MEGASOC_RESETCTRL->RESET_REQ = RESET_REQ_SWRESET_Msk;
  // The reset takes the CPU down within microseconds. Bounded spin so that
  // a missing reset is reported as a FAIL by main() instead of a hang.
  for (volatile uint32_t s = 0u; s < SPIN_NO_RESET; s++) { }
}

//==============================================================================
// Phase B
//==============================================================================
static int phase_b(const uint32_t *after, uint32_t entry_status)
{
  int errors = 0;
  uint32_t status;
  unsigned int i;
  int e_tab;

  printf("[%s] Phase-B: post-SWRESET checks, RESET_STATUS=0x%08x\n", V,
         (unsigned)entry_status);
  print_table(after, "SWRESET");

  errors += check_eq("RESET_STATUS.SWRESET after reboot", RESET_STATUS_SWRESET_Msk,
                     entry_status & RESET_STATUS_SWRESET_Msk);
  MEGASOC_RESETCTRL->RESET_STATUS = RESET_STATUS_SWRESET_Msk;   // W1C
  short_settle(SETTLE_CYCLES);
  for (i = 0; i < POLL_TIMEOUT; i++)
    if ((MEGASOC_RESETCTRL->RESET_STATUS & RESET_STATUS_SWRESET_Msk) == 0u) break;
  status = MEGASOC_RESETCTRL->RESET_STATUS;
  errors += check_eq("RESET_STATUS.SWRESET W1C clear", 0, status & RESET_STATUS_SWRESET_Msk);

  e_tab = check_reset_table(after, "SWRESET:");
  errors += e_tab;
  if (e_tab == 0)
    printf("UARTCOV:RESET:SWRESET_RESTORES_RESET_VALUES\n");
  // Sub-results of the UARTFR=0x090 check, for the cover bins.
  if ((after[IDX_FR] & (UARTFR_TXFE | UARTFR_RXFE | UARTFR_BUSY | (1UL << 5) | (1UL << 6)))
      == (UARTFR_TXFE | UARTFR_RXFE))
    printf("UARTCOV:RESET:SWRESET_MIDFRAME_FIFOS_EMPTY\n");
  if ((after[IDX_FR] & UARTFR_MODEM) == 0UL)
    printf("UARTCOV:RESET:SWRESET_MODEM_OUTPUTS_HIGH\n");
  return errors;
}

//==============================================================================
int main(void)
{
  int errors;
  uint32_t vals[N_RESET_REGS], entry_status;

  // FIRST: PL011 state before any write and before any print.
  read_reset_table(vals);
  entry_status = MEGASOC_RESETCTRL->RESET_STATUS;

  UartStdOutInit();
  printf("MegaSoC PL011 soft-reset test (tc_pl011_soft_reset)\n");
  printf("vplan: MEGASOC-PL011-002 (SWRESET half); entry RESET_STATUS=0x%08x\n",
         (unsigned)entry_status);

  if ((entry_status & RESET_STATUS_SWRESET_Msk) != 0u) {
    errors = phase_b(vals, entry_status);
    printf("Total number of pl011 soft-reset errors: %d\n", errors);
    if (errors == 0) {
      TEST_PASS();
    } else {
      TEST_FAIL();
    }
    while (1) { }
  }

  phase_a(vals);

  // Not reached unless the reset never happened.
  printf("[%s] FAIL: execution continued after RESET_REQ.SWRESET\n", V);
  fail_and_stop(1);
  return 0;
}
