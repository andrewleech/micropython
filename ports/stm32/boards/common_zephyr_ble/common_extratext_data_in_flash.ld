/* This linker script fragment is intended to be included in SECTIONS. */

/* This replaces the file of the same name in the parent directory for Zephyr BLE
   builds. It adds Zephyr's iterable sections to .data. */

/* For C++ exception handling */
.ARM :
{
    __exidx_start = .;
    *(.ARM.exidx*)
    __exidx_end = .;
} >FLASH_COMMON

/* Used by the start-up code to initialise data */
_sidata = LOADADDR(.data);

/* Initialised data section, start-up code will copy it from flash to RAM */
.data :
{
    . = ALIGN(4);
    _sdata = .;
    *(.data*)

    INCLUDE iterable_sections.ld

    . = ALIGN(4);
    _edata = .;
} >RAM AT> FLASH_COMMON
