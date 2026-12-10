//==============================================================================
// cuart_common.h -- shared helpers for the CMSDK APB UART (UART0/UART1) 8-path
//                   tests (CMSDK UART close-out, 2026-11-22).
//
// Written by test-agent from verif/spec/megasoc_spec.md 5.12.1-5.12.3 (TRM
// Table 4-7 register map, T1-T14, C1-C8) and the interface contract
// uart_cmsdk_programmers_model ONLY. No RTL was read. The CMSDK UART is Arm
// vendor IP: only software-visible registers, GIC state and (through the
// bench) the pads are checked.
//
// The same file is copied into every cmsdk_uart_* test directory that uses
// it (each test directory is self-contained, like its siblings).
//
// Bench facts used (BENCH.md "CMSDK UART pad checker and CUARTCOV markers"):
//   cross loopback UART0 TXD P1[1] -> UART1 RXD P1[2],
//                  UART1 TXD P1[3] -> UART0 RXD P1[0];
//   GPIO1 ALTFUNC reset default 0xFFFF routes P1[3:0] to the UARTs (this file
//   only checks it, it never writes GPIO1); P1[3:0] have weak pull-ups.
// PCLK = SYS_CLK (100 MHz): one frame = 10 x BAUDDIV PCLK.
// TIMER1 (CMSDK timer, PCLK) is the time base for bounded waits.
//==============================================================================
#ifndef CUART_COMMON_H
#define CUART_COMMON_H

#include <stdio.h>
#include <stdint.h>
#include "sys_memory_map.h"

// ---- CMSDK APB UART programmer's model (TRM Table 4-7) -----------------------
#define CU_DATA     0x000UL
#define CU_STATE    0x004UL
#define CU_CTRL     0x008UL
#define CU_INT      0x00CUL   // INTSTATUS (read) / INTCLEAR (write 1 to clear)
#define CU_BAUD     0x010UL

#define ST_TXFULL   0x1u
#define ST_RXFULL   0x2u
#define ST_TXO      0x4u
#define ST_RXO      0x8u
#define ST_MASK     0xFu

#define CT_TXEN     0x01u
#define CT_RXEN     0x02u
#define CT_TXIE     0x04u
#define CT_RXIE     0x08u
#define CT_TXOIE    0x10u
#define CT_RXOIE    0x20u
#define CT_HST      0x40u
#define CT_MASK     0x7Fu

#define IS_TX       0x1u
#define IS_RX       0x2u
#define IS_TXO      0x4u
#define IS_RXO      0x8u
#define IS_MASK     0xFu

#define BAUD_MASK   0xFFFFFu
#define BAUD_MIN    16u

#define CU0_BASE    0x40005000UL
#define CU1_BASE    0x40006000UL
#define CU_BASE(i)  ((i) ? CU1_BASE : CU0_BASE)
#define CU_PARTNER(i) ((i) ^ 1)
#define CU_NAME(i)  ((i) ? "U1" : "U0")
#define CU_LONG(i)  ((i) ? "UART1" : "UART0")

// GIC SPI ids (spec 5 rows 86-95, sys_intr_map.h:86-96)
#define CU_SPI_TX(i)   (86u + 5u * (unsigned)(i))
#define CU_SPI_RX(i)   (87u + 5u * (unsigned)(i))
#define CU_SPI_TXO(i)  (88u + 5u * (unsigned)(i))
#define CU_SPI_RXO(i)  (89u + 5u * (unsigned)(i))
#define CU_SPI_COMB(i) (90u + 5u * (unsigned)(i))
#define CU_SPI_ALL_MASK 0xFFC00000u   // SPIs 86..95 in GICD bank 2 (64..95)

#define FRAME_CYC(bd)  (10u * (uint32_t)(bd))
#define QUIET_CYC(bd)  (12u * (uint32_t)(bd) + 64u)

// ---- raw accessors ------------------------------------------------------------
static inline uint32_t rd32(unsigned long a)
{ uint32_t v; __asm__ volatile ("ldr %w0, [%1]" : "=r"(v) : "r"(a) : "memory"); return v; }
static inline void wr32(unsigned long a, uint32_t v)
{ __asm__ volatile ("str %w0, [%1]" : : "r"(v), "r"(a) : "memory");
  __asm__ volatile ("dsb sy" ::: "memory"); }
static inline uint32_t cu_rd(int i, unsigned long off) { return rd32(CU_BASE(i) + off); }
static inline void cu_wr(int i, unsigned long off, uint32_t v) { wr32(CU_BASE(i) + off, v); }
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
static inline int cu_wait(int i, unsigned long off, uint32_t mask, uint32_t exp, uint32_t max_cyc)
{ return wait_reg(CU_BASE(i) + off, mask, exp, max_cyc); }

// ---- GIC distributor helpers ---------------------------------------------------
#define GICD_BASE GIC_DISTRIBUTOR_BASE
#define GICC_BASE GIC_CPU_INTERFACE_BASE
#define GICD_CTLR_OFF        0x000UL
#define GICD_ISENABLER_OFF   0x100UL
#define GICD_ICENABLER_OFF   0x180UL
#define GICD_ISPENDR_OFF     0x200UL
#define GICD_ICPENDR_OFF     0x280UL
#define GICD_ISACTIVER_OFF   0x300UL
#define GICD_ICACTIVER_OFF   0x380UL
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
static inline uint32_t gic_uart_pend(void)   // SPIs 86..95, bank 2
{ return rd32(GICD_BASE + GICD_ISPENDR_OFF + 8ul) & CU_SPI_ALL_MASK; }
static inline int spi_pend_wait(unsigned int id, uint32_t exp, uint32_t max_cyc)
{ return wait_reg(gicd_addr(GICD_ISPENDR_OFF, id), 1u << (id % 32u), exp ? (1u << (id % 32u)) : 0u, max_cyc); }

// ---- UART helpers --------------------------------------------------------------
// Disable, clear overrun and interrupt status, drop an unread RX byte.
static inline void cu_quiesce(int i)
{
  cu_wr(i, CU_CTRL, 0u);
  cu_wr(i, CU_STATE, ST_TXO | ST_RXO);
  cu_wr(i, CU_INT, IS_MASK);
  if (cu_rd(i, CU_STATE) & ST_RXFULL) (void)cu_rd(i, CU_DATA);
  cu_wr(i, CU_STATE, ST_TXO | ST_RXO);
  cu_wr(i, CU_INT, IS_MASK);
}
// Both UARTs disabled and cleared, then the same BAUDDIV on both (written
// before any enable, TRM p.4-10).
static inline void cu_prep(uint32_t bd)
{
  cu_quiesce(0); cu_quiesce(1);
  cu_wr(0, CU_BAUD, bd); cu_wr(1, CU_BAUD, bd);
}
// TX_EN on both UARTs first, then the full CTRL values (CONN-006 note).
static inline void cu_enable(uint32_t c0, uint32_t c1)
{
  cu_wr(0, CU_CTRL, c0 & CT_TXEN); cu_wr(1, CU_CTRL, c1 & CT_TXEN);
  cu_wr(0, CU_CTRL, c0);           cu_wr(1, CU_CTRL, c1);
}
// Line idle long enough for the bench burst to end (11 bit times high).
static inline void cu_wait_quiet(uint32_t bd) { delay_cyc(QUIET_CYC(bd)); }

// GPIO1 ALTFUNC (offset 0x018 reads the current alt-func enables): P1[3:0]
// must already select the UARTs (reset default 0xFFFF). Read only.
#define GPIO1_ALTFUNC_OFF 0x018UL
static inline uint32_t cu_altfunc(void) { return rd32(GPIO_1_BASE + GPIO1_ALTFUNC_OFF) & 0xFu; }

// ---- saved UART state (CTRL/BAUDDIV of both) -----------------------------------
static uint32_t g_cu_sv_ctrl[2], g_cu_sv_baud[2];
static inline void cu_save(void)
{
  int i;
  for (i = 0; i < 2; i++) {
    g_cu_sv_ctrl[i] = cu_rd(i, CU_CTRL) & CT_MASK;
    g_cu_sv_baud[i] = cu_rd(i, CU_BAUD) & BAUD_MASK;
  }
}
static inline void cu_restore(void)
{
  int i;
  for (i = 0; i < 2; i++) {
    cu_quiesce(i);
    cu_wr(i, CU_BAUD, g_cu_sv_baud[i]);
    cu_wr(i, CU_CTRL, g_cu_sv_ctrl[i]);
  }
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
// Same, with the UART instance in the message: "[vid] U0 what: expected .."
static inline int cki(const char *vid, int i, const char *what, unsigned long long exp,
                      unsigned long long got)
{
  if (exp != got) {
    printf("[%s] %s %s: expected 0x%llx got 0x%llx\n", vid, CU_NAME(i), what, exp, got);
    return 1;
  }
#ifdef TEST_VERBOSITY_HIGH
  printf("[%s] %s %s: OK (0x%llx)\n", vid, CU_NAME(i), what, got);
#endif
  return 0;
}

#endif
