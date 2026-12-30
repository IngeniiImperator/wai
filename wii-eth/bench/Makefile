.SUFFIXES:
ifeq ($(strip $(DEVKITPPC)),)
$(error "Please set DEVKITPPC in your environment. export DEVKITPPC=<path to>devkitPPC")
endif
include $(DEVKITPPC)/wii_rules

TARGET   := wii-eth-bench
WIIETH   := $(CURDIR)/..
BUILD    := $(WIIETH)/build/bench
OUTDOL   := $(WIIETH)/build/$(TARGET).dol
OUTELF   := $(BUILD)/$(TARGET).elf

CFLAGS   := -g -O2 -Wall -Wextra $(MACHDEP) -I$(WIIETH)/include -I$(LIBOGC_INC)
LDFLAGS  := -g $(MACHDEP) -Wl,-Map,$(BUILD)/$(TARGET).map
LIBS     := -L$(WIIETH)/lib -lwiieth -L$(LIBOGC_LIB) -lwiiuse -lbte -logc -lm

CFILES   := $(wildcard source/*.c)
OFILES   := $(patsubst source/%.c,$(BUILD)/%.o,$(CFILES))

.PHONY: all clean
all: $(OUTDOL)

$(OUTDOL): $(OUTELF)
	@elf2dol $< $@
	@echo built $@

$(OUTELF): $(OFILES) $(WIIETH)/lib/libwiieth.a
	@$(CC) $(OFILES) $(LDFLAGS) $(LIBS) -o $@

$(BUILD)/%.o: source/%.c
	@mkdir -p $(BUILD)
	@echo $<
	@$(CC) -MMD -MP $(CFLAGS) -c $< -o $@

clean:
	rm -rf $(BUILD) $(OUTDOL)

-include $(OFILES:.o=.d)
