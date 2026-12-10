//==============================================================================
// pl011_pad_tests.c -- MegaSoC PL011 UART pad-level 8-path checks
//                      (tc_pl011_pads)
//
// Written by test-agent from verif/spec/megasoc_spec.md 5.2 / 5.2.1 / 5.2.2,
// verif/spec/megasoc_interface_contract.yaml pl011_programmers_model and
// verif/testbench/megasoc/BENCH.md "PL011 pad checker". PL011 is a black box:
// only software-visible registers, GIC pending bits and the bench pad
// checker lines are used. UARTCR.LBE=0 everywhere: data goes out on the
// PL011_UARTTXD pad and comes back on PL011_UARTRXD through the bench loop
// (megasoc_tb.sv), the modem outputs are looped RTS->CTS, DTR->DSR,
// Out1->DCD, Out2->RI.
//
// vplan items (verif/vplan/megasoc_vplan.yaml):
//   MEGASOC-PL011-003  clock half of clock_power.
//     (a) For IBRD=1 and IBRD=8 (FBRD=0, 8N1, FEN=1) software prints
//         PL011MON:EXPECT:<ibrd>:0 and sends 0x55. The bench measures the
//         TXD bit period against PCLK and prints
//         MEGASOC_PL011_CLK: RESULT=PASS|FAIL (FAIL also prints
//         MEGASOC_PL011_ASSERT:, which fails the run). Software checks the
//         byte comes back intact.
//     (b) Receive timeout: RTIM=1, one byte received and left unread.
//         Time from "byte in RX FIFO" (RXFE 1->0) to UARTRIS.RT is measured
//         with TIMER1 (CMSDK timer, decrements once per SYS_CLK = PCLK =
//         UARTCLK, spec 1 clock table / 5.4) and reported in bit periods
//         (16*IBRD PCLK cycles). Hard check: inside a broad window
//         [RT_WIN_LO_BP, RT_WIN_HI_BP] bit periods, widened by twice the
//         measured poll cost. The A30 item 2 window (31..33 bit periods) is
//         reported as info only, because the count origin is not given by
//         the TRM. Also: UARTMIS.RT, SPI 106 and SPI 108 pend; reading the
//         byte clears RT (FIFO empty); SPI 106/108 de-pend.
//   MEGASOC-CONN-007   pad path.
//     (a) one byte (0xC3) at IBRD=8 8N1 through the pads; UARTDR read
//         returns it with bits[11:8]=0; the bench line PL011_PAD_TX must
//         show byte=0xc3 (printed hint, judged from the log).
//     (b) modem loops: for DTR, RTS, Out1, Out2 (UARTCR bits 10..13),
//         set then clear. Each step: the paired UARTFR bit (DSR 1, CTS 0,
//         DCD 2, RI 8) follows, no other modem UARTFR bit changes, the
//         matching UARTRIS modem bit (DSRM 3, CTSM 1, DCDM 2, RIM 0) sets
//         and is the only modem RIS bit set, UARTMIS shows it (IMSC bit set),
//         GIC SPI 103 (MS) and SPI 108 (combined) pend; UARTICR write-1 to
//         that bit only clears RIS/MIS and SPI 103/108 de-pend.
//         RI: the spec (5.2.2 pad row, contract interrupts_general) says
//         every change on the modem inputs raises the modem interrupt, so
//         RIM is checked on both edges like the other three.
//   MEGASOC-PL011-004  data_integrity through the pads.
//         256 byte values x 24 formats (WLEN 5..8 x parity off/even/odd x
//         STP2 0/1) at IBRD=DI_IBRD, FEN=1, in bursts of 32 (TX FIFO depth;
//         the 32-deep RX FIFO can never overrun). Every read: data masked
//         to WLEN equals the written value, UARTDR[11:8]=0, UARTRSR[3:0]=0
//         (read after UARTDR). End of each format: UARTRIS[10:7]=0,
//         RX FIFO empty. One extra format 8N1 with FEN=0 (holding register),
//         256 values one at a time. Before each format a PL011INJ:CFG line
//         keeps the bench TXD decoder in step (no SEND is issued).
//
// Interrupt observation: GICD_ISPENDR polling with PSTATE.I masked, the
// same method as MEGASOC-IRQ-010 (pl011_irq_routing_tests). No
// GICD_IPRIORITYRn / GICD_IGROUPRn access.
//
// ADP timing: the bench decodes stdout lines (ADP stream). After a command
// line software prints one short filler line (so the command's newline has
// left the 1-deep USRT holding register) and then waits ADP_SETTLE_CYC
// PCLK cycles before the stimulus. The UART is programmed and idle BEFORE
// PL011MON:EXPECT is printed, so no enable edge can be mistaken for a start
// bit; the 0x55 write is the first TXD activity after the command.
//
// Markers: UARTCOV:PL011_8PATH:<bin> (dropped by the current
// cg_uart_control_response parser; printed for a future cg_pl011_8path).
//
// Knobs (-D on APP_C_FLAGS or make command line via TEST_VERBOSITY):
//   TEST_VERBOSITY=1  verbose per-check prints
//   ADP_SETTLE_CYC    PCLK cycles after a bench command line (default 20000)
//   DI_IBRD           baud divisor for the 6144-char sweep (default 1)
// printf lines are kept short (c_print 160-byte buffer).
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "sys_memory_map.h"
#include "sys_intr_map.h"
#include "irq.h"
#include <stdio.h>
#include <stdint.h>

#ifndef ADP_SETTLE_CYC
#define ADP_SETTLE_CYC 20000u
#endif
#ifndef DI_IBRD
#define DI_IBRD 1u
#endif
#define RT_WIN_LO_BP 28u
#define RT_WIN_HI_BP 36u

#define V_CLK  "MEGASOC-PL011-003"
#define V_PAD  "MEGASOC-CONN-007"
#define V_DI   "MEGASOC-PL011-004"

// -- PL011 (contract pl011_programmers_model, block_base 0x4000A000) --------
#define UART_BASE   0x4000A000UL
#define UARTDR      0x00UL
#define UARTRSR     0x04UL   // read RSR, write ECR
#define UARTFR      0x18UL
#define UARTIBRD    0x24UL
#define UARTFBRD    0x28UL
#define UARTLCR_H   0x2CUL
#define UARTCR      0x30UL
#define UARTIFLS    0x34UL
#define UARTIMSC    0x38UL
#define UARTRIS     0x3CUL
#define UARTMIS     0x40UL
#define UARTICR     0x44UL

#define FR_CTS   (1u << 0)
#define FR_DSR   (1u << 1)
#define FR_DCD   (1u << 2)
#define FR_BUSY  (1u << 3)
#define FR_RXFE  (1u << 4)
#define FR_TXFF  (1u << 5)
#define FR_RXFF  (1u << 6)
#define FR_TXFE  (1u << 7)
#define FR_RI    (1u << 8)
#define FR_MODEM (FR_CTS | FR_DSR | FR_DCD | FR_RI)

#define CR_UARTEN (1u << 0)
#define CR_LBE    (1u << 7)
#define CR_TXE    (1u << 8)
#define CR_RXE    (1u << 9)
#define CR_DTR    (1u << 10)
#define CR_RTS    (1u << 11)
#define CR_OUT1   (1u << 12)
#define CR_OUT2   (1u << 13)
#define CR_RUN    (CR_UARTEN | CR_TXE | CR_RXE)

#define LCRH_PEN   (1u << 1)
#define LCRH_EPS   (1u << 2)
#define LCRH_STP2  (1u << 3)
#define LCRH_FEN   (1u << 4)
#define LCRH_WLEN(n) ((uint32_t)((n) - 5u) << 5)
#define LCRH_8N1_FEN (LCRH_WLEN(8) | LCRH_FEN)

#define INT_RIM  (1u << 0)
#define INT_CTSM (1u << 1)
#define INT_DCDM (1u << 2)
#define INT_DSRM (1u << 3)
#define INT_RX   (1u << 4)
#define INT_TX   (1u << 5)
#define INT_RT   (1u << 6)
#define INT_ERR  (0xFu << 7)
#define INT_MODEM 0xFu
#define INT_ALL  0x7FFu

// -- TIMER1 (CMSDK timer, spec 5.4): VALUE decrements once per SYS_CLK ------
#define TMR_BASE    TIMER1_BASE
#define TMR_CTRL    0x00UL
#define TMR_VALUE   0x04UL
#define TMR_RELOAD  0x08UL

// -- GIC-400 distributor (same offsets as pl011_irq_routing_tests.c) --------
#define GICD_BASE GIC_DISTRIBUTOR_BASE
#define GICC_BASE GIC_CPU_INTERFACE_BASE
#define GICD_CTLR_OFF        0x000UL
#define GICD_ISENABLER_OFF   0x100UL
#define GICD_ICENABLER_OFF   0x180UL
#define GICD_ISPENDR_OFF     0x200UL
#define GICD_ICPENDR_OFF     0x280UL
#define GICD_ICACTIVER_OFF   0x380UL
#define GICC_CTLR_OFF        0x00UL
#define GICC_PMR_OFF         0x04UL
#define GIC_WAIT_ITERS       200UL

static inline uint32_t rd32(unsigned long a)
{ uint32_t v; __asm__ volatile ("ldr %w0, [%1]" : "=r"(v) : "r"(a) : "memory"); return v; }
static inline void wr32(unsigned long a, uint32_t v)
{ __asm__ volatile ("str %w0, [%1]" : : "r"(v), "r"(a) : "memory");
  __asm__ volatile ("dsb sy" ::: "memory"); }
#define U(off) (UART_BASE + (off))

static int check_eq(const char *v, const char *what,
                    unsigned long long exp, unsigned long long got)
{
  if (exp != got) {
    printf("[%s] %s: expected 0x%llx got 0x%llx\n", v, what, exp, got);
    return 1;
  }
#ifdef TEST_VERBOSITY_HIGH
  printf("[%s] %s: OK (0x%llx)\n", v, what, got);
#endif
  return 0;
}

// ---------------------------------------------------------------- timer ----
static void tmr_start(void)
{
  wr32(TMR_BASE + TMR_CTRL, 0u);
  wr32(TMR_BASE + TMR_RELOAD, 0xFFFFFFFFu);
  wr32(TMR_BASE + TMR_VALUE, 0xFFFFFFFFu);
  wr32(TMR_BASE + TMR_CTRL, 1u);            // EN, no IRQ, internal clock
}
static inline uint32_t tmr_now(void)       // counts up, PCLK cycles
{ return 0xFFFFFFFFu - rd32(TMR_BASE + TMR_VALUE); }

// Waits are bounded twice: by elapsed PCLK cycles and by an iteration cap
// equal to the same number (each iteration takes several cycles), so a
// stopped timer still cannot hang the test.
static void delay_cyc(uint32_t n)
{
  uint32_t t0 = tmr_now(), it = 0;
  while ((uint32_t)(tmr_now() - t0) < n && it++ < n) { }
}
static int wait_reg(unsigned long addr, uint32_t mask, uint32_t exp, uint32_t max_cyc)
{
  uint32_t t0 = tmr_now(), it = 0;
  for (;;) {
    if ((rd32(addr) & mask) == exp) return 1;
    if ((uint32_t)(tmr_now() - t0) > max_cyc || it++ > max_cyc) return 0;
  }
}

// ------------------------------------------------------------------ GIC ----
static inline unsigned long gicd_addr(unsigned long off, unsigned int id)
{ return GICD_BASE + off + ((unsigned long)(id / 32u) * 4ul); }
static inline uint32_t gicd_bit(unsigned long off, unsigned int id)
{ return (rd32(gicd_addr(off, id)) >> (id % 32u)) & 1u; }
static inline void gicd_set(unsigned long off, unsigned int id)
{ wr32(gicd_addr(off, id), 1u << (id % 32u)); }
static uint32_t wait_pend(unsigned int id, uint32_t exp)
{
  unsigned long i;
  for (i = 0; i < GIC_WAIT_ITERS; i++)
    if (gicd_bit(GICD_ISPENDR_OFF, id) == exp) return exp;
  return exp ^ 1u;
}

static const unsigned int k_spis[] = { PL011_UARTMSINTR, PL011_UARTRTINTR, PL011_UARTINTR };
#define N_SPIS (sizeof(k_spis) / sizeof(k_spis[0]))
static uint32_t sv_en[N_SPIS];

static void gic_spis_clean_enable(void)
{
  unsigned int i;
  for (i = 0; i < N_SPIS; i++) {
    sv_en[i] = gicd_bit(GICD_ISENABLER_OFF, k_spis[i]);
    gicd_set(GICD_ICENABLER_OFF, k_spis[i]);
    gicd_set(GICD_ICPENDR_OFF,   k_spis[i]);
    gicd_set(GICD_ICACTIVER_OFF, k_spis[i]);
    gicd_set(GICD_ISENABLER_OFF, k_spis[i]);
  }
}
static void gic_spis_restore(void)
{
  unsigned int i;
  for (i = 0; i < N_SPIS; i++) {
    gicd_set(GICD_ICENABLER_OFF, k_spis[i]);
    gicd_set(GICD_ICPENDR_OFF,   k_spis[i]);
    gicd_set(GICD_ICACTIVER_OFF, k_spis[i]);
    if (sv_en[i]) gicd_set(GICD_ISENABLER_OFF, k_spis[i]);
  }
}

// ----------------------------------------------------------------- UART ----
static void drain_rx(void)
{
  unsigned int g;
  for (g = 0; g < 80u; g++) {
    if (rd32(U(UARTFR)) & FR_RXFE) break;
    (void)rd32(U(UARTDR));
  }
}

// Frame time upper bound in PCLK cycles (12 bits max) for a divisor.
static inline uint32_t frame_cyc(uint32_t ibrd) { return 12u * 16u * ibrd; }

// Wait for the transmitter to finish, disable, program IBRD, FBRD, then
// UARTLCR_H last (TRM 3.3.7 latch order), clear status, enable with LBE=0.
// UARTLCR_H is first written with FEN=0 to flush both FIFOs (TRM 3.3.8 note).
// Returns 1 if the transmitter was idle before the disable.
static int uart_setup(uint32_t ibrd, uint32_t fbrd, uint32_t lcrh, uint32_t cr_extra)
{
  int ok = wait_reg(U(UARTFR), FR_TXFE | FR_BUSY, FR_TXFE, 40u * frame_cyc(65u));
  wr32(U(UARTCR), 0u);
  wr32(U(UARTLCR_H), 0u);
  wr32(U(UARTIBRD), ibrd);
  wr32(U(UARTFBRD), fbrd);
  wr32(U(UARTLCR_H), lcrh);
  drain_rx();
  wr32(U(UARTRSR), 0u);          // UARTECR: any write clears RSR[3:0]
  wr32(U(UARTICR), INT_ALL);     // direct write, no RMW (erratum 179060)
  wr32(U(UARTCR), CR_RUN | cr_extra);
  return ok;
}

static void adp_sync(void)
{
  printf("pl011 cmd sent\n");
  delay_cyc(ADP_SETTLE_CYC);
}

//==============================================================================
// MEGASOC-PL011-003 (a): TXD bit period at the pad, bench-measured
//==============================================================================
static int test_clock(uint32_t ibrd)
{
  int e = 0;
  uint32_t d;

  printf("[%s] bit period: IBRD=%u FBRD=0 8N1, 0x55 on TXD\n", V_CLK, (unsigned)ibrd);
  e += check_eq(V_CLK, "TX idle before setup", 1, uart_setup(ibrd, 0u, LCRH_8N1_FEN, 0u));
  e += check_eq(V_CLK, "UARTIBRD latched", ibrd, rd32(U(UARTIBRD)) & 0xFFFFu);
  e += check_eq(V_CLK, "UARTCR.LBE=0", 0, rd32(U(UARTCR)) & CR_LBE);

  printf("PL011MON:EXPECT:%u:0\n", (unsigned)ibrd);
  adp_sync();
  wr32(U(UARTDR), 0x55u);

  e += check_eq(V_CLK, "0x55 arrives at RX via pads", 1,
                wait_reg(U(UARTFR), FR_RXFE, 0u, 4u * frame_cyc(ibrd) + 20000u));
  d = rd32(U(UARTDR)) & 0xFFFu;
  e += check_eq(V_CLK, "UARTDR = 0x55, bits[11:8]=0", 0x55u, d);
  e += check_eq(V_CLK, "UARTRSR[3:0]=0", 0u, rd32(U(UARTRSR)) & 0xFu);
  e += check_eq(V_CLK, "TX idle after 0x55", 1,
                wait_reg(U(UARTFR), FR_TXFE | FR_BUSY, FR_TXFE, 4u * frame_cyc(ibrd) + 2000u));
  printf("[%s] bench must print MEGASOC_PL011_CLK: RESULT=PASS ibrd=%u\n", V_CLK, (unsigned)ibrd);
  if (e == 0) printf("UARTCOV:PL011_8PATH:CLK_STIM_IBRD%u\n", (unsigned)ibrd);
  return e;
}

//==============================================================================
// MEGASOC-PL011-003 (b): receive-timeout latency in bit periods
//==============================================================================
static int test_rt_timing(uint32_t ibrd)
{
  int e = 0, ok, got_rx;
  unsigned int i;
  uint32_t bp = 16u * ibrd, poll, t0, tw, t, trx = 0, trt = 0, fr, ris, d;
  uint32_t drx, dw, lo, hi, hund;

  printf("[%s] RT latency: IBRD=%u, RTIM=1, 1 byte left unread\n", V_CLK, (unsigned)ibrd);
  e += check_eq(V_CLK, "RT: TX idle before setup", 1, uart_setup(ibrd, 0u, LCRH_8N1_FEN, 0u));
  wr32(U(UARTIMSC), INT_RT);
  e += check_eq(V_CLK, "RT: UARTRIS.RT=0 baseline", 0, rd32(U(UARTRIS)) & INT_RT);
  e += check_eq(V_CLK, "RT: SPI 106 idle baseline", 0, wait_pend(PL011_UARTRTINTR, 0u));

  // Poll cost: same body as the measuring loops (one UART read + one timer read).
  t0 = tmr_now();
  for (i = 0; i < 16u; i++) { (void)rd32(U(UARTFR)); (void)tmr_now(); }
  poll = (uint32_t)(tmr_now() - t0) / 16u;

  tw = tmr_now();
  wr32(U(UARTDR), 0xA5u);
  ok = 0;
  for (;;) {
    fr = rd32(U(UARTFR)); t = tmr_now();
    if (!(fr & FR_RXFE)) { trx = t; ok = 1; break; }
    if ((uint32_t)(t - tw) > 4u * frame_cyc(ibrd) + 20000u) break;
  }
  e += check_eq(V_CLK, "RT: byte reaches RX FIFO", 1, ok);
  got_rx = ok;
  ok = 0;
  if (got_rx) {
    for (;;) {
      ris = rd32(U(UARTRIS)); t = tmr_now();
      if (ris & INT_RT) { trt = t; ok = 1; break; }
      if ((uint32_t)(t - trx) > 200u * bp + 20000u) break;
    }
  }
  e += check_eq(V_CLK, "RT: UARTRIS.RT sets (bounded 200 bit periods)", 1, ok);

  if (ok) {
    drx  = (uint32_t)(trt - trx);
    dw   = (uint32_t)(trt - tw);
    hund = (uint32_t)(((unsigned long)drx * 100ul) / bp);
    printf("[%s] RT latency ibrd=%u: %u cyc after RXFE=0 = %u.%02u bit periods\n",
           V_CLK, (unsigned)ibrd, (unsigned)drx, (unsigned)(hund / 100u), (unsigned)(hund % 100u));
    hund = (uint32_t)(((unsigned long)dw * 100ul) / bp);
    printf("[%s] RT latency ibrd=%u: %u cyc after DR write = %u.%02u bit periods, poll %u cyc\n",
           V_CLK, (unsigned)ibrd, (unsigned)dw, (unsigned)(hund / 100u), (unsigned)(hund % 100u),
           (unsigned)poll);
    lo = RT_WIN_LO_BP * bp; lo = (lo > 2u * poll) ? lo - 2u * poll : 0u;
    hi = RT_WIN_HI_BP * bp + 2u * poll;
    if (drx < lo || drx > hi) {
      printf("[%s] RT latency %u cyc outside window [%u, %u] cyc\n",
             V_CLK, (unsigned)drx, (unsigned)lo, (unsigned)hi);
      e++;
    } else {
      printf("UARTCOV:PL011_8PATH:RT_WINDOW_IBRD%u\n", (unsigned)ibrd);
    }
    printf("[%s] info: A30 31..33 bit-period window: %s\n", V_CLK,
           (drx >= 31u * bp && drx <= 33u * bp) ? "inside" : "outside");
  }

  e += check_eq(V_CLK, "RT: UARTMIS.RT set (RTIM=1)", INT_RT, rd32(U(UARTMIS)) & INT_RT);
  e += check_eq(V_CLK, "RT: SPI 106 (RT) pending", 1, wait_pend(PL011_UARTRTINTR, 1u));
  e += check_eq(V_CLK, "RT: SPI 108 (combined) pending", 1, wait_pend(PL011_UARTINTR, 1u));
  d = rd32(U(UARTDR)) & 0xFFFu;
  e += check_eq(V_CLK, "RT: byte 0xA5, bits[11:8]=0", 0xA5u, d);
  e += check_eq(V_CLK, "RT: FIFO empty -> UARTRIS.RT clears", 0, rd32(U(UARTRIS)) & INT_RT);
  wr32(U(UARTICR), INT_RT);
  e += check_eq(V_CLK, "RT: SPI 106 de-pends", 0, wait_pend(PL011_UARTRTINTR, 0u));
  e += check_eq(V_CLK, "RT: SPI 108 de-pends", 0, wait_pend(PL011_UARTINTR, 0u));
  wr32(U(UARTIMSC), 0u);
  return e;
}

//==============================================================================
// MEGASOC-CONN-007 (a): one byte through the pads
//==============================================================================
static int test_pad_byte(void)
{
  int e = 0;
  uint32_t d;

  printf("[%s] pad TX/RX: 0xC3 at IBRD=8 8N1, LBE=0\n", V_PAD);
  e += check_eq(V_PAD, "TX idle before setup", 1, uart_setup(8u, 0u, LCRH_8N1_FEN, 0u));
  e += check_eq(V_PAD, "UARTCR = UARTEN|TXE|RXE, LBE=0", CR_RUN, rd32(U(UARTCR)) & 0xFFFFu);
  e += check_eq(V_PAD, "modem inputs idle (CTS/DSR/DCD/RI=0)", 0, rd32(U(UARTFR)) & FR_MODEM);
  wr32(U(UARTDR), 0xC3u);
  e += check_eq(V_PAD, "byte arrives on RXD pad", 1,
                wait_reg(U(UARTFR), FR_RXFE, 0u, 4u * frame_cyc(8u) + 20000u));
  d = rd32(U(UARTDR)) & 0xFFFu;
  e += check_eq(V_PAD, "UARTDR = 0xC3, bits[11:8]=0", 0xC3u, d);
  e += check_eq(V_PAD, "UARTRSR[3:0]=0", 0u, rd32(U(UARTRSR)) & 0xFu);
  e += check_eq(V_PAD, "RX FIFO empty after read", FR_RXFE, rd32(U(UARTFR)) & FR_RXFE);
  printf("[%s] bench must print PL011_PAD_TX: byte=0xc3\n", V_PAD);
  if (e == 0) printf("UARTCOV:PL011_8PATH:PAD_DATA_BYTE\n");
  return e;
}

//==============================================================================
// MEGASOC-CONN-007 (b): modem output -> input loops, RIS/MIS, SPI 103/108
//==============================================================================
typedef struct { const char *name; uint32_t cr; uint32_t fr; uint32_t ris; } modem_pair_t;
static const modem_pair_t k_pairs[4] = {
  { "DTR_DSR",  CR_DTR,  FR_DSR, INT_DSRM },
  { "RTS_CTS",  CR_RTS,  FR_CTS, INT_CTSM },
  { "OUT1_DCD", CR_OUT1, FR_DCD, INT_DCDM },
  { "OUT2_RI",  CR_OUT2, FR_RI,  INT_RIM  },
};

static int modem_step(const modem_pair_t *p, int set)
{
  int e = 0, ok;
  char w[64];
  uint32_t fr_exp = set ? p->fr : 0u;

  wr32(U(UARTCR), CR_RUN | (set ? p->cr : 0u));
  ok = wait_reg(U(UARTFR), p->fr, fr_exp, 2000u);
  snprintf(w, sizeof(w), "%s %s: UARTFR bit follows", p->name, set ? "set" : "clr");
  e += check_eq(V_PAD, w, 1, ok);
  snprintf(w, sizeof(w), "%s %s: UARTFR modem bits", p->name, set ? "set" : "clr");
  e += check_eq(V_PAD, w, fr_exp, rd32(U(UARTFR)) & FR_MODEM);
  ok = wait_reg(U(UARTRIS), p->ris, p->ris, 2000u);
  snprintf(w, sizeof(w), "%s %s: UARTRIS modem bit sets", p->name, set ? "set" : "clr");
  e += check_eq(V_PAD, w, 1, ok);
  snprintf(w, sizeof(w), "%s %s: UARTRIS[3:0] only this bit", p->name, set ? "set" : "clr");
  e += check_eq(V_PAD, w, p->ris, rd32(U(UARTRIS)) & INT_MODEM);
  snprintf(w, sizeof(w), "%s %s: UARTMIS[3:0]", p->name, set ? "set" : "clr");
  e += check_eq(V_PAD, w, p->ris, rd32(U(UARTMIS)) & INT_MODEM);
  snprintf(w, sizeof(w), "%s %s: SPI 103 (MS) pending", p->name, set ? "set" : "clr");
  e += check_eq(V_PAD, w, 1, wait_pend(PL011_UARTMSINTR, 1u));
  snprintf(w, sizeof(w), "%s %s: SPI 108 (comb) pending", p->name, set ? "set" : "clr");
  e += check_eq(V_PAD, w, 1, wait_pend(PL011_UARTINTR, 1u));

  wr32(U(UARTICR), p->ris);                       // that bit only, direct write
  snprintf(w, sizeof(w), "%s %s: ICR clears UARTRIS[3:0]", p->name, set ? "set" : "clr");
  e += check_eq(V_PAD, w, 0, rd32(U(UARTRIS)) & INT_MODEM);
  snprintf(w, sizeof(w), "%s %s: ICR clears UARTMIS[3:0]", p->name, set ? "set" : "clr");
  e += check_eq(V_PAD, w, 0, rd32(U(UARTMIS)) & INT_MODEM);
  snprintf(w, sizeof(w), "%s %s: SPI 103 de-pends", p->name, set ? "set" : "clr");
  e += check_eq(V_PAD, w, 0, wait_pend(PL011_UARTMSINTR, 0u));
  snprintf(w, sizeof(w), "%s %s: SPI 108 de-pends", p->name, set ? "set" : "clr");
  e += check_eq(V_PAD, w, 0, wait_pend(PL011_UARTINTR, 0u));
  snprintf(w, sizeof(w), "%s %s: UARTFR bit stable", p->name, set ? "set" : "clr");
  e += check_eq(V_PAD, w, fr_exp, rd32(U(UARTFR)) & FR_MODEM);
  if (e == 0) printf("UARTCOV:PL011_8PATH:MODEM_%s_%s\n", p->name, set ? "SET" : "CLR");
  return e;
}

static int test_modem(void)
{
  int e = 0;
  unsigned int i;

  printf("[%s] modem loops: DTR->DSR RTS->CTS Out1->DCD Out2->RI\n", V_PAD);
  e += check_eq(V_PAD, "TX idle before setup", 1, uart_setup(8u, 0u, LCRH_8N1_FEN, 0u));
  e += check_eq(V_PAD, "modem: UARTFR modem bits 0 at start", 0, rd32(U(UARTFR)) & FR_MODEM);
  wr32(U(UARTICR), INT_MODEM);   // RIS[3:0] undefined after reset: clear first
  e += check_eq(V_PAD, "modem: UARTRIS[3:0]=0 after ICR", 0, rd32(U(UARTRIS)) & INT_MODEM);
  e += check_eq(V_PAD, "modem: SPI 103 idle baseline", 0, wait_pend(PL011_UARTMSINTR, 0u));
  for (i = 0; i < 4u; i++) {
    wr32(U(UARTIMSC), k_pairs[i].ris);
    e += modem_step(&k_pairs[i], 1);
    e += modem_step(&k_pairs[i], 0);
  }
  wr32(U(UARTIMSC), 0u);
  wr32(U(UARTCR), CR_RUN);
  return e;
}

//==============================================================================
// MEGASOC-PL011-004: 256 values x 24 formats through the pads
//==============================================================================
static int run_format(uint32_t lcrh, const char *tag)
{
  int errs = 0, printed = 0, ok;
  uint32_t wl = 5u + ((lcrh >> 5) & 3u);
  uint32_t mask = (1u << wl) - 1u;
  uint32_t burst = (lcrh & LCRH_FEN) ? 32u : 1u;
  uint32_t v, k, d, rsr;

  if (!uart_setup(DI_IBRD, 0u, lcrh, 0u)) {
    printf("[%s] %s: TX not idle before setup\n", V_DI, tag);
    errs++;
  }
  printf("PL011INJ:CFG:%u:0:%02x\n", (unsigned)DI_IBRD, (unsigned)(lcrh & 0xFFu));

  for (v = 0; v < 256u && errs < 16; v += burst) {
    for (k = 0; k < burst; k++) {
      if (!wait_reg(U(UARTFR), FR_TXFF, 0u, 40u * frame_cyc(DI_IBRD) + 2000u)) {
        printf("[%s] %s: TX FIFO stuck full at 0x%02x\n", V_DI, tag, (unsigned)(v + k));
        return errs + 1;
      }
      wr32(U(UARTDR), v + k);
    }
    for (k = 0; k < burst; k++) {
      ok = wait_reg(U(UARTFR), FR_RXFE, 0u, 40u * frame_cyc(DI_IBRD) + 2000u);
      if (!ok) {
        printf("[%s] %s: no RX char for 0x%02x\n", V_DI, tag, (unsigned)(v + k));
        return errs + 1;
      }
      d   = rd32(U(UARTDR)) & 0xFFFu;     // UARTDR before UARTRSR
      rsr = rd32(U(UARTRSR)) & 0xFu;
      if ((d & 0xF00u) || ((d & mask) != ((v + k) & mask)) || rsr) {
        errs++;
        if (printed++ < 4)
          printf("[%s] %s: sent 0x%02x got DR 0x%03x RSR 0x%x\n",
                 V_DI, tag, (unsigned)(v + k), (unsigned)d, (unsigned)rsr);
      }
    }
  }
  errs += check_eq(V_DI, "end of format: UARTRIS[10:7]=0", 0, rd32(U(UARTRIS)) & INT_ERR);
  errs += check_eq(V_DI, "end of format: UARTRSR[3:0]=0", 0, rd32(U(UARTRSR)) & 0xFu);
  errs += check_eq(V_DI, "end of format: RX FIFO empty", FR_RXFE, rd32(U(UARTFR)) & FR_RXFE);
  printf("[%s] %s lcrh=0x%02x: 256 chars, %d errors\n", V_DI, tag, (unsigned)lcrh, errs);
  if (errs == 0) printf("UARTCOV:PL011_8PATH:FRAME_%s\n", tag);
  return errs;
}

static int test_data_integrity(void)
{
  static const char *const pn[3] = { "PNONE", "PEVEN", "PODD" };
  int e = 0;
  uint32_t wl, par, stp, lcrh;
  char tag[24];

  printf("[%s] 256 values x 24 formats, IBRD=%u, LBE=0, FEN=1 bursts of 32\n",
         V_DI, (unsigned)DI_IBRD);
  for (wl = 5u; wl <= 8u; wl++)
    for (par = 0; par < 3u; par++)
      for (stp = 1u; stp <= 2u; stp++) {
        lcrh = LCRH_FEN | LCRH_WLEN(wl);
        if (par) lcrh |= LCRH_PEN;
        if (par == 1u) lcrh |= LCRH_EPS;          // EPS=1 even, EPS=0 odd
        if (stp == 2u) lcrh |= LCRH_STP2;
        snprintf(tag, sizeof(tag), "W%u_%s_S%u", (unsigned)wl, pn[par], (unsigned)stp);
        e += run_format(lcrh, tag);
      }
  e += run_format(LCRH_WLEN(8), "W8_PNONE_S1_FEN0");
  printf("PL011INJ:DONE\n");
  return e;
}

int main(void)
{
  int errors = 0;
  uint32_t o_cr, o_lcrh, o_imsc, o_ibrd, o_fbrd, o_ifls;
  uint32_t o_dct, o_cct, o_pmr, o_tctrl, o_treload;

  UartStdOutInit();
  disable_irq();
  printf("MegaSoC PL011 pad test (tc_pl011_pads)\n");
  printf("vplan: MEGASOC-CONN-007 MEGASOC-PL011-003 MEGASOC-PL011-004\n");

  errors += check_eq(V_PAD, "UART base == SYS_PL011_UART", UART_BASE, (unsigned long long)SYS_PL011_UART);
  errors += check_eq(V_PAD, "PL011 MS SPI id", 103, PL011_UARTMSINTR);
  errors += check_eq(V_CLK, "PL011 RT SPI id", 106, PL011_UARTRTINTR);
  errors += check_eq(V_PAD, "PL011 combined SPI id", 108, PL011_UARTINTR);

  o_cr = rd32(U(UARTCR)); o_lcrh = rd32(U(UARTLCR_H)); o_imsc = rd32(U(UARTIMSC));
  o_ibrd = rd32(U(UARTIBRD)); o_fbrd = rd32(U(UARTFBRD)); o_ifls = rd32(U(UARTIFLS));
  o_tctrl = rd32(TMR_BASE + TMR_CTRL); o_treload = rd32(TMR_BASE + TMR_RELOAD);
  o_dct = rd32(GICD_BASE + GICD_CTLR_OFF);
  o_cct = rd32(GICC_BASE + GICC_CTLR_OFF);
  o_pmr = rd32(GICC_BASE + GICC_PMR_OFF);

  tmr_start();
  {
    uint32_t a = tmr_now();
    delay_cyc(64u);
    errors += check_eq(V_CLK, "TIMER1 counts (time base)", 1, (uint32_t)(tmr_now() - a) >= 64u);
  }
  wr32(GICD_BASE + GICD_CTLR_OFF, o_dct | 1u);
  wr32(GICC_BASE + GICC_PMR_OFF, 0xFFu);
  wr32(GICC_BASE + GICC_CTLR_OFF, o_cct | 1u);
  gic_spis_clean_enable();
  wr32(U(UARTIMSC), 0u);

  printf("\n=== MEGASOC-PL011-003: clock (bit period + RT) ===\n");
  errors += test_clock(1u);
  errors += test_rt_timing(1u);
  errors += test_clock(8u);
  errors += test_rt_timing(8u);

  printf("\n=== MEGASOC-CONN-007: pads ===\n");
  errors += test_pad_byte();
  errors += test_modem();

  printf("\n=== MEGASOC-PL011-004: data integrity ===\n");
  errors += test_data_integrity();

  // Restore (UARTLCR_H after IBRD/FBRD so the restore latches).
  wait_reg(U(UARTFR), FR_TXFE | FR_BUSY, FR_TXFE, 40u * frame_cyc(65u));
  wr32(U(UARTCR), 0u);
  drain_rx();
  wr32(U(UARTIBRD), o_ibrd);
  wr32(U(UARTFBRD), o_fbrd);
  wr32(U(UARTLCR_H), o_lcrh);
  wr32(U(UARTIFLS), o_ifls);
  wr32(U(UARTIMSC), o_imsc);
  wr32(U(UARTRSR), 0u);
  wr32(U(UARTICR), INT_ALL);
  wr32(U(UARTCR), o_cr);
  gic_spis_restore();
  wr32(GICC_BASE + GICC_PMR_OFF, o_pmr);
  wr32(GICC_BASE + GICC_CTLR_OFF, o_cct);
  wr32(GICD_BASE + GICD_CTLR_OFF, o_dct);
  wr32(TMR_BASE + TMR_CTRL, 0u);
  wr32(TMR_BASE + TMR_RELOAD, o_treload);
  wr32(TMR_BASE + TMR_CTRL, o_tctrl);
  errors += check_eq(V_PAD, "UARTCR restored", o_cr, rd32(U(UARTCR)));
  errors += check_eq(V_DI, "UARTLCR_H restored", o_lcrh, rd32(U(UARTLCR_H)));
  errors += check_eq(V_CLK, "UARTIBRD restored", o_ibrd, rd32(U(UARTIBRD)));

  printf("Total number of pl011 pad errors: %d\n", errors);
  if (errors == 0) { printf("TEST PASSED\n"); TEST_PASS(); }
  else             { printf("TEST FAILED\n"); TEST_FAIL(); }
  while (1) { }
  return 0;
}
