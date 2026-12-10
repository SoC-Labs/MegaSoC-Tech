//==============================================================================
// usrt0_common.h -- batch-B helpers for the MegaSoC USRT 8-path tests (USRT0
//                   console side, resets, clock, pads), written 2026-11-25 by
//                   test-agent. Include AFTER usrt_common.h (batch A, copied
//                   unchanged into every usrt* test directory).
//
// Source of every rule: verif/spec/megasoc_spec.md 5.15.2 ("What software does
// today": UartStdOutInit BAUDDIV=3 CTRL=0x03, UartEndSimulation byte 0x04),
// 5.15.4 (USRT0 shares EXTIO ch0 with the ADP), 5.15.5 (SPI 76-80), 5.15.9 and
// BENCH.md "USRT bench support" (ch0 keeps the EOF sink: byte 0x04 on USRT0 TX
// ends the simulation). USRT/ADP/EXTIO are black boxes; no RTL read.
//
// USRT0 console rules applied by every batch-B test:
//  - byte 0x04 is never written to USRT0 DATA (tx0() refuses it);
//  - before USRT0 CTRL/BAUDDIV is changed the console is drained (u0_idle());
//  - USRT0 is restored to BAUDDIV=3, CTRL=0x03 (u0_restore()) before the next
//    printf, with no printf in between, and the restore is read back.
// printf is c_print (system.h): unbuffered, one UartPutc per character, lines
// cut at 159 characters, so every printf here stays short.
//==============================================================================
#ifndef USRT0_COMMON_H
#define USRT0_COMMON_H

#include "usrt_common.h"

#define U0_CON_CTRL     0x03u        // uart_stdout.c UartStdOutInit (spec 5.15.2)
#define U0_CON_BAUD     0x3u
#define EOS_BYTE        0x04u        // ch0 end-of-simulation byte, never sent
#define U0_SPI_MASK     0x0001F000u  // SPIs 76..80 in GICD bank 2 (ids 64..95)
#define CON_SETTLE      20000u       // 200 us: console bytes leave ADP + EXTIO

static inline uint32_t gic_u0_pend(void)   // SPIs 76..80 pending bits (bank 2)
{ return rd32(GICD_BASE + GICD_ISPENDR_OFF + 8ul) & U0_SPI_MASK; }
static inline void gic_u0_clear_all(void)
{
  unsigned id;
  for (id = 76u; id <= 80u; id++) {
    gicd_set(GICD_ICENABLER_OFF, id);
    gicd_set(GICD_ICPENDR_OFF, id);
    gicd_set(GICD_ICACTIVER_OFF, id);
  }
}

// Console quiet: USRT0 TXFULL=0 (bounded) then a settle time so the bytes in
// flight in the ADP/EXTIO path are out. Returns 1 if TXFULL cleared.
static inline int u0_idle(void)
{
  int ok = u_wait(0, U_STATE, ST_TXFULL, 0u, TX_WAIT);
  delay_cyc(CON_SETTLE);
  return ok;
}

// Console back to the boot programming; overrun and interrupt status cleared.
// Returns 1 if CTRL[6:0]=0x03 and BAUDDIV[19:0]=3 read back.
static inline int u0_restore(void)
{
  u_wr(0, U_BAUD, U0_CON_BAUD);
  u_wr(0, U_CTRL, U0_CON_CTRL);
  u_wr(0, U_STATE, ST_TXO | ST_RXO);
  u_wr(0, U_INT, IS_MASK);
  return ((u_rd(0, U_CTRL) & CT_MASK) == U0_CON_CTRL) &&
         ((u_rd(0, U_BAUD) & BAUD_MASK) == U0_CON_BAUD);
}

// One byte straight into USRT0 DATA after TXFULL=0 (bounded). 0x04 refused.
static inline int tx0(uint32_t b)
{
  if ((b & 0xFFu) == EOS_BYTE) return 0;
  if (!u_wait(0, U_STATE, ST_TXFULL, 0u, TX_WAIT)) return 0;
  u_wr(0, U_DATA, b & 0xFFu);
  return 1;
}
// String via tx0(); returns the number of bytes written.
static inline int u0_puts(const char *s)
{
  int n = 0;
  while (*s) { if (!tx0((uint8_t)*s++)) break; n++; }
  return n;
}

// Data-cache maintenance for words shared with the ADP (AHB manager, not
// coherent) or kept across a warm reset (SRAM contents survive SW/WDOG reset,
// spec 6.2 / sram_warm_reset_retention_tests).
static inline void dc_civac(unsigned long a) { __asm__ volatile ("dc civac, %0" : : "r"(a) : "memory"); }
static inline void dc_cvac(unsigned long a)  { __asm__ volatile ("dc cvac, %0" : : "r"(a) : "memory"); }
static inline void dsb_sy(void)              { __asm__ volatile ("dsb sy" ::: "memory"); }
static inline uint32_t mem_rd(unsigned long a) { dc_civac(a); dsb_sy(); return rd32(a); }
static inline void mem_wr(unsigned long a, uint32_t v) { wr32(a, v); dc_cvac(a); dsb_sy(); }

#endif
