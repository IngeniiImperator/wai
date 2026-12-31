#---------------------------------------------------------------------------------
# Clear the implicit built in rules
#---------------------------------------------------------------------------------
.SUFFIXES:
#---------------------------------------------------------------------------------
ifeq ($(strip $(DEVKITPPC)),)
$(error "Please set DEVKITPPC in your environment. export DEVKITPPC=<path to>devkitPPC")
endif

include $(DEVKITPPC)/wii_rules

#---------------------------------------------------------------------------------
# TARGET is the name of the output
# BUILD is the directory where object files & intermediate files will be placed
# SOURCES is a list of directories containing source code
# INCLUDES is a list of directories containing extra header files
#---------------------------------------------------------------------------------
# "make DECK_SELFTEST=1" builds wiillama-selftest.dol in its own directory and leaves the normal build alone.
ifeq ($(strip $(DECK_SELFTEST)),1)
TARGET		:=	wiillama-selftest
BUILD		:=	build_selftest
SELFTEST	:=	-DDECK_SELFTEST=1
else
TARGET		:=	wiillama
BUILD		:=	build
SELFTEST	:=
endif
SOURCES		:=	source
DATA		:=	data
INCLUDES	:=

#---------------------------------------------------------------------------------
# options for code generation
#---------------------------------------------------------------------------------

CFLAGS	= -g -O3 -ffast-math -Wall $(SELFTEST) $(MACHDEP) $(INCLUDE)
CXXFLAGS	=	$(CFLAGS)

# --wrap=IOS_Open / IOS_Close: audio_mic.c tracks libogc's /dev/usb/ven descriptor, which libogc has no accessor for.
LDFLAGS	=	-g $(MACHDEP) -Wl,-Map,$(notdir $@).map -Wl,--wrap=IOS_Open -Wl,--wrap=IOS_Close

#---------------------------------------------------------------------------------
# any extra libraries we wish to link with the project
#---------------------------------------------------------------------------------
LIBS	:=	-lfat -lwiikeyboard -lwiiuse -lbte -logc -lm

#---------------------------------------------------------------------------------
# list of directories containing libraries, this must be the top level containing
# include and lib
#---------------------------------------------------------------------------------
LIBDIRS	:=

#---------------------------------------------------------------------------------
# no real need to edit anything past this point unless you need to add additional
# rules for different file extensions
#---------------------------------------------------------------------------------
ifneq ($(BUILD),$(notdir $(CURDIR)))
#---------------------------------------------------------------------------------

export OUTPUT	:=	$(CURDIR)/$(TARGET)

# Shared code compiled from its own directory (see the explicit rules at the end)
export NEEDLE_DIR	:=	$(abspath $(CURDIR)/../../cactus/wii-needle/source)
export MESH_DIR		:=	$(abspath $(CURDIR)/../../wii-mesh-worker)
export WIIETH_DIR	:=	$(abspath $(CURDIR)/../../wii-eth)
export NAND_DIR		:=	$(abspath $(CURDIR)/../../nand-archive/source)

export VPATH	:=	$(foreach dir,$(SOURCES),$(CURDIR)/$(dir)) \
					$(foreach dir,$(DATA),$(CURDIR)/$(dir)) \
					$(NAND_DIR)

export DEPSDIR	:=	$(CURDIR)/$(BUILD)

#---------------------------------------------------------------------------------
# automatically build a list of object files for our project
#---------------------------------------------------------------------------------
CFILES		:=	$(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.c)))
CPPFILES	:=	$(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.cpp)))
sFILES		:=	$(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.s)))
SFILES		:=	$(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.S)))
BINFILES	:=	$(foreach dir,$(DATA),$(notdir $(wildcard $(dir)/*.*)))

#---------------------------------------------------------------------------------
# use CXX for linking C++ projects, CC for standard C
#---------------------------------------------------------------------------------
ifeq ($(strip $(CPPFILES)),)
	export LD	:=	$(CC)
else
	export LD	:=	$(CXX)
endif

export OFILES_BIN	:=	$(addsuffix .o,$(BINFILES))
export OFILES_SOURCES := $(CPPFILES:.cpp=.o) $(CFILES:.c=.o) $(sFILES:.s=.o) $(SFILES:.S=.o)
export OFILES_SHARED := needle.o needle_matmul_ps.o mesh_net.o nand_archive.o
export OFILES := $(OFILES_BIN) $(OFILES_SOURCES) $(OFILES_SHARED)

export HFILES := $(addsuffix .h,$(subst .,_,$(BINFILES)))

#---------------------------------------------------------------------------------
# build a list of include paths
#---------------------------------------------------------------------------------
export INCLUDE	:=	$(foreach dir,$(INCLUDES), -iquote $(CURDIR)/$(dir)) \
					$(foreach dir,$(LIBDIRS),-I$(dir)/include) \
					-I$(CURDIR)/$(BUILD) \
					-iquote $(NEEDLE_DIR) -iquote $(NAND_DIR) -I$(MESH_DIR)/include -I$(WIIETH_DIR)/include \
					-I$(LIBOGC_INC)

#---------------------------------------------------------------------------------
# build a list of library paths
#---------------------------------------------------------------------------------
export LIBPATHS	:= -L$(LIBOGC_LIB) $(foreach dir,$(LIBDIRS),-L$(dir)/lib)

export OUTPUT	:=	$(CURDIR)/$(TARGET)
.PHONY: $(BUILD) clean

#---------------------------------------------------------------------------------
$(BUILD):
	@[ -d $@ ] || mkdir -p $@
	@$(MAKE) --no-print-directory -C $(BUILD) -f $(CURDIR)/Makefile

#---------------------------------------------------------------------------------
clean:
	@echo clean ...
	@rm -fr $(BUILD) $(OUTPUT).elf $(OUTPUT).dol

#---------------------------------------------------------------------------------
run:
	wiiload $(TARGET).dol


#---------------------------------------------------------------------------------
else

DEPENDS	:=	$(OFILES:.o=.d)

#---------------------------------------------------------------------------------
# main targets
#---------------------------------------------------------------------------------
$(OUTPUT).dol: $(OUTPUT).elf
$(OUTPUT).elf: $(OFILES) $(WIIETH_DIR)/lib/libwiieth.a

$(OFILES_SOURCES) : $(HFILES)

#---------------------------------------------------------------------------------
# Needle v1 and the mesh socket layer. Needle's kernels share names with wiillama's own matmul_ps.S, so both Needle
# objects get an ndl_ prefix. Needle was validated without -ffast-math and has to stay that way.
#---------------------------------------------------------------------------------
NDL_RENAME	:=	$(foreach f,matmul_q8_ps matmul_q8_ps_x4 matmul_q4_ps matmul_q4_ps_x4 att_dot_ps att_mix_ps,-D$(f)=ndl_$(f))

needle.o needle_rt.o: CFLAGS := $(filter-out -ffast-math,$(CFLAGS)) -std=gnu99
needle.o: CPPFLAGS += $(NDL_RENAME)

needle.o: $(NEEDLE_DIR)/needle.c
	@echo $(notdir $<)
	$(SILENTCMD)$(CC) -MMD -MP -MF $(DEPSDIR)/$(@:.o=.d) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

needle_matmul_ps.o: $(NEEDLE_DIR)/matmul_ps.S
	@echo needle/$(notdir $<)
	$(SILENTCMD)$(CC) -MMD -MP -MF $(DEPSDIR)/$(@:.o=.d) -x assembler-with-cpp $(NDL_RENAME) $(ASFLAGS) -c $< -o $@

mesh_net.o: $(MESH_DIR)/source/mesh_net.c
	@echo $(notdir $<)
	$(SILENTCMD)$(CC) -MMD -MP -MF $(DEPSDIR)/$(@:.o=.d) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

nand_archive.o: $(NAND_DIR)/nand_archive.c
	@echo nand-archive/$(notdir $<)
	$(SILENTCMD)$(CC) -MMD -MP -MF $(DEPSDIR)/$(@:.o=.d) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

#---------------------------------------------------------------------------------
# This rule links in binary data with the .jpg extension
#---------------------------------------------------------------------------------
%.jpg.o	%_jpg.h :	%.jpg
#---------------------------------------------------------------------------------
	@echo $(notdir $<)
	$(bin2o)

%.bin.o	%_bin.h :	%.bin
	@echo $(notdir $<)
	$(bin2o)

-include $(DEPENDS)

#---------------------------------------------------------------------------------
endif
#---------------------------------------------------------------------------------
