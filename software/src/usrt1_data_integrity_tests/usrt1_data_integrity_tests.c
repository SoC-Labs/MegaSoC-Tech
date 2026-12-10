//==============================================================================
// usrt1_data_integrity_tests.c -- MegaSoC USRT1 data path, all 256 byte values
//                                  RX (G1 file) and TX (ch1 raw sink), batch A
//
// Written 2026-11-25 by test-agent from verif/spec/megasoc_spec.md 5.15.2
// (DATA/STATE rows), 5.15.4 (USRT1 TX / RX rows), 5.15.9 data_integrity row and
// bench gap G1, 11 A37, the contract usrt_programmers_model.data_path and
// BENCH.md "USRT bench support". USRT is a black box; no RTL read.
//
// Plusargs (manifest run line):
//   +USRT1_RX_FILE=$SOCLABS_MEGASOC_TECH_DIR/software/src/usrt1_data_integrity_tests/usrt1_rx_all256.hex
//   +USRT1_RX_TRIGGER=A5 +USRT1_RX_BURST=1 +EXTIO_CH1_LOG
//
// vplan:
//   MEGASOC-USRT-009  USRT1 RX: CTRL=0x03, BAUDDIV=0x10 first. 256 times: write
//     the sync byte 0xA5 on USRT1 TX (the stim releases one file byte per 0xA5),
//     poll STATE.RXFULL (bounded), read DATA[7:0], compare with the file byte
//     p(i) = (i*0x65+0x3B)&0xFF (all 256 values once). One byte per request, so
//     the result does not depend on A37 (backpressure vs overrun).
//     Asserted: 256 bytes received, 0 mismatches (in order, none missing or
//     duplicated), STATE[3]=0 at the end, no byte before the first sync.
//     RECORDED (A37): RXFULL after each DATA read (count), and one DATA read
//     with RXFULL=0 at the end (value, CPU abort) -- announced first so a hang
//     there is attributable.
//   MEGASOC-USRT-007  USRT1 TX: write 0x00..0xFF in order to DATA, TXFULL=0
//     polled (bounded) before each write. Asserted in software: 256 writes
//     accepted, STATE[2]=0 at the end, TXFULL clears. Asserted OFFLINE (post-run
//     checker, see the manifest notes): logs/extdat_out.log is exactly
//     <n_sync x 0xA5> followed by 0x00..0xFF (n_sync printed, 256 on a pass).
//     RX runs first so no file byte is pending when 0xA5 appears in the sweep
//     (the stim then has no byte left to release).
//
// Knobs: TEST_VERBOSITY=1 (not used). Expected sim length: boot + ~3 ms.
//==============================================================================

#include "uart_stdout.h"
#include "system.h"
#include "sys_memory_map.h"
#include "usrt_common.h"

#define V7 "MEGASOC-USRT-007"
#define V9 "MEGASOC-USRT-009"

#define N_BYTES 256

static inline uint32_t rx_exp(int i) { return ((uint32_t)i * 0x65u + 0x3Bu) & 0xFFu; }

int main(void)
{
  int i, got = 0, mism = 0, n_sync = 0, sent = 0, tx_dead = 0, rx_dead = 0, a0;
  uint32_t v, st, rxfull_after_read = 0;

  UartStdOutInit();
  g_tag = "MEGASOC_USRT_DATA";
  printf("MegaSoC USRT1 data integrity test, vplan %s %s\n", V9, V7);
  tmr_start();

  u1_quiesce();
  u_wr(1, U_BAUD, BAUD_USE);
  u_wr(1, U_CTRL, CT_TXEN | CT_RXEN);
  ck(V9, "U1 RXFULL=0 before the first sync byte (stim waits for its trigger)", 0,
     u_rd(1, U_STATE) & ST_RXFULL);

  // ---------------------------------------------------------------- RX (009)
  for (i = 0; i < N_BYTES; i++) {
    if (!tx1(RX_TRIG)) { tx_dead = 1; break; }
    n_sync++;
    if (!u_wait(1, U_STATE, ST_RXFULL, ST_RXFULL, RX_WAIT)) { rx_dead = 1; break; }
    v = u_rd(1, U_DATA) & 0xFFu;
    st = u_rd(1, U_STATE);
    if (st & ST_RXFULL) rxfull_after_read++;
    if (v != rx_exp(i)) {
      if (mism < 8)
        printf("%s: RESULT=FAIL [%s] RX byte %d exp 0x%02x got 0x%02x\n", g_tag, V9, i,
               (unsigned)rx_exp(i), (unsigned)v);
      mism++;
    }
    got++;
  }
  if (tx_dead) fail(V9, "U1 TXFULL stuck: sync byte not written, RX loop stopped");
  if (rx_dead) printf("%s: RESULT=FAIL [%s] RXFULL not set for byte %d (exp 0x%02x)\n", g_tag, V9,
                      got, (unsigned)rx_exp(got));
  if (rx_dead) g_errors++;
  ck(V9, "U1 RX bytes received in order", N_BYTES, (unsigned)got);
  ck(V9, "U1 RX byte mismatches", 0, (unsigned)mism);
  ck(V9, "U1 STATE[3] RX overrun at the end", 0, u_rd(1, U_STATE) & ST_RXO);
  printf("USRT_REC: %s rxfull_after_data_read=%u of %d reads\n", V9, (unsigned)rxfull_after_read, got);

  // A37 record: DATA read with RXFULL=0 (only when nothing more can arrive).
  if (got == N_BYTES) {
    delay_cyc(SETTLE);
    st = u_rd(1, U_STATE);
    if (!(st & ST_RXFULL)) {
      printf("USRT_REC: %s data_read_with_rxfull0 attempting (STATE 0x%x)\n", V9, (unsigned)st);
      a0 = g_abort_count;
      v = u_rd(1, U_DATA);
      printf("USRT_REC: %s data_with_rxfull0=0x%08x cpu_abort=%d state_after=0x%x\n", V9,
             (unsigned)v, g_abort_count - a0, (unsigned)u_rd(1, U_STATE));
    } else {
      printf("USRT_REC: %s data_with_rxfull0 not taken: RXFULL=1 after the last byte (STATE 0x%x)\n",
             V9, (unsigned)st);
    }
  }

  // ---------------------------------------------------------------- TX (007)
  u_wr(1, U_STATE, ST_TXO | ST_RXO);
  u_wr(1, U_INT, IS_MASK);
  for (i = 0; i < N_BYTES; i++) {
    if (!tx1((uint32_t)i)) break;
    sent++;
  }
  ck(V7, "U1 TX bytes 0x00..0xFF written (TXFULL=0 before each)", N_BYTES, (unsigned)sent);
  ck(V7, "U1 TXFULL clears after the sweep", 1, (unsigned)u_wait(1, U_STATE, ST_TXFULL, 0u, TX_WAIT));
  ck(V7, "U1 STATE[2] TX overrun at the end", 0, u_rd(1, U_STATE) & ST_TXO);
  printf("USRT_REC: %s expect extdat_out.log = 0xA5 x%d then 0x00..0x%02x (%d bytes total)\n",
         V7, n_sync, (unsigned)((sent > 0) ? sent - 1 : 0), n_sync + sent);
  printf("USRT_REC: %s offline check required: python3 one-liner in the manifest notes\n", V7);

  u1_quiesce();
  u_wr(1, U_BAUD, 0u);
  tmr_restore();
  printf("MEGASOC_USRT_DATA: errors %d\n", g_errors);
  if (g_errors == 0) TEST_PASS();
  else               TEST_FAIL();
  while (1) { }
  return 0;
}
