//==============================================================================
// qspi_manual_irq_clkdiv_tests.c -- MegaSoC QSPI manual-mode interrupt and
//                                   CLK_DIV test, run from DRAM.
//
// Phase A of the 2026-11-30 QSPI close-out plan. Uses the same method as
// qspi_manual_mode_tests (MEGASOC-REG-010): the XIP-off session runs from
// DRAM (qspi_dram_exec.scat), the page-table lines and every page the
// session touches are warmed first, and prefetch is drained, so nothing
// fetches from flash while CTRL.XIP_ACTIVE=0. The flash stays in XIP mode
// (no opcode, mode 0xA0); every manual command is that no-opcode read.
//
// Targeted vplan items
//   MEGASOC-REG-011 part 2b  STATUS.IRQ_CLR written while the "finished"
//       interrupt is pending clears it and self-clears (reads back 0).
//   MEGASOC-IRQ-011  IRQ_QSPI_FINISHED -> GIC SPI 109 (INTID 109, IRQS[77]):
//       pending after STATUS.BUSY falls, not pending after STATUS.IRQ_CLR.
//   MEGASOC-CRP-013  CLK_DIV 0x01, 0x02, 0x00 each give a working manual
//       read; the SCLK period at the pad is measured by the bench
//       (megasoc_qspi_sclk_div_monitor.sv, SUMMARY (CRP-013/CONN-021)).
//       A write of 0x00 is clamped by the hardware: it reads back 0x01 and
//       SCLK runs at HCLK/2, the same as 0x01 (there is no HCLK passthrough;
//       verif/spec/megasoc_spec.md §5.14 property 6 and the contract). 0x00
//       is still written because it is the coverage point; the readback
//       check expects 0x01 for it, and 0x01/0x02 expect themselves.
//   MEGASOC-CONN-021 read half: nCS framing / no IO contention over the
//       manual reads, from the same bench monitor and
//       megasoc_qspi_pad_boundary.sv.
//
// Sequence inside the DRAM routine (interrupts masked, GICD_CTLR=1 so the
// distributor shows pending state; SPI 109 is NOT enabled, nothing is
// forwarded to the CPU)
//   1. CTRL.XIP_ACTIVE=0.
//   2. Baseline: write STATUS.IRQ_CLR; SPI 109 must read not pending (XIP
//      fetches before step 1 may have left it set).
//   3. Manual read #0 (first selected address) at the bootloader CLK_DIV.
//      After BUSY falls SPI 109 must go pending (IRQ-011).
//   4. REG-011 2b: write STATUS.IRQ_CLR while pending; STATUS bit 8 reads 0
//      straight back and SPI 109 de-pends (IRQ-011).
//   5. CLK_DIV sweep: for 0x01, 0x02, 0x00 -> write CLK_DIV, read it back,
//      manual read of a fresh address (NO_CMD=1 skips the address phase for
//      a repeated address, contract qspi_no_cmd_repeat_address_skip), check
//      the data, SPI 109 pending, IRQ_CLR, de-pend.
//   6. CLK_DIV back to its entry value, then CTRL back to its entry value.
// main() checks the recorded results against XIP reads of the same words.
//
// Manual-read addresses (run 1 finding, 2026-11-30)
//   Run 1 used fixed offsets 0x1100/0x1140/0x1180/0x11C0, which all hold
//   0x00000000, the same value a manual read that never ran can return, so
//   the data check could not fail. main() now picks the 4 addresses at run
//   time, from flash code before the session: it reads flash through XIP
//   from offset 0x1100 upwards in 0x40 steps (bounded, below 0x8000) and
//   takes the first 4 offsets whose word is neither 0x00000000 nor
//   0xFFFFFFFF, all 4 values pairwise different. The offsets are 64-byte
//   aligned (so 16-byte aligned), 22-bit and all different. If 4 such words
//   are not found the test fails before the session. The chosen offsets and
//   reference words go in non-const SRAM tables (the DRAM routine runs with
//   XIP off and must never read read-only data in flash).
//
// Register map: qspi_flash.h and megasoc_interface_contract.yaml
// qspi_programmers_model; GIC map: sys_memory_map.h. No RTL read.
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "qspi_flash.h"
#include "sys_memory_map.h"
#include <stdio.h>
#include <stdint.h>

#define DRAM_CODE __attribute__((noinline, section("qspi_dram_code")))

#define POLL_ENABLE_MAX  2000u
#define POLL_BUSY_MAX    200000u
#define GIC_POLL_MAX     200u    // same bound as gic_irq_routing_sweep_tests

#define OP_FAST_READ     0x0Bu   // opcode field; not sent while No_CMD=1
#define XIP_BASE         0x00400000UL

#define STATUS_IRQ_CLR   0x100u

#define GICD_BASE        GIC_DISTRIBUTOR_BASE
#define GICD_CTLR        (GICD_BASE + 0x000UL)
#define GICD_ISENABLER3  (GICD_BASE + 0x100UL + 3u * 4u)
#define GICD_ISPENDR3    (GICD_BASE + 0x200UL + 3u * 4u)
#define GICD_ICFGR6      (GICD_BASE + 0xC00UL + 6u * 4u)
#define SPI_QSPI         109u
#define SPI_QSPI_BIT     (1u << (SPI_QSPI % 32u))

// Manual read addresses: chosen at run time by main() (select_read_addrs),
// all different, so each takes the ADDR phase.
#define N_DIV            3u
#define N_ADDR           (1u + N_DIV)   // IRQ phase + one per divider
#define SCAN_START       0x1100u        // first flash offset scanned
#define SCAN_STEP        0x40u          // keeps offsets 16-byte aligned
#define SCAN_END         0x8000u        // bound (exclusive)
// Not const: the DRAM routine reads these with XIP off, so they must be RW
// data in SRAM, never read-only data in flash.
static volatile uint32_t div_list[N_DIV] = { 0x01u, 0x02u, 0x00u };
static volatile uint32_t irq_addr;          // IRQ-phase flash offset
static volatile uint32_t div_addr[N_DIV];   // sweep flash offsets
static volatile uint32_t ref_irq;           // XIP reference words
static volatile uint32_t ref_div[N_DIV];

// timeouts flags
#define TO_ENABLE        (1u << 0)
#define TO_BUSY          (1u << 1)

typedef struct {
  uint32_t enable_ok;     // ENABLE self-cleared
  uint32_t busy_final;    // STATUS.BUSY after the wait
  uint32_t data;          // READ_DATA[0]
  uint32_t status_done;   // STATUS after completion, before IRQ_CLR
  uint32_t pend_set;      // SPI 109 pending after BUSY fell (1 = yes)
  uint32_t pend_set_polls;
  uint32_t status_clr;    // STATUS read straight after the IRQ_CLR write
  uint32_t pend_clr;      // SPI 109 still pending after IRQ_CLR (0 = cleared)
  uint32_t pend_clr_polls;
  uint32_t div_read;      // CLK_DIV read back (sweep only)
} rd_res_t;

typedef struct {
  uint32_t ctrl_entry, ctrl_xip_off, ctrl_restored;
  uint32_t div_entry, div_restored;
  uint32_t pend_base_before;  // SPI 109 pending at XIP off, before IRQ_CLR
  uint32_t pend_base;         // after the baseline IRQ_CLR (0 = clear)
  rd_res_t irq;
  rd_res_t sweep[N_DIV];
  uint32_t timeouts;
  uint32_t done;
} qres_t;

static volatile qres_t qres;   // SRAM

extern char Image$$EXEC_DRAM$$Base[];
extern char Image$$EXEC_DRAM$$Length[];
extern uint64_t pgtbl1[];
extern uint64_t pgtbl2[];
#define PGTBL_WARM_BYTES 256u
#define DRAIN_READS      200u

//------------------------------------------------------------------------------
// DRAM-resident helpers. Plain volatile accesses only, no calls to flash.
//------------------------------------------------------------------------------
static DRAM_CODE uint32_t spi109_pending(void)
{
  return ((*(volatile uint32_t *)GICD_ISPENDR3) & SPI_QSPI_BIT) ? 1u : 0u;
}

// Poll SPI 109 until it reads 'want'. Returns the final value; *polls = reads.
static DRAM_CODE uint32_t wait_spi109(uint32_t want, volatile uint32_t *polls)
{
  uint32_t n, v = 0u;
  for (n = 1u; n <= GIC_POLL_MAX; n++) {
    v = spi109_pending();
    if (v == want) break;
  }
  *polls = (n > GIC_POLL_MAX) ? GIC_POLL_MAX : n;
  return v;
}

// One no-opcode manual read of 4 bytes at 'addr', then the interrupt
// checks: pending after BUSY falls, IRQ_CLR while pending, de-pend.
static DRAM_CODE void manual_read(volatile SL_AHB_QSPI_TypeDef *q, uint32_t addr,
                                  volatile rd_res_t *r)
{
  uint32_t cmd, v, n;

  q->SPI_ADDR = addr;
  cmd = (OP_FAST_READ & SL_AHB_QSPI_SPI_CMD_Msk)
      | SL_AHB_QSPI_SPI_CMD_Rd_Enable_Msk
      | SL_AHB_QSPI_SPI_CMD_Addr_Enable_Msk
      | (SL_AHB_QSPI_SPI_CMD_N_Dummy_Msk & (8u << SL_AHB_QSPI_SPI_CMD_N_Dummy_Pos))
      | (SL_AHB_QSPI_SPI_CMD_N_RW_Bytes_Msk & (3u << SL_AHB_QSPI_SPI_CMD_N_RW_Bytes_Pos));
  q->SPI_CMD = cmd;
  q->SPI_CMD = cmd | SL_AHB_QSPI_SPI_CMD_Enable_Msk;

  v = q->SPI_CMD;
  for (n = 1u; (v & SL_AHB_QSPI_SPI_CMD_Enable_Msk) != 0u; n++) {
    if (n >= POLL_ENABLE_MAX) { qres.timeouts |= TO_ENABLE; break; }
    v = q->SPI_CMD;
  }
  r->enable_ok = ((v & SL_AHB_QSPI_SPI_CMD_Enable_Msk) == 0u) ? 1u : 0u;

  for (n = POLL_BUSY_MAX; n != 0u; n--) {
    if ((q->STATUS & SL_AHB_QSPI_STATUS_Busy_Msk) == 0u) break;
  }
  if (n == 0u) qres.timeouts |= TO_BUSY;
  r->busy_final = q->STATUS & SL_AHB_QSPI_STATUS_Busy_Msk;
  r->data = q->READ_DATA[0];

  // IRQ-011: "finished" asserts one PCLK after BUSY falls, then the GIC
  // input synchroniser; poll with the GIC bound.
  r->status_done = q->STATUS;
  r->pend_set = wait_spi109(1u, &r->pend_set_polls);

  // REG-011 part 2b: IRQ_CLR while pending
  q->STATUS = STATUS_IRQ_CLR;
  r->status_clr = q->STATUS;
  r->pend_clr = wait_spi109(0u, &r->pend_clr_polls);
}

static DRAM_CODE void qspi_irq_clkdiv_session(void)
{
  volatile SL_AHB_QSPI_TypeDef *q = SL_QSPI;
  uint32_t ctrl0, div0, n, v;

  for (n = 0u; n < DRAIN_READS; n++) v = q->STATUS;
  (void)v;
  __asm__ volatile ("dsb sy" ::: "memory");

  ctrl0 = q->CTRL;
  div0  = q->CLK_DIV;
  qres.ctrl_entry = ctrl0;
  qres.div_entry  = div0;

  // 1. XIP off
  q->CTRL = ctrl0 & ~SL_AHB_QSPI_CTRL_XiP_Msk;
  qres.ctrl_xip_off = q->CTRL;

  // 2. Baseline clear
  qres.pend_base_before = spi109_pending();
  q->STATUS = STATUS_IRQ_CLR;
  {
    uint32_t polls;
    qres.pend_base = wait_spi109(0u, (volatile uint32_t *)&polls);
  }

  // 3 + 4. Interrupt cycle at the entry CLK_DIV
  manual_read(q, irq_addr, &qres.irq);

  // 5. CLK_DIV sweep
  for (n = 0u; n < N_DIV; n++) {
    q->CLK_DIV = div_list[n];
    qres.sweep[n].div_read = q->CLK_DIV;
    manual_read(q, div_addr[n], &qres.sweep[n]);
  }

  // 6. Restore divider first (XIP fetches must run at the boot rate), then CTRL
  q->CLK_DIV = div0;
  qres.div_restored = q->CLK_DIV;
  q->CTRL = ctrl0;
  qres.ctrl_restored = q->CTRL;

  __asm__ volatile ("dsb sy\n\tisb" ::: "memory");
  qres.done = 0x600Du;
}

//------------------------------------------------------------------------------
// Flash-resident side
//------------------------------------------------------------------------------
static void sync_dram_code(void)
{
  uintptr_t base = (uintptr_t)Image$$EXEC_DRAM$$Base;
  uintptr_t end  = base + (uintptr_t)Image$$EXEC_DRAM$$Length;
  uintptr_t a;
  for (a = base & ~(uintptr_t)63u; a < end; a += 64u) {
    __asm__ volatile ("dc cvau, %0" :: "r"(a) : "memory");
  }
  __asm__ volatile ("dsb ish\n\tic iallu\n\tdsb ish\n\tisb" ::: "memory");
}

// Same as qspi_manual_mode_tests: no flash access may be outstanding, or
// needed, while XIP is off (run 2 finding, 2026-11-27).
static void quiesce_flash_before_session(void)
{
  volatile SL_AHB_QSPI_TypeDef *q = SL_QSPI;
  volatile uint32_t sink = 0u;
  uint32_t i;

  for (i = 0u; i < PGTBL_WARM_BYTES / 4u; i++) {
    sink += ((volatile uint32_t *)pgtbl1)[i];
    sink += ((volatile uint32_t *)pgtbl2)[i];
  }
  sink += q->CTRL;
  sink += q->STATUS;
  sink += *(volatile uint32_t *)GICD_ISPENDR3;   // GIC page, TLB
  sink += qres.done;
  qres.done = 0u;
  sink += div_list[0] + div_addr[0] + irq_addr;  // SRAM tables used by the routine

  __asm__ volatile ("dsb sy\n\tisb" ::: "memory");
  for (i = 0u; i < DRAIN_READS; i++) sink += q->STATUS;
  __asm__ volatile ("dsb sy\n\tisb" ::: "memory");
  (void)sink;
}

static int errors;

// Tag printed in front of each check: which read it belongs to, with the
// real flash offset (printf %x, no string building).
#define TAG_NONE  0u
#define TAG_IRQ   1u
#define TAG_DIV   2u
typedef struct {
  uint32_t kind;
  uint32_t div;    // CLK_DIV written (TAG_DIV)
  uint32_t addr;   // flash offset of the manual read
} tag_t;

static const tag_t no_tag = { TAG_NONE, 0u, 0u };

static void print_tag(const tag_t *t)
{
  if (t->kind == TAG_IRQ) {
    printf("IRQ read @0x%x", t->addr);
  } else if (t->kind == TAG_DIV) {
    printf("CLK_DIV 0x%02x read @0x%x", t->div, t->addr);
  }
}

static void check_eq(const char *id, const tag_t *t, const char *what,
                     uint32_t exp, uint32_t got)
{
  printf("[%s] ", id);
  print_tag(t);
  if (exp != got) {
    printf("%s: exp 0x%08x got 0x%08x\n", what, exp, got);
    errors++;
  } else {
    printf("%s: OK (0x%08x)\n", what, got);
  }
}

static void check_read(const char *id, const tag_t *t, volatile rd_res_t *r, uint32_t ref)
{
  print_tag(t);
  printf(": data 0x%08x (ref 0x%08x), STATUS done 0x%08x, SPI109 set %u after %u polls, "
         "STATUS after IRQ_CLR 0x%08x, SPI109 after clear %u after %u polls\n",
         r->data, ref, r->status_done, r->pend_set, r->pend_set_polls,
         r->status_clr, r->pend_clr, r->pend_clr_polls);
  check_eq(id, t, " ENABLE self-cleared", 1u, r->enable_ok);
  check_eq(id, t, " STATUS.BUSY 0 at completion", 0u, r->busy_final);
  check_eq(id, t, " manual read data equals XIP read", ref, r->data);
  check_eq("MEGASOC-IRQ-011", t, " SPI 109 pending after BUSY fell", 1u, r->pend_set);
  check_eq("MEGASOC-REG-011", t, " STATUS.IRQ_CLR reads 0 after write while pending",
           0u, r->status_clr & STATUS_IRQ_CLR);
  check_eq("MEGASOC-IRQ-011", t, " SPI 109 de-pended after IRQ_CLR", 0u, r->pend_clr);
}

// Run 1 finding: pick manual-read addresses whose words a failed read could
// not fake. Reads flash through XIP (flash code, XIP on). Returns the number
// of offsets found (N_ADDR on success); fills irq_addr/div_addr/ref_*.
static uint32_t select_read_addrs(void)
{
  uint32_t off, w, k, found = 0u;
  uint32_t offs[N_ADDR], words[N_ADDR];

  for (off = SCAN_START; off < SCAN_END && found < N_ADDR; off += SCAN_STEP) {
    w = *(volatile uint32_t *)(XIP_BASE + off);
    if (w == 0x00000000u || w == 0xFFFFFFFFu) continue;
    for (k = 0u; k < found; k++) {
      if (words[k] == w) break;
    }
    if (k != found) continue;          // value already taken
    offs[found]  = off;
    words[found] = w;
    found++;
  }
  if (found == N_ADDR) {
    irq_addr = offs[0];
    ref_irq  = words[0];
    for (k = 0u; k < N_DIV; k++) {
      div_addr[k] = offs[1u + k];
      ref_div[k]  = words[1u + k];
    }
  }
  return found;
}

int main(void)
{
  uint64_t daif;
  uint32_t gicd_ctlr, icfgr, en3, n, found, sel_ok;

  UartStdOutInit();
  printf("MegaSoC QSPI manual-mode interrupt + CLK_DIV test, run from DRAM\n");
  printf("vplan: MEGASOC-REG-011 (part 2b), MEGASOC-IRQ-011, MEGASOC-CRP-013, MEGASOC-CONN-021 (read half)\n");
  printf("EXEC_DRAM base 0x%08lx length 0x%lx, routine at 0x%08lx\n",
         (unsigned long)(uintptr_t)Image$$EXEC_DRAM$$Base,
         (unsigned long)(uintptr_t)Image$$EXEC_DRAM$$Length,
         (unsigned long)(uintptr_t)&qspi_irq_clkdiv_session);
  if ((uintptr_t)&qspi_irq_clkdiv_session < 0x80000000u) {
    printf("routine is not in DRAM: check the scatter file\n");
    TEST_FAIL();
    return 0;
  }

  // Manual-read addresses and their references, through XIP
  found = select_read_addrs();
  if (found != N_ADDR) {
    printf("[MEGASOC-CRP-013] address selection: only %u of %u flash words in 0x%x..0x%x "
           "(step 0x%x) are not 0x00000000/0xFFFFFFFF and pairwise different\n",
           found, N_ADDR, SCAN_START, SCAN_END - 1u, SCAN_STEP);
    printf("Total number of qspi manual irq/clkdiv errors: 1\n");
    TEST_FAIL();
    return 0;
  }
  printf("Selected manual-read offsets (via XIP): IRQ 0x%x = 0x%08x", irq_addr, ref_irq);
  for (n = 0u; n < N_DIV; n++) {
    printf(", CLK_DIV 0x%02x 0x%x = 0x%08x", div_list[n], div_addr[n], ref_div[n]);
  }
  printf("\n");

  // GIC: distributor on so pending state is visible; SPI 109 stays disabled
  gicd_ctlr = *(volatile uint32_t *)GICD_CTLR;
  icfgr     = *(volatile uint32_t *)GICD_ICFGR6;
  en3       = *(volatile uint32_t *)GICD_ISENABLER3;
  printf("GICD_CTLR 0x%08x, ICFGR6 0x%08x (INTID 109 cfg %u, 0=level), ISENABLER3 bit13 %u, CLK_DIV 0x%02x\n",
         gicd_ctlr, icfgr, (icfgr >> ((SPI_QSPI % 16u) * 2u)) & 3u,
         (en3 & SPI_QSPI_BIT) ? 1u : 0u, SL_QSPI->CLK_DIV);
  *(volatile uint32_t *)GICD_CTLR = gicd_ctlr | 1u;

  sync_dram_code();
  quiesce_flash_before_session();

  __asm__ volatile ("mrs %0, daif" : "=r"(daif));
  __asm__ volatile ("msr daifset, #0xf\n\tisb" ::: "memory");
  {
    void (*volatile session)(void) = qspi_irq_clkdiv_session;
    session();
  }
  __asm__ volatile ("msr daif, %0\n\tisb" :: "r"(daif) : "memory");
  *(volatile uint32_t *)GICD_CTLR = gicd_ctlr;

  printf("XIP restored, executing from flash again\n");
  printf("CTRL entry 0x%08x, XIP off 0x%08x, restored 0x%08x; CLK_DIV entry 0x%02x restored 0x%02x; timeouts 0x%x\n",
         qres.ctrl_entry, qres.ctrl_xip_off, qres.ctrl_restored,
         qres.div_entry, qres.div_restored, qres.timeouts);
  printf("Baseline: SPI109 pending at XIP off %u, after IRQ_CLR %u\n",
         qres.pend_base_before, qres.pend_base);

  check_eq("MEGASOC-IRQ-011", &no_tag, "routine completed", 0x600Du, qres.done);
  check_eq("MEGASOC-IRQ-011", &no_tag, "CTRL.XIP_ACTIVE reads 0 after clear", 0u,
           qres.ctrl_xip_off & SL_AHB_QSPI_CTRL_XiP_Msk);
  check_eq("MEGASOC-IRQ-011", &no_tag, "no poll timeouts", 0u, qres.timeouts);
  check_eq("MEGASOC-IRQ-011", &no_tag, "baseline: SPI 109 not pending after IRQ_CLR", 0u, qres.pend_base);

  // Re-check the selection rules on the SRAM tables the routine used
  sel_ok = 1u;
  {
    uint32_t a[N_ADDR], w[N_ADDR], i, j;
    a[0] = irq_addr; w[0] = ref_irq;
    for (i = 0u; i < N_DIV; i++) { a[1u + i] = div_addr[i]; w[1u + i] = ref_div[i]; }
    for (i = 0u; i < N_ADDR; i++) {
      if ((a[i] & 0xFu) != 0u || a[i] > 0x3FFFFFu) sel_ok = 0u;
      if (w[i] == 0x00000000u || w[i] == 0xFFFFFFFFu) sel_ok = 0u;
      for (j = i + 1u; j < N_ADDR; j++) {
        if (a[i] == a[j] || w[i] == w[j]) sel_ok = 0u;
      }
    }
  }
  check_eq("MEGASOC-CRP-013", &no_tag,
           "reference words neither 0 nor erased, pairwise different; offsets 16-byte aligned, 22-bit, distinct",
           1u, sel_ok);

  {
    tag_t t = { TAG_IRQ, 0u, irq_addr };
    check_read("MEGASOC-REG-011", &t, &qres.irq, ref_irq);
  }

  for (n = 0u; n < N_DIV; n++) {
    tag_t t;
    uint32_t wr = div_list[n];
    t.kind = TAG_DIV;
    t.div  = wr;
    t.addr = div_addr[n];
    if (wr == 0x00u) {
      // spec §5.14 property 6: a write of 0 is clamped to 1 (HCLK/2)
      check_eq("MEGASOC-CRP-013", &t, ": CLK_DIV reads back (written 0x00 clamped to 0x01)",
               0x01u, qres.sweep[n].div_read & 0x1Fu);
    } else {
      check_eq("MEGASOC-CRP-013", &t, ": CLK_DIV reads back", wr,
               qres.sweep[n].div_read & 0x1Fu);
    }
    check_read("MEGASOC-CRP-013", &t, &qres.sweep[n], ref_div[n]);
  }

  check_eq("MEGASOC-CRP-013", &no_tag, "CLK_DIV restored to entry value", qres.div_entry, qres.div_restored);
  check_eq("MEGASOC-IRQ-011", &no_tag, "CTRL restored to entry value", qres.ctrl_entry, qres.ctrl_restored);

  printf("Total number of qspi manual irq/clkdiv errors: %d\n", errors);
  printf("Bench evidence: MEGASOC_QSPI_SCLK window/SUMMARY lines in the run log\n");
  if (errors == 0) TEST_PASS(); else TEST_FAIL();
  return 0;
}
