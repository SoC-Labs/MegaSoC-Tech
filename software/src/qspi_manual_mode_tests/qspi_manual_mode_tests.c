//==============================================================================
// qspi_manual_mode_tests.c -- MegaSoC QSPI (SoCLabs top_ahb_qspi) manual
//                             (APB, non-XIP) command test, run from DRAM.
//
// Wave 1 of the 2026-11-26 close-out plan: the first test that issues a
// manual QSPI command with CTRL.XIP_ACTIVE=0. Every earlier QSPI test ran
// from the XIP window, so a manual SPI_CMD never reached the controller
// (qspi_control_response_tests.c header, 2026-09-01 finding).
//
// Targeted vplan item:
//   MEGASOC-REG-010  qspi_spi_cmd_enable_self_clearing_write
//     SPI_CMD.ENABLE (bit 8) self-clears in hardware once the command is
//     accepted, with no software clearing write; STATUS.BUSY 1->0 is the
//     completion signal.
//
// How the test avoids executing from flash while XIP is off
//   The routine qspi_manual_session() and everything it calls live in the
//   input section "qspi_dram_code". qspi_dram_exec.scat places that section
//   in EXEC_DRAM at 0x8000_0000 (load address in flash, copied there by
//   __scatterload). main() runs from flash as usual, cleans the copied code
//   to the point of unification, invalidates the I-cache, masks interrupts
//   (all handlers live in flash), and calls the routine. The routine touches
//   only QSPI registers, its own stack (SRAM) and the result struct (SRAM).
//   It never calls flash code and prints nothing; main() reports afterwards.
//
// Flash state on entry (bench flash = Micron N25Q, megasoc_tb.sv:371)
//   The bootloader's SPI_STARTUP Micron branch (qspi_flash.c) leaves the
//   flash in quad I/O protocol with XIP enabled in the volatile config
//   register, continuous read with mode byte 0xA0, CTRL.No_CMD=1 and
//   CTRL.XIP_ACTIVE=1.
//
// Sequence inside the DRAM routine
//   1. CTRL.XIP_ACTIVE=0 (all other CTRL bits unchanged).
//   2. REG-010: one manual 4-byte read of flash offset 0x1000 with the
//      flash left in XIP mode (no opcode, mode 0xA0, 8 dummy clocks; the
//      bootloader's own second read). Check SPI_CMD.ENABLE reads 0 without
//      any software clear, STATUS.BUSY ends 0, and READ_DATA[0] equals the
//      same word read through XIP before the switch, so the command really
//      ran on the pins.
//   3. CTRL back to its entry value (XIP_ACTIVE=1).
//   Run 1 (2026-11-27) tried to leave flash XIP with a 0xFF mode byte and
//   read the ID with 0xAF; the flash stayed in XIP and the read returned X.
//   Leaving XIP (needed by later items that send real opcodes) is open.
//   Run 2 (2026-11-27, v2) read 0: the page tables live in flash (pgtbl1/2,
//   page_table.s), and the routine's first QSPI register access missed in
//   the TLB. The walk's 64-byte line fill of pgtbl2 (flash 0x3040-0x307f)
//   was still in progress when XIP was switched off, held the flash pins,
//   and the manual command never ran. v3 (quiesce_flash_before_session)
//   loads every word of the page-table lines the session needs, touches
//   every address the routine uses, and lets any prefetch drain before the
//   call, so no flash access is outstanding while XIP is off.
//
// Register map: megasoc_tech/software/lib/sw_lib/devices/include/qspi_flash.h
// and verif/spec/megasoc_interface_contract.yaml qspi_programmers_model.
// No RTL read.
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "qspi_flash.h"
#include <stdio.h>
#include <stdint.h>

#define DRAM_CODE __attribute__((noinline, section("qspi_dram_code")))

// Bounded polls (CPU loop iterations). A 4-byte quad read at CLK_DIV=4 is
// well under 1000 controller clocks; the bounds only stop a hang.
#define POLL_ENABLE_MAX  2000u
#define POLL_BUSY_MAX    200000u

#define OP_FAST_READ     0x0Bu   // opcode field; not sent while No_CMD=1
#define MANUAL_READ_ADDR 0x1000u // flash offset, same as the bootloader's read
#define XIP_BASE         0x00400000UL

// Result flags (qres.timeouts)
#define TO_ENABLE_CLEAR  (1u << 1)
#define TO_ID_BUSY       (1u << 2)

typedef struct {
  uint32_t ctrl_entry;        // CTRL on entry (XIP on)
  uint32_t ctrl_xip_off;      // CTRL read back after clearing XIP_ACTIVE
  uint32_t cmd_written;       // SPI_CMD value written with ENABLE=1
  uint32_t cmd_first_read;    // first SPI_CMD read after the ENABLE write
  uint32_t enable_polls;      // reads until SPI_CMD.ENABLE read 0
  uint32_t busy_seen;         // STATUS.BUSY observed 1 during the ID read
  uint32_t busy_final;        // STATUS.BUSY after completion wait
  uint32_t id_word;           // READ_DATA[0] after the ID read
  uint32_t ctrl_restored;     // CTRL after the XIP restore
  uint32_t timeouts;          // TO_* flags
  uint32_t done;              // 0x600D when the routine returned normally
} qres_t;

static volatile qres_t qres;  // RW/ZI -> SRAM

// Linker symbols for the DRAM execution region (armlink)
extern char Image$$EXEC_DRAM$$Base[];
extern char Image$$EXEC_DRAM$$Length[];

// Boot page tables (page_table.s), held in flash and walked through XIP
extern uint64_t pgtbl1[];
extern uint64_t pgtbl2[];

// Page-table bytes pulled into the cache before XIP goes off: the first
// 256 bytes of each table (pgtbl1 entries 0-31 cover the DRAM 1 GB blocks;
// pgtbl2 entries 0-31 cover flash, SRAM and the QSPI APB at 0x0100_0000).
#define PGTBL_WARM_BYTES 256u
// STATUS reads used as a drain delay after the warm-up (APB reads, not
// flash), long enough for any data-side prefetch to the flash to finish.
#define DRAIN_READS      200u

//------------------------------------------------------------------------------
// DRAM-resident helpers. Plain volatile accesses only, no calls out.
//------------------------------------------------------------------------------
static DRAM_CODE uint32_t wait_busy_low(volatile SL_AHB_QSPI_TypeDef *q,
                                        uint32_t *seen_high)
{
  // Same idiom as qspi_flash.c SPI_WAIT_BUSY, but bounded on both phases.
  // Returns 1 on timeout. A short command can finish before the first read,
  // so a missing BUSY=1 is recorded, not treated as an error.
  uint32_t t = 10000u;
  uint32_t high = 0u;
  while (t != 0u) {
    if ((q->STATUS & SL_AHB_QSPI_STATUS_Busy_Msk) != 0u) { high = 1u; break; }
    t--;
  }
  if (seen_high) *seen_high = high;
  for (t = POLL_BUSY_MAX; t != 0u; t--) {
    if ((q->STATUS & SL_AHB_QSPI_STATUS_Busy_Msk) == 0u) return 0u;
  }
  return 1u;
}

static DRAM_CODE void qspi_manual_session(void)
{
  volatile SL_AHB_QSPI_TypeDef *q = SL_QSPI;
  uint32_t ctrl0, ctrl, cmd, v, n;

  // 0. Drain (v3): the call into DRAM came from flash code, and instruction
  //    prefetch beyond the BLR may still be filling lines from flash. Spend
  //    DRAIN_READS APB reads here, in DRAM, before the flash goes away.
  for (n = 0u; n < DRAIN_READS; n++) {
    v = q->STATUS;
  }
  __asm__ volatile ("dsb sy" ::: "memory");

  ctrl0 = q->CTRL;
  qres.ctrl_entry = ctrl0;

  // 1. XIP off
  ctrl = ctrl0 & ~SL_AHB_QSPI_CTRL_XiP_Msk;
  q->CTRL = ctrl;
  qres.ctrl_xip_off = q->CTRL;

  // 2. REG-010: one manual read with the flash left in XIP mode. CTRL keeps
  //    No_CMD=1, Cont_Rd=1 and mode 0xA0 from the bootloader, so this is the
  //    same no-opcode read the bootloader's Micron branch issues (address,
  //    mode 0xA0 = stay in XIP, 8 dummy clocks), 4 bytes (N_RW_Bytes =
  //    bytes - 1, as SPI_READ_JEDIC). Run 1 (2026-11-27) showed that a
  //    0xFF mode byte does not take this flash out of XIP, so the test no
  //    longer tries to leave XIP.
  q->SPI_ADDR = MANUAL_READ_ADDR;
  cmd = (OP_FAST_READ & SL_AHB_QSPI_SPI_CMD_Msk)
      | SL_AHB_QSPI_SPI_CMD_Rd_Enable_Msk
      | SL_AHB_QSPI_SPI_CMD_Addr_Enable_Msk
      | (SL_AHB_QSPI_SPI_CMD_N_Dummy_Msk & (8u << SL_AHB_QSPI_SPI_CMD_N_Dummy_Pos))
      | (SL_AHB_QSPI_SPI_CMD_N_RW_Bytes_Msk & (3u << SL_AHB_QSPI_SPI_CMD_N_RW_Bytes_Pos));
  q->SPI_CMD = cmd;                                   // configure
  q->SPI_CMD = cmd | SL_AHB_QSPI_SPI_CMD_Enable_Msk;  // start; never cleared by software
  qres.cmd_written = cmd | SL_AHB_QSPI_SPI_CMD_Enable_Msk;
  v = q->SPI_CMD;
  qres.cmd_first_read = v;
  n = 1u;
  while ((v & SL_AHB_QSPI_SPI_CMD_Enable_Msk) != 0u) {
    if (n >= POLL_ENABLE_MAX) { qres.timeouts |= TO_ENABLE_CLEAR; break; }
    v = q->SPI_CMD;
    n++;
  }
  qres.enable_polls = n;
  {
    uint32_t seen = 0u;
    if (wait_busy_low(q, &seen)) qres.timeouts |= TO_ID_BUSY;
    qres.busy_seen = seen;
  }
  qres.busy_final = q->STATUS & SL_AHB_QSPI_STATUS_Busy_Msk;
  qres.id_word = q->READ_DATA[0];

  // 3. Restore: the flash never left XIP, so only XIP_ACTIVE goes back on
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
  // Make the code __scatterload wrote through the D-cache visible to
  // instruction fetch: clean each line to PoU, then invalidate the I-cache.
  uintptr_t base = (uintptr_t)Image$$EXEC_DRAM$$Base;
  uintptr_t end  = base + (uintptr_t)Image$$EXEC_DRAM$$Length;
  uintptr_t a;
  for (a = base & ~(uintptr_t)63u; a < end; a += 64u) {
    __asm__ volatile ("dc cvau, %0" :: "r"(a) : "memory");
  }
  __asm__ volatile ("dsb ish\n\tic iallu\n\tdsb ish\n\tisb" ::: "memory");
}

//------------------------------------------------------------------------------
// Run 2 fix: no flash access may be outstanding, or needed, while XIP is off.
//------------------------------------------------------------------------------
static void quiesce_flash_before_session(void)
{
  volatile SL_AHB_QSPI_TypeDef *q = SL_QSPI;
  volatile uint32_t sink = 0u;
  uint32_t i;

  // 1. Page-table lines: load EVERY word, not one per line. A single load
  //    returns as soon as its own word arrives (critical word first) while
  //    the rest of the line fill continues; the load of the last word of
  //    each line cannot complete before that fill has finished.
  for (i = 0u; i < PGTBL_WARM_BYTES / 4u; i++) {
    sink += ((volatile uint32_t *)pgtbl1)[i];
    sink += ((volatile uint32_t *)pgtbl2)[i];
  }

  // 2. TLB: touch every page the routine uses (QSPI registers, the result
  //    struct and this stack in SRAM; DRAM was touched by the cache clean).
  sink += q->CTRL;
  sink += q->STATUS;
  sink += qres.done;
  qres.done = 0u;

  __asm__ volatile ("dsb sy\n\tisb" ::: "memory");

  // 3. Drain: let any hardware prefetch started by the loads above finish
  //    before the routine turns XIP off. STATUS is an APB read, not flash.
  for (i = 0u; i < DRAIN_READS; i++) {
    sink += q->STATUS;
  }
  __asm__ volatile ("dsb sy\n\tisb" ::: "memory");
  (void)sink;
}

static int check_eq(const char *what, uint32_t expected, uint32_t got)
{
  if (expected != got) {
    printf("[MEGASOC-REG-010] %s: exp 0x%08x got 0x%08x\n", what, expected, got);
    return 1;
  }
  printf("[MEGASOC-REG-010] %s: OK (0x%08x)\n", what, got);
  return 0;
}

int main(void)
{
  int errors = 0;
  uint64_t daif;
  uint32_t ref_word;

  UartStdOutInit();
  printf("MegaSoC QSPI manual-mode test (tc_qspi_spi_cmd_enable), run from DRAM\n");
  printf("vplan: MEGASOC-REG-010\n");
  printf("EXEC_DRAM base 0x%08lx length 0x%lx, routine at 0x%08lx\n",
         (unsigned long)(uintptr_t)Image$$EXEC_DRAM$$Base,
         (unsigned long)(uintptr_t)Image$$EXEC_DRAM$$Length,
         (unsigned long)(uintptr_t)&qspi_manual_session);

  if ((uintptr_t)&qspi_manual_session < 0x80000000u) {
    printf("[MEGASOC-REG-010] routine is not in DRAM: check the scatter file\n");
    TEST_FAIL();
    return 0;
  }

  // Reference for the manual read: the same flash word fetched through XIP
  ref_word = *(volatile uint32_t *)(XIP_BASE + MANUAL_READ_ADDR);
  printf("Reference word at flash offset 0x%x (via XIP): 0x%08x\n",
         MANUAL_READ_ADDR, ref_word);

  sync_dram_code();
  quiesce_flash_before_session();

  __asm__ volatile ("mrs %0, daif" : "=r"(daif));
  __asm__ volatile ("msr daifset, #0xf\n\tisb" ::: "memory");
  // Indirect call: a direct BL reaches only +-128 MB and armlink does not
  // insert AArch64 long-branch veneers (L6286E), so flash -> 0x8000_0000
  // must go through a register (ADRP/ADD reach +-4 GB, then BLR).
  {
    void (*volatile session)(void) = qspi_manual_session;
    session();
  }
  __asm__ volatile ("msr daif, %0\n\tisb" :: "r"(daif) : "memory");

  // Back on flash code: reaching this line already shows XIP was restored.
  printf("XIP restored, executing from flash again\n");
  printf("CTRL entry 0x%08x, XIP off 0x%08x, restored 0x%08x\n",
         qres.ctrl_entry, qres.ctrl_xip_off, qres.ctrl_restored);
  printf("SPI_CMD written 0x%08x, first read 0x%08x, reads until ENABLE=0: %u\n",
         qres.cmd_written, qres.cmd_first_read, qres.enable_polls);
  printf("STATUS.BUSY seen high: %u, final %u; READ_DATA[0] 0x%08x; timeouts 0x%x\n",
         qres.busy_seen, qres.busy_final, qres.id_word, qres.timeouts);

  errors += check_eq("routine completed", 0x600Du, qres.done);
  errors += check_eq("CTRL.XIP_ACTIVE reads 0 after clear",
                     0u, qres.ctrl_xip_off & SL_AHB_QSPI_CTRL_XiP_Msk);
  errors += check_eq("no poll timeouts", 0u, qres.timeouts);
  errors += check_eq("SPI_CMD.ENABLE self-cleared (no software clear)",
                     0u, (qres.enable_polls < POLL_ENABLE_MAX) ? 0u : 1u);
  errors += check_eq("STATUS.BUSY 0 at completion", 0u, qres.busy_final);
  errors += check_eq("reference word is not erased flash", 1u, (ref_word != 0xFFFFFFFFu) ? 1u : 0u);
  errors += check_eq("manual read data equals XIP read", ref_word, qres.id_word);
  errors += check_eq("CTRL restored to entry value", qres.ctrl_entry, qres.ctrl_restored);

  printf("Total number of qspi manual-mode errors: %d\n", errors);
  if (errors == 0) {
    TEST_PASS();
  } else {
    TEST_FAIL();
  }
  return 0;
}
