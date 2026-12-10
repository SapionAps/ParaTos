#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <mint/mintbind.h>
#include <mint/osbind.h>
#include <mint/basepage.h>
#include "vdi_fixture.h"

typedef struct form {
	void *address;
	short width, height, stride, standard, planes, reserved[3];
} form;
_Static_assert(sizeof(form) == 20, "classic MFDB size");
_Static_assert(sizeof(block) == 20 && sizeof(control) == 24, "classic VDI parameter/control size");

static void raster(form *source, form *destination)
{
	/* Pointers start at word 7, with no native alignment pad. */
	memcpy(&control[7], &source, sizeof(source));
	memcpy(&control[9], &destination, sizeof(destination));
}

static int packed_transform(short handle, short planes)
{
	uint16_t planar[64] = {0}, roundtrip[64] = {0};
	union {
		uint16_t rgb565[32];
		uint32_t xrgb8888[32];
	} packed = {0};
	const uint32_t first = planes == 16 ? 0x81b2 : 0x91b2c3d4;
	const uint32_t last = planes == 16 ? 0xca17 : 0xf185ab09;
	form source = {planar, 3, 2, 1, 1, planes, {0}};
	form device = {&packed, 3, 2, 1, 1, planes, {0}};
	form destination = {roundtrip, 3, 2, 1, 0, planes, {0}};
	for (int plane = 0; plane < planes; plane++) {
		planar[plane * 2] = first & (UINT32_C(1) << plane) ? 0x8000 : 0;
		planar[plane * 2 + 1] = last & (UINT32_C(1) << plane) ? 1 : 0;
	}
	request(110, 0, 0, handle); raster(&source, &device);
	if (call() || source.standard != 1 || device.standard != 0) return 0;
	for (int pixel = 0; pixel < 32; pixel++) {
		uint32_t expected = pixel == 0 ? first : pixel == 31 ? last : 0;
		uint32_t actual = planes == 16 ? packed.rgb565[pixel] : packed.xrgb8888[pixel];
		if (actual != expected) return 0;
	}
	request(110, 0, 0, handle); raster(&device, &destination);
	return !call() && device.standard == 0 && destination.standard == 1 &&
		memcmp(planar, roundtrip, planes * 2 * sizeof(*planar)) == 0;
}

static int guest_attributes(short handle)
{
	static const struct { short op, input; } single[] = {
		{13, 900}, {18, 3}, {20, 2}, {21, 1}, {104, 0}, {106, 1}
	};
	for (unsigned i = 0; i < sizeof(single) / sizeof(single[0]); i++) {
		request(single[i].op, 1, 0, handle);
		integers[0] = single[i].input;
		if (call() || control[4] != 1 || results[0] != integers[0]) return 0;
	}
	request(19, 0, 1, handle); points[0] = 0; points[1] = 20;
	if (call() || control[2] != 1 || control[4] || outpoints[1] <= 0) return 0;
	request(39, 2, 0, handle); integers[0] = 2; integers[1] = 5;
	if (call() || control[4] != 2 || results[0] != 2 || results[1] != 5) return 0;
	request(107, 1, 0, handle); integers[0] = 12;
	if (call() || control[4] != 1 || results[0] <= 0 || control[2] != 2 ||
		outpoints[0] <= 0 || outpoints[1] <= 0) return 0;
	request(108, 2, 0, handle); integers[0] = 1; integers[1] = 2;
	if (call() || control[4] != 2 || results[0] != 1 || results[1] != 2) return 0;
	request(119, 0, 0, handle);
	if (call() || control[4] != 1 || results[0] < 0) return 0;
	request(120, 0, 0, handle);
	if (call() || control[2] || control[4]) return 0;
	request(11, 3, 3, handle); control[5] = 10; /* Classic three-point v_justified. */
	integers[0] = 1; integers[1] = 1; integers[2] = 'A';
	points[0] = 2; points[1] = 20; points[2] = 12;
	return !call() && !control[2] && !control[4];
}

#if defined(PTOS_TEST_CLONED_GUESTS) && defined(PTOS_TEST_MINT_CALLS)
static volatile short cancelled_workstation;

static void open_then_suspend(void)
{
	cancelled_workstation = open_workstation() ? -1 : control[6];
	/* The parent takes the emulator only after this PROCESS suspends. */
	for (;;) Syield();
}

static int cancelled_workstations(void)
{
	static char tail[128];
	/* A forgotten handle would exhaust libvdi's shared 128-slot registry. */
	for (unsigned int cycle = 0; cycle < 128; cycle++) {
		cancelled_workstation = 0;
		long address = Pexec(5, 0L, tail, 0L);
		if (address <= 0) return 0;
		BASEPAGE *child = (BASEPAGE *)address;
		child->p_tbase = (void *)open_then_suspend;
		long pid = Mshrink(child, 4096);
		if (!pid) pid = Pexec(106, 0L, child, 0L);
		if (pid <= 0) {
			Mfree(child->p_env);
			Mfree(child);
			return 0;
		}
		for (unsigned int turn = 0; turn < 128 && !cancelled_workstation; turn++) Syield();
		if (Pkill((short)pid, 9) || Pwaitpid((short)pid, 0, 0L) != ((pid << 16) | (9L << 8)) ||
			cancelled_workstation <= 0) return 0;
	}
	return 1;
}
#endif

static void linea_full_tpa_child(void)
{
	if ((long)Malloc(-1) != 0) Pterm(1);
	register long result __asm__("d0");
	register uint16_t *table __asm__("a0");
	__asm__ volatile (".word 0xa000" : "=d"(result), "=a"(table) : : "a1", "a2", "cc", "memory");
	Pterm(result > 0 && (long)table == result && table[0] == 32 ? 0 : 2);
}

static int linea_full_tpa(void)
{
	char tail[128] = {0};
	long address = Pexec(5, 0L, tail, 0L);
	if (address <= 0) return 0;
	BASEPAGE *child = (BASEPAGE *)address;
	void *environment = child->p_env;
	child->p_tbase = (void *)linea_full_tpa_child;
	long first = Pexec(4, 0L, child, 0L);
	long second = Pexec(4, 0L, child, 0L);
	long freed_env = Mfree(environment), freed_child = Mfree(child);
	return !first && !second && !freed_env && !freed_child;
}

static int linea_pixels(void)
{
	register uint32_t result __asm__("d0");
	register uint16_t *table_result __asm__("a0");
	register uint32_t *entries_result __asm__("a2");
	__asm__ volatile (".word 0xa000" : "=d"(result), "=a"(table_result), "=a"(entries_result) :
		: "a1", "cc", "memory");
	uint16_t *table = table_result;
	uint32_t *entries = entries_result;
	if ((int32_t)result <= 0 || (uintptr_t)table != result || table[0] != 32 ||
		table[1] != 128 || table[-6] != 32 || table[-2] != 32 || !entries[2])
		return 0;
	table[17] = 0x8001; /* A003 needs Line-A's pattern phase. */
	__asm__ volatile (".word 0xa003" : "=d"(result) : : "cc", "memory");
	if ((int32_t)result != -32 || table[17] != 0x8001) return 0;
	table[17] = 0xffff;
	table[18] = 2; /* XOR with the final endpoint excluded. */
	__asm__ volatile (".word 0xa003" : "=d"(result) : : "cc", "memory");
	if ((int32_t)result != -32) return 0;
	table[18] = 0;
	result = 0;
	uint16_t **arrays = (uint16_t **)(table + 2);
	arrays[1][0] = 0xf81f;
	arrays[2][0] = 2;
	arrays[2][1] = 1;
	__asm__ volatile (".word 0xa001" : "+d"(result) : : "cc", "memory");
	if ((int32_t)result < 0) return 0;
	/* Exercise the callable guest entry table as well as a raw opcode. */
	void *get_pixel = (void *)(uintptr_t)entries[2];
	__asm__ volatile ("jsr (%1)" : "=d"(result) : "a"(get_pixel) : "cc", "memory");
	if (result != 0xf81f) return 0;
	static const form screen;
	const form *screen_ptr = &screen;
	memcpy(arrays[0] + 7, &screen_ptr, sizeof(screen_ptr));
	memcpy(arrays[0] + 9, &screen_ptr, sizeof(screen_ptr));
	arrays[1][0] = 3;
	const uint16_t coordinates[] = {2,1,2,1,3,1,3,1};
	memcpy(arrays[2], coordinates, sizeof(coordinates));
	result = 0;
	__asm__ volatile (".word 0xa00e" : "+d"(result) : : "cc", "memory");
	if (result) return 0;
	arrays[2][0] = 3;
	__asm__ volatile (".word 0xa002" : "=d"(result) : : "cc", "memory");
	if (result != 0xf81f) return 0;
	/* Clear a separate region on each launch. The delegated backing is
	 * reused across runs, so a no-op could otherwise leave a passing image. */
	arrays[1][0] = 0xffff;
	for (unsigned y = 1; y <= 8; y++)
		for (unsigned x = 4; x <= 13; x++) {
			arrays[2][0] = x;
			arrays[2][1] = y;
			result = 0;
			__asm__ volatile (".word 0xa001" : "+d"(result) : : "cc", "memory");
			if (result) return 0;
		}

	uint16_t pattern[] = {0xffff, 0xffff};
	uint16_t *pattern_ptr = pattern;
	memcpy(table + 23, &pattern_ptr, sizeof(pattern_ptr));
	table[25] = 1;
	for (unsigned i = 12; i <= 15; i++) table[i] = 1; /* Black, device index 15. */
	table[19] = 4;
	table[20] = 1;
	table[21] = 5;
	table[22] = 2; /* A004 uses only Y1. */
	result = 0;
	__asm__ volatile (".word 0xa004" : "+d"(result) : : "cc", "memory");
	if (result) return 0;

	table[25] = 0;
	table[19] = 7;
	table[20] = 3;
	table[21] = 9;
	table[22] = 5;
	__asm__ volatile (".word 0xa005" : "+d"(result) : : "cc", "memory");
	if (result) return 0;
	pattern[0] = 0x8000;
	__asm__ volatile (".word 0xa005" : "=d"(result) : : "cc", "memory");
	if ((int32_t)result != -32) return 0;

	table[19] = 11;
	table[20] = 6;
	table[21] = 13;
	table[22] = 8;
	result = 0;
	__asm__ volatile (".word 0xa003" : "+d"(result) : : "cc", "memory");
	if (result) return 0;

	/* Reversed Line-A clips are empty. VDI would otherwise sort these
	 * bounds and draw a rectangle over the still-white corner. */
	pattern[0] = 0xffff;
	table[19] = 4;
	table[20] = 6;
	table[21] = 5;
	table[22] = 8;
	table[27] = 1;
	table[28] = 5;
	table[29] = 6;
	table[30] = 4;
	table[31] = 8;
	result = 0;
	__asm__ volatile (".word 0xa005" : "+d"(result) : : "cc", "memory");
	if (result) return 0;
	table[28] = 4;
	table[29] = 8;
	table[30] = 5;
	table[31] = 6;
	__asm__ volatile (".word 0xa005" : "+d"(result) : : "cc", "memory");
	if (result) return 0;

	static const char expected[8][11] = {
		"##........",
		"..........",
		"...###....",
		"...###....",
		"...###....",
		".......#..",
		"........#.",
		".........#"
	};
	for (unsigned y = 0; y < 8; y++)
		for (unsigned x = 0; x < 10; x++) {
			arrays[2][0] = x + 4;
			arrays[2][1] = y + 1;
			__asm__ volatile (".word 0xa002" : "=d"(result) : : "cc", "memory");
			if (result != (expected[y][x] == '#' ? 0 : 0xffffu)) return 0;
		}
	return 1;
}

int main(void)
{
	const char *mode = getenv("VDI");
	long result = open_workstation();
	if (mode && !strcmp(mode, "absent"))
	{
		if (result != -32L || control[6] != 0) return 1;
		puts("pTOS VDI unavailable: PASS");
		return 0;
	}
	if (result || control[6] <= 0 || control[4] != 45 || control[2] != 6 || results[0] <= 0 || results[1] <= 0) return 2;
	short handle = control[6];
	request(11, 0, 2, handle); control[5] = 1;
	points[0] = 2; points[1] = 2; points[2] = 12; points[3] = 8;
	if (call()) return 17;
	request(17, 1, 0, handle); integers[0] = 1;
	if (call() || control[4] != 1 || control[5] != 1) return 3;
	request(6, 0, 2, handle);
	points[0] = 2; points[1] = 2; points[2] = 12; points[3] = 8;
	if (call() || control[4] || control[2]) return 4;
	request(17, 1, 0, handle); integers[0] = 2;
	if (call()) return 18;
	request(6, 0, 2, handle);
	points[0] = 12; points[1] = 16; points[2] = 20; points[3] = 16;
	if (call()) return 18;
	request(105, 0, 1, handle); points[0] = 16; points[1] = 16;
	if (call() || control[4] != 2 || results[0] != 1 || results[1] != 2) return 19;
	points[0] = 32;
	if (call() != -36L) return 20;
	request(8, 3, 1, handle);
	integers[0] = 'V'; integers[1] = 'D'; integers[2] = 'I'; points[0] = 2; points[1] = 20;
	if (call()) return 5;
	request(102, 1, 0, handle); integers[0] = 1;
	if (call() || control[4] != 45 || control[2] != 6) return 6;
	/* A one-pixel planar copy detects a missing big-endian WORD conversion. */
	unsigned short source_data[4] = {0x8000, 0x1357, 0x2468, 0xabcd};
	unsigned short destination_data[4] = {0, 0x1111, 0x2222, 0x3333};
	form source = {source_data, 16, 1, 1, 0, 1, {0}};
	form destination = {destination_data, 16, 1, 1, 0, 1, {0}};
	request(109, 1, 4, handle); integers[0] = 3;
	for (unsigned int i = 0; i < 8; i++) points[i] = 0;
	raster(&source, &destination);
	if (call() || destination_data[0] != 0x8000 || destination_data[1] != 0x1111 ||
		source.address != source_data || destination.address != destination_data) return 7;
	/* Two-plane standard -> device layout, including fd_stand writeback. */
	source_data[0] = 0x1234; source_data[1] = 0x5678; source_data[2] = 0x9abc; source_data[3] = 0xdef0;
	source.height = destination.height = 2; source.planes = destination.planes = 2;
	source.standard = destination.standard = 1;
	request(110, 0, 0, handle); raster(&source, &destination);
	if (call() || destination.standard != 0 || destination_data[0] != 0x1234 ||
		destination_data[1] != 0x9abc || destination_data[2] != 0x5678 || destination_data[3] != 0xdef0) return 8;
	/* Two padded packed rows are transferred as big-endian guest pixels. */
	uint32_t packed_source[32] = {0}, packed_destination[32] = {0};
	source = (form){packed_source, 3, 2, 1, 0, 32, {0}};
	destination = (form){packed_destination, 3, 2, 1, 0, 32, {0}};
	packed_source[16] = 0x11223344;
	packed_destination[17] = 0xa1b2c3d4;
	request(109, 1, 4, handle); integers[0] = 3;
	points[1] = points[3] = points[5] = points[7] = 1;
	raster(&source, &destination);
	if (call() || packed_destination[16] != 0x11223344 || packed_destination[17] != 0xa1b2c3d4) return 21;
	if (!packed_transform(handle, 16)) return 22;
	if (!packed_transform(handle, 32)) return 23;
	request(17, 1, 0, handle); integers[0] = 1;
	short *saved = block.intout;
	block.intout = (short *)0x41000000UL;
	result = call(); block.intout = saved;
	if (result != -40L) return 9;
	request(125, 0, 0, handle);
	if (call() != -32L) return 10; /* no native registration of guest code */
	if (!guest_attributes(handle)) return 25;
	char tail[128] = {0};
	for (unsigned int cycle = 0; cycle < 32; cycle++)
		for (int mode = 4; mode <= 6; mode += 2)
		{
			BASEPAGE *child = (BASEPAGE *)Pexec(3, "C:/VDIOVL.TOS", tail, 0);
			if ((long)child <= 0) return 11;
			void *environment = child->p_env;
			long child_handle = Pexec(mode, "", child, 0);
			if (child_handle <= 0 || child_handle == handle) return 12;
			if (mode == 4 && (Mfree(environment) || Mfree(child))) return 13;
			request(17, 1, 0, (short)child_handle); integers[0] = 1;
			if (call() != -37L) return 14;
			request(17, 1, 0, handle);
			if (call()) return 15;
		}
#if defined(PTOS_TEST_CLONED_GUESTS) && defined(PTOS_TEST_MINT_CALLS)
	if (!cancelled_workstations()) return 24;
#endif
	request(101, 0, 0, handle);
	if (call() || control[6]) return 16;
	if (!linea_full_tpa()) return 55;
	if (!linea_pixels()) return 54;
	puts("pTOS VDI marshalling: PASS");
	return 0;
}
