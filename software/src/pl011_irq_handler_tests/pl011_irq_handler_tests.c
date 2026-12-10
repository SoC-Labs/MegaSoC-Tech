//==============================================================================
// pl011_irq_handler_tests.c -- MegaSoC PL011 RX interrupt, pad loopback to
//                              real CPU IRQ handler (tc_pl011_irq_handler)
//
// Written by test-agent from verif/spec/megasoc_spec.md 5 (rows 104, 106,
// 108), 5.2.1 (RX/TX FIFO-level interrupts, receive timeout) and 5.2.2
// interrupt_closed_loop row, verif/spec/megasoc_interface_contract.yaml
// pl011_programmers_model.behaviour.rx_interrupt / receive_timeout +
// megasoc_integration.interrupts + errata_r1p5 (179060). Scaffolding idea
// from the orphan legacy test pl011_uart_tests.c (left untouched) and the
// real-handler pattern of gpio_irq_handler_tests.c. PL011 is a black box.
//
// vplan: MEGASOC-PL011-006 (pl011_rx_irq_real_handler_pad_loopback)
//
// Stimulus: UARTCR.LBE=0, FEN=1, IBRD=IRQ_IBRD 8N1, UARTIFLS RXIFLSEL=b000
// (RX trigger at 1/8 = 4 of 32 entries), UARTIMSC = RXIM|RTIM. A known text
// goes out on PL011_UARTTXD and comes back on PL011_UARTRXD through the
// bench pad loop. It is sent in two parts: n-2 bytes (FIFO-level RX
// interrupts, 4 entries each), then, once those are all received, a 2-byte
// tail that stays below the RX level so only the receive timeout (RT)
// can deliver it.
//
// Handler (one C function, registered with gic_install_handler() for every
// interrupt id so that any unexpected id is seen): reached only through the
// exception vector table (vect_64.s -> irq_handler() in gic400.c, which
// reads GICC_IAR, calls the handler, writes GICC_EOIR). It reads UARTMIS,
// drains the RX FIFO until UARTFR.RXFE=1, writes UARTICR = RXIC|RTIC
// directly (no read-modify-write, erratum 179060), re-drains if a byte
// arrived meanwhile, and records UARTRIS.RX after the clear.
// Main never polls UART or GIC status while waiting: it watches the
// handler's byte count and TIMER1 (time-out only).
//
// Phase A: SPI 104 (UARTRXINTR) and SPI 106 (UARTRTINTR) enabled, SPI 108
//          disabled. Expect entries with id 104 (UARTMIS.RX seen) and 106
//          (UARTMIS.RT seen, the tail).
// Phase B: only SPI 108 (UARTINTR, combined) enabled. Expect entries with
//          id 108 that see both UARTMIS.RX and UARTMIS.RT.
// Checks per phase (all tagged [MEGASOC-PL011-006]):
//   received bytes == sent text, in order, UARTDR[11:8]=0 for all;
//   handler entered >=1 per expected id, never with an id outside the
//   phase's enabled set, never without RX/RT in UARTMIS, never without at
//   least one byte to drain (no spurious entry);
//   UARTRIS.RX=0 right after the handler's UARTICR write;
//   after return: UARTRIS RX/RT=0, SPI 104/106/108 not pending, not active,
//   GICC_IAR returns 1023; no CPU abort; PSTATE.I restored.
// Markers: UARTCOV:PL011_IRQ:HANDLER:<id>, UARTCOV:PL011_IRQ:RXMIS_SEEN,
//          UARTCOV:PL011_IRQ:RTMIS_SEEN:<id>, UARTCOV:PL011_IRQ:DATA_MATCH:<A|B>.
// No GICD_IPRIORITYRn / GICD_IGROUPRn access (reset defaults are used, as
// in gpio_irq_handler_tests).
//
// Knobs: TEST_VERBOSITY=1, IRQ_IBRD (default 4), IRQ_WAIT_CYC (default
// 2000000 PCLK cycles per wait).
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "sys_memory_map.h"
#include "sys_intr_map.h"
#include "gic400.h"
#include "irq.h"
#include <stdio.h>
#include <stdint.h>

#define V "MEGASOC-PL011-006"

#ifndef IRQ_IBRD
#define IRQ_IBRD 4u
#endif
#ifndef IRQ_WAIT_CYC
#define IRQ_WAIT_CYC 2000000u
#endif
#define RUNAWAY_LIMIT 200
#define MAX_IRQ_ID    512u
#define BUF_LEN       64u

#define UART_BASE   0x4000A000UL
#define UARTDR      0x00UL
#define UARTRSR     0x04UL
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

#define FR_BUSY  (1u << 3)
#define FR_RXFE  (1u << 4)
#define FR_TXFF  (1u << 5)
#define FR_TXFE  (1u << 7)
#define CR_RUN   ((1u << 0) | (1u << 8) | (1u << 9))   // UARTEN|TXE|RXE, LBE=0
#define LCRH_8N1_FEN ((3u << 5) | (1u << 4))
#define IFLS_RX_1_8_TX_1_2 0x02u                        // RXIFLSEL=b000, TXIFLSEL=b010
#define INT_RX   (1u << 4)
#define INT_RT   (1u << 6)
#define INT_ALL  0x7FFu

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
#define GICD_ISACTIVER_OFF   0x300UL
#define GICD_ICACTIVER_OFF   0x380UL
#define GICC_CTLR_OFF        0x00UL
#define GICC_PMR_OFF         0x04UL
#define GICC_IAR_OFF         0x0CUL
#define GICC_EOIR_OFF        0x10UL
#define IAR_ID_MASK          0x3FFu
#define SPURIOUS_ID          1023u

static inline uint32_t rd32(unsigned long a)
{ uint32_t v; __asm__ volatile ("ldr %w0, [%1]" : "=r"(v) : "r"(a) : "memory"); return v; }
static inline void wr32(unsigned long a, uint32_t v)
{ __asm__ volatile ("str %w0, [%1]" : : "r"(v), "r"(a) : "memory");
  __asm__ volatile ("dsb sy" ::: "memory"); }
static inline uint64_t read_daif(void)
{ uint64_t v; __asm__ volatile ("mrs %0, daif" : "=r"(v) :: "memory"); return v; }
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

// The three PL011 SPIs this test uses: index 0 = RX 104, 1 = RT 106, 2 = INTR 108
static const unsigned int k_spi[3] = { PL011_UARTRXINTR, PL011_UARTRTINTR, PL011_UARTINTR };
static uint32_t sv_en[3];

// --------------------------------------------------------- handler state --
static volatile uint32_t g_allowed;          // bit i: k_spi[i] expected this phase
static volatile int      g_calls;
static volatile int      g_calls_id[3];
static volatile uint32_t g_mis_or[3];
static volatile int      g_unexpected;
static volatile int      g_unexp_id;
static volatile int      g_no_mis;           // entries with neither RXMIS nor RTMIS
static volatile int      g_no_data;          // entries that drained nothing
static volatile uint32_t g_dr_err;
static volatile uint32_t g_ris_rx_after;
static volatile unsigned int g_cnt;
static volatile uint8_t  g_buf[BUF_LEN];
static volatile int      g_abort_count;

void abort_handler(void) { g_abort_count++; }

static void pl011_irq(int num, int source)
{
  int idx = -1, i, loops = 0;
  unsigned int n = 0, guard;
  uint32_t mis, d;
  (void)source;

  g_calls++;
  for (i = 0; i < 3; i++) if ((unsigned int)num == k_spi[i]) idx = i;
  if (idx < 0 || !(g_allowed & (1u << idx))) {
    g_unexpected++;
    g_unexp_id = num;
    gicd_set(GICD_ICENABLER_OFF, (unsigned int)num);   // stop a storm; FAIL later
    return;
  }
  g_calls_id[idx]++;
  mis = rd32(U(UARTMIS));
  g_mis_or[idx] |= mis;
  if (!(mis & (INT_RX | INT_RT))) g_no_mis++;

  do {
    for (guard = 0; guard < 2u * BUF_LEN; guard++) {
      if (rd32(U(UARTFR)) & FR_RXFE) break;
      d = rd32(U(UARTDR)) & 0xFFFu;
      g_dr_err |= d & 0xF00u;
      if (g_cnt < BUF_LEN) g_buf[g_cnt] = (uint8_t)d;
      g_cnt++;
      n++;
    }
    wr32(U(UARTICR), INT_RX | INT_RT);     // direct write, erratum 179060
  } while (!(rd32(U(UARTFR)) & FR_RXFE) && ++loops < 4);
  g_ris_rx_after |= rd32(U(UARTRIS)) & INT_RX;
  if (n == 0) g_no_data++;

  if (g_calls >= RUNAWAY_LIMIT)
    for (i = 0; i < 3; i++) gicd_set(GICD_ICENABLER_OFF, k_spi[i]);
}

static void reset_state(uint32_t allowed)
{
  int i;
  g_allowed = allowed;
  g_calls = 0; g_unexpected = 0; g_unexp_id = -1; g_no_mis = 0; g_no_data = 0;
  g_dr_err = 0; g_ris_rx_after = 0; g_cnt = 0; g_abort_count = 0;
  for (i = 0; i < 3; i++) { g_calls_id[i] = 0; g_mis_or[i] = 0; }
  for (i = 0; i < (int)BUF_LEN; i++) g_buf[i] = 0;
}

static void drain_rx(void)
{
  unsigned int g;
  for (g = 0; g < 80u; g++) {
    if (rd32(U(UARTFR)) & FR_RXFE) break;
    (void)rd32(U(UARTDR));
  }
}

#define FRAME_CYC (10u * 16u * IRQ_IBRD)

static int uart_setup(void)
{
  int ok = wait_reg(U(UARTFR), FR_TXFE | FR_BUSY, FR_TXFE, 64u * FRAME_CYC + 20000u);
  wr32(U(UARTCR), 0u);
  wr32(U(UARTLCR_H), 0u);                  // FEN=0 flushes the FIFOs
  wr32(U(UARTIBRD), IRQ_IBRD);
  wr32(U(UARTFBRD), 0u);
  wr32(U(UARTLCR_H), LCRH_8N1_FEN);        // latches IBRD/FBRD
  wr32(U(UARTIFLS), IFLS_RX_1_8_TX_1_2);
  drain_rx();
  wr32(U(UARTRSR), 0u);
  wr32(U(UARTICR), INT_ALL);
  wr32(U(UARTIMSC), INT_RX | INT_RT);
  wr32(U(UARTCR), CR_RUN);
  return ok;
}

// Main-side wait: handler byte count or time-out. No UART/GIC reads here.
static int wait_count(unsigned int target, uint32_t max_cyc)
{
  uint32_t t0 = tmr_now(), it = 0;
  while (g_cnt < target) {
    if ((uint32_t)(tmr_now() - t0) > max_cyc || it++ > max_cyc) return 0;
  }
  return 1;
}

static int send_bytes(const char *s, unsigned int n)
{
  unsigned int i;
  for (i = 0; i < n; i++) {
    if (!wait_reg(U(UARTFR), FR_TXFF, 0u, 40u * FRAME_CYC)) return 0;
    wr32(U(UARTDR), (uint8_t)s[i]);
  }
  return 1;
}

static int run_phase(const char *tag, const char *msg, uint32_t allowed)
{
  int e = 0, i, mism = 0;
  unsigned int n = 0, k;
  uint32_t iar;
  char w[72];

  while (msg[n]) n++;
  printf("[%s] phase %s: %u bytes over pads, SPIs enabled mask 0x%x (104/106/108)\n",
         V, tag, n, (unsigned)allowed);

  disable_irq();
  snprintf(w, sizeof(w), "%s: TX idle before setup", tag);
  e += check_eq(w, 1, uart_setup());
  reset_state(allowed);
  for (i = 0; i < 3; i++) {
    gicd_set(GICD_ICENABLER_OFF, k_spi[i]);
    gicd_set(GICD_ICPENDR_OFF,   k_spi[i]);
    gicd_set(GICD_ICACTIVER_OFF, k_spi[i]);
  }
  for (i = 0; i < 3; i++) {
    snprintf(w, sizeof(w), "%s: SPI %u idle before stimulus", tag, k_spi[i]);
    e += check_eq(w, 0, gicd_bit(GICD_ISPENDR_OFF, k_spi[i]));
  }
  snprintf(w, sizeof(w), "%s: UARTRIS RX/RT clear before stimulus", tag);
  e += check_eq(w, 0, rd32(U(UARTRIS)) & (INT_RX | INT_RT));
  for (i = 0; i < 3; i++)
    if (allowed & (1u << i)) gicd_set(GICD_ISENABLER_OFF, k_spi[i]);

  enable_irq();
  snprintf(w, sizeof(w), "%s: PSTATE.I unmasked", tag);
  e += check_eq(w, 0, (read_daif() >> 7) & 1u);

  // Part 1: n-2 bytes -> FIFO-level RX interrupts (4 entries each)
  snprintf(w, sizeof(w), "%s: TX accepts part 1", tag);
  e += check_eq(w, 1, send_bytes(msg, n - 2u));
  snprintf(w, sizeof(w), "%s: part 1 received by handler", tag);
  e += check_eq(w, 1, wait_count(n - 2u, IRQ_WAIT_CYC));
  // Part 2: 2-byte tail, below the RX level -> receive timeout only
  snprintf(w, sizeof(w), "%s: TX accepts tail", tag);
  e += check_eq(w, 1, send_bytes(msg + n - 2u, 2u));
  snprintf(w, sizeof(w), "%s: tail received by handler (RT)", tag);
  e += check_eq(w, 1, wait_count(n, IRQ_WAIT_CYC));
  delay_cyc(64u * 16u * IRQ_IBRD + 20000u);  // late or spurious entries show up here
  disable_irq();

  // Data
  snprintf(w, sizeof(w), "%s: received byte count", tag);
  e += check_eq(w, n, g_cnt);
  for (k = 0; k < n && k < BUF_LEN; k++)
    if (g_buf[k] != (uint8_t)msg[k]) {
      if (mism++ < 4) printf("[%s] %s: byte %u expected 0x%02x got 0x%02x\n",
                             V, tag, k, (unsigned)(uint8_t)msg[k], (unsigned)g_buf[k]);
    }
  snprintf(w, sizeof(w), "%s: received text == sent text", tag);
  e += check_eq(w, 0, (unsigned)mism);
  snprintf(w, sizeof(w), "%s: UARTDR[11:8]=0 on all bytes", tag);
  e += check_eq(w, 0, g_dr_err);
  if (mism == 0 && g_cnt == n && g_dr_err == 0) printf("UARTCOV:PL011_IRQ:DATA_MATCH:%s\n", tag);

  // Handler accounting
  printf("[%s] %s: entries %d (104:%d 106:%d 108:%d), MIS seen 0x%x/0x%x/0x%x\n", V, tag,
         g_calls, g_calls_id[0], g_calls_id[1], g_calls_id[2],
         (unsigned)g_mis_or[0], (unsigned)g_mis_or[1], (unsigned)g_mis_or[2]);
  snprintf(w, sizeof(w), "%s: no unexpected IRQ id (last %d)", tag, g_unexp_id);
  e += check_eq(w, 0, (unsigned)g_unexpected);
  snprintf(w, sizeof(w), "%s: no entry without RXMIS/RTMIS", tag);
  e += check_eq(w, 0, (unsigned)g_no_mis);
  snprintf(w, sizeof(w), "%s: no entry without data", tag);
  e += check_eq(w, 0, (unsigned)g_no_data);
  snprintf(w, sizeof(w), "%s: UARTRIS.RX=0 after handler UARTICR", tag);
  e += check_eq(w, 0, g_ris_rx_after);
  for (i = 0; i < 3; i++) {
    if (!(allowed & (1u << i))) {
      snprintf(w, sizeof(w), "%s: no entry for disabled SPI %u", tag, k_spi[i]);
      e += check_eq(w, 0, (unsigned)g_calls_id[i]);
      continue;
    }
    snprintf(w, sizeof(w), "%s: handler entered for SPI %u", tag, k_spi[i]);
    e += check_eq(w, 1, g_calls_id[i] > 0);
    if (g_calls_id[i] > 0) printf("UARTCOV:PL011_IRQ:HANDLER:%u\n", k_spi[i]);
  }
  if (allowed & 1u) {
    snprintf(w, sizeof(w), "%s: UARTMIS.RX seen in SPI 104 entries", tag);
    e += check_eq(w, INT_RX, g_mis_or[0] & INT_RX);
    if (g_mis_or[0] & INT_RX) printf("UARTCOV:PL011_IRQ:RXMIS_SEEN\n");
  }
  if (allowed & 2u) {
    snprintf(w, sizeof(w), "%s: UARTMIS.RT seen in SPI 106 entries", tag);
    e += check_eq(w, INT_RT, g_mis_or[1] & INT_RT);
    if (g_mis_or[1] & INT_RT) printf("UARTCOV:PL011_IRQ:RTMIS_SEEN:106\n");
  }
  if (allowed & 4u) {
    snprintf(w, sizeof(w), "%s: UARTMIS RX and RT seen in SPI 108 entries", tag);
    e += check_eq(w, INT_RX | INT_RT, g_mis_or[2] & (INT_RX | INT_RT));
    if (g_mis_or[2] & INT_RX) printf("UARTCOV:PL011_IRQ:RXMIS_SEEN\n");
    if (g_mis_or[2] & INT_RT) printf("UARTCOV:PL011_IRQ:RTMIS_SEEN:108\n");
  }

  // State after return
  snprintf(w, sizeof(w), "%s: UARTRIS RX/RT=0 after return", tag);
  e += check_eq(w, 0, rd32(U(UARTRIS)) & (INT_RX | INT_RT));
  snprintf(w, sizeof(w), "%s: RX FIFO empty after return", tag);
  e += check_eq(w, FR_RXFE, rd32(U(UARTFR)) & FR_RXFE);
  for (i = 0; i < 3; i++) {
    snprintf(w, sizeof(w), "%s: SPI %u not pending after return", tag, k_spi[i]);
    e += check_eq(w, 0, gicd_bit(GICD_ISPENDR_OFF, k_spi[i]));
    snprintf(w, sizeof(w), "%s: SPI %u not active after return", tag, k_spi[i]);
    e += check_eq(w, 0, gicd_bit(GICD_ISACTIVER_OFF, k_spi[i]));
  }
  iar = rd32(GICC_BASE + GICC_IAR_OFF) & IAR_ID_MASK;
  if (iar != SPURIOUS_ID) wr32(GICC_BASE + GICC_EOIR_OFF, iar);
  snprintf(w, sizeof(w), "%s: GICC_IAR spurious after return", tag);
  e += check_eq(w, SPURIOUS_ID, iar);
  snprintf(w, sizeof(w), "%s: no CPU abort", tag);
  e += check_eq(w, 0, (unsigned)g_abort_count);

  for (i = 0; i < 3; i++) gicd_set(GICD_ICENABLER_OFF, k_spi[i]);
  wr32(U(UARTIMSC), 0u);
  printf("[%s] phase %s: %d errors\n", V, tag, e);
  return e;
}

static const char k_msg_a[] = "PL011-006 phase A: SPI104+106!";
static const char k_msg_b[] = "PL011-006 phase B: SPI108 comb";

int main(void)
{
  int errors = 0;
  unsigned int i;
  uint64_t daif0;
  uint32_t o_cr, o_lcrh, o_imsc, o_ibrd, o_fbrd, o_ifls;
  uint32_t o_dct, o_cct, o_pmr, o_tctrl, o_treload;

  UartStdOutInit();
  printf("MegaSoC PL011 pad RX -> GIC -> CPU IRQ handler test (tc_pl011_irq_handler)\n");
  printf("vplan: %s\n", V);
  daif0 = read_daif();
  disable_irq();

  errors += check_eq("UART base == SYS_PL011_UART", UART_BASE, (unsigned long long)SYS_PL011_UART);
  errors += check_eq("PL011 RX SPI id", 104, PL011_UARTRXINTR);
  errors += check_eq("PL011 RT SPI id", 106, PL011_UARTRTINTR);
  errors += check_eq("PL011 combined SPI id", 108, PL011_UARTINTR);

  o_cr = rd32(U(UARTCR)); o_lcrh = rd32(U(UARTLCR_H)); o_imsc = rd32(U(UARTIMSC));
  o_ibrd = rd32(U(UARTIBRD)); o_fbrd = rd32(U(UARTFBRD)); o_ifls = rd32(U(UARTIFLS));
  o_tctrl = rd32(TMR_BASE + TMR_CTRL); o_treload = rd32(TMR_BASE + TMR_RELOAD);
  o_dct = rd32(GICD_BASE + GICD_CTLR_OFF);
  o_cct = rd32(GICC_BASE + GICC_CTLR_OFF);
  o_pmr = rd32(GICC_BASE + GICC_PMR_OFF);
  for (i = 0; i < 3u; i++) sv_en[i] = gicd_bit(GICD_ISENABLER_OFF, k_spi[i]);

  tmr_start();
  {
    uint32_t a = tmr_now();
    delay_cyc(64u);
    errors += check_eq("TIMER1 counts (time base)", 1, (uint32_t)(tmr_now() - a) >= 64u);
  }

  for (i = 0; i < MAX_IRQ_ID; i++) gic_install_handler(i, &pl011_irq);
  wr32(GICD_BASE + GICD_CTLR_OFF, o_dct | 1u);
  wr32(GICC_BASE + GICC_CTLR_OFF, o_cct | 1u);
  wr32(GICC_BASE + GICC_PMR_OFF, 0xFFu);

  errors += run_phase("A", k_msg_a, 0x3u);   // SPI 104 + 106
  errors += run_phase("B", k_msg_b, 0x4u);   // SPI 108 only

  // Restore
  disable_irq();
  wait_reg(U(UARTFR), FR_TXFE | FR_BUSY, FR_TXFE, 64u * FRAME_CYC + 20000u);
  wr32(U(UARTCR), 0u);
  drain_rx();
  wr32(U(UARTIBRD), o_ibrd);
  wr32(U(UARTFBRD), o_fbrd);
  wr32(U(UARTLCR_H), o_lcrh);
  wr32(U(UARTIFLS), o_ifls);
  wr32(U(UARTIMSC), o_imsc);
  wr32(U(UARTICR), INT_ALL);
  wr32(U(UARTCR), o_cr);
  for (i = 0; i < 3u; i++) {
    gicd_set(GICD_ICENABLER_OFF, k_spi[i]);
    gicd_set(GICD_ICPENDR_OFF,   k_spi[i]);
    gicd_set(GICD_ICACTIVER_OFF, k_spi[i]);
    if (sv_en[i]) gicd_set(GICD_ISENABLER_OFF, k_spi[i]);
  }
  for (i = 0; i < MAX_IRQ_ID; i++) gic_install_handler(i, 0);
  wr32(GICC_BASE + GICC_PMR_OFF, o_pmr);
  wr32(GICC_BASE + GICC_CTLR_OFF, o_cct);
  wr32(GICD_BASE + GICD_CTLR_OFF, o_dct);
  wr32(TMR_BASE + TMR_CTRL, 0u);
  wr32(TMR_BASE + TMR_RELOAD, o_treload);
  wr32(TMR_BASE + TMR_CTRL, o_tctrl);
  if (((daif0 >> 7) & 1u) == 0u) enable_irq();
  errors += check_eq("DAIF restored", daif0, read_daif());
  errors += check_eq("UARTIFLS restored", o_ifls, rd32(U(UARTIFLS)));

  printf("Total number of pl011 irq handler errors: %d\n", errors);
  if (errors == 0) { printf("TEST PASSED\n"); TEST_PASS(); }
  else             { printf("TEST FAILED\n"); TEST_FAIL(); }
  while (1) { }
  return 0;
}
