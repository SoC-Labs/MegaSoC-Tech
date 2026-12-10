##------------------------------------------------------------------------------
## Purpose : C test Makefile for timer_data_integrity_tests
##
## Targets vplan item(s) MEGASOC-TIMER-006.
## Written 2026-11-23 (Timer + Dual-Timer 8-path close-out, Phase 4).
## Structure follows the existing MegaSoC software tests
## (timer_selext_characterize_tests). Shared helpers: tmr_common.h.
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
APP_SRC := timer_data_integrity_tests.c

export APP_SRC
export APP_C_FLAGS
export APP_C_INC_DIR
export APP_AS_FLAGS
export APP_AS_INC_DIR
export APP_LD_FLAGS
export APP_SCAT

include $(SOCLABS_MEGASOC_TECH_DIR)/software/lib/common/Makefile.sim
