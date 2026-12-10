##------------------------------------------------------------------------------
## Purpose : C test Makefile for rtc_rtccr_write_once_tests
##           (tc_rtc_rtccr_write_once)
##
## Targets vplan item MEGASOC-RTC-003 (TRM single-START sequence, DDI0224C 3.3.4;
## rewritten 2026-11-25 evening, cg_rtc_control.cp_rtccr RTCCOV:RTCCR markers).
## REQUIRES SIM_FAST_RTC=yes at compile time (one CLK1HZ tick = 2^15 PCLK).
##
## Run with (from repo root, normal MegaSoC env sourced):
##   make compile SIMULATOR=vcs SIM_FAST_RTC=yes SIM_TOP_DIR=$(pwd)/simulate/sim_rtc
##   make run_vcs TESTNAME=rtc_rtccr_write_once_tests SIM_FAST_RTC=yes \
##        SIM_TOP_DIR=$(pwd)/simulate/sim_rtc VCS_SIM_OPTION="+vcs+flush+log"
##
## Sweepable knobs (C defines, see the .c header): RTC_TICK, RTC_SAMPLE_DIV,
## RTC_LAG_SLACK; on the make command line:
##   TEST_VERBOSITY=1   verbose per-access prints
##------------------------------------------------------------------------------

TEST_PATH       := $(CURDIR)
TEST_ID         := $(notdir $(TEST_PATH))

export TEST_PATH
export TEST_ID

#############################################################################
#### Variables globally applied for all images                         ######
#############################################################################

ifeq ($(TEST_VERBOSITY), 1)
  GLOBAL_TESTDEFINES  := -DTEST_VERBOSITY_HIGH
endif

#############################################################################
############# Variables necessary for compiling image for Cortex A53 ########
#############################################################################

APP_TESTDEFINES     :=

APP_SCAT := default
APP_LD_FLAGS :=
APP_AS_FLAGS := -DMASTER_CPU_REF=0x0 -DMASTER_CLUS_REF=0x0 -DTTBR0_BASE=0x02100000 -DVBAR_ADDR=0x02000000
APP_AS_INC_DIR :=
APP_C_FLAGS := $(APP_TESTDEFINES) $(GLOBAL_TESTDEFINES) -DTTBR0_BASE=0x02100000
APP_C_INC_DIR := $(TEST_PATH)
APP_SRC := rtc_rtccr_write_once_tests.c

export APP_SRC
export APP_C_FLAGS
export APP_C_INC_DIR
export APP_AS_FLAGS
export APP_AS_INC_DIR
export APP_LD_FLAGS
export APP_SCAT

###############################################################################
###############################################################################
###############################################################################

include $(SOCLABS_MEGASOC_TECH_DIR)/software/lib/common/Makefile.sim
