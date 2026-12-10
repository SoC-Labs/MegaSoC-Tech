##------------------------------------------------------------------------------
## Purpose : C test Makefile for rtc_match_alarm_tests
##           (tc_rtc_match_alarm_cycle)
##
## Targets vplan item MEGASOC-RTC-001 (pl031_match_alarm_interrupt_cycle, P0).
## REQUIRES SIM_FAST_RTC=yes at compile time (see the .c file's own header
## for why) -- same isolation pattern already used by rtc_cdc_tests.
##
## Run with (from repo root, normal MegaSoC env sourced):
##   make compile SIMULATOR=vcs SIM_FAST_RTC=yes SIM_TOP_DIR=$(pwd)/simulate/sim_fast_rtc
##   make run_vcs TESTNAME=rtc_match_alarm_tests SIM_FAST_RTC=yes \
##        SIM_TOP_DIR=$(pwd)/simulate/sim_fast_rtc VCS_SIM_OPTION="+vcs+flush+log"
##
## Sweepable knobs (pass on the make command line):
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
APP_SRC := rtc_match_alarm_tests.c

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
