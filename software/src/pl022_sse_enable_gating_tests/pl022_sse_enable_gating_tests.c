//==============================================================================
// pl022_sse_enable_gating_tests.c — MegaSoC PL022 SSP SSE enable-gating
//                                    and mode-selection integration test
//                                    (tc_pl022_sse_enable_gating)
//
// Written by test-agent from verif/spec/megasoc_spec.md §5.5 property 1 and
// verif/spec/megasoc_interface_contract.yaml
// pl022_programmers_model.control_response_properties.sse_enable_gating ONLY.
// Black-box SoC integration: PL022 is Arm pre-verified vendor IP
// (megasoc_ip_blackboxes.yaml PL022 out_of_scope — SPI internal
// microarchitecture is NOT verified). All checks are register-visible
// cause/effect at the programmer's-model boundary.
//
// NO PAD DEPENDENCY: sub-test C uses SSPCR1.LBM=1 (internal TX→RX loopback)
// for the frame-transmission evidence — analogous to UARTCR.LBE=1 for PL011
// (MEGASOC-CONN-015) and GICD_ISPENDRn for GIC (MEGASOC-IRQ-021). The
// SPI_SSn / SCLK / MOSI / MISO pads are never driven or observed.
//
// Targeted vplan item (verif/vplan/megasoc_vplan.yaml):
//
//   MEGASOC-CONN-017  pl022_sse_enable_gating  (priority P0)
//
//     Three register-visible properties verified (spec §5.5 property 1):
//
//     [A] bsy_0_when_sse_0
//         SSPSR.BSY[4] must be 0 while SSPCR1.SSE=0.  Checked at reset
//         (SSE=0 guaranteed by spec §5.5 Table reset values) — read-only,
//         no prior write required.  The SSPSR read at reset must show
//         BSY=0 (no frame in progress), TFE=1 (TX empty), TNF=1 (TX not
//         full), per spec §5.5 SSPSR reset=0x03.
//
//     [B] ms_written_before_sse1
//         SSPCR1.MS (bit2, master/slave, 0=master) must be configured while
//         SSE=0.  The order-of-write constraint is verified by explicitly
//         writing SSPCR1=0 (MS=0, SSE=0, LBM=0) while SSE is confirmed 0,
//         reading back SSPCR1 to confirm MS=0 and SSE=0, and only then
//         raising SSE=1 in sub-test C.
//
//     [C] sse1_frames_transmitted_in_correct_mode
//         With SSPCR0.DSS ≥ 0b0011 and SSPCPSR.CPSDVSR ≥ 2 written before
//         SSE=1 (pre-condition A15(b): DSS=0b0000 is reserved at reset,
//         safe because SSE=0 at reset), setting SSE=1 together with LBM=1
//         (loopback) and MS=0 (master) allows one frame to be sent: an
//         SSPDR write (TX FIFO push) frames out through the internal
//         loopback and is stored in the RX FIFO.  SSPSR.RNE=1 signals the
//         RX entry; SSPDR read (RX FIFO pop) must return the same data,
//         confirming the SSP operated a full frame in master mode after the
//         proper configuration sequence.
//
// ACCESS ORDER RATIONALE (avoids SSPCLK-domain synchronization stall):
//   Observation: reads from all PL022 functional registers at reset complete
//   normally (SSPCR0 at 0x000, SSPCR1 at 0x004, SSPCPSR at 0x010 all return
//   quickly).  Writes to SSPCR1 may require PCLK→SSPCLK synchronization
//   which stalls if SSPCLK is not running (SSPCPSR.CPSDVSR=0x00 at reset is
//   an invalid prescale value).  To avoid this:
//     1. Sub-test A (BSY=0 check) is done with READS ONLY before any write.
//     2. Writes are ordered: SSPCPSR first (establishes valid SSPCLK divider
//        in PCLK domain), then SSPCR0, then SSPCR1 (which may now find a
//        valid SSPCLK for synchronization).
//
// Self-checking: every check reports [MEGASOC-CONN-017] in the failure
// message with expected vs. got values; unambiguous end-of-test via
// TEST_PASS() / TEST_FAIL() (prints "** TEST PASSED **" / "** TEST FAILED **").
//
// Coverage note: the bench-side covergroup cg_pl022_control.cp_sse_gate
// (bins bsy_0_when_sse_0, ms_written_before_sse1, sse1_frames_transmitted_
// in_correct_mode) and assertion a_pl022_disabled_no_bsy are not yet
// implemented in megasoc_integration_cov.sv (BENCH.md does not list them;
// no PL022COV marker contract has been defined).  The PL022COV: lines this
// test emits are currently silently dropped by the bench (as per BENCH.md
// "unrecognized markers are silently dropped").  The self-checking logic here
// is the primary verification vehicle; bench-side coverage is a future
// harness-agent deliverable.
//
// Note A15(a): nSSPRST wiring in megasoc_peripheral_subsystem is unconfirmed
// (ambiguity A15(a), blocked_on_human_input) but is non-blocking — this test
// uses normal SYS_PRESETn, not the block-specific reset.
//
// Config knobs (build-time, sweepable from the make command line):
//   TEST_VERBOSITY=1   enable verbose per-access prints
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "sys_memory_map.h"
#include <stdio.h>
#include <stdint.h>

// ---------------------------------------------------------------------------
// PL022 (SSP) base address
// spec §5.5: "block base 0x4000_9000 (SYS_SPI_BASE in sys_memory_map.h,
//             APB slot 9 per §2.1)"
// ---------------------------------------------------------------------------
#define SSP_BASE   (SYS_SPI_BASE)

// ---------------------------------------------------------------------------
// Register offsets — spec §5.5 Table / DDI0194H §3.2 Table 3-1 (p.3-3)
// ---------------------------------------------------------------------------
#define SSPCR0_OFF    0x000UL   // RW: control register 0
#define SSPCR1_OFF    0x004UL   // RW: control register 1
#define SSPDR_OFF     0x008UL   // RW: data register (TX push / RX pop)
#define SSPSR_OFF     0x00CUL   // RO: status register  (reset = 0x03)
#define SSPCPSR_OFF   0x010UL   // RW: clock prescale register

// ---------------------------------------------------------------------------
// SSPCR0 bit-fields (spec §5.5 SSPCR0 row)
//   DSS[3:0]: 0b0111 = 8-bit data size (≥ 0b0011, satisfies A15(b))
//   FRF[5:4]: 0b00   = Motorola SPI (reset default)
//   SPO[6]:   0      = clock idle state low (reset default)
//   SPH[7]:   0      = first-edge capture (reset default)
//   SCR[15:8]: 0     = clock rate divisor 0+1=1 (fastest)
// ---------------------------------------------------------------------------
#define SSPCR0_DSS_8BIT   0x7UL   // DSS = 0b0111
#define SSPCR0_CFG        (SSPCR0_DSS_8BIT)  // FRF=00, SPO=0, SPH=0, SCR=0

// ---------------------------------------------------------------------------
// SSPCR1 bits (spec §5.5 SSPCR1 row)
// ---------------------------------------------------------------------------
#define SSPCR1_LBM  (1UL << 0)  // loopback mode: TX serial → RX serial internal
#define SSPCR1_SSE  (1UL << 1)  // SSP enable: 0=disabled, 1=enabled
#define SSPCR1_MS   (1UL << 2)  // master/slave: 0=master, 1=slave (modify while SSE=0 only)
// SOD[3] not exercised by this test

// ---------------------------------------------------------------------------
// SSPCPSR: clock prescale (spec §5.5 SSPCPSR row)
//   CPSDVSR[7:0] must be an even value in [2, 254]; LSB forced to 0.
//   Value 2 = minimum legal prescale = fastest legal SSP clock.
//   Must be written BEFORE SSE=1 (and before any write that requires
//   SSPCLK to be running for synchronization).
// ---------------------------------------------------------------------------
#define SSPCPSR_DIV2   0x02UL

// ---------------------------------------------------------------------------
// SSPSR bits (spec §5.5 SSPSR row; reset = 0x03 = TFE|TNF)
// ---------------------------------------------------------------------------
#define SSPSR_TFE   (1UL << 0)   // TX FIFO empty     (reset=1)
#define SSPSR_TNF   (1UL << 1)   // TX FIFO not full  (reset=1)
#define SSPSR_RNE   (1UL << 2)   // RX FIFO not empty (reset=0)
#define SSPSR_RFF   (1UL << 3)   // RX FIFO full      (reset=0)
#define SSPSR_BSY   (1UL << 4)   // SSP busy          (reset=0)

// ---------------------------------------------------------------------------
// Test data: 8-bit value used for the loopback frame in sub-test C.
// Arbitrary non-trivial value; fits in DSS=8-bit (0b0111).
// ---------------------------------------------------------------------------
#define TX_WORD    0xA5UL

// ---------------------------------------------------------------------------
// Polling budget for wait_for_bit().
// At SSPCLK = SYS_CLK/CPSDVSR = 100MHz/2 = 50MHz, an 8-bit SPI frame
// at SCR=0 takes 8/50MHz = 160 ns = 16 SYS_CLK cycles.  50,000 iterations
// gives ample margin for APB/AXI interconnect latency in simulation.
// ---------------------------------------------------------------------------
#define WAIT_ITERS  50000UL

// ===========================================================================
// Low-level register accessors
// (same pattern as uart_control_response_tests.c and gic_control_response_tests.c)
// ===========================================================================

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

// ===========================================================================
// Helper: equality check with vplan-id in failure message
// ===========================================================================
static int check_eq(const char *what, uint32_t expected, uint32_t got)
{
    if (expected != got) {
        printf("[MEGASOC-CONN-017] %s: expected 0x%lx got 0x%lx\n",
               what, (unsigned long)expected, (unsigned long)got);
        return 1;
    }
#ifdef TEST_VERBOSITY_HIGH
    printf("[MEGASOC-CONN-017] %s: OK (0x%lx)\n", what, (unsigned long)got);
#endif
    return 0;
}

// ===========================================================================
// Helper: masked-field check with vplan-id in failure message
// ===========================================================================
static int check_field(const char *what, uint32_t reg_val,
                       uint32_t mask, uint32_t expected_masked)
{
    uint32_t got = reg_val & mask;
    if (got != expected_masked) {
        printf("[MEGASOC-CONN-017] %s: reg=0x%lx mask=0x%lx expected 0x%lx got 0x%lx\n",
               what, (unsigned long)reg_val, (unsigned long)mask,
               (unsigned long)expected_masked, (unsigned long)got);
        return 1;
    }
#ifdef TEST_VERBOSITY_HIGH
    printf("[MEGASOC-CONN-017] %s: OK (field=0x%lx)\n", what, (unsigned long)got);
#endif
    return 0;
}

// ===========================================================================
// Helper: poll until (rd32(addr) & mask) == expect, or max_iters exceeded.
// Returns 1 if condition observed, 0 on timeout.
// ===========================================================================
static int wait_for_bit(unsigned long addr, uint32_t mask, uint32_t expect,
                        unsigned long max_iters, const char *what)
{
    unsigned long i;
    for (i = 0; i < max_iters; i++) {
        if ((rd32(addr) & mask) == expect)
            return 1;
    }
    printf("[MEGASOC-CONN-017] TIMEOUT polling %s "
           "(mask=0x%lx expect=0x%lx last=0x%lx after %lu iters)\n",
           what, (unsigned long)mask, (unsigned long)expect,
           (unsigned long)(rd32(addr) & mask), max_iters);
    return 0;
}

// ===========================================================================
// drain_rx_fifo: consume any stale RX FIFO entries (test hygiene).
// Bounded by 2× the TX FIFO depth (8 entries, spec §5.5 FIFO configuration).
// ===========================================================================
static void drain_rx_fifo(void)
{
    unsigned int guard;
    for (guard = 0; guard < 16U; guard++) {
        if ((rd32(SSP_BASE + SSPSR_OFF) & SSPSR_RNE) == 0)
            break;
        (void)rd32(SSP_BASE + SSPDR_OFF);  // pop and discard
    }
}

// ===========================================================================
// main
// ===========================================================================
int main(void)
{
    int errors = 0;

    printf("\n--- MEGASOC-CONN-017: PL022 SSE enable-gating test ---\n");

    // =========================================================================
    // Sub-test A: bsy_0_when_sse_0  (READ-ONLY — no prior write)
    //
    // spec §5.5 property 1: "SSPCR1.SSE=0 disables the SSP; no frames are
    // transmitted or received; SSPSR.BSY must remain 0 while SSE=0"
    //
    // At reset: SSPCR1.SSE=0 (reset=0x0), so SSE=0 is the guaranteed state.
    // Read SSPSR directly — no write to any register before this point —
    // to confirm BSY=0 at the reset-state SSE=0 condition.
    // Also confirm TFE=1 and TNF=1 (SSPSR reset=0x03 per spec Table).
    // =========================================================================
    printf("[MEGASOC-CONN-017] Sub-test A: SSPSR.BSY=0 when SSE=0 (reset state, read-only)\n");
    {
        uint32_t sr_a = rd32(SSP_BASE + SSPSR_OFF);
        errors += check_field("SSPSR.BSY=0 while SSE=0 [bsy_0_when_sse_0]",
                              sr_a, SSPSR_BSY, 0x0U);
        // SSPSR reset = 0x03 (TFE=1, TNF=1): also verify these are set after
        // reset — confirms SSPSR is readable and the idle status is correct.
        errors += check_field("SSPSR.TFE=1 (TX empty) at reset",
                              sr_a, SSPSR_TFE, SSPSR_TFE);
        errors += check_field("SSPSR.TNF=1 (TX not full) at reset",
                              sr_a, SSPSR_TNF, SSPSR_TNF);
        if ((sr_a & SSPSR_BSY) == 0)
            printf("PL022COV:SSE_GATE:BSY_0_WHEN_SSE_0\n");
        printf("[MEGASOC-CONN-017] Sub-test A: %s (SSPSR=0x%lx)\n",
               (errors == 0) ? "PASS" : "FAIL", (unsigned long)sr_a);
    }

    // =========================================================================
    // Save original register state for restore at end of test.
    // All reads — saves happen AFTER sub-test A to avoid any write
    // contamination of the reset-state check above.
    // =========================================================================
    uint32_t save_cr0  = rd32(SSP_BASE + SSPCR0_OFF);
    uint32_t save_cr1  = rd32(SSP_BASE + SSPCR1_OFF);
    uint32_t save_cpsr = rd32(SSP_BASE + SSPCPSR_OFF);

    // Drain any stale RX content (bounded; reads SSPSR and SSPDR if RNE=1).
    // Only runs if SSE was set from a prior test (unlikely at reset).
    if (save_cr1 & SSPCR1_SSE) {
        drain_rx_fifo();
    }

    // =========================================================================
    // SSPCLK priming: write SSPCPSR.CPSDVSR=2 before any SSPCR1 write.
    //
    // At reset, SSPCPSR.CPSDVSR=0x00 which is an invalid prescale value
    // (spec §5.5: "even 2–254").  If the PL022 internal SSPCLK divider
    // requires a valid CPSDVSR before it can synchronize writes to SSPCR1,
    // writing SSPCPSR=2 first establishes that.  This write is to offset
    // 0x010 (SSPCPSR) rather than 0x004 (SSPCR1), so it does not touch the
    // SSE-bit synchronization path.
    //
    // SSPCR0 is written next (offset 0x000) before SSPCR1 (offset 0x004)
    // per spec A15(b): DSS ≥ 0b0011 before SSE=1.
    // =========================================================================
    wr32(SSP_BASE + SSPCPSR_OFF, SSPCPSR_DIV2);    // CPSDVSR=2: valid SSPCLK prescale
    wr32(SSP_BASE + SSPCR0_OFF,  SSPCR0_CFG);       // DSS=8-bit (0b0111), Motorola SPI

    // =========================================================================
    // Sub-test B: ms_written_before_sse1
    //
    // spec §5.5 property 1: "SSPCR1.MS must be configured while SSE=0"
    //
    // Write SSPCR1=0 (MS=0, SSE=0, LBM=0) explicitly while SSE is 0.
    // Read back SSPCR1 to confirm MS=0 and SSE=0.  After this readback
    // confirms the order-of-write constraint, sub-test C raises SSE=1.
    // =========================================================================
    printf("[MEGASOC-CONN-017] Sub-test B: MS=0 (master) written while SSE=0\n");
    {
        int b_errors = 0;
        wr32(SSP_BASE + SSPCR1_OFF, 0x0UL);   // explicit: MS=0, SSE=0, LBM=0

        uint32_t cr1_b = rd32(SSP_BASE + SSPCR1_OFF);
        b_errors += check_field("SSPCR1.MS=0 (master) readback while SSE=0 "
                                "[ms_written_before_sse1]",
                                cr1_b, SSPCR1_MS, 0x0U);
        b_errors += check_field("SSPCR1.SSE=0 confirmed before raising SSE "
                                "[ms_written_before_sse1]",
                                cr1_b, SSPCR1_SSE, 0x0U);
        if (b_errors == 0)
            printf("PL022COV:SSE_GATE:MS_WRITTEN_BEFORE_SSE1\n");
        printf("[MEGASOC-CONN-017] Sub-test B: %s (SSPCR1=0x%lx)\n",
               (b_errors == 0) ? "PASS" : "FAIL", (unsigned long)cr1_b);
        errors += b_errors;
    }

    // =========================================================================
    // Sub-test C: sse1_frames_transmitted_in_correct_mode
    //
    // spec §5.5 property 1: "After SSE=1 the SSP operates using SSPCR0 /
    // SSPCPSR parameters already written."
    //
    // MS=0 was confirmed in sub-test B.  SSPCR0 and SSPCPSR were written
    // above (SSPCR0=0x0007, SSPCPSR=2).  Now raise SSE=1 with LBM=1.
    // =========================================================================
    printf("[MEGASOC-CONN-017] Sub-test C: frame round-trip SSE=1+LBM=1 master mode\n");
    {
        int c_errors = 0;

        // Enable SSP: SSE=1, LBM=1 (loopback), MS=0 (master).
        wr32(SSP_BASE + SSPCR1_OFF, SSPCR1_LBM | SSPCR1_SSE);
        {
            uint32_t cr1_c = rd32(SSP_BASE + SSPCR1_OFF);
            c_errors += check_field("SSPCR1.SSE=1 after enable write [sse1_frames]",
                                    cr1_c, SSPCR1_SSE, SSPCR1_SSE);
            c_errors += check_field("SSPCR1.LBM=1 after enable write [sse1_frames]",
                                    cr1_c, SSPCR1_LBM, SSPCR1_LBM);
            c_errors += check_field("SSPCR1.MS=0 (master) preserved [sse1_frames]",
                                    cr1_c, SSPCR1_MS, 0x0U);
        }

        // Drain RX FIFO of any stale content before writing the test frame.
        drain_rx_fifo();

        // TX push: write TX_WORD into TX FIFO.
        wr32(SSP_BASE + SSPDR_OFF, TX_WORD);

        // Poll for RNE=1 — loopback frame has arrived in RX FIFO.
        if (!wait_for_bit(SSP_BASE + SSPSR_OFF, SSPSR_RNE, SSPSR_RNE,
                          WAIT_ITERS, "SSPSR.RNE after loopback frame")) {
            printf("[MEGASOC-CONN-017] FAIL SubC: RNE never set — SSP did not "
                   "complete a frame after SSE=1 LBM=1 (spec §5.5 prop 1)\n");
            c_errors++;
        } else {
            // RX pop: must return exactly TX_WORD.
            uint32_t rx_word = rd32(SSP_BASE + SSPDR_OFF);
            c_errors += check_eq("SSPDR RX pop equals TX data "
                                 "[sse1_frames_transmitted_in_correct_mode]",
                                 (uint32_t)TX_WORD, rx_word);
            if (rx_word == (uint32_t)TX_WORD)
                printf("PL022COV:SSE_GATE:SSE1_FRAMES_TRANSMITTED_IN_CORRECT_MODE\n");
        }

        // Wait for SSP idle (BSY=0) before disabling.
        (void)wait_for_bit(SSP_BASE + SSPSR_OFF, SSPSR_BSY, 0x0U,
                           WAIT_ITERS, "SSPSR.BSY=0 after loopback frame");

        // Disable SSP (SSE→0) and re-confirm BSY=0 (second sample of bsy_0_when_sse_0).
        wr32(SSP_BASE + SSPCR1_OFF, 0x0UL);
        {
            uint32_t sr_post = rd32(SSP_BASE + SSPSR_OFF);
            c_errors += check_field("SSPSR.BSY=0 after SSE→0 [bsy_0_when_sse_0 re-confirm]",
                                    sr_post, SSPSR_BSY, 0x0U);
        }

        printf("[MEGASOC-CONN-017] Sub-test C: %s\n",
               (c_errors == 0) ? "PASS" : "FAIL");
        errors += c_errors;
    }

    // =========================================================================
    // Restore original register state.
    // Sequence: SSE=0 (already 0 above), then CR0/CPSR, then CR1 last.
    // Drain any RX FIFO residue before restoring.
    // =========================================================================
    drain_rx_fifo();
    wr32(SSP_BASE + SSPCR0_OFF,  save_cr0);
    wr32(SSP_BASE + SSPCPSR_OFF, save_cpsr);
    wr32(SSP_BASE + SSPCR1_OFF,  save_cr1);  // last: may re-enable SSE

    // =========================================================================
    // Result
    // =========================================================================
    printf("\n[MEGASOC-CONN-017] Total errors: %d\n", errors);
    if (errors == 0) {
        TEST_PASS();
    } else {
        TEST_FAIL();
    }
    return 0;
}
