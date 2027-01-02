include $(DEVKITPPC)/wii_rules
gxbench.dol: gxbench.c
	$(CC) -std=gnu99 -O2 -Wall $(MACHDEP) -D_REENTRANT -I$(LIBOGC_INC) gxbench.c -L$(LIBOGC_LIB) -lwiiuse -lbte -logc -lm -o gxbench.elf
	elf2dol gxbench.elf gxbench.dol
