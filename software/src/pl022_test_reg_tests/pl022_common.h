//==============================================================================
// pl022_common.h -- shared helpers for the PL022 SSP (0x4000_9000) 8-path
//                   close-out tests (2026-11-22).
//
// Written by test-agent from verif/spec/megasoc_spec.md 5.5, 5.5.1-5.5.9 and
// 11 A32, the contract pl022_programmers_model, and the bench contract in
// verif/testbench/megasoc/BENCH.md "PL022 SPI responder and pad checker".
// No RTL was read. The PL022 is Arm vendor IP: only software-visible
// registers, GIC state and (through the bench) the pads are checked.
//
// The same file is copied into every pl022_*_tests directory that uses it
// (each test directory is self-contained, like the cuart_common.h tests).
// 2026-11-23: the pl022_error_tests and pl022_test_reg_tests copies carry the
// live-GIC p22_gic_level_cfg()/restore() fix (see GIC helpers); the other
// copies keep the old version (pl022_irq_handler_tests enables the GIC itself).
//
// Facts used:
//   SSPCLK = PCLK = SYS_CLK (spec 5.5.7): one SCLK period = CPSDVSR*(1+SCR)
//   PCLK. TIMER1 (CMSDK timer on PCLK) is the time base for bounded waits.
//   Pads: P1[4] SSn/FSS, P1[5] SCLK, P1[6] MOSI, P1[7] MISO (spec 5.5.3);
//   GPIO1 ALTFUNC bits 7:4 must stay 1 (reset 0xFFFF); this file only reads
//   them, it never writes GPIO1.
//   Bench responder (BENCH.md): Motorola/TI word k = ~MOSI(k-1) & mask, first
//   word after a chain reset (PL022RESP:ON, any SSPCR0 write, PRESETn low)
//   = seed & mask; Microwire response = {8'h00, ~ctrl} & mask.
//==============================================================================
#ifndef PL022_COMMON_H
#define PL022_COMMON_H

#include <stdio.h>
#include <stdint.h>
#include "sys_memory_map.h"

// ---- PL022 programmer's model (spec 5.5.2) ---------------------------------
#define P22_BASE    0x40009000UL
#define P22_CR0     0x000UL
#define P22_CR1     0x004UL
#define P22_DR      0x008UL
#define P22_SR      0x00CUL
#define P22_CPSR    0x010UL
#define P22_IMSC    0x014UL
#define P22_RIS     0x018UL
#define P22_MIS     0x01CUL
#define P22_ICR     0x020UL
#define P22_DMACR   0x024UL
#define P22_TCR     0x080UL   // test registers: only pl022_test_reg_tests writes them
#define P22_ITIP    0x084UL
#define P22_ITOP    0x088UL

#define SR_TFE  0x01u
#define SR_TNF  0x02u
#define SR_RNE  0x04u
#define SR_RFF  0x08u
#define SR_BSY  0x10u
#define SR_MASK 0x1Fu
#define SR_IDLE (SR_TFE | SR_TNF)          // 0x03: reset / quiet value

#define CR1_LBM 0x1u
#define CR1_SSE 0x2u
#define CR1_MS  0x4u
#define CR1_SOD 0x8u

#define INT_ROR 0x1u
#define INT_RT  0x2u
#define INT_RX  0x4u
#define INT_TX  0x8u

#define FRF_MOTO 0u
#define FRF_TI   1u
#define FRF_MW   2u

// SSPCR0 = SCR[15:8] SPH[7] SPO[6] FRF[5:4] DSS[3:0] (DSS = bits-1)
#define P22_CR0V(scr, sph, spo, frf, bits) \
  ((((uint32_t)(scr) & 0xFFu) << 8) | (((uint32_t)(sph) & 1u) << 7) | \
   (((uint32_t)(spo) & 1u) << 6) | (((uint32_t)(frf) & 3u) << 4) | (((uint32_t)(bits) - 1u) & 0xFu))
#define P22_MASK(bits) ((uint32_t)((1ul << (bits)) - 1ul))
#define P22_T(cps, scr) ((uint32_t)(cps) * (1u + (uint32_t)(scr)))

// GIC SPI ids (spec 5.5.5, sys_intr_map.h:101-105)
#define SPI_COMB 98u
#define SPI_RXI  99u
#define SPI_TXI  100u
#define SPI_ROR  101u
#define SPI_RTI  102u   // SSPRTINTR = receive timeout (define name says TX_TO)
#define P22_SPI_MASK (0x1Fu << (98u - 96u))   // bits 2..6 of GICD bank 3 (96..127)

// ---- raw accessors ------------------------------------------------------------
static inline uint32_t rd32(unsigned long a)
{ uint32_t v; __asm__ volatile ("ldr %w0, [%1]" : "=r"(v) : "r"(a) : "memory"); return v; }
static inline void wr32(unsigned long a, uint32_t v)
{ __asm__ volatile ("str %w0, [%1]" : : "r"(v), "r"(a) : "memory");
  __asm__ volatile ("dsb sy" ::: "memory"); }
static inline uint32_t p22_rd(unsigned long off) { return rd32(P22_BASE + off); }
static inline void p22_wr(unsigned long off, uint32_t v) { wr32(P22_BASE + off, v); }
static inline uint64_t read_daif(void)
{ uint64_t v; __asm__ volatile ("mrs %0, daif" : "=r"(v) :: "memory"); return v; }

// ---- TIMER1 time base (counts PCLK) ------------------------------------------
#define TMR_BASE   TIMER1_BASE
#define TMR_CTRL   0x00UL
#define TMR_VALUE  0x04UL
#define TMR_RELOAD 0x08UL

static uint32_t g_tmr_ctrl_sv, g_tmr_reload_sv;

static inline void tmr_start(void)
{
  g_tmr_ctrl_sv = rd32(TMR_BASE + TMR_CTRL);
  g_tmr_reload_sv = rd32(TMR_BASE + TMR_RELOAD);
  wr32(TMR_BASE + TMR_CTRL, 0u);
  wr32(TMR_BASE + TMR_RELOAD, 0xFFFFFFFFu);
  wr32(TMR_BASE + TMR_VALUE, 0xFFFFFFFFu);
  wr32(TMR_BASE + TMR_CTRL, 1u);
}
static inline void tmr_restore(void)
{
  wr32(TMR_BASE + TMR_CTRL, 0u);
  wr32(TMR_BASE + TMR_RELOAD, g_tmr_reload_sv);
  wr32(TMR_BASE + TMR_CTRL, g_tmr_ctrl_sv);
}
static inline uint32_t tmr_now(void) { return 0xFFFFFFFFu - rd32(TMR_BASE + TMR_VALUE); }

static inline void delay_cyc(uint32_t n)
{
  uint32_t t0 = tmr_now(), it = 0;
  while ((uint32_t)(tmr_now() - t0) < n && it++ < n) { }
}
// Wait until (reg & mask) == exp, at most max_cyc PCLK. Returns 1 on success.
static inline int wait_reg(unsigned long addr, uint32_t mask, uint32_t exp, uint32_t max_cyc)
{
  uint32_t t0 = tmr_now(), it = 0;
  for (;;) {
    if ((rd32(addr) & mask) == exp) return 1;
    if ((uint32_t)(tmr_now() - t0) > max_cyc || it++ > max_cyc) return 0;
  }
}

// ---- GIC helpers ---------------------------------------------------------------
#define GICD_BASE GIC_DISTRIBUTOR_BASE
#define GICC_BASE GIC_CPU_INTERFACE_BASE
#define GICD_CTLR_OFF        0x000UL
#define GICD_ISENABLER_OFF   0x100UL
#define GICD_ICENABLER_OFF   0x180UL
#define GICD_ISPENDR_OFF     0x200UL
#define GICD_ICPENDR_OFF     0x280UL
#define GICD_ISACTIVER_OFF   0x300UL
#define GICD_ICACTIVER_OFF   0x380UL
#define GICD_ICFGR_OFF       0xC00UL
#define GICC_CTLR_OFF        0x00UL
#define GICC_PMR_OFF         0x04UL
#define GICC_IAR_OFF         0x0CUL
#define GICC_EOIR_OFF        0x10UL
#define IAR_ID_MASK          0x3FFu
#define SPURIOUS_ID          1023u

static inline unsigned long gicd_addr(unsigned long off, unsigned int id)
{ return GICD_BASE + off + ((unsigned long)(id / 32u) * 4ul); }
static inline uint32_t gicd_bit(unsigned long off, unsigned int id)
{ return (rd32(gicd_addr(off, id)) >> (id % 32u)) & 1u; }
static inline void gicd_set(unsigned long off, unsigned int id)
{ wr32(gicd_addr(off, id), 1u << (id % 32u)); }
// Pending bits of SPIs 98..102 as a 5-bit value (bit0 = 98 ... bit4 = 102).
static inline uint32_t p22_gic_pend(void)
{ return (rd32(GICD_BASE + GICD_ISPENDR_OFF + 12ul) >> (98u - 96u)) & 0x1Fu; }
static inline uint32_t p22_gic_active(void)
{ return (rd32(GICD_BASE + GICD_ISACTIVER_OFF + 12ul) >> (98u - 96u)) & 0x1Fu; }
#define PEND_BIT(id) (1u << ((id) - 98u))
// Wait until the 5-bit pending view == exp (2 SYS_CLK irq_sync latency, spec 5.5.5).
static inline int p22_pend_wait(uint32_t exp, uint32_t max_cyc)
{
  uint32_t t0 = tmr_now(), it = 0;
  for (;;) {
    if (p22_gic_pend() == exp) return 1;
    if ((uint32_t)(tmr_now() - t0) > max_cyc || it++ > max_cyc) return 0;
  }
}

// GICD_ICFGRn: 2 bits per id, 16 ids per word, bit[2*(id%16)+1]=1 edge, 0 level.
// SPIs 98-102 are in word 6 (96..111). Spec 5.5.5: configure them level.
//
// GIC polling setup (fixed 2026-11-23, same as rtc_match_alarm_tests 11-14 and
// cmsdk_uart_overrun_w1c_tests): in this GIC-400 integration a disabled SPI
// (or GICD_CTLR.Enable=0, reset value) does NOT show its line level in
// GICD_ISPENDR. So p22_gic_level_cfg() makes the GIC live: GICD_CTLR.Enable=1,
// SPIs 98-102 enabled (ISENABLER3), GICC_PMR=0xFF, GICC_CTLR.Enable=1, level
// config in ICFGR6, pending/active cleared. The CALLER MUST keep PSTATE.I
// masked (disable_irq) from before p22_gic_level_cfg() until after
// p22_gic_level_restore(), so nothing is taken by the CPU and no IAR read ever
// activates an id: the pending bit then follows the level line.
// p22_gic_level_restore() disables 98-102, clears pending/active, restores
// ICFGR6, the old 98-102 enables, GICC_PMR, GICC_CTLR and GICD_CTLR.
#define P22_ICFGR_ADDR (GICD_BASE + GICD_ICFGR_OFF + 6ul * 4ul)
#define P22_ICFGR_EDGE_BITS ((1u << 5) | (1u << 7) | (1u << 9) | (1u << 11) | (1u << 13))
#define P22_ISENABLER3_ADDR (GICD_BASE + GICD_ISENABLER_OFF + 12ul)
static uint32_t g_icfgr_sv, g_gicd_ctlr_sv, g_gicc_ctlr_sv, g_gicc_pmr_sv, g_p22_en_sv;
static inline void p22_gic_level_cfg(void)
{
  unsigned int id;
  g_gicd_ctlr_sv = rd32(GICD_BASE + GICD_CTLR_OFF);
  g_gicc_ctlr_sv = rd32(GICC_BASE + GICC_CTLR_OFF);
  g_gicc_pmr_sv = rd32(GICC_BASE + GICC_PMR_OFF);
  g_p22_en_sv = rd32(P22_ISENABLER3_ADDR) & P22_SPI_MASK;
  g_icfgr_sv = rd32(P22_ICFGR_ADDR);
  for (id = 98u; id <= 102u; id++) gicd_set(GICD_ICENABLER_OFF, id);   // config while disabled
  wr32(P22_ICFGR_ADDR, g_icfgr_sv & ~P22_ICFGR_EDGE_BITS);
  for (id = 98u; id <= 102u; id++) {
    gicd_set(GICD_ICPENDR_OFF, id);
    gicd_set(GICD_ICACTIVER_OFF, id);
  }
  wr32(GICD_BASE + GICD_CTLR_OFF, g_gicd_ctlr_sv | 1u);
  for (id = 98u; id <= 102u; id++) gicd_set(GICD_ISENABLER_OFF, id);
  wr32(GICC_BASE + GICC_PMR_OFF, 0xFFu);
  wr32(GICC_BASE + GICC_CTLR_OFF, g_gicc_ctlr_sv | 1u);
}
static inline void p22_gic_level_restore(void)
{
  unsigned int id;
  for (id = 98u; id <= 102u; id++) {
    gicd_set(GICD_ICENABLER_OFF, id);
    gicd_set(GICD_ICPENDR_OFF, id);
    gicd_set(GICD_ICACTIVER_OFF, id);
  }
  wr32(P22_ICFGR_ADDR, g_icfgr_sv);
  if (g_p22_en_sv) wr32(P22_ISENABLER3_ADDR, g_p22_en_sv);
  wr32(GICC_BASE + GICC_PMR_OFF, g_gicc_pmr_sv);
  wr32(GICC_BASE + GICC_CTLR_OFF, g_gicc_ctlr_sv);
  wr32(GICD_BASE + GICD_CTLR_OFF, g_gicd_ctlr_sv);
}

// ---- checking ------------------------------------------------------------------
static inline int ck(const char *vid, const char *what, unsigned long long exp, unsigned long long got)
{
  if (exp != got) {
    printf("[%s] %s: expected 0x%llx got 0x%llx\n", vid, what, exp, got);
    return 1;
  }
#ifdef TEST_VERBOSITY_HIGH
  printf("[%s] %s: OK (0x%llx)\n", vid, what, got);
#endif
  return 0;
}

// Wait (bounded) until the 5-bit SPI 98-102 pending view == exp, then check it.
// A timeout always counts one failure (with the last value seen).
static inline int p22_pend_expect(const char *vid, const char *what, uint32_t exp, uint32_t max_cyc)
{
  int ok = p22_pend_wait(exp, max_cyc);
  uint32_t got = p22_gic_pend();
  if (!ok) {
    printf("[%s] %s: expected 0x%x got 0x%x (timeout)\n", vid, what, (unsigned)exp, (unsigned)got);
    return 1;
  }
  return ck(vid, what, exp, got);
}

// GPIO1 ALTFUNC (0x018 reads the current alt-func enables), read only.
#define GPIO1_ALTFUNC_OFF 0x018UL
static inline uint32_t p22_altfunc_7_4(void) { return (rd32(GPIO_1_BASE + GPIO1_ALTFUNC_OFF) >> 4) & 0xFu; }

// ---- PL022 helpers -------------------------------------------------------------
// SSE=0, then drain whatever is left in the RX FIFO (bounded; SSPSR read before
// every SSPDR read so the bench data model stays in step).
static inline void p22_disable_drain(void)
{
  unsigned int g;
  p22_wr(P22_CR1, 0u);
  for (g = 0; g < 20u; g++) {
    if (!(p22_rd(P22_SR) & SR_RNE)) break;
    (void)p22_rd(P22_DR);
  }
}

// Quiet SSPSR read (bench resync point): >=64 PCLK with no SSPDR access first.
static inline uint32_t p22_quiet_sr(void)
{
  delay_cyc(64u);
  return p22_rd(P22_SR) & SR_MASK;
}

// Responder model, Motorola / TI (BENCH.md): call p22_chain_reset() at every
// SSPCR0 write (and PL022RESP:ON, PRESETn); p22_chain_next(tx, bits) returns
// the word the responder sends in the frame that carries tx.
static uint32_t g_p22_seed = 0xA5C3u;
static uint32_t g_p22_prev;
static int      g_p22_first = 1;
static inline void p22_chain_reset(void) { g_p22_first = 1; }
static inline uint32_t p22_chain_next(uint32_t tx, unsigned int bits)
{
  uint32_t m = P22_MASK(bits);
  uint32_t r = g_p22_first ? (g_p22_seed & m) : (~g_p22_prev & m);
  g_p22_first = 0;
  g_p22_prev = tx & m;
  return r;
}
// Microwire: response to control word c is {8'h00, ~c} & mask (same frame).
static inline uint32_t p22_mw_resp(uint32_t ctrl, unsigned int bits)
{ return (~ctrl & 0xFFu) & P22_MASK(bits); }

// One primed transfer (spec 5.5.3 / BENCH test-agent notes): SSE=0, program
// SSPCR0/SSPCPSR, prime n (<=8) TX words, SSE=1 (|lbm), wait TFE=1 BSY=0, then
// read n RX words, each after an SSPSR read showing RNE=1. Leaves SSE=0.
// Returns a bit mask of failures: 1 no completion, 2 RX word missing,
// 4 RNE still 1 after n reads, 8 CR0/CPSR readback mismatch.
typedef struct {
  uint32_t cr0, cpsr, lbm;
  unsigned int n;
  const uint32_t *tx;
  uint32_t rx[8];
  unsigned int nrx;
  uint32_t elapsed;     // PCLK from the SSE=1 write to TFE=1 BSY=0 seen
  uint32_t cr0_rb, cpsr_rb, sr_end;
} p22_xfer_t;

static inline uint32_t p22_xfer(p22_xfer_t *x)
{
  uint32_t f = 0, t0, bits = (x->cr0 & 0xFu) + 1u, T, frame, tmo, sr;
  unsigned int i;
  T = (x->cpsr & 0xFEu) * (1u + ((x->cr0 >> 8) & 0xFFu));
  frame = (((x->cr0 >> 4) & 3u) == FRF_MW) ? (bits + 12u) : (bits + 4u);
  tmo = (uint32_t)x->n * frame * T * 2u + 40000u;
  p22_wr(P22_CR1, 0u);
  p22_wr(P22_CR0, x->cr0);
  p22_wr(P22_CPSR, x->cpsr);
  x->cr0_rb = p22_rd(P22_CR0);
  x->cpsr_rb = p22_rd(P22_CPSR);
  if ((x->cr0_rb & 0xFFFFu) != x->cr0 || (x->cpsr_rb & 0xFFu) != (x->cpsr & 0xFEu)) f |= 8u;
  for (i = 0; i < x->n && i < 8u; i++) p22_wr(P22_DR, x->tx[i]);
  t0 = tmr_now();
  p22_wr(P22_CR1, CR1_SSE | (x->lbm & CR1_LBM));
  if (!wait_reg(P22_BASE + P22_SR, SR_TFE | SR_BSY, SR_TFE, tmo)) f |= 1u;
  x->elapsed = tmr_now() - t0;
  x->nrx = 0;
  for (i = 0; i < x->n && i < 8u; i++) {
    if (!wait_reg(P22_BASE + P22_SR, SR_RNE, SR_RNE, 4u * frame * T + 2000u)) { f |= 2u; break; }
    x->rx[i] = p22_rd(P22_DR);
    x->nrx++;
  }
  sr = p22_rd(P22_SR) & SR_MASK;
  x->sr_end = sr;
  if (sr & SR_RNE) f |= 4u;
  p22_wr(P22_CR1, 0u);
  return f;
}

#endif
