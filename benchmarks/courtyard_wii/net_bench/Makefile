include $(DEVKITPPC)/wii_rules
netbench.dol: wii.c core.c core.h
	$(CC) -std=gnu99 -O2 -Wall -Wno-unused-function $(MACHDEP) -D_REENTRANT -I$(LIBOGC_INC) wii.c core.c -L$(LIBOGC_LIB) -lwiiuse -lbte -logc -lm -o netbench.elf
	elf2dol netbench.elf netbench.dol
