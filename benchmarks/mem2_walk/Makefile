# Read-only MEM2 high-window walker. Host: make host. Wii: source devkit env, make.
.SUFFIXES:
ifeq ($(strip $(HOST)),1)
all host:
	gcc -std=c99 -O2 -Wall -Wextra -Werror -DHOST_TEST -o mem2_walk_host source/main.c
	./mem2_walk_host
clean:
	rm -f mem2_walk_host
else
ifeq ($(strip $(DEVKITPPC)),)
$(error "Please set DEVKITPPC in your environment. export DEVKITPPC=<path to>devkitPPC")
endif
include $(DEVKITPPC)/wii_rules

TARGET		:=	mem2-walk
BUILD		:=	build
SOURCES		:=	source
INCLUDES	:=

CFLAGS	= -g -O2 -Wall -Wextra $(MACHDEP) $(INCLUDE)
ASFLAGS	= -g $(MACHDEP) $(INCLUDE)
LDFLAGS	= -g $(MACHDEP) -Wl,-Map,$(notdir $@).map
LIBS	:= -lfat -lwiiuse -lbte -logc -lm
LIBDIRS	:=

ifneq ($(BUILD),$(notdir $(CURDIR)))

export OUTPUT	:=	$(CURDIR)/$(TARGET)
export VPATH	:=	$(foreach dir,$(SOURCES),$(CURDIR)/$(dir))
export DEPSDIR	:=	$(CURDIR)/$(BUILD)

CFILES		:=	$(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.c)))
SFILES		:=	$(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.S)))

export LD	:=	$(CC)
export OFILES_SOURCES := $(CFILES:.c=.o) $(SFILES:.S=.o)
export OFILES := $(OFILES_SOURCES)
export INCLUDE	:= -I$(CURDIR)/$(BUILD) -I$(LIBOGC_INC)
export LIBPATHS	:= -L$(LIBOGC_LIB)

.PHONY: all host clean $(BUILD)

all: $(BUILD)

host:
	$(MAKE) HOST=1

$(BUILD):
	@[ -d $@ ] || mkdir -p $@
	@$(MAKE) --no-print-directory -C $(BUILD) -f $(CURDIR)/Makefile

clean:
	@rm -fr $(BUILD) $(OUTPUT).elf $(OUTPUT).dol mem2_walk_host

else

DEPENDS	:=	$(OFILES:.o=.d)

$(OUTPUT).dol: $(OUTPUT).elf
$(OUTPUT).elf: $(OFILES)

-include $(DEPENDS)

endif
endif
