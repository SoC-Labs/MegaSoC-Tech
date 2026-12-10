//==============================================================================
// pl022_pad_ti_mw_tests.c -- MegaSoC PL022 SSP pad path, TI synchronous serial
//                            and National Microwire frame formats
//                            (tc_pl022_pad_ti_mw)
//
// Written 2026-11-22 (PL022 8-path close-out) by test-agent from
// verif/spec/megasoc_spec.md 5.5.3 (common, TI synchronous serial, National
// Microwire), 5.5.7 (nSSPOE fact), 5.5.8 pad row, 11 A32(3),(4), the contract
// pl022_programmers_model.pad_timing.ti_ssi / .microwire and BENCH.md "PL022
// SPI responder and pad checker". No RTL read.
//
// vplan: MEGASOC-PL022-010 (TI SSI, FRF=01), MEGASOC-PL022-011 (Microwire, FRF=10)
//
// Transfers use p22_xfer (pl022_common.h): SSE=0, SSPCR0/SSPCPSR written and
// read back, TX words primed, SSE=1 (LBM=0, MS=0), wait TFE=1 BSY=0, RX words
// read after SSPSR shows RNE=1, SSE=0. CPSDVSR=PAD_CPS (2), SCR=PAD_SCR (7):
// T_SCLK = 16 PCLK.
// TI (PL022-010): DSS 4/8/16 x {1 word, 4 back-to-back} x SSPCR0 {SPO,SPH}
//   written {0,0} and {1,1} (ignored for TI, Table 3-2). RX word i == the
//   responder word (seed & mask first, then ~TX(i-1) & mask), so words 1..n-1
//   also prove the MOSI words in order. Frame sync width/alignment, LSB-period
//   chaining, launch/capture edges are bench checks (a_pl022_ti_fss_*,
//   a_pl022_b2b_continuous, a_pl022_mosi_matches_tx); MOSI outside the frame
//   is only recorded (A32(3)).
// Microwire (PL022-011): first DSS=8 (control word = TX[7:0], A32(4)), then
//   DSS=4 and DSS=16; each 1 word and 3 back-to-back (primed). RX word i ==
//   {8'h00, ~ctrl_i} & mask (responder, same frame). For DSS!=8 the TX words
//   have TX[15:8] == TX[7:0], so the response expectation does not depend on
//   which TX byte carries the control word; the control-bit mapping is the
//   bench record key=mw_ctrl_bits (A32(4)). Frame length 8+1+DSS+1, the
//   turnaround bit, SSn end and back-to-back SSn hold are bench checks.
// Common: elapsed SSE=1 -> idle >= n*frame_bits*T_SCLK, [31:16]=0 on reads.
//
// Markers (after the software checks of that case passed):
//   PL022COV:PAD:TI:NA:DSS<n>:<SINGLE|B2B>, PL022COV:PAD_TI:SPO0_SPH0 /
//   SPO1_SPH1, PL022COV:PAD_CHAR:TI_MOSI_IDLE_RECORDED,
//   PL022COV:PAD:MW:NA:DSS<n>:<SINGLE|B2B>, PL022COV:PAD_CHAR:MW_CTRL_BITS_RECORDED.
// Knobs: PL022_SEED (hex, default A5C3), PAD_CPS, PAD_SCR, TEST_VERBOSITY=1.
// Expected sim length: boot ~6.5 ms + ~30 lines (~5 ms) + traffic (<0.2 ms),
//   about 12 ms.
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "sys_memory_map.h"
#include "pl022_common.h"

#define V10 "MEGASOC-PL022-010"
#define V11 "MEGASOC-PL022-011"

#ifndef PL022_SEED
#define PL022_SEED 0xA5C3u
#endif
#ifndef PAD_CPS
#define PAD_CPS 2u
#endif
#ifndef PAD_SCR
#define PAD_SCR 7u
#endif

static const uint32_t k_ti_pat[4] = { 0x96C3u, 0x3A5Fu, 0xF00Du, 0x6B21u };
// Microwire control words: [15:8] == [7:0] (see header).
static const uint32_t k_mw_pat[4] = { 0x5A5Au, 0xC3C3u, 0x1E1Eu, 0x8787u };

// frf: FRF_TI or FRF_MW. Returns error count.
static int fmt_xfer(const char *vid, const char *tag, uint32_t frf, uint32_t spo_sph,
                    unsigned int bits, unsigned int n, uint32_t salt)
{
  uint32_t tx[8], exp[8], f, m = P22_MASK(bits), T, fbits;
  uint32_t cr0 = P22_CR0V(PAD_SCR, spo_sph, spo_sph, frf, bits);
  unsigned int i;
  int e = 0;
  char w[80];
  p22_xfer_t x;

  for (i = 0; i < n; i++)
    tx[i] = (frf == FRF_MW) ? k_mw_pat[(i + salt) & 3u] : (k_ti_pat[(i + salt) & 3u] ^ (salt * 0x1111u)) & 0xFFFFu;
  p22_chain_reset();                      // the SSPCR0 write in p22_xfer resets the responder
  for (i = 0; i < n; i++)
    exp[i] = (frf == FRF_MW) ? p22_mw_resp(tx[i] & 0xFFu, bits) : p22_chain_next(tx[i], bits);
  x.cr0 = cr0; x.cpsr = PAD_CPS; x.lbm = 0u; x.n = n; x.tx = tx;
  f = p22_xfer(&x);
  T = P22_T(PAD_CPS & 0xFEu, PAD_SCR);
  fbits = (frf == FRF_MW) ? (8u + 1u + bits) : bits;
  snprintf(w, sizeof(w), "%s: xfer status (1 idle 2 rx 4 rne 8 cr0/cpsr rb)", tag);
  e += ck(vid, w, 0, f);
  snprintf(w, sizeof(w), "%s: RX word count", tag);
  e += ck(vid, w, n, x.nrx);
  for (i = 0; i < x.nrx; i++) {
    snprintf(w, sizeof(w), "%s: RX word %u == responder word", tag, i);
    e += ck(vid, w, exp[i], x.rx[i] & m);
    snprintf(w, sizeof(w), "%s: RX word %u [31:16]", tag, i);
    e += ck(vid, w, 0, x.rx[i] >> 16);
    if (x.rx[i] & 0xFFFFu & ~m) printf("PL022REC:RX_UPPER_BITS:%s:%u:0x%x\n", tag, i, (unsigned)x.rx[i]);
  }
  snprintf(w, sizeof(w), "%s: elapsed >= n*frame*T_SCLK (%u PCLK)", tag, (unsigned)(n * fbits * T));
  e += ck(vid, w, 1, x.elapsed >= n * fbits * T);
  return e;
}

int main(void)
{
  int errors = 0, e, d, b, s, ti_any = 0, mw_rec = 0;
  int ti_sp_ok[2] = { 0, 0 };
  static const unsigned int k_dss[3] = { 4u, 8u, 16u };
  static const unsigned int k_mw_dss[3] = { 8u, 4u, 16u };   // DSS=8 first (A32(4))
  char tag[48];

  UartStdOutInit();
  printf("MegaSoC PL022 TI + Microwire pad test (tc_pl022_pad_ti_mw)\n");
  printf("vplan: %s %s\n", V10, V11);
  tmr_start();
  g_p22_seed = PL022_SEED & 0xFFFFu;

  errors += ck(V10, "GPIO1 ALTFUNC[7:4] selects the PL022 on P1[7:4]", 0xF, p22_altfunc_7_4());
  if (errors) {
    printf("TEST FAILED\n"); TEST_FAIL();
    while (1) { }
  }
  p22_disable_drain();
  errors += ck(V10, "SSPSR quiet before the run", SR_IDLE, p22_quiet_sr());
  printf("PL022RESP:ON:%X\n", (unsigned)g_p22_seed);         // SSE=0 here
  printf("[%s] responder on, seed 0x%x, T_SCLK=%u PCLK\n", V10, (unsigned)g_p22_seed,
         (unsigned)P22_T(PAD_CPS, PAD_SCR));

  // ---- PL022-010: TI ------------------------------------------------------------
  for (s = 0; s < 2; s++) {
    for (d = 0; d < 3; d++) {
      for (b = 0; b < 2; b++) {
        snprintf(tag, sizeof(tag), "TI spo=sph=%d dss%u %s", s, k_dss[d], b ? "b2b" : "single");
        e = fmt_xfer(V10, tag, FRF_TI, (uint32_t)s, k_dss[d], b ? 4u : 1u, (uint32_t)(s * 6 + d * 2 + b));
        errors += e;
        if (e == 0) {
          ti_any = 1;
          ti_sp_ok[s] = 1;
          if (s == 0) printf("PL022COV:PAD:TI:NA:DSS%u:%s\n", k_dss[d], b ? "B2B" : "SINGLE");
        }
      }
    }
  }
  if (ti_sp_ok[0]) printf("PL022COV:PAD_TI:SPO0_SPH0\n");
  if (ti_sp_ok[1]) printf("PL022COV:PAD_TI:SPO1_SPH1\n");
  if (ti_any) printf("PL022COV:PAD_CHAR:TI_MOSI_IDLE_RECORDED\n");

  // ---- PL022-011: Microwire ------------------------------------------------------
  errors += ck(V11, "quiet SSPSR before Microwire", SR_IDLE, p22_quiet_sr());
  for (d = 0; d < 3; d++) {
    for (b = 0; b < 2; b++) {
      snprintf(tag, sizeof(tag), "MW dss%u %s", k_mw_dss[d], b ? "b2b" : "single");
      e = fmt_xfer(V11, tag, FRF_MW, 0u, k_mw_dss[d], b ? 3u : 1u, (uint32_t)(d * 2 + b));
      errors += e;
      if (e == 0) {
        printf("PL022COV:PAD:MW:NA:DSS%u:%s\n", k_mw_dss[d], b ? "B2B" : "SINGLE");
        if (k_mw_dss[d] != 8u) mw_rec = 1;
      }
    }
  }
  if (mw_rec) printf("PL022COV:PAD_CHAR:MW_CTRL_BITS_RECORDED\n");

  p22_disable_drain();
  p22_wr(P22_CR0, 0u);
  p22_wr(P22_CPSR, 0u);
  errors += ck(V11, "SSPSR quiet at the end", SR_IDLE, p22_quiet_sr());
  printf("PL022RESP:OFF\n");
  tmr_restore();
  printf("Total number of pl022_pad_ti_mw errors: %d\n", errors);
  if (errors == 0) { printf("TEST PASSED\n"); TEST_PASS(); }
  else             { printf("TEST FAILED\n"); TEST_FAIL(); }
  while (1) { }
  return 0;
}
