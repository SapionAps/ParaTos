/* A classic 68000 client. No native libaes linkage or delegated VDI surface. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <string.h>
#include <mint/basepage.h>
#include <mint/osbind.h>
#include <mint/mintbind.h>
#include "libaes.h"
#include "aesopcodes.h"
#include "vdipb.h"
#include "../../tos_errors.h"

static int16_t global[15], input[16], output[16];
static void *addresses[8], *result_address;

static long gem(uint32_t function, void *block)
{
	register uint32_t selector __asm__("d0") = function;
	register void *parameter __asm__("d1") = block;
	if (function == 200) {
		uint32_t before, after, canary;
		/* Model GFA's live evaluation data below A7, including in USERDEF. */
		__asm__ volatile ("move.l %%sp,%[before]\n\t"
			"move.l #0x13572468,-4(%%sp)\n\t"
			"trap #2\n\t"
			"move.l %%sp,%[after]\n\t"
			"move.l -4(%%sp),%[canary]"
			: "+d"(selector), "+d"(parameter), [before] "=&d"(before),
			  [after] "=d"(after), [canary] "=d"(canary)
			: : "a0", "a1", "a2", "cc", "memory");
		return before == after && canary == 0x13572468 ? (int32_t)selector : TOS_EIMBA;
	}
	__asm__ volatile ("trap #2" : "+d"(selector), "+d"(parameter) :
		: "a0", "a1", "a2", "cc", "memory");
	return (int32_t)selector;
}

static int aes_call(int16_t op, int16_t inputs, int16_t outputs, int16_t addr_inputs)
{
	int16_t control[5] = {op, inputs, outputs, addr_inputs, op == 112};
	void *block[6] = {control, global, input, output, addresses, &result_address};
	long status = gem(200,block);
	return status < 0 ? status : output[0];
}

#ifndef PTOS_TEST_IMAGE_FREE

/* Reserve space for the complete classic control array. */
static short vcontrol[15], vout[45], voutpoints[12];
static short vin[11] = {1,1,1,1,1,1,1,1,1,1,2};
static short vpoints[4];
static VDIPB vdi_block = {(VDICONTROL *)vcontrol,vin,vpoints,vout,voutpoints};
static int callback_count, in_place_overlay;
static short supervisor_parent_pid;
enum { SUPERVISOR_CHILD_FAILED = 1, SUPERVISOR_CHILD_IN_PLACE = 2 };

#ifdef PTOS_TEST_CLONED_GUESTS
static void peer_trap(void)
{
	short control[5] = {-1,0,1,0,0}, result = -1;
	void *block[6] = {control,NULL,NULL,&result,NULL,NULL};
	/* Reach the actual AES dispatcher without acquiring the parent's display lock. */
	Pterm(gem(200,block) == TOS_EINVFN && result == 0 ? 0 : 1);
}

static int run_stack_peer(void)
{
	static char tail[128];
	long address = Pexec(5,0L,tail,0L);
	if (address <= 0) return 0;
	BASEPAGE *child = (BASEPAGE *)address;
	void *environment = child->p_env;
	child->p_tbase = (void *)peer_trap;
	long pid = Mshrink(child,4096);
	if (!pid) pid = Pexec(106,0L,child,0L);
	if (pid > 0) return Pwaitpid((short)pid,0,0L) == (pid << 16);
	Mfree(environment);
	Mfree(child);
	return 0;
}
#endif

static long supervisor_probe(void)
{
	return 42;
}

static void supervisor_child(void)
{
	if (Supexec(supervisor_probe) != 42) Pterm(SUPERVISOR_CHILD_FAILED);
	Pterm(Pgetpid() == supervisor_parent_pid ? SUPERVISOR_CHILD_IN_PLACE : 0);
}

static int run_supervisor_child(void)
{
	char tail[128] = {0}, env[] = "AES_SUPERVISOR_CHILD=1\0";
	long address = Pexec(5,0L,tail,env);
	if (address <= 0) return 0;
	BASEPAGE *child = (BASEPAGE *)address;
	void *environment = child->p_env;
	child->p_tbase = (void *)supervisor_child;
	if (!Mshrink(child,4096)) {
		supervisor_parent_pid = Pgetpid();
		long status = Pexec(6,0L,child,0L);
		in_place_overlay = status == SUPERVISOR_CHILD_IN_PLACE;
		return status == 0 || in_place_overlay;
	}
	Mfree(environment);
	Mfree(child);
	return 0;
}

static int use_alternate_stack(void)
{
	static uint32_t alternate[256];
	short control[5] = {13,0,1,1,0}, app;
	void *self = (void *)1;
	void *block[6] = {control,global,NULL,&app,&self,NULL};
	register uint32_t selector __asm__("d0") = 200;
	register void *parameter __asm__("d1") = block;
	uint32_t saved, value;
	__asm__ volatile ("move.l %%sp,%[saved]\n\t"
		"lea 1024(%[stack]),%%sp\n\t"
		"move.l #0x13572468,-(%%sp)\n\t"
		"trap #2\n\t"
		"move.l (%%sp)+,%[value]\n\t"
		"movea.l %[saved],%%sp"
		: "+d"(selector), "+d"(parameter), [saved] "=&a"(saved), [value] "=&d"(value)
		: [stack] "a"(alternate)
		: "a0", "a1", "a2", "memory", "cc");
	return !selector && app == global[2] && value == UINT32_C(0x13572468);
}

static short redraw(PARMBLK *parameters)
{
	if (!parameters || parameters->pb_parm != 0x1234 || !use_alternate_stack()) return 0;
	/* Both the staged child and its environment originate inside a
	 * USERDEF reached from Supexec. The child has its own supervisor stack. */
	volatile uint32_t canary[2] = {UINT32_C(0x13572468), UINT32_C(0x24681357)};
	if (!run_supervisor_child() || parameters->pb_parm != 0x1234 ||
		canary[0] != UINT32_C(0x13572468) || canary[1] != UINT32_C(0x24681357)) return 0;
#ifdef PTOS_TEST_CLONED_GUESTS
	/* Keep this invocation live across a CPU handoff to another 68k task. */
	if (in_place_overlay || !run_stack_peer() || parameters->pb_parm != 0x1234) return 0;
#endif
	short control[5] = {13,0,1,1,0}, app;
	void *self = (void *)1;
	void *block[6] = {control,global,NULL,&app,&self,NULL};
	if (gem(200,block) || app != global[2]) return 0;
	/* USERDEF can pass strings and buffers on the AES stack to GEMDOS. */
	char path[] = "C:\\PTOS.INI", header[4];
	long fd = Fopen(path,0);
	if (fd < 0) return 0;
	long count = Fread(fd,sizeof(header),header);
	if (Fclose(fd) || count != sizeof(header) || memcmp(header,"[bin",sizeof(header)))
		return 0;
	vcontrol[0] = 114; /* vr_recfl */
	vcontrol[1] = 2;
	vcontrol[3] = 0;
	vpoints[0] = parameters->pb_xc + 1;
	vpoints[1] = parameters->pb_yc + 1;
	vpoints[2] = vpoints[0] + 8;
	vpoints[3] = vpoints[1] + 8;
	if (!gem(115,&vdi_block)) callback_count++;
	return 0;
}

static long supervisor_draw(void)
{
	return aes_call(42,6,1,1); /* objc_draw */
}

static int draw(short workstation)
{
	static USERBLK user = {redraw,0x1234};
	static OBJECT object = {-1,-1,-1,G_USERDEF,OF_LASTOB,0,{0},0,0,40,20};
	vcontrol[0] = 100;
	vcontrol[3] = 11;
	vcontrol[6] = workstation;
	if (gem(115,&vdi_block) || !vcontrol[6] || vcontrol[6] == workstation) return 20;

	input[0] = NAME; input[1] = 24; input[2] = 32; input[3] = 160; input[4] = 96;
	short window = aes_call(100,5,1,0); /* wind_create */
	if (window <= 0) return 21;
	input[0] = window;
	if (aes_call(101,5,1,0) != 1) return 22; /* wind_open */
	input[0] = BEG_UPDATE;
	if (aes_call(107,1,1,0) != 1) return 23;
	input[0] = window;
	input[1] = WF_FIRSTXYWH;
	if (aes_call(104,2,5,0) != 1 || output[3] <= 0 || output[4] <= 0) return 24;
	input[0] = input[1] = 0;
	input[2] = output[1]; input[3] = output[2]; input[4] = output[3]; input[5] = output[4];
	object.ob_x = input[2];
	object.ob_y = input[3];
	object.ob_spec.userblk = &user;
	addresses[0] = &object;
	if (Supexec(supervisor_draw) != 1 || callback_count != 1) return 25;
	vcontrol[0] = 105; /* v_get_pixel through the same active target */
	vcontrol[1] = 1;
	if (gem(115,&vdi_block) || vcontrol[4] != 2) return 26;
	input[0] = END_UPDATE;
	if (aes_call(107,1,1,0) != 1) return 27;
	input[0] = window;
	if (aes_call(102,1,1,0) != 1 || aes_call(103,1,1,0) != 1) return 28;
	vcontrol[0] = 101;
	vcontrol[1] = 0;
	return gem(115,&vdi_block) ? 29 : 0;
}

static int paint_drag_work(short window, long color)
{
	input[0] = BEG_UPDATE;
	if (aes_call(107,1,1,0) != 1) return 60;
	input[0] = window; input[1] = WF_FIRSTXYWH;
	if (aes_call(104,2,5,0) != 1 || output[3] <= 0 || output[4] <= 0) return 61;
	OBJECT box = {-1,-1,-1,G_BOX,OF_LASTOB,0,{.index = color},
		output[1],output[2],output[3],output[4]};
	addresses[0] = &box;
	input[0] = input[1] = 0;
	memcpy(input + 2,output + 1,4 * sizeof(*input));
	if (aes_call(42,6,1,1) != 1) return 62;
	input[0] = END_UPDATE;
	if (aes_call(107,1,1,0) != 1) return 63;
	return 0;
}

/* The runner holds the button until it observes the moved backing in scanout. */
static int check_drag(void)
{
	long check = Fopen("C:\\MOVE.CHK",0);
	if (check < 0) return 0;
	Fclose(check);

	/* Paint a marker to the right of the probes on the same scanout row.
	 * The runner waits for that row before capturing the backdrop. */
	input[0] = NAME;
	input[1] = 430; input[2] = 32; input[3] = 160; input[4] = 96;
	short anchor = aes_call(100,5,1,0);
	if (anchor <= 0) return 65;
	input[0] = anchor;
	if (aes_call(101,5,1,0) != 1) return 66;
	int status = paint_drag_work(anchor,0x1173);
	if (status) return status;
	puts("68k AES drag: BACKDROP");
	if (aes_call(20,0,1,0) <= 0) return 67; /* evnt_keybd */
	input[0] = anchor;
	if (aes_call(102,1,1,0) != 1 || aes_call(103,1,1,0) != 1) return 68;

	input[0] = NAME | MOVER;
	input[1] = 24; input[2] = 32; input[3] = 160; input[4] = 96;
	short window = aes_call(100,5,1,0);
	if (window <= 0) return 55;
	input[0] = window;
	if (aes_call(101,5,1,0) != 1) return 56;

	int16_t message[8];
	for (;;) {
		addresses[0] = message;
		if (aes_call(23,0,1,1) != 1) return 57;
		if (message[0] == WM_MOVED) {
			if (message[3] != window || message[4] != 224 || message[5] != 32 ||
			    message[6] != 160 || message[7] != 96) return 58;
			input[0] = window; input[1] = WF_CURRXYWH;
			memcpy(input + 2,message + 4,4 * sizeof(*input));
			if (aes_call(105,6,1,0) != 1) return 59;
			break;
		}
		if (message[0] != WM_REDRAW || message[3] != window) continue;
		int status = paint_drag_work(window,0x1172);
		if (status) return status;
	}
	input[0] = window;
	if (aes_call(102,1,1,0) != 1 || aes_call(103,1,1,0) != 1) return 64;
	puts("68k AES drag: PASS");
	return 0;
}

/* The on-disk RSC uses big-endian metadata and image-relative offsets. */
typedef struct {
	RSHDR header;
	OBJECT object;
	TEDINFO ted;
	uint32_t tree;
	char text[8], format[8], valid[8];
} resource;

static int load_resource(void)
{
	static resource r = {
		.header = {
			.rsh_object = offsetof(resource,object),
			.rsh_tedinfo = offsetof(resource,ted),
			.rsh_trindex = offsetof(resource,tree),
			.rsh_string = offsetof(resource,text),
			.rsh_nobs = 1, .rsh_ntree = 1, .rsh_nted = 1,
			.rsh_rssize = sizeof(resource)
		},
		.object = {-1,-1,-1,G_TEXT,OF_LASTOB,0,{.index = offsetof(resource,ted)},0,0,8,1},
		.ted = {
			.te_ptext = (char *)offsetof(resource,text),
			.te_ptmplt = (char *)offsetof(resource,format),
			.te_pvalid = (char *)offsetof(resource,valid),
			.te_font = 3, .te_just = 0, .te_color = 0x1180,
			.te_txtlen = 8, .te_tmplen = 8
		},
		.tree = offsetof(resource,object),
		.text = "AES", .format = "_______", .valid = "XXXXXXX"
	};
	char filename[] = "C:\\IMAGE.RSC";
	long handle = Fcreate(filename,0);
	if (handle < 0) return 30;
	long bytes = Fwrite(handle,sizeof(r),&r);
	if (Fclose(handle) || bytes != sizeof(r)) return 31;
	addresses[0] = filename;
	if (aes_call(110,0,1,1) != 1) return 32;
	input[0] = R_TREE;
	input[1] = 0;
	if (aes_call(112,2,1,0) != 1 || !result_address) return 33;
	const OBJECT *tree = result_address;
	if (tree->ob_type != G_TEXT || tree->ob_width <= 8 ||
	    !tree->ob_spec.tedinfo || tree->ob_spec.tedinfo->te_ptext[0] != 'A')
		return 34;
	if (aes_call(111,0,1,0) != 1 || Fdelete(filename)) return 35;
	return 0;
}

/* A version 4 RSC with a placeholder table and one packed colour icon. */
typedef struct {
	RSHDR header;
	OBJECT object;
	uint32_t tree;
	uint32_t length, colours, palette;
	uint32_t table[2];
	ICONBLK mono;
	uint32_t variants;
	uint16_t pixels, mask;
	char label[12];
	uint16_t planes;
	uint32_t colour_data, colour_mask, selected_data, selected_mask, next;
	uint16_t colour_pixels, colour_bits;
} colour_resource;

static int fix_colour_resource(void)
{
	static colour_resource r = {
		.header = {
			.rsh_vrsn = 4, .rsh_object = offsetof(colour_resource,object),
			.rsh_trindex = offsetof(colour_resource,tree), .rsh_nobs = 1,
			.rsh_ntree = 1, .rsh_rssize = offsetof(colour_resource,length)
		},
		.object = {-1,-1,-1,G_CICON,OF_LASTOB,0,{.index = 0},0,0,8,1},
		.tree = offsetof(colour_resource,object),
		.length = sizeof(colour_resource), .colours = offsetof(colour_resource,table),
		.table = {0,UINT32_MAX}, .mono = {.ib_wicon = 16, .ib_hicon = 1},
		.variants = 1, .pixels = 0x8000, .mask = 0xffff, .label = "icon",
		.planes = 1, .colour_pixels = 0x4000, .colour_bits = 0xffff
	};
	addresses[0] = &r;
	if (aes_call(115,0,1,1) != 1 || aes_call(115,0,1,1) != 0) return 36;
	input[0] = R_TREE;
	input[1] = 0;
	if (aes_call(112,2,1,0) != 1 || result_address != &r.object) return 37;
	/* Some classic callers provide addrout but leave its count at zero. */
	int16_t control[5] = {112,2,1,0,0};
	void *block[6] = {control,global,input,output,addresses,&result_address};
	result_address = NULL;
	output[0] = 0;
	if (gem(200,block) || output[0] != 1 || result_address != &r.object ||
	    control[4] != 0) return 40;
	control[4] = 2;
	result_address = NULL;
	if (gem(200,block) != TOS_EINVFN || result_address) return 41;
	control[4] = 0;
	block[5] = NULL;
	if (gem(200,block) != TOS_EIMBA) return 42;
	const CICONBLK *icon = r.object.ob_spec.ciconblk;
	if (!icon || r.table[0] != (uintptr_t)icon || icon->monoblk.ib_wicon != 16 ||
	    (uint16_t)icon->monoblk.ib_pdata[0] != 0x8000 || !icon->mainlist ||
	    icon->mainlist->num_planes != 1 || icon->mainlist->col_data[0] != 0x4000)
		return 38;
	return aes_call(111,0,1,0) == 1 ? 0 : 39;
}

static int check_stream_and_storage(short application)
{
	static const char payload[] = "abcdefghijklmnop";
	char buffer[sizeof(payload)] = {0};

	input[0] = application;
	input[1] = sizeof(payload)-1;
	addresses[0] = (void *)payload;
	if (aes_call(12,2,1,1) != 1) return 43; /* appl_write */
	input[1] = 7;
	addresses[0] = buffer;
	if (aes_call(11,2,1,1) != 1) return 44; /* appl_read */
	input[1] = 9;
	addresses[0] = buffer+7;
	if (aes_call(11,2,1,1) != 1 || strcmp(buffer,payload)) return 45;

	input[0] = sizeof(payload);
	addresses[0] = (void *)payload;
	if (aes_call(123,1,1,1) != 1) return 46; /* shel_put */
	addresses[0] = buffer;
	memset(buffer,0,sizeof(buffer));
	if (aes_call(122,1,1,1) != 1 || strcmp(buffer,payload)) return 47;

	input[0] = 0;
	input[1] = WF_DCOLOR;
	input[2] = W_NAME;
	input[3] = 0x1180;
	input[4] = -1;
	input[5] = 0;
	if (aes_call(105,6,1,0) != 1) return 48; /* wind_set persists the colours. */
	long fd = Fopen("C:\\AESET1.DAT",0);
	if (fd < 0) fd = Fopen("C:\\AESET0.DAT",0);
	if (fd < 0) return 49;
	long count = Fread(fd,4,buffer);
	return Fclose(fd) || count != 4 || memcmp(buffer,"AES1",4) ? 50 : 0;
}

#endif

#ifdef PTOS_TEST_NATIVE_AES_TREE
static int check_native_object_ops(void)
{
	OBJECT tree[] = {
		{ -1, 1, 2, G_BOX, 0, 0, { 0 }, 10, 20, 100, 100 },
		{ 2, -1, -1, G_BOX, 0, 0, { 0 }, 5, 6, 40, 40 },
		{ 0, -1, -1, G_BOX, LASTOB, 0, { 0 }, 5, 6, 40, 40 },
	};
	addresses[0] = tree;
	input[0] = 2;
	if (aes_call(OBJC_OFFSET, 1, 3, 1) != 1 || output[1] != 15 || output[2] != 26)
		return 101;
	input[0] = 0;
	input[1] = 1;
	input[2] = 16;
	input[3] = 27;
	if (aes_call(OBJC_FIND, 4, 1, 1) != 2)
		return 102;
	input[0] = 2;
	input[1] = 0;
	if (aes_call(OBJC_ORDER, 2, 1, 1) != 1 || tree[0].ob_head != 2 || tree[0].ob_tail != 1)
		return 103;
	if (aes_call(OBJC_DELETE, 1, 1, 1) != 1 || tree[0].ob_head != 1 || tree[0].ob_tail != 1)
		return 104;
	input[0] = 0;
	input[1] = 2;
	if (aes_call(OBJC_ADD, 2, 1, 1) != 1 || tree[0].ob_tail != 2 || tree[1].ob_next != 2)
		return 105;
	if (aes_call(FORM_CENTER, 0, 5, 1) != 1 || output[3] != 100 || output[4] != 100 ||
	    output[1] != tree[0].ob_x || output[2] != tree[0].ob_y)
		return 106;
	tree[2].ob_x = 0x0200;
	input[0] = 2;
	if (aes_call(RSRC_OBFIX, 1, 1, 1) != 1 || tree[2].ob_x != 2)
		return 107;
	input[0] = 2;
	input[1] = 1;
	if (aes_call(MENU_ICHECK, 2, 1, 1) != 1 || !(tree[2].ob_state & CHECKED))
		return 108;
	input[1] = 0;
	if (aes_call(MENU_IENABLE, 2, 1, 1) != 1 || !(tree[2].ob_state & DISABLED))
		return 109;
	input[6] = 0;
	input[7] = 0;
	if (aes_call(OBJC_CHANGE, 8, 1, 1) != 1 || tree[2].ob_state)
		return 110;
	puts("68k native AES object operations: PASS");
	return 0;
}
#endif

#ifdef PTOS_TEST_IMAGE_FREE
static int check_native_resource(void)
{
	struct {
		uint16_t header[18];
		OBJECT object;
		uint32_t tree;
	} rsc = {
		{ [1] = 36, [9] = 60, [10] = 1, [11] = 1, [17] = 64 },
		{ -1, -1, -1, G_BOX, LASTOB, 0, { 0 }, 3, 5, 6, 8 },
		36,
	};
	long fd = Fcreate("NATIVE.RSC", 0);
	if (fd < 0 || Fwrite(fd, sizeof(rsc), &rsc) != sizeof(rsc) || Fclose(fd))
		return 121;
	addresses[0] = "NATIVE.RSC";
	if (aes_call(RSRC_LOAD, 0, 1, 1) != 1)
		return 122;
	input[0] = R_TREE;
	input[1] = 0;
	if (aes_call(RSRC_GADDR, 2, 1, 0) != 1 || !result_address ||
	    ((OBJECT *)result_address)->ob_flags != LASTOB)
		return 123;
	OBJECT *root = result_address;
	input[0] = R_OBSPEC;
	addresses[0] = NULL;
	if (aes_call(RSRC_SADDR, 2, 1, 1) != 1)
		return 124;
	addresses[0] = root;
	input[0] = 0; /* FMD_START */
	input[1] = input[2] = input[5] = input[6] = 0;
	input[3] = input[7] = 320;
	input[4] = input[8] = 200;
	if (aes_call(FORM_DIAL, 9, 1, 0) != 1)
		return 128;
	input[0] = input[1] = input[2] = input[3] = 0;
	input[4] = 320;
	input[5] = 200;
	int drawn = aes_call(OBJC_DRAW, 6, 1, 1);
	input[0] = 3; /* FMD_FINISH */
	input[5] = 0;
	if (aes_call(FORM_DIAL, 9, 1, 0) != 1 || drawn != 1)
		return 129;
	if (aes_call(RSRC_FREE, 0, 1, 0) != 1 || aes_call(RSRC_FREE, 0, 1, 0) != 0)
		return 125;
	addresses[0] = &rsc;
	if (aes_call(115, 0, 1, 1) != 1)
		return 126;
	input[0] = R_TREE;
	if (aes_call(RSRC_GADDR, 2, 1, 0) != 1 || result_address != &rsc.object)
		return 127;
	return 0;
}

int main(void)
{
	int client = aes_call(APPL_INIT, 0, 1, 0);
	if (client <= 0 || global[0] != 0x0400 || global[2] != client ||
	    aes_call(APPL_INIT, 0, 1, 0) != client)
		return 111;
	if (aes_call(GRAF_HANDLE, 0, 5, 0) <= 0 || output[1] <= 0 || output[2] <= 0)
		return 112;
	int status = check_native_object_ops();
	if (!status)
		status = check_native_resource();
	if (status) {
		printf("68k image-free AES failed: %d\n", status);
		return status;
	}
	memset(input, 0, sizeof(input));
	input[0] = MU_TIMER;
	input[14] = 5;
	addresses[0] = NULL;
	int events = aes_call(EVNT_MULTI, 16, 7, 1);
	if (events <= 0 || !(events & MU_TIMER))
		return 114;
	input[0] = 5;
	if (aes_call(EVNT_TIMER, 2, 1, 0) != 1)
		return 115;
	if (aes_call(APPL_EXIT, 0, 1, 0) != 1 || global[2] != -1)
		return 113;
	puts("68k image-free native AES: PASS");
	return 0;
}
#else
int main(void)
{
	int staged = getenv("AES_IMAGE_STAGED") != NULL;
	if (staged && Dsetpath("C:\\")) return 51;
	long available = (long)Malloc(-1);
	char *arena = (char *)Malloc(available);
	if (available <= 0 || (long)arena <= 0 || (uintptr_t)arena + available > 0x00e00000UL ||
	    Mfree((void *)0x00e00000UL) != -40L) return 9;
	arena[available-1] = 'Z';
	if (*(const volatile uint32_t *)0x00e00000UL != 0x41455349 || Mfree(arena)) return 8;
	int application = aes_call(10, 0, 1, 0); /* appl_init */
	if (application <= 0 || global[0] != 0x0400) {
		printf("guest AES appl_init returned %d\n", application);
		return 10;
	}
	if (staged) {
		char resource_path[128] = "AES.FND";
		addresses[0] = resource_path;
		if (aes_call(124,0,1,1) != 1 || strcmp(resource_path,"C:\\GUEST\\AES.FND")) {
			printf("guest AES shel_find returned path %s\n", resource_path);
			return 52;
		}
	}
	if (getenv("AES_IMAGE_CHILD")) {
		/* The native PROCESS and emulator teardown clean up this endpoint. */
		return aes_call(77,0,5,0) > 0 ? 0 : 14;
	}
	if (aes_call(77, 0, 5, 0) <= 0 || output[1] <= 0 || output[2] <= 0)
		return 11; /* graf_handle */
	short workstation = output[0];
	input[0] = 20;
	input[1] = 0;
	if (aes_call(24, 2, 1, 0) != 1) return 12; /* evnt_timer */
#ifdef PTOS_TEST_NATIVE_AES_TREE
	int native_status = check_native_object_ops();
	if (native_status) return native_status;
#endif
	int status = load_resource();
	if (status) return status;
	status = fix_colour_resource();
	if (status) return status;
	status = check_stream_and_storage(application);
	if (status) return status;
	status = check_drag();
	if (status) return status;
	status = draw(workstation);
	if (status) return status;
	if (in_place_overlay) {
		/* The focused overlay check completed inside the live USERDEF. */
		puts("68k AES in-place supervisor overlay: PASS");
	} else {
		/* These launches require separate native PROCESSes and AES endpoints. */
		static char command_tail[128];
		static char staged_environment[] = "AES_IMAGE_CHILD=yes\0AES_IMAGE_STAGED=yes\0";
		if (Dsetpath("C:\\GUEST")) return 53;
		long child = Pexec(3,"AES.TOS",command_tail,staged_environment);
		if (child <= 0) return 15;
		if (Dsetpath("C:\\")) return 54;
		if (Pexec(6,NULL,(void *)child,NULL)) return 16;
		addresses[0] = (void *)1;
		if (aes_call(13,0,1,1) != application) return 17;
	}
#ifdef PTOS_TEST_AES_NATIVE_LAUNCH
	{
		static char command_tail[128];
		static char environment[] = "AES_IMAGE_CHILD=yes\0";
		static char command[] = "C:\\AES.TOS";
		static SHELW launch = {.newcmd = command, .env = environment};
		addresses[0] = &launch;
		addresses[1] = command_tail;
		input[0] = SWM_LAUNCHNOW | SW_ENVIRON;
		input[1] = GEMAPP;
		input[2] = SHW_IMMED;
		int pid = aes_call(121,3,1,2); /* shel_write */
		if (pid <= 0) { printf("shel_write returned %d\n",pid); return 18; }
		if (Pwaitpid(pid,0,0L) != ((long)pid << 16)) return 19;
	}
#endif
	if (aes_call(19, 0, 1, 0) != 1) return 13; /* appl_exit */
	puts("68k AES image: PASS");
	return 0;
}

#endif
