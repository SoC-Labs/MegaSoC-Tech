//==============================================================================
// pl022_pad_moto_tests.c -- MegaSoC PL022 SSP pad path, Motorola SPI modes 0-3
//                           x DSS 4/8/16 x single/back-to-back, plus the SCLK
//                           divider settings (tc_pl022_pad_moto)
//
// Written 2026-11-22 (PL022 8-path close-out) by test-agent from
// verif/spec/megasoc_spec.md 5.5.3 (common, Motorola table, SPH=0/SPH=1 start,
// end, back-to-back, SSE=0 pad state, loopback, bench notes), 5.5.6 odd
// CPSDVSR row, 5.5.7 (SSPCLK = PCLK, pad facts), 5.5.8 pad / data_integrity /
// clock_power rows, 11 A32(2),(6),(7), the contract pl022_programmers_model
// and BENCH.md "PL022 SPI responder and pad checker". No RTL read.
//
// vplan: MEGASOC-CONN-008 (Motorola pad path), MEGASOC-PL022-003 (SCLK period)
//
// Bench: responder on P1[7] (PL022RESP:ON:<seed>, printed with SSE=0 and
//   followed by another line before the first SSE=1), pad checker on P1[7:4].
//   Responder rule (Motorola): RX word k = ~TX word k-1 & mask, first word
//   after a chain reset = seed & mask; every SSPCR0 write resets the chain,
//   and every transfer here starts with an SSPCR0 write.
// Each transfer (p22_xfer in pl022_common.h): SSE=0, SSPCR0/SSPCPSR written
//   and read back, 1 or 4 TX words primed (spec 5.5.3: prime with SSE=0 for
//   deterministic single/back-to-back frames), SSE=1 (LBM=0, MS=0), wait for
//   TFE=1 BSY=0, read every RX word after an SSPSR read with RNE=1, SSE=0.
// Software checks per transfer ([vplan id] in every message):
//   - completion, SSPCR0/SSPCPSR readback, exactly n RX words then RNE=0;
//   - RX word i (masked to DSS+1 bits) == responder model word i (checked
//     against the responder table, never against MOSI); because the model is
//     ~MOSI(i-1), a match of words 1..n-1 also proves the MOSI words the
//     responder saw were the TX words in order; [31:16]=0;
//   - elapsed time SSE=1 -> idle >= n*(DSS+1)*T_SCLK (lower bound only; the
//     exact SCLK period, duty, SSn and edge timing are the bench checks
//     a_pl022_sclk_period/_duty/_first_edge_timing/_ssn_end_timing/...).
// CONN-008: modes 0..3 ({SPO,SPH}), DSS 4/8/16, 1 word and 4 words, at
//   CPSDVSR=PAD_CPS (2), SCR=PAD_SCR (7): T_SCLK = 16 PCLK.
//   Then: LBM=1 4-word loopback (rx == tx; pad activity is the bench record
//   A32(7)), and SPO 1->0 written with SSE=0 (idle record A32(6)).
// PL022-003: Motorola mode 0, DSS=8, 2 words at (CPSDVSR,SCR) = (2,0) (2,3)
//   (4,1) (254,0) (2,255) [+ (254,255) with PL022_CLK_P2=1]; then CPSDVSR=5
//   written: SSPCPSR reads 4 (hard), 2 words sent, the measured period is the
//   bench's MEGASOC_PL022_CLK record (FLAG, not FAIL).
//
// Markers (each after the software checks of that case passed):
//   PL022COV:PAD:MOTO:MODE<m>:DSS<n>:<SINGLE|B2B> (24),
//   PL022COV:PAD_SSN:SPH0_PULSE_BETWEEN_WORDS / SPH1_LOW_BETWEEN_WORDS,
//   PL022COV:PAD_CHAR:SSN_PULSE_WIDTH_RECORDED / SSE0_IDLE_RECORDED /
//     LBM1_PAD_ACTIVITY_RECORDED,
//   PL022COV:CLK:<CPSx_SCRy>, PL022COV:CLK:ODD_CPS5_READS4,
//   PL022COV:CLK_DUTY:SYMMETRIC, PL022REC:RX_UPPER_BITS (if any).
// Knobs (make ... VAR=x): PL022_SEED (hex, default A5C3), PAD_CPS, PAD_SCR,
//   PL022_CLK_P2=1 (adds 65024-PCLK SCLK corner, +~13 ms), TEST_VERBOSITY=1.
// Expected sim length: boot ~6.5 ms + ~45 lines (~7 ms) + traffic (~0.4 ms;
//   +13 ms with PL022_CLK_P2=1), about 15 ms.
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "sys_memory_map.h"
#include "pl022_common.h"

#define V8 "MEGASOC-CONN-008"
#define V3 "MEGASOC-PL022-003"

#ifndef PL022_SEED
#define PL022_SEED 0xA5C3u
#endif
#ifndef PAD_CPS
#define PAD_CPS 2u
#endif
#ifndef PAD_SCR
#define PAD_SCR 7u
#endif

static const uint32_t k_pat[4] = { 0xC3A5u, 0x5A96u, 0x0FF1u, 0xE718u };

// Run one Motorola transfer and check it. Returns the error count.
static int moto_xfer(const char *vid, const char *tag, uint32_t cr0, uint32_t cpsr,
                     unsigned int n, uint32_t lbm, uint32_t salt)
{
  uint32_t tx[8], exp[8], f, bits = (cr0 & 0xFu) + 1u, m = P22_MASK(bits), T, upper = 0;
  unsigned int i;
  int e = 0;
  char w[80];
  p22_xfer_t x;

  for (i = 0; i < n; i++) tx[i] = (k_pat[(i + salt) & 3u] ^ (salt * 0x0101u)) & 0xFFFFu;
  p22_chain_reset();                      // the SSPCR0 write in p22_xfer resets the responder
  for (i = 0; i < n; i++) exp[i] = lbm ? (tx[i] & m) : p22_chain_next(tx[i], bits);
  x.cr0 = cr0; x.cpsr = cpsr; x.lbm = lbm; x.n = n; x.tx = tx;
  f = p22_xfer(&x);
  T = (cpsr & 0xFEu) * (1u + ((cr0 >> 8) & 0xFFu));
  snprintf(w, sizeof(w), "%s: xfer status (1 idle 2 rx 4 rne 8 cr0/cpsr rb)", tag);
  e += ck(vid, w, 0, f);
  snprintf(w, sizeof(w), "%s: RX word count", tag);
  e += ck(vid, w, n, x.nrx);
  for (i = 0; i < x.nrx; i++) {
    snprintf(w, sizeof(w), "%s: RX word %u == %s", tag, i, lbm ? "TX word (loopback)" : "responder word");
    e += ck(vid, w, exp[i], x.rx[i] & m);
    snprintf(w, sizeof(w), "%s: RX word %u [31:16]", tag, i);
    e += ck(vid, w, 0, x.rx[i] >> 16);
    upper |= x.rx[i] & 0xFFFFu & ~m;
  }
  if (upper) printf("PL022REC:RX_UPPER_BITS:%s:0x%x\n", tag, (unsigned)upper);
  snprintf(w, sizeof(w), "%s: elapsed >= n*(DSS+1)*T_SCLK (%u PCLK)", tag, (unsigned)(n * bits * T));
  e += ck(vid, w, 1, x.elapsed >= n * bits * T);
  return e;
}

int main(void)
{
  int errors = 0, e, mode, d, b, i;
  static const unsigned int k_dss[3] = { 4u, 8u, 16u };
  static const unsigned int k_n[2] = { 1u, 4u };
  int b2b_sph_ok[2] = { 0, 0 }, any_ok = 0, clk_ok = 0;
  char tag[48];
  uint32_t cr0, sr, rb;

  UartStdOutInit();
  printf("MegaSoC PL022 Motorola pad + SCLK divider test (tc_pl022_pad_moto)\n");
  printf("vplan: %s %s\n", V8, V3);
  tmr_start();
  g_p22_seed = PL022_SEED & 0xFFFFu;

  errors += ck(V8, "GPIO1 ALTFUNC[7:4] selects the PL022 on P1[7:4]", 0xF, p22_altfunc_7_4());
  if (errors) {
    printf("TEST FAILED\n"); TEST_FAIL();
    while (1) { }
  }
  p22_disable_drain();
  errors += ck(V8, "SSPSR quiet before the run", SR_IDLE, p22_quiet_sr());
  printf("PL022RESP:ON:%X\n", (unsigned)g_p22_seed);         // SSE=0 here
  printf("[%s] responder on, seed 0x%x, T_SCLK=%u PCLK\n", V8, (unsigned)g_p22_seed,
         (unsigned)P22_T(PAD_CPS, PAD_SCR));

  // ---- CONN-008: 4 modes x 3 DSS x {single, 4 back-to-back} ----------------
  for (mode = 0; mode < 4; mode++) {
    for (d = 0; d < 3; d++) {
      for (b = 0; b < 2; b++) {
        // mode = {SPO, SPH}: 0 (0,0) 1 (0,1) 2 (1,0) 3 (1,1)
        cr0 = P22_CR0V(PAD_SCR, mode & 1, (mode >> 1) & 1, FRF_MOTO, k_dss[d]);
        snprintf(tag, sizeof(tag), "mode%d dss%u %s", mode, k_dss[d], b ? "b2b" : "single");
        e = moto_xfer(V8, tag, cr0, PAD_CPS, k_n[b], 0u, (uint32_t)(mode * 6 + d * 2 + b));
        errors += e;
        if (e == 0) {
          any_ok = 1;
          if (b) b2b_sph_ok[mode & 1] = 1;
          printf("PL022COV:PAD:MOTO:MODE%d:DSS%u:%s\n", mode, k_dss[d], b ? "B2B" : "SINGLE");
        }
      }
    }
  }
  if (b2b_sph_ok[0]) {
    printf("PL022COV:PAD_SSN:SPH0_PULSE_BETWEEN_WORDS\n");
    printf("PL022COV:PAD_CHAR:SSN_PULSE_WIDTH_RECORDED\n");
  }
  if (b2b_sph_ok[1]) printf("PL022COV:PAD_SSN:SPH1_LOW_BETWEEN_WORDS\n");
  // Every transfer above ended with SSE 1->0 (bench IDLE record, A32(6)).
  if (any_ok) printf("PL022COV:PAD_CHAR:SSE0_IDLE_RECORDED\n");

  // SPO changed with SSE=0 (idle record event=cr0_write_sse0, A32(6)); BSY stays 0.
  p22_wr(P22_CR0, P22_CR0V(PAD_SCR, 0, 1, FRF_MOTO, 8));
  delay_cyc(200u);
  p22_wr(P22_CR0, P22_CR0V(PAD_SCR, 0, 0, FRF_MOTO, 8));
  delay_cyc(200u);
  errors += ck(V8, "SPO 1->0 with SSE=0: SSPSR.BSY=0", 0, p22_rd(P22_SR) & SR_BSY);

  // LBM=1 loopback (pad activity recorded by the bench when LBM/SSE return to 0, A32(7)).
  errors += ck(V8, "quiet SSPSR before LBM=1", SR_IDLE, p22_quiet_sr());
  e = moto_xfer(V8, "lbm1 dss8 b2b", P22_CR0V(PAD_SCR, 0, 0, FRF_MOTO, 8), PAD_CPS, 4u, CR1_LBM, 3u);
  errors += e;
  sr = p22_quiet_sr();
  errors += ck(V8, "quiet SSPSR after LBM=1", SR_IDLE, sr);
  if (e == 0 && sr == SR_IDLE) printf("PL022COV:PAD_CHAR:LBM1_PAD_ACTIVITY_RECORDED\n");

  // ---- PL022-003: SCLK period = CPSDVSR*(1+SCR) PCLK -------------------------
  {
    static const uint32_t k_cps[6] = { 2u, 2u, 4u, 254u, 2u, 254u };
    static const uint32_t k_scr[6] = { 0u, 3u, 1u, 0u, 255u, 255u };
    int ncfg = 5;
#if defined(PL022_CLK_P2) && (PL022_CLK_P2 == 1)
    ncfg = 6;
#endif
    printf("[%s] SCLK divider settings: %d, mode 0, DSS=8, 2 words each\n", V3, ncfg);
    for (i = 0; i < ncfg; i++) {
      snprintf(tag, sizeof(tag), "cps%u scr%u", (unsigned)k_cps[i], (unsigned)k_scr[i]);
      e = moto_xfer(V3, tag, P22_CR0V(k_scr[i], 0, 0, FRF_MOTO, 8), k_cps[i], 2u, 0u, (uint32_t)(i + 1));
      errors += e;
      if (e == 0) {
        printf("PL022COV:CLK:CPS%u_SCR%u\n", (unsigned)k_cps[i], (unsigned)k_scr[i]);
        if (!clk_ok) printf("PL022COV:CLK_DUTY:SYMMETRIC\n");
        clk_ok = 1;
      }
    }
    // Odd CPSDVSR: write 5, read 4 (TRM 3.3.5 LSB hard-coded 0, hard check).
    p22_wr(P22_CR1, 0u);
    p22_wr(P22_CPSR, 0x05u);
    rb = p22_rd(P22_CPSR);
    e = ck(V3, "SSPCPSR write 0x05 reads 0x04", 0x04u, rb & 0xFFu);
    errors += e;
    if (e == 0) printf("PL022COV:CLK:ODD_CPS5_READS4\n");
    // Frames at the odd setting: data must still be right; the measured period
    // (expected 4 PCLK) is the bench's MEGASOC_PL022_CLK record (RESULT=FLAG).
    errors += moto_xfer(V3, "cps5(odd) scr0", P22_CR0V(0, 0, 0, FRF_MOTO, 8), 0x05u, 2u, 0u, 9u);
    p22_wr(P22_CPSR, 0x02u);
  }

  // Restore reset values; responder off (SSE=0).
  p22_disable_drain();
  p22_wr(P22_CR0, 0u);
  p22_wr(P22_CPSR, 0u);
  errors += ck(V8, "SSPSR quiet at the end", SR_IDLE, p22_quiet_sr());
  printf("PL022RESP:OFF\n");
  tmr_restore();
  printf("Total number of pl022_pad_moto errors: %d\n", errors);
  if (errors == 0) { printf("TEST PASSED\n"); TEST_PASS(); }
  else             { printf("TEST FAILED\n"); TEST_FAIL(); }
  while (1) { }
  return 0;
}
