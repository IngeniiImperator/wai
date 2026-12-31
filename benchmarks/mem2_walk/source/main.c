// Read-only cold-boot walker for MEM2 high window 0x94000000-0x97FFFFFF.
// Stock 64 MB hardware is expected to fault or alias. This is the before picture.
// No writes into the high window. No memory contents are printed.
//
// Copyright (c) 2026 Syntaxis (Wai Project). SPDX-License-Identifier: MIT

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__wii__) || defined(GEKKO)
#include <fat.h>
#include <gccore.h>
#include <wiiuse/wpad.h>
#include <ogc/machine/processor.h>
#include <tuxedo/ppc/exception.h>
#endif

#define MEM2_LOW_CACHED     0x90000000u
#define MEM2_HIGH_CACHED    0x94000000u
#define MEM2_HIGH_END       0x98000000u
#define MEM2_UNCACHED_DELTA 0x40000000u
#define WALK_STRIDE         4096u
#define ALIAS_WORDS         64u
#define SAMPLE_COUNT        16u

enum {
	WALK_STOCK_FAULT = 1,
	WALK_STOCK_ALIAS = 2,
	WALK_PARTIAL     = 3,
	WALK_UNEXPECTED  = 4,
	WALK_CONTROL_FAIL = 5
};

volatile uint32_t g_probe_armed = 0;
volatile uint32_t g_probe_fault = 0;
volatile uint32_t g_probe_fault_addr = 0;
volatile uint32_t g_probe_fault_exid = 0;

#if defined(__wii__) || defined(GEKKO)
void mem2_fault_stub(void);
#endif

#if defined(__wii__) || defined(GEKKO)
static const char *verdict_name(int v) {
	switch (v) {
	case WALK_STOCK_FAULT: return "STOCK_FAIL_FAULT";
	case WALK_STOCK_ALIAS: return "STOCK_FAIL_ALIAS";
	case WALK_PARTIAL: return "PARTIAL_WINDOW";
	case WALK_UNEXPECTED: return "UNEXPECTED_OPEN";
	case WALK_CONTROL_FAIL: return "CONTROL_READ_FAIL";
	default: return "UNKNOWN";
	}
}
#endif

int mem2_walk_classify(int control_ok, uint32_t probes, uint32_t faults,
                       uint32_t alias_matches, uint32_t alias_words) {
	if (!control_ok) return WALK_CONTROL_FAIL;
	if (faults > 0 && faults >= probes) return WALK_STOCK_FAULT;
	if (faults > 0) return WALK_PARTIAL;
	if (alias_words > 0 && alias_matches == alias_words) return WALK_STOCK_ALIAS;
	if (alias_matches * 2u >= alias_words && alias_words > 0) return WALK_STOCK_ALIAS;
	return WALK_UNEXPECTED;
}

#if !defined(__wii__) && !defined(GEKKO)
int main(void) {
	int fails = 0;
	if (mem2_walk_classify(1, 16, 16, 0, 64) != WALK_STOCK_FAULT) fails++;
	if (mem2_walk_classify(1, 16, 0, 64, 64) != WALK_STOCK_ALIAS) fails++;
	if (mem2_walk_classify(1, 16, 0, 40, 64) != WALK_STOCK_ALIAS) fails++;
	if (mem2_walk_classify(1, 16, 3, 0, 64) != WALK_PARTIAL) fails++;
	if (mem2_walk_classify(1, 16, 0, 2, 64) != WALK_UNEXPECTED) fails++;
	if (mem2_walk_classify(0, 16, 0, 0, 64) != WALK_CONTROL_FAIL) fails++;
	if (fails) {
		fprintf(stderr, "mem2_walk host selftest FAIL (%d)\n", fails);
		return 1;
	}
	printf("mem2_walk host selftest PASS\n");
	return 0;
}
#else

static void *xfb;
static GXRModeObj *rmode;

static void video_init(void) {
	VIDEO_Init();
	WPAD_Init();
	PAD_Init();
	rmode = VIDEO_GetPreferredMode(NULL);
	xfb = MEM_K0_TO_K1(SYS_AllocateFramebuffer(rmode));
	console_init(xfb, 20, 20, rmode->fbWidth, rmode->xfbHeight, rmode->fbWidth * VI_DISPLAY_PIX_SZ);
	VIDEO_Configure(rmode);
	VIDEO_SetNextFramebuffer(xfb);
	VIDEO_SetBlack(false);
	VIDEO_Flush();
	VIDEO_WaitVSync();
	if (rmode->viTVMode & VI_NON_INTERLACE) VIDEO_WaitVSync();
	printf("\x1b[2;0H");
}

static int quit_pressed(void) {
	WPAD_ScanPads();
	PAD_ScanPads();
	return (WPAD_ButtonsDown(0) & WPAD_BUTTON_HOME) || (PAD_ButtonsDown(0) & PAD_BUTTON_START);
}

static int have_loader_stub(void) {
	return *(volatile u32 *)0x80001804 == 0x53545542U && *(volatile u32 *)0x80001808 == 0x48415858U;
}

static void install_handlers(void) {
	PPCExcptSetHandler(PPC_EXCPT_MCHK, mem2_fault_stub);
	PPCExcptSetHandler(PPC_EXCPT_DSI, mem2_fault_stub);
	PPCExcptSetHandler(PPC_EXCPT_ISI, mem2_fault_stub);
	PPCExcptSetHandler(PPC_EXCPT_ALIGN, mem2_fault_stub);
}

static uint32_t safe_read32(uint32_t addr, int *faulted) {
	uint32_t value = 0;
	g_probe_fault = 0;
	g_probe_fault_addr = 0;
	g_probe_armed = 1;
	__asm__ __volatile__(
		"sync\n"
		"lwz %0, 0(%1)\n"
		"sync\n"
		: "=r"(value)
		: "r"(addr)
		: "memory");
	g_probe_armed = 0;
	*faulted = g_probe_fault ? 1 : 0;
	return value;
}

static uint32_t uncached(uint32_t cached) {
	return cached + MEM2_UNCACHED_DELTA;
}

int main(int argc, char **argv) {
	(void)argc;
	(void)argv;
	video_init();
	install_handlers();

	printf("=== MEM2 high-window walker ===\n");
	printf("Read-only probe of 0x94000000-0x97FFFFFF\n");
	printf("IOS%d arena2 lo=%p hi=%p\n", IOS_GetVersion(), SYS_GetArena2Lo(), SYS_GetArena2Hi());

	int fat_ok = fatInitDefault() != 0;
	printf("SD/USB FAT: %s\n", fat_ok ? "mounted" : "unavailable");

	int fault = 0;
	(void)safe_read32(uncached(MEM2_LOW_CACHED + 0x2000u), &fault);
	int control_ok = !fault;
	printf("control 0x90002000: %s\n", control_ok ? "readable" : "FAULT");

	uint32_t probes = 0, faults = 0, first_fault = 0, last_ok = 0;
	uint32_t addr;
	(void)safe_read32(uncached(MEM2_HIGH_CACHED), &fault);
	probes++;
	if (fault) {
		faults++;
		first_fault = g_probe_fault_addr ? g_probe_fault_addr : uncached(MEM2_HIGH_CACHED);
		printf("first high word: FAULT at %08x\n", (unsigned)first_fault);
	} else {
		last_ok = MEM2_HIGH_CACHED;
		printf("first high word: readable\n");
	}

	if (faults == 0) {
		for (addr = MEM2_HIGH_CACHED; addr < MEM2_HIGH_END; addr += WALK_STRIDE) {
			(void)safe_read32(uncached(addr), &fault);
			probes++;
			if (fault) {
				faults++;
				if (!first_fault) first_fault = g_probe_fault_addr ? g_probe_fault_addr : uncached(addr);
			} else {
				last_ok = addr;
			}
		}
		(void)safe_read32(uncached(MEM2_HIGH_END - 4u), &fault);
		probes++;
		if (fault) {
			faults++;
			if (!first_fault) first_fault = g_probe_fault_addr ? g_probe_fault_addr : uncached(MEM2_HIGH_END - 4u);
		} else {
			last_ok = MEM2_HIGH_END - 4u;
		}
	} else {
		uint32_t i;
		for (i = 0; i < SAMPLE_COUNT; i++) {
			addr = MEM2_HIGH_CACHED + (i * ((MEM2_HIGH_END - MEM2_HIGH_CACHED) / SAMPLE_COUNT));
			(void)safe_read32(uncached(addr), &fault);
			probes++;
			if (fault) {
				faults++;
			} else {
				last_ok = addr;
			}
		}
	}

	uint32_t alias_matches = 0;
	uint32_t i;
	int high_readable = 0;
	for (i = 0; i < ALIAS_WORDS; i++) {
		int f_lo = 0, f_hi = 0;
		uint32_t lo = safe_read32(uncached(MEM2_LOW_CACHED + 0x2000u + i * 4u), &f_lo);
		uint32_t hi = safe_read32(uncached(MEM2_HIGH_CACHED + 0x2000u + i * 4u), &f_hi);
		if (!f_hi) high_readable = 1;
		if (!f_lo && !f_hi && lo == hi) alias_matches++;
	}

	int verdict = mem2_walk_classify(control_ok, probes, faults, alias_matches, ALIAS_WORDS);
	if (faults == 0 && high_readable && alias_matches < ALIAS_WORDS / 2u) {
		verdict = WALK_UNEXPECTED;
	}

	printf("probes=%u faults=%u first_fault=%08x last_ok=%08x\n",
	       (unsigned)probes, (unsigned)faults, (unsigned)first_fault, (unsigned)last_ok);
	printf("alias_matches=%u/%u\n", (unsigned)alias_matches, (unsigned)ALIAS_WORDS);
	printf("VERDICT %s\n", verdict_name(verdict));
	printf("Expected stock result: STOCK_FAIL_FAULT or STOCK_FAIL_ALIAS\n");

	if (fat_ok) {
		FILE *fp = fopen("sd:/wai/mem2_walk.txt", "w");
		if (!fp) fp = fopen("sd:/mem2_walk.txt", "w");
		if (fp) {
			fprintf(fp, "verdict=%s\n", verdict_name(verdict));
			fprintf(fp, "probes=%u\nfaults=%u\nfirst_fault=%08x\nlast_ok=%08x\n",
			        (unsigned)probes, (unsigned)faults, (unsigned)first_fault, (unsigned)last_ok);
			fprintf(fp, "alias_matches=%u/%u\n", (unsigned)alias_matches, (unsigned)ALIAS_WORDS);
			fprintf(fp, "arena2_lo=%p\narena2_hi=%p\n", SYS_GetArena2Lo(), SYS_GetArena2Hi());
			fclose(fp);
			printf("wrote SD log\n");
		} else {
			printf("SD log write failed\n");
		}
	}

	printf("Press HOME or START to exit.\n");
	while (!quit_pressed()) VIDEO_WaitVSync();
	if (have_loader_stub()) exit(0);
	return 0;
}
#endif
