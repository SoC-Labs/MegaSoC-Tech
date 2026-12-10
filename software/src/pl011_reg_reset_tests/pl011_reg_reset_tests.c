//==============================================================================
// pl011_reg_reset_tests.c -- MegaSoC PL011 UART register path: POR reset
//                            values, ID bank, write/readback, reserved-offset
//                            reads (tc_pl011_reg_reset)
//
// Written by test-agent from verif/spec/megasoc_spec.md §5.2.1 (reset table,
// UARTFR 0x090 derivation, reserved offsets, baud_rate update order) and
// §5.2.2 (8-path boundary), and verif/spec/megasoc_interface_contract.yaml
// pl011_programmers_model (registers.*.reset, UARTFR.reset_expected_megasoc_
// bench, address_window, baud_rate, errata_r1p5) ONLY. No RTL was read.
// PL011 is Arm vendor IP: only software-visible register behaviour is
// checked.
//
// Targeted vplan items (verif/vplan/megasoc_vplan.yaml):
//
//   MEGASOC-PL011-002 (POR half) pl011_reset_values_por_and_soft_reset
//     The very first thing main() does, before any PL011 write (and before
//     UartStdOutInit(), which only touches CMSDK UART0/USRT0), is to read
//     every architected register. Checked within implemented widths against
//     the contract reset values: RSR 0x0, FR 0x090 (bench-derived: TXFE+RXFE,
//     modem inputs looped from reset-HIGH outputs so CTS/DSR/DCD/RI=0),
//     ILPR 0x00, IBRD 0x0000, FBRD 0x00, LCR_H 0x00, CR 0x0300, IFLS 0x12,
//     IMSC 0x000, RIS[10:4]=0, MIS[10:4]=0 (bits[3:0] masked, TRM §3.3.11
//     caution), DMACR 0x00. Not read: UARTDR (a read pops the FIFO), UARTICR
//     (write-only, errata 179060), test registers 0x080-0x08C. The boot cause
//     is confirmed as POR via RESET_STATUS (PORESET=1, SWRESET=0).
//
//   MEGASOC-PL011-001 pl011_id_registers_reachability
//     32-bit reads (TRM §3.3.15) of PeriphID0-3 = 0x11,0x10,0x34,0x00 and
//     PCellID0-3 = 0x0D,0xF0,0x05,0xB1, exact 32-bit values (bits[31:8]=0).
//     PeriphID2=0x34 records r1p5 (0x24 would be r1p4: report to spec-agent,
//     do not change the expectation). Composite values printed.
//
//   MEGASOC-PL011-008 pl011_register_write_readback
//     UARTEN=0 throughout (TRM: IBRD/FBRD/LCR_H must not change while
//     enabled). Patterns all-ones-in-width, 0x55-style, 0xAA-style, zero.
//     Widths: ILPR[7:0], IBRD[15:0], FBRD[5:0], LCR_H[7:0], CR[15:0] minus
//     reserved [6:3] and minus UARTEN/SIREN/LBE (kept 0 so the patterns cause
//     no traffic), IFLS[5:0], IMSC[10:0], DMACR[2:0]. Reserved bits are never
//     written. IBRD/FBRD are read back only after the latching UARTLCR_H write
//     (A30 item 7). IBRD=0xFFFF is paired with FBRD=0 (TRM §3.3.6 note). All
//     registers are restored to their reset values and re-checked at the end.
//
//   MEGASOC-PL011-005 pl011_reserved_offset_reads_complete_no_disturb
//     With UARTEN=0, program non-reset values, snapshot RSR, FR, ILPR, IBRD,
//     FBRD, LCR_H, CR, IFLS, IMSC, RIS, MIS, DMACR and the 8 ID registers,
//     read reserved offsets 0x008, 0x014, 0x01C, 0x04C, 0x07C, 0x090, 0x800,
//     0xFCC, 0xFD0, 0xFDC (read data printed, NOT checked: TRM §3.1
//     Unpredictable), snapshot again: must match exactly; no abort taken
//     (PREADY=1/PSLVERR=0 hardwired). Test registers 0x080-0x08C are never
//     accessed; reserved offsets are never written.
//
// Self-checking: check_eq() silent on pass, "[<vplan id>] <what>: expected
// 0x.. got 0x.." on failure; TEST_PASS()/TEST_FAIL() at the end. printf
// strings are kept short (c_print 160-byte buffer). Marker lines (UARTCOV:/
// ILLCOV:) are printed only for sections with zero mismatches.
//
// Config knobs (build-time): TEST_VERBOSITY=1 (verbose per-check prints).
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "sys_memory_map.h"
#include "megasoc_resetctrl.h"
#include <stdio.h>
#include <stdint.h>

#define UART_BASE 0x4000A000UL   // contract block_base (= SYS_PL011_UART)

// -- PL011 register offsets (contract pl011_programmers_model.registers) ----
#define UARTRSR_OFF    0x04UL    // read: RSR; write: ECR (any value clears)
#define UARTFR_OFF     0x18UL
#define UARTILPR_OFF   0x20UL
#define UARTIBRD_OFF   0x24UL
#define UARTFBRD_OFF   0x28UL
#define UARTLCR_H_OFF  0x2CUL
#define UARTCR_OFF     0x30UL
#define UARTIFLS_OFF   0x34UL
#define UARTIMSC_OFF   0x38UL
#define UARTRIS_OFF    0x3CUL
#define UARTMIS_OFF    0x40UL
#define UARTICR_OFF    0x44UL
#define UARTDMACR_OFF  0x48UL
#define UARTPID0_OFF   0xFE0UL

#define UARTCR_RESET   0x0300UL
#define UARTIFLS_RESET 0x12UL
#define UART_ICR_ALL   0x7FFUL

static inline uint32_t rd32(unsigned long a)
{ uint32_t v; __asm__ volatile ("ldr %w0, [%1]" : "=r"(v) : "r"(a) : "memory"); return v; }
static inline void wr32(unsigned long a, uint32_t v)
{ __asm__ volatile ("str %w0, [%1]" : : "r"(v), "r"(a) : "memory");
  __asm__ volatile ("dsb sy" ::: "memory"); }

static int check_eq(const char *vplan_id, const char *what,
                    unsigned long long expected, unsigned long long got)
{
  if (expected != got) {
    printf("[%s] %s: expected 0x%llx got 0x%llx\n", vplan_id, what, expected, got);
    return 1;
  }
#ifdef TEST_VERBOSITY_HIGH
  printf("[%s] %s: OK (0x%llx)\n", vplan_id, what, got);
#endif
  return 0;
}

// Abort trap: count and return (vect_64.s sync_abort_handler advances
// ELR_EL3 by 4 and erets). Any abort is a PL011-005 failure.
static volatile uint32_t g_abort_count = 0;
static volatile uint64_t g_abort_far = 0;
void abort_handler(void)
{
  uint64_t far;
  __asm__ volatile ("mrs %0, far_el3" : "=r"(far));
  g_abort_far = far;
  g_abort_count++;
}

//------------------------------------------------------------------------------
// Reset-value table (contract registers.*.reset; spec §5.2.1 table). mask =
// implemented / checked bits.
//------------------------------------------------------------------------------
typedef struct {
  const char   *name;
  unsigned long off;
  uint32_t      mask;
  uint32_t      reset;
} pl011_reg_t;

#define N_RESET_REGS 12U
static const pl011_reg_t k_reset_regs[N_RESET_REGS] = {
  { "UARTRSR",   UARTRSR_OFF,   0x00FUL, 0x000UL },
  { "UARTFR",    UARTFR_OFF,    0x1FFUL, 0x090UL },  // bench-derived 0x090
  { "UARTILPR",  UARTILPR_OFF,  0x0FFUL, 0x000UL },
  { "UARTIBRD",  UARTIBRD_OFF,  0xFFFFUL, 0x0000UL },
  { "UARTFBRD",  UARTFBRD_OFF,  0x03FUL, 0x000UL },
  { "UARTLCR_H", UARTLCR_H_OFF, 0x0FFUL, 0x000UL },
  { "UARTCR",    UARTCR_OFF,    0xFF87UL, UARTCR_RESET }, // [6:3] reserved
  { "UARTIFLS",  UARTIFLS_OFF,  0x03FUL, UARTIFLS_RESET },
  { "UARTIMSC",  UARTIMSC_OFF,  0x7FFUL, 0x000UL },
  { "UARTRIS",   UARTRIS_OFF,   0x7F0UL, 0x000UL },  // [3:0] modem, masked
  { "UARTMIS",   UARTMIS_OFF,   0x7F0UL, 0x000UL },  // [3:0] masked
  { "UARTDMACR", UARTDMACR_OFF, 0x007UL, 0x000UL },
};

// ID bank (contract UARTPeriphID0_3 / UARTPCellID0_3), 32-bit values.
static const uint32_t k_id_expect[8] = {
  0x11UL, 0x10UL, 0x34UL, 0x00UL,   // PeriphID0-3 (PeriphID2 0x34 = r1p5)
  0x0DUL, 0xF0UL, 0x05UL, 0xB1UL    // PCellID0-3
};
static const char *const k_id_name[8] = {
  "PERIPHID0", "PERIPHID1", "PERIPHID2", "PERIPHID3",
  "PCELLID0",  "PCELLID1",  "PCELLID2",  "PCELLID3"
};

static int check_reset_table(const char *V, const uint32_t *vals, const char *tag)
{
  int errors = 0;
  unsigned int i;
  for (i = 0; i < N_RESET_REGS; i++) {
    uint32_t got = vals[i] & k_reset_regs[i].mask;
    if (got != k_reset_regs[i].reset) {
      printf("[%s] %s %s reset value: expected 0x%x got 0x%x (raw 0x%x)\n", V, tag,
             k_reset_regs[i].name, (unsigned)k_reset_regs[i].reset, (unsigned)got,
             (unsigned)vals[i]);
      errors++;
    }
  }
  return errors;
}

static void read_reset_table(uint32_t *vals)
{
  unsigned int i;
  for (i = 0; i < N_RESET_REGS; i++)
    vals[i] = rd32(UART_BASE + k_reset_regs[i].off);
}

//==============================================================================
// MEGASOC-PL011-001: ID registers (values captured at entry, before writes)
//==============================================================================
static int test_id_regs(const uint32_t *ids)
{
  int errors = 0;
  const char *V = "MEGASOC-PL011-001";
  unsigned int i;
  uint32_t pid, cid;

  printf("[%s] PL011 ID bank, 32-bit reads at 0x4000_AFE0..AFFC\n", V);
  for (i = 0; i < 8U; i++) {
    int e = check_eq(V, k_id_name[i], k_id_expect[i], ids[i]);
    errors += e;
    if (e == 0)
      printf("UARTCOV:REACH:%s\n", k_id_name[i]);
  }
  pid = (ids[0] & 0xFFUL) | ((ids[1] & 0xFFUL) << 8) | ((ids[2] & 0xFFUL) << 16) |
        ((ids[3] & 0xFFUL) << 24);
  cid = (ids[4] & 0xFFUL) | ((ids[5] & 0xFFUL) << 8) | ((ids[6] & 0xFFUL) << 16) |
        ((ids[7] & 0xFFUL) << 24);
  printf("[%s] PeriphID=0x%08x (exp 0x00341011) PCellID=0x%08x (exp 0xB105F00D)\n",
         V, (unsigned)pid, (unsigned)cid);
  printf("[%s] PeriphID2=0x%02x -> revision field 0x%x (r1p5=0x3, r1p4=0x2)\n", V,
         (unsigned)(ids[2] & 0xFFUL), (unsigned)((ids[2] >> 4) & 0xFUL));
  return errors;
}

//==============================================================================
// MEGASOC-PL011-008: write/readback with UARTEN=0
//==============================================================================
#define N_PAT 4U
// Per-register writable mask and patterns {ones, 0x55-style, 0xAA-style, 0}.
// UARTCR: bits 15..8 and bit2 (SIRLP); UARTEN(0), SIREN(1), LBE(7) kept 0,
// reserved [6:3] never written.
#define CR_RW_MASK 0xFF04UL
static const uint32_t pat_ilpr[N_PAT]  = { 0xFFUL,   0x55UL,   0xAAUL,   0x00UL };
static const uint32_t pat_ibrd[N_PAT]  = { 0xFFFFUL, 0x5555UL, 0xAAAAUL, 0x0000UL };
// FBRD order chosen so IBRD=0xFFFF is paired with FBRD=0 (TRM §3.3.6 note).
static const uint32_t pat_fbrd[N_PAT]  = { 0x00UL,   0x15UL,   0x2AUL,   0x3FUL };
static const uint32_t pat_lcrh[N_PAT]  = { 0xFFUL,   0x55UL,   0xAAUL,   0x00UL };
static const uint32_t pat_cr[N_PAT]    = { 0xFF04UL, 0x5504UL, 0xAA00UL, 0x0000UL };
static const uint32_t pat_ifls[N_PAT]  = { 0x3FUL,   0x15UL,   0x2AUL,   0x00UL };
static const uint32_t pat_imsc[N_PAT]  = { 0x7FFUL,  0x555UL,  0x2AAUL,  0x000UL };
static const uint32_t pat_dmacr[N_PAT] = { 0x7UL,    0x5UL,    0x2UL,    0x0UL };

static int rw_check(const char *V, const char *reg, unsigned int p, uint32_t mask,
                    uint32_t wrote, uint32_t got)
{
  if ((got & mask) != (wrote & mask)) {
    printf("[%s] %s pattern %u: wrote 0x%x read 0x%x (mask 0x%x)\n", V, reg, p,
           (unsigned)wrote, (unsigned)got, (unsigned)mask);
    return 1;
  }
  return 0;
}

static void restore_reset_values(void)
{
  wr32(UART_BASE + UARTCR_OFF, 0UL);
  wr32(UART_BASE + UARTILPR_OFF, 0UL);
  wr32(UART_BASE + UARTIBRD_OFF, 0UL);
  wr32(UART_BASE + UARTFBRD_OFF, 0UL);
  wr32(UART_BASE + UARTLCR_H_OFF, 0UL);       // latches IBRD/FBRD
  wr32(UART_BASE + UARTIFLS_OFF, UARTIFLS_RESET);
  wr32(UART_BASE + UARTIMSC_OFF, 0UL);
  wr32(UART_BASE + UARTDMACR_OFF, 0UL);
  wr32(UART_BASE + UARTRSR_OFF, 0UL);         // UARTECR: any write clears
  wr32(UART_BASE + UARTCR_OFF, UARTCR_RESET);
  wr32(UART_BASE + UARTICR_OFF, UART_ICR_ALL); // constant write, no RMW
}

static int test_write_readback(void)
{
  const char *V = "MEGASOC-PL011-008";
  int e_ilpr = 0, e_ibrd = 0, e_fbrd = 0, e_lcrh = 0, e_cr = 0, e_ifls = 0,
      e_imsc = 0, e_dmacr = 0, errors;
  unsigned int p;

  printf("[%s] write/readback, UARTEN=0, 4 patterns per register\n", V);
  wr32(UART_BASE + UARTCR_OFF, 0UL);           // UARTEN=0 from here on

  for (p = 0; p < N_PAT; p++) {
    wr32(UART_BASE + UARTCR_OFF, pat_cr[p] & CR_RW_MASK);
    wr32(UART_BASE + UARTILPR_OFF, pat_ilpr[p]);
    wr32(UART_BASE + UARTIBRD_OFF, pat_ibrd[p]);
    wr32(UART_BASE + UARTFBRD_OFF, pat_fbrd[p]);
    wr32(UART_BASE + UARTLCR_H_OFF, pat_lcrh[p]); // written last: latches IBRD/FBRD
    wr32(UART_BASE + UARTIFLS_OFF, pat_ifls[p]);
    wr32(UART_BASE + UARTIMSC_OFF, pat_imsc[p]);
    wr32(UART_BASE + UARTDMACR_OFF, pat_dmacr[p]);

    e_ilpr  += rw_check(V, "UARTILPR",  p, 0xFFUL,   pat_ilpr[p],  rd32(UART_BASE + UARTILPR_OFF));
    e_ibrd  += rw_check(V, "UARTIBRD",  p, 0xFFFFUL, pat_ibrd[p],  rd32(UART_BASE + UARTIBRD_OFF));
    e_fbrd  += rw_check(V, "UARTFBRD",  p, 0x3FUL,   pat_fbrd[p],  rd32(UART_BASE + UARTFBRD_OFF));
    e_lcrh  += rw_check(V, "UARTLCR_H", p, 0xFFUL,   pat_lcrh[p],  rd32(UART_BASE + UARTLCR_H_OFF));
    e_cr    += rw_check(V, "UARTCR",    p, CR_RW_MASK, pat_cr[p],  rd32(UART_BASE + UARTCR_OFF));
    e_ifls  += rw_check(V, "UARTIFLS",  p, 0x3FUL,   pat_ifls[p],  rd32(UART_BASE + UARTIFLS_OFF));
    e_imsc  += rw_check(V, "UARTIMSC",  p, 0x7FFUL,  pat_imsc[p],  rd32(UART_BASE + UARTIMSC_OFF));
    e_dmacr += rw_check(V, "UARTDMACR", p, 0x7UL,    pat_dmacr[p], rd32(UART_BASE + UARTDMACR_OFF));
    // UARTEN must have stayed 0 for the whole sequence.
    e_cr += check_eq(V, "UARTCR.UARTEN stays 0", 0,
                     rd32(UART_BASE + UARTCR_OFF) & 0x1UL);
  }

  if (e_ilpr == 0)  printf("UARTCOV:REG_RW:UARTILPR\n");
  if (e_ibrd == 0)  printf("UARTCOV:REG_RW:UARTIBRD\n");
  if (e_fbrd == 0)  printf("UARTCOV:REG_RW:UARTFBRD\n");
  if (e_lcrh == 0)  printf("UARTCOV:REG_RW:UARTLCR_H\n");
  if (e_cr == 0)    printf("UARTCOV:REG_RW:UARTCR\n");
  if (e_ifls == 0)  printf("UARTCOV:REG_RW:UARTIFLS\n");
  if (e_imsc == 0)  printf("UARTCOV:REG_RW:UARTIMSC\n");
  if (e_dmacr == 0) printf("UARTCOV:REG_RW:UARTDMACR\n");
  errors = e_ilpr + e_ibrd + e_fbrd + e_lcrh + e_cr + e_ifls + e_imsc + e_dmacr;

  // Restore reset values and re-check the reset table.
  restore_reset_values();
  {
    uint32_t vals[N_RESET_REGS];
    read_reset_table(vals);
    errors += check_reset_table(V, vals, "after restore:");
  }
  return errors;
}

//==============================================================================
// MEGASOC-PL011-005: reserved-offset reads complete, no disturbance
//==============================================================================
#define N_SNAP 20U
static const unsigned long k_snap_off[N_SNAP] = {
  UARTRSR_OFF, UARTFR_OFF, UARTILPR_OFF, UARTIBRD_OFF, UARTFBRD_OFF,
  UARTLCR_H_OFF, UARTCR_OFF, UARTIFLS_OFF, UARTIMSC_OFF, UARTRIS_OFF,
  UARTMIS_OFF, UARTDMACR_OFF,
  0xFE0UL, 0xFE4UL, 0xFE8UL, 0xFECUL, 0xFF0UL, 0xFF4UL, 0xFF8UL, 0xFFCUL
};
static const uint32_t k_snap_mask[N_SNAP] = {
  0x00FUL, 0x1FFUL, 0x0FFUL, 0xFFFFUL, 0x03FUL, 0x0FFUL, 0xFF87UL, 0x03FUL,
  0x7FFUL, 0x7FFUL, 0x7FFUL, 0x007UL,
  0xFFFFFFFFUL, 0xFFFFFFFFUL, 0xFFFFFFFFUL, 0xFFFFFFFFUL,
  0xFFFFFFFFUL, 0xFFFFFFFFUL, 0xFFFFFFFFUL, 0xFFFFFFFFUL
};

static void snapshot(uint32_t *s)
{
  unsigned int i;
  for (i = 0; i < N_SNAP; i++)
    s[i] = rd32(UART_BASE + k_snap_off[i]) & k_snap_mask[i];
}

#define N_RSV 10U
static const unsigned long k_rsv_off[N_RSV] = {
  0x008UL, 0x014UL, 0x01CUL, 0x04CUL, 0x07CUL,
  0x090UL, 0x800UL, 0xFCCUL, 0xFD0UL, 0xFDCUL
};
// Range bins for the ILLCOV marker: index of the last offset in each range.
static const unsigned int k_rsv_bin_last[5] = { 1U, 2U, 4U, 7U, 9U };
static const char *const k_rsv_bin_name[5] = {
  "R008_014", "R01C", "R04C_07C", "R090_FCC", "RFD0_FDC"
};

static int test_reserved_offsets(void)
{
  int errors = 0;
  const char *V = "MEGASOC-PL011-005";
  uint32_t before[N_SNAP], after[N_SNAP], v;
  uint32_t ab0, ab1;
  unsigned int i, b = 0, bin_err = 0;

  printf("[%s] reserved-offset reads (no writes, test regs not accessed)\n", V);

  // Non-reset values, UARTEN=0, IBRD/FBRD before the latching LCR_H write.
  wr32(UART_BASE + UARTCR_OFF, 0UL);
  wr32(UART_BASE + UARTILPR_OFF, 0x10UL);
  wr32(UART_BASE + UARTIBRD_OFF, 8UL);
  wr32(UART_BASE + UARTFBRD_OFF, 5UL);
  wr32(UART_BASE + UARTLCR_H_OFF, 0x70UL);
  wr32(UART_BASE + UARTIFLS_OFF, 0x09UL);
  wr32(UART_BASE + UARTIMSC_OFF, 0x7F0UL);
  wr32(UART_BASE + UARTDMACR_OFF, 0x3UL);
  wr32(UART_BASE + UARTCR_OFF, 0x3F00UL); // TXE,RXE,DTR,RTS,Out1,Out2; UARTEN=0
  // Sanity: the programming landed (the snapshot must not be all reset values).
  errors += check_eq(V, "setup UARTIBRD", 8UL, rd32(UART_BASE + UARTIBRD_OFF) & 0xFFFFUL);
  errors += check_eq(V, "setup UARTCR", 0x3F00UL, rd32(UART_BASE + UARTCR_OFF) & 0xFF87UL);

  snapshot(before);
  ab0 = g_abort_count;
  for (i = 0; i < N_RSV; i++) {
    ab1 = g_abort_count;
    v = rd32(UART_BASE + k_rsv_off[i]);
    if (g_abort_count != ab1) {
      printf("[%s] abort on read of offset 0x%03lx (FAR 0x%llx)\n", V, k_rsv_off[i],
             (unsigned long long)g_abort_far);
      bin_err++;
    }
    printf("[%s] offset 0x%03lx read 0x%08x (not checked)\n", V, k_rsv_off[i], (unsigned)v);
    if (i == k_rsv_bin_last[b]) {
      if (bin_err == 0)
        printf("ILLCOV:PL011_RESERVED:%s:READ\n", k_rsv_bin_name[b]);
      bin_err = 0;
      b++;
    }
  }
  errors += check_eq(V, "aborts during reserved-offset reads", 0,
                     (unsigned long long)(g_abort_count - ab0));
  snapshot(after);
  for (i = 0; i < N_SNAP; i++) {
    if (before[i] != after[i]) {
      printf("[%s] snapshot @0x%03lx changed: before 0x%x after 0x%x\n", V,
             k_snap_off[i], (unsigned)before[i], (unsigned)after[i]);
      errors++;
    }
  }
  restore_reset_values();
  return errors;
}

//==============================================================================
int main(void)
{
  int errors = 0;
  uint32_t por[N_RESET_REGS], ids[8], rst_status;
  unsigned int i;
  const char *V2 = "MEGASOC-PL011-002";

  // ---- FIRST: capture POR state before any PL011 write ----
  read_reset_table(por);
  for (i = 0; i < 8U; i++)
    ids[i] = rd32(UART_BASE + UARTPID0_OFF + 4UL * i);
  rst_status = MEGASOC_RESETCTRL->RESET_STATUS;

  UartStdOutInit();
  printf("MegaSoC PL011 register reset/ID/RW/reserved test (tc_pl011_reg_reset)\n");
  printf("vplan: MEGASOC-PL011-001, -002 (POR), -008, -005\n");

  errors += check_eq("MEGASOC-PL011-001", "PL011 base == SYS_PL011_UART", UART_BASE,
                     (unsigned long long)SYS_PL011_UART);

  // ---- MEGASOC-PL011-002 (POR half) ----
  printf("[%s] POR reset values (read before any PL011 write)\n", V2);
  printf("[%s] RESET_STATUS=0x%08x FR=0x%x CR=0x%x IFLS=0x%x RIS=0x%x\n", V2,
         (unsigned)rst_status, (unsigned)por[1], (unsigned)por[6], (unsigned)por[7],
         (unsigned)por[9]);
  errors += check_eq(V2, "boot cause RESET_STATUS.PORESET", RESET_STATUS_POR_Msk,
                     rst_status & RESET_STATUS_POR_Msk);
  errors += check_eq(V2, "boot cause RESET_STATUS.SWRESET", 0,
                     rst_status & RESET_STATUS_SWRESET_Msk);
  {
    int e = check_reset_table(V2, por, "POR:");
    errors += e;
    if (e == 0)
      printf("UARTCOV:RESET:POR_ALL_RESET_VALUES\n");
  }

  // ---- MEGASOC-PL011-001 ----
  errors += test_id_regs(ids);

  // ---- MEGASOC-PL011-008 ----
  errors += test_write_readback();

  // ---- MEGASOC-PL011-005 ----
  errors += test_reserved_offsets();

  // Final state: reset values everywhere (left clean for later tests).
  {
    uint32_t vals[N_RESET_REGS];
    read_reset_table(vals);
    errors += check_reset_table("MEGASOC-PL011-005", vals, "final:");
  }
  errors += check_eq("MEGASOC-PL011-005", "total aborts in test", 0,
                     (unsigned long long)g_abort_count);

  printf("Total number of pl011 reg/reset errors: %d\n", errors);
  if (errors == 0) {
    TEST_PASS();
  } else {
    TEST_FAIL();
  }
  return 0;
}
