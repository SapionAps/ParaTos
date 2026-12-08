#include "image.h"

    .section .text.aes_image_entry,"ax",@progbits
    .globl aes_image_entry
aes_image_entry:
    move.l %a2,-(%sp)
    move.l %d1,-(%sp)
    jsr aes_guest_entry
    addq.l #4,%sp
    rts

    .section .note.GNU-stack,"",@progbits
