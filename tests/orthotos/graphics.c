/* Plain m68000 PRG. All VDI calls go through GEM's original register ABI. */
#include <mint/osbind.h>
#include <stdint.h>
#ifdef ORTHO_VDI_TEST
#undef AES_VERSION
#include <mt_gem.h>
#endif

static long gem(long selector, const void *pb)
{
	register long d0 __asm__("d0") = selector;
	register long d1 __asm__("d1") = (long)pb;
	__asm__ volatile ("trap #2" : "+d"(d0), "+d"(d1) : : "memory", "cc");
	return d1 == (long)pb ? d0 : -2;
}

void graphics_test(void)
{
	if (gem(113, 0) != -1 || gem(200, 0) != -1) goto failed;
#ifdef ORTHO_VDI_TEST
	static short control[15], in[20], points[4], out[45], ptsout[12];
	static VDIPB pb = {control, in, points, out, ptsout};
	static uint8_t pixels[64];
	static MFDB bitmap;
	MFDB *form = &bitmap;
	if (gem(115, 0) != -40) goto failed;
	in[0] = 1; in[8] = 2;
	control[0] = 1; control[3] = 11;
	if (gem(115, &pb) || !control[6] || control[4] != 45) goto failed;
	short parent = control[6];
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
	(void)Cconws("OrthoTOS legacy VDI trap and bitmap: PASS\r\n");
#else
	if (gem(115, 0) != -1) goto failed;
#endif
	return;
failed:
	(void)Cconws("OrthoTOS legacy GEM trap: FAIL\r\n");
	Pterm(1);
}
