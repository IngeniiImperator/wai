.SUFFIXES:
ifeq ($(strip $(DEVKITPPC)),)
$(error "Please set DEVKITPPC in your environment. export DEVKITPPC=<path to>devkitPPC")
endif
include $(DEVKITPPC)/wii_rules

TARGET   := wii-needle
BUILD    := build

ifneq ($(BUILD),$(notdir $(CURDIR)))

export TOPDIR   := $(CURDIR)
export OUTPUT   := $(CURDIR)/$(BUILD)/$(TARGET)
export VPATH    := $(CURDIR)/source
export DEPSDIR  := $(CURDIR)/$(BUILD)
export INCLUDE  := -I$(CURDIR)/source -I$(CURDIR)/$(BUILD) -I$(LIBOGC_INC)
export LIBPATHS :=

CFILES := main.c needle.c cact_header.c
SFILES := matmul_ps.S

export LD         := $(CC)
export OFILES_SRC := $(CFILES:.c=.o) $(SFILES:.S=.o)
export OFILES     := $(OFILES_SRC)

.PHONY: all host host-asan clean $(BUILD)
all: $(BUILD)

$(BUILD):
	@mkdir -p $(BUILD)
	@$(MAKE) --no-print-directory -C $(BUILD) -f $(CURDIR)/Makefile

host:
	@mkdir -p $(BUILD)
	gcc -std=c99 -O3 -Wall -Wextra -Werror -Isource \
		source/main.c source/needle.c source/cact_header.c \
		-o $(BUILD)/needle_host -lm

host-asan:
	@mkdir -p $(BUILD)
	gcc -std=c99 -O2 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer \
		-Isource source/main.c source/needle.c source/cact_header.c \
		-o $(BUILD)/needle_host_asan -lm

clean:
	rm -rf $(BUILD)

else

DEPENDS := $(OFILES:.o=.d)

CFLAGS  := -std=gnu99 -g -O3 -Wall -Wextra -Werror $(MACHDEP) $(INCLUDE)
LDFLAGS := -g $(MACHDEP) -Wl,-Map,$(OUTPUT).map
LIBS    := -L$(LIBOGC_LIB) -lfat -lwiiuse -lbte -logc -lm

$(OUTPUT).dol: $(OUTPUT).elf
$(OUTPUT).elf: $(OFILES)

-include $(DEPENDS)

endif
