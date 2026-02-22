ENTRY(Reset_Handler)

/* define output sections */
SECTIONS
{
    /* The program code and other data goes into FLASH */
    .text :
    {
        . = ALIGN(4);
        KEEP(*(.isr_vector)) /* Startup code */
        *(.text)             /* .text sections (code) */
        *(.text*)            /* .text* sections (code) */
        *(.rodata)           /* .rodata sections (constants, strings, etc.) */
        *(.rodata*)          /* .rodata* sections (constants, strings, etc.) */
    /*  *(.glue_7)   */      /* glue arm to thumb code */
    /*  *(.glue_7t)  */      /* glue thumb to arm code */

        . = ALIGN(4);
        _etext = .;          /* define a global symbol at end of code */
    } >FLASH_TEXT

    /*
    .ARM.extab :
    {
        *(.ARM.extab* .gnu.linkonce.armextab.*)
    } >FLASH

    .ARM :
    {
        __exidx_start = .;
        *(.ARM.exidx*)
        __exidx_end = .;
    } >FLASH
    */

    /* used by the startup to initialize data */
    _sidata = LOADADDR(.data);

    /* This is the initialized data section
    The program executes knowing that the data is in the RAM
    but the loader puts the initial values in the FLASH (inidata).
    It is one task of the startup to copy the initial values from FLASH to RAM. */
    .data :
    {
        . = ALIGN(4);
        _sdata = .;        /* create a global symbol at data start; used by startup code in order to initialise the .data section in RAM */
        _ram_start = .;    /* create a global symbol at ram start for garbage collector */
        *(.data)           /* .data sections */
        *(.data*)          /* .data* sections */

        /* Zephyr BLE iterable sections (net_buf pools, conn callbacks, GATT
           services, L2CAP channels). These are consumed by Zephyr's
           STRUCT_SECTION_FOREACH via the _<type>_list_start/end symbols, which
           must address an array of the structures in RAM. They are initialised
           data, so they must live in .data (>RAM AT>FLASH_TEXT) to get a flash
           load address and be copied by the startup code. A standalone section
           here would link VMA=LMA=RAM and never be loaded, leaving the pools
           uninitialised (ble.active() HardFault). The wildcards collect nothing
           on non-Zephyr-BLE builds. */
        . = ALIGN(4);
        _net_buf_pool_list_start = .;
        KEEP(*(SORT(._net_buf_pool.static.*)));
        _net_buf_pool_list_end = .;

        . = ALIGN(4);
        _bt_conn_cb_list_start = .;
        KEEP(*(SORT(._bt_conn_cb.static.*)));
        _bt_conn_cb_list_end = .;

        . = ALIGN(4);
        _bt_gatt_service_static_list_start = .;
        KEEP(*(SORT(._bt_gatt_service_static.static.*)));
        _bt_gatt_service_static_list_end = .;

        . = ALIGN(4);
        _bt_l2cap_fixed_chan_list_start = .;
        KEEP(*(SORT(._bt_l2cap_fixed_chan.static.*)));
        _bt_l2cap_fixed_chan_list_end = .;

        . = ALIGN(4);
        _bt_l2cap_br_fixed_chan_list_start = .;
        KEEP(*(SORT(._bt_l2cap_br_fixed_chan.static.*)));
        _bt_l2cap_br_fixed_chan_list_end = .;

        . = ALIGN(4);
        _edata = .;        /* define a global symbol at data end; used by startup code in order to initialise the .data section in RAM */
    } >RAM AT>FLASH_TEXT

    /* Uninitialized data section */
    .bss :
    {
        . = ALIGN(4);
        _sbss = .;         /* define a global symbol at bss start; used by startup code */
        *(.bss)
        *(.bss*)
        *(COMMON)

        . = ALIGN(4);
        _ebss = .;         /* define a global symbol at bss end; used by startup code and GC */
    } >RAM

    /* Remove information from the standard libraries */
    /*
    /DISCARD/ :
    {
        libc.a ( * )
        libm.a ( * )
        libgcc.a ( * )
    }
    */

    .ARM.attributes 0 : { *(.ARM.attributes) }
}

/* Define heap and stack areas */
_ram_end = ORIGIN(RAM) + LENGTH(RAM);
_estack = ORIGIN(RAM) + LENGTH(RAM);
_unused_flash_start = (_sidata + (_edata - _sdata));
_unused_flash_len = (ORIGIN(FLASH_TEXT) + LENGTH(FLASH_TEXT)) - _unused_flash_start;
