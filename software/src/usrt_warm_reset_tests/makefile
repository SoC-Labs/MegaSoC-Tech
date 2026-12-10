##------------------------------------------------------------------------------
## Purpose : C test Makefile for usrt_warm_reset_tests
##           (USRT reset path: MEGASOC-USRT-013 (SWRESET+WDOG), MEGASOC-USRT-015 (ch1 pending byte))
##
## USRT 8-path batch B, 2026-11-25. Plusargs: +EXTIO_CH1_STALL_TRIGGER=C3 +EXTIO_CH1_STALL_CYCLES=200000 +EXTIO_CH1_LOG. 4 boots.
## Structure follows existing MegaSoC software tests (batch A usrt_* tests).
##
## Sweepable knobs (pass on the make command line):
##   TEST_VERBOSITY=1   verbose per-check prints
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
APP_SRC := usrt_warm_reset_tests.c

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
