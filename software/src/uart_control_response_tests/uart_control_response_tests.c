//==============================================================================
// uart_control_response_tests.c — MegaSoC PL011 UART register-level
//                                  control/response integration test
//                                  (tc_uart_control_response)
//
// Written by test-agent from verif/spec/megasoc_interface_contract.yaml
// (pl011_programmers_model: registers, behaviour, baud_rate, fifo_depth,
// control_response_properties) and verif/spec/megasoc_spec.md §5.2/§5.2.1/
// §5.2.2 ONLY. Black-box SoC integration checks: register-visible cause/
// effect at the PL011 programmer's-model boundary. PL011_UART is Arm vendor
// IP (rtl_access forbidden, megasoc_ip_blackboxes.yaml PL011_UART
// out_of_scope.UART_internal_fifo_implementation); no RTL was read.
//
// POLLING-based register test: no IRQ vector table, no PSTATE.I unmask.
// UARTCR.LBE=1 (internal TX->RX loopback, which per TRM Table 3-12 also
// loops the modem outputs to the modem inputs) is the stimulus vehicle
// throughout -- no dependency on the PL011 pads.
//
// Bit maps: A11 is resolved (spec §5.2.1): IMSC/RIS/MIS/ICR bit10 OE .. bit7
// FE, bit6 RT, bit5 TX, bit4 RX. Only RX/TX/RT are exercised here (IRQ-023
// scope). UARTICR is only ever written with a constant (errata 179060: never
// read-modify-write UARTICR).
//
// Targeted vplan items (verif/vplan/megasoc_vplan.yaml):
//
//   MEGASOC-CONN-014 uart_enable_gating_control
//     UARTEN=0: a UARTDR write never reaches RX via loopback. Per TRM
//     §2.4.3/§3.3.3 (spec §5.2.1 "TX FIFO with TXE=0 or UARTEN=0") the byte
//     IS stored in the TX FIFO and UARTFR.BUSY goes to 1 even with the UART
//     disabled (the 2026-09-23 BUSY correction, now TRM-confirmed); the
//     contract-allowed extra check BUSY=1/TXFE=0 after that write is made,
//     and after UARTEN=1+TXE=1 the byte is sent and BUSY returns to 0.
//     With UARTEN=1: TXE=0 blocks transmit, RXE=0 blocks receive (each with
//     a positive control).
//
//   MEGASOC-CONN-015 uart_loopback_data_path_control
//     Single byte and back-to-back 4-byte LBE readback, order preserved.
//
//   MEGASOC-CONN-016 uart_fifo_flag_correctness
//     PL011 r1p5 FIFOs are 32 entries deep (TRM §1.2/§2.2.4/§2.2.5, spec
//     §5.2.1, contract fifo_depth tx=32 rx=32). The 2026-09-23 attempt filled
//     16/17 entries, which can never reach TXFF/RXFF; that is the whole root
//     cause (the "LBE drains independent of baud" theory is withdrawn by the
//     vplan). TX is stalled with CTS flow control (TRM §2.6.2, contract
//     behaviour.cts_flow_control): UARTCR.CTSEn=1, RTSEn=0, RTS=0 ->
//     nUARTRTS HIGH -> looped (LBE internal modem loop and bench pad loop)
//     to nUARTCTS HIGH -> CTS deasserted -> transmitter sends nothing. The
//     stall is programmed while UARTEN=0 so no character can leave before it
//     applies. FEN=1 is set by the single UARTLCR_H write of the setup and
//     confirmed by readback. Checks: TXFE=1 before any write; TXFF=0 after
//     31 writes and 1 after the 32nd; releasing CTS (RTS=1) drains TX to
//     TXFE=1; with RXE=1 and no reads RXFF=0 at 31 received and RXFF=1 at 32
//     received; reading 32 times returns the bytes in order (UARTDR[11:8]=0)
//     and ends with RXFE=1. No 33rd character (overrun is MEGASOC-ERR-004).
//
//   MEGASOC-IRQ-023 uart_interrupt_mask_status_clear_cycle
//     RX and TX: RIS set regardless of IMSC, MIS gated by IMSC, ICR clears.
//     RT: TRM Table 3-15 note a (spec §5.2.1 "Receive timeout", contract
//     behaviour.receive_timeout.mask_dependency): the raw RT status CANNOT
//     set unless UARTIMSC.RTIM=1 (the mask acts as an enable), so
//     RTRIS==RTMIS by architecture. The old test_int_rt() polled UARTRIS.RT
//     with RTIM=0, which can never succeed at any run length -- that, not
//     simulation throughput or a bus stall, was the "known hang". Now: RTIM=1
//     before the stimulus, one character received (< RX trigger level 16),
//     fine-grained bounded poll for RT (window ~32 bit periods =
//     32*16*IBRD PCLK cycles = 41 us at IBRD=8); check RIS[6]==MIS[6]==1,
//     UARTICR bit6 clears both; a second round shows that reading the FIFO
//     empty also clears RT; a third round with RTIM=0 shows RIS[6] stays 0
//     under the same stimulus. The ris_set_regardless_of_mask and
//     mis_gated_by_imsc bins are NOT applied to RT (vplan IRQ-023 notes).
//     RT latency is measured with the A53 PMU cycle counter and checked
//     against a wide window (16..64 bit periods, calibrated against the
//     measured frame time) because the TRM does not give the count origin
//     (spec A30 item 2).
//
// Self-checking: check_eq() is silent on pass, prints
//   [<vplan id>] <what>: expected 0x.. got 0x..
// on failure. Unambiguous TEST_PASS()/TEST_FAIL() at the end. printf
// strings are kept well under 150 chars (c_print 160-byte buffer).
//
// Config knobs (build-time): TEST_VERBOSITY=1 (verbose per-check prints).
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "sys_memory_map.h"
#include <stdio.h>
#include <stdint.h>

// -- PL011 base (contract pl011_programmers_model.block_base; cross-checked
//    against sys_memory_map.h SYS_PL011_UART in main) -----------------------
#define UART_BASE 0x4000A000UL

// -- PL011 register offsets (contract pl011_programmers_model.registers) ----
#define UARTDR_OFF     0x00UL
#define UARTFR_OFF     0x18UL
#define UARTIBRD_OFF   0x24UL
#define UARTFBRD_OFF   0x28UL
#define UARTLCR_H_OFF  0x2CUL
#define UARTCR_OFF     0x30UL
#define UARTIFLS_OFF   0x34UL
#define UARTIMSC_OFF   0x38UL
#define UARTRIS_OFF    0x3CUL
#define UARTMIS_OFF    0x40UL
#define UARTICR_OFF    0x44UL

// -- UARTFR bits (RO, TRM Table 3-4) -----------------------------------------
#define UARTFR_CTS   (1UL << 0)
#define UARTFR_BUSY  (1UL << 3)
#define UARTFR_RXFE  (1UL << 4)
#define UARTFR_TXFF  (1UL << 5)
#define UARTFR_RXFF  (1UL << 6)
#define UARTFR_TXFE  (1UL << 7)

// -- UARTCR bits (TRM Table 3-12) ---------------------------------------------
#define UARTCR_UARTEN (1UL << 0)
#define UARTCR_LBE    (1UL << 7)
#define UARTCR_TXE    (1UL << 8)
#define UARTCR_RXE    (1UL << 9)
#define UARTCR_RTS    (1UL << 11)
#define UARTCR_CTSEN  (1UL << 15)

// -- UARTLCR_H bits used here (TRM Table 3-11) -------------------------------
#define UARTLCR_H_FEN      (1UL << 4)
// WLEN bits[6:5]=11: 8-bit words. Every UARTLCR_H write sets WLEN=11; the
// 00 reset encoding is 5-bit and truncates each byte to its low 5 bits.
#define UARTLCR_H_WLEN_8   (0x3UL << 5)

// -- UARTIMSC/RIS/MIS/ICR shared bit layout (RX/TX/RT only here) -------------
#define UART_INT_RX (1UL << 4)
#define UART_INT_TX (1UL << 5)
#define UART_INT_RT (1UL << 6)

#define UARTIFLS_RESET 0x12UL     // RX/TX trigger at half full (16 of 32)

// r1p5 FIFO depth (contract fifo_depth: tx=32, rx=32; spec §5.2.1).
#define UART_FIFO_DEPTH 32U

// File-wide baud divisor (PCLK cycles per bit = 16*IBRD with FBRD=0,
// contract baud_rate.generated_bit_period): 64 PCLK/bit, 640 PCLK/frame.
#define UART_IBRD_MAIN  4UL
// RT sub-test divisor: 2048 PCLK/bit -> RT window 32*2048 = 65536 PCLK
// (~655 us at 100 MHz). 2026-11-21: was 8 (window ~41 us). Test code runs
// from QSPI flash and each I-cache line miss stalls the CPU ~32.6 us
// (APB trace of run pl011_closure_runs_20261120_2211: gaps between adjacent
// PL011 accesses are multiples of ~32.6 us). One miss between the UARTICR
// write and the next UARTRIS read let RT legitimately re-arm (byte still
// unread), and a 2-poll RT wait measured 75 bit periods. The window must be
// many misses wide; at 128 it is ~20.
#define UART_IBRD_RT    128UL

// Bounded polling iteration counts (retry counts on a register read; a miss
// becomes a checked failure, never an infinite spin).
#define WAIT_ITERS_BYTE 20000UL   // one character through the loopback
#define STAY_ITERS_NEG  3000UL    // negative "never happens" window
#define WAIT_ITERS_FIFO 50000UL   // 32 characters (~20k PCLK at IBRD=4)
// RT: window ~4096 PCLK after the character arrives. 20000 fine-grained
// UARTRIS polls is milliseconds of simulated time at most, i.e. >>10x the
// expected window (the old WAIT_POLLS_RT x WAIT_SPIN_RT coarse budget of
// ~1.2 s is removed; its premise was wrong, see header).
#define WAIT_ITERS_RT   20000UL
#define STAY_ITERS_RT_MIN 2000UL  // floor for the RTIM=0 negative window
// RT latency window (in bit periods) accepted by the PMU-calibrated check:
// nominal 32 (TRM §2.8.4); count origin unconfirmed (A30 item 2) and poll
// resolution is coarse, hence the wide bounds.
#define RT_BITS_MIN 16ULL
#define RT_BITS_MAX 64ULL

static inline uint32_t rd32(unsigned long a)
{ uint32_t v; __asm__ volatile ("ldr %w0, [%1]" : "=r"(v) : "r"(a) : "memory"); return v; }
static inline void wr32(unsigned long a, uint32_t v)
{ __asm__ volatile ("str %w0, [%1]" : : "r"(v), "r"(a) : "memory");
  __asm__ volatile ("dsb sy" ::: "memory"); }

// A53 PMU cycle counter (same idiom as eth_cpu_same_target_tests.c). Used
// only to measure RT latency relative to a measured frame time.
static inline uint64_t cyc(void)
{ uint64_t v; __asm__ volatile("isb; mrs %0, pmccntr_el0" : "=r"(v)); return v; }
static void pmu_init(void)
{
  uint64_t r;
  __asm__ volatile("mrs %0, pmcr_el0" : "=r"(r));
  r |= 0x5U;                                   // E (enable) + C (reset cycle counter)
  __asm__ volatile("msr pmcr_el0, %0; msr pmcntenset_el0, %1; isb" :: "r"(r), "r"(1UL << 31));
}

static int check_eq(const char *vplan_id, const char *what,
                    unsigned long long expected, unsigned long long got)
{
  if (expected != got) {
    printf("[%s] %s: expected 0x%llx got 0x%llx\n",
           vplan_id, what, expected, got);
    return 1;
  }
#ifdef TEST_VERBOSITY_HIGH
  printf("[%s] %s: OK (0x%llx)\n", vplan_id, what, got);
#endif
  return 0;
}

// Poll addr until (rd32(addr) & mask) == expect, or max_iters reached.
// Returns 1 if observed, 0 on timeout. *polls (if non-NULL) gets the count.
static int wait_until_n(unsigned long addr, uint32_t mask, uint32_t expect,
                        unsigned long max_iters, unsigned long *polls)
{
  unsigned long i;
  for (i = 0; i < max_iters; i++) {
    if ((rd32(addr) & mask) == expect) {
      if (polls) *polls = i + 1UL;
      return 1;
    }
  }
  if (polls) *polls = max_iters;
  return 0;
}

static int wait_until(unsigned long addr, uint32_t mask, uint32_t expect,
                      unsigned long max_iters)
{
  return wait_until_n(addr, mask, expect, max_iters, (unsigned long *)0);
}

// Confirm (rd32(addr) & mask) == expect holds for every one of `iters`
// reads. Returns 1 if it held the whole window, 0 if it broke.
static int stays_until(unsigned long addr, uint32_t mask, uint32_t expect,
                       unsigned long iters)
{
  unsigned long i;
  for (i = 0; i < iters; i++) {
    if ((rd32(addr) & mask) != expect)
      return 0;
  }
  return 1;
}

// Pop any pending RX FIFO content. Bounded by twice the FIFO depth.
static void drain_rx_fifo(void)
{
  unsigned int guard;
  for (guard = 0; guard < (UART_FIFO_DEPTH * 2U); guard++) {
    if (rd32(UART_BASE + UARTFR_OFF) & UARTFR_RXFE)
      break;
    (void)rd32(UART_BASE + UARTDR_OFF);
  }
}

// Wait until the transmitter is idle (TXFE=1, BUSY=0) and then drain RX, so
// a character still in flight cannot land in the next sub-check.
static void quiesce_and_drain(void)
{
  (void)wait_until(UART_BASE + UARTFR_OFF, (uint32_t)(UARTFR_TXFE | UARTFR_BUSY),
                   UARTFR_TXFE, WAIT_ITERS_FIFO);
  (void)stays_until(UART_BASE + UARTFR_OFF, 0, 0, 200UL); // short settle (> 1 frame)
  drain_rx_fifo();
}

// TRM §3.3.7/§3.3.8: UARTLCR_H (which also latches IBRD/FBRD) must not be
// changed while UARTEN=1. Disable first, write UARTLCR_H, then UARTCR.
static void uart_config(uint32_t lcrh, uint32_t cr)
{
  wr32(UART_BASE + UARTCR_OFF, 0UL);
  wr32(UART_BASE + UARTLCR_H_OFF, lcrh);
  wr32(UART_BASE + UARTCR_OFF, cr);
}

//==============================================================================
// MEGASOC-CONN-014: uart_enable_gating_control
//==============================================================================
static int test_enable_gating(void)
{
  int errors = 0;
  const char *V = "MEGASOC-CONN-014";
  uint32_t fr;
  int ok;

  printf("[%s] enable gating checks (UARTCR.UARTEN/TXE/RXE)\n", V);

  // FIFO mode for the whole sub-test so queued bytes never overwrite each
  // other in a 1-entry holding register.
  uart_config(UARTLCR_H_WLEN_8 | UARTLCR_H_FEN,
              UARTCR_UARTEN | UARTCR_LBE | UARTCR_TXE | UARTCR_RXE);
  drain_rx_fifo();

  // --- sub a: UARTEN=0 -> idle UARTFR before the write, and a UARTDR write
  //     never produces an observable loopback RX-side effect --------------
  wr32(UART_BASE + UARTCR_OFF, UARTCR_LBE); // UARTEN=0, TXE=0, RXE=0, LBE=1
  fr = rd32(UART_BASE + UARTFR_OFF);
  errors += check_eq(V, "UARTEN=0: no BUSY", 0, fr & UARTFR_BUSY);
  errors += check_eq(V, "UARTEN=0: idle TXFE=1", UARTFR_TXFE, fr & UARTFR_TXFE);
  errors += check_eq(V, "UARTEN=0: idle RXFE=1", UARTFR_RXFE, fr & UARTFR_RXFE);

  wr32(UART_BASE + UARTDR_OFF, 0x5AUL);
  ok = stays_until(UART_BASE + UARTFR_OFF, UARTFR_RXFE, UARTFR_RXFE, STAY_ITERS_NEG);
  errors += check_eq(V, "UARTEN=0: UARTDR write never reaches RX via loopback", 1,
                     (unsigned long long)ok);
  // Contract-allowed extra check (vplan CONN-014 notes; TRM §2.4.3/§3.3.3):
  // the write is stored in the TX FIFO and BUSY=1 even with UARTEN=0.
  fr = rd32(UART_BASE + UARTFR_OFF);
  errors += check_eq(V, "UARTEN=0: write stored, BUSY=1", UARTFR_BUSY, fr & UARTFR_BUSY);
  errors += check_eq(V, "UARTEN=0: write stored, TXFE=0", 0, fr & UARTFR_TXFE);
  printf("UARTCOV:ENABLE_GATE:UARTEN_0_NO_BUSY_NO_TX_EFFECT\n");

  // --- sub b: UARTEN=1, LBE=1, RXE=1, TXE=0 -> TXE gates the transmit
  //     side; nothing (neither the stored 0x5A nor a new byte) reaches RX --
  wr32(UART_BASE + UARTCR_OFF, UARTCR_UARTEN | UARTCR_LBE | UARTCR_RXE); // TXE=0
  drain_rx_fifo();
  errors += check_eq(V, "TXE=0 setup: RXFE=1 (drained baseline)", UARTFR_RXFE,
                     rd32(UART_BASE + UARTFR_OFF) & UARTFR_RXFE);

  wr32(UART_BASE + UARTDR_OFF, 0xA5UL);
  ok = stays_until(UART_BASE + UARTFR_OFF, UARTFR_RXFE, UARTFR_RXFE, STAY_ITERS_NEG);
  errors += check_eq(V, "TXE=0 blocks transmit-side effect: RX never receives it", 1,
                     (unsigned long long)ok);

  // Positive control: the same write vehicle is observable once TXE=1.
  wr32(UART_BASE + UARTCR_OFF, UARTCR_UARTEN | UARTCR_LBE | UARTCR_RXE | UARTCR_TXE);
  ok = wait_until(UART_BASE + UARTFR_OFF, UARTFR_RXFE, 0, WAIT_ITERS_BYTE);
  errors += check_eq(V, "TXE=0 positive control: enabling TXE lets the same write arrive",
                     1, (unsigned long long)ok);
  // ...and after UARTEN=1+TXE=1 the stored bytes are sent: BUSY returns to 0.
  ok = wait_until(UART_BASE + UARTFR_OFF, (uint32_t)(UARTFR_TXFE | UARTFR_BUSY),
                  UARTFR_TXFE, WAIT_ITERS_BYTE * 2UL);
  errors += check_eq(V, "UARTEN=1,TXE=1: stored bytes sent (TXFE=1, BUSY=0)", 1,
                     (unsigned long long)ok);
  quiesce_and_drain();
  printf("UARTCOV:ENABLE_GATE:TXE_0_BLOCKS_TX\n");

  // --- sub c: UARTEN=1, LBE=1, TXE=1, RXE=0 -> RXE gates the receive side
  wr32(UART_BASE + UARTCR_OFF, UARTCR_UARTEN | UARTCR_LBE | UARTCR_TXE); // RXE=0
  errors += check_eq(V, "RXE=0 setup: RXFE=1 (drained baseline)", UARTFR_RXFE,
                     rd32(UART_BASE + UARTFR_OFF) & UARTFR_RXFE);

  wr32(UART_BASE + UARTDR_OFF, 0x3CUL);
  // The transmit side really completes (TXFE=1, BUSY=0) even though RXE=0.
  ok = wait_until(UART_BASE + UARTFR_OFF, (uint32_t)(UARTFR_TXFE | UARTFR_BUSY),
                  UARTFR_TXFE, WAIT_ITERS_BYTE);
  errors += check_eq(V, "RXE=0: transmit side still completes (TXFE=1, BUSY=0)", 1,
                     (unsigned long long)ok);
  errors += check_eq(V, "RXE=0 blocks receive: RX FIFO stays empty after TX done",
                     UARTFR_RXFE, rd32(UART_BASE + UARTFR_OFF) & UARTFR_RXFE);

  // Positive control: enabling RXE lets a fresh write arrive.
  wr32(UART_BASE + UARTCR_OFF, UARTCR_UARTEN | UARTCR_LBE | UARTCR_TXE | UARTCR_RXE);
  wr32(UART_BASE + UARTDR_OFF, 0x99UL);
  ok = wait_until(UART_BASE + UARTFR_OFF, UARTFR_RXFE, 0, WAIT_ITERS_BYTE);
  errors += check_eq(V, "RXE=0 positive control: enabling RXE lets a fresh write arrive",
                     1, (unsigned long long)ok);
  quiesce_and_drain();
  printf("UARTCOV:ENABLE_GATE:RXE_0_BLOCKS_RX\n");

  return errors;
}

//==============================================================================
// MEGASOC-CONN-015: uart_loopback_data_path_control
//==============================================================================
static int test_loopback_data_path(void)
{
  int errors = 0;
  const char *V = "MEGASOC-CONN-015";
  uint32_t got;
  int ok;
  static const uint32_t multi_byte_seq[4] = { 0x11UL, 0x22UL, 0x33UL, 0x44UL };
  unsigned int i;

  printf("[%s] loopback data path checks (UARTCR.LBE)\n", V);

  uart_config(UARTLCR_H_WLEN_8 | UARTLCR_H_FEN,
              UARTCR_UARTEN | UARTCR_LBE | UARTCR_TXE | UARTCR_RXE);
  drain_rx_fifo();

  // single_byte_readback
  errors += check_eq(V, "single-byte setup: RX FIFO empty (RXFE=1)", UARTFR_RXFE,
                     rd32(UART_BASE + UARTFR_OFF) & UARTFR_RXFE);
  wr32(UART_BASE + UARTDR_OFF, 0x7EUL);
  ok = wait_until(UART_BASE + UARTFR_OFF, UARTFR_RXFE, 0, WAIT_ITERS_BYTE);
  errors += check_eq(V, "single-byte: data arrives at RX (RXFE clears)", 1,
                     (unsigned long long)ok);
  ok = wait_until(UART_BASE + UARTFR_OFF, UARTFR_TXFE, UARTFR_TXFE, WAIT_ITERS_BYTE);
  errors += check_eq(V, "single-byte: TX side drains (TXFE=1)", 1, (unsigned long long)ok);
  got = rd32(UART_BASE + UARTDR_OFF) & 0xFFUL;
  errors += check_eq(V, "single-byte readback matches write", 0x7EUL, got);
  printf("UARTCOV:LOOPBACK:SINGLE_BYTE_READBACK\n");

  // back_to_back_multi_byte_readback
  errors += check_eq(V, "multi-byte setup: RX FIFO empty before burst", UARTFR_RXFE,
                     rd32(UART_BASE + UARTFR_OFF) & UARTFR_RXFE);
  for (i = 0; i < 4U; i++)
    wr32(UART_BASE + UARTDR_OFF, multi_byte_seq[i]);
  ok = wait_until(UART_BASE + UARTFR_OFF, UARTFR_TXFE, UARTFR_TXFE, WAIT_ITERS_BYTE * 4UL);
  errors += check_eq(V, "multi-byte: all 4 bytes transmitted (TXFE=1)", 1,
                     (unsigned long long)ok);
  for (i = 0; i < 4U; i++) {
    ok = wait_until(UART_BASE + UARTFR_OFF, UARTFR_RXFE, 0, WAIT_ITERS_BYTE);
    errors += check_eq(V, "multi-byte: byte present before pop", 1, (unsigned long long)ok);
    got = rd32(UART_BASE + UARTDR_OFF) & 0xFFUL;
    errors += check_eq(V, "multi-byte: readback order preserved", multi_byte_seq[i], got);
  }
  errors += check_eq(V, "multi-byte: RX FIFO drained (RXFE=1)", UARTFR_RXFE,
                     rd32(UART_BASE + UARTFR_OFF) & UARTFR_RXFE);
  printf("UARTCOV:LOOPBACK:BACK_TO_BACK_MULTI_BYTE_READBACK\n");

  return errors;
}

//==============================================================================
// MEGASOC-CONN-016: uart_fifo_flag_correctness (32-entry FIFOs, CTS stall)
//==============================================================================

// UARTCR values for this sub-test. CTSEn=1, RTSEn=0 (bit14 never set);
// RTS=0 -> CTS deasserted (stall), RTS=1 -> CTS asserted (send).
#define CR_FIFO_STALL_DIS (UARTCR_CTSEN | UARTCR_LBE | UARTCR_TXE | UARTCR_RXE)
#define CR_FIFO_STALL     (CR_FIFO_STALL_DIS | UARTCR_UARTEN)
#define CR_FIFO_RUN       (CR_FIFO_STALL | UARTCR_RTS)

// Drain exactly n bytes and check they are base, base+1, ... with
// UARTDR[11:8]=0 (no error flags). Returns error count.
static int drain_check_order(const char *V, unsigned int n, uint32_t base)
{
  int errors = 0;
  unsigned int i;
  uint32_t d;
  for (i = 0; i < n; i++) {
    if (rd32(UART_BASE + UARTFR_OFF) & UARTFR_RXFE) {
      printf("[%s] RX FIFO empty after %u of %u reads\n", V, i, n);
      return errors + 1;
    }
    d = rd32(UART_BASE + UARTDR_OFF) & 0xFFFUL;
    if (d != ((base + i) & 0xFFUL)) {
      printf("[%s] drain #%u: expected 0x%x got 0x%x\n", V, i,
             (unsigned)((base + i) & 0xFFUL), (unsigned)d);
      errors++;
    }
  }
  return errors;
}

static int test_fifo_flags(void)
{
  int errors = 0, depth_errors = 0;
  const char *V = "MEGASOC-CONN-016";
  uint32_t fr, fr31 = 0, fr32 = 0;
  int ok;
  unsigned int i, first_full = 0;

  printf("[%s] FIFO flag checks, depth 32 (UARTFR, FEN=1, CTS stall)\n", V);

  // One UARTLCR_H write (FEN=1, WLEN=8) with UARTEN=0, and the CTS stall
  // already in UARTCR before UARTEN is set, so nothing can be sent early.
  uart_config(UARTLCR_H_WLEN_8 | UARTLCR_H_FEN, CR_FIFO_STALL_DIS);
  drain_rx_fifo();
  errors += check_eq(V, "UARTLCR_H readback: FEN=1, WLEN=8",
                     UARTLCR_H_WLEN_8 | UARTLCR_H_FEN,
                     rd32(UART_BASE + UARTLCR_H_OFF) & 0xFFUL);
  wr32(UART_BASE + UARTCR_OFF, CR_FIFO_STALL);

  // txfe_before_write
  fr = rd32(UART_BASE + UARTFR_OFF);
  errors += check_eq(V, "TXFE=1 before any write", UARTFR_TXFE, fr & UARTFR_TXFE);
  errors += check_eq(V, "RXFE=1 before any write (drained baseline)", UARTFR_RXFE,
                     fr & UARTFR_RXFE);
  printf("UARTCOV:FIFO_FLAGS:TXFE_BEFORE_WRITE\n");

  // ---- txff_rxff_at_depth, TX half: fill 32 while CTS is deasserted ----
  depth_errors += check_eq(V, "stall: RTS=0 loops to CTS=0 (UARTFR.CTS)", 0,
                           fr & UARTFR_CTS);
  // 2026-11-20 fix after run pl011_closure_runs_20261120_1457: the first
  // write leaves the FIFO at once and is held in the transmit shift register
  // by the CTS stall (UARTFR=0x98 after write #1: TXFE=1, BUSY=1, nothing
  // received). So 32 writes = 1 in the shifter + 31 in the FIFO, and TXFF
  // sets on write #33 (32 in the FIFO). The earlier version expected #32.
  for (i = 0; i < UART_FIFO_DEPTH + 1U; i++) {
    wr32(UART_BASE + UARTDR_OFF, 0x40UL + i);
    fr = rd32(UART_BASE + UARTFR_OFF);
    if (i == 0U) {
      depth_errors += check_eq(V, "write #1 held in shifter: TXFE=1", UARTFR_TXFE,
                               fr & UARTFR_TXFE);
      depth_errors += check_eq(V, "write #1 held in shifter: BUSY=1", UARTFR_BUSY,
                               fr & UARTFR_BUSY);
    }
    if ((fr & UARTFR_TXFF) && first_full == 0U)
      first_full = i + 1U;
    if (i == UART_FIFO_DEPTH - 1U) fr31 = fr;   // after write #32: 31 in FIFO
    if (i == UART_FIFO_DEPTH)      fr32 = fr;   // after write #33: 32 in FIFO
  }
  depth_errors += check_eq(V, "TXFF=0 with 31 in FIFO (write #32, stalled)", 0,
                           fr31 & UARTFR_TXFF);
  depth_errors += check_eq(V, "TXFF=1 with 32 in FIFO (write #33, stalled)", UARTFR_TXFF,
                           fr32 & UARTFR_TXFF);
  depth_errors += check_eq(V, "TXFE=0 with 32 queued", 0, fr32 & UARTFR_TXFE);
  depth_errors += check_eq(V, "stalled: nothing sent (RXFE=1)", UARTFR_RXFE,
                           fr32 & UARTFR_RXFE);
  if (first_full != UART_FIFO_DEPTH + 1U)
    printf("[%s] TXFF first set after write #%u (0 = never), expected 33 (1 shifter + 32 FIFO)\n",
           V, first_full);

  // ---- release CTS with RXE=0: 33 characters would overrun the 32-entry RX
  // FIFO, so the receive side is off while the TX side drains. RXFF at depth
  // is checked by the receive-direction half below (31, then the 32nd).
  wr32(UART_BASE + UARTCR_OFF, CR_FIFO_RUN & ~UARTCR_RXE);
  depth_errors += check_eq(V, "release: RTS=1 loops to CTS=1", UARTFR_CTS,
                           rd32(UART_BASE + UARTFR_OFF) & UARTFR_CTS);
  ok = wait_until(UART_BASE + UARTFR_OFF, (uint32_t)(UARTFR_TXFE | UARTFR_BUSY),
                  UARTFR_TXFE, WAIT_ITERS_FIFO);
  depth_errors += check_eq(V, "release: TX FIFO drains to TXFE=1, BUSY=0", 1,
                           (unsigned long long)ok);
  wr32(UART_BASE + UARTCR_OFF, CR_FIFO_RUN);
  drain_rx_fifo();
  depth_errors += check_eq(V, "after drain with RXE=0: RXFE=1", UARTFR_RXFE,
                           rd32(UART_BASE + UARTFR_OFF) & UARTFR_RXFE);

  // ---- RX half, receive direction: exactly 31 received, then the 32nd ----
  wr32(UART_BASE + UARTCR_OFF, CR_FIFO_STALL);
  for (i = 0; i < UART_FIFO_DEPTH - 1U; i++)
    wr32(UART_BASE + UARTDR_OFF, 0x80UL + i);
  wr32(UART_BASE + UARTCR_OFF, CR_FIFO_RUN);
  ok = wait_until(UART_BASE + UARTFR_OFF, (uint32_t)(UARTFR_TXFE | UARTFR_BUSY),
                  UARTFR_TXFE, WAIT_ITERS_FIFO);
  depth_errors += check_eq(V, "31 sent: TXFE=1, BUSY=0", 1, (unsigned long long)ok);
  ok = stays_until(UART_BASE + UARTFR_OFF, UARTFR_RXFF, 0, STAY_ITERS_NEG);
  depth_errors += check_eq(V, "31 received: RXFF stays 0", 1, (unsigned long long)ok);
  depth_errors += check_eq(V, "31 received: RXFE=0", 0,
                           rd32(UART_BASE + UARTFR_OFF) & UARTFR_RXFE);
  wr32(UART_BASE + UARTCR_OFF, CR_FIFO_STALL);
  wr32(UART_BASE + UARTDR_OFF, 0x80UL + (UART_FIFO_DEPTH - 1U));
  wr32(UART_BASE + UARTCR_OFF, CR_FIFO_RUN);
  ok = wait_until(UART_BASE + UARTFR_OFF, UARTFR_RXFF, UARTFR_RXFF, WAIT_ITERS_BYTE);
  depth_errors += check_eq(V, "32nd received: RXFF=1", 1, (unsigned long long)ok);
  depth_errors += check_eq(V, "32nd received: RXFE=0", 0,
                           rd32(UART_BASE + UARTFR_OFF) & UARTFR_RXFE);
  depth_errors += drain_check_order(V, UART_FIFO_DEPTH, 0x80UL);
  if (depth_errors == 0)
    printf("UARTCOV:FIFO_FLAGS:TXFF_RXFF_AT_DEPTH\n");
  errors += depth_errors;

  // rxfe_after_drain
  errors += check_eq(V, "RXFE=1 once fully drained", UARTFR_RXFE,
                     rd32(UART_BASE + UARTFR_OFF) & UARTFR_RXFE);
  printf("UARTCOV:FIFO_FLAGS:RXFE_AFTER_DRAIN\n");

  // Leave flow control off for later sub-tests (UARTEN=0 before change).
  quiesce_and_drain();
  wr32(UART_BASE + UARTCR_OFF, 0UL);
  return errors;
}

//==============================================================================
// MEGASOC-IRQ-023: uart_interrupt_mask_status_clear_cycle
//==============================================================================

// RX/TX only (NOT RT, see header): with the source's UARTIMSC bit off,
// UARTRIS still shows the raw condition while UARTMIS is gated off; with
// the bit on, UARTMIS mirrors UARTRIS.
static int check_ris_mis_mask_cycle(const char *vplan_id, const char *src_label,
                                    uint32_t bit_mask)
{
  int errors = 0;
  uint32_t imsc = rd32(UART_BASE + UARTIMSC_OFF);

  // ris_set_regardless_of_mask (mask off)
  wr32(UART_BASE + UARTIMSC_OFF, imsc & ~bit_mask);
  errors += check_eq(vplan_id, "RIS set regardless of mask (mask off)", bit_mask,
                     rd32(UART_BASE + UARTRIS_OFF) & bit_mask);
  errors += check_eq(vplan_id, "MIS gated off when mask off", 0,
                     rd32(UART_BASE + UARTMIS_OFF) & bit_mask);
  printf("UARTCOV:INT_MASK_CLEAR:RIS_SET_REGARDLESS_OF_MASK:%s\n", src_label);

  // mis_gated_by_imsc (mask on): RIS unchanged, MIS now mirrors it.
  wr32(UART_BASE + UARTIMSC_OFF, imsc | bit_mask);
  errors += check_eq(vplan_id, "RIS still set regardless of mask (mask on)", bit_mask,
                     rd32(UART_BASE + UARTRIS_OFF) & bit_mask);
  errors += check_eq(vplan_id, "MIS gated by IMSC (mask on)", bit_mask,
                     rd32(UART_BASE + UARTMIS_OFF) & bit_mask);
  printf("UARTCOV:INT_MASK_CLEAR:MIS_GATED_BY_IMSC:%s\n", src_label);

  return errors;
}

static int test_int_rx(void)
{
  int errors = 0;
  const char *V = "MEGASOC-IRQ-023";
  int ok;

  printf("[%s] interrupt mask/status/clear checks: RX source\n", V);

  uart_config(UARTLCR_H_WLEN_8, // FEN=0: single-entry mode, deterministic RX trigger
              UARTCR_UARTEN | UARTCR_LBE | UARTCR_TXE | UARTCR_RXE);
  drain_rx_fifo();

  wr32(UART_BASE + UARTDR_OFF, 0x6DUL);
  ok = wait_until(UART_BASE + UARTFR_OFF, UARTFR_RXFE, 0, WAIT_ITERS_BYTE);
  errors += check_eq(V, "RX stimulus: byte arrives (RXFE clears)", 1, (unsigned long long)ok);
  ok = wait_until(UART_BASE + UARTRIS_OFF, UART_INT_RX, UART_INT_RX, WAIT_ITERS_BYTE);
  errors += check_eq(V, "RX stimulus: UARTRIS.RX asserts", 1, (unsigned long long)ok);

  errors += check_ris_mis_mask_cycle(V, "RX", UART_INT_RX);

  // Resolve the underlying condition first so the "cleared" readback is
  // deterministic (TRM §2.8.2: RX clears by reading or by RXIC).
  drain_rx_fifo();
  wr32(UART_BASE + UARTICR_OFF, UART_INT_RX);
  errors += check_eq(V, "ICR write clears UARTRIS.RX", 0,
                     rd32(UART_BASE + UARTRIS_OFF) & UART_INT_RX);
  errors += check_eq(V, "ICR write clears UARTMIS.RX", 0,
                     rd32(UART_BASE + UARTMIS_OFF) & UART_INT_RX);
  printf("UARTCOV:INT_MASK_CLEAR:ICR_CLEARS_RIS_AND_MIS:RX\n");

  return errors;
}

static int test_int_tx(void)
{
  int errors = 0;
  const char *V = "MEGASOC-IRQ-023";
  int ok;

  printf("[%s] interrupt mask/status/clear checks: TX source\n", V);

  uart_config(UARTLCR_H_WLEN_8, // FEN=0
              UARTCR_UARTEN | UARTCR_LBE | UARTCR_TXE | UARTCR_RXE);
  drain_rx_fifo();

  // TX-empty raw condition via a real write-then-drain edge (TRM §2.8.3:
  // set on a transition, not by enabling on an empty FIFO).
  ok = wait_until(UART_BASE + UARTFR_OFF, UARTFR_TXFE, UARTFR_TXFE, WAIT_ITERS_BYTE);
  errors += check_eq(V, "TX baseline: TXFE=1 before stimulus", 1, (unsigned long long)ok);
  wr32(UART_BASE + UARTDR_OFF, 0x2FUL);
  // Diagnostic only (not counted): the TXFE=0 transient with FEN=0 lasts
  // only until the holding register moves into the shift register.
  ok = wait_until(UART_BASE + UARTFR_OFF, UARTFR_TXFE, 0, WAIT_ITERS_BYTE);
  if (!ok)
    printf("[%s] DIAG (not counted): TXFE=0 transient not caught by polling\n", V);
  ok = wait_until(UART_BASE + UARTFR_OFF, UARTFR_TXFE, UARTFR_TXFE, WAIT_ITERS_BYTE);
  errors += check_eq(V, "TX stimulus: TXFE=1 again once fully transmitted (assert edge)",
                     1, (unsigned long long)ok);
  ok = wait_until(UART_BASE + UARTRIS_OFF, UART_INT_TX, UART_INT_TX, WAIT_ITERS_BYTE);
  errors += check_eq(V, "TX stimulus: UARTRIS.TX asserts", 1, (unsigned long long)ok);

  errors += check_ris_mis_mask_cycle(V, "TX", UART_INT_TX);

  wr32(UART_BASE + UARTICR_OFF, UART_INT_TX);
  errors += check_eq(V, "ICR write clears UARTRIS.TX", 0,
                     rd32(UART_BASE + UARTRIS_OFF) & UART_INT_TX);
  errors += check_eq(V, "ICR write clears UARTMIS.TX", 0,
                     rd32(UART_BASE + UARTMIS_OFF) & UART_INT_TX);
  printf("UARTCOV:INT_MASK_CLEAR:ICR_CLEARS_RIS_AND_MIS:TX\n");

  quiesce_and_drain(); // the byte we transmitted also arrived at RX
  return errors;
}

// Send one byte through LBE and wait until it is in the RX FIFO. Returns 1
// on arrival; *t_frame gets PMU cycles from the UARTDR write to detection.
static int rt_send_one(uint32_t byte, uint64_t *t_frame)
{
  uint64_t t0 = cyc();
  int ok;
  wr32(UART_BASE + UARTDR_OFF, byte);
  ok = wait_until(UART_BASE + UARTFR_OFF, UARTFR_RXFE, 0, WAIT_ITERS_BYTE);
  if (t_frame) *t_frame = cyc() - t0;
  return ok;
}

static int test_int_rt(void)
{
  int errors = 0;
  const char *V = "MEGASOC-IRQ-023";
  int ok;
  unsigned long polls_rt = 0, neg_polls;
  uint64_t t_frame = 0, t0, t_rt;
  unsigned long long bits_x10;
  uint32_t d;

  printf("[%s] interrupt mask/status/clear checks: RT source (RTIM=1)\n", V);

  // RT sub-test baud (IBRD latched by the UARTLCR_H write in uart_config),
  // FIFO mode, RX trigger level reset value (16) so one character stays
  // below it and RXRIS is not the condition being observed.
  wr32(UART_BASE + UARTCR_OFF, 0UL);
  wr32(UART_BASE + UARTIBRD_OFF, UART_IBRD_RT);
  wr32(UART_BASE + UARTFBRD_OFF, 0UL);
  wr32(UART_BASE + UARTIFLS_OFF, UARTIFLS_RESET);
  uart_config(UARTLCR_H_WLEN_8 | UARTLCR_H_FEN,
              UARTCR_UARTEN | UARTCR_LBE | UARTCR_TXE | UARTCR_RXE);
  drain_rx_fifo();
  wr32(UART_BASE + UARTICR_OFF, UART_INT_RT);
  // TRM Table 3-15 note a: RTIM=1 is a precondition for raw RT to set.
  wr32(UART_BASE + UARTIMSC_OFF, UART_INT_RT);

  // ---- round 1: RT asserts ~32 bit periods after the last character ----
  ok = rt_send_one(0x11UL, &t_frame);
  errors += check_eq(V, "RT stimulus: byte arrives, left unread", 1, (unsigned long long)ok);
  errors += check_eq(V, "RT not yet set when the byte arrives", 0,
                     rd32(UART_BASE + UARTRIS_OFF) & UART_INT_RT);
  t0 = cyc();
  ok = wait_until_n(UART_BASE + UARTRIS_OFF, UART_INT_RT, UART_INT_RT,
                    WAIT_ITERS_RT, &polls_rt);
  t_rt = cyc() - t0;
  errors += check_eq(V, "RT: UARTRIS.RT asserts (RTIM=1)", 1, (unsigned long long)ok);
  printf("[%s] RT after %lu polls, %llu cyc; frame %llu cyc\n", V, polls_rt,
         (unsigned long long)t_rt, (unsigned long long)t_frame);
  if (ok) {
    if (t_frame != 0ULL) {
      // bit periods ~= t_rt / (t_frame / 10), one frame = 10 bit periods.
      bits_x10 = (t_rt * 100ULL) / t_frame;
      printf("[%s] RT latency ~%llu.%llu bit periods (nominal 32)\n", V,
             bits_x10 / 10ULL, bits_x10 % 10ULL);
      errors += check_eq(V, "RT latency within 16..64 bit periods", 1,
                         (unsigned long long)(bits_x10 >= RT_BITS_MIN * 10ULL &&
                                              bits_x10 <= RT_BITS_MAX * 10ULL));
    } else {
      printf("[%s] PMU cycle counter not counting: RT window not measured\n", V);
    }
  }
  // RTRIS == RTMIS by architecture (TRM Table 3-15 note a).
  errors += check_eq(V, "RT: UARTMIS.RT == UARTRIS.RT == 1", UART_INT_RT,
                     rd32(UART_BASE + UARTMIS_OFF) & UART_INT_RT);

  // UARTICR bit6 clears RT in both RIS and MIS (constant write, no RMW).
  wr32(UART_BASE + UARTICR_OFF, UART_INT_RT);
  errors += check_eq(V, "ICR write clears UARTRIS.RT", 0,
                     rd32(UART_BASE + UARTRIS_OFF) & UART_INT_RT);
  errors += check_eq(V, "ICR write clears UARTMIS.RT", 0,
                     rd32(UART_BASE + UARTMIS_OFF) & UART_INT_RT);
  d = rd32(UART_BASE + UARTDR_OFF) & 0xFFFUL;
  errors += check_eq(V, "RT round 1: received byte", 0x11UL, d);
  drain_rx_fifo();
  wr32(UART_BASE + UARTICR_OFF, UART_INT_RT);
  printf("UARTCOV:INT_MASK_CLEAR:ICR_CLEARS_RIS_AND_MIS:RT\n");

  // ---- round 2: reading the FIFO empty clears RT (TRM §2.8.4) ----
  ok = rt_send_one(0x22UL, (uint64_t *)0);
  errors += check_eq(V, "RT round 2: byte arrives", 1, (unsigned long long)ok);
  ok = wait_until(UART_BASE + UARTRIS_OFF, UART_INT_RT, UART_INT_RT, WAIT_ITERS_RT);
  errors += check_eq(V, "RT round 2: UARTRIS.RT asserts", 1, (unsigned long long)ok);
  d = rd32(UART_BASE + UARTDR_OFF) & 0xFFFUL;
  errors += check_eq(V, "RT round 2: received byte", 0x22UL, d);
  errors += check_eq(V, "RT round 2: FIFO now empty (RXFE=1)", UARTFR_RXFE,
                     rd32(UART_BASE + UARTFR_OFF) & UARTFR_RXFE);
  errors += check_eq(V, "FIFO read empty clears UARTRIS.RT", 0,
                     rd32(UART_BASE + UARTRIS_OFF) & UART_INT_RT);
  errors += check_eq(V, "FIFO read empty clears UARTMIS.RT", 0,
                     rd32(UART_BASE + UARTMIS_OFF) & UART_INT_RT);
  printf("UARTCOV:INT_MASK_CLEAR:RT_CLEARED_BY_FIFO_EMPTY:RT\n");

  // ---- round 3: RTIM=0, same stimulus -> RIS[6] (and MIS[6]) stay 0 ----
  // Window = 4x the round-1 poll count (which spanned ~32 bit periods),
  // with a floor, so the negative window is >> one RT period.
  wr32(UART_BASE + UARTIMSC_OFF, 0UL);
  wr32(UART_BASE + UARTICR_OFF, UART_INT_RT);
  neg_polls = polls_rt * 4UL;
  if (neg_polls < STAY_ITERS_RT_MIN) neg_polls = STAY_ITERS_RT_MIN;
  ok = rt_send_one(0x33UL, (uint64_t *)0);
  errors += check_eq(V, "RT round 3 (RTIM=0): byte arrives", 1, (unsigned long long)ok);
  ok = stays_until(UART_BASE + UARTRIS_OFF, UART_INT_RT, 0, neg_polls);
  errors += check_eq(V, "RTIM=0: UARTRIS.RT stays 0 (mask is an enable)", 1,
                     (unsigned long long)ok);
  errors += check_eq(V, "RTIM=0: UARTMIS.RT stays 0", 0,
                     rd32(UART_BASE + UARTMIS_OFF) & UART_INT_RT);
  d = rd32(UART_BASE + UARTDR_OFF) & 0xFFFUL;
  errors += check_eq(V, "RT round 3: received byte", 0x33UL, d);
  printf("UARTCOV:INT_MASK_CLEAR:RT_RIS_EQ_MIS_RTIM_0_NO_RT:RT\n");

  drain_rx_fifo();
  wr32(UART_BASE + UARTICR_OFF, UART_INT_RT);
  return errors;
}

static int test_int_mask_clear(void)
{
  int errors = 0;
  errors += test_int_rx();
  errors += test_int_tx();
  errors += test_int_rt();
  return errors;
}

int main(void)
{
  int errors = 0;
  uint32_t orig_cr, orig_lcrh, orig_imsc, orig_ibrd, orig_fbrd, orig_ifls;

  UartStdOutInit();
  pmu_init();

  printf("MegaSoC PL011 UART register control/response test (tc_uart_control_response)\n");
  printf("vplan: MEGASOC-CONN-014, MEGASOC-CONN-015, MEGASOC-CONN-016, MEGASOC-IRQ-023\n");

  errors += check_eq("MEGASOC-CONN-014", "PL011 base matches sys_memory_map.h SYS_PL011_UART",
                     UART_BASE, (unsigned long long)SYS_PL011_UART);

  // Save every register this test will touch, before touching anything.
  orig_cr   = rd32(UART_BASE + UARTCR_OFF);
  orig_lcrh = rd32(UART_BASE + UARTLCR_H_OFF);
  orig_imsc = rd32(UART_BASE + UARTIMSC_OFF);
  orig_ibrd = rd32(UART_BASE + UARTIBRD_OFF);
  orig_fbrd = rd32(UART_BASE + UARTFBRD_OFF);
  orig_ifls = rd32(UART_BASE + UARTIFLS_OFF);

  // File-wide divisor (IBRD reset value 0 is invalid, contract baud_rate).
  // Written with UARTEN=0 and latched by the first UARTLCR_H write in
  // uart_config() (TRM §3.3.7).
  wr32(UART_BASE + UARTCR_OFF, 0UL);
  wr32(UART_BASE + UARTIBRD_OFF, UART_IBRD_MAIN);
  wr32(UART_BASE + UARTFBRD_OFF, 0UL);

  errors += test_enable_gating();
  errors += test_loopback_data_path();
  errors += test_fifo_flags();
  errors += test_int_mask_clear();

  // Restore every touched register (UARTEN=0 first; IBRD/FBRD before the
  // latching UARTLCR_H write), then verify by readback.
  quiesce_and_drain();
  wr32(UART_BASE + UARTCR_OFF, 0UL);
  wr32(UART_BASE + UARTIMSC_OFF, orig_imsc);
  wr32(UART_BASE + UARTIFLS_OFF, orig_ifls);
  wr32(UART_BASE + UARTIBRD_OFF, orig_ibrd);
  wr32(UART_BASE + UARTFBRD_OFF, orig_fbrd);
  wr32(UART_BASE + UARTLCR_H_OFF, orig_lcrh);
  wr32(UART_BASE + UARTICR_OFF, 0x7FFUL);
  wr32(UART_BASE + UARTCR_OFF, orig_cr);

  errors += check_eq("MEGASOC-CONN-014", "UARTCR restored", orig_cr,
                     rd32(UART_BASE + UARTCR_OFF));
  errors += check_eq("MEGASOC-CONN-016", "UARTLCR_H restored", orig_lcrh,
                     rd32(UART_BASE + UARTLCR_H_OFF));
  errors += check_eq("MEGASOC-IRQ-023", "UARTIMSC restored", orig_imsc,
                     rd32(UART_BASE + UARTIMSC_OFF));
  errors += check_eq("MEGASOC-IRQ-023", "UARTIFLS restored", orig_ifls,
                     rd32(UART_BASE + UARTIFLS_OFF));
  errors += check_eq("MEGASOC-IRQ-023", "UARTIBRD restored", orig_ibrd,
                     rd32(UART_BASE + UARTIBRD_OFF));
  errors += check_eq("MEGASOC-IRQ-023", "UARTFBRD restored", orig_fbrd,
                     rd32(UART_BASE + UARTFBRD_OFF));

  printf("Total number of uart control/response errors: %d\n", errors);

  if (errors == 0) {
    TEST_PASS();
  } else {
    TEST_FAIL();
  }

  return 0;
}
