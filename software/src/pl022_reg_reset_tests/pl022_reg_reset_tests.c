//==============================================================================
// pl022_reg_reset_tests.c -- MegaSoC PL022 SSP (0x4000_9000): cold reset
//                            values, ID reachability, register write/readback
//                            (tc_pl022_reg_reset)
//
// Written 2026-11-22 (PL022 8-path close-out) by test-agent from
// verif/spec/megasoc_spec.md 5.5.2 (register map, reset column, ID registers),
// 5.5.4 (reset table), 5.5.7 (APB width facts), 5.5.8 (reachability, register,
// reset rows), 5.5.9, 11 A32(1), the contract pl022_programmers_model and
// BENCH.md "PL022 SPI responder and pad checker". No RTL read.
//
// vplan: MEGASOC-PL022-001 (ID registers, reachability)
//        MEGASOC-PL022-002 (a) cold-reset values
//        MEGASOC-PL022-015 (RW register write/readback)
//
// 1. FIRST action of main(), before UartStdOutInit() and any PL022 write:
//    read SSPCR0, SSPCR1, SSPSR, SSPCPSR, SSPIMSC, SSPRIS, SSPMIS, SSPDMACR,
//    SSPTCR (read only; 0x080 is never written here). Expected (spec 5.5.4):
//    0x0000, 0x0 [3:0], 0x03 [4:0], 0x00 [7:0], 0x0, 0x8, 0x0, 0x0, 0x0 [1:0];
//    [31:16]=0 on every read (tie). "Read unpredictable" bits (CR1[15:4],
//    SR[15:5], CPSR[15:8]) are recorded (PL022REC:RESET_UPPER), not asserted.
//    SSPDR / SSPICR / SSPITIP / SSPITOP are not read.
// 2. ID registers (PL022-001), 32-bit reads, read twice (at reset and after
//    programming SSPCR0/SSPCR1/SSPCPSR): exact 0x22 0x10 0x34 0x00 0x0D 0xF0
//    0x05 0xB1 with [31:8]=0. PeriphID2 is recorded; a value other than 0x34
//    is FLAGGED (PL022REC:PERIPHID2_FLAG), not failed (A32(1)).
// 3. Write/readback (PL022-015), SSE=0 and MS=0 throughout, each write is
//    0xFFFF0000 | pattern ([31:16] dropped): readback [15:0] == pattern within
//    the implemented width, [31:16]=0.
//      SSPCR0  ONES 0xFF8F  ALT_A 0xAA53  ALT_5 0x55A7  ZERO 0x0003
//      SSPCR1  ONES 0x9 (LBM+SOD) ALT_A 0x8 (SOD) ALT_5 0x1 (LBM) ZERO 0x0:
//              LBM bit and SSE=MS=0 asserted; SOD readback recorded only
//      SSPCPSR ONES 0xFE  ALT_A 0xAA  ALT_5 0x54  ZERO 0x00, plus 0x02
//      SSPIMSC ONES 0xF   ALT_A 0xA   ALT_5 0x5   ZERO 0x0, and with each mask
//              SSPMIS == SSPRIS & SSPIMSC (TXRIS=1 at idle -> TXMIS = TXIM)
//      SSPDMACR ONES 0x3  ALT_A 0x2   ALT_5 0x1   ZERO 0x0 (register only)
//    Registers restored to reset values at the end.
//
// Markers (each only after the software check passed):
//   PL022COV:RESET:COLD:ALL (or per register), PL022COV:REACH:<ID>,
//   PL022REC:PERIPHID2:0x.., SPICOV:REG_RW:<REG>:<PATTERN>.
// Knobs: TEST_VERBOSITY=1. Expected sim length: boot (~6.5 ms) + ~60 printf
//   lines (~8 ms), about 15 ms.
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "sys_memory_map.h"
#include "pl022_common.h"

#define V1  "MEGASOC-PL022-001"
#define V2  "MEGASOC-PL022-002"
#define V15 "MEGASOC-PL022-015"

#define N_RST 9
static const unsigned long k_rst_off[N_RST] = {
  P22_CR0, P22_CR1, P22_SR, P22_CPSR, P22_IMSC, P22_RIS, P22_MIS, P22_DMACR, P22_TCR };
static const char *k_rst_nm[N_RST] = { "CR0", "CR1", "SR", "CPSR", "IMSC", "RIS", "MIS", "DMACR", "TCR" };
static const uint32_t k_rst_msk[N_RST] = { 0xFFFFu, 0xFu, 0x1Fu, 0xFFu, 0xFu, 0xFu, 0xFu, 0x3u, 0x3u };
static const uint32_t k_rst_val[N_RST] = { 0x0000u, 0x0u, 0x03u, 0x00u, 0x0u, 0x8u, 0x0u, 0x0u, 0x0u };
// Bits the TRM calls "read unpredictable" inside [15:0]: recorded only.
static const uint32_t k_rst_unp[N_RST] = { 0x0u, 0xFFF0u, 0xFFE0u, 0xFF00u, 0x0u, 0x0u, 0x0u, 0x0u, 0x0u };

#define N_ID 8
static const unsigned long k_id_off[N_ID] = { 0xFE0, 0xFE4, 0xFE8, 0xFEC, 0xFF0, 0xFF4, 0xFF8, 0xFFC };
static const uint32_t k_id_val[N_ID] = { 0x22, 0x10, 0x34, 0x00, 0x0D, 0xF0, 0x05, 0xB1 };
static const char *k_id_bin[N_ID] = { "PERIPHID0", "PERIPHID1", "PERIPHID2_0X34", "PERIPHID3",
                                      "PCELLID0", "PCELLID1", "PCELLID2", "PCELLID3" };

static uint32_t g_rst[N_RST];

static int check_ids(const char *when, int print_markers)
{
  int e = 0, k;
  uint32_t v;
  char w[64];
  for (k = 0; k < N_ID; k++) {
    v = p22_rd(k_id_off[k]);
    if (k == 2) {   // PeriphID2: [31:8]=0 asserted, value recorded / flagged (A32(1))
      snprintf(w, sizeof(w), "%s PeriphID2 [31:8]", when);
      e += ck(V1, w, 0, v >> 8);
      if (print_markers) printf("PL022REC:PERIPHID2:0x%02x\n", (unsigned)v);
      if ((v & 0xFFu) != 0x34u) {
        printf("PL022REC:PERIPHID2_FLAG:0x%02x_NOT_0X34\n", (unsigned)v);
        printf("[%s] FLAG: PeriphID2=0x%x, r1p4 table value 0x34 (A32(1))\n", V1, (unsigned)v);
      } else if (print_markers) {
        printf("PL022COV:REACH:%s\n", k_id_bin[k]);
      }
      continue;
    }
    snprintf(w, sizeof(w), "%s ID 0x%03x exact 32-bit value", when, (unsigned)k_id_off[k]);
    if (ck(V1, w, k_id_val[k], v) == 0) {
      if (print_markers) printf("PL022COV:REACH:%s\n", k_id_bin[k]);
    } else {
      e++;
    }
  }
  return e;
}

static int check_cold(void)
{
  int e = 0, k, ek, all = 1;
  char w[64];
  for (k = 0; k < N_RST; k++) {
    snprintf(w, sizeof(w), "cold %s reset value", k_rst_nm[k]);
    ek = ck(V2, w, k_rst_val[k], g_rst[k] & k_rst_msk[k]);
    snprintf(w, sizeof(w), "cold %s [31:16]", k_rst_nm[k]);
    ek += ck(V2, w, 0, g_rst[k] >> 16);
    if (ek) all = 0;
    e += ek;
  }
  printf("PL022REC:RESET_UPPER:COLD:CR1=0x%x:SR=0x%x:CPSR=0x%x\n",
         (unsigned)(g_rst[1] & k_rst_unp[1]), (unsigned)(g_rst[2] & k_rst_unp[2]),
         (unsigned)(g_rst[3] & k_rst_unp[3]));
  if (all) {
    printf("PL022COV:RESET:COLD:ALL\n");
  } else {
    for (k = 0; k < N_RST; k++)
      if ((g_rst[k] & k_rst_msk[k]) == k_rst_val[k] && (g_rst[k] >> 16) == 0)
        printf("PL022COV:RESET:COLD:%s\n", k_rst_nm[k]);
  }
  return e;
}

// ---- PL022-015 ---------------------------------------------------------------
static const char *k_pat_nm[4] = { "ONES", "ALT_A", "ALT_5", "ZERO" };

// Write 0xFFFF0000|pat, read back; returns errors. mask = asserted bits.
static int rw_one(const char *reg, unsigned long off, uint32_t pat, uint32_t mask, const char *pnm,
                  uint32_t *rb)
{
  int e = 0;
  uint32_t v;
  char w[64];
  p22_wr(off, 0xFFFF0000u | pat);
  v = p22_rd(off);
  *rb = v;
  snprintf(w, sizeof(w), "%s %s write 0x%04x readback", reg, pnm, (unsigned)pat);
  e += ck(V15, w, pat & mask, v & mask);
  snprintf(w, sizeof(w), "%s %s readback [31:16]", reg, pnm);
  e += ck(V15, w, 0, v >> 16);
  return e;
}

static int reg_rw(void)
{
  static const uint32_t cr0p[4]   = { 0xFF8Fu, 0xAA53u, 0x55A7u, 0x0003u };
  static const uint32_t cr1p[4]   = { 0x9u, 0x8u, 0x1u, 0x0u };
  static const uint32_t cpsrp[4]  = { 0xFEu, 0xAAu, 0x54u, 0x00u };
  static const uint32_t imscp[4]  = { 0xFu, 0xAu, 0x5u, 0x0u };
  static const uint32_t dmacrp[4] = { 0x3u, 0x2u, 0x1u, 0x0u };
  int e = 0, ep, p;
  uint32_t rb, ris, mis;
  char w[64];

  p22_wr(P22_CR1, 0u);   // SSE=0, MS=0 for the whole item
  for (p = 0; p < 4; p++) {
    ep = rw_one("SSPCR0", P22_CR0, cr0p[p], 0xFFFFu, k_pat_nm[p], &rb);
    e += ep;
    if (!ep) printf("SPICOV:REG_RW:CR0:%s\n", k_pat_nm[p]);
  }
  for (p = 0; p < 4; p++) {
    // LBM (bit0) and SSE=MS=0 asserted; SOD (bit3, no function in master mode) recorded.
    ep = rw_one("SSPCR1", P22_CR1, cr1p[p], 0x7u, k_pat_nm[p], &rb);
    e += ep;
    printf("PL022REC:CR1_SOD:%s:wrote=0x%x:read=0x%x\n", k_pat_nm[p], (unsigned)cr1p[p],
           (unsigned)(rb & 0xFu));
    if (!ep) printf("SPICOV:REG_RW:CR1:%s\n", k_pat_nm[p]);
  }
  p22_wr(P22_CR1, 0u);
  for (p = 0; p < 4; p++) {
    ep = rw_one("SSPCPSR", P22_CPSR, cpsrp[p], 0xFFu, k_pat_nm[p], &rb);
    e += ep;
    if (!ep) printf("SPICOV:REG_RW:CPSR:%s\n", k_pat_nm[p]);
  }
  e += rw_one("SSPCPSR", P22_CPSR, 0x02u, 0xFFu, "MIN", &rb);
  for (p = 0; p < 4; p++) {
    ep = rw_one("SSPIMSC", P22_IMSC, imscp[p], 0xFu, k_pat_nm[p], &rb);
    // SSE=0, FIFOs empty: SSPRIS = 0x8 (TXRIS); SSPMIS = SSPRIS & SSPIMSC (spec 5.5.2)
    ris = p22_rd(P22_RIS) & 0xFu;
    mis = p22_rd(P22_MIS) & 0xFu;
    snprintf(w, sizeof(w), "SSPIMSC %s: SSPRIS idle value", k_pat_nm[p]);
    ep += ck(V15, w, 0x8u, ris);
    snprintf(w, sizeof(w), "SSPIMSC %s: SSPMIS == SSPRIS & SSPIMSC", k_pat_nm[p]);
    ep += ck(V15, w, ris & imscp[p], mis);
    e += ep;
    if (!ep) printf("SPICOV:REG_RW:IMSC:%s\n", k_pat_nm[p]);
  }
  for (p = 0; p < 4; p++) {
    ep = rw_one("SSPDMACR", P22_DMACR, dmacrp[p], 0x3u, k_pat_nm[p], &rb);
    e += ep;
    if (!ep) printf("SPICOV:REG_RW:DMACR:%s\n", k_pat_nm[p]);
  }
  // Restore reset values (SSE stays 0).
  p22_wr(P22_IMSC, 0u);
  p22_wr(P22_DMACR, 0u);
  p22_wr(P22_CPSR, 0u);
  p22_wr(P22_CR0, 0u);
  p22_wr(P22_CR1, 0u);
  e += ck(V15, "restored SSPCR0", 0, p22_rd(P22_CR0) & 0xFFFFu);
  e += ck(V15, "restored SSPCR1", 0, p22_rd(P22_CR1) & 0xFu);
  e += ck(V15, "restored SSPCPSR", 0, p22_rd(P22_CPSR) & 0xFFu);
  e += ck(V15, "restored SSPIMSC", 0, p22_rd(P22_IMSC) & 0xFu);
  e += ck(V15, "restored SSPDMACR", 0, p22_rd(P22_DMACR) & 0x3u);
  e += ck(V15, "SSPSR idle after the item", SR_IDLE, p22_quiet_sr());
  return e;
}

int main(void)
{
  int errors = 0, k;

  // FIRST: PL022 registers before any PL022 write and before any print.
  for (k = 0; k < N_RST; k++) g_rst[k] = p22_rd(k_rst_off[k]);

  UartStdOutInit();
  printf("MegaSoC PL022 reset/ID/readback test (tc_pl022_reg_reset)\n");
  printf("vplan: %s %s(a) %s\n", V1, V2, V15);
  tmr_start();
  printf("[%s] cold: CR0=%x CR1=%x SR=%x CPSR=%x IMSC=%x RIS=%x MIS=%x DMACR=%x TCR=%x\n", V2,
         (unsigned)g_rst[0], (unsigned)g_rst[1], (unsigned)g_rst[2], (unsigned)g_rst[3],
         (unsigned)g_rst[4], (unsigned)g_rst[5], (unsigned)g_rst[6], (unsigned)g_rst[7],
         (unsigned)g_rst[8]);
  errors += check_cold();

  // PL022-001: IDs at reset, then again after programming CR0/CR1/CPSR.
  errors += check_ids("reset", 1);
  p22_wr(P22_CR1, CR1_LBM);                 // SSE=0
  p22_wr(P22_CR0, P22_CR0V(0x12, 1, 1, FRF_MOTO, 8));
  p22_wr(P22_CPSR, 0x24u);
  errors += check_ids("programmed", 0);
  p22_wr(P22_CR1, 0u);
  p22_wr(P22_CR0, 0u);
  p22_wr(P22_CPSR, 0u);

  errors += reg_rw();

  tmr_restore();
  printf("Total number of pl022_reg_reset errors: %d\n", errors);
  if (errors == 0) { printf("TEST PASSED\n"); TEST_PASS(); }
  else             { printf("TEST FAILED\n"); TEST_FAIL(); }
  while (1) { }
  return 0;
}
