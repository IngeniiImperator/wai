.DEFAULT_GOAL := all
ifndef DEVKITPPC
$(error Load the devkitPro environment first)
endif
include $(DEVKITPPC)/wii_rules
all: boot.dol
boot.elf: source/main.c
	$(CC) -std=gnu99 -O2 -Wall $(MACHDEP) -DGEKKO -D_REENTRANT -I$(LIBOGC_INC) source/main.c -L$(LIBOGC_LIB) -lwiiuse -lbte -logc -lm -o $@
boot.dol: boot.elf
	elf2dol $< $@
