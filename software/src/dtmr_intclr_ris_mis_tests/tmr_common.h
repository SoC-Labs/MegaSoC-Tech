//==============================================================================
// tmr_common.h -- shared helpers for the MegaSoC CMSDK Timer (TIMER0/TIMER1)
//                 and CMSDK Dual Timer 8-path tests (2026-11-23, test-agent).
//
// Written from verif/spec/megasoc_spec.md 5.4/5.4.1-5.4.3 (Timer) and
// 5.10/5.10.1-5.10.3 (Dual Timer), 3.1 (reset controller) and the contract
// timer_programmers_model / dual_timer_programmers_model. No RTL read.
// One identical copy lives in every test directory that uses it (same
// convention as cuart_common.h).
//
// Marker grammar (vplan cover fields, BENCH.md ADP marker contract):
//   TIMERCOV:<CP>:<bin>:<TIMER0|TIMER1>      DTMRCOV:<CP>:<bin>:<TIMER1|TIMER2|BOTH>
//   TIMERREC:<KEY>:...                        DTMRREC:<KEY>:...   (record only)
// A marker is printed only after the matching software check passed.
// Keep every printf line < ~130 chars (c_print 160-byte buffer, BUG-22).
//==============================================================================
#ifndef TMR_COMMON_H
#define TMR_COMMON_H

#include <stdio.h>
#include <stdint.h>
#include "sys_memory_map.h"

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

// ---- GIC-400 distributor (spec 5.1; ICFGR level default spec 5.4.3 Q4) -------
#define GICD_BASE           0x01101000UL
#define GICD_CTLR_OFF       0x000UL
#define GICD_ISENABLER_OFF  0x100UL
#define GICD_ICENABLER_OFF  0x180UL
#define GICD_ISPENDR_OFF    0x200UL
#define GICD_ICPENDR_OFF    0x280UL
#define GICD_ICFGR_OFF      0xC00UL

#define GIC_POLL_READS      100u     // vplan: "fail after 100 reads"

static inline unsigned long gicd_1bpi(unsigned long off, unsigned int id)
{ return GICD_BASE + off + (unsigned long)(id / 32u) * 4UL; }
static inline uint32_t gic_pend(unsigned int id)
{ return (rd32(gicd_1bpi(GICD_ISPENDR_OFF, id)) >> (id % 32u)) & 1u; }
static inline uint32_t gic_enabled(unsigned int id)
{ return (rd32(gicd_1bpi(GICD_ISENABLER_OFF, id)) >> (id % 32u)) & 1u; }
static inline void gic_enable(unsigned int id)
{ wr32(gicd_1bpi(GICD_ISENABLER_OFF, id), 1u << (id % 32u)); }
static inline void gic_disable(unsigned int id)
{ wr32(gicd_1bpi(GICD_ICENABLER_OFF, id), 1u << (id % 32u)); }
// Setup/baseline/restore ONLY -- never between a clear and the de-pend poll.
static inline void gic_clrpend_setup_only(unsigned int id)
{ wr32(gicd_1bpi(GICD_ICPENDR_OFF, id), 1u << (id % 32u)); }
// Int_config[1] of the interrupt (1 = edge, 0 = level). ICFGRn: 2 bits per ID.
static inline uint32_t gic_icfgr_edge(unsigned int id)
{
  uint32_t r = rd32(GICD_BASE + GICD_ICFGR_OFF + (unsigned long)(id / 16u) * 4UL);
  return (r >> (2u * (id % 16u) + 1u)) & 1u;
}
// Poll the ISPENDR bit until it equals want; returns 1 on success within
// max_reads reads, 0 otherwise. Never writes the GIC.
static inline int gic_wait(unsigned int id, uint32_t want, uint32_t max_reads)
{
  uint32_t n;
  for (n = 0; n < max_reads; n++)
    if (gic_pend(id) == want) return 1;
  return 0;
}
// Read the bit max_reads times; returns 1 only if every read equals want.
static inline int gic_stays(unsigned int id, uint32_t want, uint32_t reads)
{
  uint32_t n;
  for (n = 0; n < reads; n++)
    if (gic_pend(id) != want) return 0;
  return 1;
}

// ---- CMSDK APB Timer (DDI0479D Table 4-4, spec 5.4.1) ---------------------------
#define T_CTRL      0x000UL
#define T_VALUE     0x004UL
#define T_RELOAD    0x008UL
#define T_INT       0x00CUL     // INTSTATUS (read) / INTCLEAR (write 1)
#define T_EN        0x1u
#define T_SELEXTEN  0x2u
#define T_SELEXTCLK 0x4u
#define T_IRQEN     0x8u
#define T_BASE(i)   ((i) ? TIMER1_BASE : TIMER0_BASE)   // no CMSDK_TIMER1 macro (S11)
#define T_NAME(i)   ((i) ? "TIMER1" : "TIMER0")
#define T_SPI(i)    (71u + (unsigned)(i))
static inline uint32_t t_rd(int i, unsigned long off) { return rd32(T_BASE(i) + off); }
static inline void t_wr(int i, unsigned long off, uint32_t v) { wr32(T_BASE(i) + off, v); }
static inline void t_stop(int i) { t_wr(i, T_CTRL, 0u); t_wr(i, T_INT, 1u); }

// ---- CMSDK Dual Timer (DDI0479D Table 4-9/4-10, spec 5.10/5.10.1) ---------------
// Instance index i: 0 = Timer 1 (base+0x00), 1 = Timer 2 (base+0x20).
#define DT_LOAD     0x000UL
#define DT_VALUE    0x004UL
#define DT_CTRL     0x008UL
#define DT_INTCLR   0x00CUL
#define DT_RIS      0x010UL
#define DT_MIS      0x014UL
#define DT_BGLOAD   0x018UL
#define DT_ITCR     0xF00UL
#define DT_ITOP     0xF04UL
#define DT_ENABLE   0x80u
#define DT_MODE     0x40u       // 1 = periodic, 0 = free-running
#define DT_INTEN    0x20u
#define DT_PRE16    0x04u       // PRESCALE=01
#define DT_PRE256   0x08u       // PRESCALE=10 (11 is UNDEFINED: never written)
#define DT_SIZE32   0x02u
#define DT_ONESHOT  0x01u
#define DT_CTRL_RST 0x20u
#define DT_NAME(i)  ((i) ? "TIMER2" : "TIMER1")
#define DT_SPI(i)   (73u + (unsigned)(i))
#define DT_SPI_C    75u
static inline unsigned long dt_a(int i, unsigned long off)
{ return DUALTIMER_BASE + ((i) ? 0x20UL : 0UL) + off; }
static inline uint32_t dt_rd(int i, unsigned long off) { return rd32(dt_a(i, off)); }
static inline void dt_wr(int i, unsigned long off, uint32_t v) { wr32(dt_a(i, off), v); }
static inline void dt_stop(int i) { dt_wr(i, DT_CTRL, DT_CTRL_RST); dt_wr(i, DT_INTCLR, 1u); }

// ---- PCLK reference counter on TIMER0 (dual-timer tests only) ---------------------
// TIMER0 counts PCLK (SELEXTCLK=0, spec 5.4.3), so it is a cycle reference.
static inline void ref_start(void)
{
  t_wr(0, T_CTRL, 0u);
  t_wr(0, T_INT, 1u);
  t_wr(0, T_RELOAD, 0xFFFFFFFFu);
  t_wr(0, T_VALUE, 0xFFFFFFFFu);
  t_wr(0, T_CTRL, T_EN);
}
static inline uint32_t ref_now(void) { return 0xFFFFFFFFu - t_rd(0, T_VALUE); }
static inline void ref_wait(uint32_t n)
{
  uint32_t t0 = ref_now(), it = 0;
  while ((uint32_t)(ref_now() - t0) < n && it++ < n) { }
}
static inline void ref_stop(void)
{
  t_wr(0, T_CTRL, 0u);
  t_wr(0, T_INT, 1u);
  t_wr(0, T_VALUE, 0u);
  t_wr(0, T_RELOAD, 0u);
}

// ---- checks / result ------------------------------------------------------------
static inline int ck(const char *v, const char *inst, const char *what, uint32_t exp, uint32_t got)
{
  if (exp != got) {
    printf("[%s] %s FAIL %s: exp 0x%x got 0x%x\n", v, inst, what, (unsigned)exp, (unsigned)got);
    return 1;
  }
  return 0;
}
static inline int ck_true(const char *v, const char *inst, const char *what, int cond)
{
  if (!cond) { printf("[%s] %s FAIL %s\n", v, inst, what); return 1; }
  return 0;
}

#endif // TMR_COMMON_H
