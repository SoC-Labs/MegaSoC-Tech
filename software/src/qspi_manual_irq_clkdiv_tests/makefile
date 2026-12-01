##------------------------------------------------------------------------------
## Purpose : C test Makefile for qspi_manual_irq_clkdiv_tests
##
## Targets vplan items MEGASOC-REG-011 (STATUS.IRQ_CLR), MEGASOC-IRQ-011
## (QSPI finished interrupt -> GIC SPI 109), MEGASOC-CRP-013 (CLK_DIV 0x01,
## 0x02, 0x00; a write of 0 reads back 1) and MEGASOC-CONN-021 (read half).
## The manual session runs from DRAM with XIP off, so the build uses the
## qspi_dram_exec scatter file. Default (non-LPDDR4) build only.
## Structure follows the existing MegaSoC software tests.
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

APP_SCAT := qspi_dram_exec
APP_LD_FLAGS :=
APP_AS_FLAGS := -DMASTER_CPU_REF=0x0 -DMASTER_CLUS_REF=0x0 -DTTBR0_BASE=0x02100000 -DVBAR_ADDR=0x02000000
APP_AS_INC_DIR :=
APP_C_FLAGS := $(APP_TESTDEFINES) $(GLOBAL_TESTDEFINES) -DTTBR0_BASE=0x02100000
APP_C_INC_DIR := $(TEST_PATH)
APP_SRC := qspi_manual_irq_clkdiv_tests.c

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
