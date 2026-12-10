##------------------------------------------------------------------------------
## Purpose : C test Makefile for pl022_pad_moto_tests
##
## Targets vplan item(s) MEGASOC-CONN-008, MEGASOC-PL022-003.
## Structure follows the existing MegaSoC software tests (cmsdk_uart_*_tests).
##
## Sweepable knobs (pass on the make command line, propagated to sub-makes):
##   TEST_VERBOSITY=1   verbose per-access prints
##   PL022_SEED=A5C3    responder seed (hex)
##   PAD_CPS=2 PAD_SCR=7  CONN-008 SCLK setting (T_SCLK = PAD_CPS*(1+PAD_SCR) PCLK)
##   PL022_CLK_P2=1     add the CPSDVSR=254 SCR=255 corner (+~13 ms)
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
ifdef PAD_CPS
  APP_TESTDEFINES += -DPAD_CPS=$(PAD_CPS)u
endif
ifdef PAD_SCR
  APP_TESTDEFINES += -DPAD_SCR=$(PAD_SCR)u
endif
ifdef PL022_CLK_P2
  APP_TESTDEFINES += -DPL022_CLK_P2=$(PL022_CLK_P2)u
endif

APP_SCAT := default
APP_LD_FLAGS :=
APP_AS_FLAGS := -DMASTER_CPU_REF=0x0 -DMASTER_CLUS_REF=0x0 -DTTBR0_BASE=0x02100000 -DVBAR_ADDR=0x02000000
APP_AS_INC_DIR :=
APP_C_FLAGS := $(APP_TESTDEFINES) $(GLOBAL_TESTDEFINES) -DTTBR0_BASE=0x02100000
APP_C_INC_DIR := $(TEST_PATH)
APP_SRC := pl022_pad_moto_tests.c

export APP_SRC
export APP_C_FLAGS
export APP_C_INC_DIR
export APP_AS_FLAGS
export APP_AS_INC_DIR
export APP_LD_FLAGS
export APP_SCAT

include $(SOCLABS_MEGASOC_TECH_DIR)/software/lib/common/Makefile.sim
