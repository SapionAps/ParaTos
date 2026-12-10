#include "image.h"

OUTPUT_FORMAT("elf32-m68k")
ENTRY(aes_image_entry)

PHDRS
{
    readonly PT_LOAD FLAGS(5);
    writable PT_LOAD FLAGS(6);
}

SECTIONS
{
    . = AES_IMAGE_BASE;
    .image_header : {
        LONG(AES_IMAGE_MAGIC)
        LONG(AES_IMAGE_VERSION)
        LONG(AES_IMAGE_BASE)
        LONG(aes_image_entry)
        LONG(__aes_text_end)
        LONG(__aes_readonly_end)
        LONG(__aes_file_end)
        LONG(__aes_bss_start)
        LONG(__aes_bss_end)
        LONG(aes_image_return)
    } :readonly
    .text : {
        KEEP(*(.text.aes_image_entry))
        *(.text .text.*)
        __aes_text_end = .;
    } :readonly
    .rodata : { *(.rodata .rodata.*) } :readonly
    . = ALIGN(AES_IMAGE_PAGE);
    __aes_readonly_end = .;
    .data : {
        *(.data .data.*)
        BYTE(0)
        __aes_file_end = .;
    } :writable
    .bss (NOLOAD) : {
        __aes_bss_start = .;
        *(.bss .bss.* COMMON)
        __aes_bss_end = .;
    } :writable
    /DISCARD/ : { *(.comment .note* .eh_frame*) }
}
ASSERT(SIZEOF(.image_header) == AES_IMAGE_HEADER_BYTES, "invalid AES image header")
ASSERT(aes_image_entry >= AES_IMAGE_BASE + AES_IMAGE_HEADER_BYTES &&
       aes_image_entry < __aes_text_end, "AES entry must be inside image text")
ASSERT(__aes_bss_end <= AES_IMAGE_END_MAX, "AES image leaves no room for a guest stack slot")
