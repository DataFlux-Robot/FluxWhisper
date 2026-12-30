/*
 * Linker script for AT32F435CCT / AT32F435CDT with 512 KB Extended SRAM
 *
 * Memory Map (EOPB0[2:0] = 000b -> 512 KB SRAM + 128 KB Zero-Wait Flash):
 *   FLASH (ZW)  : 0x08000000 - 0x0801FFFF (128 KB) - Firmware code & rodata
 *   FLASH_CFG   : 0x0803F000 - 0x0803FFFF (  4 KB) - Persistent calibration/config page (NZW)
 *   RAM         : 0x20000000 - 0x2007FFFF (512 KB)
 *     - Lower  64 KB (0x20000000 - 0x2000FFFF): .data, .bss, heap, stack (_estack = 0x20010000)
 *       Safe even on very first boot before EOPB0 switches SRAM from 384 KB -> 512 KB.
 *     - Upper 448 KB (0x20010000 - 0x2007FFFF): .wave_buf (NOLOAD) for 114,688 x uint32_t samples
 */

ENTRY(Reset_Handler)

/* Stack placed at top of lower 64 KB so first boot before 512 KB SRAM switch is always safe */
_estack = 0x20010000;

_Min_Heap_Size  = 0x0400;   /* 1 KB heap  */
_Min_Stack_Size = 0x2000;   /* 8 KB stack */

MEMORY
{
  FLASH     (rx)  : ORIGIN = 0x08000000, LENGTH = 128K
  FLASH_CFG (r)   : ORIGIN = 0x0803F000, LENGTH = 4K
  RAM       (xrw) : ORIGIN = 0x20000000, LENGTH = 512K
}

SECTIONS
{
  .isr_vector :
  {
    . = ALIGN(4);
    KEEP(*(.isr_vector))
    . = ALIGN(4);
  } >FLASH

  .text :
  {
    . = ALIGN(4);
    *(.text)
    *(.text*)
    *(.glue_7)
    *(.glue_7t)
    *(.eh_frame)

    KEEP(*(.init))
    KEEP(*(.fini))

    . = ALIGN(4);
    _etext = .;
  } >FLASH

  .rodata :
  {
    . = ALIGN(4);
    *(.rodata)
    *(.rodata*)
    . = ALIGN(4);
  } >FLASH

  .ARM.extab : { *(.ARM.extab* .gnu.linkonce.armextab.*) } >FLASH
  .ARM :
  {
    __exidx_start = .;
    *(.ARM.exidx*)
    __exidx_end = .;
  } >FLASH

  .preinit_array :
  {
    PROVIDE_HIDDEN(__preinit_array_start = .);
    KEEP(*(.preinit_array*))
    PROVIDE_HIDDEN(__preinit_array_end = .);
  } >FLASH

  .init_array :
  {
    PROVIDE_HIDDEN(__init_array_start = .);
    KEEP(*(SORT(.init_array.*)))
    KEEP(*(.init_array*))
    PROVIDE_HIDDEN(__init_array_end = .);
  } >FLASH

  .fini_array :
  {
    PROVIDE_HIDDEN(__fini_array_start = .);
    KEEP(*(SORT(.fini_array.*)))
    KEEP(*(.fini_array*))
    PROVIDE_HIDDEN(__fini_array_end = .);
  } >FLASH

  _sidata = LOADADDR(.data);

  .data :
  {
    . = ALIGN(4);
    _sdata = .;
    *(.data)
    *(.data*)
    . = ALIGN(4);
    _edata = .;
  } >RAM AT> FLASH

  . = ALIGN(4);
  .bss :
  {
    _sbss = .;
    __bss_start__ = _sbss;
    *(.bss)
    *(.bss*)
    *(COMMON)
    . = ALIGN(4);
    _ebss = .;
    __bss_end__ = _ebss;
  } >RAM

  ._user_heap_stack :
  {
    . = ALIGN(8);
    PROVIDE(end = .);
    PROVIDE(_end = .);
    . = . + _Min_Heap_Size;
    . = . + _Min_Stack_Size;
    . = ALIGN(8);
  } >RAM

  ASSERT(. <= 0x20010000, "Lower 64KB RAM (data+bss+heap+stack) exceeded 0x20010000!")

  /* 448 KB Waveform Capture Buffer placed in upper SRAM (0x20010000 - 0x2007FFFF) */
  .wave_buf 0x20010000 (NOLOAD) :
  {
    . = ALIGN(4);
    _swave_buf = .;
    KEEP(*(.wave_buf))
    KEEP(*(.wave_buf*))
    . = ALIGN(4);
    _ewave_buf = .;
  } >RAM

  ASSERT(_ewave_buf <= 0x20080000, "Wave buffer exceeded 512KB SRAM boundary (0x20080000)!")

  /DISCARD/ :
  {
    libc.a (*)
    libm.a (*)
    libgcc.a (*)
  }

  .ARM.attributes 0 : { *(.ARM.attributes) }
}
