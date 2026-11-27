#---------------------------------------------------------------------------------
# Super Mario War - Nintendo DS port
#---------------------------------------------------------------------------------
.SUFFIXES:

ifeq ($(strip $(DEVKITARM)),)
$(error "Please set DEVKITARM in your environment. export DEVKITARM=<path to>devkitARM")
endif

include $(DEVKITARM)/ds_rules

TARGET		:=	smwds+
BUILD		:=	build
SOURCES		:=	ds \
			source/common source/common/gfx source/common/map source/common/ui \
			source/smw source/smw/menu source/smw/menu/options source/smw/menu/network \
			source/smw/objects/blocks source/smw/objects/moving source/smw/objects/overmap \
			source/smw/player_components source/smw/ui source/smw/network
INCLUDES	:=	ds source/common source/smw source/common_netplay
NITRODATA	:=	nitrofiles

GAME_TITLE	:=	Super Mario War DS+
GAME_SUBTITLE1	:=	Port of Super Mario War 2.0
GAME_SUBTITLE2	:=	smwstuff.net
GAME_ICON	=	$(TOPDIR)/icon.bmp

#---------------------------------------------------------------------------------
ARCH	:=	-march=armv5te -mtune=arm946e-s -mthumb

CFLAGS	:=	-g -Wall -Wno-unused -Wno-sign-compare -Wno-write-strings -Os \
		-ffunction-sections -fdata-sections $(ARCH)

CFLAGS	+=	$(INCLUDE) -DARM9 -D__NDS__ -DNETWORK_DISABLED -DNDEBUG
CXXFLAGS	:= $(CFLAGS) -fno-rtti -fexceptions -std=gnu++17 -Wno-reorder -Wno-misleading-indentation

ASFLAGS	:=	-g $(ARCH)
LDFLAGS	=	-specs=ds_arm9.specs -g $(ARCH) -Wl,--gc-sections -Wl,-Map,$(notdir $*.map)

LIBS	:= 	-lmm9 -lfilesystem -lfat -lnds9 -lz

LIBDIRS	:=	$(LIBNDS) $(PORTLIBS)

#---------------------------------------------------------------------------------
ifneq ($(BUILD),$(notdir $(CURDIR)))
#---------------------------------------------------------------------------------
export TOPDIR	:=	$(CURDIR)
export OUTPUT	:=	$(CURDIR)/$(TARGET)
export VPATH	:=	$(foreach dir,$(SOURCES),$(CURDIR)/$(dir))
export DEPSDIR	:=	$(CURDIR)/$(BUILD)

ifneq ($(strip $(NITRODATA)),)
	export NITRO_FILES	:=	$(CURDIR)/$(NITRODATA)
endif

CFILES		:=	$(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.c)))
CPPFILES	:=	$(filter-out savepng.cpp MenuTemplate.cpp leveleditor.cpp worldeditor.cpp, \
			$(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.cpp))))
SFILES		:=	$(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.s)))

export LD	:=	$(CXX)
export OFILES	:=	$(CPPFILES:.cpp=.o) $(CFILES:.c=.o) $(SFILES:.s=.o)

export INCLUDE	:=	$(foreach dir,$(INCLUDES),-I$(CURDIR)/$(dir)) \
			$(foreach dir,$(LIBDIRS),-I$(dir)/include) \
			-I$(CURDIR)/$(BUILD)

export LIBPATHS	:=	$(foreach dir,$(LIBDIRS),-L$(dir)/lib)

.PHONY: $(BUILD) clean

$(BUILD):
	@[ -d $@ ] || mkdir -p $@
	@$(MAKE) --no-print-directory -C $(BUILD) -f $(CURDIR)/Makefile

clean:
	@echo clean ...
	@rm -fr $(BUILD) $(TARGET).elf $(TARGET).nds

#---------------------------------------------------------------------------------
else

# (the standard devkitPro header: a game code other than "####" makes
# emulators treat the card as a retail one and NitroFS reads fail)
$(OUTPUT).nds	: 	$(OUTPUT).elf

$(OUTPUT).elf	:	$(OFILES)

-include $(DEPSDIR)/*.d

endif

# hot paths: optimise for speed, ARM code
ds_video.o: CFLAGS := $(subst -Os,-O2,$(subst -mthumb,-marm,$(CFLAGS)))
ds_video.o: CXXFLAGS := $(subst -Os,-O2,$(subst -mthumb,-marm,$(CXXFLAGS))) -fno-tree-loop-distribute-patterns

