##------------------------------------------------------------------------------
## Purpose : C test Makefile for rtc_warm_reset_tests
##
## Targets vplan item(s) MEGASOC-RTC-007.
## Written 2026-11-25 (RTC Phase 3); rewritten 2026-11-25 evening to TRM 2.3.1 (expected FAIL until G-RTC-1).
## Structure copied from wdog_irq_handler_tests. Shared helpers: rtc_common.h.
## Two boots (POR -> SWRESET), SIM_FAST_RTC build; the simulation must allow main() re-entry.
##
## Sweepable knobs (pass on the make command line):
##   TEST_VERBOSITY=1   verbose per-access prints
##------------------------------------------------------------------------------

TEST_PATH       := $(CURDIR)
TEST_ID         := $(notdir $(TEST_PATH))

export TEST_PATH
export TEST_ID

ifeq ($(TEST_VERBOSITY), 1)
  GLOBAL_TESTDEFINES  := -DTEST_VERBOSITY_HIGH
endif

APP_TESTDEFINES     :=

APP_SCAT := default
APP_LD_FLAGS :=
APP_AS_FLAGS := -DMASTER_CPU_REF=0x0 -DMASTER_CLUS_REF=0x0 -DTTBR0_BASE=0x02100000 -DVBAR_ADDR=0x02000000
APP_AS_INC_DIR :=
APP_C_FLAGS := $(APP_TESTDEFINES) $(GLOBAL_TESTDEFINES) -DTTBR0_BASE=0x02100000
APP_C_INC_DIR := $(TEST_PATH)
APP_SRC := rtc_warm_reset_tests.c

export APP_SRC
export APP_C_FLAGS
export APP_C_INC_DIR
export APP_AS_FLAGS
export APP_AS_INC_DIR
export APP_LD_FLAGS
export APP_SCAT

include $(SOCLABS_MEGASOC_TECH_DIR)/software/lib/common/Makefile.sim
