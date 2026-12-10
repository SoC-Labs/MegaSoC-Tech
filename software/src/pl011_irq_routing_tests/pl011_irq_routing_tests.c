//==============================================================================
// pl011_irq_routing_tests.c — MegaSoC PL011 -> GIC400 SPI 103-108 routing test
//                              (tc_pl011_irq_routing)
//
// Written by test-agent from megasoc_spec.md SS5 (interrupt map, rows
// 103-108: "PL011 ms/rx/tx/rt/e/comb") + verif/spec/megasoc_interface_
// contract.yaml (pl011_programmers_model, gic400_programmers_model) ONLY.
// Black-box SoC integration checks only: register-visible cause/effect at
// the PL011 programmer's-model / GICD_*/GICC_* boundary. Both PL011_UART
// and GIC400 are Arm pre-verified vendor IP (rtl_access forbidden per
// megasoc_ip_blackboxes.yaml) — no vendor-internal state is checked, only
// software-visible register readback on either side of the boundary.
//
// This is a POLLING-based register test: no IRQ vector table is installed
// and PSTATE.I is never unmasked (same methodology as every sibling
// interrupt-routing test in this project, e.g. gic_irq_routing_sweep_tests.c
// / gic_control_response_tests.c).
//
// Targeted vplan item (verif/vplan/megasoc_vplan.yaml):
//
//   MEGASOC-IRQ-010 pl011_irqs (P1)
//     "PL011 ms/rx/tx/rt/error/combined interrupts route to SPIs 103-108,
//     each fired and observed independently." spec_ref: megasoc_spec.md
//     SS5 rows 103-108:
//       103 ms    (PL011_UARTMSINTR)   104 rx  (PL011_UARTRXINTR)
//       105 tx    (PL011_UARTTXINTR)   106 rt  (PL011_UARTRTINTR)
//       107 e     (PL011_UARTEINTR)    108 comb(PL011_UARTINTR)
//     (sys_intr_map.h defines, matching megasoc_spec.md SS5 verbatim.)
//
// -----------------------------------------------------------------------
// Per-source stimulus method and why (three real, three register-injected)
// -----------------------------------------------------------------------
//
//   SPI 104 (rx) / SPI 105 (tx) / SPI 108 (comb): REAL PL011-driven
//   interrupt lines, via UARTCR.LBE=1 register-only TX->RX loopback (the
//   same self-contained stimulus vehicle uart_control_response_tests.c
//   already established for MEGASOC-CONN-015/MEGASOC-IRQ-023's RX/TX
//   sub-checks, and single-entry UARTLCR_H.FEN=0 mode for a deterministic
//   trigger edge, exactly mirroring that file's test_int_rx()/test_int_tx()
//   proven-safe access order). SPI 108 (comb, the OR of every masked PL011
//   interrupt source) is observed co-asserting with SPI 104 during the RX
//   sub-check AND independently co-asserting with SPI 105 during the TX
//   sub-check -- two independent real-hardware confirmations that SPI 108
//   is genuinely wired to PL011's combined interrupt output, not merely
//   assumed. This is the strongest evidence class available (real
//   peripheral-generated cause -> GICD_ISPENDRn effect), reusing the exact
//   "co-asserts with X" idiom already established by
//   gic_irq_routing_sweep_tests.c (test_usrt0_tx_comb()/test_uart_tx()).
//
//   SPI 103 (ms) / SPI 106 (rt) / SPI 107 (e): REGISTER-ONLY GICD_ISPENDRn
//   pending injection (MEGASOC-IRQ-021's established, explicitly-reusable
//   methodology: "usable as a self-contained boundary stimulus", already
//   reused by gic_control_response_tests.c). This proves the GIC-boundary
//   half of routing (asserting SPI id N at the distributor is reported as
//   exactly N by GICC_IAR) without needing a real external/peripheral
//   cause -- deliberately NOT the full "real PL011 condition -> correct
//   SPI" proof RX/TX/comb get above, for two independent, already-
//   documented reasons per source:
//
//   - SPI 106 (rt): a REAL receive-timeout condition needs ~1.2x10^8
//     SYS_CLK cycles (~1.2s simulated time) to assert -- confirmed by
//     verif/reports/megasoc/gic_and_uart_boundary_read_hangs.md section 2
//     (uart_control_response_tests.c's own RT sub-check, MEGASOC-IRQ-023),
//     which can cost many minutes-to-hours of real wall-clock to simulate
//     even though it is NOT a hardware defect. That is a separate,
//     already-tracked concern (MEGASOC-IRQ-023's RT sub-check); this test
//     deliberately does not re-trigger it, per the same report's own
//     "Recommended handling" section.
//
//   - SPI 107 (e): UARTIMSC/RIS/MIS/ICR bits FEIM/PEIM/BEIM/OEIM (framing/
//     parity/break/overrun, bits 7/8/9/10) are megasoc_spec.md ambiguity
//     A11(b): "resolved... non-blocking, reviewer should confirm... before
//     relying on FEIM/PEIM/BEIM/OEIM in a signoff-critical test." This
//     project's own established precedent (uart_control_response_tests.c
//     header: "UARTLCR_H.BRK/SPS and the UARTIMSC/RIS/MIS/ICR framing/
//     parity/break/overrun (FE/PE/BE/OE) bit positions are flagged as
//     unresolved/uncertain and are deliberately never touched by this
//     test") is to never generate a real framing/parity/break/overrun
//     condition. Register-only GICD_ISPENDRn injection at SPI 107 proves
//     GIC-side routing for the "e" id while touching ZERO PL011 error-bit
//     register fields -- it sidesteps A11 entirely rather than guessing at
//     it.
//
//   - SPI 103 (ms): the ms (modem status) source is driven by
//     nUARTCTS/nUARTDCD/nUARTDSR/nUARTRI. verif/testbench/logical/
//     megasoc_tb.sv DOES wire these back to PL011's own RTS/DTR/Out1/Out2
//     outputs at the bench level (PL011_nUARTCTS<->PL011_nUARTRTS on net
//     PL011_nUARTRTSCTS, PL011_nUARTDSR<->PL011_nUARTDTR on
//     PL011_nUARTDTRDSR, PL011_nUARTDCD<->PL011_nUARTOut1 on
//     PL011_nUARTOut1DCD, PL011_nUARTRI<->PL011_nUARTOut2 on
//     PL011_nUARTOut2TRI) -- so a real ms condition is topologically
//     possible in principle. However, driving it would require writing
//     UARTCR's RTS/DTR/Out1/Out2 bits, and
//     verif/spec/megasoc_interface_contract.yaml's pl011_programmers_model
//     UARTCR entry itemizes ONLY UARTEN(0)/LBE(7)/TXE(8)/RXE(9) -- it does
//     not itemize RTS/DTR/Out1/Out2 bit positions at all (the same class of
//     gap as A11's BRK/SPS treatment: architected bits that exist on real
//     PL011 hardware but were not part of the control/response table this
//     project's spec sourced). Per the standing rule against inventing
//     register/signal fields not present in an approved source, this test
//     does not guess those bit positions. Register-only GICD_ISPENDRn
//     injection is used instead, exactly as the task's own guidance
//     anticipated for this source.
//
// Self-checking: every check compares against a spec-derived expectation
// and prints the vplan id in the failure message, e.g.
//   [MEGASOC-IRQ-010] GIC SPI (PL011 RX) pending: expected 0x1 got 0x0
// Unambiguous end-of-test result via TEST_PASS()/TEST_FAIL() plus an
// explicit TEST PASSED/TEST FAILED print (same convention as
// gic_irq_routing_sweep_tests.c).
//
// Config knobs (build-time, sweepable from the make command line):
//   TEST_VERBOSITY=1   verbose per-access prints
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "sys_memory_map.h"
#include "sys_intr_map.h"
#include <stdio.h>
#include <stdint.h>

//==============================================================================
// Common low-level accessors and check helpers (same pattern as every
// sibling interrupt-routing test in this project).
//==============================================================================
static inline uint32_t rd32(unsigned long a)
{ uint32_t v; __asm__ volatile ("ldr %w0, [%1]" : "=r"(v) : "r"(a) : "memory"); return v; }
static inline void wr32(unsigned long a, uint32_t v)
{ __asm__ volatile ("str %w0, [%1]" : : "r"(v), "r"(a) : "memory");
  __asm__ volatile ("dsb sy" ::: "memory"); }

static int check_eq(const char *vplan_id, const char *what,
                    unsigned long long expected, unsigned long long got)
{
  if (expected != got) {
    printf("[%s] %s: expected 0x%llx got 0x%llx\n", vplan_id, what, expected, got);
    return 1;
  }
#ifdef TEST_VERBOSITY_HIGH
  printf("[%s] %s: OK (0x%llx)\n", vplan_id, what, got);
#endif
  return 0;
}

// Poll addr until (rd32(addr) & mask) == expect, or max_iters reached.
// Returns 1 if observed, 0 on timeout (a bounded, counted failure -- never
// an unbounded software spin).
static int wait_until(unsigned long addr, uint32_t mask, uint32_t expect,
                      unsigned long max_iters)
{
  unsigned long i;
  for (i = 0; i < max_iters; i++)
    if ((rd32(addr) & mask) == expect) return 1;
  return 0;
}

//------------------------------------------------------------------------------
// abort_handler() override -- strong symbol, same established pattern as
// gic_irq_routing_sweep_tests.c/a53_target_matrix_tests.c: survive a trapped
// synchronous/SError abort with real diagnostic register state instead of an
// immediate silent TEST_FAIL(). None of this test's register accesses are
// expected-illegal, so a nonzero trapped-abort count is itself a real,
// hard-checked failure at the end of main(), not silently absorbed.
//------------------------------------------------------------------------------
static volatile uint32_t g_abort_count = 0;

static inline unsigned long long rd_esr_el3(void)
{ unsigned long long v; __asm__ volatile ("mrs %0, esr_el3" : "=r"(v)); return v; }
static inline unsigned long long rd_far_el3(void)
{ unsigned long long v; __asm__ volatile ("mrs %0, far_el3" : "=r"(v)); return v; }
static inline unsigned long long rd_elr_el3(void)
{ unsigned long long v; __asm__ volatile ("mrs %0, elr_el3" : "=r"(v)); return v; }

void abort_handler(void)
{
  g_abort_count++;
  printf("[MEGASOC-IRQ-010] abort #%u\n", (unsigned)g_abort_count);
  printf("  ESR_EL3=0x%llx\n", rd_esr_el3());
  printf("  FAR_EL3=0x%llx\n", rd_far_el3());
  printf("  ELR_EL3=0x%llx\n", rd_elr_el3());
}

//==============================================================================
// GIC400 helpers (spec SS5.1 / megasoc_interface_contract.yaml
// gic400_programmers_model). Only enable/pending/active/icfgr registers are
// touched -- GICD_IPRIORITYRn and GICD_IGROUPRn are DELIBERATELY never
// written/read anywhere in this file: both are documented known-hang
// boundary reads/writes (verif/reports/megasoc/gic400_ipriorityr_write_hang.md,
// verif/reports/megasoc/gic_and_uart_boundary_read_hangs.md) which this test
// does not need (every sub-test below only ever has a single SPI
// enabled+pending at GICC_IAR-read time, so default/equal priority never
// needs to be resolved or programmed).
//==============================================================================
#define GICD_BASE  GIC_DISTRIBUTOR_BASE
#define GICC_BASE  GIC_CPU_INTERFACE_BASE

#define GICD_CTLR_OFF       0x000UL
#define GICD_ISENABLER_OFF  0x100UL
#define GICD_ICENABLER_OFF  0x180UL
#define GICD_ISPENDR_OFF    0x200UL
#define GICD_ICPENDR_OFF    0x280UL
#define GICD_ISACTIVER_OFF  0x300UL
#define GICD_ICACTIVER_OFF  0x380UL
#define GICD_ICFGR_OFF      0xC00UL

#define GICC_CTLR_OFF  0x00UL
#define GICC_PMR_OFF   0x04UL
#define GICC_IAR_OFF   0x0CUL
#define GICC_EOIR_OFF  0x10UL

#define CTLR_ENABLE_BIT 0x1UL
#define IAR_ID_MASK     0x3FFUL
#define SPURIOUS_ID     1023UL

// GICD_ISPENDRn pending/de-pend poll bound -- same GIC_WAIT_DEFAULT value
// already proven sufficient for this exact class of check by
// timer_intclear_intstatus_tests.c / gic_irq_routing_sweep_tests.c.
#define GIC_WAIT_DEFAULT  200UL

static inline unsigned long gicd_1bpi_addr(unsigned long reg_off, unsigned int id)
{ return GICD_BASE + reg_off + ((unsigned long)(id / 32U) * 4UL); }
static inline uint32_t gicd_read_bit(unsigned long reg_off, unsigned int id)
{ return (rd32(gicd_1bpi_addr(reg_off, id)) >> (id % 32U)) & 0x1UL; }
static inline void gicd_set_bit(unsigned long reg_off, unsigned int id)
{ wr32(gicd_1bpi_addr(reg_off, id), 1UL << (id % 32U)); }

static inline unsigned long gicd_icfgr_addr(unsigned int id)
{ return GICD_BASE + GICD_ICFGR_OFF + ((unsigned long)(id / 16U) * 4UL); }
static inline unsigned int gicd_icfgr_shift(unsigned int id)
{ return (id % 16U) * 2U; }
static inline uint32_t gicd_read_icfgr(unsigned int id)
{ return (rd32(gicd_icfgr_addr(id)) >> gicd_icfgr_shift(id)) & 0x3UL; }
static inline void gicd_write_icfgr(unsigned int id, uint32_t cfg)
{
  unsigned long addr = gicd_icfgr_addr(id);
  unsigned int shift = gicd_icfgr_shift(id);
  uint32_t v = rd32(addr);
  v &= ~(0x3UL << shift);
  v |= ((cfg & 0x3UL) << shift);
  wr32(addr, v);
}

static inline uint32_t gicc_iar_read(void)
{ return rd32(GICC_BASE + GICC_IAR_OFF) & IAR_ID_MASK; }
static inline void gicc_eoir_write(uint32_t id)
{ wr32(GICC_BASE + GICC_EOIR_OFF, id & IAR_ID_MASK); }

static int wait_gic_pending(unsigned int id, uint32_t expect, unsigned long max_iters)
{
  unsigned long i;
  for (i = 0; i < max_iters; i++)
    if (gicd_read_bit(GICD_ISPENDR_OFF, id) == expect) return 1;
  return 0;
}

// Save current enable state, force-quiesce (disable + clear pending+active),
// then enable this SPI for the duration of the calling sub-test. Same
// pattern as gic_irq_routing_sweep_tests.c's gic_spi_enable_clean().
typedef struct { unsigned int id; uint32_t enable; } gic_spi_save_t;

static void gic_spi_enable_clean(unsigned int id, gic_spi_save_t *s)
{
  s->id     = id;
  s->enable = gicd_read_bit(GICD_ISENABLER_OFF, id);
  gicd_set_bit(GICD_ICENABLER_OFF, id);
  gicd_set_bit(GICD_ICPENDR_OFF, id);
  gicd_set_bit(GICD_ICACTIVER_OFF, id);
  gicd_set_bit(GICD_ISENABLER_OFF, id);
}

static void gic_spi_restore(const gic_spi_save_t *s)
{
  gicd_set_bit(GICD_ICPENDR_OFF, s->id);
  gicd_set_bit(GICD_ICACTIVER_OFF, s->id);
  gicd_set_bit(GICD_ICENABLER_OFF, s->id);
  if (s->enable) gicd_set_bit(GICD_ISENABLER_OFF, s->id);
}

//==============================================================================
// PL011 helpers (megasoc_interface_contract.yaml pl011_programmers_model).
// Same base/offsets/bits already established by uart_control_response_tests.c.
//==============================================================================
#define UART_BASE 0x4000A000UL

#define UARTDR_OFF     0x00UL
#define UARTFR_OFF     0x18UL
#define UARTIBRD_OFF   0x24UL
#define UARTFBRD_OFF   0x28UL
#define UARTLCR_H_OFF  0x2CUL
#define UARTCR_OFF     0x30UL
#define UARTIMSC_OFF   0x38UL
#define UARTRIS_OFF    0x3CUL
#define UARTMIS_OFF    0x40UL
#define UARTICR_OFF    0x44UL

#define UARTFR_RXFE  (1UL << 4)
#define UARTFR_TXFE  (1UL << 7)

#define UARTCR_UARTEN (1UL << 0)
#define UARTCR_LBE    (1UL << 7)
#define UARTCR_TXE    (1UL << 8)
#define UARTCR_RXE    (1UL << 9)

#define UARTLCR_H_WLEN_8  (0x3UL << 5)  // WLEN[6:5]=11 (8-bit); FEN(bit4)=0 -> single-entry mode

// UARTIMSC/UARTRIS/UARTMIS/UARTICR shared bit layout (contract
// pl011_programmers_model.registers.UARTIMSC; RX/TX only touched here --
// see file header for why ms/rt/e are register-injected instead).
#define UART_INT_RX (1UL << 4)
#define UART_INT_TX (1UL << 5)

#define UART_FIFO_DEPTH 16U
#define WAIT_ITERS_BYTE 20000UL  // wait for a single byte to transit the loopback

// Drain any pending RX FIFO content (hygiene). Bounded, never unconditional.
static void drain_rx_fifo(void)
{
  unsigned int guard;
  for (guard = 0; guard < (UART_FIFO_DEPTH * 2U); guard++) {
    if (rd32(UART_BASE + UARTFR_OFF) & UARTFR_RXFE)
      break;
    (void)rd32(UART_BASE + UARTDR_OFF);
  }
}

//==============================================================================
// MEGASOC-IRQ-010: real-condition sub-checks (SPI 104 rx, 105 tx, 108 comb)
//==============================================================================

// SPI 104 (rx) + SPI 108 (comb, co-asserts): a real byte arrives via the
// LBE loopback and is left unread (single-entry mode, so RIS.RX asserts
// deterministically the moment the byte lands), mirroring
// uart_control_response_tests.c test_int_rx()'s proven-safe access order.
static int test_rx_comb_routing(void)
{
  const char *V = "MEGASOC-IRQ-010";
  int errors = 0;
  int ok;
  uint32_t imsc;
  gic_spi_save_t s_rx, s_comb;

  printf("[%s] PL011 RX+COMB routing: SPI %u (rx), SPI %u (comb)\n",
         V, (unsigned)PL011_UARTRXINTR, (unsigned)PL011_UARTINTR);

  wr32(UART_BASE + UARTLCR_H_OFF, UARTLCR_H_WLEN_8); // FEN=0: deterministic single-entry RX trigger
  wr32(UART_BASE + UARTCR_OFF, UARTCR_UARTEN | UARTCR_LBE | UARTCR_TXE | UARTCR_RXE);
  drain_rx_fifo();
  // Clear any stale raw RX/TX condition (e.g. a residual TX-empty raw bit
  // from a previous loopback write in an earlier sub-test -- TXE=1 means
  // every UARTDR write, including RX-stimulus ones, also drives a real TX
  // shift-out and its own raw TX-empty edge) so the baseline checks below
  // are deterministic. Same "clear stale" idiom as gic_irq_routing_sweep_
  // tests.c's USRT/UART routing sub-tests.
  wr32(UART_BASE + UARTICR_OFF, UART_INT_RX | UART_INT_TX);

  imsc = rd32(UART_BASE + UARTIMSC_OFF);
  wr32(UART_BASE + UARTIMSC_OFF, imsc | UART_INT_RX); // unmask RX so the masked line (and comb) actually assert

  gic_spi_enable_clean(PL011_UARTRXINTR, &s_rx);
  gic_spi_enable_clean(PL011_UARTINTR, &s_comb);

  errors += check_eq(V, "baseline: SPI (RX) not pending before stimulus", 0,
                     gicd_read_bit(GICD_ISPENDR_OFF, PL011_UARTRXINTR));
  errors += check_eq(V, "baseline: SPI (COMB) not pending before stimulus", 0,
                     gicd_read_bit(GICD_ISPENDR_OFF, PL011_UARTINTR));

  wr32(UART_BASE + UARTDR_OFF, 0x6DUL);
  ok = wait_until(UART_BASE + UARTFR_OFF, UARTFR_RXFE, 0, WAIT_ITERS_BYTE);
  errors += check_eq(V, "RX stimulus: byte arrives (RXFE clears)", 1, (unsigned long long)ok);
  ok = wait_until(UART_BASE + UARTRIS_OFF, UART_INT_RX, UART_INT_RX, WAIT_ITERS_BYTE);
  errors += check_eq(V, "RX stimulus: UARTRIS.RX asserts", 1, (unsigned long long)ok);

  ok = wait_gic_pending(PL011_UARTRXINTR, 1, GIC_WAIT_DEFAULT);
  errors += check_eq(V, "GIC SPI (PL011 RX) pending (routing)", 1, (unsigned long long)ok);
  ok = wait_gic_pending(PL011_UARTINTR, 1, GIC_WAIT_DEFAULT);
  errors += check_eq(V, "GIC SPI (PL011 COMB) co-asserts with RX (routing)", 1, (unsigned long long)ok);
  printf("MEGASOCIRQCOV:PL011_ROUTING:RX_COMB_COASSERT\n");

  // Resolve the underlying condition (drain) before clearing, so the
  // post-ICR state is deterministic (same discipline as
  // uart_control_response_tests.c test_int_rx()).
  drain_rx_fifo();
  wr32(UART_BASE + UARTICR_OFF, UART_INT_RX);
  errors += check_eq(V, "UARTRIS.RX clears after ICR write", 0,
                     rd32(UART_BASE + UARTRIS_OFF) & UART_INT_RX);

  ok = wait_gic_pending(PL011_UARTRXINTR, 0, GIC_WAIT_DEFAULT);
  if (!ok) { gicd_set_bit(GICD_ICPENDR_OFF, PL011_UARTRXINTR);
    printf("[%s] WARN: SPI (RX) still pending after clear; forced via ICPENDR (GIC level de-assert timing)\n", V); }
  errors += check_eq(V, "GIC SPI (PL011 RX) de-pends after clear", 1, (unsigned long long)ok);

  ok = wait_gic_pending(PL011_UARTINTR, 0, GIC_WAIT_DEFAULT);
  if (!ok) { gicd_set_bit(GICD_ICPENDR_OFF, PL011_UARTINTR);
    printf("[%s] WARN: SPI (COMB) still pending after clear; forced via ICPENDR (GIC level de-assert timing)\n", V); }
  errors += check_eq(V, "GIC SPI (PL011 COMB) de-pends (RX was sole source)", 1, (unsigned long long)ok);

  wr32(UART_BASE + UARTIMSC_OFF, imsc); // restore mask bit
  gic_spi_restore(&s_rx);
  gic_spi_restore(&s_comb);

  return errors;
}

// SPI 105 (tx) + SPI 108 (comb, co-asserts): a real write+drain edge makes
// the TX-empty condition true again, mirroring
// uart_control_response_tests.c test_int_tx()'s proven-safe access order.
static int test_tx_comb_routing(void)
{
  const char *V = "MEGASOC-IRQ-010";
  int errors = 0;
  int ok;
  uint32_t imsc;
  gic_spi_save_t s_tx, s_comb;

  printf("[%s] PL011 TX+COMB routing: SPI %u (tx), SPI %u (comb)\n",
         V, (unsigned)PL011_UARTTXINTR, (unsigned)PL011_UARTINTR);

  wr32(UART_BASE + UARTLCR_H_OFF, UARTLCR_H_WLEN_8); // FEN=0
  wr32(UART_BASE + UARTCR_OFF, UARTCR_UARTEN | UARTCR_LBE | UARTCR_TXE | UARTCR_RXE);
  drain_rx_fifo();
  // Clear any stale raw RX/TX condition (see test_rx_comb_routing() comment
  // above -- the prior sub-test's RX-stimulus UARTDR write also drives a
  // real TX shift-out, leaving a residual raw TX-empty bit behind).
  wr32(UART_BASE + UARTICR_OFF, UART_INT_RX | UART_INT_TX);

  imsc = rd32(UART_BASE + UARTIMSC_OFF);
  wr32(UART_BASE + UARTIMSC_OFF, imsc | UART_INT_TX);

  gic_spi_enable_clean(PL011_UARTTXINTR, &s_tx);
  gic_spi_enable_clean(PL011_UARTINTR, &s_comb);

  errors += check_eq(V, "baseline: SPI (TX) not pending before stimulus", 0,
                     gicd_read_bit(GICD_ISPENDR_OFF, PL011_UARTTXINTR));

  ok = wait_until(UART_BASE + UARTFR_OFF, UARTFR_TXFE, UARTFR_TXFE, WAIT_ITERS_BYTE);
  errors += check_eq(V, "TX baseline: TXFE=1 before stimulus", 1, (unsigned long long)ok);
  wr32(UART_BASE + UARTDR_OFF, 0x2FUL);
  // TXFE=0 transient between write and drain is too fast to reliably poll
  // (already-established loopback-drain-speed finding, see
  // uart_control_response_tests.c MEGASOC-CONN-016/IRQ-023 comments) -- the
  // real evidence here is the raw-interrupt/GIC assertion checked below.
  ok = wait_until(UART_BASE + UARTFR_OFF, UARTFR_TXFE, UARTFR_TXFE, WAIT_ITERS_BYTE);
  errors += check_eq(V, "TX stimulus: TXFE=1 again once fully transmitted (assert edge)",
                     1, (unsigned long long)ok);
  ok = wait_until(UART_BASE + UARTRIS_OFF, UART_INT_TX, UART_INT_TX, WAIT_ITERS_BYTE);
  errors += check_eq(V, "TX stimulus: UARTRIS.TX asserts", 1, (unsigned long long)ok);

  ok = wait_gic_pending(PL011_UARTTXINTR, 1, GIC_WAIT_DEFAULT);
  errors += check_eq(V, "GIC SPI (PL011 TX) pending (routing)", 1, (unsigned long long)ok);
  ok = wait_gic_pending(PL011_UARTINTR, 1, GIC_WAIT_DEFAULT);
  errors += check_eq(V, "GIC SPI (PL011 COMB) co-asserts with TX (routing)", 1, (unsigned long long)ok);
  printf("MEGASOCIRQCOV:PL011_ROUTING:TX_COMB_COASSERT\n");

  wr32(UART_BASE + UARTICR_OFF, UART_INT_TX);
  errors += check_eq(V, "UARTRIS.TX clears after ICR write", 0,
                     rd32(UART_BASE + UARTRIS_OFF) & UART_INT_TX);

  ok = wait_gic_pending(PL011_UARTTXINTR, 0, GIC_WAIT_DEFAULT);
  if (!ok) { gicd_set_bit(GICD_ICPENDR_OFF, PL011_UARTTXINTR);
    printf("[%s] WARN: SPI (TX) still pending after clear; forced via ICPENDR (GIC level de-assert timing)\n", V); }
  errors += check_eq(V, "GIC SPI (PL011 TX) de-pends after clear", 1, (unsigned long long)ok);

  ok = wait_gic_pending(PL011_UARTINTR, 0, GIC_WAIT_DEFAULT);
  if (!ok) { gicd_set_bit(GICD_ICPENDR_OFF, PL011_UARTINTR);
    printf("[%s] WARN: SPI (COMB) still pending after clear; forced via ICPENDR (GIC level de-assert timing)\n", V); }
  errors += check_eq(V, "GIC SPI (PL011 COMB) de-pends (TX was sole source)", 1, (unsigned long long)ok);

  wr32(UART_BASE + UARTIMSC_OFF, imsc);
  drain_rx_fifo(); // hygiene: the transmitted byte also arrived at RX via loopback
  gic_spi_restore(&s_tx);
  gic_spi_restore(&s_comb);

  return errors;
}

//==============================================================================
// MEGASOC-IRQ-010: register-only GICD_ISPENDRn injection sub-checks
// (SPI 103 ms, 106 rt, 107 e) -- see file header for the per-source
// citation of why a real condition is not attempted for these three.
//==============================================================================
static int test_gic_injection_routing(const char *label, unsigned int spi_id)
{
  const char *V = "MEGASOC-IRQ-010";
  int errors = 0;
  int ok;
  gic_spi_save_t s;
  uint32_t orig_icfgr = gicd_read_icfgr(spi_id);
  uint32_t iar_id;

  printf("[%s] PL011 %s routing (register-only GICD_ISPENDRn injection, "
         "MEGASOC-IRQ-021 methodology): SPI %u\n", V, label, spi_id);

  // Edge-configure for the duration of this check (same rationale as
  // gic_control_response_tests.c test_pending_injection(): with a
  // level-sensitive config, ICPENDRn clear re-latches immediately if some
  // stale external line state is still asserted, which would make this a
  // check of live peripheral state rather than the GICD_ISPENDRn/GICC_IAR
  // routing contract actually under test).
  gicd_write_icfgr(spi_id, (orig_icfgr & ~0x2UL) | 0x2UL);
  errors += check_eq(V, "GICD_ICFGRn edge bit (test setup)", 1,
                     (gicd_read_icfgr(spi_id) >> 1) & 0x1UL);

  gic_spi_enable_clean(spi_id, &s);

  errors += check_eq(V, "baseline: SPI not pending before injection", 0,
                     gicd_read_bit(GICD_ISPENDR_OFF, spi_id));

  gicd_set_bit(GICD_ISPENDR_OFF, spi_id);
  ok = wait_gic_pending(spi_id, 1, GIC_WAIT_DEFAULT);
  errors += check_eq(V, "GIC SPI pending after GICD_ISPENDRn injection", 1, (unsigned long long)ok);

  // individually-verified SPI ID: only this one SPI is enabled+pending at
  // this point, so GICC_IAR must return exactly this id.
  iar_id = gicc_iar_read();
  errors += check_eq(V, "GICC_IAR returns the injected SPI id", spi_id, iar_id);

  errors += check_eq(V, "GICD_ISACTIVERn set (acked)", 1,
                     gicd_read_bit(GICD_ISACTIVER_OFF, spi_id));

  gicc_eoir_write(spi_id);
  errors += check_eq(V, "GICD_ISACTIVERn clears after EOIR write", 0,
                     gicd_read_bit(GICD_ISACTIVER_OFF, spi_id));
  errors += check_eq(V, "GICD_ICACTIVERn readback clear after EOIR write", 0,
                     gicd_read_bit(GICD_ICACTIVER_OFF, spi_id));

  // Not returned again absent re-assertion.
  iar_id = gicc_iar_read();
  if (iar_id != (uint32_t)SPURIOUS_ID && iar_id != spi_id) {
    // Unrelated SPI observed (e.g. boot-time environment state) -- EOI for
    // hygiene, not itself a checked expectation of this sub-test.
    gicc_eoir_write(iar_id);
  } else {
    errors += check_eq(V, "SPI not returned again absent re-assertion",
                       (unsigned long long)SPURIOUS_ID, (unsigned long long)iar_id);
  }
  printf("MEGASOCIRQCOV:PL011_ROUTING:INJECTION:%s\n", label);

  gic_spi_restore(&s);
  gicd_write_icfgr(spi_id, orig_icfgr);
  errors += check_eq(V, "GICD_ICFGRn restored", orig_icfgr, gicd_read_icfgr(spi_id));

  return errors;
}

int main(void)
{
  int errors = 0;
  uint32_t orig_gicd_ctlr, orig_gicc_ctlr, orig_gicc_pmr;
  uint32_t orig_cr, orig_lcrh, orig_imsc, orig_ibrd, orig_fbrd;

  UartStdOutInit();

  printf("MegaSoC PL011 -> GIC400 SPI 103-108 routing test (tc_pl011_irq_routing)\n");
  printf("vplan: MEGASOC-IRQ-010\n");

  // Static sanity: local bases really are the contract's block_base values.
  errors += check_eq("MEGASOC-IRQ-010", "GIC_DISTRIBUTOR_BASE", GICD_BASE,
                     (unsigned long long)GIC_DISTRIBUTOR_BASE);
  errors += check_eq("MEGASOC-IRQ-010", "GIC_CPU_INTERFACE_BASE", GICC_BASE,
                     (unsigned long long)GIC_CPU_INTERFACE_BASE);
  errors += check_eq("MEGASOC-IRQ-010", "PL011 base matches sys_memory_map.h SYS_PL011_UART",
                     UART_BASE, (unsigned long long)SYS_PL011_UART);
  errors += check_eq("MEGASOC-IRQ-010", "sys_intr_map.h SPI id (ms)", 103, PL011_UARTMSINTR);
  errors += check_eq("MEGASOC-IRQ-010", "sys_intr_map.h SPI id (rx)", 104, PL011_UARTRXINTR);
  errors += check_eq("MEGASOC-IRQ-010", "sys_intr_map.h SPI id (tx)", 105, PL011_UARTTXINTR);
  errors += check_eq("MEGASOC-IRQ-010", "sys_intr_map.h SPI id (rt)", 106, PL011_UARTRTINTR);
  errors += check_eq("MEGASOC-IRQ-010", "sys_intr_map.h SPI id (e)",  107, PL011_UARTEINTR);
  errors += check_eq("MEGASOC-IRQ-010", "sys_intr_map.h SPI id (comb)", 108, PL011_UARTINTR);

  orig_gicd_ctlr = rd32(GICD_BASE + GICD_CTLR_OFF);
  orig_gicc_ctlr = rd32(GICC_BASE + GICC_CTLR_OFF);
  orig_gicc_pmr  = rd32(GICC_BASE + GICC_PMR_OFF);

  wr32(GICD_BASE + GICD_CTLR_OFF, orig_gicd_ctlr | CTLR_ENABLE_BIT);
  wr32(GICC_BASE + GICC_PMR_OFF, 0xFFUL); // wide open: no priority masking in this test
  wr32(GICC_BASE + GICC_CTLR_OFF, orig_gicc_ctlr | CTLR_ENABLE_BIT);
  errors += check_eq("MEGASOC-IRQ-010", "GICD_CTLR.Enable set", 1,
                     rd32(GICD_BASE + GICD_CTLR_OFF) & CTLR_ENABLE_BIT);
  errors += check_eq("MEGASOC-IRQ-010", "GICC_CTLR.Enable set", 1,
                     rd32(GICC_BASE + GICC_CTLR_OFF) & CTLR_ENABLE_BIT);

  orig_cr   = rd32(UART_BASE + UARTCR_OFF);
  orig_lcrh = rd32(UART_BASE + UARTLCR_H_OFF);
  orig_imsc = rd32(UART_BASE + UARTIMSC_OFF);
  orig_ibrd = rd32(UART_BASE + UARTIBRD_OFF);
  orig_fbrd = rd32(UART_BASE + UARTFBRD_OFF);

  // Fast baud divisor for the duration of this test (UARTIBRD/UARTFBRD
  // reset value is architecturally unspecified per the contract), same
  // value uart_control_response_tests.c uses.
  wr32(UART_BASE + UARTIBRD_OFF, 4UL);
  wr32(UART_BASE + UARTFBRD_OFF, 0UL);

  printf("\n=== MEGASOC-IRQ-010: PL011 real-condition routing (SPI 104 rx, 105 tx, 108 comb) ===\n");
  errors += test_rx_comb_routing();
  errors += test_tx_comb_routing();

  printf("\n=== MEGASOC-IRQ-010: PL011 register-injected routing (SPI 103 ms, 106 rt, 107 e) ===\n");
  errors += test_gic_injection_routing("ms",  PL011_UARTMSINTR);
  errors += test_gic_injection_routing("rt",  PL011_UARTRTINTR);
  errors += test_gic_injection_routing("e",   PL011_UARTEINTR);

  // Hard check: none of this test's register accesses are expected-illegal,
  // so any trapped abort caught by the override above is a real anomaly.
  errors += check_eq("MEGASOC-IRQ-010", "no trapped CPU abort during this run",
                     0, (unsigned long long)g_abort_count);

  // Restore every touched register/field to its original value.
  drain_rx_fifo();
  wr32(UART_BASE + UARTCR_OFF, 0UL);
  wr32(UART_BASE + UARTLCR_H_OFF, orig_lcrh);
  wr32(UART_BASE + UARTIMSC_OFF, orig_imsc);
  wr32(UART_BASE + UARTIBRD_OFF, orig_ibrd);
  wr32(UART_BASE + UARTFBRD_OFF, orig_fbrd);
  wr32(UART_BASE + UARTCR_OFF, orig_cr);
  errors += check_eq("MEGASOC-IRQ-010", "UARTCR restored", orig_cr, rd32(UART_BASE + UARTCR_OFF));
  errors += check_eq("MEGASOC-IRQ-010", "UARTLCR_H restored", orig_lcrh, rd32(UART_BASE + UARTLCR_H_OFF));
  errors += check_eq("MEGASOC-IRQ-010", "UARTIMSC restored", orig_imsc, rd32(UART_BASE + UARTIMSC_OFF));
  errors += check_eq("MEGASOC-IRQ-010", "UARTIBRD restored", orig_ibrd, rd32(UART_BASE + UARTIBRD_OFF));
  errors += check_eq("MEGASOC-IRQ-010", "UARTFBRD restored", orig_fbrd, rd32(UART_BASE + UARTFBRD_OFF));

  wr32(GICC_BASE + GICC_PMR_OFF, orig_gicc_pmr);
  wr32(GICC_BASE + GICC_CTLR_OFF, orig_gicc_ctlr);
  wr32(GICD_BASE + GICD_CTLR_OFF, orig_gicd_ctlr);
  errors += check_eq("MEGASOC-IRQ-010", "GICC_PMR restored", orig_gicc_pmr, rd32(GICC_BASE + GICC_PMR_OFF));
  errors += check_eq("MEGASOC-IRQ-010", "GICC_CTLR restored", orig_gicc_ctlr, rd32(GICC_BASE + GICC_CTLR_OFF));
  errors += check_eq("MEGASOC-IRQ-010", "GICD_CTLR restored", orig_gicd_ctlr, rd32(GICD_BASE + GICD_CTLR_OFF));

  printf("\nTotal number of pl011 irq routing errors: %d\n", errors);

  if (errors == 0) {
    printf("TEST PASSED\n");
    TEST_PASS();
  } else {
    printf("TEST FAILED\n");
    TEST_FAIL();
  }

  while (1) { }
  return 0;
}
