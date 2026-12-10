//==============================================================================
// cmsdk_uart_reserved_offset_tests.c -- MegaSoC CMSDK APB UART0/UART1
//                                       reserved window 0x014-0xFCC: accesses
//                                       complete, data/effect recorded
//                                       (tc_cmsdk_uart_reserved)
//
// Written 2026-11-22 (CMSDK UART close-out, Phase 4) by test-agent from
// verif/spec/megasoc_spec.md 5.12.1 (Table 4-7 reserved row, T10), 5.12.2 C7,
// 5.12.3 (PREADY/PSLVERR forwarded from the IP, error row), 11 A31 (7) and the
// contract uart_cmsdk_programmers_model (reserved_offsets, apb_response,
// uart_cmsdk_reserved_offset_okay). No RTL read.
//
// vplan: MEGASOC-CUART-011 (cmsdk_uart_reserved_offsets_complete)
//
// Per UART: CTRL/BAUDDIV programmed non-zero first with the UART idle
// (BAUDDIV 0x12345 / 0x54321, CTRL=0x3C: interrupt enables only, no TX/RX),
// snapshot CTRL, BAUDDIV, STATE, INTSTATUS and the 12 ID registers; 32-bit
// READS of 0x014, 0x018, 0x100, 0x800, 0xFCC (first, then all writes); 32-bit
// WRITES of 0xA5A5A5A5 to the same offsets; snapshot again.
// Asserted (A31(7): completion only): every access completes and the CPU
// takes no abort (abort_handler override counts aborts). The OKAY / no-wait
// response itself is the bench assertion a_cuart_reserved_okay (PREADY=1 in
// the first access cycle, PSLVERR=0, slots 5/6, 0x014-0xFCC).
// Recorded, not asserted: read data (CUARTREC:RSVD_RDATA) and whether the
// snapshot changed after the writes (CUARTREC:RSVD_SNAPSHOT_CHANGED).
//
// Markers: CUARTCOV:RSVD:<R014|R018|R100|R800|RFCC>:<Ux>:<READ|WRITE>.
// Knobs: TEST_VERBOSITY=1. Expected sim length: boot + well under 1 ms.
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "sys_memory_map.h"
#include "cuart_common.h"

#define V "MEGASOC-CUART-011"

#define N_RSVD 5
static const unsigned long k_rsvd[N_RSVD] = { 0x014UL, 0x018UL, 0x100UL, 0x800UL, 0xFCCUL };
static const char *k_rbin[N_RSVD] = { "R014", "R018", "R100", "R800", "RFCC" };

#define N_SNAP 16
static const unsigned long k_snap[N_SNAP] = {
  CU_CTRL, CU_BAUD, CU_STATE, CU_INT,
  0xFD0UL, 0xFD4UL, 0xFD8UL, 0xFDCUL, 0xFE0UL, 0xFE4UL, 0xFE8UL, 0xFECUL,
  0xFF0UL, 0xFF4UL, 0xFF8UL, 0xFFCUL,
};

static volatile int g_abort_count;
void abort_handler(void) { g_abort_count++; }

static void snap(int i, uint32_t *s)
{
  int k;
  for (k = 0; k < N_SNAP; k++) s[k] = cu_rd(i, k_snap[k]);
}

static int run_inst(int i)
{
  static const uint32_t k_baud[2] = { 0x12345u, 0x54321u };
  uint32_t s1[N_SNAP], s2[N_SNAP], rd[N_RSVD], changed = 0, diff_mask = 0;
  int e = 0, k, ab_r[N_RSVD], ab_w[N_RSVD], a0;
  char w[80];

  cu_quiesce(i);
  cu_wr(i, CU_BAUD, k_baud[i]);
  cu_wr(i, CU_CTRL, 0x3Cu);
  e += cki(V, i, "setup BAUDDIV readback", k_baud[i], cu_rd(i, CU_BAUD) & BAUD_MASK);
  e += cki(V, i, "setup CTRL readback", 0x3Cu, cu_rd(i, CU_CTRL) & CT_MASK);
  snap(i, s1);

  for (k = 0; k < N_RSVD; k++) {            // reads first
    a0 = g_abort_count;
    rd[k] = cu_rd(i, k_rsvd[k]);
    ab_r[k] = g_abort_count - a0;
  }
  for (k = 0; k < N_RSVD; k++) {            // then writes
    a0 = g_abort_count;
    cu_wr(i, k_rsvd[k], 0xA5A5A5A5u);
    ab_w[k] = g_abort_count - a0;
  }
  snap(i, s2);
  for (k = 0; k < N_SNAP; k++)
    if (s1[k] != s2[k]) { changed = 1; diff_mask |= 1u << k; }

  for (k = 0; k < N_RSVD; k++) {
    printf("CUARTREC:RSVD_RDATA:%s:0x%03x:0x%08x\n", CU_NAME(i), (unsigned)k_rsvd[k], (unsigned)rd[k]);
    snprintf(w, sizeof(w), "read 0x%03x completes without CPU abort", (unsigned)k_rsvd[k]);
    e += cki(V, i, w, 0, (unsigned)ab_r[k]);
    if (ab_r[k] == 0) printf("CUARTCOV:RSVD:%s:%s:READ\n", k_rbin[k], CU_NAME(i));
  }
  for (k = 0; k < N_RSVD; k++) {
    snprintf(w, sizeof(w), "write 0x%03x completes without CPU abort", (unsigned)k_rsvd[k]);
    e += cki(V, i, w, 0, (unsigned)ab_w[k]);
    if (ab_w[k] == 0) printf("CUARTCOV:RSVD:%s:%s:WRITE\n", k_rbin[k], CU_NAME(i));
  }
  printf("[%s] %s snapshot CTRL 0x%x->0x%x BAUDDIV 0x%x->0x%x STATE 0x%x->0x%x INT 0x%x->0x%x\n",
         V, CU_NAME(i), (unsigned)s1[0], (unsigned)s2[0], (unsigned)s1[1], (unsigned)s2[1],
         (unsigned)s1[2], (unsigned)s2[2], (unsigned)s1[3], (unsigned)s2[3]);
  printf("[%s] %s snapshot diff mask 0x%04x (bits: CTRL BAUDDIV STATE INT PID4..CID3)\n", V, CU_NAME(i), (unsigned)diff_mask);
  printf("CUARTREC:RSVD_SNAPSHOT_CHANGED:%s:%u\n", CU_NAME(i), (unsigned)changed);
  cu_quiesce(i);
  return e;
}

int main(void)
{
  int errors = 0, i;

  UartStdOutInit();
  printf("MegaSoC CMSDK UART reserved-offset test (tc_cmsdk_uart_reserved), vplan %s\n", V);
  cu_save();
  for (i = 0; i < 2; i++) errors += run_inst(i);
  errors += ck(V, "no CPU abort in total", 0, (unsigned)g_abort_count);
  cu_restore();
  errors += ck(V, "UART1 BAUDDIV restored", g_cu_sv_baud[1], cu_rd(1, CU_BAUD) & BAUD_MASK);

  printf("Total number of cmsdk_uart_reserved errors: %d\n", errors);
  if (errors == 0) { printf("TEST PASSED\n"); TEST_PASS(); }
  else             { printf("TEST FAILED\n"); TEST_FAIL(); }
  while (1) { }
  return 0;
}
