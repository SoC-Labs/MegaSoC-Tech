/*=============================================================================
 * cmsdk_uart_rxoverrun_tests.c  --  MegaSoC CMSDK APB UART RX overrun detection
 *                                    and W1C independent-clear test
 *                                    (tc_cmsdk_uart_rxoverrun)
 *
 * Targeted vplan item:
 *   MEGASOC-CUART-003  cmsdk_uart_rxoverrun_state_w1c
 *     With BAUDDIV>=16 and RX_EN=1, send two bytes without reading DATA/RXFULL
 *     after the first. STATE[3] (RXOVERRUN) must assert. With RXO_INTEN=1
 *     (CTRL[5]): INTSTATUS[3] (RXO_INT) must be 1 and GIC400 SPI 94 (UART1
 *     RXO) / SPI 89 (UART0 RXO) must assert. W1C STATE[3] via STATE write;
 *     confirm STATE[3]=0. W1C INTSTATUS[3] via INTCLEAR write; confirm
 *     INTSTATUS[3]=0 and GIC SPI de-pends. Symmetric on UART0 and UART1.
 *
 * TX overrun note:
 *   STATE[2] TXOVERRUN requires writing DATA while TXFULL=1 is asserted. The
 *   UART has one write buffer in front of the shifter (public TRM DDI 0479D
 *   s4.3): the 1st write goes to the shifter (TXFULL stays 0), the 2nd fills
 *   the buffer (TXFULL held high for the frame), a 3rd write while TXFULL=1
 *   causes TX overrun. This test does not drive TX overrun; those bins are
 *   covered by cmsdk_uart_overrun_w1c_tests.
 *
 * Testbench loopback topology (megasoc_tb.sv):
 *   tran P1_UART1(P1[1], P1[2])  -- UART0 TX (P1[1]) <-> UART1 RX (P1[2])
 *   tran P1_UART0(P1[0], P1[3])  -- UART1 TX (P1[3]) <-> UART0 RX (P1[0])
 *   GPIO1 ALTFUNCSET @GPIO1_BASE+0x018 routes P1[3:0] to UART0/UART1 pads.
 *
 * Spec references:
 *   megasoc_spec.md s5.12 property 3 (RXOVERRUN STATE[3] W1C; RXO_INTEN;
 *   INTSTATUS[3] RXO_INT; SPI 89/94; TXOVERRUN STATE[2] W1C)
 *   megasoc_spec.md s5 SPI 88-89/93-94 rows
 *   verif/spec/megasoc_interface_contract.yaml
 *   uart_cmsdk_programmers_model.control_response_properties.rx_overrun_state_w1c
 *
 * Covered vplan bins (cg_cuart_overrun.cp_overrun x cp_instance {uart0,uart1}):
 *   rxoverrun_state3_asserts_on_second_rx  -- uart0 (sub-B) + uart1 (sub-A)
 *   rxo_inten_routes_spi89/94              -- uart0 (sub-B) + uart1 (sub-A)
 *   state_w1c_clears_rxoverrun             -- uart0 (sub-B) + uart1 (sub-A)
 *   spi89/94_deasserts_after_intclear      -- uart0 (sub-B) + uart1 (sub-A)
 *   rxo_intstatus_w1c_clears_independently -- uart0 (sub-B) + uart1 (sub-A)
 *
 * Self-checking: every check prints [MEGASOC-CUART-003] in failure messages.
 * End-of-test: TEST PASSED / TEST FAILED.
 *
 * Config knobs:
 *   TEST_VERBOSITY=1   verbose per-access prints (-DTEST_VERBOSITY_HIGH)
 *============================================================================*/

#include "uart_stdout.h"
#include "system.h"
#include "sys_memory_map.h"
#include "sys_intr_map.h"
#include <stdio.h>
#include <stdint.h>

/* ── CMSDK APB UART register offsets (spec s5.12 register map) ────────────── */
#define CUART_DATA_OFF     0x000UL
#define CUART_STATE_OFF    0x004UL
#define CUART_CTRL_OFF     0x008UL
#define CUART_INTCLR_OFF   0x00CUL   /* read=INTSTATUS, write W1C=INTCLEAR     */
#define CUART_BAUDDIV_OFF  0x010UL

/* ── STATE bits (spec s5.12 STATE register) ────────────────────────────────── */
#define CUART_STATE_TXFULL    (1UL << 0)
#define CUART_STATE_RXFULL    (1UL << 1)
#define CUART_STATE_TXOVERRUN (1UL << 2)   /* sticky W1C via STATE write        */
#define CUART_STATE_RXOVERRUN (1UL << 3)   /* sticky W1C via STATE write        */

/* ── CTRL bits (spec s5.12 CTRL register) ──────────────────────────────────── */
#define CUART_CTRL_TX_EN     (1UL << 0)
#define CUART_CTRL_RX_EN     (1UL << 1)
#define CUART_CTRL_RXO_INTEN (1UL << 5)   /* RX overrun interrupt enable        */

/* ── INTSTATUS / INTCLEAR bits (spec s5.12 INTSTATUS register) ─────────────── */
#define CUART_INT_ALL  (0x0FUL)            /* all four interrupt bits            */
#define CUART_INT_RXO  (1UL << 3)          /* RX overrun interrupt pending       */

/* ── Minimum valid BAUDDIV (spec s5.12: BAUDDIV>=16) ──────────────────────── */
#define CUART_BAUDDIV_MIN   0x10UL          /* 16 -> 100MHz/16 = 6.25 MHz baud   */
#define CUART_BAUDDIV_MASK  0xFFFFFUL       /* BAUDDIV [19:0]                     */

/* ── GPIO1 alternate-function set register ──────────────────────────────────  */
/* GPIO_1_BASE = 0x40020000 (sys_memory_map.h); ALTFUNCSET at offset 0x018     */
/* UART0 TX/RX uses P1[1]/P1[0]; UART1 TX/RX uses P1[3]/P1[2] (spec s4.1)    */
#define GPIO1_ALTFUNCSET       (GPIO_1_BASE + 0x018UL)
#define GPIO1_UART_ALTFUNC_MASK 0x000FUL   /* P1[3:0] = UART alt-func bits      */

/* ── GIC400 register addresses (sys_memory_map.h) ──────────────────────────── */
#define GICD_BASE  GIC_DISTRIBUTOR_BASE    /* 0x01101000                         */
#define GICC_BASE  GIC_CPU_INTERFACE_BASE  /* 0x01102000                         */

#define GICD_CTLR             (GICD_BASE + 0x000UL)
#define GICD_ISENABLER_BANK2  (GICD_BASE + 0x108UL)  /* SPIs 64-95              */
#define GICD_ICENABLER_BANK2  (GICD_BASE + 0x188UL)
#define GICD_ISPENDR_BANK2    (GICD_BASE + 0x208UL)  /* SPIs 64-95              */
#define GICD_ICPENDR_BANK2    (GICD_BASE + 0x288UL)
#define GICC_CTLR             (GICC_BASE + 0x000UL)
#define GICC_PMR              (GICC_BASE + 0x004UL)

/*
 * SPI bitmasks in GICD bank-2 (bit = spi_id % 32):
 *   UART0_RX_OVR_INTR = 89  -> bit 89%32 = 25 -> 0x02000000
 *   UART0_COMB_INTR   = 90  -> bit 90%32 = 26 -> 0x04000000
 *   UART1_RX_OVR_INTR = 94  -> bit 94%32 = 30 -> 0x40000000
 *   UART1_COMB_INTR   = 95  -> bit 95%32 = 31 -> 0x80000000
 */
#define SPI_BIT(id)          (1UL << ((id) % 32))
#define SPI_UART0_RXO_BIT    SPI_BIT(UART0_RX_OVR_INTR)    /* 0x02000000       */
#define SPI_UART0_COMB_BIT   SPI_BIT(UART0_COMB_INTR)       /* 0x04000000       */
#define SPI_UART1_RXO_BIT    SPI_BIT(UART1_RX_OVR_INTR)    /* 0x40000000       */
#define SPI_UART1_COMB_BIT   SPI_BIT(UART1_COMB_INTR)       /* 0x80000000       */
#define GIC_RXO_ENABLE_MASK  (SPI_UART0_RXO_BIT | SPI_UART0_COMB_BIT | \
                               SPI_UART1_RXO_BIT | SPI_UART1_COMB_BIT)

/* ── Polling bounds ─────────────────────────────────────────────────────────── */
/* BAUDDIV=16: 10-bit UART frame = 160 SYS_CLK cycles.
 * Each wait_until iteration ~5-15 cycles (APB rd + DSB).
 * WAIT_ITERS_RX : wait for RXFULL=1 after byte 1 (arrives in ~160 cycles)
 * WAIT_ITERS_OVR: wait for RXOVERRUN after byte 2
 * WAIT_ITERS_GIC: GIC SPI pending propagation delay                             */
#define WAIT_ITERS_RX   50000UL
#define WAIT_ITERS_OVR  50000UL
#define WAIT_ITERS_GIC  10000UL

/* ── Register accessors ─────────────────────────────────────────────────────── */
static inline uint32_t rd32(unsigned long a)
{ uint32_t v; __asm__ volatile("ldr %w0,[%1]":"=r"(v):"r"(a):"memory"); return v; }

static inline void wr32(unsigned long a, uint32_t v)
{ __asm__ volatile("str %w0,[%1]"::"r"(v),"r"(a):"memory");
  __asm__ volatile("dsb sy":::"memory"); }

/* check_eq: spec-derived expectation check; returns 1 on failure */
static int check_eq(const char *vid, const char *desc,
                    uint32_t expected, uint32_t got)
{
    if (expected != got) {
        printf("[%s] %s: expected 0x%x got 0x%x\n", vid, desc, expected, got);
        return 1;
    }
#ifdef TEST_VERBOSITY_HIGH
    printf("[%s] %s: OK (0x%x)\n", vid, desc, got);
#endif
    return 0;
}

/* wait_until: poll addr & mask == expect; returns 1 if found, 0 if timeout */
static int wait_until(unsigned long addr, uint32_t mask, uint32_t expect,
                      unsigned long max_iters)
{
    unsigned long i;
    for (i = 0; i < max_iters; i++)
        if ((rd32(addr) & mask) == expect) return 1;
    return 0;
}

/* ── GIC state (saved before test; restored after) ─────────────────────────── */
static uint32_t g_save_gicd_ctlr;
static uint32_t g_save_gicd_isenabler2;
static uint32_t g_save_gicc_ctlr;
static uint32_t g_save_gicc_pmr;

static void gic_setup(void)
{
    g_save_gicd_ctlr       = rd32(GICD_CTLR);
    g_save_gicd_isenabler2 = rd32(GICD_ISENABLER_BANK2);
    g_save_gicc_ctlr       = rd32(GICC_CTLR);
    g_save_gicc_pmr        = rd32(GICC_PMR);

    wr32(GICD_CTLR,            1UL);
    wr32(GICD_ISENABLER_BANK2, GIC_RXO_ENABLE_MASK);
    wr32(GICC_PMR,             0xFFUL);
    wr32(GICC_CTLR,            1UL);
}

static void gic_restore(void)
{
    /* Clear pending state for the SPIs we may have set */
    wr32(GICD_ICPENDR_BANK2,   GIC_RXO_ENABLE_MASK);
    /* Restore enable state: first disable what we added, then restore saved */
    wr32(GICD_ICENABLER_BANK2, GIC_RXO_ENABLE_MASK);
    wr32(GICD_ISENABLER_BANK2, g_save_gicd_isenabler2);
    wr32(GICC_CTLR,            g_save_gicc_ctlr);
    wr32(GICC_PMR,             g_save_gicc_pmr);
    wr32(GICD_CTLR,            g_save_gicd_ctlr);
}

/* ── uart_quiesce: disable UART and clear all sticky/interrupt flags ────────── */
static void uart_quiesce(unsigned long base)
{
    wr32(base + CUART_CTRL_OFF,   0x00UL);
    wr32(base + CUART_STATE_OFF,  CUART_STATE_TXOVERRUN | CUART_STATE_RXOVERRUN);
    wr32(base + CUART_INTCLR_OFF, CUART_INT_ALL);
    /* Drain any stale RX byte to clear RXFULL */
    if (rd32(base + CUART_STATE_OFF) & CUART_STATE_RXFULL)
        (void)rd32(base + CUART_DATA_OFF);
}

/*=============================================================================
 * test_rxo  --  RX overrun sub-test for one TX/RX UART pair
 *
 * tx_base    : base address of the UART whose TX pad is wired to rx_base RX
 * rx_base    : base address of the UART whose RX pad receives from tx_base TX
 * rxo_spi    : GIC SPI ID for rx_base's RX overrun interrupt (89 or 94)
 * rxo_spi_bit: bitmask of rxo_spi in GICD_ISPENDR_BANK2
 * tx_name    : short human label for error messages (e.g. "UART0")
 * rx_name    : short human label for error messages (e.g. "UART1")
 *
 * Checks exercised (vplan MEGASOC-CUART-003):
 *   (1) rxo_prerequisite         : loopback byte 1 arrives (RXFULL=1)
 *   (2) rxoverrun_state3_asserts  : STATE.RXOVERRUN=1 after byte 2 while RXFULL=1
 *   (3) rxo_intstatus_bit3_co_sets: INTSTATUS.RXO_INT=1 (RXO_INTEN=1 in CTRL)
 *   (4) rxo_inten_routes_spi      : GIC SPI pending
 *   (5) state_w1c_clears_rxoverrun: W1C STATE[3]; STATE.RXOVERRUN=0
 *   (6) rxo_intstatus_w1c_clears  : W1C INTSTATUS[3]; INTSTATUS.RXO_INT=0
 *   (7) spi_deasserts_after_intclr: GIC SPI not pending after INTCLEAR
 *
 * Returns number of failures.
 *============================================================================*/
static int test_rxo(unsigned long tx_base,
                    unsigned long rx_base,
                    uint32_t      rxo_spi,
                    uint32_t      rxo_spi_bit,
                    const char   *tx_name,
                    const char   *rx_name)
{
    const char *V = "MEGASOC-CUART-003";
    int      errors = 0;
    int      ok;
    uint32_t got;

    printf("[%s] RX overrun sub-test: %s TX -> %s RX (SPI %u)\n",
           V, tx_name, rx_name, (unsigned)rxo_spi);

    /* Save UART registers (both UARTs may be in use; save before reprogramming) */
    uint32_t save_tx_ctrl    = rd32(tx_base + CUART_CTRL_OFF);
    uint32_t save_tx_bauddiv = rd32(tx_base + CUART_BAUDDIV_OFF) & CUART_BAUDDIV_MASK;
    uint32_t save_rx_ctrl    = rd32(rx_base + CUART_CTRL_OFF);
    uint32_t save_rx_bauddiv = rd32(rx_base + CUART_BAUDDIV_OFF) & CUART_BAUDDIV_MASK;

    /* Quiesce both UARTs and clear any stale GIC pending state */
    uart_quiesce(tx_base);
    uart_quiesce(rx_base);
    wr32(GICD_ICPENDR_BANK2, rxo_spi_bit);   /* clear any pre-existing SPI pending */

    /* Configure BAUDDIV=16 and enable:
     *   TX UART: TX_EN only (no RX, no interrupt enables)
     *   RX UART: RX_EN + RXO_INTEN (enables INTSTATUS[3] and GIC SPI on RXOVERRUN)
     * Per spec s5.12: BAUDDIV must be written before enabling CTRL. */
    wr32(tx_base + CUART_BAUDDIV_OFF, CUART_BAUDDIV_MIN);
    wr32(rx_base + CUART_BAUDDIV_OFF, CUART_BAUDDIV_MIN);
    wr32(tx_base + CUART_CTRL_OFF,    CUART_CTRL_TX_EN);
    wr32(rx_base + CUART_CTRL_OFF,    CUART_CTRL_RX_EN | CUART_CTRL_RXO_INTEN);

    /* ------------------------------------------------------------------
     * Check (1): Send byte 1; poll RX UART RXFULL=1 to confirm loopback
     *            before attempting the overrun (prerequisite).
     *            BAUDDIV=16 -> 10-bit frame takes 160 SYS_CLK cycles.
     * ------------------------------------------------------------------ */
    wr32(tx_base + CUART_DATA_OFF, 0x42UL);   /* byte 1: 'B' */

    ok = wait_until(rx_base + CUART_STATE_OFF,
                    CUART_STATE_RXFULL, CUART_STATE_RXFULL, WAIT_ITERS_RX);
    if (!ok) {
        printf("[%s] FAIL rxo_prerequisite: %s RXFULL never set after byte 1 "
               "(pad loopback not working; timeout=%lu iters)\n",
               V, rx_name, (unsigned long)WAIT_ITERS_RX);
        errors++;
        /* Cannot test RXOVERRUN without loopback; restore and bail */
        uart_quiesce(tx_base);
        uart_quiesce(rx_base);
        wr32(tx_base + CUART_BAUDDIV_OFF, save_tx_bauddiv ? save_tx_bauddiv : CUART_BAUDDIV_MIN);
        wr32(rx_base + CUART_BAUDDIV_OFF, save_rx_bauddiv ? save_rx_bauddiv : CUART_BAUDDIV_MIN);
        wr32(tx_base + CUART_CTRL_OFF,    save_tx_ctrl);
        wr32(rx_base + CUART_CTRL_OFF,    save_rx_ctrl);
        printf("[%s] %s TX -> %s RX sub-test: ABORTED (loopback prerequisite failed)\n",
               V, tx_name, rx_name);
        return errors;
    }
#ifdef TEST_VERBOSITY_HIGH
    printf("[%s] rxo_prerequisite: %s RXFULL=1 after byte 1 (loopback confirmed)\n",
           V, rx_name);
#endif

    /* ------------------------------------------------------------------
     * Check (2): Send byte 2 WITHOUT reading rx_base DATA (RXFULL=1 still
     *            set). When byte 2 arrives, RXFULL=1 -> RXOVERRUN latches
     *            (sticky W1C, spec s5.12 property 3).
     * ------------------------------------------------------------------ */
    wr32(tx_base + CUART_DATA_OFF, 0x43UL);   /* byte 2: 'C'; RXFULL already=1 */

    /* Poll STATE.RXOVERRUN=1 (rxoverrun_state3_asserts_on_second_rx) */
    ok = wait_until(rx_base + CUART_STATE_OFF,
                    CUART_STATE_RXOVERRUN, CUART_STATE_RXOVERRUN, WAIT_ITERS_OVR);
    errors += check_eq(V,
        "rxoverrun_state3_asserts_on_second_rx: STATE.RXOVERRUN=1 when second byte arrives while RXFULL=1",
        1UL, (uint32_t)ok);

    /* ------------------------------------------------------------------
     * Check (3): INTSTATUS[3] (RXO_INT) must be 1 because RXO_INTEN=1
     *            (spec s5.12 CTRL[5]=RXO_INTEN -> INTSTATUS[3] on RXOVERRUN).
     * ------------------------------------------------------------------ */
    ok = wait_until(rx_base + CUART_INTCLR_OFF,
                    CUART_INT_RXO, CUART_INT_RXO, WAIT_ITERS_OVR);
    errors += check_eq(V,
        "rxo_intstatus_bit3_co_sets: INTSTATUS.RXO_INT=1 with RXO_INTEN=1 in CTRL",
        1UL, (uint32_t)ok);

    /* ------------------------------------------------------------------
     * Check (4): GIC SPI for this RX UART's overrun must be pending
     *            (rxo_inten_routes_spiXX: RXO_INTEN gates the SPI path).
     * ------------------------------------------------------------------ */
    ok = wait_until(GICD_ISPENDR_BANK2, rxo_spi_bit, rxo_spi_bit, WAIT_ITERS_GIC);
    errors += check_eq(V,
        "rxo_inten_routes_spi: GIC SPI pending after RXOVERRUN with RXO_INTEN=1",
        1UL, (uint32_t)ok);

    /* ------------------------------------------------------------------
     * Check (5): W1C STATE.RXOVERRUN via STATE write.
     *            Per spec s5.12: "cleared by writing STATE directly".
     *            STATE[3]=1 clears the RXOVERRUN sticky flag.
     * ------------------------------------------------------------------ */
    wr32(rx_base + CUART_STATE_OFF, CUART_STATE_RXOVERRUN);

    got = rd32(rx_base + CUART_STATE_OFF) & CUART_STATE_RXOVERRUN;
    errors += check_eq(V,
        "state_w1c_clears_rxoverrun: STATE.RXOVERRUN=0 after writing STATE[3]=1",
        0UL, got);

    /* Observe INTSTATUS after STATE W1C (characterization: may or may not
     * auto-clear depending on RTL; INTSTATUS W1C is the definitive clear below) */
    got = rd32(rx_base + CUART_INTCLR_OFF) & CUART_INT_RXO;
#ifdef TEST_VERBOSITY_HIGH
    printf("[%s] After STATE W1C: INTSTATUS.RXO_INT=0x%x "
           "(characterization; independent W1C expected)\n", V, (unsigned)got);
#endif

    /* ------------------------------------------------------------------
     * Check (6): W1C INTSTATUS.RXO_INT via INTCLEAR write (independent of
     *            STATE W1C; spec s5.12 INTSTATUS: "write 1 to bit[n] clears
     *            that interrupt flag").
     * ------------------------------------------------------------------ */
    wr32(rx_base + CUART_INTCLR_OFF, CUART_INT_RXO);

    got = rd32(rx_base + CUART_INTCLR_OFF) & CUART_INT_RXO;
    errors += check_eq(V,
        "rxo_intstatus_w1c_clears_independently: INTSTATUS.RXO_INT=0 after INTCLEAR W1C",
        0UL, got);

    /* ------------------------------------------------------------------
     * Check (7): GIC SPI must de-assert after INTSTATUS is cleared.
     * ------------------------------------------------------------------ */
    ok = wait_until(GICD_ISPENDR_BANK2, rxo_spi_bit, 0UL, WAIT_ITERS_GIC);
    errors += check_eq(V,
        "spi_deasserts_after_intclear_w1c: GIC SPI not pending after INTCLEAR W1C",
        1UL, (uint32_t)ok);

    /* STATE.RXOVERRUN must remain 0 (W1C from step 5; must not spontaneously reassert) */
    got = rd32(rx_base + CUART_STATE_OFF) & CUART_STATE_RXOVERRUN;
    errors += check_eq(V,
        "rxoverrun_no_spurious_reassert: STATE.RXOVERRUN=0 remains cleared",
        0UL, got);

    /* ------------------------------------------------------------------
     * Cleanup: drain unread byte 1 (RXFULL=1; we never read DATA),
     * quiesce both UARTs, restore saved state.
     * ------------------------------------------------------------------ */
    if (rd32(rx_base + CUART_STATE_OFF) & CUART_STATE_RXFULL)
        (void)rd32(rx_base + CUART_DATA_OFF);

    uart_quiesce(tx_base);
    uart_quiesce(rx_base);
    /* Restore BAUDDIV before re-enabling CTRL (spec s5.12 ordering) */
    if (save_tx_bauddiv) wr32(tx_base + CUART_BAUDDIV_OFF, save_tx_bauddiv);
    if (save_rx_bauddiv) wr32(rx_base + CUART_BAUDDIV_OFF, save_rx_bauddiv);
    wr32(tx_base + CUART_CTRL_OFF, save_tx_ctrl);
    wr32(rx_base + CUART_CTRL_OFF, save_rx_ctrl);

    printf("[%s] %s TX -> %s RX sub-test: errors=%d\n",
           V, tx_name, rx_name, errors);
    return errors;
}

/*=============================================================================
 * main
 *============================================================================*/
int main(void)
{
    int errors = 0;

    UartStdOutInit();

    printf("== MEGASOC-CUART-003: CMSDK APB UART RX overrun + W1C test ==\n");
    printf("   (cross-UART pad loopback: P1[1]<->P1[2] and P1[3]<->P1[0])\n");
    printf("spec_ref: megasoc_spec.md s5.12 property 3\n");

    /* Activate GPIO1 alternate-function mux for P1[0:3]:
     * megasoc_chip.v routes UART0 TX/RX to P1[1]/P1[0] and UART1 TX/RX
     * to P1[3]/P1[2] via GPIO1 ALTFUNC. ALTFUNCSET is write-to-set (additive;
     * harmless if bits already set by system init). */
    wr32(GPIO1_ALTFUNCSET, GPIO1_UART_ALTFUNC_MASK);

    /* GIC setup: enable RXO SPIs for both UARTs. PSTATE.I never unmasked
     * (polling-only test; no IRQ vector table required). */
    gic_setup();

    /* -----------------------------------------------------------------
     * Sub-test A: UART0 TX (P1[1]) -> UART1 RX (P1[2]) via tran loopback.
     * Overrun SPI: UART1_RX_OVR_INTR=94 (bit 30 in GICD bank 2).
     * ----------------------------------------------------------------- */
    printf("\n[MEGASOC-CUART-003] Sub-test A: UART0 TX -> UART1 RX overrun\n");
    errors += test_rxo(SYS_UART0_BASE, SYS_UART1_BASE,
                       UART1_RX_OVR_INTR, SPI_UART1_RXO_BIT,
                       "UART0", "UART1");

    /* -----------------------------------------------------------------
     * Sub-test B: UART1 TX (P1[3]) -> UART0 RX (P1[0]) via tran loopback.
     * Overrun SPI: UART0_RX_OVR_INTR=89 (bit 25 in GICD bank 2).
     * ----------------------------------------------------------------- */
    printf("\n[MEGASOC-CUART-003] Sub-test B: UART1 TX -> UART0 RX overrun\n");
    errors += test_rxo(SYS_UART1_BASE, SYS_UART0_BASE,
                       UART0_RX_OVR_INTR, SPI_UART0_RXO_BIT,
                       "UART1", "UART0");

    /* -----------------------------------------------------------------
     * TX overrun note: STATE[2] TXOVERRUN is not driven by this test.
     * It is covered by cmsdk_uart_overrun_w1c_tests (3rd DATA write while
     * TXFULL=1; see header). Print-only lines, no effect on errors.
     * ----------------------------------------------------------------- */
    printf("\n[MEGASOC-CUART-003] NOTE: TX overrun not driven here; covered by cmsdk_uart_overrun_w1c_tests\n");
    printf("[MEGASOC-CUART-003]   txoverrun_state2_asserts_when_txfull: see cmsdk_uart_overrun_w1c_tests\n");
    printf("[MEGASOC-CUART-003]   state_w1c_clears_txoverrun:           see cmsdk_uart_overrun_w1c_tests\n");

    /* Restore GIC state */
    gic_restore();

    printf("\nTotal number of cmsdk_uart_rxoverrun errors: %d\n", errors);
    if (errors == 0) {
        printf("TEST PASSED\n");
        TEST_PASS();
    } else {
        printf("TEST FAILED\n");
        TEST_FAIL();
    }
    while (1) { }
}
