//==============================================================================
// sie300_exclusive_tests.c -- MegaSoC SIE-300 SRAM controller exclusive
//                             monitor test (MEGASOC-SIE-005).
//
// What is checked (SIE-300 TRM 101526 section 5.1)
//   The AXI5 SRAM controller in front of the 64 KB SRAM (u_SRAM_wrapper,
//   EXCLUSIVE_MONITORS=2) answers an exclusive read with EXOKAY and tags the
//   (address, ID). An exclusive write succeeds (EXOKAY, data written) only if
//   the tag is still there; a non-exclusive write to the tagged address in
//   between clears it, and the exclusive write then gets OKAY and its data is
//   dropped. On the CPU side that is LDXR/STXR with STXR status 0 or 1.
//
// Why the data cache is switched off around each sequence
//   Caches are on from boot.s (enable_caches). LDXR/STXR to cacheable memory
//   are resolved inside the CPU and never reach SRAM_AXI as exclusives. The
//   boot page table lives in flash and maps the SRAM Normal write-back, so
//   there is no non-cacheable alias to use. Each sequence therefore runs in
//   one register-only assembly block that clears SCTLR.C, does the exclusive
//   accesses (Normal Non-cacheable now), and sets SCTLR.C again. No stack or
//   global data is touched while C=0. The test lines are cleaned and
//   invalidated (DC CIVAC) before and after, and interrupts are masked.
//
// Cases (each on its own 64-byte line in unused SRAM at 0x0080_F000)
//   A   LDXR, STXR                 -> status 0, memory = new value
//   B   LDXR, STR (other value), STXR
//                                  -> status 1, memory = the STR value
//   A2  case A again on a fresh line, after B: the monitor still works.
//   Whether the A53's own local monitor already fails B (no AWLOCK write on
//   the bus) is IMPLEMENTATION DEFINED; the bench monitor shows which.
//
// Bench evidence: megasoc_sie300_excl_monitor.sv on SRAM_AXI prints every
// exclusive read/write with its response, models the tag, and ends with
//   MEGASOC_SIE300_EXCL SUMMARY (SIE-005): ... RESULT=PASS|FAIL
// Expected for this test: excl_rd=3 rd_exokay=3, wr_exokay=2 (A and A2),
// and for B either an OKAY exclusive write (global monitor cleared) or no
// exclusive write at all (local monitor cleared), tag_clears_by_write>=1.
//
// No RTL read. TRM section 5.1 pp. 5-37/38 is the spec reference.
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include <stdio.h>
#include <stdint.h>

#define SRAM_TEST_BASE  0x0080F000UL   // unused tail of the 64 KB SRAM
#define LINE_A          (SRAM_TEST_BASE + 0x000u)
#define LINE_B          (SRAM_TEST_BASE + 0x040u)
#define LINE_A2         (SRAM_TEST_BASE + 0x080u)

#define INIT_A    0x1111111111111111ULL
#define NEW_A     0xA5A5A5A55A5A5A5AULL
#define INIT_B    0x2222222222222222ULL
#define NEW_B     0xB0B0B0B00B0B0B0BULL   // must NOT land
#define INTERLOPE 0xC3C3C3C33C3C3C3CULL   // plain store between LDXR and STXR
#define INIT_A2   0x3333333333333333ULL
#define NEW_A2    0xD1D1D1D11D1D1D1DULL

typedef struct {
  uint64_t loaded;    // value LDXR returned
  uint32_t status;    // STXR status: 0 = success, 1 = fail
} excl_res_t;

static uint32_t current_el(void)
{
  uint64_t el;
  __asm__ volatile ("mrs %0, CurrentEL" : "=r"(el));
  return (uint32_t)((el >> 2) & 3u);
}

static void civac(uintptr_t a)
{
  __asm__ volatile ("dc civac, %0\n\tdsb sy" :: "r"(a) : "memory");
}

// One exclusive sequence with the data cache off. interlope != 0 inserts a
// plain store of 'val_b' to the same address between LDXR and STXR.
// Register-only between the two SCTLR writes.
static excl_res_t excl_seq(uint32_t el, uintptr_t addr, uint64_t newval,
                           uint64_t interlope, uint64_t val_b)
{
  excl_res_t r;
  uint64_t ld, st, save, tmp;

  civac(addr);
  if (el == 3u) {
    __asm__ volatile (
      "mrs   %[save], sctlr_el3          \n\t"
      "bic   %[tmp], %[save], #4         \n\t"   // C = 0
      "dsb   sy                          \n\t"
      "msr   sctlr_el3, %[tmp]           \n\t"
      "isb                               \n\t"
      "ldxr  %[ld], [%[a]]               \n\t"
      "cbz   %[il], 1f                   \n\t"
      "str   %[vb], [%[a]]               \n\t"
      "dmb   sy                          \n\t"
      "1:                                \n\t"
      "stxr  %w[st], %[nv], [%[a]]       \n\t"
      "dsb   sy                          \n\t"
      "msr   sctlr_el3, %[save]          \n\t"   // C back on
      "isb                               \n\t"
      : [ld] "=&r"(ld), [st] "=&r"(st), [save] "=&r"(save), [tmp] "=&r"(tmp)
      : [a] "r"(addr), [nv] "r"(newval), [il] "r"(interlope), [vb] "r"(val_b)
      : "memory");
  } else {
    __asm__ volatile (
      "mrs   %[save], sctlr_el1          \n\t"
      "bic   %[tmp], %[save], #4         \n\t"
      "dsb   sy                          \n\t"
      "msr   sctlr_el1, %[tmp]           \n\t"
      "isb                               \n\t"
      "ldxr  %[ld], [%[a]]               \n\t"
      "cbz   %[il], 1f                   \n\t"
      "str   %[vb], [%[a]]               \n\t"
      "dmb   sy                          \n\t"
      "1:                                \n\t"
      "stxr  %w[st], %[nv], [%[a]]       \n\t"
      "dsb   sy                          \n\t"
      "msr   sctlr_el1, %[save]          \n\t"
      "isb                               \n\t"
      : [ld] "=&r"(ld), [st] "=&r"(st), [save] "=&r"(save), [tmp] "=&r"(tmp)
      : [a] "r"(addr), [nv] "r"(newval), [il] "r"(interlope), [vb] "r"(val_b)
      : "memory");
  }
  civac(addr);   // drop any line the prefetcher pulled in before C went off

  r.loaded = ld;
  r.status = (uint32_t)st;
  return r;
}

// Seed a test word with the cache on, then push it to SRAM
static void seed(uintptr_t a, uint64_t v)
{
  *(volatile uint64_t *)a = v;
  civac(a);
}

static uint64_t rd(uintptr_t a)
{
  civac(a);
  return *(volatile uint64_t *)a;
}

static int check64(const char *what, uint64_t exp, uint64_t got)
{
  if (exp != got) {
    printf("[MEGASOC-SIE-005] %s: exp 0x%016llx got 0x%016llx\n", what,
           (unsigned long long)exp, (unsigned long long)got);
    return 1;
  }
  printf("[MEGASOC-SIE-005] %s: OK (0x%016llx)\n", what, (unsigned long long)got);
  return 0;
}

int main(void)
{
  int errors = 0;
  uint32_t el;
  uint64_t daif;
  excl_res_t a, b, a2;

  UartStdOutInit();
  printf("MegaSoC SIE-300 SRAM exclusive monitor test\n");
  printf("vplan: MEGASOC-SIE-005\n");

  el = current_el();
  printf("Running at EL%u; test lines 0x%08lx 0x%08lx 0x%08lx\n", el,
         (unsigned long)LINE_A, (unsigned long)LINE_B, (unsigned long)LINE_A2);
  if (el != 3u && el != 1u) {
    printf("[MEGASOC-SIE-005] unexpected exception level\n");
    TEST_FAIL();
    return 0;
  }

  seed(LINE_A, INIT_A);
  seed(LINE_B, INIT_B);
  seed(LINE_A2, INIT_A2);

  __asm__ volatile ("mrs %0, daif" : "=r"(daif));
  __asm__ volatile ("msr daifset, #0xf\n\tisb" ::: "memory");
  a  = excl_seq(el, LINE_A,  NEW_A,  0u, 0u);
  b  = excl_seq(el, LINE_B,  NEW_B,  1u, INTERLOPE);
  a2 = excl_seq(el, LINE_A2, NEW_A2, 0u, 0u);
  __asm__ volatile ("msr daif, %0\n\tisb" :: "r"(daif) : "memory");

  printf("Case A : LDXR 0x%016llx, STXR status %u\n", (unsigned long long)a.loaded, a.status);
  printf("Case B : LDXR 0x%016llx, STR, STXR status %u\n", (unsigned long long)b.loaded, b.status);
  printf("Case A2: LDXR 0x%016llx, STXR status %u\n", (unsigned long long)a2.loaded, a2.status);

  errors += check64("A  LDXR returned the seeded value", INIT_A, a.loaded);
  errors += check64("A  STXR succeeded (status 0)", 0u, a.status);
  errors += check64("A  memory holds the STXR value", NEW_A, rd(LINE_A));
  errors += check64("B  LDXR returned the seeded value", INIT_B, b.loaded);
  errors += check64("B  STXR failed after the plain store (status 1)", 1u, b.status);
  errors += check64("B  memory holds the plain-store value (STXR data dropped)", INTERLOPE, rd(LINE_B));
  errors += check64("A2 LDXR returned the seeded value", INIT_A2, a2.loaded);
  errors += check64("A2 STXR succeeded after B (status 0)", 0u, a2.status);
  errors += check64("A2 memory holds the STXR value", NEW_A2, rd(LINE_A2));

  printf("Total number of SIE-300 exclusive errors: %d\n", errors);
  printf("Bus-level result: see MEGASOC_SIE300_EXCL lines and SUMMARY in the run log\n");
  if (errors == 0) TEST_PASS(); else TEST_FAIL();
  return 0;
}
