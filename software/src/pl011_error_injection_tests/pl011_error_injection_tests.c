//==============================================================================
// pl011_error_injection_tests.c -- MegaSoC PL011 receive-error injection
//                                  through the RXD pad (tc_pl011_rx_error)
//
// Written by test-agent from verif/spec/megasoc_spec.md 5.2.1 (A11-resolved
// bit maps, Error detection table, UARTLCR_H SPS) and 5.2.2 error row,
// verif/spec/megasoc_interface_contract.yaml
// pl011_programmers_model.behaviour.error_detection + errata_r1p5 (179060),
// and verif/testbench/megasoc/BENCH.md "PL011 pad checker" (RXD injector).
// PL011 is a black box: only registers, GIC pending bits and bench lines.
//
// vplan: MEGASOC-ERR-004 (pl011_line_error_injection), UARTCR.LBE=0 so the
// receiver samples the PL011_UARTRXD pad.
//
// Causes (each on its own, injector frames from the bench, PL011INJ):
//   FRAMING   8N1, PL011INJ BADSTOP byte 0xA5 (has 1 bits, BENCH.md rule)
//   PAR_EVEN  8E1 (PEN=1 EPS=1),       BADPARITY
//   PAR_ODD   8O1 (PEN=1 EPS=0),       BADPARITY
//   PAR_STK1  PEN=1 SPS=1 EPS=0 (parity sent/checked as 1), BADPARITY
//   PAR_STK0  PEN=1 SPS=1 EPS=1 (parity sent/checked as 0), BADPARITY
//   BREAK     8N1, PL011INJ BREAK (RXD low +pl011_inj_break_frames frames,
//             default 2): exactly one 0x00 char with UARTDR BE; reception
//             resumes (a GOOD frame afterwards is received intact). Whether
//             a break also sets FE is NOT checked (A30 item 4), only printed.
//   OVERRUN   8N1 FEN=1, 34 chars sent over the normal TXD->RXD loop with no
//             reads (no injector): UARTRSR OE at once, UARTFR.RXFF=1,
//             32 oldest chars intact with UARTDR[11:8]=0, the next char
//             stored after space frees (0xA5, sent after the drain) carries
//             UARTDR bit11 OE.
//   MASKED    FRAMING again with UARTIMSC=0: RIS FE set, MIS=0, SPI 107 and
//             SPI 108 not pending.
// Per cause (unmasked: UARTIMSC = that cause bit only):
//   positive control: a GOOD frame (0x3C) in the same format is received
//     with UARTDR[11:8]=0, UARTRSR=0, UARTRIS[10:7]=0, SPI 107 idle
//     (proves injector and UART agree on the frame format);
//   UARTRIS cause bit, UARTMIS cause bit, SPI 107 (UARTEINTR) and SPI 108
//     (UARTINTR) pending;
//   UARTDR read: data (masked) and UARTDR[11:8] == that cause bit only;
//   UARTRSR (read after UARTDR) == that cause bit only; UARTECR write -> 0;
//   UARTICR write-1 to the cause bit only (direct write, erratum 179060)
//     -> UARTRIS/UARTMIS cause bit 0, SPI 107 and SPI 108 de-pend.
// Bit maps (A11 resolved): IMSC/RIS/MIS/ICR OE=10 BE=9 PE=8 FE=7;
// UARTDR OE=11 BE=10 PE=9 FE=8; UARTRSR OE=3 BE=2 PE=1 FE=0.
// Interrupt observation: GICD_ISPENDR polling with PSTATE.I masked (same
// method as MEGASOC-IRQ-010). No GICD_IPRIORITYRn / GICD_IGROUPRn access.
// After BREAK the FIFOs are reset (UARTLCR_H rewritten with FEN=0 then 1,
// UART disabled) before the next case.
//
// Bench lines expected: PL011INJ: CFG / SENT per command,
// MEGASOC_PL011_INJ: RESULT=PASS count=15 on PL011INJ:DONE
// (7 cases x {GOOD, errored} + 1 GOOD after the break).
// Markers: UARTCOV:PL011_ERR:<CAUSE>:<FLAG> per passed flag.
//
// Knobs: TEST_VERBOSITY=1, INJ_IBRD (default 4), INJ_WAIT_CYC (PCLK cycles
// to wait for an injected frame, default 3000000).
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "sys_memory_map.h"
#include "sys_intr_map.h"
#include "irq.h"
#include <stdio.h>
#include <stdint.h>

#define V "MEGASOC-ERR-004"

#ifndef INJ_IBRD
#define INJ_IBRD 4u
#endif
#ifndef INJ_WAIT_CYC
#define INJ_WAIT_CYC 3000000u
#endif

#define UART_BASE   0x4000A000UL
#define UARTDR      0x00UL
#define UARTRSR     0x04UL   // read RSR, write ECR
#define UARTFR      0x18UL
#define UARTIBRD    0x24UL
#define UARTFBRD    0x28UL
#define UARTLCR_H   0x2CUL
#define UARTCR      0x30UL
#define UARTIMSC    0x38UL
#define UARTRIS     0x3CUL
#define UARTMIS     0x40UL
#define UARTICR     0x44UL

#define FR_BUSY  (1u << 3)
#define FR_RXFE  (1u << 4)
#define FR_TXFF  (1u << 5)
#define FR_RXFF  (1u << 6)
#define FR_TXFE  (1u << 7)

#define CR_UARTEN (1u << 0)
#define CR_LBE    (1u << 7)
#define CR_TXE    (1u << 8)
#define CR_RXE    (1u << 9)
#define CR_RUN    (CR_UARTEN | CR_TXE | CR_RXE)

#define LCRH_PEN   (1u << 1)
#define LCRH_EPS   (1u << 2)
#define LCRH_FEN   (1u << 4)
#define LCRH_W8    (3u << 5)
#define LCRH_SPS   (1u << 7)
#define LCRH_8N1   (LCRH_W8 | LCRH_FEN)

#define INT_FE   (1u << 7)
#define INT_PE   (1u << 8)
#define INT_BE   (1u << 9)
#define INT_OE   (1u << 10)
#define INT_ERR  (0xFu << 7)
#define INT_ALL  0x7FFu

#define DR_FE    (1u << 8)
#define DR_PE    (1u << 9)
#define DR_BE    (1u << 10)
#define DR_OE    (1u << 11)
#define DR_ERR   (0xFu << 8)

#define RSR_FE   (1u << 0)
#define RSR_PE   (1u << 1)
#define RSR_BE   (1u << 2)
#define RSR_OE   (1u << 3)

#define TMR_BASE    TIMER1_BASE
#define TMR_CTRL    0x00UL
#define TMR_VALUE   0x04UL
#define TMR_RELOAD  0x08UL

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

static int check_eq(const char *what, unsigned long long exp, unsigned long long got)
{
  if (exp != got) {
    printf("[%s] %s: expected 0x%llx got 0x%llx\n", V, what, exp, got);
    return 1;
  }
#ifdef TEST_VERBOSITY_HIGH
  printf("[%s] %s: OK (0x%llx)\n", V, what, got);
#endif
  return 0;
}

static void tmr_start(void)
{
  wr32(TMR_BASE + TMR_CTRL, 0u);
  wr32(TMR_BASE + TMR_RELOAD, 0xFFFFFFFFu);
  wr32(TMR_BASE + TMR_VALUE, 0xFFFFFFFFu);
  wr32(TMR_BASE + TMR_CTRL, 1u);
}
static inline uint32_t tmr_now(void)
{ return 0xFFFFFFFFu - rd32(TMR_BASE + TMR_VALUE); }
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

static const unsigned int k_spis[] = { PL011_UARTEINTR, PL011_UARTINTR };
#define N_SPIS (sizeof(k_spis) / sizeof(k_spis[0]))
static uint32_t sv_en[N_SPIS];

static void drain_rx(void)
{
  unsigned int g;
  for (g = 0; g < 80u; g++) {
    if (rd32(U(UARTFR)) & FR_RXFE) break;
    (void)rd32(U(UARTDR));
  }
}

#define FRAME_CYC (12u * 16u * INJ_IBRD)

// TX idle, disable, FEN=0 (flush FIFOs), IBRD, FBRD, UARTLCR_H last, clear
// RSR/RIS, enable with LBE=0.
static int uart_setup(uint32_t lcrh)
{
  int ok = wait_reg(U(UARTFR), FR_TXFE | FR_BUSY, FR_TXFE, 64u * FRAME_CYC + 20000u);
  wr32(U(UARTCR), 0u);
  wr32(U(UARTLCR_H), 0u);
  wr32(U(UARTIBRD), INJ_IBRD);
  wr32(U(UARTFBRD), 0u);
  wr32(U(UARTLCR_H), lcrh);
  drain_rx();
  wr32(U(UARTRSR), 0u);
  wr32(U(UARTICR), INT_ALL);
  wr32(U(UARTCR), CR_RUN);
  return ok;
}

// ------------------------------------------------------------------ cases --
typedef struct {
  const char *name;     // marker token
  uint32_t lcrh;        // UART and injector frame format
  uint32_t byte;        // injected byte
  const char *mode;     // PL011INJ mode
  uint32_t ris;         // UARTRIS/MIS/ICR/IMSC cause bit
  uint32_t dr;          // UARTDR cause bit
  uint32_t rsr;         // UARTRSR cause bit
  uint32_t dr_ignore;   // UARTDR/UARTRSR/RIS bits not judged (BREAK: FE)
  uint32_t rsr_ignore;
  int masked;           // 1: UARTIMSC=0 for this case
} err_case_t;

static const err_case_t k_cases[] = {
  { "FRAMING",  LCRH_8N1,                                0xA5u, "BADSTOP",   INT_FE, DR_FE, RSR_FE, 0u,    0u,     0 },
  { "PAR_EVEN", LCRH_8N1 | LCRH_PEN | LCRH_EPS,          0x5Au, "BADPARITY", INT_PE, DR_PE, RSR_PE, 0u,    0u,     0 },
  { "PAR_ODD",  LCRH_8N1 | LCRH_PEN,                     0xC3u, "BADPARITY", INT_PE, DR_PE, RSR_PE, 0u,    0u,     0 },
  { "PAR_STK1", LCRH_8N1 | LCRH_PEN | LCRH_SPS,          0x81u, "BADPARITY", INT_PE, DR_PE, RSR_PE, 0u,    0u,     0 },
  { "PAR_STK0", LCRH_8N1 | LCRH_PEN | LCRH_SPS | LCRH_EPS, 0x7Eu, "BADPARITY", INT_PE, DR_PE, RSR_PE, 0u,  0u,     0 },
  { "MASKED_FE", LCRH_8N1,                               0x96u, "BADSTOP",   INT_FE, DR_FE, RSR_FE, 0u,    0u,     1 },
  { "BREAK",    LCRH_8N1,                                0x00u, "BREAK",     INT_BE, DR_BE, RSR_BE, DR_FE, RSR_FE, 0 },
};
#define N_CASES (sizeof(k_cases) / sizeof(k_cases[0]))

static void marker(const char *cause, const char *flag, int ok)
{
  if (ok) printf("UARTCOV:PL011_ERR:%s:%s\n", cause, flag);
}

static int inject_and_wait(uint32_t byte, const char *mode)
{
  printf("PL011INJ:SEND:%02x:%s\n", (unsigned)byte, mode);
  return wait_reg(U(UARTFR), FR_RXFE, 0u, INJ_WAIT_CYC);
}

static int good_frame(const char *name, uint32_t byte)
{
  int e = 0, c;
  char w[72];
  snprintf(w, sizeof(w), "%s: GOOD 0x%02x received", name, (unsigned)byte);
  e += c = check_eq(w, 1, inject_and_wait(byte, "GOOD"));
  if (c) return e;
  snprintf(w, sizeof(w), "%s: GOOD UARTDR (bits[11:8]=0)", name);
  e += check_eq(w, byte, rd32(U(UARTDR)) & 0xFFFu);
  snprintf(w, sizeof(w), "%s: GOOD UARTRSR[3:0]=0", name);
  e += check_eq(w, 0, rd32(U(UARTRSR)) & 0xFu);
  snprintf(w, sizeof(w), "%s: GOOD UARTRIS[10:7]=0", name);
  e += check_eq(w, 0, rd32(U(UARTRIS)) & INT_ERR);
  snprintf(w, sizeof(w), "%s: GOOD SPI 107 idle", name);
  e += check_eq(w, 0, wait_pend(PL011_UARTEINTR, 0u));
  return e;
}

static int run_case(const err_case_t *c)
{
  int e = 0, k;
  uint32_t mis_exp = c->masked ? 0u : c->ris;
  uint32_t pend_exp = c->masked ? 0u : 1u;
  uint32_t d, rsr, ris;
  char w[80];

  printf("[%s] case %s: lcrh=0x%02x %s 0x%02x, IMSC=0x%03x\n", V, c->name,
         (unsigned)c->lcrh, c->mode, (unsigned)c->byte, (unsigned)mis_exp);
  snprintf(w, sizeof(w), "%s: TX idle before setup", c->name);
  e += check_eq(w, 1, uart_setup(c->lcrh));
  wr32(U(UARTIMSC), mis_exp);
  printf("PL011INJ:CFG:%u:0:%02x\n", (unsigned)INJ_IBRD, (unsigned)c->lcrh);

  e += good_frame(c->name, 0x3Cu);

  snprintf(w, sizeof(w), "%s: errored char received", c->name);
  e += k = check_eq(w, 1, inject_and_wait(c->byte, c->mode));
  if (k) return e;
  snprintf(w, sizeof(w), "%s: UARTRIS cause bit sets", c->name);
  e += k = check_eq(w, 1, wait_reg(U(UARTRIS), c->ris, c->ris, 4u * FRAME_CYC));
  marker(c->name, "UARTRIS_BIT", !k);
  ris = rd32(U(UARTRIS)) & INT_ERR & ~(c->dr_ignore >> 1);
  snprintf(w, sizeof(w), "%s: UARTRIS[10:7] only cause", c->name);
  e += check_eq(w, c->ris, ris);
  snprintf(w, sizeof(w), "%s: UARTMIS[10:7]", c->name);
  e += check_eq(w, mis_exp, rd32(U(UARTMIS)) & INT_ERR);
  snprintf(w, sizeof(w), "%s: SPI 107 (E) pending", c->name);
  e += k = check_eq(w, pend_exp, wait_pend(PL011_UARTEINTR, pend_exp));
  marker(c->name, "SPI107_PEND", !k && !c->masked);
  snprintf(w, sizeof(w), "%s: SPI 108 (comb) pending", c->name);
  e += k = check_eq(w, pend_exp, wait_pend(PL011_UARTINTR, pend_exp));
  marker(c->name, "SPI108_PEND", !k && !c->masked);

  d = rd32(U(UARTDR)) & 0xFFFu;                  // UARTDR before UARTRSR
  rsr = rd32(U(UARTRSR)) & 0xFu;
  if (c->dr_ignore)
    printf("[%s] %s: info FE with break: UARTDR.FE=%u UARTRSR.FE=%u (A30 item 4, not judged)\n",
           V, c->name, (unsigned)((d & DR_FE) != 0), (unsigned)((rsr & RSR_FE) != 0));
  snprintf(w, sizeof(w), "%s: UARTDR data", c->name);
  e += check_eq(w, c->byte, d & 0xFFu);
  snprintf(w, sizeof(w), "%s: UARTDR[11:8] = cause only", c->name);
  e += k = check_eq(w, c->dr, d & DR_ERR & ~c->dr_ignore);
  marker(c->name, "UARTDR_BIT", !k);
  snprintf(w, sizeof(w), "%s: UARTRSR[3:0] = cause only", c->name);
  e += k = check_eq(w, c->rsr, rsr & ~c->rsr_ignore);
  marker(c->name, "UARTRSR_BIT", !k);
  wr32(U(UARTRSR), 0u);                          // UARTECR
  snprintf(w, sizeof(w), "%s: UARTECR write clears UARTRSR", c->name);
  e += k = check_eq(w, 0, rd32(U(UARTRSR)) & 0xFu);
  marker(c->name, "UARTECR_CLEARS_RSR", !k);

  if (c->dr_ignore) {
    // BREAK: exactly one 0 char, then reception resumes after a valid start
    delay_cyc(3u * FRAME_CYC);
    snprintf(w, sizeof(w), "%s: exactly one char pushed", c->name);
    e += check_eq(w, FR_RXFE, rd32(U(UARTFR)) & FR_RXFE);
  }

  wr32(U(UARTICR), c->ris);                      // cause bit only, direct write
  k = 0;
  snprintf(w, sizeof(w), "%s: ICR clears UARTRIS cause", c->name);
  k += check_eq(w, 0, rd32(U(UARTRIS)) & c->ris);
  snprintf(w, sizeof(w), "%s: ICR clears UARTMIS cause", c->name);
  k += check_eq(w, 0, rd32(U(UARTMIS)) & c->ris);
  snprintf(w, sizeof(w), "%s: SPI 107 idle after ICR", c->name);
  k += check_eq(w, 0, wait_pend(PL011_UARTEINTR, 0u));
  snprintf(w, sizeof(w), "%s: SPI 108 idle after ICR", c->name);
  k += check_eq(w, 0, wait_pend(PL011_UARTINTR, 0u));
  e += k;
  marker(c->name, "UARTICR_CLEARS_RIS_AND_SPI", k == 0 && !c->masked);
  if (c->masked && e == 0) printf("UARTCOV:PL011_ERR:MASKED:RIS_SET_MIS0_SPI107_IDLE\n");
  // other error RIS bits (e.g. FE with a break) are cleared for the next case
  wr32(U(UARTICR), INT_ERR);

  if (c->dr_ignore) e += good_frame("BREAK_RESUME", 0x5Au);
  snprintf(w, sizeof(w), "%s: RX FIFO empty at end", c->name);
  e += check_eq(w, FR_RXFE, rd32(U(UARTFR)) & FR_RXFE);
  printf("[%s] case %s: %d errors\n", V, c->name, e);
  return e;
}

//==============================================================================
// OVERRUN: 34 chars over the normal TXD->RXD pad loop, no reads
//==============================================================================
#define OVR_N 34u
static int run_overrun(void)
{
  int e = 0, k, bad = 0;
  uint32_t i, d;

  printf("[%s] case OVERRUN: 8N1 FEN=1, %u chars, no reads, IMSC=OE\n", V, (unsigned)OVR_N);
  e += check_eq("OVERRUN: TX idle before setup", 1, uart_setup(LCRH_8N1));
  wr32(U(UARTIMSC), INT_OE);
  for (i = 0; i < OVR_N; i++) {
    if (!wait_reg(U(UARTFR), FR_TXFF, 0u, 4u * FRAME_CYC + 2000u)) {
      e += check_eq("OVERRUN: TX FIFO accepts write", 1, 0); break;
    }
    wr32(U(UARTDR), i);
  }
  e += check_eq("OVERRUN: all chars transmitted", 1,
                wait_reg(U(UARTFR), FR_TXFE | FR_BUSY, FR_TXFE, (OVR_N + 4u) * FRAME_CYC + 20000u));
  delay_cyc(FRAME_CYC);                         // last char through the receiver

  e += k = check_eq("OVERRUN: UARTRSR.OE at once (before any read)", RSR_OE, rd32(U(UARTRSR)) & 0xFu);
  marker("OVERRUN", "UARTRSR_BIT", !k);
  e += check_eq("OVERRUN: UARTFR.RXFF=1", FR_RXFF, rd32(U(UARTFR)) & FR_RXFF);
  e += k = check_eq("OVERRUN: UARTRIS[10:7] = OE", INT_OE, rd32(U(UARTRIS)) & INT_ERR);
  marker("OVERRUN", "UARTRIS_BIT", !k);
  e += check_eq("OVERRUN: UARTMIS[10:7] = OE", INT_OE, rd32(U(UARTMIS)) & INT_ERR);
  e += k = check_eq("OVERRUN: SPI 107 pending", 1, wait_pend(PL011_UARTEINTR, 1u));
  marker("OVERRUN", "SPI107_PEND", !k);
  e += k = check_eq("OVERRUN: SPI 108 pending", 1, wait_pend(PL011_UARTINTR, 1u));
  marker("OVERRUN", "SPI108_PEND", !k);
  wr32(U(UARTRSR), 0u);
  e += k = check_eq("OVERRUN: UARTECR write clears UARTRSR", 0, rd32(U(UARTRSR)) & 0xFu);
  marker("OVERRUN", "UARTECR_CLEARS_RSR", !k);

  for (i = 0; i < 32u; i++) {
    if (rd32(U(UARTFR)) & FR_RXFE) { e += check_eq("OVERRUN: 32 chars stored", 32, i); break; }
    d = rd32(U(UARTDR)) & 0xFFFu;
    if (d != i) {
      bad++;
      if (bad <= 4) printf("[%s] OVERRUN: char %u: expected 0x%03x got 0x%03x\n",
                           V, (unsigned)i, (unsigned)i, (unsigned)d);
    }
  }
  e += check_eq("OVERRUN: first 32 chars intact, bits[11:8]=0", 0, (unsigned)bad);
  e += check_eq("OVERRUN: chars 33/34 lost (RX FIFO empty)", FR_RXFE, rd32(U(UARTFR)) & FR_RXFE);

  wr32(U(UARTDR), 0xA5u);                       // next char stored after space freed
  e += k = check_eq("OVERRUN: next char received", 1,
                    wait_reg(U(UARTFR), FR_RXFE, 0u, 4u * FRAME_CYC + 20000u));
  if (!k) {
    d = rd32(U(UARTDR)) & 0xFFFu;
    e += check_eq("OVERRUN: next char data 0xA5", 0xA5u, d & 0xFFu);
    e += k = check_eq("OVERRUN: next char UARTDR[11:8] = OE", DR_OE, d & DR_ERR);
    marker("OVERRUN", "UARTDR_BIT", !k);
    printf("[%s] OVERRUN: info UARTRSR after tagged char: 0x%x\n", V,
           (unsigned)(rd32(U(UARTRSR)) & 0xFu));
  }
  wr32(U(UARTRSR), 0u);
  e += check_eq("OVERRUN: UARTRSR=0 after final ECR", 0, rd32(U(UARTRSR)) & 0xFu);

  wr32(U(UARTICR), INT_OE);
  k = 0;
  k += check_eq("OVERRUN: ICR clears UARTRIS.OE", 0, rd32(U(UARTRIS)) & INT_OE);
  k += check_eq("OVERRUN: ICR clears UARTMIS.OE", 0, rd32(U(UARTMIS)) & INT_OE);
  k += check_eq("OVERRUN: SPI 107 idle after ICR", 0, wait_pend(PL011_UARTEINTR, 0u));
  k += check_eq("OVERRUN: SPI 108 idle after ICR", 0, wait_pend(PL011_UARTINTR, 0u));
  e += k;
  marker("OVERRUN", "UARTICR_CLEARS_RIS_AND_SPI", k == 0);
  wr32(U(UARTIMSC), 0u);
  printf("[%s] case OVERRUN: %d errors\n", V, e);
  return e;
}

int main(void)
{
  int errors = 0;
  unsigned int i;
  uint32_t o_cr, o_lcrh, o_imsc, o_ibrd, o_fbrd;
  uint32_t o_dct, o_cct, o_pmr, o_tctrl, o_treload;

  UartStdOutInit();
  disable_irq();
  printf("MegaSoC PL011 RX error injection test (tc_pl011_rx_error)\n");
  printf("vplan: %s\n", V);
  errors += check_eq("UART base == SYS_PL011_UART", UART_BASE, (unsigned long long)SYS_PL011_UART);
  errors += check_eq("PL011 E SPI id", 107, PL011_UARTEINTR);
  errors += check_eq("PL011 combined SPI id", 108, PL011_UARTINTR);

  o_cr = rd32(U(UARTCR)); o_lcrh = rd32(U(UARTLCR_H)); o_imsc = rd32(U(UARTIMSC));
  o_ibrd = rd32(U(UARTIBRD)); o_fbrd = rd32(U(UARTFBRD));
  o_tctrl = rd32(TMR_BASE + TMR_CTRL); o_treload = rd32(TMR_BASE + TMR_RELOAD);
  o_dct = rd32(GICD_BASE + GICD_CTLR_OFF);
  o_cct = rd32(GICC_BASE + GICC_CTLR_OFF);
  o_pmr = rd32(GICC_BASE + GICC_PMR_OFF);

  tmr_start();
  {
    uint32_t a = tmr_now();
    delay_cyc(64u);
    errors += check_eq("TIMER1 counts (time base)", 1, (uint32_t)(tmr_now() - a) >= 64u);
  }
  wr32(GICD_BASE + GICD_CTLR_OFF, o_dct | 1u);
  wr32(GICC_BASE + GICC_PMR_OFF, 0xFFu);
  wr32(GICC_BASE + GICC_CTLR_OFF, o_cct | 1u);
  for (i = 0; i < N_SPIS; i++) {
    sv_en[i] = gicd_bit(GICD_ISENABLER_OFF, k_spis[i]);
    gicd_set(GICD_ICENABLER_OFF, k_spis[i]);
    gicd_set(GICD_ICPENDR_OFF,   k_spis[i]);
    gicd_set(GICD_ICACTIVER_OFF, k_spis[i]);
    gicd_set(GICD_ISENABLER_OFF, k_spis[i]);
  }

  for (i = 0; i < N_CASES; i++)
    errors += run_case(&k_cases[i]);
  printf("PL011INJ:DONE\n");
  errors += run_overrun();

  wait_reg(U(UARTFR), FR_TXFE | FR_BUSY, FR_TXFE, 64u * FRAME_CYC + 20000u);
  wr32(U(UARTCR), 0u);
  drain_rx();
  wr32(U(UARTIBRD), o_ibrd);
  wr32(U(UARTFBRD), o_fbrd);
  wr32(U(UARTLCR_H), o_lcrh);
  wr32(U(UARTIMSC), o_imsc);
  wr32(U(UARTRSR), 0u);
  wr32(U(UARTICR), INT_ALL);
  wr32(U(UARTCR), o_cr);
  for (i = 0; i < N_SPIS; i++) {
    gicd_set(GICD_ICENABLER_OFF, k_spis[i]);
    gicd_set(GICD_ICPENDR_OFF,   k_spis[i]);
    gicd_set(GICD_ICACTIVER_OFF, k_spis[i]);
    if (sv_en[i]) gicd_set(GICD_ISENABLER_OFF, k_spis[i]);
  }
  wr32(GICC_BASE + GICC_PMR_OFF, o_pmr);
  wr32(GICC_BASE + GICC_CTLR_OFF, o_cct);
  wr32(GICD_BASE + GICD_CTLR_OFF, o_dct);
  wr32(TMR_BASE + TMR_CTRL, 0u);
  wr32(TMR_BASE + TMR_RELOAD, o_treload);
  wr32(TMR_BASE + TMR_CTRL, o_tctrl);
  errors += check_eq("UARTCR restored", o_cr, rd32(U(UARTCR)));
  errors += check_eq("UARTLCR_H restored", o_lcrh, rd32(U(UARTLCR_H)));

  printf("Total number of pl011 error injection errors: %d\n", errors);
  if (errors == 0) { printf("TEST PASSED\n"); TEST_PASS(); }
  else             { printf("TEST FAILED\n"); TEST_FAIL(); }
  while (1) { }
  return 0;
}
