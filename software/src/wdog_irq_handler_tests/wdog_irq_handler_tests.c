//==============================================================================
// wdog_irq_handler_tests.c -- MegaSoC watchdog WDOGINT taken as a real
//                             asynchronous CPU IRQ (tc_wdog_irq_handler)
//
// Written 2026-11-24 (Watchdog 8-path close-out, Phase 3, test-agent) from
// verif/spec/megasoc_spec.md 5 row 96, 5.3.1 W5 (WDOGINTCLR clears the
// interrupt, WDOGINT drops), 5.3.3 R5 (WDOGINT -> PERI_IRQS[59] -> CPU_IRQS[64]
// -> megasoc_irq_sync -> GIC ID 96), R6 (level-sensitive) and the contract
// gic400_programmers_model.cpu_interface GICC_IAR/GICC_EOIR. No RTL read.
//
// vplan: MEGASOC-IRQ-007 (watchdog_irq), vehicle of MEGASOC-IRQ-025.
//
// Vector path reused (copied approach, nothing shared modified) from
// gic_vector_table_delivery_tests / cmsdk_uart_irq_handler_tests: vect_64.s
// IRQ slot -> gic400.c irq_handler() reads GICC_IAR, calls the handler
// registered with gic_install_handler() with the IAR id, writes GICC_EOIR with
// the IAR value, loops until GICC_IAR is spurious, then eret. PSTATE.I is
// unmasked with enable_irq(). GICD_IPRIORITYR / ITARGETSR are only read.
//
// Set-up: GICD_CTLR=1, GICC_CTLR=1, PMR=0xFF; ICFGR6 bit 1 = 0 (level, checked);
// SPI 96 priority (read) < PMR; SPI 96 enabled; WDOGCONTROL.RESEN=0,
// WDOGLOAD = L = 0x20000; PSTATE.I unmasked; WDOGCONTROL=0x1. Main waits on the
// handler flag (bounded with TIMER0, never reads GIC or watchdog while waiting).
// Handler (first entry): VALUE, RIS and SPI 96 active bit read, WDOGINTCLR,
// RIS/MIS read; results latched, markers printed after return.
// After the flag: L/4 more SYS_CLK cycles with IRQs open (re-entry window, the
// next expiry is L after the kick), then entries counted, SPI 96 pending and
// active read, WDOGCONTROL=0, PSTATE.I masked, GICC_IAR must be spurious.
// No GICD_ICPENDR write anywhere.
// Markers: WDOGCOV:IRQH:{handler_entered_async,iar_id_96,
//          handler_intclr_clears_ris_mis,eoi_96,clean_return,spi96_no_reentry}
// Record:  WDOGREC:IRQ_LATENCY:<load_minus_value>
// Knobs: TEST_VERBOSITY=1. Expected sim length: boot + < 1 ms.
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "sys_intr_map.h"
#include "gic400.h"
#include "irq.h"
#include "wdog_common.h"

#define V   "MEGASOC-IRQ-007"
#define CP  "IRQH"
#define L   0x00020000u
#define MAX_IRQ_ID    512u
#define RUNAWAY_LIMIT 20

static volatile int      g_calls, g_unexpected, g_unexp_id, g_flag;
static volatile uint32_t g_iar_id, g_val, g_ris_entry, g_act_entry, g_ris_after, g_mis_after;
static volatile int      g_abort_count;

void abort_handler(void) { g_abort_count++; }

static void wdog_irq(int num, int source)
{
  (void)source;
  g_calls++;
  if ((unsigned)num != WD_SPI) {
    g_unexpected++;
    g_unexp_id = num;
    gic_disable((unsigned)num);
    return;
  }
  if (g_calls == 1) {
    g_iar_id = (uint32_t)num;                       // GICC_IAR id from irq_handler()
    g_val = wd_rd(WD_VALUE);
    g_ris_entry = wd_rd(WD_RIS);
    g_act_entry = gicd_bit(GICD_ISACTIVER_OFF, WD_SPI);
    wd_wr(WD_INTCLR, 1u);                           // kick: WDOGINT drops (W5)
    g_ris_after = wd_rd(WD_RIS);
    g_mis_after = wd_rd(WD_MIS);
    g_flag = 1;
  } else {
    wd_wr(WD_INTCLR, 1u);                           // unexpected re-entry: stop a storm
  }
  if (g_calls >= RUNAWAY_LIMIT) gic_disable(WD_SPI);
}

int main(void)
{
  int errors = 0, e;
  unsigned id;
  uint64_t daif0, daif_after;
  uint32_t o_dct, o_cct, o_pmr, pmr, prio, tgt, edge, t0, entered, calls, pend, act, iar;

  UartStdOutInit();
  printf("MegaSoC watchdog real IRQ handler test (tc_wdog_irq_handler), vplan %s\n", V);
  daif0 = read_daif();
  disable_irq();
  ref_start();
  wd_quiesce();
  errors += ck(V, "WATCHDOG_INTR (sys_intr_map.h) = 96", WD_SPI, (uint32_t)WATCHDOG_INTR);

  // ---- GIC set-up (no ICPENDR / IPRIORITYR / ITARGETSR writes) ----
  o_dct = rd32(GICD_BASE + GICD_CTLR_OFF);
  o_cct = rd32(GICC_BASE + GICC_CTLR_OFF);
  o_pmr = rd32(GICC_BASE + GICC_PMR_OFF);
  for (id = 0; id < MAX_IRQ_ID; id++) gic_install_handler(id, &wdog_irq);
  wr32(GICD_BASE + GICD_CTLR_OFF, o_dct | 1u);
  wr32(GICC_BASE + GICC_CTLR_OFF, o_cct | 1u);
  wr32(GICC_BASE + GICC_PMR_OFF, 0xFFu);
  pmr = rd32(GICC_BASE + GICC_PMR_OFF) & 0xFFu;
  prio = gic_byte(GICD_IPRIORITYR_OFF, WD_SPI);
  tgt = gic_byte(GICD_ITARGETSR_OFF, WD_SPI);
  edge = gic_icfgr_edge(WD_SPI);
  printf("[%s] set-up: PMR=0x%x prio96=0x%x itargets96=0x%x (info) icfgr_edge=%u\n", V,
         (unsigned)pmr, (unsigned)prio, (unsigned)tgt, (unsigned)edge);
  errors += ck(V, "GICD_ICFGR6 bit 1 = 0 (SPI 96 level)", 0u, edge);
  errors += ck_true(V, "SPI 96 priority above GICC_PMR (prio < PMR)", prio < pmr);
  errors += ck(V, "SPI 96 not pending before the stimulus", 0u, gic_pend(WD_SPI));
  gic_enable(WD_SPI);
  errors += ck(V, "SPI 96 enabled", 1u, gicd_bit(GICD_ISENABLER_OFF, WD_SPI));
  if (errors) {
    printf("[%s] FAIL: set-up checks failed, stimulus not applied\n", V);
    goto restore;
  }

  // ---- stimulus: real watchdog expiry ----
  g_calls = 0; g_unexpected = 0; g_unexp_id = -1; g_flag = 0; g_abort_count = 0;
  g_iar_id = 0xFFFFu; g_val = 0; g_ris_entry = 0; g_act_entry = 0;
  g_ris_after = 0xFFu; g_mis_after = 0xFFu;
  wd_wr(WD_LOAD, L);
  enable_irq();
  errors += ck(V, "PSTATE.I unmasked", 0u, (uint32_t)((read_daif() >> 7) & 1u));
  wd_wr(WD_CTRL, WD_INTEN);                         // RESEN=0
  t0 = ref_now();
  while (!g_flag && (uint32_t)(ref_now() - t0) < 4u * (L + 1u)) { }   // TIMER0 only
  entered = (uint32_t)g_flag;
  if (entered) ref_wait(L / 4u);                    // re-entry window, IRQs still open
  calls = (uint32_t)g_calls;
  daif_after = read_daif();
  pend = gic_pend(WD_SPI);
  act = gicd_bit(GICD_ISACTIVER_OFF, WD_SPI);
  wd_wr(WD_CTRL, 0u);
  disable_irq();
  iar = rd32(GICC_BASE + GICC_IAR_OFF) & IAR_ID_MASK;
  if (iar != SPURIOUS_ID) wr32(GICC_BASE + GICC_EOIR_OFF, iar);

  printf("[%s] calls=%u iar=%u ris_entry=0x%x act_entry=%u ris/mis after clr=0x%x/0x%x\n", V,
         (unsigned)calls, (unsigned)g_iar_id, (unsigned)g_ris_entry, (unsigned)g_act_entry,
         (unsigned)g_ris_after, (unsigned)g_mis_after);
  printf("[%s] after return: pend=%u act=%u iar=%u\n", V, (unsigned)pend, (unsigned)act, (unsigned)iar);
  if (entered) printf("WDOGREC:IRQ_LATENCY:%u\n", (unsigned)(L - g_val));

  // (1) handler entered asynchronously, by a real expiry
  e  = ck(V, "handler entered within 4*(L+1) cycles (main polled TIMER0 only)", 1u, entered);
  e += ck(V, "WDOGRIS[0]=1 at handler entry (real expiry)", 1u, g_ris_entry & 1u);
  if (e == 0) cov(CP, "handler_entered_async");
  errors += e;
  // (2) GICC_IAR id
  e  = ck(V, "GICC_IAR id in handler", WD_SPI, g_iar_id);
  e += ck(V, "no unexpected IRQ id", 0u, (uint32_t)g_unexpected);
  if (e == 0) cov(CP, "iar_id_96");
  errors += e;
  // (3) WDOGINTCLR in handler clears RIS/MIS
  e  = ck(V, "WDOGRIS[0] after WDOGINTCLR in handler", 0u, g_ris_after & 1u);
  e += ck(V, "WDOGMIS[0] after WDOGINTCLR in handler", 0u, g_mis_after & 1u);
  if (entered && e == 0) cov(CP, "handler_intclr_clears_ris_mis");
  errors += e;
  // (4) EOI 96: active in the handler, not active after return, IAR spurious
  e  = ck(V, "SPI 96 active inside the handler (acknowledged)", 1u, g_act_entry);
  e += ck(V, "SPI 96 not active after return (GICC_EOIR 96 written)", 0u, act);
  e += ck(V, "GICC_IAR spurious after return", SPURIOUS_ID, iar);
  if (entered && e == 0) cov(CP, "eoi_96");
  errors += e;
  // (5) clean return: back in main with PSTATE.I restored unmasked, no abort
  e  = ck(V, "PSTATE.I still unmasked after eret", 0u, (uint32_t)((daif_after >> 7) & 1u));
  e += ck(V, "no CPU abort", 0u, (uint32_t)g_abort_count);
  if (entered && e == 0) cov(CP, "clean_return");
  errors += e;
  // (6) entered once, SPI 96 not pending after return, before CONTROL=0
  e  = ck(V, "handler entries before WDOGCONTROL=0", 1u, calls);
  e += ck(V, "SPI 96 not pending after return (GICD_ISPENDR3 bit 0)", 0u, pend);
  if (entered && e == 0) cov(CP, "spi96_no_reentry");
  errors += e;
  if (errors == 0) printf("[%s] PASS: watchdog expiry taken as IRQ 96, cleared, EOI, clean return\n", V);

restore:
  disable_irq();
  wd_quiesce();
  gic_disable(WD_SPI);
  for (id = 0; id < MAX_IRQ_ID; id++) gic_install_handler(id, 0);
  wr32(GICC_BASE + GICC_PMR_OFF, o_pmr);
  wr32(GICC_BASE + GICC_CTLR_OFF, o_cct);
  wr32(GICD_BASE + GICD_CTLR_OFF, o_dct);
  ref_stop();
  if (((daif0 >> 7) & 1u) == 0u) enable_irq();

  printf("Total number of wdog irq handler errors: %d\n", errors);
  if (errors == 0) { printf("TEST PASSED\n"); TEST_PASS(); }
  else             { printf("TEST FAILED\n"); TEST_FAIL(); }
  while (1) { }
  return 0;
}
