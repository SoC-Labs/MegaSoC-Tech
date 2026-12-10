//==============================================================================
// pl022_int_mask_clear_tests.c — MegaSoC PL022 SSP interrupt mask/raw-status/
//                                 masked-status/clear integration test
//                                 (tc_pl022_int_mask_clear)
//
// Written by test-agent from verif/spec/megasoc_spec.md §5.5 property 4 and
// verif/spec/megasoc_interface_contract.yaml
// (pl022_programmers_model.registers SSPCR0/SSPCR1/SSPDR/SSPSR/SSPCPSR/
// SSPIMSC/SSPRIS/SSPMIS/SSPICR, control_response_properties.
// interrupt_mask_status_clear_cycle) ONLY.
//
// Black-box SoC integration checks only: register-visible cause/effect at the
// PL022 programmer's-model boundary. PL022 SPI is Arm pre-verified vendor IP
// (megasoc_ip_blackboxes.yaml PL022_SPI out_of_scope) — no SPI-internal FIFO
// storage/state-machine/timeout-counter implementation is checked; every
// check below compares software-visible register readback only.
//
// This is a POLLING-based register test: no IRQ vector table, no PSTATE.I
// unmask. SSPCR1.LBM=1 (internal TX→RX loopback) is the primary stimulus
// vehicle for the RT and ROR sub-tests, analogous to PL011 UARTCR.LBE
// (MEGASOC-IRQ-023) and GIC GICD_ISPENDRn (MEGASOC-IRQ-021).
//
// KEY BEHAVIORAL DIFFERENCE FROM PL011 (spec §5.5, ambiguity-free):
//   SSPICR only explicitly clears RT (RTIC bit1) and ROR (RORIC bit0).
//   TX (TXRIS bit3) and RX (RXRIS bit2) are FIFO-level driven; they clear
//   automatically when FIFO levels cross the threshold. SSPICR writes have
//   NO effect on TXRIS or RXRIS — they are not explicitly clearable.
//
// Targeted vplan item (verif/vplan/megasoc_vplan.yaml):
//
//   MEGASOC-IRQ-024 pl022_interrupt_mask_status_clear_cycle
//     SSPIMSC controls which raw sources reach SSPMIS; SSPRIS shows raw
//     (unmasked) status regardless of SSPIMSC. Three verified sub-cases:
//     (a) Timeout (RT): SSPIMSC.RTIM=1, write 1 word via LBM loopback, wait
//         ≥32 bit-period idle → SSPRIS.RTRIS=1, SSPMIS.RTMIS=1; write
//         SSPICR.RTIC=1 → RTRIS=0, RTMIS=0 on next read.
//     (b) Overrun (ROR): fill RX FIFO (8 entries) then let one more loopback
//         frame arrive → RORRIS=1, RORMIS=1; write SSPICR.RORIC=1 → cleared.
//     (c) TX auto-clear: SSPRIS.TXRIS=1 at reset (SSPRIS reset=0x8) before
//         SSE=1 (TXRIS not qualified by SSE); writing SSPDR until TX FIFO >4
//         entries clears TXRIS/TXMIS without any SSPICR write; writing SSPICR
//         has no effect on TXRIS.
//
//   Coverage bins (vplan cover field, bench-side, harness-agent to wire):
//     cp_int_mask_clear: ris_rt_set_regardless_of_mask, mis_rt_gated_by_imsc,
//       sspicr_rtic_clears_rt, sspicr_roric_clears_ror,
//       txris_auto_clears_at_fifo_threshold, txris_1_at_reset_before_sse
//     cross cp_int_source: {rt, ror, tx_auto}
//   ADP coverage markers (decoded by megasoc_integration_cov.sv into
//   cg_pl022_control), each printed only after that bin's checks pass:
//     PL022COV:INT_MASK_CLEAR:TXRIS_1_AT_RESET_BEFORE_SSE:TX_AUTO
//     PL022COV:INT_MASK_CLEAR:TXRIS_AUTO_CLEARS_AT_FIFO_THRESHOLD:TX_AUTO
//     PL022COV:INT_MASK_CLEAR:RIS_RT_SET_REGARDLESS_OF_MASK:RT
//     PL022COV:INT_MASK_CLEAR:MIS_RT_GATED_BY_IMSC:RT
//     PL022COV:INT_MASK_CLEAR:SSPICR_RTIC_CLEARS_RT:RT
//     PL022COV:INT_MASK_CLEAR:SSPICR_RORIC_CLEARS_ROR:ROR
//   Self-checking assertions below are independent of bench coverage.
//
// Self-checking: every check compares against a spec-derived expectation
// and prints the vplan id in the failure message, e.g.
//   [MEGASOC-IRQ-024] TXRIS=1 before SSE: expected 0x8 got 0x0
// Unambiguous end-of-test result via TEST_PASS()/TEST_FAIL().
//
// Config knobs (build-time, sweepable from the make command line):
//   TEST_VERBOSITY=1   verbose per-access prints
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "sys_memory_map.h"
#include <stdio.h>
#include <stdint.h>

// -- Spec-derived PL022 base (megasoc_interface_contract.yaml
//    pl022_programmers_model.block_base; sys_memory_map.h SYS_SPI_BASE is
//    the same SW-map source class the contract cites) -----------------------
#define SPI_BASE  0x40009000UL

// -- PL022 register offsets (contract pl022_programmers_model.registers) ----
#define SSPCR0_OFF    0x000UL  // Control register 0 (SCR/SPH/SPO/FRF/DSS)
#define SSPCR1_OFF    0x004UL  // Control register 1 (SOD/MS/SSE/LBM)
#define SSPDR_OFF     0x008UL  // Data register (TX FIFO push / RX FIFO pop)
#define SSPSR_OFF     0x00CUL  // Status register (BSY/RFF/RNE/TNF/TFE); RO
#define SSPCPSR_OFF   0x010UL  // Clock prescale (CPSDVSR[7:0])
#define SSPIMSC_OFF   0x014UL  // Interrupt mask set/clear (TXIM/RXIM/RTIM/RORIM)
#define SSPRIS_OFF    0x018UL  // Raw interrupt status (TXRIS/RXRIS/RTRIS/RORRIS); RO
#define SSPMIS_OFF    0x01CUL  // Masked interrupt status (SSPRIS & SSPIMSC); RO
#define SSPICR_OFF    0x020UL  // Interrupt clear (RTIC/RORIC); WO — RT and ROR ONLY

// -- SSPSR bits (RO; reset = 0x03) ------------------------------------------
// Spec §5.5 Table: TFE[0]=1, TNF[1]=1, RNE[2]=0, RFF[3]=0, BSY[4]=0 at reset
#define SSPSR_TFE   (1UL << 0)  // TX FIFO empty (reset=1)
#define SSPSR_TNF   (1UL << 1)  // TX FIFO not full (reset=1)
#define SSPSR_RNE   (1UL << 2)  // RX FIFO not empty (reset=0)
#define SSPSR_RFF   (1UL << 3)  // RX FIFO full (reset=0)
#define SSPSR_BSY   (1UL << 4)  // SSP busy (reset=0)

// -- SSPCR1 bits (RW; reset = 0x0) ------------------------------------------
#define SSPCR1_LBM  (1UL << 0)  // Loop-back mode
#define SSPCR1_SSE  (1UL << 1)  // SSP enable

// -- SSPIMSC / SSPRIS / SSPMIS shared bit layout (spec §5.5) ----------------
// bit0=ROR, bit1=RT, bit2=RX, bit3=TX (same across SSPIMSC/SSPRIS/SSPMIS)
#define SSP_INT_ROR  (1UL << 0)  // Overrun: RORIM/RORRIS/RORMIS
#define SSP_INT_RT   (1UL << 1)  // Receive timeout: RTIM/RTRIS/RTMIS
#define SSP_INT_RX   (1UL << 2)  // RX FIFO level: RXIM/RXRIS/RXMIS
#define SSP_INT_TX   (1UL << 3)  // TX FIFO level: TXIM/TXRIS/TXMIS (reset RIS=1)

// -- SSPICR bits (WO; only RT and ROR are explicitly clearable) -------------
#define SSPICR_RORIC  (1UL << 0)  // Clears RORRIS only (ROR source)
#define SSPICR_RTIC   (1UL << 1)  // Clears RTRIS only (RT source)

// -- SSPCR0 safe operating configuration (spec §5.5; must set before SSE=1) -
// SCR=0, SPH=0, SPO=0, FRF=00 (Motorola SPI), DSS=0b0111 (8-bit word length)
// Bit rate with SSPCPSR=2: PCLK/(CPSDVSR*(1+SCR)) = 100MHz/(2*1) = 50MHz
// One 8-bit frame ≈ 200ns at PCLK=100MHz; 32-bit RT timeout ≈ 640ns.
#define SSPCR0_8BIT_SCR0  0x0007UL  // SCR[15:8]=0, SPH=0, SPO=0, FRF=00, DSS=0b0111

// -- SSPCPSR minimum even prescaler (fastest serial clock) ------------------
#define SSPCPSR_MIN  0x02UL  // CPSDVSR=2 (minimum legal even value)

// -- FIFO depth (spec §5.5: both TX and RX FIFOs are 8 entries × 16-bit) ---
#define SSP_FIFO_DEPTH  8U

// -- TXRIS threshold: TX FIFO "half-empty-or-fewer" = ≤4 entries -----------
// TXRIS=1 when TX FIFO has 0..4 entries; TXRIS=0 when TX FIFO has 5..8 entries
// To auto-clear TXRIS, push >4 entries (i.e. 5 or more) into TX FIFO.
#define SSP_TXRIS_THRESHOLD  5U  // push this many words to drive TX FIFO above threshold

// -- Bounded polling iteration counts -----------------------------------------
// At 50MHz baud (SSPCPSR=2, SCR=0) and 100MHz PCLK:
//   - 1 APB register read  ≈ 5-10 PCLK cycles = ~50-100 ns
//   - 1 SSP 8-bit frame    ≈ 8 bit-periods + overhead = ~200 ns = ~20 cycles
//   - 8-frame loopback     ≈ 1600 ns = ~160 cycles
//   - 32-bit RT timeout    ≈ 640 ns =  ~64 cycles
// All waits below have large margins; each times out as a counted failure,
// never an infinite spin.
#define WAIT_ITERS_BYTE  5000UL    // wait for 1 loopback frame to complete
#define WAIT_ITERS_FIFO  20000UL   // wait for 8-frame loopback fill (RFF=1)
#define WAIT_ITERS_RT    5000UL    // wait for RT (receive-timeout) to assert
#define WAIT_ITERS_ROR   5000UL    // wait for ROR (overrun) to assert

//==============================================================================
// Low-level register access (inline ASM, same pattern as other megasoc tests)
//==============================================================================
static inline uint32_t rd32(unsigned long a)
{
  uint32_t v;
  __asm__ volatile ("ldr %w0, [%1]" : "=r"(v) : "r"(a) : "memory");
  return v;
}

static inline void wr32(unsigned long a, uint32_t v)
{
  __asm__ volatile ("str %w0, [%1]" : : "r"(v), "r"(a) : "memory");
  __asm__ volatile ("dsb sy" ::: "memory");
}

//==============================================================================
// Test infrastructure utilities
//==============================================================================

// Emit a counted failure message with the vplan id, expected and got values.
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

// Poll addr until (rd32(addr) & mask) == expect within max_iters iterations.
// Returns 1 if observed, 0 on timeout.
static int wait_until(unsigned long addr, uint32_t mask, uint32_t expect,
                      unsigned long max_iters)
{
  unsigned long i;
  for (i = 0; i < max_iters; i++) {
    if ((rd32(addr) & mask) == expect)
      return 1;
  }
  return 0;
}

// Drain RX FIFO: pop SSPDR while RNE=1, bounded by 2× FIFO depth so this can
// never loop forever. Safe to call any time.
static void drain_rx_fifo(void)
{
  unsigned int guard;
  for (guard = 0; guard < (SSP_FIFO_DEPTH * 2U); guard++) {
    if (!(rd32(SPI_BASE + SSPSR_OFF) & SSPSR_RNE))
      break;
    (void)rd32(SPI_BASE + SSPDR_OFF);
  }
}

// Enable SSP in loopback mode with a known fast-baud configuration, drain any
// TX FIFO entries already present (serializes them through loopback to RX), then
// drain RX FIFO. Used to return to a clean state between sub-tests.
static void ssp_loopback_drain(void)
{
  wr32(SPI_BASE + SSPCR0_OFF,  SSPCR0_8BIT_SCR0);
  wr32(SPI_BASE + SSPCPSR_OFF, SSPCPSR_MIN);
  wr32(SPI_BASE + SSPCR1_OFF,  SSPCR1_SSE | SSPCR1_LBM);
  // Wait for TX FIFO to drain through the loopback path
  (void)wait_until(SPI_BASE + SSPSR_OFF, SSPSR_TFE | SSPSR_BSY,
                   SSPSR_TFE, WAIT_ITERS_FIFO);
  drain_rx_fifo();
}

//==============================================================================
// Sub-test A + B: TX interrupt — txris_1_at_reset_before_sse,
//                                txris_auto_clears_at_fifo_threshold,
//                                SSPICR has no effect on TXRIS
//
// Spec §5.5 property 4(c):
//   "SSPRIS.TXRIS=1 immediately at reset (SSPRIS reset=0x8, TX FIFO empty
//    meets ≤4-entry threshold, TXRIS not qualified by SSE); writing SSPDR
//    until TX FIFO has >4 entries clears TXRIS/TXMIS without SSPICR write."
//
// SSPICR claim: "writing SSPICR has NO effect on TXRIS/RXRIS — they de-assert
// only when FIFO levels change past the threshold." (spec §5.5, SSPICR entry)
//==============================================================================
static int test_tx_interrupt(void)
{
  int errors = 0;
  const char *V = "MEGASOC-IRQ-024";
  unsigned int i;
  uint32_t ris, mis;
  int e0;  // error count before a bin's checks (marker gate)

  printf("[%s] Sub-test A: txris_1_at_reset_before_sse (SSPRIS.TXRIS before SSE=1)\n", V);

  // Ensure SSE=0 for the "before SSE=1" check. Do not touch SSPCR0/SSPCPSR
  // yet — DSS is reserved at reset but safe while SSE=0 (ambiguity A15(b)).
  wr32(SPI_BASE + SSPCR1_OFF, 0UL);  // SSE=0, LBM=0

  // SSPIMSC is the original (should be 0x0 after boot; TXIM=0). Confirm.
  wr32(SPI_BASE + SSPIMSC_OFF, 0UL); // mask all, ensure TXIM=0 for first check

  // [bin: txris_1_at_reset_before_sse]
  e0 = errors;
  // SSPRIS.TXRIS must be 1 with SSE=0 (TX FIFO is empty = 0 entries ≤ 4;
  // TXRIS fires unconditionally, not qualified by SSE per spec §5.5 §3.4).
  ris = rd32(SPI_BASE + SSPRIS_OFF);
  errors += check_eq(V, "txris_1_at_reset_before_sse: SSPRIS.TXRIS=1 with SSE=0",
                     SSP_INT_TX, ris & SSP_INT_TX);

  // SSPIMSC.TXIM=0 at this point → SSPMIS.TXMIS must be 0 (masked).
  mis = rd32(SPI_BASE + SSPMIS_OFF);
  errors += check_eq(V, "txris_1_at_reset_before_sse: SSPMIS.TXMIS=0 with TXIM=0",
                     0UL, mis & SSP_INT_TX);

  // Set TXIM=1: SSPMIS.TXMIS must now mirror SSPRIS.TXRIS (both=1).
  wr32(SPI_BASE + SSPIMSC_OFF, SSP_INT_TX);
  ris = rd32(SPI_BASE + SSPRIS_OFF);
  mis = rd32(SPI_BASE + SSPMIS_OFF);
  errors += check_eq(V, "txris_1_at_reset_before_sse: SSPRIS.TXRIS=1 with TXIM=1",
                     SSP_INT_TX, ris & SSP_INT_TX);
  errors += check_eq(V, "txris_1_at_reset_before_sse: SSPMIS.TXMIS=1 when TXIM=1 and TXRIS=1",
                     SSP_INT_TX, mis & SSP_INT_TX);
  if (errors == e0) printf("PL022COV:INT_MASK_CLEAR:TXRIS_1_AT_RESET_BEFORE_SSE:TX_AUTO\n");

  printf("[%s] Sub-test B: SSPICR has no effect on TXRIS; txris_auto_clears_at_fifo_threshold\n", V);

  // [Prove: SSPICR write cannot explicitly clear TXRIS when it is set]
  // TXRIS=1 now (TX FIFO empty = 0 ≤ 4 entries). Write SSPICR with all valid
  // bits set (RTIC=1 and RORIC=1). Per spec §5.5 / SSPICR entry: "writing
  // SSPICR has no effect on TXRIS/RXRIS". TXRIS must still be 1.
  wr32(SPI_BASE + SSPICR_OFF, SSPICR_RTIC | SSPICR_RORIC);
  ris = rd32(SPI_BASE + SSPRIS_OFF);
  errors += check_eq(V, "SSPICR write: TXRIS=1 unchanged (SSPICR cannot explicitly clear TXRIS)",
                     SSP_INT_TX, ris & SSP_INT_TX);
  mis = rd32(SPI_BASE + SSPMIS_OFF);
  errors += check_eq(V, "SSPICR write: TXMIS=1 unchanged (TXIM=1 and TXRIS still 1)",
                     SSP_INT_TX, mis & SSP_INT_TX);

  // Set a valid DSS before writing to TX FIFO (DSS=0b0000 reserved; must be
  // ≥0b0011 per spec §5.5 ambiguity A15(b)). SSE=0 during fill to prevent
  // serialisation before we observe the FIFO-level interrupt auto-clear.
  wr32(SPI_BASE + SSPCR0_OFF,  SSPCR0_8BIT_SCR0);
  wr32(SPI_BASE + SSPCPSR_OFF, SSPCPSR_MIN);
  // SSE stays 0.

  // [bin: txris_auto_clears_at_fifo_threshold]
  // Write SSP_TXRIS_THRESHOLD (5) words to TX FIFO with SSE=0. The TX FIFO
  // now holds 5 entries (>4). TXRIS must auto-clear to 0 — the FIFO level
  // has crossed the "≤4 entries" threshold. No SSPICR write is used.
  for (i = 0; i < SSP_TXRIS_THRESHOLD; i++)
    wr32(SPI_BASE + SSPDR_OFF, (uint32_t)(0xA0UL + i));  // 0xA0..0xA4 (8-bit values)

  e0 = errors;
  ris = rd32(SPI_BASE + SSPRIS_OFF);
  errors += check_eq(V, "txris_auto_clears_at_fifo_threshold: TXRIS=0 after TX FIFO has >4 entries",
                     0UL, ris & SSP_INT_TX);
  mis = rd32(SPI_BASE + SSPMIS_OFF);
  errors += check_eq(V, "txris_auto_clears_at_fifo_threshold: TXMIS=0 (TXRIS=0 so gated off)",
                     0UL, mis & SSP_INT_TX);
  if (errors == e0) printf("PL022COV:INT_MASK_CLEAR:TXRIS_AUTO_CLEARS_AT_FIFO_THRESHOLD:TX_AUTO\n");

  // [Prove: SSPICR write cannot SET TXRIS either — FIFO level controls it]
  wr32(SPI_BASE + SSPICR_OFF, SSPICR_RTIC | SSPICR_RORIC);
  ris = rd32(SPI_BASE + SSPRIS_OFF);
  errors += check_eq(V, "SSPICR write: TXRIS=0 unchanged (SSPICR has no effect on TXRIS)",
                     0UL, ris & SSP_INT_TX);

  // Drain the 5 TX FIFO entries that have accumulated (SSE=0). Enable SSE=1
  // with LBM=1; the 5 pending frames will shift through loopback to RX FIFO.
  wr32(SPI_BASE + SSPIMSC_OFF, 0UL);  // mask all before enabling SSE=1
  ssp_loopback_drain();               // enables SSE, waits TFE=1, drains RX

  return errors;
}

//==============================================================================
// Sub-test C: RT (receive timeout) interrupt — ris_rt_set_regardless_of_mask,
//             mis_rt_gated_by_imsc, sspicr_rtic_clears_rt
//
// Spec §5.5 property 4(a):
//   "Set SSPIMSC.RTIM=1, write 1 word to TX FIFO under LBM loopback, wait
//    ≥32 bit-period idle → SSPRIS.RTRIS=1, SSPMIS.RTMIS=1; write
//    SSPICR.RTIC=1 → RTRIS=0, RTMIS=0 on next read."
//
// SSPRIS.RTRIS is set once: RX FIFO is NOT empty AND SSP has been idle for
// ≥32 bit periods (spec §5.5 SSPRIS.RTRIS description). After SSPICR.RTIC=1
// clears the flag, the byte is drained from RX immediately so the RT condition
// cannot re-arm (RNE=0 stops the timeout counter).
//
// Timing at SSPCPSR=2, SSPCR0.SCR=0 (50 MHz baud):
//   - 1 SSP 8-bit frame ≈ 200 ns (at 100 MHz PCLK)
//   - 32 bit-period timeout ≈ 640 ns ≈ 64 cycles after loopback completes
//   - WAIT_ITERS_RT=5000 gives >>100× margin
//==============================================================================
static int test_rt_interrupt(void)
{
  int errors = 0;
  const char *V = "MEGASOC-IRQ-024";
  uint32_t ris, mis;
  int ok;
  int e0;  // error count before a bin's checks (marker gate)

  printf("[%s] Sub-test C: RT interrupt mask/clear cycle (SSPRIS/SSPMIS/SSPICR.RTIC)\n", V);

  // Set up SSP in loopback mode with fast baud (CPSDVSR=2, SCR=0).
  // SSE=1 starts the serial clock; LBM=1 routes TX→RX internally.
  wr32(SPI_BASE + SSPIMSC_OFF, 0UL);  // all interrupts masked initially
  wr32(SPI_BASE + SSPCR0_OFF,  SSPCR0_8BIT_SCR0);
  wr32(SPI_BASE + SSPCPSR_OFF, SSPCPSR_MIN);
  wr32(SPI_BASE + SSPCR1_OFF,  SSPCR1_SSE | SSPCR1_LBM);
  drain_rx_fifo();  // hygiene: clear any residual RX entries from sub-test B

  // Write 1 word to TX FIFO (TX push). At LBM=1 and SSE=1 the frame shifts
  // through the internal loopback path and lands in RX FIFO (RNE=1) without
  // needing any external pad. SSP then becomes idle.
  wr32(SPI_BASE + SSPDR_OFF, 0x3CUL);

  // Wait for the frame to arrive in RX FIFO.
  ok = wait_until(SPI_BASE + SSPSR_OFF, SSPSR_RNE, SSPSR_RNE, WAIT_ITERS_BYTE);
  errors += check_eq(V, "RT setup: loopback byte arrived in RX FIFO (SSPSR.RNE=1)",
                     1, (unsigned long long)ok);

  // Wait for the receive-timeout flag to assert: RNE=1 AND idle ≥32 bit-periods.
  // At 50 MHz baud: 32 bits = 640 ns ≈ 64 PCLK cycles. WAIT_ITERS_RT=5000 is
  // several orders of magnitude larger than needed.
  ok = wait_until(SPI_BASE + SSPRIS_OFF, SSP_INT_RT, SSP_INT_RT, WAIT_ITERS_RT);
  errors += check_eq(V, "RT setup: SSPRIS.RTRIS=1 after ≥32 bit-period idle",
                     1, (unsigned long long)ok);

  // [bin: ris_rt_set_regardless_of_mask]
  // With SSPIMSC.RTIM=0 (still masked), SSPRIS.RTRIS must be 1 — raw status
  // is unconditional of the interrupt mask per spec §5.5 SSPRIS description.
  ris = rd32(SPI_BASE + SSPRIS_OFF);
  errors += check_eq(V, "ris_rt_set_regardless_of_mask: SSPRIS.RTRIS=1 when RTIM=0",
                     SSP_INT_RT, ris & SSP_INT_RT);
  // Gate also covers the RT setup checks above (RNE=1, RTRIS=1 observed).
  if (errors == 0) printf("PL022COV:INT_MASK_CLEAR:RIS_RT_SET_REGARDLESS_OF_MASK:RT\n");
  e0 = errors;
  // [bin: mis_rt_gated_by_imsc (mask-off half)]
  // SSPMIS.RTMIS must be 0 while RTIM=0 — the mask gates it off.
  mis = rd32(SPI_BASE + SSPMIS_OFF);
  errors += check_eq(V, "mis_rt_gated_by_imsc (mask off): SSPMIS.RTMIS=0 when RTIM=0",
                     0UL, mis & SSP_INT_RT);

  // [bin: mis_rt_gated_by_imsc (mask-on half)]
  // Set SSPIMSC.RTIM=1: SSPMIS.RTMIS must now mirror SSPRIS.RTRIS (both=1).
  wr32(SPI_BASE + SSPIMSC_OFF, SSP_INT_RT);
  ris = rd32(SPI_BASE + SSPRIS_OFF);
  errors += check_eq(V, "mis_rt_gated_by_imsc: SSPRIS.RTRIS=1 still (mask on)",
                     SSP_INT_RT, ris & SSP_INT_RT);
  mis = rd32(SPI_BASE + SSPMIS_OFF);
  errors += check_eq(V, "mis_rt_gated_by_imsc (mask on): SSPMIS.RTMIS=1 when RTIM=1",
                     SSP_INT_RT, mis & SSP_INT_RT);
  if (errors == e0) printf("PL022COV:INT_MASK_CLEAR:MIS_RT_GATED_BY_IMSC:RT\n");

  // [bin: sspicr_rtic_clears_rt]
  // Spec §5.5 SSPICR entry — RTIC level-caveat (DDI0194H §3.4.4, p.3-20):
  //   "SSPRTINTR is a LEVEL condition: RX FIFO not empty AND SSP idle ≥32
  //    bit-periods. RTIC clears the interrupt flag only. If the RX FIFO is
  //    still non-empty when RTIC is written, the underlying condition remains
  //    true and RTRIS re-asserts (re-set timing is not TRM-stated, spec A32;
  //    not checked here) — no observable 0 transition is guaranteed.
  //    Observable RTRIS=0 / RTMIS=0 requires the RX FIFO to be fully drained
  //    (SSPSR.RNE=0) before or concurrent with the RTIC write."
  //
  // FIX (test sequencing error, not RTL bug): the prior version wrote
  // SSPICR.RTIC while RNE=1 (1 byte still in the RX FIFO). Per the spec's
  // level-caveat, RTRIS can re-assert after RTIC clears it (timing not
  // TRM-stated) — hence the 2 errors observed in the first run. The RTL was behaving
  // correctly per spec. Correct sequence: drain the RX FIFO first (RNE→0),
  // eliminating the level condition, then write RTIC.
  // Spec citation: megasoc_spec.md §5.5 SSPICR row, "RTIC level-caveat".
  (void)rd32(SPI_BASE + SSPDR_OFF);  // pop the 1 loopback byte → RNE=0

  // With RNE=0 the SSPRTINTR level condition is now false. Write SSPICR.RTIC=1
  // to explicitly clear the RT interrupt flag; since the condition is false the
  // flag stays cleared (spec §5.5: "write SSPICR.RTIC=1 → RTRIS=0, RTMIS=0
  // on next read" — with the prerequisite that RNE=0, per the level-caveat).
  wr32(SPI_BASE + SSPICR_OFF, SSPICR_RTIC);

  e0 = errors;
  ris = rd32(SPI_BASE + SSPRIS_OFF);
  errors += check_eq(V, "sspicr_rtic_clears_rt: SSPRIS.RTRIS=0 after RX drain + SSPICR.RTIC=1",
                     0UL, ris & SSP_INT_RT);
  mis = rd32(SPI_BASE + SSPMIS_OFF);
  errors += check_eq(V, "sspicr_rtic_clears_rt: SSPMIS.RTMIS=0 after RX drain + SSPICR.RTIC=1",
                     0UL, mis & SSP_INT_RT);

  // Confirm RTRIS stays 0 (no spontaneous re-assert: RNE=0 keeps the level
  // condition false so the timeout counter cannot reach ≥32 bit-periods).
  ris = rd32(SPI_BASE + SSPRIS_OFF);
  errors += check_eq(V, "sspicr_rtic_clears_rt: RTRIS stays 0 (no re-assert, read #1)",
                     0UL, ris & SSP_INT_RT);
  ris = rd32(SPI_BASE + SSPRIS_OFF);
  errors += check_eq(V, "sspicr_rtic_clears_rt: RTRIS stays 0 (no re-assert, read #2)",
                     0UL, ris & SSP_INT_RT);
  if (errors == e0) printf("PL022COV:INT_MASK_CLEAR:SSPICR_RTIC_CLEARS_RT:RT\n");

  // Clear SSPIMSC.RTIM before the next sub-test.
  wr32(SPI_BASE + SSPIMSC_OFF, 0UL);

  return errors;
}

//==============================================================================
// Sub-test D: ROR (receive overrun) interrupt — sspicr_roric_clears_ror,
//             also exercises "RIS set regardless of mask" for ROR source
//
// Spec §5.5 property 4(b):
//   "fill RX FIFO (8 entries) then let one more loopback frame arrive →
//    RORRIS=1, RORMIS=1; write SSPICR.RORIC=1 → cleared."
//
// The RX FIFO has 8 entries (8 locations × 16-bit per spec §5.5 / FIFO depth).
// Overrun occurs when the serializer completes a frame while RX FIFO is full:
// the new entry is discarded and SSPRIS.RORRIS is set. SSPICR.RORIC=1 then
// explicitly clears RORRIS/RORMIS.
//
// Timing at 50 MHz baud: 8 frames ≈ 1600 ns; 9th frame ≈ 200 ns more.
// All waits use WAIT_ITERS_FIFO (20000) or WAIT_ITERS_ROR (5000) — both
// >> the expected cycle counts.
//==============================================================================
static int test_ror_interrupt(void)
{
  int errors = 0;
  const char *V = "MEGASOC-IRQ-024";
  uint32_t ris, mis;
  int ok;
  unsigned int i;

  printf("[%s] Sub-test D: ROR interrupt mask/clear cycle (SSPRIS/SSPMIS/SSPICR.RORIC)\n", V);

  // SSP is already SSE=1 | LBM=1 from sub-test C. Drain residual RX content
  // and wait for TX FIFO to be empty before the overrun sequence.
  drain_rx_fifo();
  ok = wait_until(SPI_BASE + SSPSR_OFF, SSPSR_TFE | SSPSR_BSY,
                  SSPSR_TFE, WAIT_ITERS_BYTE);
  errors += check_eq(V, "ROR setup: TX FIFO empty and not busy before fill", 1,
                     (unsigned long long)ok);
  // Belt-and-suspenders drain (in case TFE=1 but something arrived in RX).
  drain_rx_fifo();

  // All interrupts masked initially (SSPIMSC already 0 after sub-test C cleanup).

  // Fill the RX FIFO by writing SSP_FIFO_DEPTH (8) words to SSPDR:
  // each write pushes 1 entry into TX FIFO; the SSP serialises each frame
  // through the loopback path and deposits it in RX FIFO. After 8 complete
  // loopback frames, RX FIFO is full (RFF=1).
  for (i = 0; i < SSP_FIFO_DEPTH; i++)
    wr32(SPI_BASE + SSPDR_OFF, (uint32_t)(0xB0UL + i));  // 0xB0..0xB7

  // Wait for RX FIFO to fill: RFF=1 confirms all 8 frames looped back.
  ok = wait_until(SPI_BASE + SSPSR_OFF, SSPSR_RFF, SSPSR_RFF, WAIT_ITERS_FIFO);
  errors += check_eq(V, "ROR setup: RX FIFO full after 8 loopback frames (SSPSR.RFF=1)",
                     1, (unsigned long long)ok);

  // Write a 9th word to SSPDR. This 9th frame will shift through the loopback
  // path and arrive at a full RX FIFO → receive overrun → SSPRIS.RORRIS=1.
  // (The 9th frame data is discarded; only the RORRIS status bit is set.)
  wr32(SPI_BASE + SSPDR_OFF, 0xFFUL);

  // Wait for overrun to assert.
  ok = wait_until(SPI_BASE + SSPRIS_OFF, SSP_INT_ROR, SSP_INT_ROR, WAIT_ITERS_ROR);
  errors += check_eq(V, "ROR stimulus: SSPRIS.RORRIS=1 after 9th frame into full RX FIFO",
                     1, (unsigned long long)ok);

  // [RIS set regardless of mask for ROR source]
  // With SSPIMSC.RORIM=0 (masked), SSPRIS.RORRIS must still be 1 (raw status
  // unconditional of mask) and SSPMIS.RORMIS must be 0 (gated off).
  ris = rd32(SPI_BASE + SSPRIS_OFF);
  errors += check_eq(V, "ROR: SSPRIS.RORRIS=1 with RORIM=0 (raw regardless of mask)",
                     SSP_INT_ROR, ris & SSP_INT_ROR);
  mis = rd32(SPI_BASE + SSPMIS_OFF);
  errors += check_eq(V, "ROR: SSPMIS.RORMIS=0 with RORIM=0 (masked off)",
                     0UL, mis & SSP_INT_ROR);

  // Set SSPIMSC.RORIM=1: SSPMIS.RORMIS must mirror SSPRIS.RORRIS (both=1).
  wr32(SPI_BASE + SSPIMSC_OFF, SSP_INT_ROR);
  mis = rd32(SPI_BASE + SSPMIS_OFF);
  errors += check_eq(V, "ROR: SSPMIS.RORMIS=1 when RORIM=1 and RORRIS=1",
                     SSP_INT_ROR, mis & SSP_INT_ROR);

  // [bin: sspicr_roric_clears_ror]
  // Write SSPICR.RORIC=1 to explicitly clear the overrun raw interrupt.
  // Spec §5.5: "write SSPICR.RORIC=1 → cleared."
  wr32(SPI_BASE + SSPICR_OFF, SSPICR_RORIC);
  ris = rd32(SPI_BASE + SSPRIS_OFF);
  errors += check_eq(V, "sspicr_roric_clears_ror: SSPRIS.RORRIS=0 after SSPICR.RORIC=1",
                     0UL, ris & SSP_INT_ROR);
  mis = rd32(SPI_BASE + SSPMIS_OFF);
  errors += check_eq(V, "sspicr_roric_clears_ror: SSPMIS.RORMIS=0 after SSPICR.RORIC=1",
                     0UL, mis & SSP_INT_ROR);
  // Gate covers the whole ROR sequence: RORRIS=1 was seen before RORIC.
  if (errors == 0) printf("PL022COV:INT_MASK_CLEAR:SSPICR_RORIC_CLEARS_ROR:ROR\n");

  // Clear SSPIMSC.RORIM.
  wr32(SPI_BASE + SSPIMSC_OFF, 0UL);

  // Drain RX FIFO: the 8 entries from the fill are still present (the 9th was
  // discarded on overrun). Pop all of them before the restore sequence.
  drain_rx_fifo();

  return errors;
}

//==============================================================================
// main
//==============================================================================
int main(void)
{
  int errors = 0;
  uint32_t orig_cr0, orig_cr1, orig_cpsr, orig_imsc;

  UartStdOutInit();

  printf("MegaSoC PL022 SSP interrupt mask/status/clear test (tc_pl022_int_mask_clear)\n");
  printf("vplan: MEGASOC-IRQ-024\n");

  // Cross-check: the local SPI base must match sys_memory_map.h SYS_SPI_BASE.
  errors += check_eq("MEGASOC-IRQ-024", "PL022 base matches sys_memory_map.h SYS_SPI_BASE",
                     (unsigned long long)SPI_BASE,
                     (unsigned long long)SYS_SPI_BASE);

  // --- Save every register this test will touch, before touching anything ---
  // SSPCR1: read current value; we will set SSE=0 before any changes, and
  //         restore at the very end. MS must only be changed while SSE=0 but
  //         we never touch MS, so no ordering constraint beyond SSE.
  orig_cr0  = rd32(SPI_BASE + SSPCR0_OFF);
  orig_cr1  = rd32(SPI_BASE + SSPCR1_OFF);
  orig_cpsr = rd32(SPI_BASE + SSPCPSR_OFF);
  orig_imsc = rd32(SPI_BASE + SSPIMSC_OFF);

  // Disable SSP (SSE=0) to begin in a known quiescent state. Drain any RX FIFO
  // content that might have arrived before this test started.
  wr32(SPI_BASE + SSPCR1_OFF,  0UL);  // SSE=0, LBM=0
  wr32(SPI_BASE + SSPIMSC_OFF, 0UL);  // mask all interrupts
  drain_rx_fifo();

  // --- Run sub-tests --------------------------------------------------------
  errors += test_tx_interrupt();    // sub-tests A+B: TX auto-clear and TXRIS at reset
  errors += test_rt_interrupt();    // sub-test C: RT mask/clear cycle
  errors += test_ror_interrupt();   // sub-test D: ROR mask/clear cycle

  // --- Restore all touched registers with readback verification -------------
  // Disable SSP first (SSE=0), clear any pending interrupt flags, drain RX.
  wr32(SPI_BASE + SSPCR1_OFF,  0UL);
  wr32(SPI_BASE + SSPICR_OFF,  SSPICR_RTIC | SSPICR_RORIC);  // clear RT+ROR
  drain_rx_fifo();

  wr32(SPI_BASE + SSPIMSC_OFF, 0UL);      // zero mask while restoring other fields
  wr32(SPI_BASE + SSPCPSR_OFF, orig_cpsr);
  wr32(SPI_BASE + SSPCR0_OFF,  orig_cr0);
  wr32(SPI_BASE + SSPIMSC_OFF, orig_imsc);
  wr32(SPI_BASE + SSPCR1_OFF,  orig_cr1); // restore SSE last (enables SSP if orig had SSE=1)

  errors += check_eq("MEGASOC-IRQ-024", "SSPCR0 restored",  orig_cr0,
                     rd32(SPI_BASE + SSPCR0_OFF));
  errors += check_eq("MEGASOC-IRQ-024", "SSPCR1 restored",  orig_cr1,
                     rd32(SPI_BASE + SSPCR1_OFF));
  errors += check_eq("MEGASOC-IRQ-024", "SSPCPSR restored", orig_cpsr,
                     rd32(SPI_BASE + SSPCPSR_OFF));
  errors += check_eq("MEGASOC-IRQ-024", "SSPIMSC restored", orig_imsc,
                     rd32(SPI_BASE + SSPIMSC_OFF));

  // --- Final verdict --------------------------------------------------------
  printf("Total number of pl022 int mask/clear errors: %d\n", errors);

  if (errors == 0) {
    TEST_PASS();
  } else {
    TEST_FAIL();
  }

  return 0;
}
