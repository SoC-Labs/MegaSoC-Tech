//==============================================================================
// rtc_common.h -- shared helpers for the MegaSoC PL031 RTC 8-path tests
//                 (2026-11-25, test-agent, RTC close-out Phase 3).
//
// Written from verif/spec/megasoc_spec.md 5.9, 5.9.1 M1-M5 + firmware
// guidance 1-5, 5.9.3 (RTCITCR/RTCITOP, hazards T1-T4), 5.9.4 RR1-RR5,
// 5.9.5 D1/D2, 5.3.3 R6/R7, 3.1 (reset controller), 11 A42/A43 and the vplan
// cover fields of MEGASOC-RTC-003/005/006/007 and MEGASOC-IRQ-008. PL031 is
// Arm IP: register boundary only, no RTL read. One identical copy lives in
// every test directory that uses it (same convention as wdog_common.h).
//
// Marker grammar (vplan cover fields, cg_rtc_control):
//   RTCCOV:<CP>:<bin>        printed once, only after its explicit check passed;
//                            otherwise "[note] marker withheld (check failed): ..."
//   RTCREC:<NAME>:<values>   record only, never asserted
// Keep every printf line < ~130 chars (c_print 160-byte buffer, BUG-22).
// Multi-boot tests: the bench ADP line buffer survives warm resets, so every
// line ends with "\n" and rtc_uart_drain() runs before a reset is requested.
//
// Timing: TIMER0 counts PCLK and is the free-running time reference
// (ref_start/ref_now/ref_wait). SIM_FAST_RTC build: one CLK1HZ tick =
// 2^15 PCLK (spec 5.9.1 build context) = RTC_TICK reference counts.
//==============================================================================
#ifndef RTC_COMMON_H
#define RTC_COMMON_H

#include <stdio.h>
#include <stdint.h>
#include "sys_memory_map.h"
#include "CMSDK.h"
#include "megasoc_resetctrl.h"

// ---- raw accessors ----------------------------------------------------------
static inline uint32_t rd32(unsigned long a)
{
  uint32_t v;
  __asm__ volatile ("ldr %w0, [%1]" : "=r"(v) : "r"(a) : "memory");
  return v;
}
static inline void wr32(unsigned long a, uint32_t v)
{
  __asm__ volatile ("str %w0, [%1]" : : "r"(v), "r"(a) : "memory");
  __asm__ volatile ("dsb sy" ::: "memory");
}
static inline uint64_t read_daif(void)
{ uint64_t v; __asm__ volatile ("mrs %0, daif" : "=r"(v) :: "memory"); return v; }

// ---- PL031 (DDI0224C 3.2 Table 3-1; spec 5.9, 5.9.3) ---------------------------
#define RTC_BASE     SYS_RTC_BASE              // 0x4000_8000, APB slot 8
#define RTC_DR       0x000UL
#define RTC_MR       0x004UL
#define RTC_LR       0x008UL
#define RTC_CR       0x00CUL
#define RTC_IMSC     0x010UL
#define RTC_RIS      0x014UL
#define RTC_MIS      0x018UL
#define RTC_ICR      0x01CUL
#define RTC_ITCR     0x080UL
#define RTC_ITIP     0x084UL
#define RTC_ITOP     0x088UL
#define RTC_SPI      97u                       // RTC_INTR (spec 5 row 97, 5.9.3)

static inline uint32_t rtc_rd(unsigned long off) { return rd32(RTC_BASE + off); }
static inline void rtc_wr(unsigned long off, uint32_t v) { wr32(RTC_BASE + off, v); }

#ifndef RTC_TICK
#define RTC_TICK      32768u                   // PCLK per CLK1HZ tick, SIM_FAST_RTC
#endif
#ifndef RTC_LAG_SLACK
#define RTC_LAG_SLACK 2048u                    // PCLK: CLK1HZ->PCLK sync + read time
#endif
// Rounded tick count of a PCLK interval.
static inline uint32_t rtc_ticks(uint32_t cyc) { return (cyc + RTC_TICK / 2u) / RTC_TICK; }

// ---- GIC-400 (spec 5.1; SPI 97 level, 5.3.3 R6) --------------------------------
#define GICD_BASE           0x01101000UL
#define GICC_BASE           0x01102000UL
#define GICD_CTLR_OFF       0x000UL
#define GICD_ISENABLER_OFF  0x100UL
#define GICD_ICENABLER_OFF  0x180UL
#define GICD_ISPENDR_OFF    0x200UL
#define GICD_ISACTIVER_OFF  0x300UL
#define GICD_IPRIORITYR_OFF 0x400UL
#define GICD_ITARGETSR_OFF  0x800UL
#define GICD_ICFGR_OFF      0xC00UL
#define GICC_CTLR_OFF       0x000UL
#define GICC_PMR_OFF        0x004UL
#define GICC_IAR_OFF        0x00CUL
#define GICC_EOIR_OFF       0x010UL
#define IAR_ID_MASK         0x3FFu
#define SPURIOUS_ID         1023u
#define GIC_POLL_READS      100u                // vplan RTC-006: bounded, 100 reads

static inline unsigned long gicd_1bpi(unsigned long off, unsigned int id)
{ return GICD_BASE + off + (unsigned long)(id / 32u) * 4UL; }
static inline uint32_t gicd_bit(unsigned long off, unsigned int id)
{ return (rd32(gicd_1bpi(off, id)) >> (id % 32u)) & 1u; }
static inline uint32_t gic_pend(unsigned int id) { return gicd_bit(GICD_ISPENDR_OFF, id); }
static inline void gic_enable(unsigned int id)
{ wr32(gicd_1bpi(GICD_ISENABLER_OFF, id), 1u << (id % 32u)); }
static inline void gic_disable(unsigned int id)
{ wr32(gicd_1bpi(GICD_ICENABLER_OFF, id), 1u << (id % 32u)); }
// Int_config[1] (1 = edge, 0 = level). SPI 97: GICD_ICFGR6 bit 3.
static inline uint32_t gic_icfgr_edge(unsigned int id)
{
  uint32_t r = rd32(GICD_BASE + GICD_ICFGR_OFF + (unsigned long)(id / 16u) * 4UL);
  return (r >> (2u * (id % 16u) + 1u)) & 1u;
}
static inline uint32_t gic_byte(unsigned long off, unsigned int id)
{
  uint32_t r = rd32(GICD_BASE + off + (unsigned long)(id & ~3u));
  return (r >> (8u * (id & 3u))) & 0xFFu;
}
// Poll the ISPENDR bit until it equals want: number of reads (1..max) or 0.
static inline uint32_t gic_wait(unsigned int id, uint32_t want, uint32_t max_reads)
{
  uint32_t n;
  for (n = 1; n <= max_reads; n++)
    if (gic_pend(id) == want) return n;
  return 0;
}
static inline int gic_stays(unsigned int id, uint32_t want, uint32_t reads)
{
  uint32_t n;
  for (n = 0; n < reads; n++)
    if (gic_pend(id) != want) return 0;
  return 1;
}

// ---- PCLK cycle reference on TIMER0 (counts PCLK, spec 5.4.3) -------------------
#define REF_CTRL    0x000UL
#define REF_VALUE   0x004UL
#define REF_RELOAD  0x008UL
#define REF_INT     0x00CUL
static inline void ref_start(void)
{
  wr32(TIMER0_BASE + REF_CTRL, 0u);
  wr32(TIMER0_BASE + REF_INT, 1u);
  wr32(TIMER0_BASE + REF_RELOAD, 0xFFFFFFFFu);
  wr32(TIMER0_BASE + REF_VALUE, 0xFFFFFFFFu);
  wr32(TIMER0_BASE + REF_CTRL, 1u);              // EN, IRQEN=0
}
static inline uint32_t ref_now(void) { return 0xFFFFFFFFu - rd32(TIMER0_BASE + REF_VALUE); }
static inline void ref_wait(uint32_t n)
{
  uint32_t t0 = ref_now(), it = 0;
  while ((uint32_t)(ref_now() - t0) < n && it++ < n) { }
}
static inline void ref_stop(void)
{
  wr32(TIMER0_BASE + REF_CTRL, 0u);
  wr32(TIMER0_BASE + REF_INT, 1u);
  wr32(TIMER0_BASE + REF_VALUE, 0u);
  wr32(TIMER0_BASE + REF_RELOAD, 0u);
}

// ---- RTCDR helpers (no printf inside: timing-critical) ---------------------------
// Tight-poll RTCDR until it reads non-zero or max_cyc PCLK pass. Returns the
// value (0 on timeout); *t gets the reference time of that read.
static inline uint32_t rtc_wait_nonzero(uint32_t max_cyc, uint32_t *t)
{
  uint32_t t0 = ref_now(), v, now;
  do {
    now = ref_now();
    v = rtc_rd(RTC_DR);
    if (v != 0u) { *t = now; return v; }
  } while ((uint32_t)(now - t0) < max_cyc);
  *t = now;
  return 0u;
}
// Tight-poll RTCDR until it differs from old (a tick boundary) or max_cyc pass.
static inline uint32_t rtc_wait_change(uint32_t old, uint32_t max_cyc, uint32_t *t)
{
  uint32_t t0 = ref_now(), v, now;
  do {
    now = ref_now();
    v = rtc_rd(RTC_DR);
    if (v != old) { *t = now; return v; }
  } while ((uint32_t)(now - t0) < max_cyc);
  *t = now;
  return old;
}

// ---- stdout drain before a reset (bench ADP buffer survives warm reset) --------
static inline void rtc_uart_drain(void)
{
  uint32_t n = 0;
  if (CMSDK_USRT0->CTRL & 1u) { while ((CMSDK_USRT0->STATE & 1u) && n++ < 1000000u) { } }
  else                        { while ((CMSDK_UART0->STATE & 1u) && n++ < 1000000u) { } }
  ref_wait(20000u);
}

// ---- reset controller (spec 3.1) -------------------------------------------------
static inline uint32_t rs_status(void) { return MEGASOC_RESETCTRL->RESET_STATUS; }
static inline int rs_clear(uint32_t mask)          // W1C; 0 = cleared
{
  uint32_t n;
  MEGASOC_RESETCTRL->RESET_STATUS = mask;
  for (n = 0; n < 200000u; n++)
    if ((MEGASOC_RESETCTRL->RESET_STATUS & mask) == 0u) return 0;
  return 1;
}

// ---- checks / markers ----------------------------------------------------------------
static inline int ck(const char *v, const char *what, uint32_t exp, uint32_t got)
{
  if (exp != got) {
    printf("[%s] FAIL %s: exp 0x%x got 0x%x\n", v, what, (unsigned)exp, (unsigned)got);
    return 1;
  }
  return 0;
}
static inline int ck_true(const char *v, const char *what, int cond)
{
  if (!cond) { printf("[%s] FAIL %s\n", v, what); return 1; }
  return 0;
}
// Print the bin marker only when its checks passed (e == 0). The caller adds
// e (the failed-check count of that bin) to its error total exactly once.
static inline void cov(const char *cp, const char *bin, int e)
{
  if (e == 0) printf("RTCCOV:%s:%s\n", cp, bin);
  else        printf("[note] marker withheld (check failed): RTCCOV:%s:%s\n", cp, bin);
}

#endif // RTC_COMMON_H
