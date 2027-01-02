include $(DEVKITPPC)/wii_rules
quick.dol: quick.c points.h
	$(CC) -std=gnu99 -O2 -Wall $(MACHDEP) -D_REENTRANT -I$(LIBOGC_INC) quick.c -L$(LIBOGC_LIB) -lwiiuse -lbte -logc -lm -o quick.elf
	elf2dol quick.elf quick.dol
