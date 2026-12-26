/* The arrays of Zephyr's STRUCT_SECTION_ITERABLE objects, bounded by the symbols that
   STRUCT_SECTION_FOREACH uses. Include this in a section of initialised RAM, the objects are
   not constant. */

. = ALIGN(8);
_k_mem_slab_list_start = .;
KEEP(*(SORT_BY_NAME(._k_mem_slab.static.*)))
_k_mem_slab_list_end = .;

. = ALIGN(8);
_net_buf_pool_list_start = .;
KEEP(*(SORT_BY_NAME(._net_buf_pool.static.*)))
_net_buf_pool_list_end = .;

. = ALIGN(8);
_bt_conn_cb_list_start = .;
KEEP(*(SORT_BY_NAME(._bt_conn_cb.static.*)))
_bt_conn_cb_list_end = .;

. = ALIGN(8);
_bt_gatt_service_static_list_start = .;
KEEP(*(SORT_BY_NAME(._bt_gatt_service_static.static.*)))
_bt_gatt_service_static_list_end = .;

. = ALIGN(8);
_bt_l2cap_fixed_chan_list_start = .;
KEEP(*(SORT_BY_NAME(._bt_l2cap_fixed_chan.static.*)))
_bt_l2cap_fixed_chan_list_end = .;

/* With CONFIG_ASSERT Zephyr checks that the API of a device is in the section of its class. */
. = ALIGN(8);
_bt_hci_driver_api_list_start = .;
*(._bt_hci_driver_api.static.*)
_bt_hci_driver_api_ext_end = .;

. = ALIGN(8);
_entropy_driver_api_list_start = .;
*(._entropy_driver_api.static.*)
_entropy_driver_api_ext_end = .;

/* Functions from SYS_INIT(). */
. = ALIGN(8);
__init_POST_KERNEL_start = .;
KEEP(*(SORT_BY_NAME(.z_init_POST_KERNEL_*)))
__init_APPLICATION_start = .;

/* Kernel objects and drivers. They are not used as arrays, but each has its own section. */
. = ALIGN(8);
*(._*.static.*)
*(.z_devstate)
