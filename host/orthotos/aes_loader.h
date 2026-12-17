#pragma once

#include "orthotos.h"
#include "libvdi_display.h"

int ortho_aes_load(void *handle, int32_t (*metrics)(VDI_DISPLAY_METRICS *));
long ortho_aes_dispatch(void *pb, BASEPAGE *bp);
