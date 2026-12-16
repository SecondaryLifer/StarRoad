# Host-side builds of the SMRPG runtime core (gcc, Linux).
#
#   make -C tools/host            # smrpg_host + all tests
#   make -C tools/host test       # run every test
#
# Binaries land in .cache/ at the repo root.

ROOT    := $(abspath ../..)
CORE    := $(ROOT)/source/core
OUT     := $(ROOT)/.cache
CC      ?= gcc
CFLAGS  ?= -std=c99 -O2 -g -Wall -Wextra
CFLAGS  += -I$(CORE) -I$(ROOT)/source
ifneq ($(wildcard $(ROOT)/source/game/generated/*.c),)
  CFLAGS += -DSMRPG_NATIVE
endif

CORE_BASE := $(CORE)/snes.c $(CORE)/sa1.c $(CORE)/cpu65816.c $(CORE)/ppu.c \
             $(CORE)/apu.c $(CORE)/spc700.c $(CORE)/dsp.c $(CORE)/state.c $(CORE)/ws.c \
             $(CORE)/native.c
CORE_SRC := $(CORE_BASE) $(wildcard $(ROOT)/source/game/generated/*.c)
CORE_HDR := $(wildcard $(CORE)/*.h)

.PHONY: all test clean
all: $(OUT)/smrpg_host $(OUT)/test_cpu $(OUT)/test_ppu $(OUT)/test_apu $(OUT)/test_sa1 $(OUT)/test_gpu_snap $(OUT)/oracle

$(OUT)/smrpg_host: smrpg_host.c $(CORE_SRC) $(CORE_HDR)
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) -DSMRPG_DEBUG_HOOKS -o $@ smrpg_host.c $(CORE_SRC)

$(OUT)/test_cpu: test_cpu.c $(CORE)/cpu65816.c $(CORE)/cpu65816.h $(CORE)/cpu65816_impl.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) -o $@ test_cpu.c $(CORE)/cpu65816.c $(CORE)/native.c

$(OUT)/test_ppu: test_ppu.c $(CORE)/ppu.c $(CORE)/ppu.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) -o $@ test_ppu.c $(CORE)/ppu.c

$(OUT)/test_apu: test_apu.c $(CORE)/apu.c $(CORE)/spc700.c $(CORE)/dsp.c $(CORE_HDR)
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) -o $@ test_apu.c $(CORE)/apu.c $(CORE)/spc700.c $(CORE)/dsp.c

$(OUT)/test_sa1: test_sa1.c $(CORE_BASE) $(CORE_HDR)
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) -UNATIVE -USMRPG_NATIVE -o $@ test_sa1.c $(CORE_BASE)

$(OUT)/test_gpu_snap: test_gpu_snap.c $(CORE_BASE) $(CORE_HDR)
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) -UNATIVE -USMRPG_NATIVE -o $@ test_gpu_snap.c $(CORE_BASE)

$(OUT)/oracle: $(ROOT)/tools/oracle/oracle.c
	@mkdir -p $(OUT)
	$(CC) -O2 -Wall -o $@ $< -ldl

test: $(OUT)/test_cpu $(OUT)/test_ppu $(OUT)/test_apu $(OUT)/test_sa1 $(OUT)/test_gpu_snap
	@test -d $(OUT)/sst || python3 fetch_sst.py $(OUT)/sst
	$(OUT)/test_cpu $(OUT)/sst
	$(OUT)/test_ppu
	$(OUT)/test_apu
	$(OUT)/test_sa1
	$(OUT)/test_gpu_snap

clean:
	rm -f $(OUT)/smrpg_host $(OUT)/test_cpu $(OUT)/test_ppu $(OUT)/test_apu $(OUT)/test_sa1 $(OUT)/test_gpu_snap $(OUT)/oracle
