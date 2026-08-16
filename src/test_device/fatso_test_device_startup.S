/*
 * fatso.device - experimental trackdisk routing device.
 * SPDX-License-Identifier: MIT
 */

        .section .text
        .globl  _start
        .type   _start,@function
_start:
        moveq   #-1,d0
        rts
        .size   _start,.-_start
