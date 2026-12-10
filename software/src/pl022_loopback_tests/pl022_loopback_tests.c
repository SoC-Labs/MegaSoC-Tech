//==============================================================================
// pl022_loopback_tests.c — MegaSoC PL022 SSP register-level loopback
//                          data path integration test (tc_pl022_loopback)
//
// Written by test-agent from verif/spec/megasoc_spec.md §5.5 (PL022 SPI
// register-level programmer's model) and verif/spec/megasoc_interface_contract
// .yaml (pl022_programmers_model.control_response_properties.loopback_data_path).
// Black-box SoC integration checks only: register-visible cause/effect at
// the PL022 programmer's-model boundary. PL022 is Arm pre-verified vendor IP
// (megasoc_ip_blackboxes.yaml PL022 out_of_scope) — no SPI-internal shift-
// register, FIFO storage, or state-machine implementation is checked; every
// check below compares software-visible register readback only.
//
// This is a POLLING-based register test: no IRQ vector table, no PSTATE.I
// unmask, no external pads (SPI_SSn/SCLK/MOSI/MISO) required.
// SSPCR1.LBM=1 (internal TX→RX loopback) with SSE=1 is the primary stimulus
// vehicle — register-only, analogous to UARTCR.LBE=1 for PL011 (MEGASOC-CONN-
// 015) and GICD_ISPENDRn for the GIC pilot (MEGASOC-IRQ-021).
//
// Targeted vplan item (verif/vplan/megasoc_vplan.yaml):
//
//   MEGASOC-CONN-018  pl022_loopback_data_path
//     With SSPCR1.LBM=1 and SSE=1, an SSPDR write (TX FIFO push) must
//     produce identical data at a subsequent SSPDR read (RX FIFO pop) after
//     SSPSR.RNE=1. Data written must be identical to data read back.
//     Verified for:
//       single_word_readback  : one SSPDR write → one SSPDR read after
//                               SSPSR.RNE=1 and SSPSR.BSY=0; data identical.
//       multi_word_8_readback : 8 SSPDR writes (fills TX FIFO to depth) →
//                               8 SSPDR reads in order; all data identical;
//                               SSPSR.TFE=1 and SSPSR.BSY=0 observed before
//                               drain. No external pads required.
//
// Coverage markers (cg_pl022_control.cp_loopback), printed only after the
// sub-test's checks all pass:
//   PL022COV:LOOPBACK:SINGLE_WORD_READBACK
//   PL022COV:LOOPBACK:MULTI_WORD_8_READBACK
//
// Self-checking: every check compares against a spec-derived expectation
// and prints the vplan id in the failure message, e.g.
//   [MEGASOC-CONN-018] single-word readback: expected 0xa5 got 0x0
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

// -- Spec-derived PL022 base (megasoc_spec.md §5.5 / sys_memory_map.h
//    SYS_SPI_BASE = PERIPHERAL_BASE + 0x9000 = 0x4000_9000) -----------------
#define SPI_BASE  0x40009000UL

// -- PL022 register offsets (spec §5.5 register table) -----------------------
#define SSPCR0_OFF    0x000UL  // Control register 0
#define SSPCR1_OFF    0x004UL  // Control register 1
#define SSPDR_OFF     0x008UL  // Data register (TX push / RX pop)
#define SSPSR_OFF     0x00CUL  // Status register (RO), reset=0x03
#define SSPCPSR_OFF   0x010UL  // Clock prescale register

// -- SSPCR1 bits (spec §5.5: SOD[3], MS[2], SSE[1], LBM[0]) -----------------
#define SSPCR1_LBM  (1UL << 0)   // loopback mode: TX serial out → RX serial in
#define SSPCR1_SSE  (1UL << 1)   // SSP enable
#define SSPCR1_MS   (1UL << 2)   // master/slave select (0=master); must write while SSE=0

// -- SSPSR bits (spec §5.5: reset=0x03, i.e. TFE=1,TNF=1) -------------------
#define SSPSR_TFE   (1UL << 0)   // TX FIFO empty  (reset=1)
#define SSPSR_TNF   (1UL << 1)   // TX FIFO not full (reset=1)
#define SSPSR_RNE   (1UL << 2)   // RX FIFO not empty
#define SSPSR_RFF   (1UL << 3)   // RX FIFO full
#define SSPSR_BSY   (1UL << 4)   // SSP busy (frame in progress)

// -- SSPCR0 value for 8-bit Motorola-SPI, SCR=0 (max bit-rate) --------------
// DSS[3:0]=0b0111 (8-bit; spec: 0b0011=4-bit…0b1111=16-bit; 0b0000 reserved)
// FRF[5:4]=0b00 (Motorola SPI frame format)
// SPO[6]=0, SPH[7]=0 (CPOL=0, CPHA=0)
// SCR[15:8]=0  → bit-rate = SSPCLK / CPSDVSR / (1+0) = SSPCLK / CPSDVSR
#define SSPCR0_8BIT_MOTOROLA  0x0007UL

// -- SSPCPSR: CPSDVSR=2 (minimum legal even value; spec: even 2–254) ---------
#define SSPCPSR_DIV2   0x02UL

// -- PL022 TX and RX FIFO depth (spec §5.5 / §2.2) --------------------------
#define SPI_FIFO_DEPTH  8U

// -- Data mask for 8-bit DSS (DSS=0b0111 → 8-bit → 0xFF) --------------------
#define SPI_DATA_MASK   0xFFUL

// -- Bounded polling limits (simulation; generous for safety) ----------------
// For CPSDVSR=2/SCR=0 at 100 MHz SSPCLK: bit-rate=50 MHz; 8-bit frame=160 ns.
// WAIT_ITERS_SINGLE × ~10 APB-read cycles = several microseconds of sim-time.
#define WAIT_ITERS_SINGLE  50000UL   // wait for a single word to transit loopback
#define WAIT_ITERS_BURST  400000UL   // wait for an 8-word burst to transit

// -- rd32 / wr32 bare-metal I/O (load/store + DSB; no cache) ----------------
static inline uint32_t rd32(unsigned long a)
{ uint32_t v; __asm__ volatile ("ldr %w0, [%1]" : "=r"(v) : "r"(a) : "memory"); return v; }

static inline void wr32(unsigned long a, uint32_t v)
{ __asm__ volatile ("str %w0, [%1]" : : "r"(v), "r"(a) : "memory");
  __asm__ volatile ("dsb sy" ::: "memory"); }

// -- Helpers -----------------------------------------------------------------

// Print a mismatch and return 1; on match return 0 (optional verbose OK print).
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
// Returns 1 if the condition was observed, 0 on timeout (checked failure).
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

// Drain any pending RX FIFO content. Bounded by 2×FIFO_DEPTH — never an
// unconditional loop. SSPSR.RNE=1 means data present; pop SSPDR while true.
static void drain_rx_fifo(void)
{
  unsigned int guard;
  for (guard = 0; guard < (SPI_FIFO_DEPTH * 2U); guard++) {
    if (!(rd32(SPI_BASE + SSPSR_OFF) & SSPSR_RNE))
      break;
    (void)rd32(SPI_BASE + SSPDR_OFF);
  }
}

// -- Saved originals (module-level; teardown restores from these) ------------
static uint32_t orig_cr0, orig_cr1, orig_cpsr;

// Configure PL022 for loopback mode. Saves originals first.
// Order follows spec §5.5 property 1 (MEGASOC-CONN-017) constraints:
//   (a) MS must be written while SSE=0.
//   (b) DSS must be ≥0b0011 before SSE=1 (DSS=0b0000 reserved).
//   (c) SSPCPSR must be legal (even 2–254) before SSE=1.
static void setup_pl022_loopback(void)
{
  // 1. Save originals before touching anything.
  orig_cr0  = rd32(SPI_BASE + SSPCR0_OFF);
  orig_cr1  = rd32(SPI_BASE + SSPCR1_OFF);
  orig_cpsr = rd32(SPI_BASE + SSPCPSR_OFF);

  // 2. Disable SSP (SSE=0) so all configuration writes are safe.
  wr32(SPI_BASE + SSPCR1_OFF, 0UL);

  // 3. Drain any stale RX entries from a prior run or the reset state.
  drain_rx_fifo();

  // 4. Program data format (spec §5.5 A15(b): DSS must be ≥0b0011 before SSE=1).
  //    SSPCR0 = 0x0007: DSS=8-bit, FRF=Motorola, SPO=0, SPH=0, SCR=0.
  wr32(SPI_BASE + SSPCR0_OFF, SSPCR0_8BIT_MOTOROLA);

  // 5. Program clock prescale (spec: CPSDVSR must be even 2–254 before SSE=1).
  wr32(SPI_BASE + SSPCPSR_OFF, SSPCPSR_DIV2);

  // 6. Configure mode while SSE=0: LBM=1, MS=0 (master), SSE=0.
  //    This satisfies the spec requirement that MS be written before SSE=1.
  wr32(SPI_BASE + SSPCR1_OFF, SSPCR1_LBM);

  // 7. Enable: set SSE=1, keeping LBM=1 and MS=0.
  wr32(SPI_BASE + SSPCR1_OFF, SSPCR1_LBM | SSPCR1_SSE);
}

// Restore PL022 registers to their pre-test values.
static void teardown_pl022_loopback(void)
{
  // Drain any entries the test may have left in the RX FIFO.
  drain_rx_fifo();

  // Disable SSP before changing SSPCR0/SSPCPSR (config changes are safe only
  // when SSE=0, per spec §5.5 property 1).
  wr32(SPI_BASE + SSPCR1_OFF, 0UL);

  // Restore SSPCR0 and SSPCPSR first (may contain a DSS=0 reset value that is
  // only legal while SSE=0 — safe at this point).
  wr32(SPI_BASE + SSPCR0_OFF,  orig_cr0);
  wr32(SPI_BASE + SSPCPSR_OFF, orig_cpsr);

  // Restore SSPCR1 last; this may re-enable SSE=1 if it was set before the test.
  wr32(SPI_BASE + SSPCR1_OFF,  orig_cr1);
}

//==============================================================================
// Sub-test A: single_word_readback (MEGASOC-CONN-018 bin single_word_readback)
//
// Write one word to SSPDR. Wait for SSPSR.TFE=1 and SSPSR.BSY=0 (transfer
// done). Confirm SSPSR.RNE=1 (data arrived in RX FIFO). Pop from SSPDR and
// verify the returned value is identical to what was written. Confirm the
// RX FIFO is empty again after the single pop.
//==============================================================================
static int test_single_word_readback(void)
{
  int errors = 0;
  const char *V = "MEGASOC-CONN-018";
  const uint32_t TX_WORD = 0xA5UL;   // alternating-bit pattern; spec-neutral
  uint32_t rx_word;
  int ok;

  printf("[%s] single_word_readback: write 0x%x, read back after SSPSR.RNE=1\n",
         V, (unsigned)TX_WORD);

  // Precondition: RX FIFO is empty before we start.
  errors += check_eq(V, "single-word precondition: SSPSR.RNE=0 (RX empty before write)",
                     0ULL, (unsigned long long)(rd32(SPI_BASE + SSPSR_OFF) & SSPSR_RNE));

  // TX FIFO push.
  wr32(SPI_BASE + SSPDR_OFF, TX_WORD & SPI_DATA_MASK);

  // Wait for the frame to shift out completely: TFE=1 (TX FIFO empty) AND
  // BSY=0 (shift register idle). Combined mask avoids an ordering race where
  // TFE asserts before the last bit has shifted into the RX side.
  ok = wait_until(SPI_BASE + SSPSR_OFF,
                  (uint32_t)(SSPSR_BSY | SSPSR_TFE), (uint32_t)SSPSR_TFE,
                  WAIT_ITERS_SINGLE);
  errors += check_eq(V, "single-word: TX done (TFE=1 and BSY=0)", 1,
                     (unsigned long long)ok);

  // After TFE=1/BSY=0, data must have arrived in the RX FIFO (RNE=1).
  ok = wait_until(SPI_BASE + SSPSR_OFF, (uint32_t)SSPSR_RNE, (uint32_t)SSPSR_RNE,
                  WAIT_ITERS_SINGLE);
  errors += check_eq(V, "single-word: data arrived in RX FIFO (RNE=1)", 1,
                     (unsigned long long)ok);

  // RX FIFO pop: spec §5.5 — reads are valid only when RNE=1 (confirmed above).
  rx_word = rd32(SPI_BASE + SSPDR_OFF) & SPI_DATA_MASK;

  // Key spec-derived check (spec §5.5 property 2 / MEGASOC-CONN-018):
  // loopback data must be identical to what was written.
  errors += check_eq(V, "single-word readback: data matches TX write",
                     (unsigned long long)(TX_WORD & SPI_DATA_MASK),
                     (unsigned long long)rx_word);

  // Post-pop: exactly one entry was queued, so RX FIFO must now be empty.
  errors += check_eq(V, "single-word: RX FIFO empty after pop (RNE=0)",
                     0ULL, (unsigned long long)(rd32(SPI_BASE + SSPSR_OFF) & SSPSR_RNE));

  if (errors == 0) {
    printf("[%s] single_word_readback: PASS\n", V);
    printf("PL022COV:LOOPBACK:SINGLE_WORD_READBACK\n");
  } else
    printf("[%s] single_word_readback: FAIL (errors=%d)\n", V, errors);

  return errors;
}

//==============================================================================
// Sub-test B: multi_word_8_readback (MEGASOC-CONN-018 bin multi_word_8_readback)
//
// Write 8 distinct words to SSPDR (fills the TX FIFO to its architected depth
// of 8 entries). Wait for SSPSR.TFE=1 and SSPSR.BSY=0 (all 8 frames shifted
// out). Pop 8 words from SSPDR and verify each matches the corresponding TX
// word in order. Confirm RX FIFO is empty after the full drain.
//==============================================================================
static int test_multi_word_8_readback(void)
{
  int errors = 0;
  const char *V = "MEGASOC-CONN-018";
  // 8 distinct 8-bit patterns (incrementing nibble pairs; all distinct, all ≤0xFF).
  static const uint32_t TX_WORDS[SPI_FIFO_DEPTH] = {
    0x11UL, 0x22UL, 0x33UL, 0x44UL, 0x55UL, 0x66UL, 0x77UL, 0x88UL
  };
  uint32_t rx_word;
  int ok;
  unsigned int i;

  printf("[%s] multi_word_8_readback: burst 8 words to SSPDR, read all back in order\n", V);

  // Hygiene: drain any residual entries before the burst.
  drain_rx_fifo();

  // Precondition: RX FIFO empty before burst.
  errors += check_eq(V, "multi-word precondition: SSPSR.RNE=0 (RX empty before burst)",
                     0ULL, (unsigned long long)(rd32(SPI_BASE + SSPSR_OFF) & SSPSR_RNE));

  // Burst write: push all 8 words into the TX FIFO.
  // The SSP begins shifting immediately after the first push; by the time the
  // last word is pushed, earlier frames may already be in-flight.
  for (i = 0; i < SPI_FIFO_DEPTH; i++)
    wr32(SPI_BASE + SSPDR_OFF, TX_WORDS[i] & SPI_DATA_MASK);

  // Wait for all 8 frames to finish shifting: TFE=1 (TX FIFO empty) AND
  // BSY=0 (shift register idle, last bit has been received by RX side).
  ok = wait_until(SPI_BASE + SSPSR_OFF,
                  (uint32_t)(SSPSR_BSY | SSPSR_TFE), (uint32_t)SSPSR_TFE,
                  WAIT_ITERS_BURST);
  errors += check_eq(V, "multi-word: all 8 frames transmitted (TFE=1 and BSY=0)", 1,
                     (unsigned long long)ok);

  // Drain and verify each word in TX-order.
  for (i = 0; i < SPI_FIFO_DEPTH; i++) {
    // Wait for each entry individually (belt-and-suspenders; should all be
    // present after TFE=1/BSY=0, but an individual timeout provides a precise
    // per-entry failure message).
    ok = wait_until(SPI_BASE + SSPSR_OFF, (uint32_t)SSPSR_RNE, (uint32_t)SSPSR_RNE,
                    WAIT_ITERS_SINGLE);
    if (!ok) {
      printf("[%s] multi-word: word[%u] RX FIFO not-empty timeout: expected RNE=1 got 0\n",
             V, i);
      errors++;
      break;  // cannot pop safely without RNE=1 (spec: read when RNE=0 is undefined)
    }

    rx_word = rd32(SPI_BASE + SSPDR_OFF) & SPI_DATA_MASK;

    if (rx_word != (TX_WORDS[i] & SPI_DATA_MASK)) {
      printf("[%s] multi-word: word[%u] readback: expected 0x%llx got 0x%llx\n",
             V, i,
             (unsigned long long)(TX_WORDS[i] & SPI_DATA_MASK),
             (unsigned long long)rx_word);
      errors++;
    }
#ifdef TEST_VERBOSITY_HIGH
    else {
      printf("[%s] multi-word: word[%u] OK (0x%02x)\n", V, i, (unsigned)rx_word);
    }
#endif
  }

  // Post-drain: all 8 entries consumed, RX FIFO must now be empty.
  errors += check_eq(V, "multi-word: RX FIFO empty after all 8 pops (RNE=0)",
                     0ULL, (unsigned long long)(rd32(SPI_BASE + SSPSR_OFF) & SSPSR_RNE));

  if (errors == 0) {
    printf("[%s] multi_word_8_readback: PASS\n", V);
    printf("PL022COV:LOOPBACK:MULTI_WORD_8_READBACK\n");
  } else
    printf("[%s] multi_word_8_readback: FAIL (errors=%d)\n", V, errors);

  return errors;
}

//==============================================================================
// main
//==============================================================================
int main(void)
{
  int errors = 0;
  int ok;

  UartStdOutInit();

  printf("MegaSoC PL022 SSP loopback data path test (tc_pl022_loopback)\n");
  printf("vplan: MEGASOC-CONN-018\n");

  // Static sanity: literal SPI_BASE matches the SW memory map macro
  // SYS_SPI_BASE (sys_memory_map.h: PERIPHERAL_BASE + 0x9000 = 0x4000_9000).
  // This cross-checks the test's own base constant against the SW-map source
  // of truth used by all other MegaSoC software.
  errors += check_eq("MEGASOC-CONN-018",
                     "SPI_BASE matches sys_memory_map.h SYS_SPI_BASE",
                     SPI_BASE, (unsigned long long)SYS_SPI_BASE);

  // --- Configure PL022 for loopback mode (saves originals internally). ------
  setup_pl022_loopback();

  // Verify that both LBM and SSE are now set as we programmed them.
  errors += check_eq("MEGASOC-CONN-018", "setup: SSPCR1.LBM=1 and SSE=1",
                     (unsigned long long)(SSPCR1_LBM | SSPCR1_SSE),
                     (unsigned long long)(rd32(SPI_BASE + SSPCR1_OFF) &
                                          (SSPCR1_LBM | SSPCR1_SSE)));

  // Verify the SSP is idle (no frame in progress) after enabling with empty FIFO.
  ok = wait_until(SPI_BASE + SSPSR_OFF, (uint32_t)SSPSR_BSY, 0, WAIT_ITERS_SINGLE);
  errors += check_eq("MEGASOC-CONN-018", "setup: SSPSR.BSY=0 (idle after enable)", 1,
                     (unsigned long long)ok);

  // --- Sub-test A: single word loopback ---------------------- CONN-018 bin A
  errors += test_single_word_readback();

  // Hygiene drain between sub-tests.
  drain_rx_fifo();

  // --- Sub-test B: 8-word burst loopback --------------------- CONN-018 bin B
  errors += test_multi_word_8_readback();

  // --- Restore every touched register, then verify restoration. -------------
  teardown_pl022_loopback();

  errors += check_eq("MEGASOC-CONN-018", "SSPCR0 restored to original",
                     (unsigned long long)(orig_cr0  & 0xFFFFUL),
                     (unsigned long long)(rd32(SPI_BASE + SSPCR0_OFF) & 0xFFFFUL));
  errors += check_eq("MEGASOC-CONN-018", "SSPCR1 restored to original",
                     (unsigned long long)(orig_cr1  & 0xFFFFUL),
                     (unsigned long long)(rd32(SPI_BASE + SSPCR1_OFF) & 0xFFFFUL));
  errors += check_eq("MEGASOC-CONN-018", "SSPCPSR restored to original",
                     (unsigned long long)(orig_cpsr & 0xFFUL),
                     (unsigned long long)(rd32(SPI_BASE + SSPCPSR_OFF) & 0xFFUL));

  printf("Total number of pl022 loopback errors: %d\n", errors);

  if (errors == 0) {
    TEST_PASS();
  } else {
    TEST_FAIL();
  }

  return 0;
}
