.SUFFIXES:
ifeq ($(strip $(DEVKITPPC)),)
$(error "Please set DEVKITPPC in your environment. export DEVKITPPC=<path to>devkitPPC")
endif
include $(DEVKITPPC)/wii_rules

TARGET   := wii-mesh-worker
BUILD    := build

ifneq ($(BUILD),$(notdir $(CURDIR)))

export TOPDIR   := $(CURDIR)
export WIIETH   := $(CURDIR)/../wii-eth
export WIIDATA  := $(CURDIR)/../wiillama/wii/data
export OUTPUT   := $(CURDIR)/$(BUILD)/$(TARGET)
export VPATH    := $(CURDIR)/source $(WIIDATA)
export DEPSDIR  := $(CURDIR)/$(BUILD)
export INCLUDE  := -I$(CURDIR)/include -I$(WIIETH)/include -I$(CURDIR)/$(BUILD) -I$(LIBOGC_INC)
export LIBPATHS :=

CFILES   := main.c mesh_net.c mesh_worker.c
SFILES   := matmul_ps.S
BINFILES := model260k.bin

export LD         := $(CC)
export OFILES_BIN := $(addsuffix .o,$(BINFILES))
export OFILES_SRC := $(CFILES:.c=.o) $(SFILES:.S=.o)
export OFILES     := $(OFILES_BIN) $(OFILES_SRC)
export HFILES     := $(addsuffix .h,$(subst .,_,$(BINFILES)))

.PHONY: all host hybrid $(BUILD) clean
all: $(BUILD)

$(BUILD):
	@mkdir -p $(BUILD)
	@$(MAKE) --no-print-directory -C $(BUILD) -f $(CURDIR)/Makefile

host:
	@mkdir -p $(BUILD)
	gcc -std=c11 -O2 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
		-Iinclude source/main.c source/mesh_net.c source/mesh_worker.c \
		-o $(BUILD)/wii-mesh-worker-host -lm

hybrid:
	@mkdir -p $(BUILD)
	gcc -std=c11 -O2 -g -Wall -Wextra -Werror \
		-Iinclude source/hybrid_runner.c source/mesh_net.c source/mesh_worker.c \
		-o $(BUILD)/wii-mesh-hybrid-runner -lm

clean:
	rm -rf $(BUILD)

else

DEPENDS := $(OFILES:.o=.d)

CFLAGS  := -g -O3 -ffast-math -Wall -Wextra $(MACHDEP) $(INCLUDE)
LDFLAGS := -g $(MACHDEP) -Wl,-Map,$(OUTPUT).map
LIBS    := -L$(WIIETH)/lib -lwiieth -L$(LIBOGC_LIB) -lfat -lwiiuse -lbte -logc -lm

$(OUTPUT).dol: $(OUTPUT).elf
$(OUTPUT).elf: $(OFILES) $(WIIETH)/lib/libwiieth.a
$(OFILES_SRC): $(HFILES)

%.bin.o %_bin.h : %.bin
	@echo $(notdir $<)
	$(bin2o)

-include $(DEPENDS)

endif
