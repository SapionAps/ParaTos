#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <mint/osbind.h>

#include "guest_launch.h"
#include "orthotos.h"
#include "startup.h"
#include "tos_errors.h"

int main(int argc, char **argv, char **envp)
{
	if (argc < 2) {
		fputs("Usage: ortho.tos program [arguments]\n", stderr);
		return 2;
	}
	const char *path = argv[1], *executable = argv[0];
	char **guest = argv + 1;
	int count = argc - 1, redirected = 0, accessory = 0;
	char **last = envp;
	while (*last) last++;
	for (const uint32_t *aux = (const uint32_t *)(last + 1); aux[0]; aux += 2) {
		if (aux[0] == DL_AT_PTOS_ENTRY_TYPE) {
			if (aux[1] > PTOS_ENTRY_ACCESSORY) return 1;
			accessory = aux[1] == PTOS_ENTRY_ACCESSORY;
		}
		if (aux[0] == 31) executable = (const char *)aux[1]; /* AT_EXECFN */
		if (aux[0] == DL_AT_PTOS_LAUNCH_VECTORS) {
			const DL_LAUNCH_VECTORS *saved = (const void *)aux[1];
			char **original = (char **)saved->argv;
			int n = 0;
			while (original[n]) n++;
			if (n < argc) {
				redirected = 1;
				guest = original;
				envp = (char **)saved->envp;
				count = n;
			}
		}
	}
	char tail[128];
	char *environment = NULL;
	size_t bytes = 0;
	long rc = ortho_set_interpreter(redirected ? argv[0] : executable);
	if (rc < 0) goto failed;
	int options = !redirected && !strcmp(path, "--guest-prg");
	if (options) {
		rc = guest_decode_options(argc, argv, tail, &environment, ORTHO_ENV_MAX, &bytes);
		if (rc < 0) goto failed;
		guest = argv + rc;
		count = argc - rc;
		path = argv[2];
	} else {
		guest_command_tail(tail, count ? count - 1 : 0, count ? guest + 1 : guest);
		/* Classic startup already supplies an empty argv[0]. */
		if (count && *guest[0]) tail[0] = 127;
	}
	if (!environment) {
		int extended = options || tail[0] == 127;
		environment = guest_build_environment(extended ? count : 0, guest, guest[0],
			envp, ORTHO_ENV_MAX, &bytes);
		if (!environment) { rc = TOS_EBADARG; goto failed; }
	}
	BASEPAGE *bp;
	rc = ortho_image(path, 0, 1, _base->p_parent, tail, environment, bytes, &bp);
	free(environment);
	if (!rc) {
		ortho_stage(bp)->aes.accessory = accessory;
		ortho_stage(bp)->linea_fd = ortho_surface_fd(bp->p_env, bytes);
		ortho_graphics_init();
		rc = ortho_register(bp);
	}
	if (!rc) {
		orthotos_enter(bp, bp->p_tbase, bp->p_hitpa, accessory);
	}
failed:
	fprintf(stderr, "OrthoTOS: %s: launch failed (%ld)\n", path, rc);
	return 1;
}
