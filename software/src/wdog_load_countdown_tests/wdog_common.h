//==============================================================================
// wdog_common.h -- shared helpers for the MegaSoC CMSDK APB watchdog 8-path
//                  tests (2026-11-24, test-agent, Watchdog close-out Phase 3).
//
// Written from verif/spec/megasoc_spec.md 5.3, 5.3.1 W1-W7, 5.3.2, 5.3.3
// R1-R10 / H1-H6, 3.1 (reset controller), 11 A33 and the vplan cover fields
// of MEGASOC-WDOG-001..009 / MEGASOC-IRQ-007. No RTL read. One identical copy
// lives in every test directory that uses it (same convention as
// tmr_common.h / cuart_common.h).
//
// Marker grammar (vplan cover fields, cg_wdog_control):
//   WDOGCOV:<CP>:<bin>        printed once, only after the check passed
//   WDOGREC:<NAME>:<values>   record only, never asserted
// Keep every printf line < ~130 chars (c_print 160-byte buffer, BUG-22).
// Multi-boot tests: the bench ADP line buffer survives warm resets, so every
// line ends with "\n" and wd_uart_drain() runs before any reset is armed.
//
// The watchdog is accessed by raw address arithmetic only: the CMSDK_WDOG
// struct places WDOGLOCK/ITCR/ITOP at wrong offsets (spec S10).
//==============================================================================
#ifndef WDOG_COMMON_H
#define WDOG_COMMON_H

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

// ---- CMSDK APB watchdog (DDI0479D Table 4-17, spec 5.3.1 W1) ------------------
#define WD_BASE     SYS_WATCHDOG_BASE          // 0x4000_7000
#define WD_LOAD     0x000UL
#define WD_VALUE    0x004UL
#define WD_CTRL     0x008UL
#define WD_INTCLR   0x00CUL
#define WD_RIS      0x010UL
#define WD_MIS      0x014UL
#define WD_LOCK     0xC00UL
#define WD_ITCR     0xF00UL
#define WD_ITOP     0xF04UL
#define WD_INTEN    0x1u
#define WD_RESEN    0x2u
#define WD_MAGIC    0x1ACCE551u
#define WD_SPI      96u                         // WATCHDOG_INTR (spec 5.3.3 R5)

static inline uint32_t wd_rd(unsigned long off) { return rd32(WD_BASE + off); }
static inline void wd_wr(unsigned long off, uint32_t v) { wr32(WD_BASE + off, v); }
// Window rule H5: LOAD - win <= VALUE <= LOAD (never VALUE == LOAD).
static inline int wd_in_window(uint32_t load, uint32_t value, uint32_t win)
{ return value <= load && (load - value) <= win; }

#ifndef WDOG_WIN
#define WDOG_WIN 256u                           // SYS_CLK cycles (vplan WDOG-001)
#endif

// ---- GIC-400 (spec 5.1; SPI 96 level, 5.3.3 R6) ------------------------------
#define GICD_BASE           0x01101000UL
#define GICC_BASE           0x01102000UL
#define GICD_CTLR_OFF       0x000UL
#define GICD_ISENABLER_OFF  0x100UL
#define GICD_ICENABLER_OFF  0x180UL
#define GICD_ISPENDR_OFF    0x200UL
#define GICD_ICPENDR_OFF    0x280UL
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
#define GIC_POLL_READS      100u                // vplan: "fail after 100 reads"

static inline unsigned long gicd_1bpi(unsigned long off, unsigned int id)
{ return GICD_BASE + off + (unsigned long)(id / 32u) * 4UL; }
static inline uint32_t gicd_bit(unsigned long off, unsigned int id)
{ return (rd32(gicd_1bpi(off, id)) >> (id % 32u)) & 1u; }
static inline uint32_t gic_pend(unsigned int id) { return gicd_bit(GICD_ISPENDR_OFF, id); }
static inline void gic_enable(unsigned int id)
{ wr32(gicd_1bpi(GICD_ISENABLER_OFF, id), 1u << (id % 32u)); }
static inline void gic_disable(unsigned int id)
{ wr32(gicd_1bpi(GICD_ICENABLER_OFF, id), 1u << (id % 32u)); }
// Int_config[1] of the interrupt (1 = edge, 0 = level). ICFGRn: 2 bits per ID.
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
// Poll the ISPENDR bit until it equals want. Returns the number of reads
// (1..max_reads) on success, 0 on failure. Never writes the GIC.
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

// ---- SYS_CLK cycle reference on TIMER0 (counts PCLK, spec 5.4.3) ---------------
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

// ---- stdout drain before a reset (bench ADP buffer survives warm reset) --------
// Requires ref_start(). Waits for the active stdout TX holding register to be
// free, then ~200 us (20000 SYS_CLK) so the last character has left the wire.
static inline void wd_uart_drain(void)
{
  uint32_t n = 0;
  if (CMSDK_USRT0->CTRL & 1u) { while ((CMSDK_USRT0->STATE & 1u) && n++ < 1000000u) { } }
  else                        { while ((CMSDK_UART0->STATE & 1u) && n++ < 1000000u) { } }
  ref_wait(20000u);
}

// ---- reset controller (spec 3.1) -------------------------------------------------
static inline uint32_t rs_status(void) { return MEGASOC_RESETCTRL->RESET_STATUS; }
// W1C; returns 0 when the masked bits read 0 within the poll bound.
static inline int rs_clear(uint32_t mask)
{
  uint32_t n;
  MEGASOC_RESETCTRL->RESET_STATUS = mask;
  for (n = 0; n < 200000u; n++)
    if ((MEGASOC_RESETCTRL->RESET_STATUS & mask) == 0u) return 0;
  return 1;
}

// ---- watchdog quiesce (RESEN=0 first, then unlock order is safe: H3) ----------
static inline void wd_quiesce(void)
{
  wd_wr(WD_LOCK, WD_MAGIC);
  wd_wr(WD_CTRL, 0u);
  wd_wr(WD_ITOP, 0u);
  wd_wr(WD_ITCR, 0u);
  wd_wr(WD_INTCLR, 1u);
}

// ---- checks -----------------------------------------------------------------------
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
static inline void cov(const char *cp, const char *bin) { printf("WDOGCOV:%s:%s\n", cp, bin); }

#endif // WDOG_COMMON_H
