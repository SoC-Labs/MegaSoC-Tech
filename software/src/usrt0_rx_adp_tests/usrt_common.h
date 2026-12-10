//==============================================================================
// usrt_common.h -- shared helpers for the MegaSoC USRT 8-path tests, batch A
//                  (USRT1 + interrupts), written 2026-11-25 by test-agent.
//
// Source of every expectation: verif/spec/megasoc_spec.md 5.15.1-5.15.9 and
// 11 A34-A41, verif/spec/megasoc_interface_contract.yaml usrt_programmers_model,
// verif/vplan/megasoc_vplan.yaml MEGASOC-USRT-0xx / MEGASOC-IRQ-005, and
// verif/testbench/megasoc/BENCH.md "USRT bench support" (G1 RX stim, G2 ch1
// stall, ch1 raw sink). The USRT (SoCDebug socdebug_usrt_control), the ADP
// controller and the EXTIO initiator are BLACK BOXES: no RTL was read; only
// software-visible registers, GIC state and the bench logs are used.
//
// Register model = CMSDK APB UART layout under assumption U-A (spec 5.15.2):
//   DATA 0x000, STATE 0x004, CTRL 0x008, INTSTATUS/INTCLEAR 0x00C, BAUDDIV 0x010.
// USRT0 = 0x4000_3000 (console, never reconfigured in batch A, never sent 0x04),
// USRT1 = 0x4000_4000 (EXTIO channel 1, free data channel).
// PCLK = SYS_CLK = 100 MHz (spec 1 clock table); TIMER1 counts PCLK and is the
// time base of every bounded wait (restored at the end).
//
// Output conventions (every test):
//   <TAG>: RESULT=PASS|FAIL|NA [<vplan id>] <property> exp 0x.. got 0x..
//   USRT_REC: <vplan id> key=value ...   (recorded, never asserted)
// and the test ends with TEST_PASS() / TEST_FAIL() ("** TEST PASSED **" /
// "** TEST FAILED **").
//
// The same file is copied into every usrt_* test directory (each directory is
// self-contained, like the cmsdk_uart_* tests).
//==============================================================================
#ifndef USRT_COMMON_H
#define USRT_COMMON_H

#include <stdio.h>
#include <stdint.h>
#include "sys_memory_map.h"

// ---- register model (spec 5.15.2, U-A) ---------------------------------------
#define U_DATA      0x000UL
#define U_STATE     0x004UL
#define U_CTRL      0x008UL
#define U_INT       0x00CUL   // INTSTATUS (read) / INTCLEAR (write 1 to clear)
#define U_BAUD      0x010UL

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
#define BAUD_USE    0x10u     // value existing USRT1 tests use; TX works with it (spec 5.15.2)

#define U0_BASE     SYS_USRT0_BASE
#define U1_BASE     SYS_USRT1_BASE
#define U_BASE(i)   ((i) ? U1_BASE : U0_BASE)
#define U_NAME(i)   ((i) ? "U1" : "U0")

// GIC SPI ids (spec 5.15.5; sys_intr_map.h:74-84)
#define U_SPI_TX(i)    (76u + 5u * (unsigned)(i))
#define U_SPI_RX(i)    (77u + 5u * (unsigned)(i))
#define U_SPI_TXO(i)   (78u + 5u * (unsigned)(i))
#define U_SPI_RXO(i)   (79u + 5u * (unsigned)(i))
#define U_SPI_COMB(i)  (80u + 5u * (unsigned)(i))
#define U1_SPI_MASK    0x003E0000u   // SPIs 81..85 in GICD bank 2 (ids 64..95)

// Bench conventions (BENCH.md USRT bench support; manifest run lines)
#define RX_TRIG     0xA5u     // +USRT1_RX_TRIGGER=A5 (one RX byte per accepted 0xA5, +USRT1_RX_BURST=1)
#define STALL_TRIG  0xC3u     // +EXTIO_CH1_STALL_TRIGGER=C3 (+EXTIO_CH1_STALL_CYCLES=20000 = 80 us)

// Bounds in PCLK cycles (100 MHz). One APB access from the A53 is ~1 us in
// this bench (smoke run 2), so the iteration bound in wait_reg is loose.
#define TX_WAIT     400000u   // 4 ms: far above one 80 us ch1 stall
#define RX_WAIT     400000u   // 4 ms for one triggered RX byte
#define SETTLE      5000u     // 50 us: let a 2nd/3rd byte arrive or be held off

// ---- raw accessors ------------------------------------------------------------
static inline uint32_t rd32(unsigned long a)
{ uint32_t v; __asm__ volatile ("ldr %w0, [%1]" : "=r"(v) : "r"(a) : "memory"); return v; }
static inline void wr32(unsigned long a, uint32_t v)
{ __asm__ volatile ("str %w0, [%1]" : : "r"(v), "r"(a) : "memory");
  __asm__ volatile ("dsb sy" ::: "memory"); }
static inline uint32_t u_rd(int i, unsigned long off) { return rd32(U_BASE(i) + off); }
static inline void u_wr(int i, unsigned long off, uint32_t v) { wr32(U_BASE(i) + off, v); }
static inline uint64_t read_daif(void)
{ uint64_t v; __asm__ volatile ("mrs %0, daif" : "=r"(v) :: "memory"); return v; }

// ---- TIMER1 time base (CMSDK timer, counts PCLK) ------------------------------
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
static inline int u_wait(int i, unsigned long off, uint32_t mask, uint32_t exp, uint32_t max_cyc)
{ return wait_reg(U_BASE(i) + off, mask, exp, max_cyc); }

// ---- GIC distributor / CPU interface helpers -----------------------------------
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
static inline uint32_t gic_u1_pend(void)   // SPIs 81..85 pending bits (bank 2)
{ return rd32(GICD_BASE + GICD_ISPENDR_OFF + 8ul) & U1_SPI_MASK; }
static inline int spi_pend_wait(unsigned int id, uint32_t exp, uint32_t max_cyc)
{ return wait_reg(gicd_addr(GICD_ISPENDR_OFF, id), 1u << (id % 32u), exp ? (1u << (id % 32u)) : 0u, max_cyc); }
static inline void gic_u1_clear_all(void)
{
  unsigned id;
  for (id = 81u; id <= 85u; id++) {
    gicd_set(GICD_ICENABLER_OFF, id);
    gicd_set(GICD_ICPENDR_OFF, id);
    gicd_set(GICD_ICACTIVER_OFF, id);
  }
}

// ---- checking / recording ----------------------------------------------------------
static const char *g_tag = "MEGASOC_USRT";
static int g_errors;

// One RESULT line per checked property; vplan id in every line.
static inline int ck(const char *vid, const char *what, unsigned long long exp, unsigned long long got)
{
  int bad = (exp != got);
  printf("%s: RESULT=%s [%s] %s exp 0x%llx got 0x%llx\n", g_tag, bad ? "FAIL" : "PASS", vid, what, exp, got);
  if (bad) g_errors++;
  return bad;
}
// Outcome-dependent property that the observed (allowed) outcome makes not
// applicable; never counted as an error. The reason goes into a USRT_REC line.
static inline void na(const char *vid, const char *what)
{
  printf("%s: RESULT=NA [%s] %s\n", g_tag, vid, what);
}
// Fatal precondition failure: counted, dependent phases are skipped.
static inline void fail(const char *vid, const char *what)
{
  printf("%s: RESULT=FAIL [%s] %s\n", g_tag, vid, what);
  g_errors++;
}

// ---- CPU abort counter (overrides the weak abort_handler in system.c) ------------
// vect_64.s sync_abort_handler returns past the faulting instruction, so an
// access that ends in PSLVERR -> abort is counted and the test continues.
static volatile int g_abort_count;
void abort_handler(void) { g_abort_count++; }

// ---- USRT1 helpers -----------------------------------------------------------------
// Disable, clear overrun and interrupt status, drop an unread RX byte (DATA is
// only read when RXFULL=1: read value with RXFULL=0 is unknown, A37).
static inline void u1_quiesce(void)
{
  int k;
  u_wr(1, U_CTRL, 0u);
  for (k = 0; k < 4; k++) {
    u_wr(1, U_STATE, ST_TXO | ST_RXO);
    u_wr(1, U_INT, IS_MASK);
    if (!(u_rd(1, U_STATE) & ST_RXFULL)) break;
    (void)u_rd(1, U_DATA);
  }
}
// Write one byte to USRT1 DATA after TXFULL=0 (bounded). Returns 1 on success.
static inline int tx1(uint32_t b)
{
  if (!u_wait(1, U_STATE, ST_TXFULL, 0u, TX_WAIT)) return 0;
  u_wr(1, U_DATA, b & 0xFFu);
  return 1;
}
// Read USRT1 bytes while they keep arriving: each must show RXFULL=1 within
// 'settle' PCLK. Returns the number of bytes stored (at most max).
static inline int u1_drain(uint8_t *buf, int max, uint32_t settle)
{
  int n = 0;
  while (n < max) {
    if (!u_wait(1, U_STATE, ST_RXFULL, ST_RXFULL, settle)) break;
    buf[n++] = (uint8_t)(u_rd(1, U_DATA) & 0xFFu);
  }
  return n;
}

// TX-overrun stimulus under a G2 ch1 stall (spec 5.15.3 D3, A36, MEGASOC-USRT-019).
// Writes the stall trigger, waits until it has left the USRT, then writes
// base, base+1, ... reading STATE before and STATE/INTSTATUS after each write.
// The first write made while STATE.TXFULL=1 is the overrun write; it is the
// last write. Result in *r. No printf inside (console timing must not matter).
#define TXO_MAXW 8
typedef struct {
  int ok_trig;              // trigger written and left the USRT
  int n_before;             // writes accepted with TXFULL=0 before TXFULL was seen (TX depth)
  int ovr_write;            // 1 = a write was made while TXFULL=1
  uint32_t st_after[TXO_MAXW], is_after[TXO_MAXW];
  int n_writes;
} txo_t;

static inline void txo_stim(uint32_t base, txo_t *r)
{
  int k;
  r->ok_trig = 0; r->n_before = 0; r->ovr_write = 0; r->n_writes = 0;
  if (!tx1(STALL_TRIG)) return;
  if (!u_wait(1, U_STATE, ST_TXFULL, 0u, TX_WAIT)) return;
  r->ok_trig = 1;
  delay_cyc(300u);   // 3 us: trigger accepted at the bench target, stall running (80 us)
  for (k = 0; k < TXO_MAXW; k++) {
    uint32_t st_b = u_rd(1, U_STATE);
    u_wr(1, U_DATA, (base + (uint32_t)k) & 0xFFu);
    r->st_after[k] = u_rd(1, U_STATE);
    r->is_after[k] = u_rd(1, U_INT);
    r->n_writes = k + 1;
    if (st_b & ST_TXFULL) { r->ovr_write = 1; r->n_before = k; return; }
  }
  r->n_before = TXO_MAXW;
}

#endif
