/*=============================================================================
 * wdog_lock_register_tests.c -- MegaSoC CMSDK APB watchdog WDOGLOCK register
 *                               access (tc_wdog_lock_register)
 *
 * Rewritten 2026-11-24 (Watchdog 8-path close-out, Phase 3, test-agent) from
 * verif/spec/megasoc_spec.md 5.3 WDOGLOCK row, 5.3.1 W1 (read returns bit 0
 * only), W7 (lock blocks LOAD, CONTROL, INTCLR writes; any value but
 * 0x1ACCE551 locks; reset unlocked), 5.3.2 WC3, 5.3.3 H3, 10 S10, 11 A13.
 * Original kept as .c.bak_20261124. No RTL read.
 *
 * vplan: MEGASOC-WDOG-004 (wdog_lock_register_access)
 *
 * WDOGLOCK at SYS_WATCHDOG_BASE + 0xC00 by address arithmetic, never the
 * CMSDK_WDOG struct (S10). WDOGCONTROL.RESEN=0 throughout (H3).
 *   1 reset_unlocked             first watchdog access: WDOGLOCK = 0x00000000
 *   2 other_value_locks          write 1 / 0 / 0x1ACCE550 -> reads 0x00000001
 *   3 load_write_ignored         LOAD=A, lock, LOAD=B -> LOAD reads A
 *   4 control_write_ignored      CONTROL=0, lock, CONTROL=1 -> reads 0, VALUE frozen
 *   5 intclr_write_ignored_resen0 RIS=1 (RESEN=0), lock, INTCLR -> RIS=MIS=1
 *   6 magic_unlocks              0x1ACCE551 -> reads 0; INTCLR clears RIS; LOAD writes
 * Every read while locked must return the value stated (reads unaffected).
 * Markers: WDOGCOV:LOCK:<bin> for the six bins above. No record lines.
 * Knobs: TEST_VERBOSITY=1.
 *============================================================================*/

#include "uart_stdout.h"
#include "system.h"
#include "wdog_common.h"

#define V   "MEGASOC-WDOG-004"
#define CP  "LOCK"

#define LOAD_A      0x11111111u
#define LOAD_B      0x22222222u
#define LOAD_C      0x33333333u
#define LOAD_CTL    0x00100000u
#define LOAD_SHORT  0x00004000u

static int check_eq(const char *what, uint32_t expected, uint32_t got)
{
  if (expected != got) {
    printf("[%s] FAIL %s: exp 0x%x got 0x%x\n", V, what, (unsigned)expected, (unsigned)got);
    return 1;
  }
  printf("[%s] OK %s: 0x%x\n", V, what, (unsigned)got);
  return 0;
}

static void lock(uint32_t v) { wd_wr(WD_LOCK, v); }
static uint32_t lockr(void) { return wd_rd(WD_LOCK); }

int main(void)
{
  int errors = 0, e;
  uint32_t first_lock, v1, v2, ris, mis, ctl, t0, got;

  // FIRST watchdog access of the test (bootloader does not touch it, R8)
  first_lock = lockr();

  UartStdOutInit();
  printf("MegaSoC Watchdog WDOGLOCK register access test [MEGASOC-WDOG-004]\n");
  printf("spec_ref: megasoc_spec.md s5.3 WDOGLOCK, s5.3.1 W1/W7, s5.3.3 H3\n");
  ref_start();

  // 1 reset_unlocked
  printf("[%s] subtest-1: WDOGLOCK post-reset (before any write) = 0x%08x\n", V, (unsigned)first_lock);
  if (check_eq("subtest-1 WDOGLOCK == 0x00000000 at reset (unlocked)", 0u, first_lock) == 0)
    cov(CP, "reset_unlocked");
  else errors++;

  // 2 other_value_locks
  e  = 0;
  lock(0x00000001u);
  e += check_eq("subtest-2 WDOGLOCK after write 0x1", 1u, lockr());
  lock(WD_MAGIC);
  e += check_eq("subtest-2 WDOGLOCK after unlock", 0u, lockr());
  lock(0x00000000u);
  e += check_eq("subtest-2 WDOGLOCK after write 0x0", 1u, lockr());
  lock(WD_MAGIC);
  e += check_eq("subtest-2 WDOGLOCK after unlock", 0u, lockr());
  lock(0x1ACCE550u);
  e += check_eq("subtest-2 WDOGLOCK after write 0x1ACCE550", 1u, lockr());
  lock(WD_MAGIC);
  e += check_eq("subtest-2 WDOGLOCK after unlock", 0u, lockr());
  if (e == 0) cov(CP, "other_value_locks");
  errors += e;

  // 3 load_write_ignored
  e = 0;
  wd_wr(WD_CTRL, 0u);
  wd_wr(WD_LOAD, LOAD_A);
  e += check_eq("subtest-3 WDOGLOAD write while unlocked (positive control)", LOAD_A, wd_rd(WD_LOAD));
  lock(0x00000001u);
  e += check_eq("subtest-3 WDOGLOCK locked", 1u, lockr());
  wd_wr(WD_LOAD, LOAD_B);
  e += check_eq("subtest-3 WDOGLOAD unchanged after locked write", LOAD_A, wd_rd(WD_LOAD));
  e += check_eq("subtest-3 WDOGLOCK still locked", 1u, lockr());
  if (e == 0) cov(CP, "load_write_ignored");
  errors += e;
  lock(WD_MAGIC);

  // 4 control_write_ignored
  e = 0;
  wd_wr(WD_CTRL, 0u);
  wd_wr(WD_INTCLR, 1u);
  wd_wr(WD_LOAD, LOAD_CTL);
  e += check_eq("subtest-4 WDOGCONTROL = 0 before lock", 0u, wd_rd(WD_CTRL));
  lock(0x00000001u);
  wd_wr(WD_CTRL, WD_INTEN);
  ctl = wd_rd(WD_CTRL);
  v1 = wd_rd(WD_VALUE);
  ref_wait(2000u);
  v2 = wd_rd(WD_VALUE);
  e += check_eq("subtest-4 WDOGCONTROL still 0 after locked write", 0u, ctl);
  e += check_eq("subtest-4 VALUE equal 2000 cycles apart (counter not started)", v1, v2);
  e += check_eq("subtest-4 WDOGLOCK still locked", 1u, lockr());
  if (e == 0) cov(CP, "control_write_ignored");
  errors += e;
  lock(WD_MAGIC);

  // 5 intclr_write_ignored_resen0 (RESEN=0 only, H3)
  e = 0;
  wd_wr(WD_CTRL, 0u);
  wd_wr(WD_INTCLR, 1u);
  wd_wr(WD_LOAD, LOAD_SHORT);
  wd_wr(WD_CTRL, WD_INTEN);                     // RESEN=0
  e += check_eq("subtest-5 WDOGCONTROL = 0x1 (RESEN=0)", WD_INTEN, wd_rd(WD_CTRL));
  got = 0;
  t0 = ref_now();
  while ((uint32_t)(ref_now() - t0) < 4u * (LOAD_SHORT + 1u))
    if (wd_rd(WD_RIS) & 1u) { got = 1; break; }
  e += check_eq("subtest-5 WDOGRIS[0] set before lock", 1u, got);
  lock(0x00000001u);
  wd_wr(WD_INTCLR, 1u);
  ris = wd_rd(WD_RIS);
  mis = wd_rd(WD_MIS);
  e += check_eq("subtest-5 WDOGRIS[0] still 1 after locked WDOGINTCLR", 1u, ris & 1u);
  e += check_eq("subtest-5 WDOGMIS[0] still 1 after locked WDOGINTCLR", 1u, mis & 1u);
  e += check_eq("subtest-5 WDOGLOCK still locked", 1u, lockr());
  if (e == 0) cov(CP, "intclr_write_ignored_resen0");
  errors += e;

  // 6 magic_unlocks (still locked from 5, counter running with RESEN=0)
  e = 0;
  lock(WD_MAGIC);
  e += check_eq("subtest-6 WDOGLOCK after 0x1ACCE551", 0u, lockr());
  wd_wr(WD_INTCLR, 1u);
  e += check_eq("subtest-6 WDOGRIS[0] cleared by WDOGINTCLR after unlock", 0u, wd_rd(WD_RIS) & 1u);
  wd_wr(WD_LOAD, LOAD_C);
  e += check_eq("subtest-6 WDOGLOAD write takes effect after unlock", LOAD_C, wd_rd(WD_LOAD));
  if (e == 0) cov(CP, "magic_unlocks");
  errors += e;

  // Clean-up: CONTROL=0, INTCLR, unlocked, LOAD back to reset value
  wd_wr(WD_CTRL, 0u);
  wd_wr(WD_INTCLR, 1u);
  wd_wr(WD_LOAD, 0xFFFFFFFFu);
  errors += check_eq("clean-up WDOGLOCK unlocked", 0u, lockr());
  errors += check_eq("clean-up WDOGRIS[0]", 0u, wd_rd(WD_RIS) & 1u);
  ref_stop();

  printf("Total errors: %d\n", errors);
  if (errors == 0) { printf("TEST PASSED\n"); TEST_PASS(); }
  else             { printf("TEST FAILED\n"); TEST_FAIL(); }
  while (1) { }
}
