##------------------------------------------------------------------------------
## Purpose : C test Makefile for rtc_cdc_tests (tc_rtc_cdc)
##
## Targets vplan item MEGASOC-CRP-008 (rtc_rt_clk_domain). See the .c file's
## own header for why this is a separate binary from
## rtc_fast_speedup_probe.c (RTCCR write-once conflict) and why this test
## REQUIRES SIM_FAST_RTC=yes at compile time (megasoc_spec.md SS5.9) --
## without it, this test's own real-CLK1HZ wait would take on the order of
## hours of wall-clock (see verif/reports/megasoc/
## gic_and_uart_boundary_read_hangs.md SS3).
##
## Run with (from repo root, normal MegaSoC env sourced):
##   make compile SIMULATOR=vcs SIM_FAST_RTC=yes SIM_TOP_DIR=$(pwd)/simulate/sim_fast_rtc
##   make run_vcs TESTNAME=rtc_cdc_tests SIM_FAST_RTC=yes \
##        SIM_TOP_DIR=$(pwd)/simulate/sim_fast_rtc VCS_SIM_OPTION="+vcs+flush+log"
## (SIM_TOP_DIR isolates this build from the shared default
## simulate/sim/build used by every other regression test, so this test's
## required SIM_FAST_RTC RTL compile-time define never silently changes
## default regression behavior elsewhere -- same isolation pattern already
## used by this project's simulate/sim_crc_verify and
## simulate/sim_gic400_debug special builds.)
##
## Sweepable knobs (pass on the make command line):
##   TEST_VERBOSITY=1   verbose per-sample prints (post-capture only)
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
APP_SRC := rtc_cdc_tests.c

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
