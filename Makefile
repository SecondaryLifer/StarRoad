#---------------------------------------------------------------------------------
# SMRPG 3DS port -- top-level (host) orchestration.
#
# Coordinates three phases:
#   1. Host-side asset extraction (Python venv): stages romfs/smrpg.sfc.
#   2. Cross-compile (Makefile.devkit). Runs natively if devkitPro is on the
#      host PATH; otherwise re-invokes itself inside the devkitpro/devkitarm
#      Docker container.
#   3. CIA packaging (host-side, needs makerom + bannertool from AUR:
#      paru -S projectctr-makerom-bin bannertool-git).
#
# Targets:
#   make            # full build: extract + cross-compile + cia
#   make STUB_CORE=1  # same, but link the test-pattern stub core
#                     # (tools/azahar/stubcore) instead of source/core
#   make 3dsx       # just the .3dsx (skip .cia)
#   make cia        # package .cia (assumes .elf and .smdh exist)
#   make assets     # re-extract assets only
#   make transpile  # legacy: regenerate C from disassembly (not linked)
#   make clean      # remove all build artefacts
#---------------------------------------------------------------------------------

TOPDIR    := $(CURDIR)
TARGET    := SuperMarioRPG
PYTHON    := $(TOPDIR)/.venv/bin/python
ROM       := $(TOPDIR)/user/smrpg.sfc
ROMFS_DIR := $(TOPDIR)/romfs
GENDIR    := $(TOPDIR)/source/game/generated
DISASM    := $(TOPDIR)/third_party/disassembly

# M1m bulk-transpile target: BFS the call graph from the SMRPG reset
# vector through the main 65c816 disassembly file. This emits all ~2,500
# routines reachable from boot into one big smrpg_generated.c so the 3DS
# build's `smrpg_first_generated_function` actually executes translated
# boot code instead of the M0 no-op stub.
TRANSPILE_ASM        := $(DISASM)/SMRPG/Routine_Macros_SMRPG.asm
TRANSPILE_ENTRY      := CODE_C07F90

#---------------------------------------------------------------------------------
# CIA pipeline (host)
#---------------------------------------------------------------------------------
RSF        := $(TOPDIR)/cia/SuperMarioRPG.rsf
BANNER_PNG := $(TOPDIR)/build/banner.png
BANNER_WAV := $(TOPDIR)/build/banner.wav
BANNER_BIN := $(TOPDIR)/build/banner.bin

#---------------------------------------------------------------------------------
# Cross-compile dispatch
#---------------------------------------------------------------------------------
DEVKIT_IMAGE := devkitpro/devkitarm:latest
STUB_CORE    ?= 0
NPROC        := $(shell nproc 2>/dev/null || echo 4)

# Decide how to run Makefile.devkit. If arm-none-eabi-gcc is on PATH, run it
# directly. Otherwise wrap it in `docker run` against the official image.
HAS_DEVKIT := $(shell command -v arm-none-eabi-gcc 2>/dev/null)

ifneq ($(HAS_DEVKIT),)
  DEVKIT_INVOKE := $(MAKE) -f Makefile.devkit STUB_CORE=$(STUB_CORE) EXTRA_CFLAGS="$(EXTRA_CFLAGS)"
else
  # Pass host UID/GID so build artefacts end up owned by the user, not root.
  DEVKIT_INVOKE := docker run --rm \
      --user $(shell id -u):$(shell id -g) \
      -v "$(TOPDIR)":/work -w /work \
      -e HOME=/tmp \
      $(DEVKIT_IMAGE) \
      bash -c 'export PATH=$$DEVKITARM/bin:$$PATH && make -j$(NPROC) -f Makefile.devkit STUB_CORE=$(STUB_CORE) EXTRA_CFLAGS="$(EXTRA_CFLAGS)"'
endif

.PHONY: all 3dsx cia assets transpile xcompile clean

all: assets xcompile cia

3dsx: assets xcompile

assets:
	@echo "[extract] $(ROM) -> $(ROMFS_DIR)"
	@$(PYTHON) -m tools.extract_rom --rom $(ROM) --out $(ROMFS_DIR)

transpile:
	@if [ ! -f "$(TRANSPILE_ASM)" ]; then \
	    echo "error: $(TRANSPILE_ASM) not found. Run 'git submodule update --init'." 1>&2; \
	    exit 1; \
	fi
	@echo "[transpile] bulk: $(TRANSPILE_ENTRY) from $(TRANSPILE_ASM) -> $(GENDIR)"
	@$(PYTHON) -m tools.transpile_65c816 \
	    --asm $(TRANSPILE_ASM) \
	    --bulk $(TRANSPILE_ENTRY) \
	    --out-dir $(GENDIR)

xcompile:
	@echo "[xcompile] $(if $(HAS_DEVKIT),host devkitPro,Docker $(DEVKIT_IMAGE))"
	@$(DEVKIT_INVOKE)

# .elf and .smdh are side-effects of the xcompile target. Declaring them
# here makes the .cia rule's file-level prerequisites work under parallel
# make (-j) -- otherwise makerom can be scheduled before xcompile completes.
$(TARGET).elf $(TARGET).smdh: xcompile ;

cia: $(TARGET).cia

# Grouped target (&:) -- both files come from ONE invocation, so make won't
# schedule the recipe twice under -j (would race on the same output files).
$(BANNER_PNG) $(BANNER_WAV) &: tools/make_banner_assets.py
	@mkdir -p $(TOPDIR)/build
	@echo "[banner] generate placeholder PNG + WAV"
	@$(PYTHON) tools/make_banner_assets.py \
	    --out-png $(BANNER_PNG) --out-wav $(BANNER_WAV)

$(BANNER_BIN): $(BANNER_PNG) $(BANNER_WAV)
	@command -v bannertool >/dev/null || { \
	    echo "error: bannertool not on PATH."; \
	    echo "Install via: paru -S bannertool-git"; \
	    exit 1; }
	@echo "[bannertool] -> $(BANNER_BIN)"
	@bannertool makebanner -i $(BANNER_PNG) -a $(BANNER_WAV) -o $(BANNER_BIN)

$(TARGET).cia: $(TARGET).elf $(TARGET).smdh $(BANNER_BIN) $(RSF)
	@command -v makerom >/dev/null || { \
	    echo "error: makerom not on PATH."; \
	    echo "Install via: paru -S projectctr-makerom-bin"; \
	    exit 1; }
	@echo "[makerom] -> $@"
	@makerom -f cia -o $@ -elf $(TARGET).elf -rsf $(RSF) \
	    -major 0 -minor 0 -micro 0 \
	    -icon $(TARGET).smdh -banner $(BANNER_BIN)

clean:
	@echo "[clean]"
	@if [ -n "$(HAS_DEVKIT)" ]; then \
	    $(MAKE) -f Makefile.devkit clean; \
	else \
	    rm -fr build $(TARGET).3dsx $(TARGET).smdh $(TARGET).elf; \
	fi
	@rm -f $(TARGET).cia
	@rm -f $(ROMFS_DIR)/snes_header.bin
	@rm -f $(GENDIR)/smrpg_generated.c $(GENDIR)/smrpg_generated.h
