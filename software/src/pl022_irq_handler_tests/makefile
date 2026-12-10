##------------------------------------------------------------------------------
## Purpose : C test Makefile for pl022_irq_handler_tests
##
## Targets vplan item(s) MEGASOC-PL022-009.
## Structure follows the existing MegaSoC software tests (cmsdk_uart_*_tests).
##
## Sweepable knobs (pass on the make command line, propagated to sub-makes):
##   TEST_VERBOSITY=1   verbose per-access prints
##   PL022_SEED=A5C3    responder seed (hex)
##   IRQ_CPS=10 IRQ_SCR=99  SCLK setting (T_SCLK = IRQ_CPS*(1+IRQ_SCR) PCLK)
##   IRQ_WAIT_CYC=3000000   PCLK limit per main-side wait
##------------------------------------------------------------------------------

TEST_PATH       := $(CURDIR)
TEST_ID         := $(notdir $(TEST_PATH))

export TEST_PATH
export TEST_ID

ifeq ($(TEST_VERBOSITY), 1)
  GLOBAL_TESTDEFINES  := -DTEST_VERBOSITY_HIGH
endif

APP_TESTDEFINES     := 
ifdef PL022_SEED
  APP_TESTDEFINES += -DPL022_SEED=0x$(PL022_SEED)u
endif
ifdef IRQ_CPS
  APP_TESTDEFINES += -DIRQ_CPS=$(IRQ_CPS)u
endif
ifdef IRQ_SCR
  APP_TESTDEFINES += -DIRQ_SCR=$(IRQ_SCR)u
endif
ifdef IRQ_WAIT_CYC
  APP_TESTDEFINES += -DIRQ_WAIT_CYC=$(IRQ_WAIT_CYC)u
endif

APP_SCAT := default
APP_LD_FLAGS :=
APP_AS_FLAGS := -DMASTER_CPU_REF=0x0 -DMASTER_CLUS_REF=0x0 -DTTBR0_BASE=0x02100000 -DVBAR_ADDR=0x02000000
APP_AS_INC_DIR :=
APP_C_FLAGS := $(APP_TESTDEFINES) $(GLOBAL_TESTDEFINES) -DTTBR0_BASE=0x02100000
APP_C_INC_DIR := $(TEST_PATH)
APP_SRC := pl022_irq_handler_tests.c

export APP_SRC
export APP_C_FLAGS
export APP_C_INC_DIR
export APP_AS_FLAGS
export APP_AS_INC_DIR
export APP_LD_FLAGS
export APP_SCAT

include $(SOCLABS_MEGASOC_TECH_DIR)/software/lib/common/Makefile.sim
