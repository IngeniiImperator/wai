# Stamped builds go to build/ so the archived binaries in courtyard_wii stay untouched.
.DEFAULT_GOAL := all
include $(DEVKITPPC)/wii_rules
C := ../courtyard_wii
FLAGS := -std=gnu99 -O2 -Wall -Wno-unused-function $(MACHDEP) -D_REENTRANT -DRUNSTAMP
INC := -I. -I$(LIBOGC_INC)
LIBS := -L$(LIBOGC_LIB) -lwiiuse -lbte -logc -lm
HDR := stamp.h font8x16.h Makefile VERSION build_record.py
PY := PYTHONDONTWRITEBYTECODE=1 python3 build_record.py
OUT := build/demo.dol build/quick.dol build/gxbench.dol build/netbench.dol

all: $(OUT)
build:
	mkdir -p build

define BUILD
	$(PY) info $@ $^
	$(CC) $(FLAGS) -DSTAMP_HAVE_BUILD -Ibuild/$(basename $(@F))_info $(INC) $(filter %.c,$^) $(LIBS) -o build/$(basename $(@F)).elf
	elf2dol build/$(basename $(@F)).elf $@
	$(PY) record $@ "$(FLAGS)" $^
endef

build/demo.dol: demo.c stamp.c $(HDR) | build
	$(BUILD)
build/quick.dol: $(C)/quick_bench/quick.c stamp.c $(C)/quick_bench/points.h $(HDR) | build
	$(BUILD)
build/gxbench.dol: $(C)/gx_bench/gxbench.c stamp.c stamp_gx.c $(HDR) | build
	$(BUILD)
build/netbench.dol: $(C)/net_bench/wii.c $(C)/net_bench/core.c stamp.c stamp_gx.c $(C)/net_bench/core.h $(HDR) | build
	$(BUILD)
