# Stamped builds go to build/ so the archived binaries in courtyard_wii stay untouched.
.DEFAULT_GOAL := all
include $(DEVKITPPC)/wii_rules
C := ../courtyard_wii
FLAGS := -std=gnu99 -O2 -Wall -Wno-unused-function $(MACHDEP) -D_REENTRANT -DRUNSTAMP -I. -I$(LIBOGC_INC)
LIBS := -L$(LIBOGC_LIB) -lwiiuse -lbte -logc -lm
OUT := build/demo.dol build/quick.dol build/gxbench.dol build/netbench.dol

all: $(OUT)
build/%.dol: build/%.elf
	elf2dol $< $@
build:
	mkdir -p build
build/demo.elf: demo.c stamp.c | build
	$(CC) $(FLAGS) $^ $(LIBS) -o $@
build/quick.elf: $(C)/quick_bench/quick.c stamp.c | build
	$(CC) $(FLAGS) $^ $(LIBS) -o $@
build/gxbench.elf: $(C)/gx_bench/gxbench.c stamp.c stamp_gx.c | build
	$(CC) $(FLAGS) $^ $(LIBS) -o $@
build/netbench.elf: $(C)/net_bench/wii.c $(C)/net_bench/core.c stamp.c stamp_gx.c | build
	$(CC) $(FLAGS) $^ $(LIBS) -o $@
