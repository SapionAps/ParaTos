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


#ifdef FNTS_CREATE
#include "libaes_fnts.h"

static volatile int previews;
static EVNT *current_font_event;

/* The fixture compiler pads 16-bit scalar arguments to 32-bit slots.
 * A by-value record supplies the original 24-byte MagiC stack layout. */
struct font_frame {
	short x, y;
	short *clip;
	int32_t id, size, ratio;
	char *sample;
};
_Static_assert(sizeof(struct font_frame) == 24, "MagiC font display frame");

static void font_preview(struct font_frame frame)
{
	const short *clip = frame.clip;
	if (clip && frame.x >= clip[0] && frame.x <= clip[2] &&
	    frame.y >= clip[1] && frame.y <= clip[3] && frame.id == INT32_C(0x12345678) &&
	    frame.size == INT32_C(0x000c8000) && frame.ratio == INT32_C(0x00018000) &&
	    !strcmp(frame.sample,"Preview") && aes_call(GRAF_HANDLE,0,5,0) > 0) {
		++previews;
		if (current_font_event) current_font_event->mwhich ^= MU_TIMER|MU_M1;
	}
}

static int check_font_selector(void)
{
	int16_t control[5] = {FNTS_CREATE,4,0,2,1};
	int16_t in[9] = {0,1,FNTS_BTMP|FNTS_MONO|FNTS_OUTL|FNTS_PROP,0}, out[10] = {0};
	void *args[4] = {"Preview", NULL}, *dialog = NULL;
	void *block[6] = {control,global,in,out,args,&dialog};
	FNTS_ITEM font = {.id = INT32_C(0x12345678),
	                  .outline = 1, .full_name = "Custom Regular",
	                  .family_name = "Custom", .style_name = "Regular"};
	void (*display)(struct font_frame) = font_preview;
	EVNT ev = {0};
	memcpy(&font.display,&display,sizeof(display));
	if (aes_call(GRAF_HANDLE,0,5,0) <= 0) return 220;
	in[0] = output[0];
	out[0] = 12345;
	if (gem(200,block) < 0 || !dialog || out[0] != 12345) return 221;

	args[0] = dialog; args[1] = &font;
	control[0] = FNTS_SET_OP; control[1] = control[2] = 1; control[3] = 2; control[4] = 0;
	in[0] = 0;
	if (gem(200,block) < 0 || out[0] != 1) return 222;

	control[0] = FNTS_OPEN; control[1] = 9; control[3] = 1;
	in[0] = FNTS_RATIO; in[1] = in[2] = -1;
	in[3] = 0x1234; in[4] = 0x5678; in[5] = 12; in[6] = (int16_t)0x8000;
	in[7] = 1; in[8] = (int16_t)0x8000;
	if (gem(200,block) < 0 || out[0] <= 0 || previews != 1) return 223;
	int16_t window = out[0];
	ev.mwhich = MU_MESAG|MU_TIMER; ev.msg[0] = WM_REDRAW; ev.msg[3] = window;
	args[1] = &ev;
	control[0] = FNTS_EVNT; control[1] = 0; control[2] = 8; control[3] = 2;
	current_font_event = &ev;
	out[9] = 12345;
	if (gem(200,block) >= 0 || previews != 1 || ev.mwhich != (MU_MESAG|MU_TIMER)) return 224;
	control[2] = 9;
	if (gem(200,block) < 0 || out[0] != 1 || out[1] || previews != 2 || ev.mwhich != MU_M1 ||
	    out[3] != 0x1234 || out[4] != 0x5678 || out[5] != 12 || (uint16_t)out[6] != 0x8000 ||
	    out[7] != 1 || (uint16_t)out[8] != 0x8000 || out[9] != 12345) return 225;
	current_font_event = NULL;

	input[0] = window;
	if (aes_call(WIND_CLOSE,1,1,0) != 1) return 226;
	control[0] = FNTS_CLOSE; control[2] = 3; control[3] = 1;
	if (gem(200,block) < 0 || !out[0]) return 226;
	control[0] = FNTS_SET_OP; control[1] = 1; control[2] = 0;
	in[0] = 1; out[0] = 12345;
	if (gem(200,block) < 0 || out[0] != 12345) return 227;
	control[0] = FNTS_DELETE; control[2] = 1; in[0] = 0;
	if (gem(200,block) < 0 || !out[0]) return 228;
	puts("68k AES font selector: PASS");
	return 0;
}
#endif

static volatile int filtered;

static short selector_filter(char *path, char *name, XFSL_XATTR *attr)
{
	if (!strcmp(path, "C:\\GUEST\\Long directory name\\") && strlen(name) == 255 &&
	    attr->size == 3 && aes_call(GRAF_HANDLE, 0, 5, 0) > 0)
		++filtered;
	return 1;
}

static int check_selector(void)
{
	char path[256] = "C:\\GUEST\\Long directory name\\", name[257] = "", mask[] = "*.txt\0";
	int16_t in[] = {0, 0, sizeof(path), 256, SORTBYNAME, GETMULTI}, out[4];
	int16_t open[] = {FSLX_OPEN,6,1,6,1}, event[] = {FSLX_EVNT,0,4,4,1};
	int16_t next[] = {FSLX_GETNXTFILE,0,1,2,0}, close[] = {FSLX_CLOSE,0,1,1,0};
	int16_t modal[] = {FSLX_DO,4,4,6,2};
	void *start[] = {"Selector", path, name, mask, selector_filter, NULL}, *results[2];
	void *block[] = {open,global,in,out,start,results};
	input[0] = 7;
	if (aes_call(APPL_GETINFO,1,5,0) != 1 || !(output[1] & 8)) return 201;
	input[0] = input[1] = 0;
	if (aes_call(FSLX_SET_FLAGS,2,2,0) != 1) return 202;
	/* Reject truncated arrays before calling the guest filter or opening a dialog. */
	open[3] = 5;
	if (gem(200,block) >= 0 || filtered) return 211;
	open[3] = 6;
	block[0] = modal;
	modal[4] = 1;
	if (gem(200,block) >= 0 || filtered) return 212;
	modal[4] = 2;
	name[256] = '!';
	for (int round = 0; round < 2; ++round) {
		name[0] = 0;
		block[0] = open;
		block[4] = start;
		if (gem(200,block) < 0 || !results[0] || out[0] <= 0) return 203;
		if (filtered != round+1) return 204;
		EVNT ev = {0};
		void *args[] = {results[0], &ev, path, name};
		block[0] = event;
		block[4] = args;
		for (int i = 0; i < 3; ++i) {
			ev.mwhich = MU_KEYBD | MU_TIMER;
			ev.key = i == 2 ? 13 : 0x5000;
			ev.kstate = i == 1;
			if (gem(200,block) < 0 || ev.mwhich != MU_TIMER || out[0] != (i != 2)) return 205;
		}
		if (!out[1] || out[2] != 1 || results[0] != mask || name[0] != 'A' ||
		    strlen(name) != 255 || name[256] != '!') return 206;
		block[0] = next;
		args[1] = name;
		if (gem(200,block) < 0 || !out[0] || strcmp(name,"Second file.txt")) return 207;
		block[0] = close;
		if (gem(200,block) < 0 || !out[0]) return 208;
	}
	long check = Fopen("C:\\MOVE.CHK",0);
	if (check >= 0) {
		Fclose(check);
		block[0] = modal;
		block[2] = in+2;
		block[4] = start;
		results[0] = results[1] = NULL;
		puts("68k AES selector: READY");
		if (gem(200,block) < 0 || !out[1] || !results[0] || results[1] != mask) return 209;
		block[0] = close;
		block[4] = results;
		if (gem(200,block) < 0 || !out[0]) return 210;
	}
	puts("68k AES selector: PASS");
	return 0;
}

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

static int check_slidebox(void)
{
	OBJECT tree[] = {
		{NIL,1,1,G_IBOX,0,NORMAL,{0},200,20,180,40},
		{0,2,2,G_BOX,0,NORMAL,{.index = 0x1170},60,12,100,16},
		{1,NIL,NIL,G_BOX,0,NORMAL,{.index = 0x1170},0,0,20,16},
		{NIL,NIL,NIL,G_USERDEF,LASTOB,NORMAL,{.userblk = NULL},0,0,1,1},
	};
	addresses[0] = tree;
	input[0] = ROOT; /* The root is an ancestor, but not the thumb's parent. */
	input[1] = 2;
	input[2] = 0;
	if (aes_call(GRAF_SLIDEBOX, 3, 1, 1) != 0) return 153;

	long check = Fopen("C:\\MOVE.CHK",0);
	if (check < 0) return 0;
	Fclose(check);
	input[0] = BEG_MCTRL;
	if (aes_call(WIND_UPDATE, 1, 1, 0) != 1) return 154;
	puts("68k AES slidebox: READY");
	input[0] = input[1] = input[2] = 1;
	if (aes_call(EVNT_BUTTON, 3, 5, 0) != 1) return 158;
	puts("68k AES slidebox: PRESSED");
	input[0] = 1;
	input[1] = 2;
	input[2] = 0;
	const int position = aes_call(GRAF_SLIDEBOX, 3, 1, 1);
	input[0] = END_MCTRL;
	if (aes_call(WIND_UPDATE, 1, 1, 0) != 1 || position != 500) {
		printf("68k AES slidebox position: %d\n", position);
		return 155;
	}
	puts("68k AES slidebox: PASS");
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
enum { RSC_ICON_WIDTH = 512, RSC_ICON_HEIGHT = 512, RSC_ICON_WORDS = (RSC_ICON_WIDTH / 16) * RSC_ICON_HEIGHT };
typedef struct {
	RSHDR header;
	OBJECT object;
	uint32_t tree;
	uint32_t length, colours, palette;
	uint32_t table[2];
	ICONBLK mono;
	uint32_t variants;
	uint16_t pixels[RSC_ICON_WORDS], mask[RSC_ICON_WORDS];
	char label[12];
	uint16_t planes;
	uint32_t colour_data, colour_mask, selected_data, selected_mask, next;
	uint16_t colour_pixels[RSC_ICON_WORDS], colour_bits[RSC_ICON_WORDS];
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
		.table = {0,UINT32_MAX}, .mono = {.ib_wicon = RSC_ICON_WIDTH, .ib_hicon = RSC_ICON_HEIGHT},
		.variants = 1, .pixels = {0x8000}, .mask = {0xffff}, .label = "icon",
		.planes = 1, .colour_pixels = {0x4000}, .colour_bits = {0xffff}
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
	if (!icon || r.table[0] != (uintptr_t)icon || icon->monoblk.ib_wicon != RSC_ICON_WIDTH ||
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

	int16_t message[8] = {0x1234, application, 0, 0x5678};
	input[0] = application;
	input[1] = sizeof(message);
	addresses[0] = message;
	if (aes_call(APPL_WRITE, 2, 1, 1) != 1) return 160;
	memset(message, 0, sizeof(message));
	if (aes_call(EVNT_MESAG, 0, 1, 1) != 1 || message[0] != 0x1234 ||
	    message[1] != application || message[3] != 0x5678) return 161;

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


static OBJECT *expected_callback_tree;
static int callback_seen, nested_seen;
static int16_t callback_workstation;

static long callback_supervisor(void)
{
	return Super(1L);
}

static int use_alternate_stack(void)
{
	static uint32_t alternate[256];
	int16_t control[5] = {APPL_FIND,0,1,1,0}, app;
	void *self = (void *)1;
	void *pb[] = {control,global,NULL,&app,&self,NULL};
	register uint32_t selector __asm__("d0") = 200;
	register void *parameter __asm__("d1") = pb;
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

static WORD nested_userdef(PARMBLK *block)
{
	if (block->pb_obj == ROOT && block->pb_parm == 0x2468L &&
	    Supexec(callback_supervisor) == -1 && Super(1L) == 0 && use_alternate_stack()) {
		block->pb_tree[ROOT].ob_state = CHECKED;
		nested_seen++;
	}
	return block->pb_currstate;
}

static WORD native_userdef(PARMBLK *block)
{
	int16_t control[15] = {105,1,0,0,0,0,callback_workstation};
	int16_t point[2] = {30,30}, pixels[2] = {0,0};
	VDIPB vdi = {(VDICONTROL *)control,NULL,point,pixels,NULL};
	if (block->pb_tree == expected_callback_tree && block->pb_obj == 2 &&
	    block->pb_parm == 0x12345678L && block->pb_x == 30 && block->pb_y == 30 &&
	    block->pb_w == 40 && block->pb_h == 20 && block->pb_currstate == NORMAL &&
	    gem(115, &vdi) == 0 && control[4] == 2)
		callback_seen++;

	USERBLK callback = {nested_userdef,0x2468L};
	OBJECT nested = {NIL,NIL,NIL,G_USERDEF,LASTOB,NORMAL,{.userblk = &callback},30,30,40,20};
	int16_t aes_control[5] = {OBJC_DRAW,6,1,1,0};
	int16_t args[] = {ROOT,0,30,30,40,20}, result = 0;
	void *trees[] = {&nested};
	void *block_pb[] = {aes_control,global,args,&result,trees,NULL};
	if (gem(200, block_pb) != 0 || !result || nested.ob_state != CHECKED) nested_seen = -1;
	return block->pb_currstate;
}

static WORD change_userdef(PARMBLK *block)
{
	OBJECT *object = block->pb_tree + block->pb_obj;
	if (block->pb_prevstate == NORMAL && block->pb_currstate == SELECTED &&
	    object->ob_state == SELECTED)
		object->ob_state = CHECKED;
	return block->pb_currstate;
}

enum { CALLBACK_SIGNAL = 29 }; /* FreeMiNT SIGUSR1. */
static volatile int callback_signal, callback_resumed;

static void callback_handler(long signal)
{
	callback_signal = signal == CALLBACK_SIGNAL;
}

static WORD menu_userdef(PARMBLK *block)
{
	if (block->pb_prevstate == CHECKED && block->pb_currstate == (CHECKED | SELECTED) &&
	    Pkill(Pgetpid(), CALLBACK_SIGNAL) == 0 && callback_signal)
		callback_resumed = 1;
	return block->pb_currstate;
}

static int check_native_dialog(void)
{
	char text[5] = "";
	TEDINFO field = {.te_ptext = text, .te_ptmplt = "____", .te_pvalid = "9",
	                 .te_font = IBM, .te_txtlen = sizeof(text), .te_tmplen = 5,
	                 .te_color = 0x1180};
	USERBLK callback = {native_userdef, 0x12345678L};
	OBJECT tree[] = {
		{NIL,1,3,G_BOX,0,NORMAL,{.index = 0x1170},20,20,180,90},
		{2,NIL,NIL,G_FBOXTEXT,EDITABLE,NORMAL,{.tedinfo = &field},60,10,40,20},
		{3,NIL,NIL,G_USERDEF,0,NORMAL,{.userblk = &callback},10,10,40,20},
		{0,NIL,NIL,G_BUTTON,LASTOB|SELECTABLE|DEFAULT|EXIT,NORMAL,{.free_string = "OK"},60,40,40,20},
	};
	expected_callback_tree = tree;
	memset(input, 0, sizeof(input));
	input[7] = 320;
	input[8] = 200;
	if (aes_call(FORM_DIAL, 9, 1, 0) != 1) return 130;
	addresses[0] = tree;
	input[1] = 10; /* Classic callers may request the full subtree. */
	input[4] = 320;
	input[5] = 200;
	if (aes_call(OBJC_DRAW, 6, 1, 1) != 1 || callback_seen != 1 || nested_seen != 1) return 131;
	callback.ub_code = change_userdef;
	input[0] = 2;
	input[1] = 0;
	input[6] = SELECTED;
	input[7] = 1;
	if (aes_call(OBJC_CHANGE, 8, 1, 1) != 1 || tree[2].ob_state != CHECKED) return 162;
	callback.ub_code = menu_userdef;
	if (Psignal(CALLBACK_SIGNAL, callback_handler) != 0) return 166;
	if (aes_call(MENU_TNORMAL, 2, 1, 1) != 1 || !callback_resumed ||
	    tree[2].ob_state != (CHECKED | SELECTED)) return 167;
	if (Psignal(CALLBACK_SIGNAL, 0) < 0) return 168;
	input[0] = 1;
	input[1] = 0;
	input[2] = 0;
	input[3] = EDINIT;
	/* Editing and keyboard handling leave unrelated payloads untouched. */
	tree[2].ob_spec.userblk = NULL;
	if (aes_call(OBJC_EDIT, 4, 2, 1) != 1 || output[1]) return 132;
	input[1] = 'Q';
	input[3] = EDCHAR;
	if (aes_call(OBJC_EDIT, 4, 2, 1) != 1 || text[0]) return 133;
	input[1] = '7';
	if (aes_call(OBJC_EDIT, 4, 2, 1) != 1 || strcmp(text, "7") || output[1] != 1) return 134;
	input[2] = output[1];
	input[3] = EDEND;
	if (aes_call(OBJC_EDIT, 4, 2, 1) != 1) return 135;
	input[1] = 0x1c0d;
	input[2] = 0;
	if (aes_call(FORM_KEYBD, 3, 3, 1) != 0 || output[1] != 3 ||
	    !(tree[3].ob_state & SELECTED)) return 136;
	tree[3].ob_flags |= TOUCHEXIT;
	input[0] = 3;
	input[1] = 2;
	tree[3].ob_flags &= ~SELECTABLE;
	if (aes_call(FORM_BUTTON, 2, 2, 1) != 0 || (uint16_t)output[1] != 0x8003)
		return 150;

	OBJECT radio[] = {
		{NIL,1,3,G_BOX,0,NORMAL,{.index = 0x1170},20,20,180,90},
		{2,NIL,NIL,G_BUTTON,SELECTABLE|RBUTTON|TOUCHEXIT,NORMAL,{.free_string = "A"},5,5,40,20},
		{3,NIL,NIL,G_BUTTON,SELECTABLE|RBUTTON,SELECTED,{.free_string = "B"},50,5,40,20},
		{0,NIL,NIL,G_BUTTON,LASTOB|SELECTABLE|RBUTTON,NORMAL,{.free_string = "C"},95,5,40,20},
	};
	addresses[0] = radio;
	input[0] = input[1] = 1;
	if (aes_call(FORM_BUTTON, 2, 2, 1) != 0 || output[1] != 1 ||
	    !(radio[1].ob_state & SELECTED) || (radio[2].ob_state & SELECTED)) return 163;
	memset(input, 0, sizeof(input));
	input[0] = 3;
	input[7] = 320;
	input[8] = 200;
	return aes_call(FORM_DIAL, 9, 1, 0) == 1 ? 0 : 137;
}

static int check_window_edit_and_reset(void)
{
	input[0] = NAME | INFO;
	input[1] = input[2] = 20;
	input[3] = input[4] = 100;
	const int window = aes_call(WIND_CREATE, 5, 1, 0);
	if (window <= 0) return 169;
	input[0] = window;
	if (aes_call(WIND_OPEN, 5, 1, 0) != 1) return 176;
	const char *const labels[] = {"Window title", "Window information"};
	const short fields[] = {WF_NAME, WF_INFO};
	for (unsigned i = 0; i < sizeof(fields) / sizeof(fields[0]); ++i) {
		input[1] = fields[i];
		if (aes_call(WIND_GET, 2, 5, 0) != 1) return 194;
		uint32_t label = (uint32_t)(uint16_t)output[1] << 16 | (uint16_t)output[2];
		if (!label || *(const char *)(uintptr_t)label) return 195;
		input[2] = (uint32_t)(uintptr_t)labels[i] >> 16;
		input[3] = (uint32_t)(uintptr_t)labels[i];
		if (aes_call(WIND_SET, 6, 1, 0) != 1 || aes_call(WIND_GET, 2, 5, 0) != 1)
			return 196;
		label = (uint32_t)(uint16_t)output[1] << 16 | (uint16_t)output[2];
		if ((const char *)(uintptr_t)label != labels[i]) return 197;
	}
	input[1] = WF_WORKXYWH;
	if (aes_call(WIND_GET, 2, 5, 0) != 1) return 177;
	char text[3] = "";
	TEDINFO field = {.te_ptext = text, .te_ptmplt = "__", .te_pvalid = "9",
	                 .te_font = IBM, .te_txtlen = sizeof(text), .te_tmplen = 3,
	                 .te_color = 0x1180};
	OBJECT tree[] = {
		{NIL,1,1,G_BOX,0,NORMAL,{.index = 0x1170},output[1],output[2],output[3],output[4]},
		{0,NIL,NIL,G_FBOXTEXT,EDITABLE|LASTOB,NORMAL,{.tedinfo = &field},6,6,40,20},
	};
	input[0] = 1;
	input[1] = 0;
	if (aes_call(EVNT_TIMER, 2, 1, 0) != 1) return 178;
	addresses[0] = tree;
	input[2] = 0;
	input[3] = EDINIT;
	if (aes_call(OBJC_EDIT, 4, 2, 1) != 1 || output[1]) return 179;
	input[1] = '7';
	input[3] = EDCHAR;
	if (aes_call(OBJC_EDIT, 4, 2, 1) != 1 || output[1] != 1 || strcmp(text, "7")) return 180;
	input[2] = output[1];
	input[3] = EDEND;
	if (aes_call(OBJC_EDIT, 4, 2, 1) != 1) return 181;
	tree[1].ob_type = G_BOX;
	tree[1].ob_spec.index = 0x1170;
	tree[1].ob_state = NORMAL;
	if (paint_drag_work(window,0x1170)) return 198;
	addresses[0] = tree;
	input[0] = 0;
	input[1] = 1;
	input[2] = input[3] = OUTLINED;
	aes_call(GRAF_WATCHBOX, 4, 1, 1);
	if (tree[1].ob_state != OUTLINED) return 198;
	input[0] = BEG_UPDATE;
	if (aes_call(WIND_UPDATE, 1, 1, 0) != 1) return 199;
	input[0] = window;
	input[1] = WF_FIRSTXYWH;
	if (aes_call(WIND_GET, 2, 5, 0) != 1 || output[3] <= 0 || output[4] <= 0) return 199;
	int16_t sample[] = {tree[0].ob_x + tree[1].ob_x - 3, tree[0].ob_y + tree[1].ob_y + 5};
	int16_t color[2], pixel_control[15] = {105,1,0,0,0,0,callback_workstation};
	VDIPB pixel = {(VDICONTROL *)pixel_control,NULL,sample,color,NULL};
	if (gem(115,&pixel) || pixel_control[4] != 2) return 199;
	if (color[1] != 1 && color[1] != 255) {
		printf("Watchbox outline at %d,%d returned palette index %d, pen %d\n",
		       sample[0], sample[1], color[0], color[1]);
		return 200;
	}
	input[0] = END_UPDATE;
	if (aes_call(WIND_UPDATE, 1, 1, 0) != 1) return 199;
	int16_t control[5] = {WIND_NEW, 0, 0, 0, 0};
	void *block[6] = {control, global, NULL, NULL, NULL, NULL};
	if (gem(200, block) != 0) return 170;
	input[0] = window;
	input[1] = WF_CURRXYWH;
	return aes_call(WIND_GET, 2, 5, 0) == 0 ? 0 : 171;
}

static int check_linea_before_graf_handle(void)
{
	memset(input, 0, sizeof(input));
	input[7] = input[8] = 100;
	if (aes_call(FORM_DIAL, 9, 1, 0) != 1) return 172;
	register long result __asm__("d0");
	register uint16_t *table __asm__("a0");
	__asm__ volatile (".word 0xa000" : "=d"(result), "=a"(table) : : "a1", "a2", "cc", "memory");
	if (result <= 0 || !table) return 173;
	uint16_t **arrays = (uint16_t **)(table + 2);
	arrays[2][0] = arrays[2][1] = 30;
	__asm__ volatile (".word 0xa002" : "=d"(result) : : "cc", "memory");
	if (result < 0) return 174;
	input[0] = 3;
	return aes_call(FORM_DIAL, 9, 1, 0) == 1 ? 0 : 175;
}

static int check_nested_workstations(int16_t parent)
{
	int16_t control[15] = {100,0,0,11,0,0,parent};
	int16_t settings[11] = {1,1,1,1,1,1,1,1,1,1,2};
	int16_t device[45], sizes[12];
	VDIPB vdi = {(VDICONTROL *)control,settings,NULL,device,sizes};
	if (gem(115, &vdi) != 0 || control[6] <= 0 || control[6] == parent) return 183;
	const int16_t child = control[6];
	control[2] = control[4] = 0;
	if (gem(115, &vdi) != 0 || control[6] <= 0 || control[6] == child) return 184;
	control[0] = 101;
	control[2] = control[3] = control[4] = 0;
	if (gem(115, &vdi) != 0) return 185;
	control[6] = child;
	return gem(115, &vdi) == 0 ? 0 : 186;
}

static volatile int desktop_seen;
static WORD desktop_userdef(PARMBLK *block)
{
	if (block->pb_tree == expected_callback_tree && block->pb_obj == 2 &&
	    block->pb_x == 6 && block->pb_y == 7 && block->pb_currstate == SELECTED)
		desktop_seen++;
	return block->pb_currstate;
}

static int check_native_desktop_and_menu(int16_t character_height)
{
	USERBLK callback = {desktop_userdef,0};
	OBJECT desktop[] = {
		{NIL,1,1,G_IBOX,0,NORMAL,{0},3,4,320,200},
		{0,2,2,G_BOX,0,NORMAL,{.index = 0x1170},2,1,315,195},
		{1,NIL,NIL,G_USERDEF,0,NORMAL,{.userblk = &callback},1,2,10,10},
		{NIL,NIL,NIL,G_USERDEF,LASTOB,NORMAL,{.userblk = NULL},0,0,1,1},
	};
	expected_callback_tree = desktop;
	OBJECT invalid = {NIL,ROOT,ROOT,G_BOX,LASTOB,NORMAL,{.index = 0x1170},0,0,320,200};
	const uint32_t address = (uintptr_t)desktop, bad_address = (uintptr_t)&invalid;
	input[0] = 0;
	input[1] = WF_NEWDESK;
	input[2] = address >> 16;
	input[3] = address;
	input[4] = 1;
	input[5] = 0;
	if (aes_call(WIND_SET, 6, 1, 0) != 1) return 138;
	input[2] = bad_address >> 16;
	input[3] = bad_address;
	input[4] = ROOT;
	if (aes_call(WIND_SET, 6, 1, 0) != 0) return 156;
	if (aes_call(WIND_GET, 2, 5, 0) != 1 || (uint16_t)output[1] != (address >> 16) ||
	    (uint16_t)output[2] != (uint16_t)address || output[3] != 1) return 157;
	desktop[2].ob_state = SELECTED;
	input[0] = 5;
	input[1] = 0;
	if (aes_call(EVNT_TIMER, 2, 1, 0) != 1 || !desktop_seen) return 159;

	const int prior_draws = desktop_seen;
	addresses[0] = desktop;
	input[0] = 2;
	input[1] = input[2] = input[3] = 0;
	input[4] = 320;
	input[5] = 200;
	if (aes_call(OBJC_DRAW, 6, 1, 1) != 1) return 164;
	if (desktop_seen != prior_draws + 1) return 165;
	desktop[2].ob_state = NORMAL;
	input[6] = SELECTED;
	input[7] = 1;
	if (aes_call(OBJC_CHANGE, 8, 1, 1) != 1 || desktop_seen != prior_draws + 2 ||
	    desktop[2].ob_state != SELECTED) return 182;
	input[0] = 0;
	input[1] = WF_NEWDESK;
	input[2] = input[3] = 0;
	if (aes_call(WIND_SET, 6, 1, 0) != 1 || aes_call(WIND_GET, 2, 5, 0) != 1 ||
	    output[1] || output[2] || output[3]) return 139;

	input[1] = WF_SCREEN;
	if (aes_call(WIND_GET, 2, 5, 0) != 1) return 144;
	const uint32_t screen = ((uint32_t)(uint16_t)output[1] << 16) | (uint16_t)output[2];
	const uint32_t size = ((uint32_t)(uint16_t)output[3] << 16) | (uint16_t)output[4];
	if (size < 1024 || screen < 0x10000 || screen >= 0x01000000 ||
	    size > 0x01000000 - screen) return 145;
	*((volatile char *)(uintptr_t)screen) = 'A';
	*((volatile char *)(uintptr_t)(screen + size - 1)) = 'Z';
	if (aes_call(WIND_GET, 2, 5, 0) != 1 || (uint16_t)output[1] != (screen >> 16) ||
	    (uint16_t)output[2] != (uint16_t)screen) return 146;

	const int16_t height = character_height + 3;
	char entry[16] = "About";
	OBJECT menu[] = {
		{NIL,1,4,G_IBOX,0,NORMAL,{0},0,0,120,100},
		{4,2,2,G_BOX,0,NORMAL,{.index = 0x1170},0,0,120,height},
		{1,3,3,G_IBOX,0,NORMAL,{0},0,0,120,height},
		{2,NIL,NIL,G_TITLE,0,NORMAL,{.free_string = " Desk "},0,0,60,height},
		{0,5,5,G_IBOX,HIDETREE,NORMAL,{0},0,0,120,100},
		{4,6,6,G_BOX,0,NORMAL,{.index = 0xff1170},0,height,100,40},
		{5,NIL,NIL,G_STRING,LASTOB,NORMAL,{.free_string = entry},0,0,100,40},
	};
	addresses[0] = menu;
	input[0] = 1;
	if (aes_call(MENU_BAR, 1, 1, 1) != 1 || menu[1].ob_width < 120) return 140;
	addresses[1] = "New";
	input[0] = 6;
	if (aes_call(MENU_TEXT, 1, 1, 2) != 1 || strcmp(entry, "New")) return 141;
	input[1] = 1;
	if (aes_call(MENU_ICHECK, 2, 1, 1) != 1 || !(menu[6].ob_state & CHECKED)) return 142;
	input[1] = 0;
	if (aes_call(MENU_IENABLE, 2, 1, 1) != 1 || !(menu[6].ob_state & DISABLED))
		return 151;
	menu[3].ob_state |= SELECTED;
	input[0] = 3;
	input[1] = 1;
	if (aes_call(MENU_TNORMAL, 2, 1, 1) != 1 || (menu[3].ob_state & SELECTED))
		return 152;
	input[0] = 0;
	addresses[0] = NULL;
	return aes_call(MENU_BAR, 1, 1, 1) == 1 ? 0 : 143;
}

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

static WORD exit_userdef(PARMBLK *block)
{
	(void)block;
	Pterm(42);
	return 0;
}

static int exit_from_callback(int desktop)
{
	USERBLK callback = {exit_userdef,0};
	OBJECT object = {NIL,NIL,NIL,G_USERDEF,LASTOB,NORMAL,{.userblk = &callback},20,20,40,20};
	if (aes_call(APPL_INIT, 0, 1, 0) <= 0) return 187;
	if (desktop) {
		int16_t message[8];
		const uint32_t address = (uintptr_t)&object;
		input[1] = WF_NEWDESK;
		input[2] = address >> 16;
		input[3] = address;
		if (aes_call(WIND_SET, 6, 1, 0) != 1) return 188;
		addresses[0] = message;
		aes_call(EVNT_MESAG, 0, 1, 1);
		return 189;
	}
	input[7] = 100;
	input[8] = 100;
	if (aes_call(FORM_DIAL, 9, 1, 0) != 1) return 188;
	addresses[0] = &object;
	input[4] = 100;
	input[5] = 100;
	aes_call(OBJC_DRAW, 6, 1, 1);
	return 189;
}

static volatile int waiting_client;
static volatile int expect_broadcast;
static int16_t broadcast_words[8] = {0x1234,0x2345,0,0x3456,0x4567,0x5678,0x6789,0x789a};

static void wait_for_message(void)
{
	int16_t child_global[15] = {0}, out[1], message[8];
	int16_t control[5] = {APPL_INIT,0,1,0,0};
	void *in[] = {message};
	void *pb[] = {control,child_global,NULL,out,in,NULL};
	if (gem(200, pb) || out[0] <= 0) Pterm(1);
	control[0] = EVNT_MESAG;
	control[3] = 1;
	waiting_client = 1;
	if (!gem(200, pb) && out[0] == 1 && expect_broadcast &&
	    !memcmp(message,broadcast_words,sizeof(message))) {
		control[0] = APPL_EXIT; control[3] = 0;
		Pterm(gem(200, pb) || out[0] != 1 ? 3 : 0);
	}
	Pterm(2);
}

static int check_message_wait(int client, int broadcast)
{
	char tail[128] = {0};
	waiting_client = 0;
	expect_broadcast = broadcast;
	long address = Pexec(5, 0L, tail, 0L);
	if (address <= 0) return 190;
	BASEPAGE *child = (BASEPAGE *)address;
	child->p_tbase = (void *)wait_for_message;
	long pid = Mshrink(child, 4096);
	if (!pid) pid = Pexec(106, 0L, child, 0L);
	if (pid <= 0) {
		Mfree(child->p_env);
		Mfree(child);
		return 191;
	}
	for (unsigned int turn = 0; turn < 128 && !waiting_client; turn++) Syield();
	Syield();
	if (broadcast && waiting_client) {
		input[0] = SWM_BROADCAST; input[1] = input[2] = 0;
		addresses[0] = broadcast_words; addresses[1] = NULL;
		if (aes_call(SHEL_WRITE,3,1,2) != 1 || Pwaitpid((short)pid,0,0L) != (pid << 16)) return 194;
	} else if (Pkill((short)pid, 9) || Pwaitpid((short)pid, 0, 0L) != ((pid << 16) | (9L << 8)) ||
	           !waiting_client) return 192;
	addresses[0] = (void *)1;
	return aes_call(APPL_FIND, 0, 1, 1) == client ? 0 : 193;
}

int main(int argc, char **argv)
{
	if (argc > 1 && !strcmp(argv[1], "callback-exit")) return exit_from_callback(0);
	if (argc > 1 && !strcmp(argv[1], "desktop-exit")) return exit_from_callback(1);
	int client = aes_call(APPL_INIT, 0, 1, 0);
	if (client <= 0 || global[0] != 0x0400 || global[2] != client ||
	    aes_call(APPL_INIT, 0, 1, 0) != client)
		return 111;
	addresses[0] = (void *)1;
	if (aes_call(APPL_FIND, 0, 1, 1) != client)
		return 147;
	int status = check_linea_before_graf_handle();
	if (status) return status;
	if (aes_call(GRAF_HANDLE, 0, 5, 0) <= 0 || output[1] <= 0 || output[2] <= 0)
		return 112;
	callback_workstation = output[0];
	const int16_t character_height = output[2];
	status = check_nested_workstations(callback_workstation);
	if (!status)
		status = check_native_object_ops();
	if (!status)
		status = check_native_resource();
	if (!status)
		status = load_resource();
	if (!status)
		status = fix_colour_resource();
	if (!status)
		status = check_stream_and_storage(client);
	if (!status)
		status = check_selector();
#ifdef FNTS_CREATE
	if (!status) {
		input[0] = 7;
		if (aes_call(APPL_GETINFO,1,5,0) == 1 && (output[1] & 4))
			status = check_font_selector();
	}
#endif
	if (!status)
		status = check_drag();
	if (!status)
		status = check_slidebox();
	if (!status)
		status = check_native_dialog();
	if (!status)
		status = check_native_desktop_and_menu(character_height);
	if (!status)
		status = check_window_edit_and_reset();
	if (!status)
		status = check_message_wait(client,0);
	if (!status)
		status = check_message_wait(client,1);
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
	puts("68k native AES: PASS");
	return 0;
}
