//==============================================================================
// pl022_error_tests.c -- MegaSoC PL022 SSP error path: reserved offsets,
//                        read-only register writes, illegal settings, RX
//                        overrun over the pads (tc_pl022_error)
//
// Written 2026-11-22 (PL022 8-path close-out) by test-agent from
// verif/spec/megasoc_spec.md 5.5.2 (register map, reserved and test-range
// rules), 5.5.5 (SSPRORINTR row, RX overrun bullet, GIC level config),
// 5.5.6 (error-path table), 5.5.7 (PREADY/PSLVERR ties), 5.5.8 error row,
// 11 A32(10), the contract pl022_programmers_model.error_path and BENCH.md
// "PL022 SPI responder and pad checker". No RTL read.
//
// vplan: MEGASOC-PL022-005 reserved offsets complete, no bus error
//        MEGASOC-PL022-006 read-only register writes
//        MEGASOC-PL022-007 illegal settings (characterise; never with SSE=1)
//        MEGASOC-PL022-008 RX overrun over the pads
//
// GIC (fixed 2026-11-23): SPIs 98-102 level-sensitive (GICD_ICFGR6) and
// enabled, GICD_CTLR.Enable=1, GICC_PMR=0xFF, GICC_CTLR.Enable=1, with PSTATE.I
// masked for the whole test (nothing taken, no IAR read), so the pending bits
// (GICD_ISPENDR3) follow the line levels. A disabled SPI / GICD_CTLR.Enable=0
// does not show the level in this integration. Before any "not pending"
// check the GIC is first shown live in the same setup: IMSC=TXIM at idle
// (TXRIS=1) gives SPI 98+100 pending, IMSC without TXIM gives none. Every
// pending wait counts a failure on timeout. GIC and DAIF restored at the end.
// Order (destructive / unpredictable steps last):
//  006 (a) hard: GIC live probe (above); with SSPIMSC=0x0 and 0xF, write 0xFFFF and 0x0000 to SSPRIS
//      and SSPMIS; SSPRIS, SSPMIS, SSPIMSC and the SPI 98-102 pending bits
//      are unchanged (TRM 3.3.7/3.3.8 "a write has no effect"); with
//      IMSC=0xF, SPI 98 and 100 pending, 99/101/102 not (TXRIS=1 at idle).
//      (b) record: 0xFFFF / 0x0000 to SSPSR and the 8 ID registers, readback
//      compared with 0x03 / the ID values, difference FLAGGED. (c) record:
//      read of WO SSPICR ([31:16]=0 asserted, the tie).
//  007 (a) hard: SSPCPSR 0x01 -> 0x00, 0x05 -> 0x04, 0xFF -> 0xFE.
//      (b) record: SSPCR0 DSS=0000/0001/0010 and FRF=11 readback, SSE=0;
//      SSPSR.BSY=0 asserted (spec 5.5 property 1).
//      (c) record: legal DSS=8/CPSDVSR=2 first, then 9 SSPDR writes with SSE=0;
//      hard: TNF=1 after writes 1-7, TNF=0 after the 8th and the 9th; SSPSR
//      after each recorded; LBM=1 + SSE=1, RX words read and recorded.
//  008 hard: Motorola mode 0, DSS=16, LBM=0, responder (R1 = seed, Rk =
//      ~TX(k-1)). GIC live probe (IMSC=TXIM -> 98+100, then IMSC=RORIM ->
//      none pending), SSPIMSC=RORIM. 8 words primed, SSE=1, all 8 received:
//      RFF=1 and RORRIS=0, no SPI 98-102 pending. 9th word written: after it
//      RORRIS=1, RORMIS=1, SPI 101 and 98 pending, 99/100/102 not. RX FIFO
//      read: exactly R1..R8 in order (R9 lost, FIFO kept) then RNE=0. RORIC
//      write: RORRIS=RORMIS=0, SPI 101/98 not pending (marker only when
//      101+98 were seen pending first). (The vplan writes the
//      9th word as soon as TNF=1; here it is written after the 8th frame so
//      the "RFF without ROR" state is observed without a race. Same checks.)
//  005 hard: SSPCR0/CR1(SSE=0)/CPSR/IMSC/DMACR programmed to non-reset
//      values, snapshot with SR, RIS, MIS, IDs; 32-bit reads of 0x028 0x050
//      0x07C 0x090 0x800 0xFCC 0xFD0 0xFDC complete with no CPU abort and
//      [31:16]=0; data recorded; snapshot unchanged. (OKAY/no-wait is the
//      bench assertion a_pl022_apb_okay_no_wait.)
//  007 (e): SSPDR read with RNE=0 completes, no abort; data recorded.
//  005 optional (PL022_RSVD_WRITES=1, default): one write each to 0x028,
//      0x090, 0xFD0: no abort (hard); snapshot change recorded; then the
//      registers are reprogrammed to reset values (readback recorded).
// The test registers 0x080-0x08C are never accessed.
//
// Markers: PL022COV:RO:<...>, PL022COV:ILLEGAL:<...>, PL022COV:ROR:<...>,
//   ILLCOV:PL022_RESERVED:<R028_07C|R090_FCC|RFD0_FDC>:READ,
//   ILLCOV:PL022_RESERVED:<W028|W090|WFD0>:WRITE, PL022REC:<key>:<value>.
// Knobs: PL022_SEED (hex), PL022_RSVD_WRITES (default 1), TEST_VERBOSITY=1.
// Expected sim length: boot ~6.5 ms + ~45 lines (~7 ms), about 15 ms.
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "sys_memory_map.h"
#include "irq.h"
#include "pl022_common.h"

#define V5 "MEGASOC-PL022-005"
#define V6 "MEGASOC-PL022-006"
#define V7 "MEGASOC-PL022-007"
#define V8 "MEGASOC-PL022-008"

#ifndef PL022_SEED
#define PL022_SEED 0xA5C3u
#endif
#ifndef PL022_RSVD_WRITES
#define PL022_RSVD_WRITES 1u
#endif
#define ROR_CPS 2u
#define ROR_SCR 7u
#define ROR_T   P22_T(ROR_CPS, ROR_SCR)

static volatile int g_abort_count;
void abort_handler(void) { g_abort_count++; }

static const unsigned long k_id_off[8] = { 0xFE0, 0xFE4, 0xFE8, 0xFEC, 0xFF0, 0xFF4, 0xFF8, 0xFFC };
static const uint32_t k_id_val[8] = { 0x22, 0x10, 0x34, 0x00, 0x0D, 0xF0, 0x05, 0xB1 };

// ---- PL022-006 ------------------------------------------------------------------
static int ro_writes(void)
{
  static const unsigned long k_ro[2] = { P22_RIS, P22_MIS };
  static const char *k_ro_nm[2] = { "SSPRIS", "SSPMIS" };
  static const uint32_t k_wv[2] = { 0xFFFFu, 0x0000u };
  static const uint32_t k_im[2] = { 0x0u, 0xFu };
  int e = 0, eok[2] = { 0, 0 }, r, j, i, k, flag_sr = 0, flag_id = 0, live;
  uint32_t ris0, mis0, im0, pend0, ris1, mis1, im1, pend1, v;
  char w[88];

  p22_disable_drain();
  // GIC live probe: the line must be seen pending before "not pending" means anything.
  p22_wr(P22_IMSC, INT_TX);
  live = p22_pend_expect(V6, "GIC live: IMSC=TXIM at idle: SPI 98+100 pending",
                         PEND_BIT(SPI_COMB) | PEND_BIT(SPI_TXI), 2000u);
  p22_wr(P22_IMSC, 0u);
  live += p22_pend_expect(V6, "GIC live: IMSC=0: SPI 98-102 not pending", 0u, 2000u);
  e += live;
  for (i = 0; i < 2; i++) {
    p22_wr(P22_IMSC, k_im[i]);
    delay_cyc(32u);
    snprintf(w, sizeof(w), "IMSC=0x%x: SPI 98-102 pending (98+100 iff TXIM)", (unsigned)k_im[i]);
    e += p22_pend_expect(V6, w, k_im[i] ? (PEND_BIT(SPI_COMB) | PEND_BIT(SPI_TXI)) : 0u, 2000u);
    ris0 = p22_rd(P22_RIS); mis0 = p22_rd(P22_MIS); im0 = p22_rd(P22_IMSC); pend0 = p22_gic_pend();
    snprintf(w, sizeof(w), "IMSC=0x%x: SSPRIS idle value", (unsigned)k_im[i]);
    e += ck(V6, w, 0x8u, ris0 & 0xFu);
    for (r = 0; r < 2; r++) {
      for (j = 0; j < 2; j++) {
        p22_wr(k_ro[r], k_wv[j]);
        delay_cyc(16u);
        ris1 = p22_rd(P22_RIS); mis1 = p22_rd(P22_MIS); im1 = p22_rd(P22_IMSC); pend1 = p22_gic_pend();
        k = 0;
        snprintf(w, sizeof(w), "IMSC=0x%x %s<=0x%04x: SSPRIS unchanged", (unsigned)k_im[i], k_ro_nm[r], (unsigned)k_wv[j]);
        k += ck(V6, w, ris0, ris1);
        snprintf(w, sizeof(w), "IMSC=0x%x %s<=0x%04x: SSPMIS unchanged", (unsigned)k_im[i], k_ro_nm[r], (unsigned)k_wv[j]);
        k += ck(V6, w, mis0, mis1);
        snprintf(w, sizeof(w), "IMSC=0x%x %s<=0x%04x: SSPIMSC unchanged", (unsigned)k_im[i], k_ro_nm[r], (unsigned)k_wv[j]);
        k += ck(V6, w, im0, im1);
        snprintf(w, sizeof(w), "IMSC=0x%x %s<=0x%04x: SPI 98-102 unchanged", (unsigned)k_im[i], k_ro_nm[r], (unsigned)k_wv[j]);
        k += ck(V6, w, pend0, pend1);
        if (k) eok[r]++;
        e += k;
      }
    }
  }
  p22_wr(P22_IMSC, 0u);
  if (!eok[0] && !live) printf("PL022COV:RO:RIS_NO_EFFECT\n");
  if (!eok[1] && !live) printf("PL022COV:RO:MIS_NO_EFFECT\n");

  // (b) SSPSR and ID registers: record (A32(10)).
  for (j = 0; j < 2; j++) {
    p22_wr(P22_SR, k_wv[j]);
    v = p22_rd(P22_SR);
    e += ck(V6, "SSPSR read after RO write [31:16]", 0, v >> 16);
    if ((v & SR_MASK) != SR_IDLE) flag_sr = 1;
    printf("PL022REC:RO_WRITE:SR:wrote=0x%04x:read=0x%x\n", (unsigned)k_wv[j], (unsigned)v);
  }
  if (flag_sr) printf("[%s] FLAG: SSPSR changed by a write (expected 0x03)\n", V6);
  printf("PL022COV:RO:SR_WRITE_RECORDED\n");
  for (j = 0; j < 2; j++) {
    uint32_t diff = 0;
    for (k = 0; k < 8; k++) {
      p22_wr(k_id_off[k], k_wv[j]);
      v = p22_rd(k_id_off[k]);
      if (v != k_id_val[k]) diff |= 1u << k;
    }
    if (diff) flag_id = 1;
    printf("PL022REC:RO_WRITE:ID:wrote=0x%04x:changed_mask=0x%02x\n", (unsigned)k_wv[j], (unsigned)diff);
  }
  if (flag_id) printf("[%s] FLAG: an ID register changed after a write\n", V6);
  printf("PL022COV:RO:ID_WRITE_RECORDED\n");
  // (c) WO SSPICR read.
  v = p22_rd(P22_ICR);
  e += ck(V6, "SSPICR read [31:16] (tie)", 0, v >> 16);
  printf("PL022REC:ICR_READ:0x%x\n", (unsigned)v);
  printf("PL022COV:RO:ICR_READ_RECORDED\n");
  return e;
}

// ---- PL022-007 (a)(b)(c) --------------------------------------------------------------
static int illegal_settings(void)
{
  static const uint32_t k_cps_w[3] = { 0x01u, 0x05u, 0xFFu };
  static const uint32_t k_cps_r[3] = { 0x00u, 0x04u, 0xFEu };
  static const uint32_t k_cr0_w[4] = { 0x0000u, 0x0001u, 0x0002u, 0x0037u };
  static const char *k_cr0_bin[4] = { "DSS0_READBACK", "DSS1_READBACK", "DSS2_READBACK", "FRF3_READBACK" };
  int e = 0, ea = 0, k, i;
  uint32_t v, sr[9], rx[12];
  unsigned int nrx;
  char w[80];

  p22_disable_drain();
  // (a) odd CPSDVSR, hard
  for (k = 0; k < 3; k++) {
    p22_wr(P22_CPSR, k_cps_w[k]);
    v = p22_rd(P22_CPSR);
    snprintf(w, sizeof(w), "SSPCPSR write 0x%02x reads LSB 0", (unsigned)k_cps_w[k]);
    ea += ck(V7, w, k_cps_r[k], v & 0xFFu);
  }
  e += ea;
  if (!ea) printf("PL022COV:ILLEGAL:ODD_CPSDVSR_LSB0\n");
  p22_wr(P22_CPSR, 0x02u);

  // (b) reserved DSS / FRF, SSE=0 only, readback recorded, BSY=0 asserted
  for (k = 0; k < 4; k++) {
    p22_wr(P22_CR0, k_cr0_w[k]);
    delay_cyc(100u);
    v = p22_rd(P22_CR0);
    snprintf(w, sizeof(w), "SSPCR0<=0x%04x (reserved code, SSE=0): SSPSR.BSY", (unsigned)k_cr0_w[k]);
    i = ck(V7, w, 0, p22_rd(P22_SR) & SR_BSY);
    i += ck(V7, "SSPCR0 read [31:16]", 0, v >> 16);
    e += i;
    printf("PL022REC:CR0_RESERVED:wrote=0x%04x:read=0x%04x\n", (unsigned)k_cr0_w[k], (unsigned)v);
    if (!i) printf("PL022COV:ILLEGAL:%s\n", k_cr0_bin[k]);
  }
  p22_wr(P22_CR0, P22_CR0V(0, 0, 0, FRF_MOTO, 8));
  e += ck(V7, "legal SSPCR0 restored", 0x0007u, p22_rd(P22_CR0) & 0xFFFFu);

  // (c) 9 SSPDR writes with SSE=0 (legal DSS=8, CPSDVSR=2 programmed first)
  e += ck(V7, "quiet SSPSR before the 9 writes", SR_IDLE, p22_quiet_sr());
  for (k = 0; k < 9; k++) {
    p22_wr(P22_DR, 0x11u * (uint32_t)(k + 1));
    sr[k] = p22_rd(P22_SR) & SR_MASK;
  }
  i = 0;
  for (k = 0; k < 7; k++) {
    snprintf(w, sizeof(w), "SSPSR.TNF after SSPDR write %d (FIFO not full)", k + 1);
    i += ck(V7, w, SR_TNF, sr[k] & SR_TNF);
  }
  i += ck(V7, "SSPSR.TNF after the 8th write (TX FIFO full, 8 deep)", 0, sr[7] & SR_TNF);
  i += ck(V7, "SSPSR.TNF after the 9th write (still full)", 0, sr[8] & SR_TNF);
  e += i;
  printf("PL022REC:TNF0_SR:%x:%x:%x:%x:%x:%x:%x:%x:%x\n", (unsigned)sr[0], (unsigned)sr[1],
         (unsigned)sr[2], (unsigned)sr[3], (unsigned)sr[4], (unsigned)sr[5], (unsigned)sr[6],
         (unsigned)sr[7], (unsigned)sr[8]);
  p22_wr(P22_CR1, CR1_LBM);                  // LBM while SSE=0
  p22_wr(P22_CR1, CR1_LBM | CR1_SSE);
  (void)wait_reg(P22_BASE + P22_SR, SR_TFE | SR_BSY, SR_TFE, 20000u);
  delay_cyc(200u);
  nrx = 0;
  while (nrx < 12u && (p22_rd(P22_SR) & SR_RNE)) rx[nrx++] = p22_rd(P22_DR) & 0xFFFFu;
  p22_wr(P22_CR1, CR1_LBM);
  p22_wr(P22_CR1, 0u);
  printf("PL022REC:TNF0_RX:n=%u:%x:%x:%x:%x:%x:%x:%x:%x:%x\n", nrx,
         (unsigned)(nrx > 0 ? rx[0] : 0), (unsigned)(nrx > 1 ? rx[1] : 0), (unsigned)(nrx > 2 ? rx[2] : 0),
         (unsigned)(nrx > 3 ? rx[3] : 0), (unsigned)(nrx > 4 ? rx[4] : 0), (unsigned)(nrx > 5 ? rx[5] : 0),
         (unsigned)(nrx > 6 ? rx[6] : 0), (unsigned)(nrx > 7 ? rx[7] : 0), (unsigned)(nrx > 8 ? rx[8] : 0));
  v = p22_quiet_sr();
  e += ck(V7, "SSPSR quiet after draining the 9-write case", SR_IDLE, v);
  if (!i) printf("PL022COV:ILLEGAL:TNF0_NINTH_WRITE_RECORDED\n");
  return e;
}

// ---- PL022-008 -----------------------------------------------------------------
static int rx_overrun(void)
{
  uint32_t tx[9], exp[9], v, ris, mis, sr;
  int e = 0, k, ok, live, k9;
  unsigned int i;
  char w[80];

  printf("[%s] RX overrun over the pads: mode 0, DSS=16, T_SCLK=%u PCLK, RORIM=1\n", V8, (unsigned)ROR_T);
  p22_disable_drain();
  e += ck(V8, "quiet SSPSR before the run", SR_IDLE, p22_quiet_sr());
  for (i = 0; i < 9u; i++) tx[i] = 0x1000u * (i + 1u) + 0x0A5u * (i + 1u);
  p22_wr(P22_CR0, P22_CR0V(ROR_SCR, 0, 0, FRF_MOTO, 16));
  p22_wr(P22_CPSR, ROR_CPS);
  p22_chain_reset();
  for (i = 0; i < 9u; i++) exp[i] = p22_chain_next(tx[i], 16u);   // R1..R9
  p22_wr(P22_ICR, INT_ROR | INT_RT);
  // GIC live probe in this setup (SSE=0, TX FIFO empty -> TXRIS=1).
  p22_wr(P22_IMSC, INT_TX);
  live = p22_pend_expect(V8, "GIC live: IMSC=TXIM at idle: SPI 98+100 pending",
                         PEND_BIT(SPI_COMB) | PEND_BIT(SPI_TXI), 2000u);
  p22_wr(P22_IMSC, INT_ROR);
  live += p22_pend_expect(V8, "IMSC=RORIM, idle: SPI 98-102 not pending", 0u, 2000u);
  e += live;
  for (i = 0; i < 8u; i++) p22_wr(P22_DR, tx[i]);
  p22_wr(P22_CR1, CR1_SSE);
  ok = wait_reg(P22_BASE + P22_SR, SR_TFE | SR_BSY, SR_TFE, 8u * 24u * ROR_T + 40000u);
  e += ck(V8, "8 primed frames sent (TFE=1 BSY=0)", 1, (unsigned)ok);
  ok = wait_reg(P22_BASE + P22_SR, SR_RFF, SR_RFF, 4000u);
  sr = p22_rd(P22_SR) & SR_MASK;
  ris = p22_rd(P22_RIS) & 0xFu;
  k  = ck(V8, "after 8 frames: SSPSR.RFF=1", SR_RFF, sr & SR_RFF);
  k += ck(V8, "after 8 frames: SSPRIS.RORRIS=0 (RFF alone does not set ROR)", 0, ris & INT_ROR);
  k += ck(V8, "after 8 frames: SPI 98-102 not pending", 0, p22_gic_pend());
  e += k;
  if (!k && !live) printf("PL022COV:ROR:RFF_NO_ROR_AT_8\n");

  p22_wr(P22_DR, tx[8]);                     // the 9th frame
  ok = wait_reg(P22_BASE + P22_SR, SR_TFE | SR_BSY, SR_TFE, 24u * ROR_T + 20000u);
  e += ck(V8, "9th frame sent (TFE=1 BSY=0)", 1, (unsigned)ok);
  delay_cyc(32u);
  ris = p22_rd(P22_RIS) & 0xFu;
  mis = p22_rd(P22_MIS) & 0xFu;
  k  = ck(V8, "after 9 frames: SSPRIS.RORRIS=1", INT_ROR, ris & INT_ROR);
  k += ck(V8, "after 9 frames: SSPMIS = RORMIS only", INT_ROR, mis);
  k += p22_pend_expect(V8, "after 9 frames: SPI 101+98 pending, 99/100/102 not",
                       PEND_BIT(SPI_COMB) | PEND_BIT(SPI_ROR), 2000u);
  e += k;
  k9 = k;
  if (!k) printf("PL022COV:ROR:ROR_AT_9\n");

  k = 0;
  sr = p22_rd(P22_SR) & SR_MASK;
  k += ck(V8, "RX FIFO still full before the reads (FIFO kept)", SR_RFF, sr & SR_RFF);
  for (i = 0; i < 8u; i++) {
    if (!(p22_rd(P22_SR) & SR_RNE)) {
      snprintf(w, sizeof(w), "RX word R%u present (RNE=1)", i + 1u);
      k += ck(V8, w, 1, 0);
      break;
    }
    v = p22_rd(P22_DR);
    snprintf(w, sizeof(w), "RX word %u == responder R%u (R9 lost)", i, i + 1u);
    k += ck(V8, w, exp[i], v & 0xFFFFu);
  }
  k += ck(V8, "after 8 reads: SSPSR.RNE=0 (the 9th frame was lost)", 0, p22_rd(P22_SR) & SR_RNE);
  e += k;
  if (!k) printf("PL022COV:ROR:FIFO_KEPT_R1_R8\n");

  p22_wr(P22_CR1, 0u);
  delay_cyc(16u);
  p22_wr(P22_ICR, INT_ROR);
  delay_cyc(16u);
  ris = p22_rd(P22_RIS) & 0xFu;
  mis = p22_rd(P22_MIS) & 0xFu;
  k  = ck(V8, "RORIC: SSPRIS.RORRIS=0", 0, ris & INT_ROR);
  k += ck(V8, "RORIC: SSPMIS=0", 0, mis);
  k += p22_pend_expect(V8, "RORIC: SPI 98-102 not pending", 0u, 2000u);
  e += k;
  if (!k && !k9) printf("PL022COV:ROR:RORIC_CLEARS\n");
  p22_wr(P22_IMSC, 0u);
  return e;
}

// ---- PL022-005 -----------------------------------------------------------------
#define N_SNAP 16
static const unsigned long k_snap[N_SNAP] = {
  P22_CR0, P22_CR1, P22_CPSR, P22_IMSC, P22_DMACR, P22_SR, P22_RIS, P22_MIS,
  0xFE0, 0xFE4, 0xFE8, 0xFEC, 0xFF0, 0xFF4, 0xFF8, 0xFFC };
static void snap(uint32_t *s) { int k; for (k = 0; k < N_SNAP; k++) s[k] = p22_rd(k_snap[k]); }
static uint32_t snap_diff(const uint32_t *a, const uint32_t *b)
{ uint32_t d = 0; int k; for (k = 0; k < N_SNAP; k++) if (a[k] != b[k]) d |= 1u << k; return d; }

static void program_nonreset(void)
{
  p22_wr(P22_CR1, CR1_LBM);                          // SSE=0
  p22_wr(P22_CR0, P22_CR0V(0x3A, 0, 1, FRF_MOTO, 8)); // 0x3A47
  p22_wr(P22_CPSR, 0x24u);
  p22_wr(P22_IMSC, 0x6u);
  p22_wr(P22_DMACR, 0x2u);
}

static int reserved_reads(void)
{
  static const unsigned long k_rs[8] = { 0x028, 0x050, 0x07C, 0x090, 0x800, 0xFCC, 0xFD0, 0xFDC };
  static const int k_rng[8] = { 0, 0, 0, 1, 1, 1, 2, 2 };
  static const char *k_bin[3] = { "R028_07C", "R090_FCC", "RFD0_FDC" };
  uint32_t s1[N_SNAP], s2[N_SNAP], v, d;
  int e = 0, k, a0, ab, bad[3] = { 0, 0, 0 };
  char w[80];

  p22_disable_drain();
  program_nonreset();
  snap(s1);
  e += ck(V5, "setup SSPCR0 readback", 0x3A47u, s1[0] & 0xFFFFu);
  e += ck(V5, "setup SSPCR1 readback", CR1_LBM, s1[1] & 0xFu);
  e += ck(V5, "setup SSPCPSR readback", 0x24u, s1[2] & 0xFFu);
  e += ck(V5, "setup SSPIMSC readback", 0x6u, s1[3] & 0xFu);
  e += ck(V5, "setup SSPDMACR readback", 0x2u, s1[4] & 0x3u);
  for (k = 0; k < 8; k++) {
    a0 = g_abort_count;
    v = p22_rd(k_rs[k]);
    ab = g_abort_count - a0;
    snprintf(w, sizeof(w), "reserved read 0x%03x completes without CPU abort", (unsigned)k_rs[k]);
    bad[k_rng[k]] += ck(V5, w, 0, (unsigned)ab);
    snprintf(w, sizeof(w), "reserved read 0x%03x data [31:16] (tie)", (unsigned)k_rs[k]);
    bad[k_rng[k]] += ck(V5, w, 0, v >> 16);
    printf("PL022REC:RSVD_RDATA:0x%03x:0x%08x\n", (unsigned)k_rs[k], (unsigned)v);
  }
  snap(s2);
  d = snap_diff(s1, s2);
  e += ck(V5, "register snapshot unchanged after the reserved reads (mask)", 0, d);
  for (k = 0; k < 3; k++) {
    e += bad[k];
    if (!bad[k] && !d) printf("ILLCOV:PL022_RESERVED:%s:READ\n", k_bin[k]);
  }
  return e;
}

static int rne0_read(void)
{
  int e = 0, a0, ab;
  uint32_t v, sr;
  p22_disable_drain();
  p22_wr(P22_CR0, P22_CR0V(0, 0, 0, FRF_MOTO, 8));
  p22_wr(P22_CPSR, 0x02u);
  sr = p22_quiet_sr();
  e += ck(V7, "SSPSR.RNE=0 before the empty SSPDR read", 0, sr & SR_RNE);
  a0 = g_abort_count;
  v = p22_rd(P22_DR);
  ab = g_abort_count - a0;
  e += ck(V7, "SSPDR read with RNE=0 completes without CPU abort", 0, (unsigned)ab);
  e += ck(V7, "SSPDR read with RNE=0 [31:16] (tie)", 0, v >> 16);
  sr = p22_quiet_sr();
  printf("PL022REC:RNE0_READ:data=0x%x:sr_after=0x%x\n", (unsigned)v, (unsigned)sr);
  if (!e) printf("PL022COV:ILLEGAL:RNE0_READ_COMPLETES\n");
  return e;
}

static int reserved_writes(void)
{
  static const unsigned long k_ws[3] = { 0x028, 0x090, 0xFD0 };
  static const char *k_bin[3] = { "W028", "W090", "WFD0" };
  uint32_t s1[N_SNAP], s2[N_SNAP];
  int e = 0, k, a0, ab;
  char w[80];

  p22_disable_drain();
  program_nonreset();
  snap(s1);
  for (k = 0; k < 3; k++) {
    a0 = g_abort_count;
    p22_wr(k_ws[k], 0xA5A5A5A5u);
    ab = g_abort_count - a0;
    snprintf(w, sizeof(w), "reserved write 0x%03x completes without CPU abort", (unsigned)k_ws[k]);
    if (ck(V5, w, 0, (unsigned)ab) == 0) printf("ILLCOV:PL022_RESERVED:%s:WRITE\n", k_bin[k]);
    else e++;
  }
  snap(s2);
  printf("PL022REC:RSVD_WRITE_SNAPSHOT_CHANGED:0x%04x\n", (unsigned)snap_diff(s1, s2));
  // Effect unpredictable: reprogram the reset values, readback recorded.
  p22_wr(P22_CR1, 0u);
  p22_wr(P22_CR0, 0u); p22_wr(P22_CPSR, 0u); p22_wr(P22_IMSC, 0u); p22_wr(P22_DMACR, 0u);
  printf("PL022REC:RSVD_WRITE_AFTER_RESTORE:%x:%x:%x:%x:%x:%x\n", (unsigned)p22_rd(P22_CR0),
         (unsigned)p22_rd(P22_CR1), (unsigned)p22_rd(P22_CPSR), (unsigned)p22_rd(P22_IMSC),
         (unsigned)p22_rd(P22_DMACR), (unsigned)p22_quiet_sr());
  return e;
}

int main(void)
{
  int errors = 0, e;
  uint64_t daif0;

  UartStdOutInit();
  printf("MegaSoC PL022 error-path test (tc_pl022_error)\n");
  printf("vplan: %s %s %s %s\n", V5, V6, V7, V8);
  tmr_start();
  g_p22_seed = PL022_SEED & 0xFFFFu;
  daif0 = read_daif();
  disable_irq();            // PSTATE.I masked for the whole GIC-polling test
  p22_gic_level_cfg();
  errors += ck(V8, "GPIO1 ALTFUNC[7:4] selects the PL022 on P1[7:4]", 0xF, p22_altfunc_7_4());
  p22_disable_drain();
  printf("PL022RESP:ON:%X\n", (unsigned)g_p22_seed);         // SSE=0 here
  printf("[%s] responder on, seed 0x%x\n", V8, (unsigned)g_p22_seed);

  e = ro_writes();          errors += e; printf("[%s] RO-write part: %d errors\n", V6, e);
  e = illegal_settings();   errors += e; printf("[%s] illegal-settings part: %d errors\n", V7, e);
  e = rx_overrun();         errors += e; printf("[%s] overrun part: %d errors\n", V8, e);
  e = reserved_reads();     errors += e; printf("[%s] reserved-read part: %d errors\n", V5, e);
  e = rne0_read();          errors += e;
  if (PL022_RSVD_WRITES) { e = reserved_writes(); errors += e; }
  errors += ck(V5, "no CPU abort in total", 0, (unsigned)g_abort_count);

  p22_disable_drain();
  p22_wr(P22_CR0, 0u); p22_wr(P22_CPSR, 0u); p22_wr(P22_IMSC, 0u); p22_wr(P22_DMACR, 0u);
  p22_gic_level_restore();
  if (((daif0 >> 7) & 1u) == 0u) enable_irq();
  errors += ck(V8, "DAIF restored", daif0, read_daif());
  printf("PL022RESP:OFF\n");
  tmr_restore();
  printf("Total number of pl022_error errors: %d\n", errors);
  if (errors == 0) { printf("TEST PASSED\n"); TEST_PASS(); }
  else             { printf("TEST FAILED\n"); TEST_FAIL(); }
  while (1) { }
  return 0;
}
