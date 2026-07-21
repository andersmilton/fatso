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
	.globl	_UtilityBase

	.section .text

_start:
#if defined(FATSO_DEBUG_BREAKPOINT) && FATSO_DEBUG_BREAKPOINT == 0
	.word	0x4afc
#endif
	movel	sp,___fatso_saved_sp
#if defined(FATSO_DEBUG_BREAKPOINT) && FATSO_DEBUG_BREAKPOINT == 9
	.word	0x4afc
#endif
	movel	4:W,a6
#if defined(FATSO_DEBUG_BREAKPOINT) && FATSO_DEBUG_BREAKPOINT == 10
	.word	0x4afc
#endif
	movel	a6,_SysBase
#if defined(FATSO_DEBUG_BREAKPOINT) && FATSO_DEBUG_BREAKPOINT == 11
	.word	0x4afc
#endif
	/*
	 * Keep the handler's first port message untouched, unlike ncrt0's
	 * Workbench branch.  GCC's 68000 long-arithmetic helpers use the libnix
	 * UtilityBase stub, so initialize that one required base explicitly.
	 */
	lea	utility_library_name(pc),a1
	moveq	#0,d0
	jsr	-552(a6)		/* OpenLibrary("utility.library", 0) */
	movel	d0,_UtilityBase
	jsr	_main
	movel	___fatso_saved_sp,sp
	rts

_exit:
__exit:
____exit:
	movel	___fatso_saved_sp,sp
	rts

	.align	2
utility_library_name:
	.asciz	"utility.library"

	.section .bss
	.align	2

___fatso_saved_sp:
	.space	4

_SysBase:
	.space	4
