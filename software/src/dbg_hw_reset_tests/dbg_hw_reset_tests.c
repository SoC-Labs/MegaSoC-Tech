//==============================================================================
// dbg_hw_reset_tests.c -- hardware debug reset path (tc_dbg_hw_reset)
//
// vplan MEGASOC-CRP-010 (dbg_request_reset_path), hardware leg.
// RTL (CRP-010 fix): Cortex-A53 DBGRSTREQ -> megasoc_cpu_ss.DBG_RESET_REQ ->
// wrapper -> reset controller dbg_reset_req_i (sync + edge -> reset sequence,
// RESET_STATUS.DBG). DAP CDBGRSTACK = CDBGRSTREQ through a 2FF synchroniser;
// CDBGRSTREQ does not reset the system.
//
// Needs the bench helper verif/testbench/megasoc/megasoc_dbg_reset_force.sv,
// which stands in for the debugger (no JTAG/SWD driver on this bench). The
// test asks for each stimulus by writing a magic value to the reset
// controller's unused offset 0xFF0; the controller ignores that write
// (MEGASOC-REG-006), the bench acts on it.
//
// Two boots in one simv, chosen by the entry value of RESET_STATUS:
//   0x10  Phase A (power-on): clear STATUS; ask for the DAP handshake
//         (0xDB60_0002) and check it caused no reset and no STATUS change
//         (the bench checks the handshake itself and prints
//         MEGASOC_DBGRST_ASSERT: on failure); then ask for the A53 warm-reset
//         request (0xDB60_0001) and wait for the reset.
//   0x04  Phase B: exactly DBG set. W1C it, check 0, PASS.
//   other Fail.
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "sys_memory_map.h"
#include "megasoc_resetctrl.h"
#include <stdio.h>
#include <stdint.h>

#define WAIT_LOOPS   500u     // >> handshake (~10 cycles) and reset latency (~30)
#define RESET_WAIT   20000u   // loops; only runs out if the reset never fires

#define STS     (MEGASOC_RESETCTRL->RESET_STATUS)
#define TRIGGER (*(volatile uint32_t *)(SYS_RESETCTRL_BASE + 0xFF0u))
#define MAGIC_A53  0xDB600001u
#define MAGIC_DAP  0xDB600002u

static void wait_loops(uint32_t n) { for (volatile uint32_t i = 0; i < n; i++) { } }

static void fail(const char *msg, uint32_t v)
{
  printf("[MEGASOC-CRP-010] %s (RESET_STATUS=0x%08x)\n", msg, (unsigned)v);
  TEST_FAIL();
  while (1) { }
}

int main(void)
{
  UartStdOutInit();
  printf("MegaSoC hardware debug reset tests\n");
  uint32_t entry = STS;
  printf("Entry RESET_STATUS = 0x%08x\n", (unsigned)entry);

  if (entry == RESET_STATUS_POR_Msk) {
    printf("Phase A: power-on boot\n");
    STS = RESET_STATUS_ALL_Msk;
    wait_loops(WAIT_LOOPS);
    if (STS != 0u) fail("STATUS did not clear", STS);

    printf("Phase A: DAP CDBGRSTREQ handshake (must not reset)\n");
    TRIGGER = MAGIC_DAP;
    wait_loops(WAIT_LOOPS);
    if (STS != 0u) fail("DAP debug-reset request changed RESET_STATUS", STS);
    printf("  ok no reset, STATUS 0 after the DAP handshake\n");

    printf("Phase A: A53 DBGRSTREQ (warm-reset request)\n");
    TRIGGER = MAGIC_A53;
    wait_loops(RESET_WAIT);
    fail("A53 DBGRSTREQ did not reset the system", STS);
  }

  if (entry == RESET_STATUS_DBG_Msk) {
    printf("Phase B: after the debug reset\n");
    printf("  ok RESET_STATUS = 0x%08x (DBG only)\n", (unsigned)entry);
    STS = RESET_STATUS_DBG_Msk;
    wait_loops(WAIT_LOOPS);
    if (STS != 0u) fail("W1C of DBG did not clear", STS);
    printf("  ok DBG cleared\n");
    TEST_PASS();
    while (1) { }
  }

  fail("unexpected entry RESET_STATUS (expected 0x10 or 0x04)", entry);
  return 0;
}
