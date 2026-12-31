# Copy-only BootMii NAND archive helper. Zero NAND, OTP, SEEPROM, or DVD libraries.
.SUFFIXES:
ifeq ($(strip $(DEVKITPPC)),)
$(error "Please set DEVKITPPC in your environment. export DEVKITPPC=<path to>devkitPPC")
endif

include $(DEVKITPPC)/wii_rules

TARGET		:=	nand-archive
BUILD		:=	build
SOURCES		:=	source
INCLUDES	:=	source

CFLAGS		=	-g -O2 -Wall -Wextra $(MACHDEP) $(INCLUDE)
LDFLAGS		=	-g $(MACHDEP) -Wl,-Map,$(notdir $@).map
LIBS		:=	-lfat -lwiiuse -lbte -logc -lm

ifneq ($(BUILD),$(notdir $(CURDIR)))

export OUTPUT	:=	$(CURDIR)/$(TARGET)
export VPATH	:=	$(foreach dir,$(SOURCES),$(CURDIR)/$(dir))
export DEPSDIR	:=	$(CURDIR)/$(BUILD)
export LD	:=	$(CC)

CFILES		:=	nand_archive.c main.c
export OFILES	:=	$(CFILES:.c=.o)
export INCLUDE	:=	$(foreach dir,$(INCLUDES), -iquote $(CURDIR)/$(dir)) \
			-I$(CURDIR)/$(BUILD) \
			-I$(LIBOGC_INC)
export LIBPATHS	:=	-L$(LIBOGC_LIB)

.PHONY: $(BUILD) clean host-selftest

$(BUILD):
	@[ -d $@ ] || mkdir -p $@
	@$(MAKE) --no-print-directory -C $(BUILD) -f $(CURDIR)/Makefile

host-selftest:
	gcc -O2 -Wall -Wextra -std=c99 -iquote source source/nand_archive.c source/host_selftest.c -o nand_archive_host
	./nand_archive_host

clean:
	@rm -fr $(BUILD) $(OUTPUT).elf $(OUTPUT).dol nand_archive_host

else

DEPENDS	:=	$(OFILES:.o=.d)

$(OUTPUT).dol: $(OUTPUT).elf
$(OUTPUT).elf: $(OFILES)

-include $(DEPENDS)

endif
