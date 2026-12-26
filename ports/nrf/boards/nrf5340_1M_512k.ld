/*
    GNU linker script for the NRF5340 application core
*/

_flash_size = 1M;
_ram_size   = 512K;
_micropy_hw_romfs_part0_size = 256K;

/* fail the link if RAM cannot fit the stack and this much heap */
_stack_size = 16K;
_minimum_heap_size = 256K;
