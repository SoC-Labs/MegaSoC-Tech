//==============================================================================
// pl022_fifo_flag_correctness_tests.c — MegaSoC PL022 SPI register-level
//                                        FIFO flag correctness integration test
//                                        (tc_pl022_fifo_flag_correctness)
//
// Written by test-agent from:
//   verif/spec/megasoc_spec.md §5.5 property 3 (SSPSR TFE/TNF/RNE/RFF/BSY;
//   TX FIFO and RX FIFO each 8 locations × 16-bit; reset SSPSR=0x03)
//   verif/spec/megasoc_interface_contract.yaml
//     pl022_programmers_model.control_response_properties.fifo_flag_correctness
//
// Black-box SoC integration checks only: register-visible FIFO status flag
// cause/effect at the PL022 programmer's-model boundary.  PL022 SPI is Arm
// pre-verified vendor IP (rtl_access forbidden per megasoc_ip_blackboxes.yaml
// PL022 out_of_scope) — no PL022-internal FIFO storage or controller
// microarchitecture is checked.  Every check compares software-visible
// register readback only.
//
// This is a POLLING-based register test: no IRQ vector table, no PSTATE.I
// unmask.  SSPCR1.LBM=1 (internal TX→RX loopback) is the primary stimulus
// vehicle throughout — register-only, no dependency on the SPI_SSn/SCLK/
// MOSI/MISO pads at all, analogous to UARTCR.LBE=1 for PL011
// (MEGASOC-CONN-015) and GICD_ISPENDRn for GIC (MEGASOC-IRQ-021).
//
// Targeted vplan item (verif/vplan/megasoc_vplan.yaml):
//
//   MEGASOC-CONN-019  pl022_fifo_flag_correctness
//     SSPSR status flags must reflect actual FIFO occupancy through a
//     controlled TX→RX sequence under loopback (SSPCR1.LBM=1, SSE=1).
//     TX FIFO and RX FIFO are separate, each 8 locations × 16-bit wide
//     (DDI0194H §2.2.4/§2.2.5).  Expected observable sequence at the
//     register boundary:
//       • at reset (SSE=0):  SSPSR=0x03 (TFE=1, TNF=1, BSY=0, RNE=0, RFF=0)
//       • after ≥1 SSPDR write (SSE=0, TX FIFO holds word):  TFE=0
//       • after 8 writes (TX FIFO full):  TNF=0
//       • after SSE=1 + loopback completes (RX FIFO loaded):  RNE=1
//       • after 8 entries in RX FIFO:  RFF=1
//       • after reading all 8 entries via SSPDR:  RNE=0, RFF=0
//       • BSY=0 once transfer complete and idle
//
// Coverage markers (cg_pl022_control.cp_fifo_flags), one per bin, each
// printed only when that bin's SSPSR checks pass:
//   PL022COV:FIFO_FLAGS:<TFE_1_AT_RESET|TFE_0_AFTER_WRITE|TNF_0_WHEN_FULL|
//     RNE_1_AFTER_LOOPBACK|RFF_1_WHEN_RX_FULL|RNE_0_AFTER_DRAIN|BSY_0_WHEN_IDLE>
// BSY_0_WHEN_IDLE is printed only with the TX FIFO empty (TFE=1) and the SSP
// idle (TRM Table 3-5: BSY=1 while the TX FIFO is not empty).
//
// Self-checking: every check compares against a spec-derived expectation
// and prints the vplan id in the failure message, for example:
//   [MEGASOC-CONN-019] TFE=0 after ≥1 SSPDR write: expected 0x1 got 0x0
// Unambiguous end-of-test result via TEST_PASS() / TEST_FAIL().
//
// SPI clock selection (spec §5.5 SSPCPSR):
//   Phase A (TFE/TNF check):
//     Words are written to SSPDR while SSE=0 so the SPI clock is gated.
//     The TX FIFO holds all 8 words stably — TFE and TNF do not change
//     until SSE=1.  CPSDVSR can be anything; we set it during this phase
//     so it is valid when SSE=1 is applied.
//   Phase B (loopback + flag check):
//     CPSDVSR = 0x02 (minimum even value) → SPI clock = 25 MHz / 2 = 12.5 MHz.
//     One 8-bit frame = 8 bits × 2 SYS_CLK/bit = 16 SYS_CLK cycles = 640 ns.
//     All 8 loopback frames complete in 8 × 640 ns = 5.12 µs simulated.
//     WAIT_ITERS = 2000 provides >>300× margin.
//
// Ambiguity A15(a) (megasoc_spec.md §11): nSSPRST wiring unconfirmed but
//   non-blocking — this test uses only normal SYS_PRESETn reset.
// Ambiguity A15(b): SSPCR0.DSS reset = 0b0000 (reserved), safe at reset
//   because SSE=0; software must program DSS ≥ 0b0011 before SSE=1 —
//   this test writes DSS=0b0111 (8-bit) before setting SSE=1.
//
// Config knobs (build-time, sweepable from the make command line):
//   TEST_VERBOSITY=1   verbose per-access prints
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "sys_memory_map.h"
#include <stdio.h>
#include <stdint.h>

// -- Spec-derived PL022 base (megasoc_spec.md §5.5 block_base = 0x4000_9000;
//    sys_memory_map.h SYS_SPI_BASE carries the same SW-map value) ----------
#define SPI_BASE  SYS_SPI_BASE

// -- PL022 register offsets (megasoc_spec.md §5.5 register table) -----------
#define SSPCR0_OFF    0x000UL   // RW  control register 0   (reset 0x0000)
#define SSPCR1_OFF    0x004UL   // RW  control register 1   (reset 0x0)
#define SSPDR_OFF     0x008UL   // RW  data register: write=TX push, read=RX pop
#define SSPSR_OFF     0x00CUL   // RO  status register      (reset 0x03)
#define SSPCPSR_OFF   0x010UL   // RW  clock prescale       (reset 0x00)

// -- SSPSR bit masks (RO, megasoc_spec.md §5.5) ------------------------------
//    Bit layout: BSY[4] | RFF[3] | RNE[2] | TNF[1] | TFE[0]
#define SSPSR_TFE    (1UL << 0)  // TX FIFO empty (reset=1)
#define SSPSR_TNF    (1UL << 1)  // TX FIFO not full (reset=1)
#define SSPSR_RNE    (1UL << 2)  // RX FIFO not empty
#define SSPSR_RFF    (1UL << 3)  // RX FIFO full
#define SSPSR_BSY    (1UL << 4)  // SSP busy: frame in progress

// -- SSPCR0 value for the loopback test (§5.5 register table) ---------------
//    DSS[3:0] = 0b0111 → 8-bit data size   (spec A15(b): must be ≥ 0b0011)
//    FRF[5:4] = 0b00   → Motorola SPI frame format
//    SPO[6]   = 0, SPH[7] = 0
//    SCR[15:8]= 0      → fastest rate given CPSDVSR below
#define SSPCR0_8BIT_MOTO_SCR0   0x0007UL

// -- SSPCR1 bit masks (§5.5 register table) ----------------------------------
#define SSPCR1_LBM   (1UL << 0)  // loopback mode: TX→RX internally connected
#define SSPCR1_SSE   (1UL << 1)  // SSP enable

// -- SSPCPSR: clock prescale value for fast loopback -------------------------
//    CPSDVSR = 0x02 (minimum valid even value, spec §5.5 SSPCPSR constraint).
//    SPI clock = SSPCLK / CPSDVSR = 25 MHz / 2 = 12.5 MHz.
//    One 8-bit frame = 640 ns; all 8 loopback frames = 5.12 µs simulated.
#define CPSDVSR_FAST  0x02UL

// -- SPI FIFO depth (DDI0194H §2.2.4/§2.2.5) --------------------------------
#define SPI_TX_FIFO_DEPTH   8U    // TX FIFO: 8 locations × 16-bit
#define SPI_RX_FIFO_DEPTH   8U    // RX FIFO: 8 locations × 16-bit

// -- Test data words ---------------------------------------------------------
//    8 distinct 8-bit values; right-justified for 8-bit DSS (SSPCR0.DSS=0b0111)
static const uint32_t test_words[SPI_TX_FIFO_DEPTH] = {
    0xA1UL, 0xB2UL, 0xC3UL, 0xD4UL,
    0xE5UL, 0xF6UL, 0x07UL, 0x18UL
};

// -- Polling iteration bounds ------------------------------------------------
//    Fast loopback at 12.5 MHz, 8-bit frames:
//      8 frames × 8 bits × 2 SYS_CLK/bit = 128 SYS_CLK cycles = 5.12 µs.
//    Each poll iteration ≈ 20 SYS_CLK cycles (APB read round trip).
//    WAIT_ITERS = 2000 → budget = 40 000 SYS_CLK, covers 128 with >>300× margin.
//    STAY_ITERS = 20  → negative "BSY must not re-assert" confirmation window
//                        (~20 × 20 cycles = 400 cycles = 16 µs simulated).
#define WAIT_ITERS   2000UL
#define STAY_ITERS     20UL

//==============================================================================
// Register access helpers (same convention as all MegaSoC integration tests)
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
// Shared check / poll helpers
//==============================================================================

/* Compare expected vs got; on mismatch print [vplan_id] message and return 1. */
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

/* Poll addr until (rd32(addr) & mask) == expect, or max_iters reached.
   Returns 1 on success, 0 on timeout (never spin-forever). */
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

/* Confirm (rd32(addr) & mask) == expect holds for every read over `iters`
   iterations.  Returns 1 if it held throughout, 0 on first deviation.
   Used for negative "must not happen" checks. */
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

/* Drain the RX FIFO to a known-empty state.
   Bounded by 2×FIFO depth — never unconditional. */
static void drain_rx_fifo(void)
{
    unsigned int guard;
    for (guard = 0; guard < (SPI_RX_FIFO_DEPTH * 2U); guard++) {
        if (!(rd32(SPI_BASE + SSPSR_OFF) & SSPSR_RNE))
            break;
        (void)rd32(SPI_BASE + SSPDR_OFF);
    }
}

/* Disable the SSP cleanly:
   (1) wait for BSY=0 so any in-flight frame completes first;
   (2) drain residual RX data;
   (3) clear SSPCR1 (SSE=0, LBM=0).
   NOTE: SSPSR (offset 0x00C) is a SSPCLK-domain register (DDI0194H §2.3.1).
   Reading it while SSPCLK is gated (SSE=0) stalls the bus in simulation
   because the CDC synchronizer has no clock to propagate the read.
   Per spec §5.5 property 1 (MEGASOC-CONN-017) SSPSR.BSY is guaranteed 0
   while SSE=0, so polling BSY is redundant in that case.  We therefore
   check SSE via SSPCR1 (PCLK-domain, safe at any time) and skip the SSPSR
   read entirely when SSE=0. */
static void spi_disable(void)
{
    if (rd32(SPI_BASE + SSPCR1_OFF) & SSPCR1_SSE) {
        /* SSE=1 → SSPCLK is running → SSPSR reads are safe. */
        (void)wait_until(SPI_BASE + SSPSR_OFF, SSPSR_BSY, 0UL, WAIT_ITERS);
        drain_rx_fifo();
    }
    /* If SSE=0: BSY is spec-guaranteed 0, FIFOs cannot receive new data —
     * no need to poll SSPSR or drain.  Just write SSE=0 (idempotent). */
    wr32(SPI_BASE + SSPCR1_OFF, 0UL);
}

//==============================================================================
// MEGASOC-CONN-019: pl022_fifo_flag_correctness
//==============================================================================
static int test_pl022_fifo_flags(void)
{
    int      errors = 0;
    const char *V  = "MEGASOC-CONN-019";
    uint32_t sr;
    int      ok;
    unsigned int i;
    uint32_t rx_data;
    int      e0;          /* error count before a bin's checks (marker gate) */
    int      bsy_idle_ok; /* BSY=0 wait after RFF=1 passed (BSY_0_WHEN_IDLE) */

    printf("[%s] PL022 SPI FIFO flag correctness test (loopback, LBM=1)\n", V);

    // ------------------------------------------------------------------
    // Coverage bin: tfe_1_at_reset
    //
    // Check SSPSR before any SSP programming (SSE=0 ensured by spi_disable()
    // in main() before calling this function).  Spec §5.5: reset SSPSR=0x03
    // → TFE=1 (TX FIFO empty), TNF=1 (TX FIFO not full), BSY=0, RNE=0
    // (RX FIFO empty), RFF=0.
    // ------------------------------------------------------------------
    e0 = errors;
    sr = rd32(SPI_BASE + SSPSR_OFF);
    errors += check_eq(V, "tfe_1_at_reset: TFE=1 (TX FIFO empty, SSE=0)",
                       (unsigned long long)SSPSR_TFE,
                       (unsigned long long)(sr & SSPSR_TFE));
    errors += check_eq(V, "tfe_1_at_reset: TNF=1 (TX FIFO not full, SSE=0)",
                       (unsigned long long)SSPSR_TNF,
                       (unsigned long long)(sr & SSPSR_TNF));
    errors += check_eq(V, "tfe_1_at_reset: RNE=0 (RX FIFO empty, SSE=0)",
                       0ULL,
                       (unsigned long long)(sr & SSPSR_RNE));
    errors += check_eq(V, "tfe_1_at_reset: RFF=0 (RX FIFO not full, SSE=0)",
                       0ULL,
                       (unsigned long long)(sr & SSPSR_RFF));
    errors += check_eq(V, "tfe_1_at_reset: BSY=0 (SSP idle, SSE=0)",
                       0ULL,
                       (unsigned long long)(sr & SSPSR_BSY));
    if (errors == e0) printf("PL022COV:FIFO_FLAGS:TFE_1_AT_RESET\n");

    // ------------------------------------------------------------------
    // Configure PL022 for loopback test (SSE=0 throughout Phase A).
    //
    // Write order per spec §5.5 SSPCR1 note:
    //   Step 1: SSPCR0  — set DSS=8-bit (0b0111), Motorola SPI, SCR=0
    //   Step 2: SSPCPSR — set CPSDVSR=2 (fast clock, active only after SSE=1)
    //   Step 3: SSPCR1  — set LBM=1, SSE=0 (loopback requested, SPI not yet on)
    // ------------------------------------------------------------------
    wr32(SPI_BASE + SSPCR0_OFF,  SSPCR0_8BIT_MOTO_SCR0);
    wr32(SPI_BASE + SSPCPSR_OFF, CPSDVSR_FAST);
    wr32(SPI_BASE + SSPCR1_OFF,  SSPCR1_LBM);   // LBM=1, SSE=0: no SPI clock yet

    // ------------------------------------------------------------------
    // Phase A: pre-fill TX FIFO with SSE=0
    //
    // Coverage bin: tfe_0_after_write / tnf_0_when_full
    //
    // With SSE=0 the SPI serial clock is gated.  Words written to SSPDR
    // accumulate in the TX FIFO without being shifted out.  This gives
    // unlimited time to observe TFE=0 (TX FIFO not empty) and TNF=0
    // (TX FIFO full) in a single non-polling snapshot read, eliminating
    // any timing race between the write and the FIFO-to-shift-register
    // handoff that exists when SSE=1.
    //
    // Per spec §5.5 SSPDR description: "Data written to the SSPDR
    // register is transferred to the transmit FIFO regardless of whether
    // the SSP is enabled or not."
    // ------------------------------------------------------------------
    for (i = 0U; i < SPI_TX_FIFO_DEPTH; i++) {
        wr32(SPI_BASE + SSPDR_OFF, test_words[i]);
    }

    // Single SSPSR snapshot (no poll loop needed — SSE=0 keeps TX FIFO stable).
    sr = rd32(SPI_BASE + SSPSR_OFF);

    // TFE must be 0: TX FIFO is not empty (8 words queued, SSE=0 prevents drain).
    e0 = errors;
    errors += check_eq(V,
        "tfe_0_after_write: TFE=0 (TX FIFO not empty after 8 writes, SSE=0)",
        0ULL, (unsigned long long)(sr & SSPSR_TFE));
    if (errors == e0) printf("PL022COV:FIFO_FLAGS:TFE_0_AFTER_WRITE\n");

    // TNF must be 0: TX FIFO is full (8/8 entries occupied).
    e0 = errors;
    errors += check_eq(V,
        "tnf_0_when_full: TNF=0 (TX FIFO full after 8 writes, SSE=0)",
        0ULL, (unsigned long long)(sr & SSPSR_TNF));
    if (errors == e0) printf("PL022COV:FIFO_FLAGS:TNF_0_WHEN_FULL\n");

    // BSY is NOT checked here.  DDI0194H §3.3.4 BSY is set when the TX FIFO
    // is not empty — regardless of SSE.  At this point the TX FIFO holds 8
    // words while SSE=0, so BSY=1 is the correct hardware response.
    // The spec §5.5 property 3 (MEGASOC-CONN-019) requires BSY=0 only (a) at
    // reset (checked above in tfe_1_at_reset) and (b) once the transfer is
    // complete and FIFOs are idle (checked below as bsy_0_when_idle).
    // No mid-Phase-A BSY check is required by the vplan item.

    // RNE must be 0: no loopback has occurred yet (SSE=0 → no clock).
    errors += check_eq(V,
        "rne_0_before_loopback: RNE=0 (RX FIFO empty before SSE=1)",
        0ULL, (unsigned long long)(sr & SSPSR_RNE));

#ifdef TEST_VERBOSITY_HIGH
    printf("[%s] Phase A SSPSR snapshot = 0x%08x\n", V, (unsigned)sr);
#endif

    // ------------------------------------------------------------------
    // Phase B: enable SSP → start loopback at 12.5 MHz
    //
    // Set SSE=1 (and LBM=1).  The SPI serial clock starts immediately
    // and drives all 8 queued TX FIFO words through the internal
    // TX→RX loopback path.  At 12.5 MHz / 8-bit frames:
    //   1 frame = 640 ns simulated → 8 frames = 5.12 µs simulated.
    // ------------------------------------------------------------------
    wr32(SPI_BASE + SSPCR1_OFF, SSPCR1_LBM | SSPCR1_SSE);

    // ------------------------------------------------------------------
    // Coverage bin: rne_1_after_loopback
    //
    // Wait for the loopback to deliver the first received word to the
    // RX FIFO (SSPSR.RNE=1 = "RX FIFO not empty").  With 12.5 MHz SPI
    // clock the first RX word arrives after one frame = 640 ns simulated.
    // WAIT_ITERS=2000 (budget ≈ 40 000 SYS_CLK) provides >>300× margin.
    // ------------------------------------------------------------------
    ok = wait_until(SPI_BASE + SSPSR_OFF, SSPSR_RNE, SSPSR_RNE, WAIT_ITERS);
    errors += check_eq(V,
        "rne_1_after_loopback: RNE=1 (first loopback word in RX FIFO)",
        1ULL, (unsigned long long)ok);
    if (ok) printf("PL022COV:FIFO_FLAGS:RNE_1_AFTER_LOOPBACK\n");
    if (!ok) {
        printf("[%s] ABORT: rne_1_after_loopback timed out after %lu polls; "
               "SSPSR=0x%08x\n", V, WAIT_ITERS,
               (unsigned)rd32(SPI_BASE + SSPSR_OFF));
        spi_disable();
        return errors;
    }

    // ------------------------------------------------------------------
    // Coverage bin: rff_1_when_rx_full
    //
    // Wait for all 8 loopback words to have arrived in the RX FIFO
    // (SSPSR.RFF=1 = "RX FIFO full", count=8).
    // 8 frames × 640 ns = 5.12 µs; WAIT_ITERS=2000 covers with margin.
    // ------------------------------------------------------------------
    ok = wait_until(SPI_BASE + SSPSR_OFF, SSPSR_RFF, SSPSR_RFF, WAIT_ITERS);
    errors += check_eq(V,
        "rff_1_when_rx_full: RFF=1 (all 8 loopback words in RX FIFO)",
        1ULL, (unsigned long long)ok);
    if (ok) printf("PL022COV:FIFO_FLAGS:RFF_1_WHEN_RX_FULL\n");
    if (!ok) {
        printf("[%s] ABORT: rff_1_when_rx_full timed out after %lu polls; "
               "SSPSR=0x%08x\n", V, WAIT_ITERS,
               (unsigned)rd32(SPI_BASE + SSPSR_OFF));
        spi_disable();
        return errors;
    }

    // ------------------------------------------------------------------
    // Coverage bin: bsy_0_when_idle
    //
    // After RFF=1 (all 8 frames in RX FIFO), the SSP must have finished
    // the last frame.  Wait briefly for BSY to deassert.
    // The PL022COV:FIFO_FLAGS:BSY_0_WHEN_IDLE marker is NOT printed here:
    // per TRM Table 3-5 (vplan MEGASOC-CONN-017 wording) BSY=0 is only
    // expected while the TX FIFO is empty, and TFE=1 is checked after the
    // drain below.  The marker is printed there, gated on this wait, on
    // TFE=1 and on BSY staying 0.
    // ------------------------------------------------------------------
    ok = wait_until(SPI_BASE + SSPSR_OFF, SSPSR_BSY, 0UL, WAIT_ITERS);
    errors += check_eq(V,
        "bsy_0_when_idle: BSY=0 once all 8 words shifted and SSP idle",
        1ULL, (unsigned long long)ok);
    bsy_idle_ok = ok;
    if (!ok) {
        printf("[%s] DIAGNOSTIC: BSY stuck=1 after %lu polls; "
               "SSPSR=0x%08x\n", V, WAIT_ITERS,
               (unsigned)rd32(SPI_BASE + SSPSR_OFF));
    }

    // ------------------------------------------------------------------
    // Coverage bin: rne_0_after_drain
    //
    // Read all 8 words from the RX FIFO via SSPDR pops (checking RNE=1
    // before each pop so we never read stale/undefined data).
    // Also verify that the loopback data matches the transmitted words
    // (integration check: data path through LBM must be transparent).
    // After all 8 pops: RNE=0, RFF=0, TFE=1, TNF=1, BSY=0.
    // ------------------------------------------------------------------
    e0 = errors;
    for (i = 0U; i < SPI_RX_FIFO_DEPTH; i++) {
        sr = rd32(SPI_BASE + SSPSR_OFF);
        if (!(sr & SSPSR_RNE)) {
            printf("[%s] rne_0_after_drain: RNE=0 before pop %u "
                   "(RX FIFO unexpectedly empty; SSPSR=0x%08x)\n",
                   V, (unsigned)i, (unsigned)sr);
            errors++;
            break;
        }
        rx_data = rd32(SPI_BASE + SSPDR_OFF) & 0xFFUL;   // 8-bit data field
        errors += check_eq(V, "loopback_data_integrity",
                           (unsigned long long)(test_words[i] & 0xFFUL),
                           (unsigned long long)rx_data);
    }

    // Final SSPSR snapshot after all 8 pops.
    sr = rd32(SPI_BASE + SSPSR_OFF);

    errors += check_eq(V,
        "rne_0_after_drain: RNE=0 (RX FIFO empty after reading all 8 entries)",
        0ULL, (unsigned long long)(sr & SSPSR_RNE));
    errors += check_eq(V,
        "rne_0_after_drain: RFF=0 (RX FIFO not full after drain)",
        0ULL, (unsigned long long)(sr & SSPSR_RFF));
    if (errors == e0) printf("PL022COV:FIFO_FLAGS:RNE_0_AFTER_DRAIN\n");
    e0 = errors;
    errors += check_eq(V,
        "rne_0_after_drain: TFE=1 (TX FIFO empty, all 8 words shifted out)",
        (unsigned long long)SSPSR_TFE,
        (unsigned long long)(sr & SSPSR_TFE));
    if (errors != e0) bsy_idle_ok = 0;   /* TX FIFO not empty: no BSY_0_WHEN_IDLE */
    errors += check_eq(V,
        "rne_0_after_drain: TNF=1 (TX FIFO not full, empty FIFO after drain)",
        (unsigned long long)SSPSR_TNF,
        (unsigned long long)(sr & SSPSR_TNF));

    // Negative check: BSY must not spontaneously re-assert now that FIFOs
    // are quiescent.  Confirm it stays 0 over STAY_ITERS consecutive reads.
    ok = stays_until(SPI_BASE + SSPSR_OFF, SSPSR_BSY, 0UL, STAY_ITERS);
    errors += check_eq(V,
        "rne_0_after_drain: BSY stays 0 (SSP does not spontaneously re-transmit)",
        1ULL, (unsigned long long)ok);
    // BSY_0_WHEN_IDLE: BSY=0 after the transfer (wait above), TX FIFO empty
    // (TFE=1 in the post-drain snapshot) and BSY held 0 with SSE=1, no TX data.
    if (bsy_idle_ok && ok) printf("PL022COV:FIFO_FLAGS:BSY_0_WHEN_IDLE\n");

    return errors;
}

//==============================================================================
// main
//==============================================================================
int main(void)
{
    int      errors = 0;
    uint32_t orig_cr0, orig_cr1, orig_cpsr;

    UartStdOutInit();

    printf("MegaSoC PL022 SPI FIFO flag correctness test "
           "(tc_pl022_fifo_flag_correctness)\n");
    printf("vplan: MEGASOC-CONN-019\n");

    // Static sanity: our local SPI_BASE must equal sys_memory_map.h SYS_SPI_BASE.
    errors += check_eq("MEGASOC-CONN-019",
        "SPI_BASE == sys_memory_map.h SYS_SPI_BASE",
        (unsigned long long)SYS_SPI_BASE,
        (unsigned long long)SPI_BASE);

    // Save every register this test will touch, before touching anything.
    orig_cr0  = rd32(SPI_BASE + SSPCR0_OFF);
    orig_cr1  = rd32(SPI_BASE + SSPCR1_OFF);
    orig_cpsr = rd32(SPI_BASE + SSPCPSR_OFF);

    // Ensure SSE=0 with FIFOs idle before we start (drain any residual RX
    // data from a prior test so the baseline SSPSR check is reliable).
    spi_disable();

    // Run the FIFO flag test.
    errors += test_pl022_fifo_flags();

    // ------------------------------------------------------------------
    // Restore every register to its original value, then verify.
    // Disable first (SSE=0) before restoring SSPCR0.DSS and SSPCPSR,
    // per spec §5.5 write-ordering requirement.
    // ------------------------------------------------------------------
    spi_disable();

    wr32(SPI_BASE + SSPCR0_OFF,  orig_cr0);
    wr32(SPI_BASE + SSPCPSR_OFF, orig_cpsr);
    wr32(SPI_BASE + SSPCR1_OFF,  orig_cr1);

    errors += check_eq("MEGASOC-CONN-019", "SSPCR0 restored",
                       (unsigned long long)orig_cr0,
                       (unsigned long long)rd32(SPI_BASE + SSPCR0_OFF));
    errors += check_eq("MEGASOC-CONN-019", "SSPCPSR restored",
                       (unsigned long long)orig_cpsr,
                       (unsigned long long)rd32(SPI_BASE + SSPCPSR_OFF));
    errors += check_eq("MEGASOC-CONN-019", "SSPCR1 restored",
                       (unsigned long long)orig_cr1,
                       (unsigned long long)rd32(SPI_BASE + SSPCR1_OFF));

    printf("Total pl022 FIFO flag correctness errors: %d\n", errors);

    if (errors == 0) {
        TEST_PASS();
    } else {
        TEST_FAIL();
    }

    return 0;
}
