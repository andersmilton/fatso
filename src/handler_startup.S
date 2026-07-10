/* Minimal AmigaDOS file-handler startup for GCC.
 *
 * A normal libnix startup treats a process without a CLI as a Workbench
 * program and consumes its first message.  For a file handler that message is
 * the DOS startup packet, so enter main() directly instead.
 */

	.globl	_start
	.globl	_exit
	.globl	__exit
	.globl	____exit
	.globl	_SysBase

	.section .text

_start:
	movel	sp,___fatso_saved_sp
	movel	4:W,a6
	movel	a6,_SysBase
	jsr	_main
	movel	___fatso_saved_sp,sp
	rts

_exit:
__exit:
____exit:
	movel	___fatso_saved_sp,sp
	rts

	.section .bss
	.align	2

___fatso_saved_sp:
	.space	4

_SysBase:
	.space	4
