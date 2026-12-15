#---------------------------------------------------------------------------------
# Star Road (3DS port) -- top-level (host) orchestration.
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
#   make            # full build: extract + native SA-1 AOT + cross-compile + cia
#   make STUB_CORE=1  # same, but link the test-pattern stub core
#                     # (tools/azahar/stubcore) instead of source/core
#   make NO_NATIVE=1  # full build without generated SA-1 AOT C code
#   make 3dsx       # just the .3dsx (skip .cia)
#   make cia        # package .cia (assumes .elf and .smdh exist)
#   make native     # (re)generate source/game/generated/sa1_native.c from the
#                   # disassembly + tools/sa1_hot_pcs.txt (no ROM needed)
#   make assets     # re-extract assets only
#   make transpile  # legacy: regenerate C from disassembly (not linked)
#   make dist       # ROM-free public .3dsx + .cia zip, with translated SA-1
#                   # code (passes check_no_rom.py)
#   make clean      # remove all build artefacts
#---------------------------------------------------------------------------------

TOPDIR    := $(CURDIR)
TARGET    := StarRoad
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
RSF        := $(TOPDIR)/cia/StarRoad.rsf
BANNER_PNG := $(TOPDIR)/assets/banner.png
BANNER_WAV := $(TOPDIR)/assets/banner.wav
BANNER_BIN := $(TOPDIR)/build/banner.bin

#---------------------------------------------------------------------------------
# Cross-compile dispatch
#---------------------------------------------------------------------------------
# What goes into the app's romfs: romfs/ (your ROM, personal builds) or the
# ROM-free placeholder of `make dist`.
ROMFS        ?= romfs
STUB_CORE    ?= 0
NO_NATIVE    ?= 0
NPROC        := $(shell nproc 2>/dev/null || echo 4)

# Decide how to run Makefile.devkit. If arm-none-eabi-gcc is on PATH, run it
# directly. Otherwise wrap it in `docker run` against devkitpro/devkitarm (or
# papermario-3ds-builder:latest when present locally and devkitpro/devkitarm
# is not).
HAS_DEVKIT := $(shell command -v arm-none-eabi-gcc 2>/dev/null)

ifeq ($(HAS_DEVKIT),)
  ifeq ($(origin DEVKIT_IMAGE),undefined)
    DEVKIT_IMAGE := $(shell if docker image inspect devkitpro/devkitarm:latest >/dev/null 2>&1; then \
        echo devkitpro/devkitarm:latest; \
    elif docker image inspect papermario-3ds-builder:latest >/dev/null 2>&1; then \
        echo papermario-3ds-builder:latest; \
    else \
        echo devkitpro/devkitarm:latest; \
    fi)
  endif
endif
DEVKIT_IMAGE ?= devkitpro/devkitarm:latest

ifneq ($(HAS_DEVKIT),)
  DEVKIT_INVOKE := $(MAKE) -f Makefile.devkit STUB_CORE=$(STUB_CORE) ROMFS=$(ROMFS) NO_NATIVE=$(NO_NATIVE) EXTRA_CFLAGS="$(EXTRA_CFLAGS)"
else
  # Pass host UID/GID so build artefacts end up owned by the user, not root.
  DEVKIT_INVOKE := docker run --rm \
      --user $(shell id -u):$(shell id -g) \
      -v "$(TOPDIR)":/work -w /work \
      -e HOME=/tmp \
      $(DEVKIT_IMAGE) \
      bash -c 'export PATH=$$DEVKITPRO/tools/bin:$$DEVKITARM/bin:$$PATH && make -j$(NPROC) -f Makefile.devkit STUB_CORE=$(STUB_CORE) ROMFS=$(ROMFS) NO_NATIVE=$(NO_NATIVE) EXTRA_CFLAGS="$(EXTRA_CFLAGS)"'
endif

#---------------------------------------------------------------------------------
# SA-1 AOT C recompiler (tools/nativize.py)
#---------------------------------------------------------------------------------
PROF_DIR     := $(TOPDIR)/.cache/prof
PROF_BASE    := $(PROF_DIR)/menu_full.txt $(PROF_DIR)/newgame.txt $(PROF_DIR)/attract_full.txt $(PROF_DIR)/attract.txt
PROF_FILES    = $(PROF_BASE) $(wildcard $(PROF_DIR)/heavy.txt)
NATIVE_OUT   := $(GENDIR)/sa1_native.c
NATIVE_ASM   := $(DISASM)/SMRPG/Routine_Macros_SMRPG.asm
# Tracked, ROM-free PC histogram (addresses and execution weights only),
# merged from the .cache/prof/ profiles. sa1_native.c is assembled from the
# public disassembly, so neither the ROM nor .cache/prof/ is needed here.
NATIVE_PCS   := $(TOPDIR)/tools/sa1_hot_pcs.txt
NATIVE_FLAGS ?= --coverage 0.92 --hot-coverage 0.75

ifeq ($(STUB_CORE)_$(NO_NATIVE),0_0)
  NATIVE_PREREQ := native
else
  NATIVE_PREREQ :=
endif

.PHONY: all 3dsx cia assets native prof transpile xcompile clean dist

all: assets $(NATIVE_PREREQ) xcompile cia

3dsx: assets $(NATIVE_PREREQ) xcompile

ifneq ($(filter all 3dsx,$(MAKECMDGOALS))$(if $(MAKECMDGOALS),,all),)
xcompile: assets $(NATIVE_PREREQ)
endif

assets:
	@echo "[extract] $(ROM) -> $(ROMFS_DIR)"
	@$(PYTHON) -m tools.extract_rom --rom $(ROM) --out $(ROMFS_DIR)

native: $(NATIVE_OUT)

$(NATIVE_OUT): $(NATIVE_ASM) $(TOPDIR)/tools/nativize.py $(NATIVE_PCS)
	@if [ ! -f "$(NATIVE_ASM)" ]; then \
	    echo "error: $(NATIVE_ASM) not found. Run 'git submodule update --init'." 1>&2; \
	    exit 1; \
	fi
	@mkdir -p $(GENDIR)
	@echo "[native] disassembly -> $(NATIVE_OUT) ($(NATIVE_FLAGS))"
	@$(PYTHON) $(TOPDIR)/tools/nativize.py --asm $(NATIVE_ASM) --out $(NATIVE_OUT) $(NATIVE_FLAGS) $(NATIVE_PCS)

prof: $(PROF_BASE)

$(PROF_DIR)/menu_full.txt:
	@mkdir -p $(PROF_DIR)
	@$(MAKE) -s -C $(TOPDIR)/tools/host $(TOPDIR)/.cache/smrpg_host
	@echo "[prof] $(ROM) -> $@ (24000 frames)"
	@$(TOPDIR)/.cache/smrpg_host $(ROM) -n 24000 -i $(TOPDIR)/tools/host/inputs/input_menu_full.txt -H $@ -N -q

$(PROF_DIR)/newgame.txt:
	@mkdir -p $(PROF_DIR)
	@$(MAKE) -s -C $(TOPDIR)/tools/host $(TOPDIR)/.cache/smrpg_host
	@echo "[prof] $(ROM) -> $@ (12000 frames)"
	@$(TOPDIR)/.cache/smrpg_host $(ROM) -n 12000 -i $(TOPDIR)/tools/host/inputs/input_newgame.txt -H $@ -N -q

$(PROF_DIR)/attract_full.txt:
	@mkdir -p $(PROF_DIR)
	@$(MAKE) -s -C $(TOPDIR)/tools/host $(TOPDIR)/.cache/smrpg_host
	@echo "[prof] $(ROM) -> $@ (3600 frames)"
	@$(TOPDIR)/.cache/smrpg_host $(ROM) -n 3600 -H $@ -N -q

$(PROF_DIR)/attract.txt:
	@mkdir -p $(PROF_DIR)
	@$(MAKE) -s -C $(TOPDIR)/tools/host $(TOPDIR)/.cache/smrpg_host
	@echo "[prof] $(ROM) -> $@ (frames 2100-2600)"
	@$(TOPDIR)/.cache/smrpg_host $(ROM) -n 2100 -H $(PROF_DIR)/.a2100.txt -N -q
	@$(TOPDIR)/.cache/smrpg_host $(ROM) -n 2600 -H $(PROF_DIR)/.a2600.txt -N -q
	@$(PYTHON) -c 'import sys; a={}; \
[a.__setitem__((l.split()[0],l.split()[1]),int(l.split()[2])) for l in open(sys.argv[1]) if l.strip()]; \
out=open(sys.argv[3],"w"); \
[out.write(f"{p[0]} {p[1]} {int(f[2])-a.get(p,0)} {f[3]}\n") for l in open(sys.argv[2]) if l.strip() for f in [l.split()] for p in [(f[0],f[1])] if int(f[2])>a.get(p,0)]' \
	    $(PROF_DIR)/.a2100.txt $(PROF_DIR)/.a2600.txt $@
	@rm -f $(PROF_DIR)/.a2100.txt $(PROF_DIR)/.a2600.txt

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

# Banner art and jingle are original (tools/make_art.py draws them) and
# live in assets/.
$(BANNER_BIN): $(BANNER_PNG) $(BANNER_WAV)
	@mkdir -p $(TOPDIR)/build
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
	@makerom -f cia -o $@ -elf $(TARGET).elf -rsf $(RSF) -DAPP_ROMFS=./$(ROMFS)/ \
	    -major 0 -minor 2 -micro 3 \
	    -icon $(TARGET).smdh -banner $(BANNER_BIN)

#---------------------------------------------------------------------------------
# Public test build: no ROM inside. Players put their own dump in
# sdmc:/3ds/StarRoad/ (source/platform/romload.c).
#---------------------------------------------------------------------------------
DIST_DIR  := $(TOPDIR)/dist
DIST_NAME ?= StarRoad-0.2.3

dist: native
	@echo "[dist] building ROM-free public distribution"
	@rm -f $(TARGET).3dsx $(TARGET).cia $(TARGET).smdh $(TARGET).elf
	@rm -rf $(DIST_DIR)/romfs && mkdir -p $(DIST_DIR)/romfs
	@echo "Put your own Super Mario RPG (USA) ROM in sdmc:/3ds/StarRoad/" > $(DIST_DIR)/romfs/README.txt
	@$(MAKE) --no-print-directory ROMFS=dist/romfs xcompile
	@$(MAKE) --no-print-directory ROMFS=dist/romfs cia
	@$(PYTHON) tools/check_no_rom.py $(ROM) $(TARGET).elf $(TARGET).3dsx $(TARGET).cia $(DIST_DIR)/romfs $(NATIVE_OUT)
	@rm -rf $(DIST_DIR)/$(DIST_NAME) && mkdir -p $(DIST_DIR)/$(DIST_NAME)
	@cp $(TARGET).cia $(TARGET).3dsx $(DIST_DIR)/$(DIST_NAME)/
	@cp docs/TESTING.md $(DIST_DIR)/$(DIST_NAME)/README.txt
	@cd $(DIST_DIR) && rm -f $(DIST_NAME).zip && zip -qr $(DIST_NAME).zip $(DIST_NAME)
	@rm -f $(TARGET).3dsx $(TARGET).cia $(TARGET).elf   # next plain `make` relinks with your ROM
	@echo "[dist] $(DIST_DIR)/$(DIST_NAME).zip"

clean:
	@echo "[clean]"
	@if [ -n "$(HAS_DEVKIT)" ]; then \
	    $(MAKE) -f Makefile.devkit clean; \
	else \
	    rm -fr build $(TARGET).3dsx $(TARGET).smdh $(TARGET).elf; \
	fi
	@rm -f $(TARGET).cia
	@rm -f $(ROMFS_DIR)/snes_header.bin
	@rm -f $(NATIVE_OUT) $(GENDIR)/smrpg_generated.c $(GENDIR)/smrpg_generated.h
