SECTIONS
{
    .zephyr_iterable :
    {
        INCLUDE iterable_sections.ld
    }
}
INSERT AFTER .data;
