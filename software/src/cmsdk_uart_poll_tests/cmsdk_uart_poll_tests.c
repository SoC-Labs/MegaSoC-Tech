//==============================================================================
// cmsdk_uart_poll_tests.c -- MegaSoC CMSDK APB UART0/UART1 data path through
//                            the bench cross loopback (tc_cmsdk_uart_poll)
//
// REWORKED 2026-11-22 (CMSDK UART close-out, Phase 4) by test-agent from
// verif/spec/megasoc_spec.md 5.12.1 (T1/T2/T3/T7/T14, H1/H2 verdicts), 5.12.2
// (C1/C2/C6), 5.12.3 (cross loopback, data_integrity row), 11 A31 (1)(5)(12)
// and contract uart_cmsdk_programmers_model (tx_path, rx_path, bench_wiring,
// uart_cmsdk_tx_loopback_poll, uart_cmsdk_txfull_second_write). No RTL read.
//
// vplan: MEGASOC-CUART-001 (cmsdk_uart_bauddiv_txrx_poll_path)
//
// Replaces the 2026-07-27 version, which required TXFULL=1 after a single
// write with TX idle (C1: not required) and assumed HSTEST was a loopback (C2).
//
// Setup: BAUDDIV programmed before any enable, the same on both UARTs; TX_EN on
// both, then RX_EN on both (CTRL=0x03, HSTEST=0). RXFULL/DATA are checked on
// the PARTNER UART (C6): UART0 TX P1[1] -> UART1 RX P1[2], UART1 TX P1[3] ->
// UART0 RX P1[0].
//
// Part (b) TXFULL, per sender, BAUDDIV=0x1000 (one frame = 40960 PCLK, about
//   410 us, so the 2nd write lands while byte 1 is still shifting even with
//   ~33 us XIP I-cache misses): with TX idle write byte 1 and at once byte 2;
//   STATE read after the 2nd write must have TXFULL=1; TXFULL must return to 0
//   (shifter takes byte 2) within 3 frames; the partner receives byte 1 then
//   byte 2; no RX overrun on the partner, no TX overrun on the sender. The
//   sequence is run once first as an I-cache warm-up (reported, not checked).
//   Recorded only: STATE right after the single write (A31(1)), the number of
//   polls/PCLK TXFULL stays 1, partner STATE[1] right after a DATA read (A31(5)).
// Part (a) data, BAUDDIV=16 (frame 160 PCLK): all 256 byte values one at a
//   time, UART1->UART0 first, then UART0->UART1 with 0x04 sent LAST (the bench
//   UART0 capture taps UART0 TXD; whether 0x04 ends the sim is unknown, so a
//   line is printed right before it). Per byte: wait sender TXFULL=0, write,
//   wait partner RXFULL=1, read partner DATA[7:0], compare. After each
//   direction partner STATE[3]=0 and sender STATE[2]=0.
//
// Markers (printed only after the matching check passed):
//   CUARTCOV:TXFULL:{SECOND_WRITE_TXFULL_1,TXFULL_RETURNS_0_AFTER_HANDOVER,
//                    BOTH_BYTES_RECEIVED_IN_ORDER}:<sender>
//   CUARTCOV:DATA:ALL_VALUES:<sender>
//   CUARTREC:SINGLE_WRITE_IDLE_STATE / TXFULL_HOLD_POLLS / RXFULL_AFTER_DATA_READ
//
// Knobs: TEST_VERBOSITY=1. Expected sim length: boot + ~4 ms (TXFULL part) +
// ~2-3 ms (512 bytes at BAUDDIV=16).
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "sys_memory_map.h"
#include "cuart_common.h"

#define V "MEGASOC-CUART-001"

#define BD_DATA   16u
#define BD_TXFULL 0x1000u
#define TXF_B1    0x3Cu
#define TXF_B2    0xC3u

typedef struct {
  uint32_t s_idle, s1, pre_polls, pre_to, s2, hold_polls, hold_cyc, s_end;
  uint32_t ok1, r1, ok2, r2, p_state, s_state;
} txf_res_t;

// Critical sequence: kept in one function so the warm-up run loads it into
// the I-cache. No prints inside.
static __attribute__((noinline)) void txfull_seq(int s, txf_res_t *r)
{
  int p = CU_PARTNER(s);
  uint32_t t0, n;

  r->s_idle = cu_rd(s, CU_STATE);
  cu_wr(s, CU_DATA, TXF_B1);
  r->s1 = cu_rd(s, CU_STATE);                 // single write, TX idle: recorded
  // If byte 1 still sits in the buffer, let the shifter take it first, so
  // the 2nd write is not itself a TX overrun.
  n = 0; t0 = tmr_now();
  while ((cu_rd(s, CU_STATE) & ST_TXFULL) && (uint32_t)(tmr_now() - t0) < 2u * BD_TXFULL) n++;
  r->pre_polls = n;
  r->pre_to = cu_rd(s, CU_STATE) & ST_TXFULL;
  cu_wr(s, CU_DATA, TXF_B2);
  r->s2 = cu_rd(s, CU_STATE);                 // byte 1 shifting: TXFULL=1 required
  n = 0; t0 = tmr_now();
  while ((cu_rd(s, CU_STATE) & ST_TXFULL) && (uint32_t)(tmr_now() - t0) < 3u * FRAME_CYC(BD_TXFULL))
    n++;
  r->hold_cyc = tmr_now() - t0;
  r->hold_polls = n;
  r->s_end = cu_rd(s, CU_STATE);
  r->ok1 = (uint32_t)cu_wait(p, CU_STATE, ST_RXFULL, ST_RXFULL, 3u * FRAME_CYC(BD_TXFULL));
  r->r1 = r->ok1 ? (cu_rd(p, CU_DATA) & 0xFFu) : 0x100u;
  r->ok2 = (uint32_t)cu_wait(p, CU_STATE, ST_RXFULL, ST_RXFULL, 3u * FRAME_CYC(BD_TXFULL));
  r->r2 = r->ok2 ? (cu_rd(p, CU_DATA) & 0xFFu) : 0x100u;
  r->p_state = cu_rd(p, CU_STATE);
  r->s_state = cu_rd(s, CU_STATE);
}

static int txfull_part(int s, int warmup)
{
  int e = 0, p = CU_PARTNER(s);
  int e_full, e_ret, e_order;
  txf_res_t r;

  cu_prep(BD_TXFULL);
  cu_enable(CT_TXEN | CT_RXEN, CT_TXEN | CT_RXEN);
  txfull_seq(s, &r);
  cu_wait_quiet(BD_TXFULL);

  if (warmup) {
    printf("[%s] warm-up %s: s1=0x%x s2=0x%x end=0x%x rx=0x%x,0x%x (info only)\n", V,
           CU_NAME(s), (unsigned)r.s1, (unsigned)r.s2, (unsigned)r.s_end, (unsigned)r.r1,
           (unsigned)r.r2);
    return 0;
  }
  printf("[%s] TXFULL %s->%s: idle=0x%x s1=0x%x pre=%u s2=0x%x hold=%u/%ucyc end=0x%x\n", V,
         CU_NAME(s), CU_NAME(p), (unsigned)r.s_idle, (unsigned)r.s1, (unsigned)r.pre_polls,
         (unsigned)r.s2, (unsigned)r.hold_polls, (unsigned)r.hold_cyc, (unsigned)r.s_end);
  e += cki(V, s, "TX idle before byte 1: STATE.TXFULL", 0, r.s_idle & ST_TXFULL);
  e += cki(V, s, "precondition: byte 1 left the buffer before 2nd write", 0, r.pre_to);
  e_full = cki(V, s, "STATE.TXFULL after 2nd write while byte 1 shifts", ST_TXFULL,
               r.s2 & ST_TXFULL);
  e_ret = cki(V, s, "STATE.TXFULL returns to 0 within 3 frames", 0, r.s_end & ST_TXFULL);
  e_order = 0;
  e_order += cki(V, p, "partner received byte 1", 1, r.ok1);
  e_order += cki(V, p, "partner DATA byte 1", TXF_B1, r.r1);
  e_order += cki(V, p, "partner received byte 2", 1, r.ok2);
  e_order += cki(V, p, "partner DATA byte 2", TXF_B2, r.r2);
  e += e_full + e_ret + e_order;
  e += cki(V, p, "partner STATE[3] RX overrun after 2 bytes", 0, r.p_state & ST_RXO);
  e += cki(V, s, "sender STATE[2] TX overrun after 2 bytes", 0, r.s_state & ST_TXO);

  printf("CUARTREC:SINGLE_WRITE_IDLE_STATE:%s:0x%x\n", CU_NAME(s), (unsigned)r.s1);
  printf("CUARTREC:TXFULL_HOLD_POLLS:%s:%u:%u\n", CU_NAME(s), (unsigned)r.hold_polls,
         (unsigned)r.hold_cyc);
  if (e_full == 0) printf("CUARTCOV:TXFULL:SECOND_WRITE_TXFULL_1:%s\n", CU_NAME(s));
  if (e_full == 0 && e_ret == 0)
    printf("CUARTCOV:TXFULL:TXFULL_RETURNS_0_AFTER_HANDOVER:%s\n", CU_NAME(s));
  if (e_order == 0) printf("CUARTCOV:TXFULL:BOTH_BYTES_RECEIVED_IN_ORDER:%s\n", CU_NAME(s));
  return e;
}

// One byte s -> partner; returns 0 on match, 1 otherwise. *rx gets the byte.
static int send_one(int s, uint32_t b, uint32_t *rx, uint32_t *st_after_read)
{
  int p = CU_PARTNER(s);
  if (!cu_wait(s, CU_STATE, ST_TXFULL, 0u, 40u * FRAME_CYC(BD_DATA) + 20000u)) { *rx = 0x200u; return 1; }
  cu_wr(s, CU_DATA, b);
  if (!cu_wait(p, CU_STATE, ST_RXFULL, ST_RXFULL, 40u * FRAME_CYC(BD_DATA) + 20000u)) {
    *rx = 0x100u;
    return 1;
  }
  *rx = cu_rd(p, CU_DATA) & 0xFFu;
  if (st_after_read) *st_after_read = cu_rd(p, CU_STATE);
  return (*rx != b) ? 1 : 0;
}

static int data_sweep(int s)
{
  int p = CU_PARTNER(s), e = 0, mism = 0;
  unsigned int k;
  uint32_t b, rx, st_rd = 0;

  cu_prep(BD_DATA);
  cu_enable(CT_TXEN | CT_RXEN, CT_TXEN | CT_RXEN);
  printf("[%s] data %s->%s: 256 values at BAUDDIV=16%s\n", V, CU_NAME(s), CU_NAME(p),
         s == 0 ? ", 0x04 last" : "");
  for (k = 0; k < 256u; k++) {
    // UART0 sender: 0x00..0xFF without 0x04, then 0x04 last.
    if (s == 0) {
      if (k == 255u) break;
      b = (k < 4u) ? k : k + 1u;
    } else {
      b = k;
    }
    if (send_one(s, b, &rx, k == 0 ? &st_rd : 0)) {
      if (mism++ < 4) printf("[%s] %s->%s byte 0x%02x: got 0x%x\n", V, CU_NAME(s),
                             CU_NAME(p), (unsigned)b, (unsigned)rx);
    }
  }
  if (s == 0) {
    printf("[%s] sending 0x04 on UART0 now (last byte); the sim must continue\n", V);
    if (send_one(0, 0x04u, &rx, 0)) {
      if (mism++ < 4) printf("[%s] U0->U1 byte 0x04: got 0x%x\n", V, (unsigned)rx);
    }
    printf("[%s] 0x04 sent on UART0 and checked at UART1; sim continues\n", V);
  }
  cu_wait_quiet(BD_DATA);
  e += cki(V, p, "data sweep: mismatching bytes (of 256)", 0, (unsigned)mism);
  e += cki(V, p, "partner STATE[3] RX overrun after sweep", 0, cu_rd(p, CU_STATE) & ST_RXO);
  e += cki(V, s, "sender STATE[2] TX overrun after sweep", 0, cu_rd(s, CU_STATE) & ST_TXO);
  printf("CUARTREC:RXFULL_AFTER_DATA_READ:%s:%u\n", CU_NAME(p), (unsigned)(st_rd & ST_RXFULL) >> 1);
  if (e == 0) printf("CUARTCOV:DATA:ALL_VALUES:%s\n", CU_NAME(s));
  return e;
}

int main(void)
{
  int errors = 0;

  UartStdOutInit();
  printf("MegaSoC CMSDK UART poll/data test (tc_cmsdk_uart_poll), vplan %s\n", V);
  cu_save();
  tmr_start();
  errors += ck(V, "GPIO1 ALTFUNC[3:0] selects UART0/UART1 on P1[3:0]", 0xF, cu_altfunc());
  {
    uint32_t a = tmr_now();
    delay_cyc(64u);
    errors += ck(V, "TIMER1 counts (time base)", 1, (uint32_t)(tmr_now() - a) >= 64u);
  }

  // (b) TXFULL on the 2nd write, BAUDDIV=0x1000
  (void)txfull_part(0, 1);              // I-cache warm-up of txfull_seq
  errors += txfull_part(0, 0);
  errors += txfull_part(1, 0);

  // (a) 256 values each way, BAUDDIV=16. UART0 last so 0x04 is the final byte.
  errors += data_sweep(1);
  errors += data_sweep(0);

  cu_restore();
  tmr_restore();
  errors += ck(V, "UART1 BAUDDIV restored", g_cu_sv_baud[1], cu_rd(1, CU_BAUD) & BAUD_MASK);
  printf("Total number of cmsdk_uart_poll errors: %d\n", errors);
  if (errors == 0) { printf("TEST PASSED\n"); TEST_PASS(); }
  else             { printf("TEST FAILED\n"); TEST_FAIL(); }
  while (1) { }
  return 0;
}
