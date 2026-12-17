/* Plain m68000 PRG. All VDI calls go through GEM's original register ABI. */
#include <mint/osbind.h>
#include <stdint.h>

static long gem(long selector, const void *pb);
#ifdef ORTHO_VDI_TEST
#undef AES_VERSION
#include <mt_gem.h>
#endif

#ifdef ORTHO_VDI_TEST
#include "cdisbind.h"
#include "mman.h"
#include "pclone.h"
#include "pexecve.h"
#include <mint/basepage.h>
#include <stdio.h>
#include "mintsignal.h"
#include <mint/mintbind.h>
static void *parent_linea;
static void *volatile child_linea;
static volatile int fault_on_exit;
static volatile short child_workstation;
static MFDB child_bitmap;

#if CONF_WITH_USER_CALLBACKS
#include "user_callback.h"

static volatile unsigned int timer_ticks;
static void *volatile child_callback_stack;

static void timer_tick(void)
{
	timer_ticks++;
}

static int timer_test(VDIPB *pb)
{
	short *control = pb->control;
	uintptr_t handler = (uintptr_t)timer_tick;
	volatile unsigned long spin;
	short previous_high, previous_low;

	control[0] = 118;
	control[3] = 0;
	control[7] = handler >> 16;
	control[8] = handler;
	timer_ticks = 0;
	if (gem(115, pb) || control[4] != 1 || pb->intout[0] <= 0 ||
	    !(control[9] || control[10])) return 0;
	previous_high = control[9];
	previous_low = control[10];
	for (spin = 0; spin < 10000000UL && timer_ticks < 2; spin++) { }
	control[7] = previous_high;
	control[8] = previous_low;
	return gem(115, pb) == 0 && timer_ticks >= 2;
}
#endif

static short open_child_bitmap(void)
{
	static short control[15], in[20], output[45], points[12];
	static VDIPB pb = {control, in, points, output, points};
	control[0] = 1; control[3] = 11; in[0] = 1;
	if (gem(115, &pb) || !control[6]) return 0;
	short parent = control[6];
	control[0] = 100; control[3] = 20; control[5] = 1;
	control[7] = (uintptr_t)&child_bitmap >> 16;
	control[8] = (uintptr_t)&child_bitmap;
	in[9] = 2;
	if (gem(115, &pb) || !control[6]) return 0;
	short child = control[6];
	control[0] = 2; control[5] = 0; control[6] = parent;
	return gem(115, &pb) ? 0 : child;
}

static void *aline_init(void)
{
	register long d0 __asm__("d0");
	register void *a0 __asm__("a0");
	register const void **fonts __asm__("a1");
	register const void **routines __asm__("a2");
	unsigned char equal;
	__asm__ volatile ("cmp.l %%d0,%%d0\n\t.word 0xa000\n\tseq %4"
		: "=d"(d0),"=a"(a0),"=a"(fonts),"=a"(routines),"=d"(equal) : : "memory","cc");
	return equal && (long)a0 == d0 && fonts && fonts[0] && routines && routines[2] ? a0 : 0;
}

static void inherited_linea(void *unused)
{
	(void)unused;
	child_linea = aline_init();
	Pterm(child_linea ? 0 : 1);
}

static int inherited_linea_test(void)
{
	void *stack = (void *)Malloc(8192);
	if ((long)stack <= 0) return 0;
	int32_t pid = 0;
	static struct ptos_clone_args clone = {
		.flags = CLONE_VM, .entry = inherited_linea, .stack_size = 8192
	};
	clone.stack_base = stack;
	clone.child_pid = &pid;
	if (trap_1_wll(GEMDOS_PCLONE, &clone, sizeof(clone)) <= 0 || pid <= 0) return 0;
	long status = Pwaitpid(pid, 0, NULL);
	if (status != ((long)pid << 16) || !child_linea ||
	    Maccess(child_linea, 2, 1) != 0 || Mfree(stack) != 0) return 0;
	parent_linea = aline_init();
	return parent_linea == child_linea;
}

/* This child uses the original Line-A instructions. */
static void aline_child(void)
{
#if CONF_WITH_USER_CALLBACKS
	USER_CALLBACK_STACK stack;
	if (Psigaltstack(NULL, &stack) || (stack.ss_flags & USER_CALLBACK_SS_DISABLE) ||
	    Maccess((void *)(uintptr_t)stack.ss_sp, stack.ss_size, 0) != 0) Pterm(6);
	child_callback_stack = (void *)(uintptr_t)stack.ss_sp;
#endif
	short *v = aline_init();
	if (!v || v == parent_linea || v[0] != 32 || v[1] != 64) Pterm(1);
	short **arrays = (short **)(v+2);
	v[27] = 1; /* Clip lines and fills to (0,0), but allow raw pixels outside. */
	arrays[2][0] = 2; arrays[2][1] = 1; arrays[1][0] = (short)0xf81f;
	__asm__ volatile (".word 0xa001" : : : "memory","cc");
	register long d0 __asm__("d0");
	__asm__ volatile (".word 0xa002" : "=d"(d0) : : "memory","cc");
	if (d0 != 0xf81f) Pterm(2);
	v[27] = 0;
	v[16] = 1; v[17] = (short)0x8001; v[18] = 2; /* final segment, pattern, XOR */
	v[19] = 0; v[20] = 1; v[21] = 1; v[22] = 1;
	__asm__ volatile (".word 0xa003" : : : "memory","cc");
	if (v[17] != 6) Pterm(3);
	v[18] = 0;
	v[12] = -1; /* device palette index 1 is red */
	v[19] = v[20] = v[21] = v[22] = 0;
	__asm__ volatile (".word 0xa005" : : : "memory","cc");
	v[12] = 0; v[13] = -1; /* device palette index 2 is green */
	v[19] = 2; v[21] = 2;
	__asm__ volatile (".word 0xa004" : : : "memory","cc");
	v[13] = 0; v[14] = -1; /* device palette index 4 is blue */
	v[17] = -1;
	v[19] = 0; v[20] = 1; v[21] = 1; v[22] = 1;
	__asm__ volatile (".word 0xa003" : : : "memory","cc");
	/* Copy the single red pixel to its neighbour with the real CPYRASTER trap. */
	static const MFDB screen;
	unsigned long address = (uintptr_t)&screen;
	arrays[0][7] = arrays[0][9] = address >> 16;
	arrays[0][8] = arrays[0][10] = address;
	arrays[1][0] = 3;
	for (int i = 0; i < 8; ++i) arrays[2][i] = i == 4 || i == 6;
	d0 = 0;
	__asm__ volatile (".word 0xa00e" : "+d"(d0) : : "memory","cc");
	if (d0 != 0) Pterm(5);
	child_linea = v;
	if (fault_on_exit) {
		child_workstation = open_child_bitmap();
		if (!child_workstation) Pterm(4);
		__asm__ volatile ("illegal");
	}
	Pterm(37);
}

static int aline_test(void)
{
	static const CDIS_LAYOUT layout = {CDIS_XRGB8888_LE, 3, 2, 64};
	long fd = cdis_call(CDIS_SURFACE_CREATE, &layout, sizeof(layout), 0);
	unsigned char pixels[76];
	static char environment[] = "PTOS_VDI_SURFACE=00000\0";
	static char tail[128];
	if (fd < 0 || !inherited_linea_test() || Fcntl(fd, 0, F_SETFD) < 0) return 0;
	BASEPAGE *bp = (BASEPAGE *)Pexec(5, 0, tail, environment);
	if ((long)bp <= 0) return 0;
	unsigned short n = fd;
	for (int i = sizeof(environment)-3; i >= (int)sizeof("PTOS_VDI_SURFACE=") - 1; i--) {
		environment[i] = '0' + n % 10; n /= 10;
	}
	for (unsigned i = 0; i < sizeof(environment); i++)
		bp->p_env[i] = environment[i];
	bp->p_tbase = (char *)aline_child;
	if (Pexec(4, 0, bp, 0) != 37 || Fread(fd, sizeof(pixels), pixels) != sizeof(pixels)) return 0;
	if (!child_linea || Maccess(child_linea, 2, 1) == 0) return 0;
#if CONF_WITH_USER_CALLBACKS
	if (!child_callback_stack || Maccess(child_callback_stack, USER_CALLBACK_MIN_STACK, 1) == 0)
		return 0;
	child_callback_stack = NULL;
#endif
	child_linea = NULL;
	fault_on_exit = 1;
	long pid = Pexec(104, 0, bp, 0);
	if (pid <= 0 || Pwaitpid(pid, 0, NULL) < 0 ||
	    !child_linea || Maccess(child_linea, 2, 1) == 0) return 0;
#if CONF_WITH_USER_CALLBACKS
	if (!child_callback_stack || Maccess(child_callback_stack, USER_CALLBACK_MIN_STACK, 1) == 0)
		return 0;
#endif
	/* The VDI registry is still shared, including a workstation that the
	 * faulting child opened. Its instance and owned bitmap must remain live. */
	if (!child_workstation || !child_bitmap.fd_addr) return 0;
	static short control[15], pts[4];
	static VDIPB pb = {control, NULL, pts, NULL, NULL};
	control[0] = 114; control[1] = 2; control[6] = child_workstation;
	if (gem(115, &pb) || ((unsigned char *)child_bitmap.fd_addr)[2] != 255) return 0;
	control[0] = 101; control[5] = 1;
	if (gem(115, &pb)) return 0;
	if (pixels[0] || pixels[1] || pixels[2] != 255 || pixels[6] != 255 ||
	    pixels[8] || pixels[9] != 255 || pixels[10] ||
	    pixels[64] != 255 || pixels[65] || pixels[66] || pixels[68] != 255 ||
	    pixels[72] != 255 || pixels[73] || pixels[74] != 255) return 0;
	return Fclose(fd) == 0 && Mfree(bp->p_env) == 0 && Mfree(bp) == 0;
}
#endif

static long gem(long selector, const void *pb)
{
	register long d0 __asm__("d0") = selector;
	register long d1 __asm__("d1") = (long)pb;
	__asm__ volatile ("trap #2" : "+d"(d0), "+d"(d1) : : "memory", "cc");
	return d1 == (long)pb ? d0 : -2;
}

#ifdef ORTHO_AES_TEST
static VDIPB *callback_vdi;
static unsigned callback_count;

static short __CDECL redraw_callback(PARMBLK *params)
{
	if (params && params->pb_parm == 0x1234 && gem(115, callback_vdi) == 0)
		callback_count++;
	return params->pb_currstate;
}

static int legacy_shell_buffer(AESPB *pb, short *in, intptr_t *addresses)
{
	static char saved[8], marker[8] = {'A','E','S','P','B'}, result[8];
	short *control = pb->control, *out = pb->intout;
	int matches, i;

	control[0] = 122; control[1] = control[2] = control[3] = 1; /* shel_get */
	in[0] = -1; addresses[0] = 0;
	if (gem(200, pb) || out[0] < sizeof(saved)) return 0;
	in[0] = sizeof(saved); addresses[0] = (intptr_t)saved;
	if (gem(200, pb) || out[0] != 1) return 0;
	control[0] = 123; addresses[0] = (intptr_t)marker; /* shel_put */
	if (gem(200, pb) || out[0] != 1) return 0;
	control[0] = 122; addresses[0] = (intptr_t)result;
	matches = !gem(200, pb) && out[0] == 1;
	for (i = 0; i < sizeof(result); i++)
		if (result[i] != marker[i]) matches = 0;
	control[0] = 123; addresses[0] = (intptr_t)saved;
	return !gem(200, pb) && out[0] == 1 && matches;
}

static int equal_text(const char *a, const char *b)
{
	while (*a && *a == *b) { a++; b++; }
	return *a == *b;
}

void graphics_child_aes(int accessory)
{
	static short control[5] = {10,0,1,0,0}, global[15], in[16], out[7];
	static intptr_t addresses[2];
	static AESPB pb = {control, global, in, out, addresses, NULL};
	char command[128], tail[128], name[9], *env;
	short app;

	if (gem(200, &pb) || (app = out[0]) <= 0) Pterm(1);
	control[0] = 120; control[3] = 2; /* shel_read */
	addresses[0] = (intptr_t)command; addresses[1] = (intptr_t)tail;
	if (gem(200, &pb) || out[0] != 1 ||
		!equal_text(command, accessory ? "C:\\APPS\\AESACC01.ACC" : "C:\\APPS\\AESCHILD.PRG") ||
		tail[0] != 4 || !equal_text(tail+1, accessory ? "AESA" : "AESC")) Pterm(2);
	control[0] = 125; /* shel_envrn */
	addresses[0] = (intptr_t)&env; addresses[1] = (intptr_t)"AES_CHILD=";
	if (gem(200, &pb) || out[0] != 1 || !env || !equal_text(env, "yes")) Pterm(3);
	control[0] = 18; control[1] = 1; control[2] = 3; control[3] = 1; /* appl_search */
	addresses[0] = (intptr_t)name; in[0] = 0;
	do {
		if (gem(200, &pb) || out[0] != 1) Pterm(4);
		in[0] = 1;
	} while (out[2] != app);
	if (out[1] != (accessory ? APP_ACCESSORY : APP_APPLICATION) ||
		!equal_text(name, accessory ? "AESACC01" : "AESCHILD")) Pterm(5);
	control[0] = 19; control[1] = 0; control[2] = 1; control[3] = 0;
	Pterm(gem(200, &pb) || out[0] != 1 ? 6 : 0);
}

static int staged_aes_test(void)
{
	static const char tail[128] = "\004AESC";
	static const char env[] = "AES_CHILD=yes\0";
	BASEPAGE *child = (BASEPAGE *)Pexec(3, "C:APPS\\AESCHILD.PRG", tail, env);
	if ((long)child <= 0) return 0;
	long status = Dsetpath("C:\\APPS") ? -1 : Pexec(4, 0, child, 0);
	if (Dsetpath("C:\\")) status = -1;
	long environment = Mfree(child->p_env);
	long image = Mfree(child);
	return status == 0 && environment == 0 && image == 0;
}

extern void diagnostic(unsigned long value);

static int accessory_aes_test(void)
{
	static const char *const argv[] = { "", "AESA", NULL };
	static const char *const envp[] = { "AES_CHILD=yes", NULL };
	static const PEXECVE_LAUNCH launch = {
		.path = (uint32_t)(uintptr_t)"C:\\APPS\\AESACC01.ACC",
		.argv = (uint32_t)(uintptr_t)argv,
		.envp = (uint32_t)(uintptr_t)envp,
		.flags = PEXECVE_ACCESSORY,
		.process_fd = -1
	};
	/* The classic PRG linker can place the read-only segment on a
	 * two-byte boundary. Pexecve requires a four-byte-aligned record. */
	unsigned char storage[sizeof(launch) + 3];
	volatile unsigned char *request = (void *)(((uintptr_t)storage + 3) & ~(uintptr_t)3);
	const unsigned char *source = (const unsigned char *)&launch;
	for (unsigned i = 0; i < sizeof(launch); i++) request[i] = source[i];
	long pid = trap_1_wwlll(GEMDOS_PEXECVE, PEXECVE_START_ATTRS, request, sizeof(launch), 0);
	long status = pid > 0 ? Pwaitpid(pid, PTOS_WAIT_EXIT_WORD, NULL) : pid;
	if (status || pid <= 0) {
		Cconws("Accessory status: "); diagnostic(pid); diagnostic(status); Cconws("\r\n");
	}
	return pid > 0 && status == 0;
}

static volatile int selector_seen;

static short __CDECL selector_filter(char *path, char *name, void *attr)
{
	if (equal_text(path,"C:\\APPS\\") && equal_text(name,"First long name.txt") && attr)
		selector_seen = 1;
	return 1;
}

/* Classic parameter block passed through the shared dispatcher. */
static int native_selector(short *global)
{
	static char path[256] = "C:\\APPS\\", name[256], mask[] = "*.txt\0";
	static short info[] = {130,1,5,0,0}, open[] = {190,6,1,6,1}, close[] = {191,0,1,1,0};
	static short event[] = {193,0,4,4,1}, next[] = {192,0,1,2,0};
	static short modal[] = {194,4,4,6,2}, flags[] = {195,2,2,0,0};
	static short query = 7, in[] = {0,0,256,256,0,8}, out[5], ev[32];
	static long start[] = {(long)"Open",(long)path,(long)name,(long)mask,(long)selector_filter,0};
	static long args[] = {0,(long)ev,(long)path,(long)name}, result[2];
	AESPB pb = {info,global,&query,out,start,result};
	if (gem(200,&pb) || !out[0] || !(out[1] & 8)) return 0;
	pb.control = flags;
	pb.intin = in;
	if (gem(200,&pb) || !out[0]) return 0;
	pb.control = open;
	if (gem(200,&pb) || !selector_seen || !result[0] || out[0] <= 0) return 0;
	args[0] = result[0];
	pb.addrin = args;
	pb.control = event;
	for (int i = 0; i < 3; ++i) {
		ev[0] = MU_KEYBD;
		ev[4] = i == 1;
		ev[5] = i == 2 ? 13 : 0x5000;
		if (gem(200,&pb) || ev[0] || out[0] != (i != 2)) return 0;
	}
	if (!out[1] || out[2] != 1 || result[0] != (long)mask ||
	    !equal_text(name,"First long name.txt")) return 0;
	pb.control = next;
	args[1] = (long)name;
	if (gem(200,&pb) || !out[0] || !equal_text(name,"Second long name.txt")) return 0;
	pb.control = close;
	if (gem(200,&pb) || !out[0]) return 0;
	pb.control = modal;
	pb.intin = in+2;
	pb.addrin = start;
	result[0] = result[1] = 0;
	(void)Cconws("OrthoTOS selector modal: READY\r\n");
	if (gem(200,&pb) || !out[1] || !result[0] || result[1] != (long)mask) return 0;
	pb.control = close;
	pb.addrin = result;
	return !gem(200,&pb) && out[0];
}

/* MagiC stacks its coordinates as words even when the native ABI would
 * promote scalar parameters. A by-value record builds the classic frame. */
struct font_frame {
	short x, y;
	const short *clip;
	int32_t id, size, ratio;
	const char *sample;
};
struct font_item {
	const void *next;
	void (__CDECL *display)(struct font_frame);
	int32_t id;
	short index;
	char mono, outline;
	short count;
	const char *full, *family, *style, *sizes;
	uint32_t reserved[4];
};
_Static_assert(sizeof(struct font_frame) == 24, "MagiC display arguments");
_Static_assert(sizeof(struct font_item) == 50, "MagiC font item");

static short *font_global;
static volatile unsigned font_previews;

static void __CDECL font_preview(struct font_frame frame)
{
	static short control[5] = {77,0,5,0,0}, out[5];
	AESPB pb = {control, font_global, NULL, out, NULL, NULL};
	if (frame.clip && frame.x >= frame.clip[0] && frame.x <= frame.clip[2] &&
	    frame.y >= frame.clip[1] && frame.y <= frame.clip[3] &&
	    frame.id == 0x12345678L && frame.size == 0x000c8000L && frame.ratio == 0x00018000L &&
	    frame.sample && equal_text(frame.sample, "Preview") && !gem(200, &pb) && out[0] > 0)
		++font_previews;
}

static int native_font_selector(short *global)
{
	static short control[5] = {77,0,5,0,0}, in[9], out[9];
	static const struct font_item font = {
		.display = font_preview, .id = 0x12345678L, .outline = 1,
		.full = "Custom Regular", .family = "Custom", .style = "Regular"
	};
	static intptr_t args[2] = {(intptr_t)"Preview", 0}, dialog;
	AESPB pb = {control, global, in, out, args, &dialog};

	if (gem(200, &pb) || out[0] <= 0) return 0;
	in[0] = out[0]; in[1] = 1; in[2] = 15; /* all font categories */
	control[0] = 180; control[1] = 4; control[2] = 0; control[3] = 2; control[4] = 1;
	if (gem(200, &pb) || !dialog) return 0;
	control[0] = 185; control[1] = control[2] = 1; control[4] = 0; /* add */
	args[0] = dialog; args[1] = (intptr_t)&font; in[0] = 0;
	if (gem(200, &pb) || !out[0]) return 0;
	control[0] = 182; control[1] = 9; control[3] = 1; /* open */
	in[0] = 0x1000; in[1] = in[2] = -1; /* FNTS_RATIO, centered */
	in[3] = 0x1234; in[4] = 0x5678; in[5] = 12; in[6] = (short)0x8000;
	in[7] = 1; in[8] = (short)0x8000;
	font_global = global;
	if (gem(200, &pb) || out[0] <= 0 || font_previews != 1) return 0;
	control[0] = 183; control[1] = 0; control[2] = 3; /* close */
	if (gem(200, &pb) || !out[0]) return 0;
	control[0] = 181; control[1] = control[2] = 1; /* delete */
	in[0] = 0;
	return !gem(200, &pb) && out[0];
}

enum { AES_TEST_PAGE = 4096 };

static void *aes_test_mapping_size(uintptr_t address, unsigned bytes)
{
	long result = trap_1_wllllll(GEMDOS_MMAP, address, bytes, PROT_READ | PROT_WRITE,
		MAP_PRIVATE | MAP_ANONYMOUS | (address ? MAP_FIXED_NOREPLACE : 0), -1, 0);
	return result > 0 ? (void *)result : NULL;
}

static void *aes_test_mapping(uintptr_t address)
{
	return aes_test_mapping_size(address, AES_TEST_PAGE);
}

static int bound_identity_test(void)
{
	unsigned char *block = aes_test_mapping_size(0, 3 * AES_TEST_PAGE);
	if (!block || trap_1_wlll(GEMDOS_MBINDALLOC, block, 3 * AES_TEST_PAGE, 0)) return 0;
	uint32_t original[3] = {1, 0, 0}, replacement[3] = {1, 0, 0};
	if (trap_1_wlll(GEMDOS_MBINDALLOC, block, MBLOCK_IDENTITY, original) ||
	    trap_1_wlll(GEMDOS_MPROT, block + AES_TEST_PAGE, AES_TEST_PAGE, PROT_READ) ||
	    Mshrink(block, 2 * AES_TEST_PAGE)) return 0;
	void *tail = aes_test_mapping((uintptr_t)(block + 2 * AES_TEST_PAGE));
	if (!tail || trap_1_wlll(GEMDOS_MBINDALLOC, tail, MBLOCK_IDENTITY, replacement) ||
	    (original[1] == replacement[1] && original[2] == replacement[2])) return 0;
	if (Mshrink(block, 32)) return 0;
	uint32_t within[3] = {32, 0, 0}, beyond[3] = {33, 0, 0};
	int ok = trap_1_wlll(GEMDOS_MBINDALLOC, block, MBLOCK_IDENTITY, within) == 0 &&
	         within[1] == original[1] && within[2] == original[2] &&
	         trap_1_wlll(GEMDOS_MBINDALLOC, block, MBLOCK_IDENTITY, beyond) < 0;
	return !Mfree(block) && !trap_1_wll(GEMDOS_MUNMAP, tail, AES_TEST_PAGE) && ok;
}

static int split_identity_test(void)
{
	volatile unsigned char *block = aes_test_mapping_size(0, 2 * AES_TEST_PAGE);
	if (!block) return 0;
	block[0] = 1;
	block[AES_TEST_PAGE] = 2;
	uint32_t before[3] = {2, 0, 0}, after[3] = {2, 0, 0};
	const volatile unsigned char *crossing = block + AES_TEST_PAGE - 1;
	int ok = !trap_1_wlll(GEMDOS_MBINDALLOC, crossing, MBLOCK_IDENTITY, before) &&
	         !trap_1_wlll(GEMDOS_MPROT, block, AES_TEST_PAGE, PROT_M68K_TEXTDATA) &&
	         !trap_1_wlll(GEMDOS_MBINDALLOC, crossing, MBLOCK_IDENTITY, after) &&
	         (before[1] || before[2]) && before[1] == after[1] && before[2] == after[2] &&
	         !trap_1_wlll(GEMDOS_MPROT, block + AES_TEST_PAGE, AES_TEST_PAGE, PROT_READ) &&
	         trap_1_wlll(GEMDOS_MBINDALLOC, crossing, MBLOCK_IDENTITY, after) < 0;
	return !trap_1_wll(GEMDOS_MUNMAP, block, 2 * AES_TEST_PAGE) && ok;
}

static void __CDECL inherited_aes(void *argument)
{
	static short control[5] = {10,0,1,0,0}, global[15], out[1];
	static AESPB pb = {control, global, NULL, out, NULL, NULL};
	short parent = (short)(uintptr_t)argument;
	/* Leave without appl_exit to exercise process retirement. */
	Pterm(gem(200, &pb) || out[0] <= 0 || out[0] == parent ? 1 : 0);
}

static int aes_child_status(ptos_clone_entry entry, void *argument, short expected)
{
	void *stack = (void *)Malloc(8192);
	if ((long)stack <= 0) return 0;
	int32_t pid = 0;
	static struct ptos_clone_args clone = {
		.flags = CLONE_VM, .stack_size = 8192
	};
	clone.entry = entry;
	clone.stack_base = stack;
	clone.argument = argument;
	clone.child_pid = &pid;
	long result = trap_1_wll(GEMDOS_PCLONE, &clone, sizeof(clone));
	long status = result > 0 && pid > 0 ? Pwaitpid(pid, 0, NULL) : -1;
	return Mfree(stack) == 0 && status == (((long)pid << 16) | expected);
}

static void __CDECL write_readonly_tree(void *argument)
{
	static short control[5] = {10,0,1,0,0}, global[15], in[8], out[1];
	intptr_t address[1] = {(intptr_t)argument};
	AESPB pb = {control, global, in, out, address, NULL};
	if (gem(200, &pb) || out[0] <= 0) Pterm(1);
	control[0] = 47; control[1] = 8; control[3] = 1; /* objc_change */
	in[6] = 1;
	gem(200, &pb);
	Pterm(2);
}

static int fixed_name_test(short *global, short app)
{
	static short control[5] = {18,1,3,1,0}, in[1] = {0}, out[3];
	char name[9];
	intptr_t address[1] = {(intptr_t)name};
	AESPB pb = {control, global, in, out, address, NULL};
	do {
		if (gem(200, &pb) || !out[0]) return 0;
		in[0] = 1;
	} while (out[2] != app);

	char *page = aes_test_mapping(0);
	if (!page) return 0;
	char *boundary = page + AES_TEST_PAGE - 8;
	for (unsigned i = 0; i < 8; ++i) boundary[i] = name[i];
	int ok = Maccess(boundary + 8, 1, 1) != 0;
	control[0] = 13; control[1] = 0; control[2] = 1;
	address[0] = (intptr_t)boundary;
	ok = ok && !gem(200, &pb) && out[0] == app;
	return trap_1_wll(GEMDOS_MUNMAP, page, AES_TEST_PAGE) == 0 && ok;
}

static int fix_test_resource(short *global, void *page)
{
	/* A minimal classic resource with a single box and one tree. */
	static const struct {
		RSHDR header;
		OBJECT object;
		uint32_t tree;
	} resource = {
		.header = {.rsh_object = 36, .rsh_trindex = 60, .rsh_nobs = 1,
		           .rsh_ntree = 1, .rsh_rssize = 64},
		.object = {-1,-1,-1,G_BOX,OF_LASTOB,0,{.index = 0x1100},0,0,8,1},
		.tree = 36
	};
	static short control[5] = {115,0,1,1,0}, out[1];
	intptr_t address[1] = {(intptr_t)page};
	AESPB pb = {control, global, NULL, out, address, NULL};
	for (unsigned i = 0; i < sizeof(resource); ++i)
		((volatile unsigned char *)page)[i] = ((const unsigned char *)&resource)[i];
	return !gem(200, &pb) && out[0] == 1;
}

static int resource_allocation_test(short *global)
{
	void *page = aes_test_mapping(0);
	if (!page) return 0;
	int ok = fix_test_resource(global, page);
	if (trap_1_wll(GEMDOS_MUNMAP, page, AES_TEST_PAGE) || !ok) return 0;
	page = aes_test_mapping((uintptr_t)page);
	if (!page) return 0;
	ok = fix_test_resource(global, page);
	return trap_1_wll(GEMDOS_MUNMAP, page, AES_TEST_PAGE) == 0 && ok;
}

static int legacy_aes_test(void)
{
	static short control[5], global[15], in[16], out[7];
	static intptr_t addresses[3];
	static AESPB pb = {control, global, in, out, addresses, NULL};
	static short vcontrol[15], vin[11] = {1,1,1,1,1,1,1,1,1,1,2};
	static short vout[45], vpoints[12];
	static VDIPB vdi = {vcontrol, vin, NULL, vout, vpoints};
	static USERBLK user = {redraw_callback, 0x1234};
	static OBJECT object = {-1,-1,-1,G_USERDEF,OF_LASTOB,0,{0},28,64,80,24};
	short app, workstation, window;

	if (gem(200, NULL) != -40) return 0;
	control[0] = 10; control[2] = 1; /* appl_init */
	if (gem(200, &pb) || (app = out[0]) <= 0 || global[2] != app) return 0;
	control[0] = 13; control[3] = 1; /* appl_find self */
	addresses[0] = 1;
	if (gem(200, &pb) || out[0] != app || !aes_child_status(inherited_aes, (void *)(uintptr_t)app, 0) ||
	    gem(200, &pb) || out[0] != app) return 0;
	(void)Cconws("OrthoTOS shared-VM AES client isolation: PASS\r\n");
	if (!fixed_name_test(global, app) || !resource_allocation_test(global) ||
	    !bound_identity_test() || !split_identity_test()) return 0;
	(void)Cconws("OrthoTOS bounded AES names and allocation identity: PASS\r\n");
	/* The classic word-array call must resolve the 16-bit event API. */
	control[0] = 25; control[1] = 16; control[2] = 7; /* evnt_multi */
	in[0] = MU_TIMER; in[14] = 1; addresses[0] = 0;
	if (gem(200, &pb) || out[0] != MU_TIMER) return 0;
	if (!staged_aes_test()) return 0;
	(void)Cconws("OrthoTOS staged AES launch metadata: PASS\r\n");
	if (!accessory_aes_test()) return 0;
	(void)Cconws("OrthoTOS redirected AES accessory startup: PASS\r\n");
	if (!legacy_shell_buffer(&pb, in, addresses)) return 0;
	if (!native_selector(global)) return 0;
	(void)Cconws("OrthoTOS native selector: PASS\r\n");
	if (!native_font_selector(global)) return 0;
	(void)Cconws("OrthoTOS native font selector callback: PASS\r\n");
	control[0] = 77; control[1] = control[3] = 0; control[2] = 5; /* graf_handle */
	if (gem(200, &pb) || (workstation = out[0]) <= 0 || !out[1] || !out[2]) return 0;
	vcontrol[0] = 100; vcontrol[3] = 11; vcontrol[6] = workstation;
	if (gem(115, &vdi) || !vcontrol[6] || vcontrol[6] == workstation) return 0;
	control[0] = 100; control[1] = 5; control[2] = 1; /* wind_create */
	in[0] = 1; in[1] = 24; in[2] = 32; in[3] = 160; in[4] = 96;
	if (gem(200, &pb) || out[0] <= 0) return 0;
	window = in[0] = out[0];
	control[0] = 101; /* wind_open */
	if (gem(200, &pb) || out[0] != 1) return 0;
	control[0] = 104; control[1] = 3; control[2] = 5; /* wind_get */
	in[0] = window; in[1] = WF_COLOR; in[2] = 3; /* W_NAME */
	if (gem(200, &pb) || out[0] != 1 || out[1] != in[2]) return 0;
	in[0] = 0; in[1] = WF_DCOLOR;
	if (gem(200, &pb) || out[0] != 1 || out[1] != in[2]) return 0;
	control[0] = 107; control[1] = control[2] = 1; in[0] = 1; /* BEG_UPDATE */
	if (gem(200, &pb) || out[0] != 1) return 0;
	control[0] = 104; control[1] = 2; control[2] = 5; /* WF_FIRSTXYWH */
	in[0] = window; in[1] = 11;
	if (gem(200, &pb) || out[0] != 1 || out[3] <= 0 || out[4] <= 0) return 0;
	control[0] = 42; control[1] = 6; control[2] = 1; control[3] = 1; /* objc_draw */
	in[0] = in[1] = 0;
	in[2] = out[1]; in[3] = out[2]; in[4] = out[3]; in[5] = out[4];
	object.ob_x = in[2]; object.ob_y = in[3];
	object.ob_spec.userblk = &user;
	addresses[0] = (intptr_t)&object;
	callback_vdi = &vdi;
	vcontrol[0] = 102; vcontrol[3] = 1; vin[0] = 1;
	if (gem(200, &pb) || out[0] != 1 || callback_count != 1) return 0;
	OBJECT *readonly = aes_test_mapping(0);
	if (!readonly) return 0;
	for (unsigned i = 0; i < sizeof(object); ++i)
		((volatile unsigned char *)readonly)[i] = ((const unsigned char *)&object)[i];
	if (trap_1_wlll(GEMDOS_MPROT, readonly, AES_TEST_PAGE, PROT_READ)) return 0;
	addresses[0] = (intptr_t)readonly;
	if (gem(200, &pb) || out[0] != 1 || callback_count != 2) return 0;
	control[0] = 44; control[1] = 1; control[2] = 3; /* objc_offset */
	if (gem(200, &pb) || out[0] != 1 || out[1] != object.ob_x || out[2] != object.ob_y) return 0;
	control[0] = 43; control[1] = 4; control[2] = 1; /* objc_find */
	in[2] = object.ob_x + 1; in[3] = object.ob_y + 1;
	if (gem(200, &pb) || out[0] != 0) return 0;
	addresses[0] = (intptr_t)&object;
	control[0] = 55; control[1] = control[2] = 3; /* form_keybd */
	in[0] = 0; in[1] = 0x1e61; in[2] = 88;
	if (gem(200, &pb) || out[0] != 1 || out[1] != in[2] || out[2] != in[1]) return 0;
	control[0] = 107; control[1] = control[2] = 1; control[3] = 0; in[0] = 0; /* END_UPDATE */
	if (gem(200, &pb) || out[0] != 1) return 0;
	control[0] = 102; in[0] = window; /* wind_close */
	if (gem(200, &pb) || out[0] != 1) return 0;
	control[0] = 103; /* wind_delete */
	if (gem(200, &pb) || out[0] != 1) return 0;
	vcontrol[0] = 101;
	if (gem(115, &vdi)) return 0;

	if (!aes_child_status(write_readonly_tree, readonly, MINT_SIGSEGV << 8) || readonly->ob_state ||
	    trap_1_wll(GEMDOS_MUNMAP, readonly, AES_TEST_PAGE)) return 0;
	(void)Cconws("OrthoTOS read-only classic object trees: PASS\r\n");
	control[0] = 19; control[1] = control[3] = 0; /* appl_exit */
	return gem(200, &pb) == 0 && out[0] == 1;
}
#endif

void graphics_test(void)
{
	if (gem(113, 0) != -1) goto failed;
#ifdef ORTHO_AES_TEST
	if (!legacy_aes_test()) goto failed;
	(void)Cconws("OrthoTOS legacy AES and VDI interleave: PASS\r\n");
#else
	if (gem(200, 0) != -1) goto failed;
#endif
#ifdef ORTHO_VDI_TEST
	static short control[15], in[20], points[4], out[45], ptsout[12];
	static VDIPB pb = {control, in, points, out, ptsout};
	static uint8_t pixels[64];
	static MFDB bitmap;
	MFDB *form = &bitmap;
#ifdef ORTHO_GDOS_TEST
	if (gem(-2, 0) != 0x5f46534d) goto failed;
#endif
	if (gem(115, 0) != -40) goto failed;
	in[0] = 1; in[8] = 1; in[9] = 2;
	control[0] = 1; control[3] = 11;
	if (gem(0x12340073, &pb) || !control[6] || control[4] != 45) goto failed;
	short parent = control[6];
#if CONF_WITH_USER_CALLBACKS
	if (!timer_test(&pb)) goto failed;
	(void)Cconws("OrthoTOS legacy VDI timer callback: PASS\r\n");
#endif
	control[0] = 100; control[5] = 1; control[3] = 20;
	bitmap.fd_addr = pixels; bitmap.fd_w = 2; bitmap.fd_h = 1;
	bitmap.fd_wdwidth = 1; bitmap.fd_nplanes = 32; in[11] = 1;
	control[7] = (uintptr_t)form >> 16;
	control[8] = (uintptr_t)form;
	if (gem(115, &pb) || !control[6] || control[6] == parent) goto failed;
	control[0] = 114; control[1] = 2; control[3] = 0; points[0] = points[2] = 1;
	if (gem(115, &pb) || pixels[2] || pixels[4] || pixels[5] || pixels[6] != 255)
		goto failed;
	control[0] = 101;
	if (gem(115, &pb)) goto failed;
	control[0] = 2; control[5] = 0; control[6] = parent;
	if (gem(115, &pb)) goto failed;
	if (!aline_test()) goto failed;
	(void)Cconws("OrthoTOS Line-A state, CCR and delegated pixels: PASS\r\n");
	(void)Cconws("OrthoTOS legacy VDI trap and bitmap: PASS\r\n");
#else
	if (gem(115, 0) != -1) goto failed;
#endif
	return;
failed:
	(void)Cconws("OrthoTOS legacy GEM trap: FAIL\r\n");
	Pterm(1);
}
