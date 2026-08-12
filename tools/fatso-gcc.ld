/* Merge the handler into one load segment for RDB LSEG import. */

OUTPUT_FORMAT("amiga")
OUTPUT_ARCH(m68k)
ENTRY(_start)

SECTIONS
{
  PROVIDE(___machtype = 0);
  . = 0;

  .text :
  {
    __stext = .;
    *(.text)
    *(.text.main)
    *(.text*)
    KEEP(*(.fatso_ver))
    *(.rodata*)
    *(.data.rel.ro*)
    *(.gnu.linkonce.t.*)
    *(.gnu.linkonce.r.*)
    *(.gcc_except_table*)
    *(SORT_BY_NAME(.list_*))
    *(.end_of_lists)
    ___datadata_relocs = .;
    __etext = .;
    ___text_size = __etext - __stext;

    __sdata = .;
    *(.data)
    *(SORT_BY_NAME(.data.*))
    CONSTRUCTORS
    *(SORT_BY_NAME(.dlist_*))
    *(.end_of_dlists)
    *(.data.__EH_FRAME_OBJECT__*)
    *(.gnu.linkonce.d.*)
    *(.datachip)
    __edata = .;
    ___data_size = __edata - __sdata;

    __bss_start = .;
    *(.bss)
    *(.bss.*)
    *(.bsschip)
    *(COMMON)
    __end = .;
    ___bss_size = __end - __bss_start;
  }

  /DISCARD/ :
  {
    *(.comment)
    *(.note*)
    *(.debug*)
    *(.stab*)
  }
}
