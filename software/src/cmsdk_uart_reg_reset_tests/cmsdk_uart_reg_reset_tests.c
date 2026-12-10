//==============================================================================
// cmsdk_uart_reg_reset_tests.c -- MegaSoC CMSDK APB UART0/UART1 power-on reset
//                                 values and ID registers
//                                 (tc_cmsdk_uart_reg_reset / tc_cmsdk_uart_id)
//
// Written 2026-11-22 (CMSDK UART close-out, Phase 4) by test-agent from
// verif/spec/megasoc_spec.md 5.12.1 (Table 4-7 reset column and ID rows, T10),
// 5.12.2 C5, 5.12.3 (PRESETn and ECOREVNUM facts, register and reachability
// rows), 3.1 RESET_STATUS and the contract uart_cmsdk_programmers_model
// (registers reset fields, id_summary, apb_response,
// uart_cmsdk_id_registers, clock_reset_power_integration.presetn). No RTL read.
//
// vplan: MEGASOC-CUART-006 (cmsdk_uart_por_reset_values)
//        MEGASOC-CUART-005 (cmsdk_uart_id_registers_reachable)
//
// CUART-006: the VERY FIRST thing main() does, before the test's own
//   UartStdOutInit() and before any print, is to read STATE, CTRL, INTSTATUS
//   and BAUDDIV of UART0 and UART1 (DATA is never read: reset value undefined,
//   C5). The boot must be a POR (RESET_STATUS.POR=1, no SW/WDOG/DBG cause).
//   Boot-vehicle limit (fix 2026-11-22, closure-run triage): the bootloader
//   (software/src/bootloader/bootloader.c) calls UartStdOutInit() BEFORE this
//   main(). That writes UART0 CTRL=0x00, BAUDDIV=BAUDCLKDIV (100 MHz / 3125000
//   = 32 = 0x20, sw_lib uart_stdout.c:33-41), CTRL=0x00. So UART0's BAUDDIV
//   reset value cannot be observed by any test, and UART0 is not a "no write
//   before the read" instance for the bench RESET marker. UART1 is never
//   written before main(). Therefore:
//   - UART1 carries the full POR check, within the implemented widths:
//     STATE[3:0]=0x0, CTRL[6:0]=0x00, INTSTATUS[3:0]=0x0, BAUDDIV[19:0]=0x00000,
//     and is the only instance that prints CUARTCOV:RESET:POR:U1:IDLE.
//   - UART0: STATE[3:0]=0x0 and INTSTATUS[3:0]=0x0 (the boot code does not
//     write them) are checked as reset values; CTRL[6:0]=0x00 (the boot value
//     equals the reset value); BAUDDIV[19:0] must equal the boot-programmed
//     0x20 and is recorded as CUARTREC:RESET_BOOT_WRITTEN:U0:BAUDDIV:<val>.
//     No CUARTCOV:RESET marker is printed for U0 (the bench would see
//     writes_before_read != 0).
//   Bits above the width are recorded for both (CUARTREC:RESET_UPPER_BITS).
// CUART-005: 32-bit reads of the 12 ID registers 0xFD0-0xFFC on both UARTs,
//   bits [7:0] against TRM Table 4-7 (PID4..7 = 04,00,00,00; PID0..3 = 21,B8,
//   1B,00 with ECOREVNUM tied 0; CID0..3 = 0D,F0,05,B1). Read twice: once right
//   after the reset reads, and again after CTRL/BAUDDIV were programmed to
//   non-zero values (CTRL=0x3C: interrupt enables only, no TX/RX; BAUDDIV
//   0x5A5A5 / 0xA5A5A, readback checked); both passes must match. Bits [31:8]
//   recorded (CUARTREC:ID_UPPER_BITS). OKAY/no-wait-state completion is the
//   bench assertion a_cuart_apb_okay_no_wait; an abort_handler override counts
//   CPU aborts and any abort fails.
//
// Markers: CUARTCOV:RESET:POR:U1:IDLE, CUARTCOV:ID:<reg>:<Ux>:<value>;
//          CUARTREC:RESET_BOOT_WRITTEN:U0:BAUDDIV:<val>.
// Knobs: TEST_VERBOSITY=1. Expected sim length: boot + well under 1 ms.
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "sys_memory_map.h"
#include "megasoc_resetctrl.h"
#include "cuart_common.h"

#define V_RST "MEGASOC-CUART-006"
#define V_ID  "MEGASOC-CUART-005"

// UART0 BAUDDIV left by the bootloader's UartStdOutInit(): BAUDCLKDIV =
// CLKFREQ / BAUDRATE = 100000000 / 3125000 = 32 (sw_lib uart_stdout.c:33-35).
#define CU0_BOOT_BAUDDIV 0x20u

typedef struct { const char *name; unsigned long off; uint32_t val; } cu_id_t;
#define N_ID 12
static const cu_id_t k_id[N_ID] = {
  { "PID4", 0xFD0UL, 0x04u }, { "PID5", 0xFD4UL, 0x00u }, { "PID6", 0xFD8UL, 0x00u },
  { "PID7", 0xFDCUL, 0x00u }, { "PID0", 0xFE0UL, 0x21u }, { "PID1", 0xFE4UL, 0xB8u },
  { "PID2", 0xFE8UL, 0x1Bu }, { "PID3", 0xFECUL, 0x00u }, { "CID0", 0xFF0UL, 0x0Du },
  { "CID1", 0xFF4UL, 0xF0u }, { "CID2", 0xFF8UL, 0x05u }, { "CID3", 0xFFCUL, 0xB1u },
};

// Reset-value table: offset, implemented mask, reset value (Table 4-7)
typedef struct { const char *name; unsigned long off; uint32_t mask; } cu_rr_t;
#define N_RR 4
static const cu_rr_t k_rr[N_RR] = {
  { "STATE", CU_STATE, ST_MASK }, { "CTRL", CU_CTRL, CT_MASK },
  { "INTSTATUS", CU_INT, IS_MASK }, { "BAUDDIV", CU_BAUD, BAUD_MASK },
};

static uint32_t g_por[2][N_RR];
static uint32_t g_id1[2][N_ID], g_id2[2][N_ID];
static volatile int g_abort_count;
void abort_handler(void) { g_abort_count++; }

static void read_ids(uint32_t ids[2][N_ID])
{
  int i, k;
  for (i = 0; i < 2; i++)
    for (k = 0; k < N_ID; k++) ids[i][k] = cu_rd(i, k_id[k].off);
}

static int check_por(int i)
{
  int e = 0, k;
  char w[64];
  for (k = 0; k < N_RR; k++) {
    if (i == 0 && k_rr[k].off == CU_BAUD) {
      // UART0 BAUDDIV was written by the bootloader (see header): boot value.
      e += cki(V_RST, i, "BAUDDIV = bootloader UartStdOutInit value (not reset value)",
               CU0_BOOT_BAUDDIV, g_por[i][k] & k_rr[k].mask);
      printf("CUARTREC:RESET_BOOT_WRITTEN:%s:BAUDDIV:0x%x\n", CU_NAME(i),
             (unsigned)(g_por[i][k] & k_rr[k].mask));
      continue;
    }
    snprintf(w, sizeof(w), "%s %s (implemented bits)",
             (i == 0 && k_rr[k].off == CU_CTRL) ? "boot(=POR)" : "POR", k_rr[k].name);
    e += cki(V_RST, i, w, 0, g_por[i][k] & k_rr[k].mask);
  }
  printf("[%s] %s POR raw: STATE=0x%x CTRL=0x%x INTSTATUS=0x%x BAUDDIV=0x%x\n", V_RST,
         CU_NAME(i), (unsigned)g_por[i][0], (unsigned)g_por[i][1], (unsigned)g_por[i][2],
         (unsigned)g_por[i][3]);
  printf("CUARTREC:RESET_UPPER_BITS:%s:POR:0x%x:0x%x:0x%x:0x%x\n", CU_NAME(i),
         (unsigned)(g_por[i][0] & ~ST_MASK), (unsigned)(g_por[i][1] & ~CT_MASK),
         (unsigned)(g_por[i][2] & ~IS_MASK), (unsigned)(g_por[i][3] & ~BAUD_MASK));
  return e;
}

static int check_ids(int i)
{
  int e = 0, k, ek;
  uint32_t upper = 0;
  char w[64];
  for (k = 0; k < N_ID; k++) {
    snprintf(w, sizeof(w), "%s (0x%03x) [7:0] before programming", k_id[k].name,
             (unsigned)k_id[k].off);
    ek = cki(V_ID, i, w, k_id[k].val, g_id1[i][k] & 0xFFu);
    snprintf(w, sizeof(w), "%s (0x%03x) [7:0] after programming", k_id[k].name,
             (unsigned)k_id[k].off);
    ek += cki(V_ID, i, w, k_id[k].val, g_id2[i][k] & 0xFFu);
    snprintf(w, sizeof(w), "%s full word constant across programming", k_id[k].name);
    ek += cki(V_ID, i, w, g_id1[i][k], g_id2[i][k]);
    upper |= (g_id1[i][k] | g_id2[i][k]) & ~0xFFu;
    e += ek;
    if (ek == 0)
      printf("CUARTCOV:ID:%s:%s:0x%02X\n", k_id[k].name, CU_NAME(i), (unsigned)k_id[k].val);
  }
  printf("CUARTREC:ID_UPPER_BITS:%s:0x%x\n", CU_NAME(i), (unsigned)upper);
  return e;
}

int main(void)
{
  int errors = 0, i, k, e_por[2];
  uint32_t entry_status, sv_baud0, sv_ctrl0;
  static const uint32_t k_baud[2] = { 0x5A5A5u, 0xA5A5Au };

  // FIRST: reset values of both UARTs, before any UART write or print.
  for (i = 0; i < 2; i++)
    for (k = 0; k < N_RR; k++) g_por[i][k] = cu_rd(i, k_rr[k].off);
  entry_status = MEGASOC_RESETCTRL->RESET_STATUS;
  read_ids(g_id1);

  UartStdOutInit();
  printf("MegaSoC CMSDK UART POR reset values + ID registers, vplan %s %s\n", V_RST, V_ID);
  printf("[%s] entry RESET_STATUS=0x%08x\n", V_RST, (unsigned)entry_status);

  errors += ck(V_RST, "boot cause is POR: RESET_STATUS.POR", RESET_STATUS_POR_Msk,
               entry_status & RESET_STATUS_POR_Msk);
  errors += ck(V_RST, "boot cause: no SW/WDOG/DBG bit",
               0, entry_status & (RESET_STATUS_SWRESET_Msk | RESET_STATUS_WDOG_Msk |
                                  RESET_STATUS_DBG_Msk));
  for (i = 0; i < 2; i++) {
    e_por[i] = check_por(i);
    errors += e_por[i];
  }
  if ((entry_status & RESET_STATUS_POR_Msk) &&
      !(entry_status & (RESET_STATUS_SWRESET_Msk | RESET_STATUS_WDOG_Msk | RESET_STATUS_DBG_Msk)))
    if (e_por[1] == 0) printf("CUARTCOV:RESET:POR:%s:IDLE\n", CU_NAME(1));  // U1 only, see header

  // Program non-zero CTRL/BAUDDIV (no TX/RX enable), check readback, re-read IDs.
  sv_baud0 = cu_rd(0, CU_BAUD) & BAUD_MASK;
  sv_ctrl0 = cu_rd(0, CU_CTRL) & CT_MASK;
  for (i = 0; i < 2; i++) {
    cu_wr(i, CU_CTRL, 0u);
    cu_wr(i, CU_BAUD, k_baud[i]);
    cu_wr(i, CU_CTRL, 0x3Cu);
    errors += cki(V_ID, i, "BAUDDIV write/readback [19:0]", k_baud[i], cu_rd(i, CU_BAUD) & BAUD_MASK);
    errors += cki(V_ID, i, "CTRL write/readback [6:0]", 0x3Cu, cu_rd(i, CU_CTRL) & CT_MASK);
  }
  read_ids(g_id2);
  for (i = 0; i < 2; i++) errors += check_ids(i);
  errors += ck(V_ID, "no CPU abort on any UART access", 0, (unsigned)g_abort_count);

  // Restore: UART1 to its reset state, UART0 to the UartStdOutInit values.
  cu_quiesce(0); cu_quiesce(1);
  cu_wr(1, CU_BAUD, 0u);
  cu_wr(0, CU_BAUD, sv_baud0);
  cu_wr(0, CU_CTRL, sv_ctrl0);
  errors += ck(V_ID, "UART1 BAUDDIV restored", 0, cu_rd(1, CU_BAUD) & BAUD_MASK);

  printf("Total number of cmsdk_uart_reg_reset errors: %d\n", errors);
  if (errors == 0) { printf("TEST PASSED\n"); TEST_PASS(); }
  else             { printf("TEST FAILED\n"); TEST_FAIL(); }
  while (1) { }
  return 0;
}
