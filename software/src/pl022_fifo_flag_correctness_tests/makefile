# makefile — pl022_fifo_flag_correctness_tests
# MegaSoC PL022 SPI FIFO flag correctness integration test (MEGASOC-CONN-019)
# Follows the standard megasoc_tech/software build infrastructure.

TEST_PATH := $(CURDIR)
TEST_ID   := $(notdir $(TEST_PATH))
export TEST_PATH
export TEST_ID

# Optional verbosity knob (pass TEST_VERBOSITY=1 on command line to enable
# per-access diagnostic printf output in the test).
ifeq ($(TEST_VERBOSITY), 1)
  GLOBAL_TESTDEFINES := -DTEST_VERBOSITY_HIGH
endif

APP_TESTDEFINES  :=
APP_SCAT         := default
APP_LD_FLAGS     :=

# Linker/assembler flags: keep MMU base and VBAR consistent with other tests.
APP_AS_FLAGS := \
  -DMASTER_CPU_REF=0x0  \
  -DMASTER_CLUS_REF=0x0 \
  -DTTBR0_BASE=0x02100000 \
  -DVBAR_ADDR=0x02000000

APP_AS_INC_DIR :=

APP_C_FLAGS := \
  $(APP_TESTDEFINES)     \
  $(GLOBAL_TESTDEFINES)  \
  -DTTBR0_BASE=0x02100000

APP_C_INC_DIR := $(TEST_PATH)

APP_SRC := pl022_fifo_flag_correctness_tests.c
export APP_SRC

include $(SOCLABS_MEGASOC_TECH_DIR)/software/lib/common/Makefile.sim
