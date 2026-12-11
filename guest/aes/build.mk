# Reuse the pTOS libaes object rules for the classic 68000 ABI.
# Invoked with -C <configured pTOS checkout> and an absolute BUILD directory.
.DEFAULT_GOAL := objects
LDSO_CC := $(GUEST_CC)
LDSO_ARCH-y := m68k
ARCH := m68k
ARCH_M68K := y
AUTOCONF_H := obj/autoconf.h
LDSO_CFLAGS := -m68000 -msoft-float -std=gnu90 -Os -ffreestanding -fno-pic \
    -fno-stack-protector -ffunction-sections -fdata-sections -Wall -Wextra -Werror \
    -Ilib/ldso -Ilib/ldso/arch/m68k
LDSO_CLIENT_CFLAGS := $(LDSO_CFLAGS) -Ilib/pt-libc/include -Iinclude -Iobj
override LIBAES_OBJDIR := $(BUILD)
override LIBAES_OS_OBJECTS :=
include lib/aes/build.mk

AES_IMAGE_OBJECTS = $(filter-out $(BUILD)/transport.o $(BUILD)/vdi_binding.o,$(LIBAES_OBJECTS))
.PHONY: objects
objects: $(AES_IMAGE_OBJECTS)

GUEST_SOURCE := $(abspath $(dir $(firstword $(MAKEFILE_LIST))))
GUEST_CFLAGS := $(LDSO_CFLAGS) -Iinclude -Iaes -Ilib/aes -Ilib/pt-libc/include -Iobj
GUEST_ARCHIVE := $(BUILD)/libc/libc.a
GUEST_OBJCOPY := $(patsubst %gcc,%objcopy,$(GUEST_CC))
GUEST_OBJECTS := $(BUILD)/entry.o $(BUILD)/bridge.o

$(BUILD)/entry.o: $(GUEST_SOURCE)/entry.S $(GUEST_SOURCE)/image.h
	$(GUEST_CC) $(GUEST_CFLAGS) -c $< -o $@

$(BUILD)/bridge.o: $(GUEST_SOURCE)/bridge.c $(GUEST_SOURCE)/image.h $(AUTOCONF_H)
	$(GUEST_CC) $(GUEST_CFLAGS) -c $< -o $@

$(BUILD)/image.ld: $(GUEST_SOURCE)/image.ld.S $(GUEST_SOURCE)/image.h
	$(GUEST_CC) -E -P -x assembler-with-cpp $< -o $@

.PHONY: guest-libc image
guest-libc:
	$(MAKE) -C lib/pt-libc BUILDDIR=$(BUILD)/libc \
	    ARCH_ARM=n ARCH_X86_64=n ARCH_M68K=y ARCH_CFLAGS="-m68000 -msoft-float -DPTLIBC_LEGACY_GEMDOS_FDS" \
	    CROSSPREFIX=$(patsubst %gcc,%,$(GUEST_CC)) MULTILIBDIRS=. libs

$(BUILD)/libaes.elf: $(BUILD)/image.ld $(GUEST_OBJECTS) $(AES_IMAGE_OBJECTS) $(GUEST_ARCHIVE)
	$(GUEST_CC) $(LDSO_CFLAGS) -nostdlib -static -Wl,-m,m68kelf,--gc-sections,--build-id=none,-T,$< \
	    -o $@ $(GUEST_OBJECTS) $(AES_IMAGE_OBJECTS) $(GUEST_ARCHIVE) -lgcc

$(GUEST_ARCHIVE): | guest-libc

$(BUILD)/libaes.img: $(BUILD)/libaes.elf
	$(GUEST_OBJCOPY) -O binary $< $@

image: $(BUILD)/libaes.img
