#---------------------------------------------------------------------------------
# SMRPG 3DS port -- M0 build (devkitPro / devkitARM)
#
# Produces:
#   * SuperMarioRPG.3dsx  -- Homebrew Launcher format (Azahar, real 3DS hbl)
#   * SuperMarioRPG.cia   -- installable title (FBI / install to Home Menu)
#---------------------------------------------------------------------------------

ifeq ($(strip $(DEVKITPRO)),)
$(error "Set DEVKITPRO in your environment. See BUILDING.md.")
endif

TOPDIR ?= $(CURDIR)
include $(DEVKITARM)/3ds_rules

TARGET   := SuperMarioRPG
BUILD    := build
SOURCES  := source source/bottomscreen source/game/generated
DATA     := data
INCLUDES := include source/game/generated
ROMFS    := romfs

APP_TITLE       := SMRPG 3DS Port
APP_DESCRIPTION := Native 3DS port of Super Mario RPG (M0 splash)
APP_AUTHOR      := nekomian

ARCH := -march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft

CFLAGS := -g -Wall -O2 -mword-relocations -ffunction-sections $(ARCH)
CFLAGS += $(INCLUDE) -DARM11 -D_3DS

CXXFLAGS := $(CFLAGS) -fno-rtti -fno-exceptions -std=gnu++11
ASFLAGS  := -g $(ARCH)
LDFLAGS   = -specs=3dsx.specs -g $(ARCH) -Wl,-Map,$(notdir $*.map)

LIBS    := -lcitro2d -lcitro3d -lctru -lm
LIBDIRS := $(CTRULIB)

#---------------------------------------------------------------------------------
# Python tooling -- runs on the host before the devkitPro build.
# Expects an active venv at .venv/.
#---------------------------------------------------------------------------------
PYTHON    := $(TOPDIR)/.venv/bin/python
ROM       := $(TOPDIR)/user/smrpg.sfc
ROMFS_DIR := $(TOPDIR)/romfs
GENDIR    := $(TOPDIR)/source/game/generated
DISASM    := $(TOPDIR)/third_party/disassembly

# Hardcoded M0 transpile target: the SPC700 sound-driver entry point, which is
# the first labelled code routine we picked during M0. M1 will iterate over
# the full disassembly automatically.
TRANSPILE_ASM := $(DISASM)/SMRPG/SPC700/Engine.asm

#---------------------------------------------------------------------------------
# CIA pipeline
#---------------------------------------------------------------------------------
RSF        := $(TOPDIR)/cia/SuperMarioRPG.rsf
BANNER_PNG := $(TOPDIR)/build/banner.png
BANNER_WAV := $(TOPDIR)/build/banner.wav
BANNER_BIN := $(TOPDIR)/build/banner.bin

.PHONY: assets transpile cia

assets:
	@echo "[extract] $(ROM) -> $(ROMFS_DIR)"
	@$(PYTHON) -m tools.extract_rom --rom $(ROM) --out $(ROMFS_DIR)

transpile:
	@if [ ! -f "$(TRANSPILE_ASM)" ]; then \
	    echo "error: $(TRANSPILE_ASM) not found. Run 'git submodule update --init'." 1>&2; \
	    exit 1; \
	fi
	@echo "[transpile] $(TRANSPILE_ASM) -> $(GENDIR)"
	@$(PYTHON) -m tools.transpile_65c816 --asm $(TRANSPILE_ASM) --out-dir $(GENDIR)

cia: $(TARGET).cia

$(BANNER_PNG) $(BANNER_WAV): tools/make_banner_assets.py
	@mkdir -p $(TOPDIR)/build
	@echo "[banner] generate placeholder PNG + WAV"
	@$(PYTHON) tools/make_banner_assets.py \
	    --out-png $(BANNER_PNG) --out-wav $(BANNER_WAV)

$(BANNER_BIN): $(BANNER_PNG) $(BANNER_WAV)
	@echo "[bannertool] -> $(BANNER_BIN)"
	@bannertool makebanner -i $(BANNER_PNG) -a $(BANNER_WAV) -o $(BANNER_BIN)

$(TARGET).cia: $(TARGET).elf $(TARGET).smdh $(BANNER_BIN) $(RSF)
	@echo "[makerom] -> $@"
	@makerom -f cia -o $@ -elf $(TARGET).elf -rsf $(RSF) \
	    -major 0 -minor 0 -micro 0 \
	    -icon $(TARGET).smdh -banner $(BANNER_BIN)

#---------------------------------------------------------------------------------
# Standard devkitPro 3DS build below this line.
#---------------------------------------------------------------------------------
ifneq ($(BUILD),$(notdir $(CURDIR)))

export OUTPUT   := $(CURDIR)/$(TARGET)
export TOPDIR   := $(CURDIR)
export VPATH    := $(foreach dir,$(SOURCES),$(CURDIR)/$(dir)) \
                   $(foreach dir,$(DATA),$(CURDIR)/$(dir))
export DEPSDIR  := $(CURDIR)/$(BUILD)

CFILES   := $(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.c)))
CPPFILES := $(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.cpp)))
SFILES   := $(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.s)))

ifeq ($(strip $(CPPFILES)),)
  export LD := $(CC)
else
  export LD := $(CXX)
endif

export OFILES_SOURCES := $(CPPFILES:.cpp=.o) $(CFILES:.c=.o) $(SFILES:.s=.o)
export OFILES         := $(OFILES_SOURCES)

export INCLUDE := $(foreach dir,$(INCLUDES),-I$(CURDIR)/$(dir)) \
                  $(foreach dir,$(LIBDIRS),-I$(dir)/include) \
                  -I$(CURDIR)/$(BUILD)
export LIBPATHS := $(foreach dir,$(LIBDIRS),-L$(dir)/lib)

ifneq ($(ROMFS),)
    export _3DSXFLAGS += --romfs=$(CURDIR)/$(ROMFS)
endif

.PHONY: $(BUILD) clean all pretool

# Default target builds both formats. The .3dsx is produced as a side-effect
# of $(BUILD); the .cia rule above consumes the .elf + .smdh that the inner
# make leaves behind.
all: pretool $(BUILD) $(TARGET).cia

# Run host-side asset extraction + transpilation before the cross-compile.
pretool: assets transpile

$(BUILD):
	@[ -d $@ ] || mkdir -p $@
	@$(MAKE) --no-print-directory -C $(BUILD) -f $(CURDIR)/Makefile

clean:
	@echo clean ...
	@rm -fr $(BUILD) $(TARGET).3dsx $(TARGET).smdh $(TARGET).elf $(TARGET).cia
	@rm -f $(ROMFS_DIR)/snes_header.bin
	@rm -f $(GENDIR)/smrpg_generated.c $(GENDIR)/smrpg_generated.h

else

DEPENDS := $(OFILES:.o=.d)

$(OUTPUT).3dsx	:	$(OUTPUT).elf
$(OUTPUT).elf	:	$(OFILES)

-include $(DEPENDS)

endif
