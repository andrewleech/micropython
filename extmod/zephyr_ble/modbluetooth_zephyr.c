/*
 * This file is part of the MicroPython project, http://micropython.org/
 *
 * The MIT License (MIT)
 *
 * Copyright (c) 2019-2021 Damien P. George
 * Copyright (c) 2019-2020 Jim Mussared
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 */

#include "py/runtime.h"
#include "py/mperrno.h"
#include "py/mphal.h"

#include <stdlib.h>  // For malloc() - UUID/GATT memory outside GC heap

#if MICROPY_PY_BLUETOOTH

#include <zephyr/types.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/hci.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/l2cap.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/device.h>
#include "host/att_internal.h"
#include "host/conn_internal.h"
#include "host/keys.h"
#include "host/hci_core.h"
#include "extmod/modbluetooth.h"
#include "att_mtu.h"
#include "bond_keys.h"

#ifdef __ZEPHYR__

// Zephyr's own threads run the host.
static inline void mp_zephyr_run_work(void) {
}

static inline void mp_zephyr_poll_now(void) {
}

// The host's threads are cooperative and those of MicroPython are not.
static inline bool mp_zephyr_kernel_active(void) {
    return k_thread_priority_get(k_current_get()) < 0;
}

// For host functions that can wait. They wait for threads that also call Python, so these
// must be able to get the GIL. A callback keeps the GIL, because the GC doesn't scan the
// stack of a host thread while another thread runs.
// Don't use it for the pairing functions. These also call Python from the calling thread,
// which then needs the GIL.
static bool host_call_enter(void) {
    if (mp_zephyr_kernel_active()) {
        return false;
    }
    MP_THREAD_GIL_EXIT();
    return true;
}
#define HOST_CALL(call) ({ \
        bool gil_released = host_call_enter(); \
        __typeof__(call) call_ret = (call); \
        if (gil_released) { \
            MP_THREAD_GIL_ENTER(); \
        } \
        call_ret; \
    })

#else

#include "kernel/mp_zephyr_kernel.h"
#include "mp_zephyr_port.h"
#define HOST_CALL(call) (call)

#endif

#if ZEPHYR_BLE_DEBUG
#define DEBUG_printf(...) mp_printf(&mp_plat_print, "BLE: " __VA_ARGS__)
#else
#define DEBUG_printf(...) do {} while (0)
#endif

#define BLE_HCI_SCAN_ITVL_MIN 0x10
#define BLE_HCI_SCAN_ITVL_MAX 0xffff
#define BLE_HCI_SCAN_WINDOW_MIN 0x10
#define BLE_HCI_SCAN_WINDOW_MAX 0xffff

#define ERRNO_BLUETOOTH_NOT_ACTIVE MP_ENODEV

#define MP_BLUETOOTH_ZEPHYR_MAX_SERVICES            (8)

/* This masks Permission bits from GATT API */
#define GATT_PERM_MASK  (BT_GATT_PERM_READ | \
    BT_GATT_PERM_READ_AUTHEN | \
    BT_GATT_PERM_READ_ENCRYPT | \
    BT_GATT_PERM_WRITE | \
    BT_GATT_PERM_WRITE_AUTHEN | \
    BT_GATT_PERM_WRITE_ENCRYPT | \
    BT_GATT_PERM_PREPARE_WRITE)

#define GATT_PERM_ENC_READ_MASK     (BT_GATT_PERM_READ_ENCRYPT | \
    BT_GATT_PERM_READ_AUTHEN)

#define GATT_PERM_ENC_WRITE_MASK    (BT_GATT_PERM_WRITE_ENCRYPT | \
    BT_GATT_PERM_WRITE_AUTHEN)

enum {
    MP_BLUETOOTH_ZEPHYR_BLE_STATE_OFF,
    MP_BLUETOOTH_ZEPHYR_BLE_STATE_ACTIVE,
};

enum {
    MP_BLUETOOTH_ZEPHYR_GAP_SCAN_STATE_INACTIVE,
    MP_BLUETOOTH_ZEPHYR_GAP_SCAN_STATE_ACTIVE,
};

union uuid_u {
    struct bt_uuid uuid;
    struct bt_uuid_16 u16;
    struct bt_uuid_32 u32;
    struct bt_uuid_128 u128;
};

struct add_characteristic {
    uint8_t properties;
    uint8_t permissions;
    const struct bt_uuid *uuid;
};

struct add_descriptor {
    uint8_t permissions;
    const struct bt_uuid *uuid;
};

// Progress of a pairing. A successful one is reported after both security_changed and
// pairing_complete, which come in either order.
enum {
    MP_BT_ZEPHYR_PAIRING_IDLE,
    MP_BT_ZEPHYR_PAIRING_STARTED,
    MP_BT_ZEPHYR_PAIRING_REJECTED,  // Python rejected it, the host is still to be told
    MP_BT_ZEPHYR_PAIRING_ENCRYPTED, // Only security_changed was called
    MP_BT_ZEPHYR_PAIRING_COMPLETE,  // Only pairing_complete was called
};

#if MICROPY_PY_BLUETOOTH_ENABLE_GATT_CLIENT
// Zephyr only delivers notifications and indications for registered handles.
typedef struct _mp_bt_zephyr_subscription_t {
    struct bt_gatt_subscribe_params params;
    struct _mp_bt_zephyr_subscription_t *next;
} mp_bt_zephyr_subscription_t;
#endif

// State of a connection.
typedef struct _mp_bt_zephyr_conn_t {
    struct bt_conn *conn;    // With a reference, or NULL if not connected
    uint8_t pairing_state;   // One of MP_BT_ZEPHYR_PAIRING_*
    bool bonded;
    int32_t display_passkey; // Passkey that the current pairing displays, or -1

    #if MICROPY_PY_BLUETOOTH_ENABLE_GATT_CLIENT
    // Handles registered with Zephyr to receive notifications and indications.
    mp_bt_zephyr_subscription_t *subscriptions;

    // Zephyr uses these while the operation is in progress, then func is not NULL.
    struct bt_gatt_read_params read_params;
    struct bt_gatt_write_params write_params;
    struct bt_gatt_discover_params discover_params;

    union uuid_u discover_uuid;
    const struct bt_uuid *discover_char_filter; // Only report characteristics with this UUID, or NULL for all
    uint16_t discover_char_value_handle;        // Characteristic of a descriptor discovery

    // Characteristic to report once its end handle is known, if value_handle is not 0.
    struct {
        uint16_t value_handle;
        uint8_t properties;
        mp_obj_bluetooth_uuid_t uuid;
    } pending_char;
    #endif
} mp_bt_zephyr_conn_t;

#if MICROPY_PY_BLUETOOTH_ENABLE_L2CAP_CHANNELS

// Size of the L2CAP receive buffer, which is part of the channel on the heap. The
// free space sets how many credits the peer has, so it limits the throughput.
#ifndef L2CAP_RX_BUF_SIZE
#define L2CAP_RX_BUF_SIZE (8 * 1024)
#endif

// The largest PDU to receive. With its header it fits in one 251-byte link layer
// packet.
#define L2CAP_RX_MPS (MIN(BT_L2CAP_RX_MTU, 247))

// L2CAP Connection-Oriented Channel structure
typedef struct _mp_bluetooth_zephyr_l2cap_channel_t {
    struct bt_l2cap_le_chan le_chan;   // Zephyr L2CAP LE channel (embedded)
    uint16_t mtu;                      // Our configured MTU
    size_t rx_len;                     // Length of all data in rx_buf
    size_t rx_complete_len;            // Length of the data that is in complete SDUs
    uint16_t rx_credits;               // PDUs that the peer may still send
    bool rx_notify_pending;            // An SDU was completed, Python must be notified
    uint8_t tx_in_flight;              // SDUs submitted but not yet sent
    uint8_t tx_chunks_per_send;        // SDUs per send, for the threshold of SEND_READY
    uint8_t rx_buf[L2CAP_RX_BUF_SIZE]; // Received data, starting with the next to read
} mp_bluetooth_zephyr_l2cap_channel_t;

// L2CAP Server structure (for listening)
typedef struct _mp_bluetooth_zephyr_l2cap_server_t {
    struct bt_l2cap_server server;     // Zephyr server structure
    uint16_t mtu;                      // MTU for accepted connections
} mp_bluetooth_zephyr_l2cap_server_t;

// Static L2CAP server structure - persists across soft resets because Zephyr
// has no bt_l2cap_server_unregister() API for LE L2CAP.
// Once registered, the server stays in Zephyr's internal list until hard reset.
static mp_bluetooth_zephyr_l2cap_server_t mp_bluetooth_zephyr_l2cap_static_server;
static bool mp_bluetooth_zephyr_l2cap_server_registered = false;

#endif // MICROPY_PY_BLUETOOTH_ENABLE_L2CAP_CHANNELS

typedef struct _mp_bluetooth_zephyr_root_pointers_t {
    // Subscribed clients of the characteristics, for the GC. The services are not on its heap.
    mp_obj_t objs_list;

    // Characteristic (and descriptor) value storage.
    mp_gatts_db_t gatts_db;

    // Service definitions.
    size_t n_services;
    struct bt_gatt_service *services[MP_BLUETOOTH_ZEPHYR_MAX_SERVICES];

    // The connections. The index is the handle, and that of the connection in Zephyr.
    mp_bt_zephyr_conn_t conns[CONFIG_BT_MAX_CONN];

    #if MICROPY_PY_BLUETOOTH_ENABLE_L2CAP_CHANNELS
    // L2CAP Connection-Oriented Channels state
    mp_bluetooth_zephyr_l2cap_channel_t *l2cap_chan;   // Current channel, NULL once Zephyr released it
    // Note: L2CAP server is static (mp_bluetooth_zephyr_l2cap_static_server) because
    // Zephyr has no bt_l2cap_server_unregister() API for LE L2CAP.
    bool l2cap_listening;                               // Whether listening this session
    #endif // MICROPY_PY_BLUETOOTH_ENABLE_L2CAP_CHANNELS
} mp_bluetooth_zephyr_root_pointers_t;

static int mp_bluetooth_zephyr_ble_state;

// active(0) from inside a BLE callback can't tear down immediately: the host is
// still using the connection and its pending work, and doing so double-unrefs it.
// The request is run from the scheduler once the work handlers have unwound.
static mp_sched_node_t mp_bluetooth_zephyr_deinit_node;
static bool mp_bluetooth_zephyr_deinit_pending;
static bool mp_bluetooth_zephyr_deinit_running;

// Track if Zephyr callbacks are registered (persists across bt_enable/bt_disable cycles)
static bool mp_bt_zephyr_callbacks_registered = false;

#if MICROPY_PY_BLUETOOTH_ENABLE_CENTRAL_MODE
static int mp_bluetooth_zephyr_gap_scan_state;
static struct k_work_delayable mp_bluetooth_zephyr_gap_scan_timeout;
static struct bt_le_scan_cb mp_bluetooth_zephyr_gap_scan_cb_struct;
#endif

// Advertising data, kept to start again without new data.
typedef struct _mp_bt_zephyr_adv_data_t {
    uint8_t len;
    uint8_t data[BT_GAP_ADV_MAX_ADV_DATA_LEN];
} mp_bt_zephyr_adv_data_t;

static mp_bt_zephyr_adv_data_t mp_bt_zephyr_adv_data;
static mp_bt_zephyr_adv_data_t mp_bt_zephyr_scan_rsp_data;

// Pool of indication params - must persist until callback fires
// One indication per connection can be in flight at a time
typedef struct _mp_bt_zephyr_indicate_params_t {
    struct bt_gatt_indicate_params params;
    bool in_use;
} mp_bt_zephyr_indicate_params_t;

static mp_bt_zephyr_indicate_params_t mp_bt_zephyr_indicate_pool[CONFIG_BT_MAX_CONN];

#if MICROPY_PY_BLUETOOTH_ENABLE_L2CAP_CHANNELS
// L2CAP SDU pool for TX. Buffer size includes headroom for L2CAP/HCI headers.
// Uses Zephyr's BT_L2CAP_SDU_BUF_SIZE to account for all required headroom.
// Keep buffer count low to minimize RAM usage - credit flow control handles pacing.
#define L2CAP_SDU_BUF_SIZE BT_L2CAP_SDU_BUF_SIZE(CONFIG_BT_L2CAP_TX_MTU)
#define L2CAP_SDU_BUF_COUNT 10
NET_BUF_POOL_FIXED_DEFINE(l2cap_sdu_pool, L2CAP_SDU_BUF_COUNT, L2CAP_SDU_BUF_SIZE,
    CONFIG_BT_CONN_TX_USER_DATA_SIZE, NULL);

// Forward declarations for L2CAP callbacks and helpers
static void l2cap_connected_cb(struct bt_l2cap_chan *chan);
static void l2cap_disconnected_cb(struct bt_l2cap_chan *chan);
static void l2cap_released_cb(struct bt_l2cap_chan *chan);
static void l2cap_seg_recv_cb(struct bt_l2cap_chan *chan, size_t sdu_len,
    off_t seg_offset, struct net_buf_simple *seg);
static void l2cap_sent_cb(struct bt_l2cap_chan *chan);
static int l2cap_server_accept_cb(struct bt_conn *conn, struct bt_l2cap_server *server,
    struct bt_l2cap_chan **chan);

// L2CAP channel operations
// Uses seg_recv (per-PDU callback with manual credit control) instead of
// recv+alloc_buf to avoid the 1-credit-per-SDU bottleneck in Zephyr 3.4+.
// See: https://github.com/zephyrproject-rtos/zephyr/issues/69975
static const struct bt_l2cap_chan_ops l2cap_chan_ops = {
    .connected = l2cap_connected_cb,
    .disconnected = l2cap_disconnected_cb,
    .released = l2cap_released_cb,
    .seg_recv = l2cap_seg_recv_cb,
    .sent = l2cap_sent_cb,
};
#endif // MICROPY_PY_BLUETOOTH_ENABLE_L2CAP_CHANNELS

static void mp_bt_zephyr_connected(struct bt_conn *connected, uint8_t err);
static void mp_bt_zephyr_disconnected(struct bt_conn *disconn, uint8_t reason);
static void mp_bt_zephyr_security_changed(struct bt_conn *conn, bt_security_t level, enum bt_security_err err);
static struct bt_uuid *create_zephyr_uuid(const mp_obj_bluetooth_uuid_t *uuid, union uuid_u *storage);
static void gatt_db_add(const struct bt_gatt_attr *pattern, struct bt_gatt_attr *attr, size_t user_data_len);
static void add_service(const struct bt_uuid *u, struct bt_gatt_attr *attr);
static void add_characteristic(struct add_characteristic *ch, struct bt_gatt_attr *attr_chrc, struct bt_gatt_attr *attr_value);
static void add_ccc(struct bt_gatt_attr *attr, struct bt_gatt_attr *attr_desc);
static void add_cep(const struct bt_gatt_attr *attr_chrc, struct bt_gatt_attr *attr_desc);
static void add_descriptor(struct bt_gatt_attr *chrc, struct add_descriptor *d, struct bt_gatt_attr *attr_desc);
static void mp_bt_zephyr_gatt_indicate_done(struct bt_conn *conn, struct bt_gatt_indicate_params *params, uint8_t err);
static void mp_bt_zephyr_gatt_indicate_destroy(struct bt_gatt_indicate_params *params);
static struct bt_gatt_attr *mp_bt_zephyr_find_attr_by_handle(uint16_t value_handle);
static void *gatt_malloc(size_t size);
#if CONFIG_BT_GATT_DYNAMIC_DB
static void mp_bt_zephyr_unregister_services(void);
#endif

static struct bt_conn_cb mp_bt_zephyr_conn_callbacks = {
    .connected = mp_bt_zephyr_connected,
    .disconnected = mp_bt_zephyr_disconnected,
    .security_changed = mp_bt_zephyr_security_changed,
};

// Get the state of a connection, NULL if there is no connection with this handle.
static mp_bt_zephyr_conn_t *mp_bt_zephyr_find_connection(uint16_t conn_handle) {
    mp_bluetooth_zephyr_root_pointers_t *rp = MP_STATE_PORT(bluetooth_zephyr_root_pointers);
    if (rp == NULL || conn_handle >= CONFIG_BT_MAX_CONN || rp->conns[conn_handle].conn == NULL) {
        return NULL;
    }
    return &rp->conns[conn_handle];
}

static struct bt_conn *mp_bt_zephyr_get_conn(uint16_t conn_handle) {
    mp_bt_zephyr_conn_t *connection = mp_bt_zephyr_find_connection(conn_handle);
    return connection ? connection->conn : NULL;
}

// Get the state of a connection for a callback, NULL if it wasn't reported to Python or
// BLE isn't active.
static mp_bt_zephyr_conn_t *mp_bt_zephyr_lookup_conn(struct bt_conn *conn) {
    if (conn == NULL || !mp_bluetooth_is_active()) {
        return NULL;
    }
    return mp_bt_zephyr_find_connection(bt_conn_index(conn));
}

// Returns 0xFF if there is no such connection.
static uint8_t mp_bt_zephyr_conn_to_handle(struct bt_conn *conn) {
    return mp_bt_zephyr_lookup_conn(conn) ? bt_conn_index(conn) : 0xFF;
}

static void mp_bt_zephyr_release_conn(mp_bt_zephyr_conn_t *connection) {
    struct bt_conn *conn = connection->conn;
    connection->conn = NULL;
    if (conn != NULL) {
        bt_conn_unref(conn);
    }
}

// Forward declaration - defined below in the scan section.
static void reverse_addr_byte_order(uint8_t *addr_out, const bt_addr_le_t *addr_in);

static void mp_bt_zephyr_connected(struct bt_conn *conn, uint8_t err) {
    DEBUG_printf("mp_bt_zephyr_connected: conn=%p err=%u\n", conn, err);
    if (!mp_bluetooth_is_active()) {
        return;
    }

    // An outgoing connection is to a peripheral.
    bool central = conn->role == BT_HCI_ROLE_CENTRAL;
    const bt_addr_le_t *dst = bt_conn_get_dst(conn);
    uint8_t addr[6];
    reverse_addr_byte_order(addr, dst);

    if (err) {
        // There is no handle for a failed connection.
        mp_bluetooth_gap_on_connected_disconnected(
            central ? MP_BLUETOOTH_IRQ_PERIPHERAL_DISCONNECT : MP_BLUETOOTH_IRQ_CENTRAL_DISCONNECT,
            0xFF, 0xff, addr);
        return;
    }

    uint8_t conn_handle = bt_conn_index(conn);
    mp_bt_zephyr_conn_t *connection = &MP_STATE_PORT(bluetooth_zephyr_root_pointers)->conns[conn_handle];
    memset(connection, 0, sizeof(*connection));
    connection->conn = bt_conn_ref(conn);
    mp_bluetooth_gap_on_connected_disconnected(
        central ? MP_BLUETOOTH_IRQ_PERIPHERAL_CONNECT : MP_BLUETOOTH_IRQ_CENTRAL_CONNECT,
        conn_handle, dst->type, addr);
}

static void mp_bt_zephyr_disconnected(struct bt_conn *conn, uint8_t reason) {
    DEBUG_printf("mp_bt_zephyr_disconnected: conn=%p reason=%u\n", conn, reason);
    mp_bt_zephyr_conn_t *connection = mp_bt_zephyr_lookup_conn(conn);
    if (connection == NULL) {
        return;
    }

    const bt_addr_le_t *dst = bt_conn_get_dst(conn);
    uint8_t addr[6];
    reverse_addr_byte_order(addr, dst);
    mp_bluetooth_gap_on_connected_disconnected(
        conn->role == BT_HCI_ROLE_CENTRAL ? MP_BLUETOOTH_IRQ_PERIPHERAL_DISCONNECT : MP_BLUETOOTH_IRQ_CENTRAL_DISCONNECT,
        bt_conn_index(conn), dst->type, addr);

    // Only now, so that Python can use the handle. Zephyr can use it again after this.
    #if MICROPY_PY_BLUETOOTH_ENABLE_GATT_CLIENT
    // Zephyr has already removed these from its list.
    connection->subscriptions = NULL;
    #endif
    mp_bt_zephyr_release_conn(connection);
}

// Send _IRQ_ENCRYPTION_UPDATE with the present state of the link.
static void mp_bt_zephyr_report_security(mp_bt_zephyr_conn_t *connection) {
    struct bt_conn_info info;
    if (bt_conn_get_info(connection->conn, &info) != 0) {
        return;
    }
    // BT_SECURITY_L2 is encrypted, BT_SECURITY_L3 and above are also authenticated.
    // A failed pairing can remove the keys of an earlier bond.
    mp_bluetooth_gatts_on_encryption_update(bt_conn_index(connection->conn),
        info.security.level >= BT_SECURITY_L2,
        info.security.level >= BT_SECURITY_L3,
        connection->bonded && connection->conn->le.keys != NULL,
        info.security.enc_key_size);
}

static void mp_bt_zephyr_security_changed(struct bt_conn *conn, bt_security_t level, enum bt_security_err err) {
    DEBUG_printf("mp_bt_zephyr_security_changed: level=%d err=%d\n", level, err);

    mp_bt_zephyr_conn_t *connection = mp_bt_zephyr_lookup_conn(conn);
    if (connection == NULL) {
        return;
    }

    if (err == BT_SECURITY_ERR_SUCCESS) {
        if (connection->pairing_state == MP_BT_ZEPHYR_PAIRING_IDLE) {
            // Encrypted with existing keys. Like with NimBLE, only the central reports
            // the bond.
            connection->bonded = conn->role == BT_HCI_ROLE_CENTRAL && conn->le.keys != NULL;
        } else if (connection->pairing_state != MP_BT_ZEPHYR_PAIRING_COMPLETE) {
            connection->pairing_state = MP_BT_ZEPHYR_PAIRING_ENCRYPTED;
            return;
        }
    }

    connection->pairing_state = MP_BT_ZEPHYR_PAIRING_IDLE;
    mp_bt_zephyr_report_security(connection);
}

static int bt_err_to_errno(int err) {
    // Zephyr uses errno codes directly, but they are negative.
    return -err;
}

// modbluetooth (and the layers above it) work in BE for addresses, Zephyr works in LE.
static void reverse_addr_byte_order(uint8_t *addr_out, const bt_addr_le_t *addr_in) {
    for (int i = 0; i < 6; ++i) {
        addr_out[i] = addr_in->a.val[5 - i];
    }
}

#if MICROPY_PY_BLUETOOTH_ENABLE_CENTRAL_MODE

static void gap_scan_cb_recv(const struct bt_le_scan_recv_info *info, struct net_buf_simple *buf) {
    DEBUG_printf("gap_scan_cb_recv: adv_type=%d\n", info->adv_type);

    if (!mp_bluetooth_is_active()) {
        DEBUG_printf("  --> BLE not active, skipping\n");
        return;
    }

    if (mp_bluetooth_zephyr_gap_scan_state != MP_BLUETOOTH_ZEPHYR_GAP_SCAN_STATE_ACTIVE) {
        DEBUG_printf("  --> scan state not active (%d), skipping\n", mp_bluetooth_zephyr_gap_scan_state);
        return;
    }

    uint8_t addr[6];
    reverse_addr_byte_order(addr, info->addr);
    mp_bluetooth_gap_on_scan_result(info->addr->type, addr, info->adv_type, info->rssi, buf->data, buf->len);
    DEBUG_printf("  --> delivered to Python IRQ handler\n");
}

// The duration of the scan has passed.
static void gap_scan_timeout(struct k_work *work) {
    (void)work;
    mp_bluetooth_gap_scan_stop();
}
#endif

#if MICROPY_PY_BLUETOOTH_ENABLE_PAIRING_BONDING
// One of MP_BLUETOOTH_IO_CAPABILITY_*.
static uint8_t mp_bt_zephyr_io_capability = MP_BLUETOOTH_IO_CAPABILITY_NO_INPUT_OUTPUT;
#endif

// Forward declaration for authentication callbacks (defined later in file)
extern struct bt_conn_auth_info_cb mp_bt_zephyr_auth_info_callbacks;

// Forward declaration for GATT callbacks (handles remote-initiated MTU exchange)
extern struct bt_gatt_cb mp_bt_zephyr_gatt_callbacks;

static int mp_bt_zephyr_enable(void *arg) {
    (void)arg;
    return HOST_CALL(bt_enable(NULL));
}

static int mp_bt_zephyr_disable(void *arg) {
    (void)arg;
    return HOST_CALL(bt_disable());
}

// Call a host function. The host raises an exception if the controller does not respond.
static int mp_bt_zephyr_try(int (*fun)(void *), void *arg) {
    nlr_buf_t nlr;
    if (nlr_push(&nlr) == 0) {
        int err = fun(arg);
        nlr_pop();
        return err;
    }
    return -EIO;
}

// Bring the host to the state that bt_enable() needs, after an exception or error in
// bt_enable() or bt_disable().
static void mp_bt_zephyr_clean_up(void) {
    memset(bt_dev.flags, 0, sizeof(bt_dev.flags));
    #ifndef __ZEPHYR__
    // Nothing of the host can be running. The threads of native Zephyr always are.
    k_mutex_init(&bt_dev.lock);
    bt_conn_cleanup_all();
    #endif
    bt_keys_reset();
}

// The last part of the teardown, after bt_disable() or a failed bt_enable().
static void mp_bt_zephyr_deinit_finish(int err) {
    mp_bluetooth_zephyr_ble_state = MP_BLUETOOTH_ZEPHYR_BLE_STATE_OFF;

    #ifndef __ZEPHYR__
    mp_zephyr_port_deinit();
    #endif

    if (err != 0) {
        mp_bt_zephyr_clean_up();
    }

    #ifndef __ZEPHYR__
    // Work that is still queued releases buffers and connections, so run it.
    mp_zephyr_kernel_stopping = true;
    mp_zephyr_kernel_drain(err != 0);
    mp_zephyr_poll_enable(false);
    if (mp_zephyr_had_fatal_error) {
        // The exception has lost the buffers of the code that it unwound.
        mp_zephyr_had_fatal_error = false;
        STRUCT_SECTION_FOREACH(net_buf_pool, pool) {
            k_lifo_init(&pool->free);
            pool->uninit_count = pool->buf_count;
        }
    }
    #endif

    MP_STATE_PORT(bluetooth_zephyr_root_pointers) = NULL;
    mp_bt_zephyr_adv_data.len = 0;
    mp_bt_zephyr_scan_rsp_data.len = 0;
    memset(mp_bt_zephyr_indicate_pool, 0, sizeof(mp_bt_zephyr_indicate_pool));
}

int mp_bluetooth_init(void) {
    DEBUG_printf("mp_bluetooth_init\n");

    // Restarting requires a teardown, which can't happen from a BLE callback.
    if (mp_bluetooth_zephyr_ble_state != MP_BLUETOOTH_ZEPHYR_BLE_STATE_OFF
        && mp_zephyr_kernel_active()) {
        return MP_EBUSY;
    }

    // Clean up if necessary.
    mp_bluetooth_deinit();

    // Allocate memory for state.
    MP_STATE_PORT(bluetooth_zephyr_root_pointers) = m_new0(mp_bluetooth_zephyr_root_pointers_t, 1);
    mp_bluetooth_gatts_db_create(&MP_STATE_PORT(bluetooth_zephyr_root_pointers)->gatts_db);

    MP_STATE_PORT(bluetooth_zephyr_root_pointers)->objs_list = mp_obj_new_list(0, NULL);

    #if MICROPY_PY_BLUETOOTH_ENABLE_CENTRAL_MODE
    // Zero the scan callback structure to ensure sys_snode_t is initialized
    memset(&mp_bluetooth_zephyr_gap_scan_cb_struct, 0, sizeof(mp_bluetooth_zephyr_gap_scan_cb_struct));
    mp_bluetooth_zephyr_gap_scan_state = MP_BLUETOOTH_ZEPHYR_GAP_SCAN_STATE_INACTIVE;
    k_work_init_delayable(&mp_bluetooth_zephyr_gap_scan_timeout, gap_scan_timeout);
    mp_bluetooth_zephyr_gap_scan_cb_struct.recv = gap_scan_cb_recv;
    mp_bluetooth_zephyr_gap_scan_cb_struct.timeout = NULL; // currently not implemented in Zephyr
    #endif

    #ifndef __ZEPHYR__
    mp_zephyr_kernel_init();
    mp_zephyr_poll_enable(true);
    #endif

    // Register Zephyr callbacks only once per session
    // Callbacks persist across bt_disable()/bt_enable() cycles, so we track
    // registration separately from BLE state to avoid duplicate registration
    if (!mp_bt_zephyr_callbacks_registered) {
        bt_conn_cb_register(&mp_bt_zephyr_conn_callbacks);

        #if MICROPY_PY_BLUETOOTH_ENABLE_CENTRAL_MODE
        bt_le_scan_cb_register(&mp_bluetooth_zephyr_gap_scan_cb_struct);
        #endif

        #if MICROPY_PY_BLUETOOTH_ENABLE_PAIRING_BONDING
        // Register authentication callbacks for pairing/bonding
        mp_bluetooth_set_io_capability(mp_bt_zephyr_io_capability);
        bt_conn_auth_info_cb_register(&mp_bt_zephyr_auth_info_callbacks);
        #endif

        // Register GATT callbacks for MTU updates (handles remote-initiated MTU exchange)
        bt_gatt_cb_register(&mp_bt_zephyr_gatt_callbacks);

        mp_bt_zephyr_callbacks_registered = true;
        DEBUG_printf("Zephyr callbacks registered\n");
    }

    int err = mp_bt_zephyr_try(mp_bt_zephyr_enable, NULL);
    if (err != 0) {
        DEBUG_printf("mp_bluetooth_init: bt_enable failed: %d\n", err);
        mp_bt_zephyr_deinit_finish(err);
        return bt_err_to_errno(err);
    }

    mp_bluetooth_zephyr_att_mtu = MP_BLUETOOTH_ZEPHYR_ATT_MTU_MAX;

    #if MICROPY_PY_BLUETOOTH_ENABLE_PAIRING_BONDING
    mp_bluetooth_zephyr_load_keys();
    #endif

    mp_bluetooth_zephyr_ble_state = MP_BLUETOOTH_ZEPHYR_BLE_STATE_ACTIVE;
    DEBUG_printf("mp_bluetooth_init: ready\n");
    return 0;
}

static int mp_bt_zephyr_disconnect(void *conn) {
    return HOST_CALL(bt_conn_disconnect(conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN));
}

static void mp_bt_zephyr_disconnect_count_cb(struct bt_conn *conn, void *data) {
    ++*(int *)data;
    // An exception would lose the reference that bt_conn_foreach() has.
    mp_bt_zephyr_try(mp_bt_zephyr_disconnect, conn);
}

static void mp_bt_zephyr_count_conn_cb(struct bt_conn *conn, void *data) {
    (void)conn;
    ++*(int *)data;
}

// Disconnect all LE connections and wait until the host has released them.
static void mp_bt_zephyr_disconnect_all_wait(void) {
    int count = 0;
    bt_conn_foreach(BT_CONN_TYPE_LE, mp_bt_zephyr_disconnect_count_cb, &count);
    // Wait up to 500ms, then bt_disable() removes them.
    for (int i = 0; i < 50 && count > 0; i++) {
        HOST_CALL(k_sleep(K_MSEC(10)));
        count = 0;
        bt_conn_foreach(BT_CONN_TYPE_LE, mp_bt_zephyr_count_conn_cb, &count);
    }
}

// Stop everything that the application started. Errors don't matter, because bt_disable()
// follows.
static int mp_bt_zephyr_stop(void *arg) {
    (void)arg;
    (void)HOST_CALL(bt_le_adv_stop());
    #if MICROPY_PY_BLUETOOTH_ENABLE_CENTRAL_MODE
    (void)HOST_CALL(bt_le_scan_stop());
    k_work_cancel_delayable(&mp_bluetooth_zephyr_gap_scan_timeout);
    #endif

    mp_bt_zephyr_disconnect_all_wait();
    return 0;
}

// Full teardown. Must not be called while a work handler is on the stack.
static void mp_bt_zephyr_deinit_now(void) {
    DEBUG_printf("mp_bluetooth_deinit %d\n", mp_bluetooth_zephyr_ble_state);
    if (mp_bluetooth_zephyr_ble_state == MP_BLUETOOTH_ZEPHYR_BLE_STATE_OFF) {
        return;
    }

    mp_bt_zephyr_try(mp_bt_zephyr_stop, NULL);

    // Release the references of connections that did not disconnect in time.
    for (size_t i = 0; i < CONFIG_BT_MAX_CONN; ++i) {
        mp_bt_zephyr_release_conn(&MP_STATE_PORT(bluetooth_zephyr_root_pointers)->conns[i]);
    }

    #if CONFIG_BT_GATT_DYNAMIC_DB
    mp_bt_zephyr_unregister_services();
    #endif

    #ifndef __ZEPHYR__
    // Handlers for connections that are gone must not wait for them.
    mp_zephyr_kernel_stopping = true;
    #endif

    int err = mp_bt_zephyr_try(mp_bt_zephyr_disable, NULL);
    DEBUG_printf("mp_bluetooth_deinit: bt_disable returned %d\n", err);
    mp_bt_zephyr_deinit_finish(err);
}

static void mp_bt_zephyr_deferred_deinit(mp_sched_node_t *node) {
    // Cleared if a top-level active(0)/active(1) or soft reset got there first.
    if (!mp_bluetooth_zephyr_deinit_pending) {
        return;
    }
    // The scheduler can run from within a callback or a wait loop: try again later.
    if (mp_zephyr_kernel_active()) {
        mp_sched_schedule_node(node, mp_bt_zephyr_deferred_deinit);
        return;
    }
    mp_bluetooth_deinit();
}

int mp_bluetooth_deinit(void) {
    if (mp_zephyr_kernel_active()) {
        // A callback fired by an ongoing teardown has nothing left to request.
        if (!mp_bluetooth_zephyr_deinit_running && mp_bluetooth_zephyr_ble_state != MP_BLUETOOTH_ZEPHYR_BLE_STATE_OFF) {
            mp_bluetooth_zephyr_deinit_pending = true;
            mp_sched_schedule_node(&mp_bluetooth_zephyr_deinit_node, mp_bt_zephyr_deferred_deinit);
        }
        return 0;
    }
    mp_bluetooth_zephyr_deinit_pending = false;
    mp_bluetooth_zephyr_deinit_running = true;
    mp_bt_zephyr_deinit_now();
    mp_bluetooth_zephyr_deinit_running = false;
    return 0;
}

bool mp_bluetooth_is_active(void) {
    return mp_bluetooth_zephyr_ble_state == MP_BLUETOOTH_ZEPHYR_BLE_STATE_ACTIVE;
}

void mp_bluetooth_get_current_address(uint8_t *addr_type, uint8_t *addr) {
    if (!mp_bluetooth_is_active()) {
        mp_raise_OSError(ERRNO_BLUETOOTH_NOT_ACTIVE);
    }
    bt_addr_le_t le_addr;
    size_t count = 1;
    bt_id_get(&le_addr, &count);
    if (count == 0) {
        mp_raise_OSError(EIO);
    }
    reverse_addr_byte_order(addr, &le_addr);
    *addr_type = le_addr.type;
}

void mp_bluetooth_set_address_mode(uint8_t addr_mode) {
    mp_raise_OSError(MP_EOPNOTSUPP);
}

size_t mp_bluetooth_gap_get_device_name(const uint8_t **buf) {
    const char *name = bt_get_name();
    *buf = (const uint8_t *)name;
    return strlen(name);
}

int mp_bluetooth_gap_set_device_name(const uint8_t *buf, size_t len) {
    char tmp_buf[CONFIG_BT_DEVICE_NAME_MAX + 1];
    if (len + 1 > sizeof(tmp_buf)) {
        return MP_EINVAL;
    }
    memcpy(tmp_buf, buf, len);
    tmp_buf[len] = '\0';
    return bt_err_to_errno(bt_set_name(tmp_buf));
}

// The most elements that fit, each has at least a length and a type.
#define ADV_DATA_MAX_ELEMENTS (BT_GAP_ADV_MAX_ADV_DATA_LEN / 2)

// Store new advertising data, if any, and split the stored data in elements for Zephyr.
// Returns the number of elements or a negative error code.
static int mp_bt_zephyr_set_adv_data(mp_bt_zephyr_adv_data_t *stored, const uint8_t *data, size_t len, struct bt_data *elements) {
    if (data != NULL) {
        if (len > sizeof(stored->data)) {
            return -EINVAL;
        }
        memcpy(stored->data, data, len);
        stored->len = len;
    }

    int n = 0;
    // A length of zero is the end of the data.
    for (size_t i = 0; i < stored->len && stored->data[i] != 0; i += 1 + stored->data[i]) {
        const uint8_t *d = &stored->data[i];
        if (i + 1 + d[0] > stored->len) {
            stored->len = 0;
            return -EINVAL;
        }
        elements[n].type = d[1];
        elements[n].data_len = d[0] - 1;
        elements[n].data = &d[2];
        ++n;
    }
    return n;
}

int mp_bluetooth_gap_advertise_start(bool connectable, int32_t interval_us, const uint8_t *adv_data, size_t adv_data_len, const uint8_t *sr_data, size_t sr_data_len) {
    if (!mp_bluetooth_is_active()) {
        return ERRNO_BLUETOOTH_NOT_ACTIVE;
    }

    mp_bluetooth_gap_advertise_stop();

    struct bt_data ad[ADV_DATA_MAX_ELEMENTS];
    struct bt_data sd[ADV_DATA_MAX_ELEMENTS];
    int ad_len = mp_bt_zephyr_set_adv_data(&mp_bt_zephyr_adv_data, adv_data, adv_data_len, ad);
    int sd_len = mp_bt_zephyr_set_adv_data(&mp_bt_zephyr_scan_rsp_data, sr_data, sr_data_len, sd);
    if (ad_len < 0 || sd_len < 0) {
        return MP_EINVAL;
    }

    struct bt_le_adv_param param = {
        .id = 0,
        .sid = 0,
        .secondary_max_skip = 0,
        .options = (connectable ? BT_LE_ADV_OPT_CONN : 0)
            | BT_LE_ADV_OPT_USE_IDENTITY
            | BT_LE_ADV_OPT_SCANNABLE,
        .interval_min = interval_us / 625,
        .interval_max = interval_us / 625 + 1, // min/max cannot be the same value
        .peer = NULL,
    };

    int ret = HOST_CALL(bt_le_adv_start(&param, ad, ad_len, sd, sd_len));
    DEBUG_printf("bt_le_adv_start returned: %d\n", ret);
    return bt_err_to_errno(ret);
}

void mp_bluetooth_gap_advertise_stop(void) {
    // Note: bt_le_adv_stop returns 0 if adv is already stopped.
    int ret = HOST_CALL(bt_le_adv_stop());
    DEBUG_printf("bt_le_adv_stop returned %d\n", ret);
    if (ret != 0) {
        mp_raise_OSError(bt_err_to_errno(ret));
    }
}

#if CONFIG_BT_GATT_DYNAMIC_DB
static void mp_bt_zephyr_is_connected_cb(struct bt_conn *conn, void *data) {
    if (conn->state != BT_CONN_DISCONNECTED) {
        *(bool *)data = true;
    }
}
#endif

int mp_bluetooth_gatts_register_service_begin(bool append) {
    #if CONFIG_BT_GATT_DYNAMIC_DB

    if (!mp_bluetooth_is_active()) {
        return ERRNO_BLUETOOTH_NOT_ACTIVE;
    }

    if (append) {
        // Don't support append yet (modbluetooth.c doesn't support it yet anyway).
        return MP_EOPNOTSUPP;
    }

    // Like with NimBLE, there can't be a connection, or an attempt to get one.
    bool connected = false;
    bt_conn_foreach(BT_CONN_TYPE_LE, mp_bt_zephyr_is_connected_cb, &connected);
    if (connected) {
        return MP_EBUSY;
    }

    // Unregister and free any previous service definitions.
    mp_bt_zephyr_unregister_services();

    // Reset the gatt characteristic value db.
    mp_bluetooth_gatts_db_reset(MP_STATE_PORT(bluetooth_zephyr_root_pointers)->gatts_db);
    MP_STATE_PORT(bluetooth_zephyr_root_pointers)->objs_list = mp_obj_new_list(0, NULL);

    return 0;

    #else
    return MP_EOPNOTSUPP;
    #endif
}

int mp_bluetooth_gatts_register_service_end(void) {
    return 0;
}

#if CONFIG_BT_GATT_DYNAMIC_DB
// Run if a service can't be registered, also when an exception is raised.
static void mp_bt_zephyr_register_service_failed(void *ctx) {
    (void)ctx;
    mp_bt_zephyr_unregister_services();
    mp_bluetooth_gatts_db_reset(MP_STATE_PORT(bluetooth_zephyr_root_pointers)->gatts_db);
}
#endif

int mp_bluetooth_gatts_register_service(mp_obj_bluetooth_uuid_t *service_uuid, mp_obj_bluetooth_uuid_t **characteristic_uuids, uint16_t *characteristic_flags, mp_obj_bluetooth_uuid_t **descriptor_uuids, uint16_t *descriptor_flags, uint8_t *num_descriptors, uint16_t *handles, size_t num_characteristics) {
    #if CONFIG_BT_GATT_DYNAMIC_DB
    mp_bluetooth_zephyr_root_pointers_t *rp = MP_STATE_PORT(bluetooth_zephyr_root_pointers);

    nlr_jump_callback_node_t failed_callback;
    nlr_push_jump_callback(&failed_callback, mp_bt_zephyr_register_service_failed);

    if (rp->n_services >= MP_BLUETOOTH_ZEPHYR_MAX_SERVICES) {
        nlr_pop_jump_callback(true);
        return MP_E2BIG;
    }

    // first of all allocate the entire memory for all the attributes that this service is composed of
    // 1 for the service itself, 2 for each characteristic (the declaration and the value), and one for each descriptor
    size_t total_descriptors = 0;
    for (size_t i = 0; i < num_characteristics; ++i) {
        total_descriptors += num_descriptors[i];
        // we have to add the CCC manually
        if (characteristic_flags[i] & (MP_BLUETOOTH_CHARACTERISTIC_FLAG_NOTIFY | MP_BLUETOOTH_CHARACTERISTIC_FLAG_INDICATE)) {
            total_descriptors += 1;
        }
    }
    size_t total_attributes = 1 + (num_characteristics * 2) + total_descriptors;

    // Allocate the service and its attributes together, outside the GC heap. There is one
    // extra attribute, its uuid stays NULL to mark the end.
    size_t service_size = sizeof(struct bt_gatt_service) + (total_attributes + 1) * sizeof(struct bt_gatt_attr);
    struct bt_gatt_service *service = gatt_malloc(service_size);
    memset(service, 0, service_size);
    struct bt_gatt_attr *svc_attributes = (struct bt_gatt_attr *)(service + 1);
    service->attrs = svc_attributes;
    service->attr_count = total_attributes;

    // From here on the service is freed by mp_bt_zephyr_unregister_services.
    rp->services[rp->n_services++] = service;

    size_t descriptor_index = 0;
    size_t attr_index = 0;
    union uuid_u uuid;

    add_service(create_zephyr_uuid(service_uuid, &uuid), &svc_attributes[attr_index]);
    attr_index += 1;

    for (size_t i = 0; i < num_characteristics; ++i) {

        struct add_characteristic add_char;
        add_char.uuid = create_zephyr_uuid(characteristic_uuids[i], &uuid);
        add_char.permissions = 0;
        add_char.properties = 0;
        if (characteristic_flags[i] & MP_BLUETOOTH_CHARACTERISTIC_FLAG_READ) {
            add_char.permissions |= BT_GATT_PERM_READ;
            add_char.properties |= BT_GATT_CHRC_READ;
        }
        if (characteristic_flags[i] & MP_BLUETOOTH_CHARACTERISTIC_FLAG_NOTIFY) {
            add_char.properties |= BT_GATT_CHRC_NOTIFY;
        }
        if (characteristic_flags[i] & MP_BLUETOOTH_CHARACTERISTIC_FLAG_INDICATE) {
            add_char.properties |= BT_GATT_CHRC_INDICATE;
        }
        if (characteristic_flags[i] & (MP_BLUETOOTH_CHARACTERISTIC_FLAG_WRITE | MP_BLUETOOTH_CHARACTERISTIC_FLAG_WRITE_NO_RESPONSE)) {
            add_char.permissions |= BT_GATT_PERM_WRITE;
        }
        if (characteristic_flags[i] & MP_BLUETOOTH_CHARACTERISTIC_FLAG_WRITE) {
            add_char.properties |= BT_GATT_CHRC_WRITE;
        }
        if (characteristic_flags[i] & MP_BLUETOOTH_CHARACTERISTIC_FLAG_WRITE_NO_RESPONSE) {
            add_char.properties |= BT_GATT_CHRC_WRITE_WITHOUT_RESP;
        }
        // Security permission flags - require encryption/authentication for read/write
        if (characteristic_flags[i] & MP_BLUETOOTH_CHARACTERISTIC_FLAG_READ_ENCRYPTED) {
            add_char.permissions |= BT_GATT_PERM_READ_ENCRYPT;
        }
        if (characteristic_flags[i] & MP_BLUETOOTH_CHARACTERISTIC_FLAG_READ_AUTHENTICATED) {
            add_char.permissions |= BT_GATT_PERM_READ_AUTHEN;
        }
        if (characteristic_flags[i] & MP_BLUETOOTH_CHARACTERISTIC_FLAG_WRITE_ENCRYPTED) {
            add_char.permissions |= BT_GATT_PERM_WRITE_ENCRYPT;
        }
        if (characteristic_flags[i] & MP_BLUETOOTH_CHARACTERISTIC_FLAG_WRITE_AUTHENTICATED) {
            add_char.permissions |= BT_GATT_PERM_WRITE_AUTHEN;
        }

        add_characteristic(&add_char, &svc_attributes[attr_index], &svc_attributes[attr_index + 1]);

        struct bt_gatt_attr *curr_char = &svc_attributes[attr_index];
        attr_index += 2;

        if (num_descriptors[i] > 0) {
            for (size_t j = 0; j < num_descriptors[i]; ++j) {

                struct add_descriptor add_desc;
                add_desc.uuid = create_zephyr_uuid(descriptor_uuids[descriptor_index], &uuid);
                add_desc.permissions = 0;
                if (descriptor_flags[descriptor_index] & MP_BLUETOOTH_CHARACTERISTIC_FLAG_READ) {
                    add_desc.permissions |= BT_GATT_PERM_READ;
                }
                if (descriptor_flags[descriptor_index] & (MP_BLUETOOTH_CHARACTERISTIC_FLAG_WRITE | MP_BLUETOOTH_CHARACTERISTIC_FLAG_WRITE_NO_RESPONSE)) {
                    add_desc.permissions |= BT_GATT_PERM_WRITE;
                }
                // Security permission flags for descriptors
                if (descriptor_flags[descriptor_index] & MP_BLUETOOTH_CHARACTERISTIC_FLAG_READ_ENCRYPTED) {
                    add_desc.permissions |= BT_GATT_PERM_READ_ENCRYPT;
                }
                if (descriptor_flags[descriptor_index] & MP_BLUETOOTH_CHARACTERISTIC_FLAG_READ_AUTHENTICATED) {
                    add_desc.permissions |= BT_GATT_PERM_READ_AUTHEN;
                }
                if (descriptor_flags[descriptor_index] & MP_BLUETOOTH_CHARACTERISTIC_FLAG_WRITE_ENCRYPTED) {
                    add_desc.permissions |= BT_GATT_PERM_WRITE_ENCRYPT;
                }
                if (descriptor_flags[descriptor_index] & MP_BLUETOOTH_CHARACTERISTIC_FLAG_WRITE_AUTHENTICATED) {
                    add_desc.permissions |= BT_GATT_PERM_WRITE_AUTHEN;
                }

                add_descriptor(curr_char, &add_desc, &svc_attributes[attr_index]);
                attr_index += 1;

                descriptor_index++;
            }
        }

        // to support indications and notifications we must add the CCC descriptor manually
        if (characteristic_flags[i] & (MP_BLUETOOTH_CHARACTERISTIC_FLAG_NOTIFY | MP_BLUETOOTH_CHARACTERISTIC_FLAG_INDICATE)) {
            add_ccc(curr_char, &svc_attributes[attr_index]);
            attr_index += 1;
        }
    }

    // Note: advertising must be stopped for gatts registration to work

    int err = bt_gatt_service_register(service);
    if (err) {
        nlr_pop_jump_callback(true);
        return bt_err_to_errno(err);
    }

    // The handles are assigned now. Report those of the characteristic values and descriptors
    // defined in Python, and create their values.
    size_t handle_index = 0;
    attr_index = 1;
    for (size_t i = 0; i < num_characteristics; ++i) {
        uint16_t handle = svc_attributes[attr_index + 1].handle;
        mp_bluetooth_gatts_db_create_entry(rp->gatts_db, handle, MP_BLUETOOTH_DEFAULT_ATTR_LEN);
        handles[handle_index++] = handle;
        attr_index += 2;

        for (size_t j = 0; j < num_descriptors[i]; ++j) {
            handle = svc_attributes[attr_index].handle;
            // Zephyr stores the value of the descriptors that have user data.
            if (svc_attributes[attr_index].user_data == NULL) {
                mp_bluetooth_gatts_db_create_entry(rp->gatts_db, handle, MP_BLUETOOTH_DEFAULT_ATTR_LEN);
            }
            handles[handle_index++] = handle;
            attr_index += 1;
        }

        // Skip the CCC descriptor that was added above.
        if (characteristic_flags[i] & (MP_BLUETOOTH_CHARACTERISTIC_FLAG_NOTIFY | MP_BLUETOOTH_CHARACTERISTIC_FLAG_INDICATE)) {
            attr_index += 1;
        }
    }

    nlr_pop_jump_callback(false);

    return 0;

    #else
    return MP_EOPNOTSUPP;
    #endif
}

int mp_bluetooth_gap_disconnect(uint16_t conn_handle) {
    if (!mp_bluetooth_is_active()) {
        return ERRNO_BLUETOOTH_NOT_ACTIVE;
    }
    struct bt_conn *conn = mp_bt_zephyr_get_conn(conn_handle);
    if (conn == NULL) {
        return MP_ENOTCONN;
    }
    return bt_err_to_errno(HOST_CALL(bt_conn_disconnect(conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN)));
}

int mp_bluetooth_gatts_read(uint16_t value_handle, const uint8_t **value, size_t *value_len) {
    if (!mp_bluetooth_is_active()) {
        return ERRNO_BLUETOOTH_NOT_ACTIVE;
    }
    return mp_bluetooth_gatts_db_read(MP_STATE_PORT(bluetooth_zephyr_root_pointers)->gatts_db, value_handle, value, value_len);
}

int mp_bluetooth_gatts_write(uint16_t value_handle, const uint8_t *value, size_t value_len, bool send_update) {
    if (!mp_bluetooth_is_active()) {
        return ERRNO_BLUETOOTH_NOT_ACTIVE;
    }

    int err = mp_bluetooth_gatts_db_write(MP_STATE_PORT(bluetooth_zephyr_root_pointers)->gatts_db, value_handle, value, value_len);

    if (err == 0 && send_update) {
        // Send the new value to the subscribed clients. Like with NimBLE, a client
        // subscribed to both gets a notification, and failing to send is not an error.
        struct bt_gatt_attr *attr = mp_bt_zephyr_find_attr_by_handle(value_handle);
        // The attribute before a value is the declaration of the characteristic, there is always
        // one before it. Zephyr needs that to know if a client can subscribe.
        if (attr && !bt_uuid_cmp((--attr)->uuid, BT_UUID_GATT_CHRC)) {
            for (uint8_t i = 0; i < CONFIG_BT_MAX_CONN; ++i) {
                struct bt_conn *conn = mp_bt_zephyr_get_conn(i);
                if (conn == NULL) {
                    continue;
                }
                if (bt_gatt_is_subscribed(conn, attr, BT_GATT_CCC_NOTIFY)) {
                    mp_bluetooth_gatts_notify_indicate(i, value_handle, MP_BLUETOOTH_GATTS_OP_NOTIFY, NULL, 0);
                } else if (bt_gatt_is_subscribed(conn, attr, BT_GATT_CCC_INDICATE)) {
                    mp_bluetooth_gatts_notify_indicate(i, value_handle, MP_BLUETOOTH_GATTS_OP_INDICATE, NULL, 0);
                }
            }
        }
    }
    return err;
}

// Destroy callback frees the indication params slot back to the pool
static void mp_bt_zephyr_gatt_indicate_destroy(struct bt_gatt_indicate_params *params) {
    // Find which pool slot this params belongs to
    for (int i = 0; i < CONFIG_BT_MAX_CONN; i++) {
        if (&mp_bt_zephyr_indicate_pool[i].params == params) {
            mp_bt_zephyr_indicate_pool[i].in_use = false;
            break;
        }
    }
}

static void mp_bt_zephyr_gatt_indicate_done(struct bt_conn *conn, struct bt_gatt_indicate_params *params, uint8_t err) {
    uint16_t conn_handle = mp_bt_zephyr_conn_to_handle(conn);
    if (conn_handle != 0xFF) {
        mp_bluetooth_gatts_on_indicate_complete(conn_handle, params->attr->handle, err);
    }
}

static ssize_t mp_bt_zephyr_gatts_attr_read(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf, uint16_t len, uint16_t offset) {
    uint16_t conn_handle = mp_bt_zephyr_conn_to_handle(conn);
    if (conn_handle == 0xFF) {
        return BT_GATT_ERR(BT_ATT_ERR_UNLIKELY);
    }

    DEBUG_printf("BLE attr read for handle %d\n", attr->handle);

    // Notify Python - allows dynamic value update or rejection.
    mp_int_t result = mp_bluetooth_gatts_on_read_request(conn_handle, attr->handle);
    if (result != 0) {
        return BT_GATT_ERR(result);
    }

    mp_bluetooth_gatts_db_entry_t *entry = mp_bluetooth_gatts_db_lookup(
        MP_STATE_PORT(bluetooth_zephyr_root_pointers)->gatts_db, attr->handle);
    if (!entry) {
        return BT_GATT_ERR(BT_ATT_ERR_INVALID_HANDLE);
    }

    return bt_gatt_attr_read(conn, attr, buf, len, offset, entry->data, entry->data_len);
}

static ssize_t mp_bt_zephyr_gatts_attr_write(struct bt_conn *conn, const struct bt_gatt_attr *attr, const void *buf, uint16_t len, uint16_t offset, uint8_t flags) {
    uint16_t conn_handle = mp_bt_zephyr_conn_to_handle(conn);

    DEBUG_printf("BLE attr write for handle %d\n", attr->handle);

    mp_bluetooth_gatts_db_entry_t *entry = mp_bluetooth_gatts_db_lookup(
        MP_STATE_PORT(bluetooth_zephyr_root_pointers)->gatts_db, attr->handle);
    if (!entry) {
        return BT_GATT_ERR(BT_ATT_ERR_INVALID_HANDLE);
    }

    // Don't write anything if prepare flag is set
    if (flags & BT_GATT_WRITE_FLAG_PREPARE) {
        return 0;
    }

    // Like with NimBLE, what doesn't fit in the buffer is discarded.
    size_t pos = entry->append ? entry->data_len : offset;
    if (pos > entry->data_alloc) {
        return BT_GATT_ERR(BT_ATT_ERR_INVALID_OFFSET);
    }
    size_t n = MIN(len, entry->data_alloc - pos);
    memcpy(&entry->data[pos], buf, n);
    entry->data_len = pos + n;

    mp_bluetooth_gatts_on_write(conn_handle, attr->handle);

    return len;
}

// Find the attribute of a handle that gatts_register_services() returned, NULL if there is none.
static struct bt_gatt_attr *mp_bt_zephyr_find_attr_by_handle(uint16_t value_handle) {
    mp_bluetooth_zephyr_root_pointers_t *rp = MP_STATE_PORT(bluetooth_zephyr_root_pointers);
    if (mp_bluetooth_gatts_db_lookup(rp->gatts_db, value_handle) == NULL) {
        return NULL;
    }
    for (size_t i = 0; i < rp->n_services; i++) {
        for (struct bt_gatt_attr *attr = rp->services[i]->attrs; attr->uuid != NULL; ++attr) {
            if (attr->handle == value_handle) {
                return attr;
            }
        }
    }
    return NULL;
}

int mp_bluetooth_gatts_notify_indicate(uint16_t conn_handle, uint16_t value_handle, int gatts_op, const uint8_t *value, size_t value_len) {
    if (!mp_bluetooth_is_active()) {
        return ERRNO_BLUETOOTH_NOT_ACTIVE;
    }

    // If no data provided, read from the characteristic database.
    // This matches the behavior of NimBLE and BTstack.
    if (value == NULL) {
        mp_bluetooth_gatts_db_entry_t *entry = mp_bluetooth_gatts_db_lookup(
            MP_STATE_PORT(bluetooth_zephyr_root_pointers)->gatts_db, value_handle);
        if (entry != NULL) {
            value = entry->data;
            value_len = entry->data_len;
        }
    }

    int err = -ENOENT;
    mp_bt_zephyr_conn_t *connection = mp_bt_zephyr_find_connection(conn_handle);

    if (connection) {
        // A value that doesn't fit in the MTU is truncated, like with the other stacks.
        value_len = MIN(value_len, (size_t)bt_gatt_get_mtu(connection->conn) - 3);

        struct bt_gatt_attr *attr_val = mp_bt_zephyr_find_attr_by_handle(value_handle);

        if (attr_val) {
            switch (gatts_op) {
                case MP_BLUETOOTH_GATTS_OP_NOTIFY: {
                    err = HOST_CALL(bt_gatt_notify(connection->conn, attr_val, value, value_len));
                    // Send it now, not at the next poll.
                    mp_zephyr_run_work();
                    break;
                }
                case MP_BLUETOOTH_GATTS_OP_INDICATE: {
                    // Find a free indication params slot from the pool
                    mp_bt_zephyr_indicate_params_t *ind_slot = NULL;
                    for (int i = 0; i < CONFIG_BT_MAX_CONN; i++) {
                        if (!mp_bt_zephyr_indicate_pool[i].in_use) {
                            ind_slot = &mp_bt_zephyr_indicate_pool[i];
                            ind_slot->in_use = true;
                            break;
                        }
                    }
                    if (ind_slot == NULL) {
                        err = -ENOMEM;
                    } else {
                        ind_slot->params.uuid = NULL;
                        ind_slot->params.attr = attr_val;
                        ind_slot->params.func = mp_bt_zephyr_gatt_indicate_done;
                        ind_slot->params.destroy = mp_bt_zephyr_gatt_indicate_destroy;
                        ind_slot->params.data = value;
                        ind_slot->params.len = value_len;
                        err = HOST_CALL(bt_gatt_indicate(connection->conn, &ind_slot->params));
                        if (err != 0) {
                            ind_slot->in_use = false;
                        }
                    }
                    break;
                }
            }
        }
        if (!attr_val && gatts_op == MP_BLUETOOTH_GATTS_OP_NOTIFY) {
            // Handle not in local GATT DB, send raw ATT notification PDU.
            // This supports cases where a GATTC-discovered remote handle is
            // passed to gatts_notify (e.g. perf_gatt_notify.py).
            struct net_buf *buf = HOST_CALL(bt_att_create_pdu(connection->conn, BT_ATT_OP_NOTIFY,
                sizeof(struct bt_att_notify) + value_len));
            if (buf) {
                struct bt_att_notify *nfy = net_buf_add(buf,
                    sizeof(struct bt_att_notify) + value_len);
                nfy->handle = sys_cpu_to_le16(value_handle);
                memcpy(nfy->value, value, value_len);
                bt_att_set_tx_meta_data(buf, NULL, NULL, BT_ATT_CHAN_OPT_NONE);
                err = bt_att_send(connection->conn, buf);
            } else {
                err = -ENOMEM;
            }
            mp_zephyr_run_work();
        }
    }

    return bt_err_to_errno(err);
}

int mp_bluetooth_gatts_set_buffer(uint16_t value_handle, size_t len, bool append) {
    if (!mp_bluetooth_is_active()) {
        return ERRNO_BLUETOOTH_NOT_ACTIVE;
    }
    return mp_bluetooth_gatts_db_resize(MP_STATE_PORT(bluetooth_zephyr_root_pointers)->gatts_db, value_handle, len, append);
}

int mp_bluetooth_get_preferred_mtu(void) {
    if (!mp_bluetooth_is_active()) {
        mp_raise_OSError(ERRNO_BLUETOOTH_NOT_ACTIVE);
    }
    return mp_bluetooth_zephyr_att_mtu;
}

int mp_bluetooth_set_preferred_mtu(uint16_t mtu) {
    if (!mp_bluetooth_is_active()) {
        return ERRNO_BLUETOOTH_NOT_ACTIVE;
    }
    if (mtu < MP_BLUETOOTH_ZEPHYR_ATT_MTU_MIN || mtu > MP_BLUETOOTH_ZEPHYR_ATT_MTU_MAX) {
        return MP_EINVAL;
    }
    mp_bluetooth_zephyr_att_mtu = mtu;
    return 0;
}

#if MICROPY_PY_BLUETOOTH_ENABLE_CENTRAL_MODE

int mp_bluetooth_gap_scan_start(int32_t duration_ms, int32_t interval_us, int32_t window_us, bool active_scan) {
    DEBUG_printf("gap_scan_start: dur=%d\n", (int)duration_ms);

    // Stop any ongoing GAP scan.
    int ret = mp_bluetooth_gap_scan_stop();
    if (ret) {
        return ret;
    }

    struct bt_le_scan_param param = {
        .type = active_scan ? BT_HCI_LE_SCAN_ACTIVE : BT_HCI_LE_SCAN_PASSIVE,
        .options = BT_LE_SCAN_OPT_NONE,
        .interval = MAX(BLE_HCI_SCAN_ITVL_MIN, MIN(BLE_HCI_SCAN_ITVL_MAX, interval_us / 625)),
        .window = MAX(BLE_HCI_SCAN_WINDOW_MIN, MIN(BLE_HCI_SCAN_WINDOW_MAX, window_us / 625)),
    };

    // Drain pending work items (connection cleanup etc) before starting scan.
    mp_zephyr_run_work();

    int err = HOST_CALL(bt_le_scan_start(&param, NULL));
    DEBUG_printf("gap_scan_start: err=%d\n", err);
    if (err != 0) {
        return bt_err_to_errno(err);
    }
    // A duration of 0 means scan until stopped.
    if (duration_ms > 0) {
        k_work_reschedule(&mp_bluetooth_zephyr_gap_scan_timeout, K_MSEC(duration_ms));
    }
    mp_bluetooth_zephyr_gap_scan_state = MP_BLUETOOTH_ZEPHYR_GAP_SCAN_STATE_ACTIVE;
    return 0;
}

int mp_bluetooth_gap_scan_stop(void) {
    DEBUG_printf("mp_bluetooth_gap_scan_stop\n");
    if (!mp_bluetooth_is_active()) {
        return ERRNO_BLUETOOTH_NOT_ACTIVE;
    }
    if (mp_bluetooth_zephyr_gap_scan_state == MP_BLUETOOTH_ZEPHYR_GAP_SCAN_STATE_INACTIVE) {
        // Already stopped.
        return 0;
    }
    mp_bluetooth_zephyr_gap_scan_state = MP_BLUETOOTH_ZEPHYR_GAP_SCAN_STATE_INACTIVE;
    k_work_cancel_delayable(&mp_bluetooth_zephyr_gap_scan_timeout);
    int err = HOST_CALL(bt_le_scan_stop());
    if (err == 0) {
        mp_bluetooth_gap_on_scan_complete();
        return 0;
    }
    return bt_err_to_errno(err);
}

int mp_bluetooth_gap_peripheral_connect(uint8_t addr_type, const uint8_t *addr, int32_t duration_ms, int32_t min_conn_interval_us, int32_t max_conn_interval_us) {
    DEBUG_printf("mp_bluetooth_gap_peripheral_connect: addr_type=%u duration_ms=%d\n", addr_type, (int)duration_ms);
    DEBUG_printf("  addr=%02x:%02x:%02x:%02x:%02x:%02x (BE from MicroPython)\n",
        addr[0], addr[1], addr[2], addr[3], addr[4], addr[5]);
    if (!mp_bluetooth_is_active()) {
        return ERRNO_BLUETOOTH_NOT_ACTIVE;
    }

    // Stop scanning if active (can't scan and initiate connection simultaneously)
    if (mp_bluetooth_zephyr_gap_scan_state != MP_BLUETOOTH_ZEPHYR_GAP_SCAN_STATE_INACTIVE) {
        DEBUG_printf("  stopping active scan before connect\n");
        mp_bluetooth_gap_scan_stop();
    }

    // Convert MicroPython address (BE byte order) to Zephyr address (LE byte order)
    bt_addr_le_t peer_addr;
    peer_addr.type = addr_type;
    for (int i = 0; i < 6; ++i) {
        peer_addr.a.val[i] = addr[5 - i];  // Reverse byte order: BE -> LE
    }

    // Create connection parameters for scanning during connection establishment
    struct bt_conn_le_create_param create_param = {
        .options = 0,
        .interval = BT_GAP_SCAN_FAST_INTERVAL,     // 0x0060 = 60ms in 0.625ms units
        .window = BT_GAP_SCAN_FAST_INTERVAL,       // Same = continuous scanning
        .interval_coded = 0,
        .window_coded = 0,
        .timeout = duration_ms > 0 ? (duration_ms / 10) : (CONFIG_BT_CREATE_CONN_TIMEOUT / 10), // Convert ms to 10ms units
    };

    // Create connection interval parameters
    uint16_t interval_min = min_conn_interval_us > 0
        ? BT_GAP_US_TO_CONN_INTERVAL(min_conn_interval_us)
        : BT_GAP_INIT_CONN_INT_MIN;  // 0x0018 = 30ms in 1.25ms units
    uint16_t interval_max = max_conn_interval_us > 0
        ? BT_GAP_US_TO_CONN_INTERVAL(max_conn_interval_us)
        : BT_GAP_INIT_CONN_INT_MAX;  // 0x0028 = 50ms in 1.25ms units

    struct bt_le_conn_param conn_param = {
        .interval_min = interval_min,
        .interval_max = interval_max,
        .latency = 0,
        .timeout = BT_GAP_MS_TO_CONN_TIMEOUT(4000),  // 4 seconds in 10ms units
    };

    // Process any pending work items before attempting connection.
    // This ensures Zephyr has finished cleaning up any previous connection to
    // the same peer address. Zephyr releases its final connection reference
    // AFTER the disconnected callback returns via a work item.
    mp_zephyr_run_work();

    struct bt_conn *conn = NULL;
    int err = HOST_CALL(bt_conn_le_create(&peer_addr, &create_param, &conn_param, &conn));
    DEBUG_printf("  bt_conn_le_create returned %d\n", err);
    if (err == 0) {
        // Zephyr has its own reference for as long as it tries to connect.
        bt_conn_unref(conn);
    }
    return bt_err_to_errno(err);
}

int mp_bluetooth_gap_peripheral_connect_cancel(void) {
    DEBUG_printf("mp_bluetooth_gap_peripheral_connect_cancel\n");
    if (!mp_bluetooth_is_active()) {
        return ERRNO_BLUETOOTH_NOT_ACTIVE;
    }

    struct bt_conn *conn = bt_conn_lookup_state_le(BT_ID_DEFAULT, NULL, BT_CONN_INITIATING);
    if (conn == NULL) {
        conn = bt_conn_lookup_state_le(BT_ID_DEFAULT, NULL, BT_CONN_SCAN_BEFORE_INITIATING);
    }
    if (conn == NULL) {
        return MP_EALREADY;
    }

    // The connected callback reports the failure. An exception would lose the reference.
    int err = mp_bt_zephyr_try(mp_bt_zephyr_disconnect, conn);
    bt_conn_unref(conn);
    return bt_err_to_errno(err);
}

#endif // MICROPY_PY_BLUETOOTH_ENABLE_CENTRAL_MODE

// Convert to a Zephyr UUID in storage. Attributes only have 16-bit and 128-bit UUIDs, so
// a 32-bit UUID is converted to 128-bit.
// Note: modbluetooth UUIDs store their data in LE.
static struct bt_uuid *create_zephyr_uuid(const mp_obj_bluetooth_uuid_t *uuid, union uuid_u *storage) {
    if (uuid->type == MP_BLUETOOTH_UUID_TYPE_32) {
        uint8_t data[] = { BT_UUID_128_ENCODE(0x00000000, 0x0000, 0x1000, 0x8000, 0x00805F9B34FB) };
        memcpy(&data[12], uuid->data, 4);
        bt_uuid_create(&storage->uuid, data, sizeof(data));
    } else {
        // The type is the length of the data.
        bt_uuid_create(&storage->uuid, uuid->data, uuid->type);
    }
    return &storage->uuid;
}

// GATT callback for MTU updates (handles both local and remote-initiated MTU exchange)
// This callback is registered via bt_gatt_cb_register() and fires whenever the ATT MTU changes.
static void mp_bt_zephyr_gatt_mtu_updated(struct bt_conn *conn, uint16_t tx, uint16_t rx) {
    DEBUG_printf("gatt_mtu_updated: tx=%d rx=%d\n", tx, rx);

    if (!mp_bluetooth_is_active()) {
        return;
    }

    // Only notify Python if the connection is already tracked.
    // This ensures _IRQ_MTU_EXCHANGED fires after _IRQ_CENTRAL_CONNECT/_IRQ_PERIPHERAL_CONNECT.
    // Zephyr may fire this callback before our connection callback runs, so we silently
    // ignore early MTU updates - Python can query the MTU later if needed.
    uint8_t conn_handle = mp_bt_zephyr_conn_to_handle(conn);
    if (conn_handle == 0xFF) {
        DEBUG_printf("gatt_mtu_updated: ignoring (connection not yet tracked)\n");
        return;
    }

    // Effective MTU is the minimum of TX and RX MTU values
    uint16_t mtu = MIN(tx, rx);

    mp_bluetooth_gatts_on_mtu_exchanged(conn_handle, mtu);
}

// GATT callback structure for MTU updates
struct bt_gatt_cb mp_bt_zephyr_gatt_callbacks = {
    .att_mtu_updated = mp_bt_zephyr_gatt_mtu_updated,
};

#if MICROPY_PY_BLUETOOTH_ENABLE_GATT_CLIENT
// Convert Zephyr UUID to MicroPython UUID format.
// Note: modbluetooth UUIDs store their data in LE.
static mp_obj_bluetooth_uuid_t zephyr_uuid_to_mp(const struct bt_uuid *uuid) {
    mp_obj_bluetooth_uuid_t result;
    result.base.type = &mp_type_bluetooth_uuid;
    switch (uuid->type) {
        case BT_UUID_TYPE_16: {
            const struct bt_uuid_16 *u16 = (const struct bt_uuid_16 *)uuid;
            result.type = MP_BLUETOOTH_UUID_TYPE_16;
            result.data[0] = u16->val & 0xff;
            result.data[1] = (u16->val >> 8) & 0xff;
            break;
        }
        case BT_UUID_TYPE_32: {
            const struct bt_uuid_32 *u32 = (const struct bt_uuid_32 *)uuid;
            result.type = MP_BLUETOOTH_UUID_TYPE_32;
            result.data[0] = u32->val & 0xff;
            result.data[1] = (u32->val >> 8) & 0xff;
            result.data[2] = (u32->val >> 16) & 0xff;
            result.data[3] = (u32->val >> 24) & 0xff;
            break;
        }
        case BT_UUID_TYPE_128: {
            const struct bt_uuid_128 *u128 = (const struct bt_uuid_128 *)uuid;
            result.type = MP_BLUETOOTH_UUID_TYPE_128;
            memcpy(result.data, u128->val, 16);
            break;
        }
        default:
            // Should not happen - set to invalid state
            result.type = 0;
            break;
    }
    return result;
}

#endif // MICROPY_PY_BLUETOOTH_ENABLE_GATT_CLIENT

// Memory for the GATT database is outside the GC heap, because the GC doesn't trace it.
static void *gatt_malloc(size_t size) {
    void *ptr = malloc(size);
    if (ptr == NULL) {
        mp_raise_OSError(MP_ENOMEM);
    }
    return ptr;
}

static size_t gatt_uuid_size(const struct bt_uuid *uuid) {
    return uuid->type == BT_UUID_TYPE_16 ? sizeof(struct bt_uuid_16) : sizeof(struct bt_uuid_128);
}

// Set attr to a copy of pattern, with its own copy of the uuid and user_data. At any point
// where this can raise, attr only has pointers that mp_bt_zephyr_free_service can free.
static void gatt_db_add(const struct bt_gatt_attr *pattern, struct bt_gatt_attr *attr, size_t user_data_len) {
    size_t uuid_size = gatt_uuid_size(pattern->uuid);
    attr->uuid = memcpy(gatt_malloc(uuid_size), pattern->uuid, uuid_size);
    if (user_data_len) {
        attr->user_data = memcpy(gatt_malloc(user_data_len), pattern->user_data, user_data_len);
    }
    attr->read = pattern->read;
    attr->write = pattern->write;
    attr->perm = pattern->perm;
}

static void add_service(const struct bt_uuid *u, struct bt_gatt_attr *attr) {
    gatt_db_add(&(struct bt_gatt_attr)BT_GATT_PRIMARY_SERVICE(u), attr, gatt_uuid_size(u));
}

static void add_characteristic(struct add_characteristic *ch, struct bt_gatt_attr *attr_chrc, struct bt_gatt_attr *attr_value) {
    struct bt_gatt_chrc *chrc_data;

    // Add Characteristic Declaration
    gatt_db_add(&(struct bt_gatt_attr)
        BT_GATT_ATTRIBUTE(BT_UUID_GATT_CHRC,
            BT_GATT_PERM_READ,
            bt_gatt_attr_read_chrc, NULL,
            (&(struct bt_gatt_chrc) {})), attr_chrc, sizeof(*chrc_data));

    // Allow prepare writes
    ch->permissions |= BT_GATT_PERM_PREPARE_WRITE;

    // Add Characteristic Value
    gatt_db_add(&(struct bt_gatt_attr)
        BT_GATT_ATTRIBUTE(ch->uuid,
            ch->permissions & GATT_PERM_MASK,
            mp_bt_zephyr_gatts_attr_read, mp_bt_zephyr_gatts_attr_write, NULL), attr_value, 0);

    chrc_data = attr_chrc->user_data;
    chrc_data->properties = ch->properties;
    chrc_data->uuid = attr_value->uuid;
}

static const struct bt_gatt_attr ccc_definition = BT_GATT_CCC(NULL, BT_GATT_PERM_READ | BT_GATT_PERM_WRITE);

static void add_ccc(struct bt_gatt_attr *attr, struct bt_gatt_attr *attr_desc) {
    struct bt_gatt_chrc *chrc = attr->user_data;

    // Check characteristic properties
    if (!(chrc->properties & (BT_GATT_CHRC_NOTIFY | BT_GATT_CHRC_INDICATE))) {
        mp_raise_OSError(MP_EINVAL);
    }

    // Add CCC descriptor to GATT database
    gatt_db_add(&ccc_definition, attr_desc, 0);

    // Each characteristic has its own list of subscribed clients.
    attr_desc->user_data = m_new0(struct bt_gatt_ccc_managed_user_data, 1);
    mp_obj_list_append(MP_STATE_PORT(bluetooth_zephyr_root_pointers)->objs_list, MP_OBJ_FROM_PTR(attr_desc->user_data));
}

static void add_cep(const struct bt_gatt_attr *attr_chrc, struct bt_gatt_attr *attr_desc) {
    struct bt_gatt_chrc *chrc = attr_chrc->user_data;
    struct bt_gatt_cep cep_value;

    // Extended Properties bit shall be set
    if (!(chrc->properties & BT_GATT_CHRC_EXT_PROP)) {
        mp_raise_OSError(MP_EINVAL);
    }

    cep_value.properties = 0x0000;

    // Add CEP descriptor to GATT database
    gatt_db_add(&(struct bt_gatt_attr)BT_GATT_CEP(&cep_value), attr_desc, sizeof(cep_value));
}

static void add_descriptor(struct bt_gatt_attr *chrc, struct add_descriptor *d, struct bt_gatt_attr *attr_desc) {
    if (!bt_uuid_cmp(d->uuid, BT_UUID_GATT_CEP)) {
        add_cep(chrc, attr_desc);
    } else if (!bt_uuid_cmp(d->uuid, BT_UUID_GATT_CCC)) {
        add_ccc(chrc, attr_desc);
    } else {
        // Allow prepare writes
        d->permissions |= BT_GATT_PERM_PREPARE_WRITE;

        gatt_db_add(&(struct bt_gatt_attr)
            BT_GATT_DESCRIPTOR(d->uuid,
                d->permissions & GATT_PERM_MASK,
                mp_bt_zephyr_gatts_attr_read, mp_bt_zephyr_gatts_attr_write, NULL), attr_desc, 0);
    }
}

// Free all memory associated with a GATT service.
// Called when unregistering services to prevent memory leaks.
//
// Memory allocation pattern in GATT registration:
// - gatt_db_add() allocates attr->uuid via malloc for ALL attributes
// - gatt_db_add() allocates attr->user_data via malloc ONLY when user_data_len > 0:
//   - Service declaration (index 0): user_data = malloc'd copy of service UUID
//   - Characteristic declaration: user_data = malloc'd bt_gatt_chrc struct
//   - Other attrs: user_data is NULL, or for a CCC is on the GC heap
// - Service struct and attrs array are one malloc in mp_bluetooth_gatts_register_service
//
// We must NOT free user_data that is GC managed.
// We identify characteristic declarations by their read callback (bt_gatt_attr_read_chrc).
static void mp_bt_zephyr_free_service(struct bt_gatt_service *service) {
    if (service == NULL) {
        return;
    }

    if (service->attrs != NULL) {
        // First: free user_data for service declaration (index 0) and characteristic declarations
        // Service declaration is always at index 0
        if (service->attr_count > 0 && service->attrs[0].user_data != NULL) {
            free(service->attrs[0].user_data);
        }

        // Characteristic declarations have read callback = bt_gatt_attr_read_chrc
        extern ssize_t bt_gatt_attr_read_chrc(struct bt_conn *conn,
            const struct bt_gatt_attr *attr, void *buf, uint16_t len, uint16_t offset);
        for (size_t i = 1; i < service->attr_count; i++) {
            struct bt_gatt_attr *attr = &service->attrs[i];
            if (attr->read == bt_gatt_attr_read_chrc && attr->user_data != NULL) {
                free(attr->user_data);
            }
        }

        // Second: free all UUIDs (all were malloc'd by gatt_db_add)
        for (size_t i = 0; i < service->attr_count; i++) {
            if (service->attrs[i].uuid != NULL) {
                free((void *)service->attrs[i].uuid);
            }
        }
    }

    // Free the service struct and its attributes array
    free(service);
}

#if CONFIG_BT_GATT_DYNAMIC_DB
// Unregister and free all services, including one that was only partly created.
static void mp_bt_zephyr_unregister_services(void) {
    mp_bluetooth_zephyr_root_pointers_t *rp = MP_STATE_PORT(bluetooth_zephyr_root_pointers);
    for (size_t i = 0; i < rp->n_services; ++i) {
        bt_gatt_service_unregister(rp->services[i]);
        mp_bt_zephyr_free_service(rp->services[i]);
        rp->services[i] = NULL;
    }
    rp->n_services = 0;

    // Freed memory is only reused after a reset of the pool.
    #if MICROPY_BLUETOOTH_ZEPHYR_GATT_POOL
    mp_zephyr_gatt_pool_reset();
    #endif
}
#endif

// GATT Client implementation
#if MICROPY_PY_BLUETOOTH_ENABLE_GATT_CLIENT

// Notification and indication callback. The return value never asks Zephyr to
// unsubscribe, because it would write to the CCCD.
static uint8_t gattc_notify_cb(struct bt_conn *conn,
    struct bt_gatt_subscribe_params *params,
    const void *data, uint16_t length) {

    // No data means that the subscription was removed.
    if (data == NULL || !mp_bluetooth_is_active()) {
        return BT_GATT_ITER_CONTINUE;
    }

    uint16_t conn_handle = mp_bt_zephyr_conn_to_handle(conn);

    // Zephyr doesn't tell notifications and indications apart, but the header of the
    // ATT PDU is still there in front of the value.
    const struct bt_att_hdr *hdr = (const void *)((const uint8_t *)data
        - sizeof(struct bt_att_notify) - sizeof(struct bt_att_hdr));
    uint8_t event = hdr->code == BT_ATT_OP_INDICATE ? MP_BLUETOOTH_IRQ_GATTC_INDICATE : MP_BLUETOOTH_IRQ_GATTC_NOTIFY;

    DEBUG_printf("gattc_notify_cb: event=%d conn_handle=%d value_handle=0x%04x length=%d\n",
        event, conn_handle, params->value_handle, length);

    const uint8_t *data_ptr = data;
    mp_bluetooth_gattc_on_data_available(event, conn_handle, params->value_handle,
        &data_ptr, &length, 1);

    return BT_GATT_ITER_CONTINUE;
}

// Register to receive everything the server sends for this handle, like NimBLE
// does. This is only local, the CCCD is left for Python to write.
static void gattc_register_subscription(struct bt_conn *conn, uint16_t value_handle) {
    mp_bt_zephyr_conn_t *connection = mp_bt_zephyr_lookup_conn(conn);
    if (connection == NULL) {
        return;
    }

    for (mp_bt_zephyr_subscription_t *sub = connection->subscriptions; sub != NULL; sub = sub->next) {
        if (sub->params.value_handle == value_handle) {
            return;
        }
    }

    // On native Zephyr this runs on the BT RX thread, which needs the GIL to allocate.
    #if MICROPY_PY_BLUETOOTH_USE_SYNC_EVENTS_WITH_INTERLOCK
    mp_state_thread_t *ts_orig = mp_thread_get_state();
    mp_state_thread_t ts;
    if (ts_orig == NULL) {
        mp_thread_init_state(&ts, MICROPY_PY_BLUETOOTH_SYNC_EVENT_STACK_SIZE, NULL, NULL);
        MP_THREAD_GIL_ENTER();
    }
    #endif

    mp_bt_zephyr_subscription_t *sub = m_new_obj_maybe(mp_bt_zephyr_subscription_t);
    if (sub != NULL) {
        memset(sub, 0, sizeof(*sub));
        sub->params.notify = gattc_notify_cb;
        sub->params.value_handle = value_handle;
        // These must be set, but are only used to write the CCCD.
        sub->params.ccc_handle = value_handle + 1;
        sub->params.value = BT_GATT_CCC_NOTIFY;
        // Have Zephyr remove it on disconnect, also if the peer is bonded.
        atomic_set_bit(sub->params.flags, BT_GATT_SUBSCRIBE_FLAG_VOLATILE);
        if (bt_gatt_resubscribe(conn->id, bt_conn_get_dst(conn), &sub->params) == 0) {
            sub->next = connection->subscriptions;
            connection->subscriptions = sub;
        }
    }

    #if MICROPY_PY_BLUETOOTH_USE_SYNC_EVENTS_WITH_INTERLOCK
    if (ts_orig == NULL) {
        MP_THREAD_GIL_EXIT();
        mp_thread_set_state(ts_orig);
    }
    #endif
}

// Service discovery callback
static uint8_t gattc_service_discover_cb(struct bt_conn *conn,
    const struct bt_gatt_attr *attr, struct bt_gatt_discover_params *params) {

    uint16_t conn_handle = mp_bt_zephyr_conn_to_handle(conn);
    if (conn_handle == 0xFF) {
        return BT_GATT_ITER_STOP;
    }

    if (attr == NULL) {
        // Discovery complete
        params->func = NULL;
        mp_bluetooth_gattc_on_discover_complete(MP_BLUETOOTH_IRQ_GATTC_SERVICE_DONE, conn_handle, 0);
        return BT_GATT_ITER_STOP;
    }

    // Extract service info from attribute
    const struct bt_gatt_service_val *svc = (const struct bt_gatt_service_val *)attr->user_data;
    mp_obj_bluetooth_uuid_t service_uuid = zephyr_uuid_to_mp(svc->uuid);

    // Report service: start_handle from attr->handle, end_handle from service_val
    mp_bluetooth_gattc_on_primary_service_result(conn_handle, attr->handle, svc->end_handle, &service_uuid);

    return BT_GATT_ITER_CONTINUE;
}

// Characteristic discovery callback
static uint8_t gattc_characteristic_discover_cb(struct bt_conn *conn,
    const struct bt_gatt_attr *attr, struct bt_gatt_discover_params *params) {

    mp_bt_zephyr_conn_t *connection = mp_bt_zephyr_lookup_conn(conn);
    if (connection == NULL) {
        return BT_GATT_ITER_STOP;
    }
    uint16_t conn_handle = bt_conn_index(conn);

    // If there's a pending characteristic, report it now that its end handle is known. That
    // is one before the next characteristic, or the end of the discovery.
    if (connection->pending_char.value_handle != 0) {
        uint16_t value_handle = connection->pending_char.value_handle;
        connection->pending_char.value_handle = 0;
        mp_bluetooth_gattc_on_characteristic_result(conn_handle,
            value_handle,
            attr != NULL ? attr->handle - 1 : params->end_handle,
            connection->pending_char.properties,
            &connection->pending_char.uuid);
    }

    if (attr == NULL) {
        // Discovery complete
        params->func = NULL;
        mp_bluetooth_gattc_on_discover_complete(MP_BLUETOOTH_IRQ_GATTC_CHARACTERISTIC_DONE, conn_handle, 0);
        return BT_GATT_ITER_STOP;
    }

    // Extract characteristic info
    const struct bt_gatt_chrc *chrc = (const struct bt_gatt_chrc *)attr->user_data;

    // Like with NimBLE, notifications also arrive from characteristics that are filtered out.
    if (chrc->properties & (BT_GATT_CHRC_NOTIFY | BT_GATT_CHRC_INDICATE)) {
        gattc_register_subscription(conn, chrc->value_handle);
    }

    if (connection->discover_char_filter == NULL || bt_uuid_cmp(chrc->uuid, connection->discover_char_filter) == 0) {
        connection->pending_char.value_handle = chrc->value_handle;
        connection->pending_char.properties = chrc->properties;
        connection->pending_char.uuid = zephyr_uuid_to_mp(chrc->uuid);
    }

    return BT_GATT_ITER_CONTINUE;
}

static uint8_t gattc_descriptor_discover_cb(struct bt_conn *conn,
    const struct bt_gatt_attr *attr, struct bt_gatt_discover_params *params) {

    mp_bt_zephyr_conn_t *connection = mp_bt_zephyr_lookup_conn(conn);
    if (connection == NULL) {
        return BT_GATT_ITER_STOP;
    }
    uint16_t conn_handle = bt_conn_index(conn);

    if (attr == NULL) {
        // Discovery complete
        params->func = NULL;
        mp_bluetooth_gattc_on_discover_complete(MP_BLUETOOTH_IRQ_GATTC_DESCRIPTOR_DONE, conn_handle, 0);
        return BT_GATT_ITER_STOP;
    }

    // The characteristic may not have been discovered, if its handle was already known.
    if (!bt_uuid_cmp(attr->uuid, BT_UUID_GATT_CCC)) {
        gattc_register_subscription(conn, connection->discover_char_value_handle);
    }

    // Report descriptor
    mp_obj_bluetooth_uuid_t desc_uuid = zephyr_uuid_to_mp(attr->uuid);
    mp_bluetooth_gattc_on_descriptor_result(conn_handle, attr->handle, &desc_uuid);

    return BT_GATT_ITER_CONTINUE;
}

// Read callback. Zephyr would continue with the rest of a long value, but like with NimBLE
// there is one read, of what fits in the MTU.
static uint8_t gattc_read_cb(struct bt_conn *conn, uint8_t err,
    struct bt_gatt_read_params *params, const void *data, uint16_t length) {

    uint16_t conn_handle = mp_bt_zephyr_conn_to_handle(conn);
    if (conn_handle != 0xFF) {
        // A handler can start the next read.
        uint16_t value_handle = params->single.handle;
        params->func = NULL;
        if (err == 0) {
            // There is no data for an empty value.
            const uint8_t *data_ptr = data != NULL ? data : (const uint8_t *)"";
            mp_bluetooth_gattc_on_data_available(MP_BLUETOOTH_IRQ_GATTC_READ_RESULT,
                conn_handle, value_handle, &data_ptr, &length, 1);
        }
        mp_bluetooth_gattc_on_read_write_status(MP_BLUETOOTH_IRQ_GATTC_READ_DONE,
            conn_handle, value_handle, err);
    }
    return BT_GATT_ITER_STOP;
}

// Write callback
static void gattc_write_cb(struct bt_conn *conn, uint8_t err,
    struct bt_gatt_write_params *params) {

    uint16_t conn_handle = mp_bt_zephyr_conn_to_handle(conn);
    if (conn_handle != 0xFF) {
        params->func = NULL;
        mp_bluetooth_gattc_on_read_write_status(MP_BLUETOOTH_IRQ_GATTC_WRITE_DONE,
            conn_handle, params->handle, err);
    }
}

// The new MTU is reported by mp_bt_zephyr_gatt_mtu_updated().
static void gattc_mtu_exchange_cb(struct bt_conn *conn, uint8_t err,
    struct bt_gatt_exchange_params *params) {
    (void)conn;
    (void)params;
    DEBUG_printf("GATTC MTU exchange complete: err=%d\n", err);
}

static struct bt_gatt_exchange_params gattc_mtu_params = {
    .func = gattc_mtu_exchange_cb,
};

static int gattc_discover(uint16_t conn_handle, uint8_t type, bt_gatt_discover_func_t func,
    uint16_t start_handle, uint16_t end_handle, const mp_obj_bluetooth_uuid_t *uuid) {
    if (!mp_bluetooth_is_active()) {
        return ERRNO_BLUETOOTH_NOT_ACTIVE;
    }
    mp_bt_zephyr_conn_t *connection = mp_bt_zephyr_find_connection(conn_handle);
    if (connection == NULL) {
        return MP_ENOTCONN;
    }
    if (start_handle == 0 || start_handle > end_handle) {
        return MP_EINVAL;
    }
    struct bt_gatt_discover_params *params = &connection->discover_params;
    if (params->func != NULL) {
        return MP_EBUSY;
    }

    memset(params, 0, sizeof(*params));
    params->func = func;
    params->start_handle = start_handle;
    params->end_handle = end_handle;
    params->type = type;
    const struct bt_uuid *zephyr_uuid = uuid ? create_zephyr_uuid(uuid, &connection->discover_uuid) : NULL;
    if (type == BT_GATT_DISCOVER_CHARACTERISTIC) {
        // Zephyr can filter by UUID, but then the callback doesn't see the next characteristic,
        // which gives the end handle. So discover all and filter in the callback.
        connection->discover_char_filter = zephyr_uuid;
        connection->pending_char.value_handle = 0;
    } else {
        params->uuid = zephyr_uuid;
    }

    int err = HOST_CALL(bt_gatt_discover(connection->conn, params));
    if (err != 0) {
        params->func = NULL;
        return bt_err_to_errno(err);
    }
    // Send the ATT request now, not at the next poll.
    mp_zephyr_run_work();
    return 0;
}

int mp_bluetooth_gattc_discover_primary_services(uint16_t conn_handle, const mp_obj_bluetooth_uuid_t *uuid) {
    return gattc_discover(conn_handle, BT_GATT_DISCOVER_PRIMARY, gattc_service_discover_cb,
        BT_ATT_FIRST_ATTRIBUTE_HANDLE, BT_ATT_LAST_ATTRIBUTE_HANDLE, uuid);
}

int mp_bluetooth_gattc_discover_characteristics(uint16_t conn_handle, uint16_t start_handle, uint16_t end_handle, const mp_obj_bluetooth_uuid_t *uuid) {
    return gattc_discover(conn_handle, BT_GATT_DISCOVER_CHARACTERISTIC, gattc_characteristic_discover_cb,
        start_handle, end_handle, uuid);
}

int mp_bluetooth_gattc_discover_descriptors(uint16_t conn_handle, uint16_t start_handle, uint16_t end_handle) {
    mp_bt_zephyr_conn_t *connection = mp_bt_zephyr_find_connection(conn_handle);
    if (connection != NULL && connection->discover_params.func == NULL) {
        connection->discover_char_value_handle = start_handle;
    }
    // The start handle is the characteristic value, the descriptors are after it.
    return gattc_discover(conn_handle, BT_GATT_DISCOVER_DESCRIPTOR, gattc_descriptor_discover_cb,
        start_handle + 1, end_handle, NULL);
}

int mp_bluetooth_gattc_read(uint16_t conn_handle, uint16_t value_handle) {
    if (!mp_bluetooth_is_active()) {
        return ERRNO_BLUETOOTH_NOT_ACTIVE;
    }
    mp_bt_zephyr_conn_t *connection = mp_bt_zephyr_find_connection(conn_handle);
    if (connection == NULL) {
        return MP_ENOTCONN;
    }
    struct bt_gatt_read_params *params = &connection->read_params;
    if (params->func != NULL) {
        return MP_EBUSY;
    }

    memset(params, 0, sizeof(*params));
    params->func = gattc_read_cb;
    params->handle_count = 1;
    params->single.handle = value_handle;
    int err = HOST_CALL(bt_gatt_read(connection->conn, params));
    if (err != 0) {
        params->func = NULL;
        return bt_err_to_errno(err);
    }
    mp_zephyr_run_work();
    return 0;
}

int mp_bluetooth_gattc_write(uint16_t conn_handle, uint16_t value_handle, const uint8_t *value, size_t value_len, unsigned int mode) {
    if (!mp_bluetooth_is_active()) {
        return ERRNO_BLUETOOTH_NOT_ACTIVE;
    }
    mp_bt_zephyr_conn_t *connection = mp_bt_zephyr_find_connection(conn_handle);
    if (connection == NULL) {
        return MP_ENOTCONN;
    }

    int err;
    if (mode == MP_BLUETOOTH_WRITE_MODE_NO_RESPONSE) {
        // Write without response
        err = HOST_CALL(bt_gatt_write_without_response(connection->conn, value_handle, value, value_len, false));
    } else {
        struct bt_gatt_write_params *params = &connection->write_params;
        if (params->func != NULL) {
            return MP_EBUSY;
        }
        memset(params, 0, sizeof(*params));
        params->func = gattc_write_cb;
        params->handle = value_handle;
        params->data = value;
        // Truncate like the other stacks do, rather than let the host start a long write,
        // which this configuration doesn't support.
        params->length = MIN(value_len, (size_t)bt_gatt_get_mtu(connection->conn) - 3);
        err = HOST_CALL(bt_gatt_write(connection->conn, params));
        if (err != 0) {
            params->func = NULL;
        }
    }

    if (err == 0) {
        mp_zephyr_run_work();
    }
    return bt_err_to_errno(err);
}

int mp_bluetooth_gattc_exchange_mtu(uint16_t conn_handle) {
    if (!mp_bluetooth_is_active()) {
        return ERRNO_BLUETOOTH_NOT_ACTIVE;
    }
    struct bt_conn *conn = mp_bt_zephyr_get_conn(conn_handle);
    if (conn == NULL) {
        return MP_ENOTCONN;
    }
    int err = HOST_CALL(bt_gatt_exchange_mtu(conn, &gattc_mtu_params));
    if (err == 0) {
        mp_zephyr_run_work();
    }
    return bt_err_to_errno(err);
}

#endif // MICROPY_PY_BLUETOOTH_ENABLE_GATT_CLIENT

// ============================================================================
// Pairing/Bonding Implementation (Phase 1: Basic pairing without persistent storage)
// ============================================================================

// Authentication callback handlers that translate Zephyr auth events to MicroPython IRQ events

// Start tracking a pairing. The callbacks that ask for user input also do this, because
// there is no other notice of a pairing that the peer starts.
static void mp_bt_zephyr_pairing_started(mp_bt_zephyr_conn_t *connection) {
    if (connection->pairing_state == MP_BT_ZEPHYR_PAIRING_IDLE) {
        connection->pairing_state = MP_BT_ZEPHYR_PAIRING_STARTED;
        connection->display_passkey = -1;
    }
}

static void zephyr_passkey_display_cb(struct bt_conn *conn, unsigned int passkey) {
    DEBUG_printf("zephyr_passkey_display_cb: passkey=%06u\n", passkey);
    mp_bt_zephyr_conn_t *connection = mp_bt_zephyr_lookup_conn(conn);
    if (connection != NULL) {
        mp_bt_zephyr_pairing_started(connection);
        connection->display_passkey = passkey;
        mp_bluetooth_gap_on_passkey_action(bt_conn_index(conn), MP_BLUETOOTH_PASSKEY_ACTION_DISPLAY, passkey);
    }
}

static void zephyr_passkey_entry_cb(struct bt_conn *conn) {
    DEBUG_printf("zephyr_passkey_entry_cb\n");
    mp_bt_zephyr_conn_t *connection = mp_bt_zephyr_lookup_conn(conn);
    if (connection != NULL) {
        mp_bt_zephyr_pairing_started(connection);
        mp_bluetooth_gap_on_passkey_action(bt_conn_index(conn), MP_BLUETOOTH_PASSKEY_ACTION_INPUT, 0);
    }
}

static void zephyr_passkey_confirm_cb(struct bt_conn *conn, unsigned int passkey) {
    DEBUG_printf("zephyr_passkey_confirm_cb: passkey=%06u\n", passkey);
    mp_bt_zephyr_conn_t *connection = mp_bt_zephyr_lookup_conn(conn);
    if (connection != NULL) {
        mp_bt_zephyr_pairing_started(connection);
        mp_bluetooth_gap_on_passkey_action(bt_conn_index(conn), MP_BLUETOOTH_PASSKEY_ACTION_NUMERIC_COMPARISON, passkey);
    }
}

static void zephyr_pairing_confirm_cb(struct bt_conn *conn) {
    DEBUG_printf("zephyr_pairing_confirm_cb\n");
    mp_bt_zephyr_conn_t *connection = mp_bt_zephyr_lookup_conn(conn);
    if (connection != NULL) {
        mp_bt_zephyr_pairing_started(connection);
        // Like NimBLE, accept Just Works pairing without an _IRQ_PASSKEY_ACTION event.
        bt_conn_auth_pairing_confirm(conn);
    }
}

// Zephyr requires this callback. The result of the pairing is reported by the others.
static void zephyr_auth_cancel_cb(struct bt_conn *conn) {
    (void)conn;
    DEBUG_printf("zephyr_auth_cancel_cb\n");
}

static void zephyr_pairing_complete_cb(struct bt_conn *conn, bool bonded) {
    DEBUG_printf("zephyr_pairing_complete_cb: bonded=%d\n", bonded);
    mp_bt_zephyr_conn_t *connection = mp_bt_zephyr_lookup_conn(conn);
    if (connection == NULL) {
        return;
    }

    connection->bonded = bonded;
    if (connection->pairing_state == MP_BT_ZEPHYR_PAIRING_ENCRYPTED) {
        connection->pairing_state = MP_BT_ZEPHYR_PAIRING_IDLE;
        mp_bt_zephyr_report_security(connection);
    } else if (connection->pairing_state != MP_BT_ZEPHYR_PAIRING_IDLE) {
        connection->pairing_state = MP_BT_ZEPHYR_PAIRING_COMPLETE;
    }
}

static void zephyr_pairing_failed_cb(struct bt_conn *conn, enum bt_security_err reason) {
    DEBUG_printf("zephyr_pairing_failed_cb: reason=%d\n", reason);
    mp_bt_zephyr_conn_t *connection = mp_bt_zephyr_lookup_conn(conn);
    if (connection == NULL) {
        return;
    }

    // If pairing fails before the link is encrypted then security_changed is also called,
    // before or after this, and reports it.
    bool encrypted = connection->pairing_state == MP_BT_ZEPHYR_PAIRING_ENCRYPTED;
    connection->pairing_state = MP_BT_ZEPHYR_PAIRING_IDLE;
    if (encrypted) {
        mp_bt_zephyr_report_security(connection);
    }
}

// Security configuration flags
static bool mp_bt_zephyr_mitm_protection = false;  // Default: No MITM (Just Works)
static bool mp_bt_zephyr_le_secure = false;       // Default: Allow legacy pairing
static bool mp_bt_zephyr_bonding = true;          // Default: Bonding enabled (CONFIG_BT_BONDABLE=1)

// Zephyr derives the IO capability from which callbacks are set. A connection keeps using
// the callbacks that were registered when its first pairing started, so these can't change.
#define AUTH_CALLBACKS(display, entry, confirm) { \
        .passkey_display = display, \
        .passkey_entry = entry, \
        .passkey_confirm = confirm, \
        .pairing_confirm = zephyr_pairing_confirm_cb, \
        .cancel = zephyr_auth_cancel_cb, \
}

static const struct bt_conn_auth_cb mp_bt_zephyr_auth_callbacks[] = {
    [MP_BLUETOOTH_IO_CAPABILITY_DISPLAY_ONLY] =
        AUTH_CALLBACKS(zephyr_passkey_display_cb, NULL, NULL),
    [MP_BLUETOOTH_IO_CAPABILITY_DISPLAY_YESNO] =
        AUTH_CALLBACKS(zephyr_passkey_display_cb, NULL, zephyr_passkey_confirm_cb),
    [MP_BLUETOOTH_IO_CAPABILITY_KEYBOARD_ONLY] =
        AUTH_CALLBACKS(NULL, zephyr_passkey_entry_cb, NULL),
    [MP_BLUETOOTH_IO_CAPABILITY_NO_INPUT_OUTPUT] =
        AUTH_CALLBACKS(NULL, NULL, NULL),
    [MP_BLUETOOTH_IO_CAPABILITY_KEYBOARD_DISPLAY] =
        AUTH_CALLBACKS(zephyr_passkey_display_cb, zephyr_passkey_entry_cb, zephyr_passkey_confirm_cb),
};

struct bt_conn_auth_info_cb mp_bt_zephyr_auth_info_callbacks = {
    .pairing_complete = zephyr_pairing_complete_cb,
    .pairing_failed = zephyr_pairing_failed_cb,
};

// ============================================================================
// Pairing/Bonding API Implementation
// ============================================================================

int mp_bluetooth_gap_pair(uint16_t conn_handle) {
    DEBUG_printf("mp_bluetooth_gap_pair: conn_handle=%d mitm=%d le_secure=%d bonding=%d io_cap=%d\n",
        conn_handle, mp_bt_zephyr_mitm_protection, mp_bt_zephyr_le_secure,
        mp_bt_zephyr_bonding, mp_bt_zephyr_io_capability);

    if (!mp_bluetooth_is_active()) {
        return ERRNO_BLUETOOTH_NOT_ACTIVE;
    }

    mp_bt_zephyr_conn_t *connection = mp_bt_zephyr_find_connection(conn_handle);
    if (connection == NULL) {
        return MP_ENOTCONN;
    }
    struct bt_conn *conn = connection->conn;

    // Zephyr raises the required level while it waits for the result of a security request.
    if (connection->pairing_state != MP_BT_ZEPHYR_PAIRING_IDLE
        || conn->required_sec_level > conn->sec_level) {
        return MP_EALREADY;
    }

    // Determine if MITM protection is actually achievable based on IO capability.
    // NO_INPUT_OUTPUT cannot provide MITM protection.
    // When MITM is requested but not achievable, we downgrade to L2 (Just Works)
    // to match NimBLE behavior which also downgrades in this case.
    bool mitm_possible = (mp_bt_zephyr_io_capability != MP_BLUETOOTH_IO_CAPABILITY_NO_INPUT_OUTPUT);
    bool request_mitm = mp_bt_zephyr_mitm_protection && mitm_possible;

    // Choose security level based on config flags and achievable MITM:
    // - le_secure=true, mitm achievable: BT_SECURITY_L4 (SC required + MITM)
    // - le_secure=false, mitm achievable: BT_SECURITY_L3 (MITM required, legacy or SC)
    // - mitm not achievable/requested: BT_SECURITY_L2 (Just Works, legacy or SC)
    //
    // Note: Zephyr doesn't have a security level for "SC without MITM". With L2,
    // SC will be used if both devices support it. The le_secure flag indicates
    // preference for SC, but can't be strictly enforced without MITM.
    bt_security_t sec_level;

    if (mp_bt_zephyr_le_secure && request_mitm) {
        sec_level = BT_SECURITY_L4;  // SC required + MITM
        DEBUG_printf("  Requesting BT_SECURITY_L4 (SC + MITM)\n");
    } else if (request_mitm) {
        sec_level = BT_SECURITY_L3;  // MITM required (legacy or SC)
        DEBUG_printf("  Requesting BT_SECURITY_L3 (MITM)\n");
    } else {
        sec_level = BT_SECURITY_L2;  // Just Works (legacy or SC)
        DEBUG_printf("  Requesting BT_SECURITY_L2 (Just Works)\n");
        if (mp_bt_zephyr_mitm_protection && !mitm_possible) {
            DEBUG_printf("  Note: MITM requested but IO capability is NO_INPUT_NO_OUTPUT, using Just Works\n");
        }
    }

    if (conn->sec_level >= sec_level) {
        // Zephyr has nothing to do, so there is no callback.
        mp_bt_zephyr_report_security(connection);
        return 0;
    }

    // With the key of a bond, only the encryption is started and pairing_complete is never
    // called. If Zephyr pairs again for a higher level then a passkey callback tracks it.
    int ltk_type = BT_KEYS_LTK_P256 | (conn->role == BT_HCI_ROLE_CENTRAL ? BT_KEYS_LTK : BT_KEYS_PERIPH_LTK);
    if (bt_keys_find(ltk_type, conn->id, &conn->le.dst) == NULL) {
        mp_bt_zephyr_pairing_started(connection);
    }

    int err = bt_conn_set_security(conn, sec_level);
    DEBUG_printf("  bt_conn_set_security returned %d\n", err);

    if (err && err != -EALREADY) {
        connection->pairing_state = MP_BT_ZEPHYR_PAIRING_IDLE;
        if (err == -EBUSY) {
            // The peer has started pairing, or encryption with existing keys.
            return MP_EALREADY;
        }
    }

    return bt_err_to_errno(err);
}

int mp_bluetooth_gap_unpair(uint8_t addr_type, const uint8_t *addr) {
    DEBUG_printf("mp_bluetooth_gap_unpair: addr=%p\n", addr);

    bt_addr_le_t le_addr;
    if (addr != NULL) {
        le_addr.type = addr_type;
        // MicroPython addresses are big endian, Zephyr's are little endian.
        for (int i = 0; i < 6; ++i) {
            le_addr.a.val[i] = addr[5 - i];
        }
    }

    #if MICROPY_PY_BLUETOOTH_ENABLE_PAIRING_BONDING
    // Delete stored bond keys from Python secret storage.
    // With CONFIG_BT_SETTINGS=0, Zephyr's bt_keys_clear() skips the IS_ENABLED
    // delete path, so we handle deletion at the MicroPython API level instead.
    if (addr == NULL) {
        // Delete all: always request index 0 since each deletion shifts entries down.
        // Copy addr to stack local before calling set_secret to avoid GC collecting
        // the Python bytes object backing the get_secret return value.
        const uint8_t *value;
        size_t value_len;
        bt_addr_le_t del_addr;
        for (uint8_t i = 0; i < CONFIG_BT_MAX_PAIRED; i++) {
            if (!mp_bluetooth_gap_on_get_secret(
                MP_BLUETOOTH_ZEPHYR_SECRET_KEYS, 0,
                NULL, 0, &value, &value_len)) {
                break;
            }
            if (value_len >= sizeof(bt_addr_le_t)) {
                memcpy(&del_addr, value, sizeof(bt_addr_le_t));
                mp_bluetooth_gap_on_set_secret(
                    MP_BLUETOOTH_ZEPHYR_SECRET_KEYS,
                    (const uint8_t *)&del_addr, sizeof(bt_addr_le_t),
                    NULL, 0);
            }
        }
    } else {
        mp_bluetooth_gap_on_set_secret(
            MP_BLUETOOTH_ZEPHYR_SECRET_KEYS,
            (const uint8_t *)&le_addr, sizeof(bt_addr_le_t),
            NULL, 0);
    }
    #endif

    return bt_unpair(BT_ID_DEFAULT, addr == NULL ? NULL : &le_addr);
}

static mp_sched_node_t mp_bt_zephyr_reject_node;

static void mp_bt_zephyr_deferred_reject(mp_sched_node_t *node) {
    if (!mp_bluetooth_is_active()) {
        return;
    }
    // The scheduler can run from within a callback or a wait loop: try again later.
    if (mp_zephyr_kernel_active()) {
        mp_sched_schedule_node(node, mp_bt_zephyr_deferred_reject);
        return;
    }
    for (size_t i = 0; i < CONFIG_BT_MAX_CONN; ++i) {
        mp_bt_zephyr_conn_t *connection = mp_bt_zephyr_find_connection(i);
        if (connection != NULL && connection->pairing_state == MP_BT_ZEPHYR_PAIRING_REJECTED) {
            connection->pairing_state = MP_BT_ZEPHYR_PAIRING_STARTED;
            bt_conn_auth_cancel(connection->conn);
        }
    }
}

int mp_bluetooth_gap_passkey(uint16_t conn_handle, uint8_t action, mp_int_t passkey) {
    DEBUG_printf("mp_bluetooth_gap_passkey: conn_handle=%d action=%d passkey=%d\n",
        conn_handle, action, (int)passkey);

    if (!mp_bluetooth_is_active()) {
        return ERRNO_BLUETOOTH_NOT_ACTIVE;
    }

    mp_bt_zephyr_conn_t *connection = mp_bt_zephyr_find_connection(conn_handle);
    if (connection == NULL) {
        return MP_ENOTCONN;
    }
    struct bt_conn *conn = connection->conn;

    int err = 0;

    switch (action) {
        case MP_BLUETOOTH_PASSKEY_ACTION_INPUT:
            // User entered passkey that was displayed by the remote device
            if (passkey < 0 || passkey > 999999) {
                return MP_EINVAL;
            }
            err = bt_conn_auth_passkey_entry(conn, (unsigned int)passkey);
            break;

        case MP_BLUETOOTH_PASSKEY_ACTION_DISPLAY:
            // Zephyr chooses the passkey, it can't be changed.
            if (connection->pairing_state == MP_BT_ZEPHYR_PAIRING_IDLE
                || passkey < 0 || passkey != connection->display_passkey) {
                return MP_EINVAL;
            }
            break;

        case MP_BLUETOOTH_PASSKEY_ACTION_NUMERIC_COMPARISON:
            // User confirmed numeric comparison
            if (passkey != 0) {
                // Non-zero means user confirmed passkey matches
                err = bt_conn_auth_passkey_confirm(conn);
            } else {
                // Zero means user rejected/cancelled
                // The host continues the pairing after the callback that asked for this, so
                // it can't be cancelled from there.
                if (mp_zephyr_kernel_active()
                    && connection->pairing_state == MP_BT_ZEPHYR_PAIRING_STARTED) {
                    connection->pairing_state = MP_BT_ZEPHYR_PAIRING_REJECTED;
                    mp_sched_schedule_node(&mp_bt_zephyr_reject_node, mp_bt_zephyr_deferred_reject);
                    break;
                }
                err = bt_conn_auth_cancel(conn);
            }
            break;

        case MP_BLUETOOTH_PASSKEY_ACTION_NONE:
            // Just Works pairing - confirm
            err = bt_conn_auth_pairing_confirm(conn);
            break;

        default:
            return MP_EINVAL;
    }

    return bt_err_to_errno(err);
}

void mp_bluetooth_set_bonding(bool enabled) {
    mp_bt_zephyr_bonding = enabled;
    DEBUG_printf("mp_bluetooth_set_bonding: enabled=%d\n", enabled);
    // Set Zephyr's global bondable flag. This controls whether SMP_FLAG_BOND
    // is set during pairing, which determines the bonded flag in pairing_complete.
    bt_set_bondable(enabled);
}

void mp_bluetooth_set_le_secure(bool enabled) {
    mp_bt_zephyr_le_secure = enabled;
    DEBUG_printf("mp_bluetooth_set_le_secure: enabled=%d (SC %s)\n",
        enabled, enabled ? "required" : "optional");
    // When enabled, mp_bluetooth_gap_pair() will use BT_SECURITY_L4 (SC required)
    // When disabled, mp_bluetooth_gap_pair() will use BT_SECURITY_L3 (allow legacy)
}

void mp_bluetooth_set_mitm_protection(bool enabled) {
    mp_bt_zephyr_mitm_protection = enabled;
    DEBUG_printf("mp_bluetooth_set_mitm_protection: enabled=%d\n", enabled);
    // When enabled, mp_bluetooth_gap_pair() will use BT_SECURITY_L3/L4 (MITM required)
    // When disabled, mp_bluetooth_gap_pair() will use BT_SECURITY_L2 (Just Works)
}

void mp_bluetooth_set_io_capability(uint8_t capability) {
    DEBUG_printf("mp_bluetooth_set_io_capability: capability=%d\n", capability);

    if (capability >= MP_ARRAY_SIZE(mp_bt_zephyr_auth_callbacks)) {
        capability = MP_BLUETOOTH_IO_CAPABILITY_KEYBOARD_DISPLAY;
    }
    mp_bt_zephyr_io_capability = capability;

    // The previous callbacks must be removed first.
    bt_conn_auth_cb_register(NULL);
    bt_conn_auth_cb_register(&mp_bt_zephyr_auth_callbacks[capability]);
}

// ============================================================================
// L2CAP Connection-Oriented Channels (COC) Implementation
// ============================================================================

#if MICROPY_PY_BLUETOOTH_ENABLE_L2CAP_CHANNELS

// Helper to get connection handle from bt_l2cap_chan
static uint16_t l2cap_chan_get_conn_handle(struct bt_l2cap_chan *chan) {
    if (!chan || !chan->conn) {
        return 0xFF;
    }
    // Use mp_bt_zephyr_conn_to_handle to get the MicroPython connection index
    // (info.id returns the local identity address, not the connection handle)
    return mp_bt_zephyr_conn_to_handle(chan->conn);
}

// Helper to get L2CAP channel for a given conn_handle and cid
static mp_bluetooth_zephyr_l2cap_channel_t *l2cap_get_channel_for_conn_cid(
    uint16_t conn_handle, uint16_t cid) {

    mp_bluetooth_zephyr_root_pointers_t *rp = MP_STATE_PORT(bluetooth_zephyr_root_pointers);
    if (!rp || !rp->l2cap_chan) {
        DEBUG_printf("l2cap_get_channel: no channel\n");
        return NULL;
    }

    struct bt_l2cap_le_chan *le_chan = &rp->l2cap_chan->le_chan;

    // Verify conn_handle and cid match
    uint16_t chan_conn = l2cap_chan_get_conn_handle(&le_chan->chan);
    if (chan_conn != conn_handle) {
        DEBUG_printf("l2cap_get_channel: conn mismatch %d != %d\n", chan_conn, conn_handle);
        return NULL;
    }
    if (le_chan->rx.cid != cid) {
        DEBUG_printf("l2cap_get_channel: cid mismatch %d != %d\n", le_chan->rx.cid, cid);
        return NULL;
    }

    return rp->l2cap_chan;
}

// Allocate and initialize a new L2CAP channel structure
static int l2cap_create_channel(uint16_t mtu, mp_bluetooth_zephyr_l2cap_channel_t **out) {
    mp_bluetooth_zephyr_root_pointers_t *rp = MP_STATE_PORT(bluetooth_zephyr_root_pointers);

    if (rp->l2cap_chan != NULL) {
        // Only one L2CAP channel allowed at a time (matches NimBLE)
        DEBUG_printf("l2cap_create_channel: channel already in use\n");
        return MP_EALREADY;
    }

    // This can be called by the host, so it must not raise an exception.
    mp_bluetooth_zephyr_l2cap_channel_t *chan = m_new_obj_maybe(mp_bluetooth_zephyr_l2cap_channel_t);
    if (chan == NULL) {
        return MP_ENOMEM;
    }
    memset(chan, 0, sizeof(*chan));

    // Clamp MTU to what our compile-time buffer pool can handle.
    if (mtu > CONFIG_BT_L2CAP_TX_MTU) {
        mtu = CONFIG_BT_L2CAP_TX_MTU;
    }

    // Initialize channel state
    chan->mtu = mtu;

    // Set up the Zephyr channel with our callbacks (matching Zephyr example pattern)
    chan->le_chan.chan.ops = &l2cap_chan_ops;

    // Set RX MTU - this is what we advertise to the peer
    chan->le_chan.rx.mtu = mtu;

    // Zephyr leaves this at zero for channels that use seg_recv, and then
    // disconnects them on the first PDU.
    chan->le_chan.rx.mps = L2CAP_RX_MPS;

    rp->l2cap_chan = chan;
    *out = chan;
    return 0;
}

// --- L2CAP Callbacks ---

static void l2cap_connected_cb(struct bt_l2cap_chan *chan) {
    DEBUG_printf("l2cap_connected_cb: chan=%p\n", chan);

    if (!mp_bluetooth_is_active()) {
        return;
    }

    struct bt_l2cap_le_chan *le_chan = BT_L2CAP_LE_CHAN(chan);
    uint16_t conn_handle = l2cap_chan_get_conn_handle(chan);

    DEBUG_printf("l2cap_connected_cb: conn=%d rx_cid=%d tx_cid=%d rx_mtu=%d tx_mtu=%d credits=%ld\n",
        conn_handle, le_chan->rx.cid, le_chan->tx.cid,
        le_chan->rx.mtu, le_chan->tx.mtu, atomic_get(&le_chan->tx.credits));

    // Notify MicroPython about the connection
    // our_mtu is rx.mtu, peer_mtu is tx.mtu
    mp_bluetooth_on_l2cap_connect(conn_handle,
        le_chan->rx.cid,
        le_chan->psm,
        le_chan->rx.mtu,                             // our_mtu
        le_chan->tx.mtu);                            // peer_mtu
}

static void l2cap_disconnected_cb(struct bt_l2cap_chan *chan) {
    DEBUG_printf("l2cap_disconnected_cb\n");

    struct bt_l2cap_le_chan *le_chan = BT_L2CAP_LE_CHAN(chan);
    uint16_t conn_handle = l2cap_chan_get_conn_handle(chan);

    // Only notify Python if BLE is still active (not during deinit)
    if (mp_bluetooth_is_active()) {
        // Fire SEND_READY first to unblock any Python sender waiting in
        // wait_for_event(_IRQ_L2CAP_SEND_READY). On slower HCI transports
        // (e.g. CYW43 UART), the remote's disconnect can arrive before the
        // local l2cap_sent_cb fires, leaving Python stuck waiting for
        // SEND_READY that will never come. Firing it here is harmless if
        // nobody is waiting (accumulates in waiting_events and gets ignored).
        mp_bluetooth_on_l2cap_send_ready(conn_handle, le_chan->rx.cid, 0);

        mp_bluetooth_on_l2cap_disconnect(conn_handle,
            le_chan->rx.cid,
            le_chan->psm,
            le_chan->tx.cid == 0 ? MP_ECONNREFUSED : 0); // there is no CID if it never connected
    }

}

// The host has finished with the channel, so the GC can free it.
static void l2cap_released_cb(struct bt_l2cap_chan *chan) {
    (void)chan;
    mp_bluetooth_zephyr_root_pointers_t *rp = MP_STATE_PORT(bluetooth_zephyr_root_pointers);
    if (rp != NULL) {
        rp->l2cap_chan = NULL;
    }
}

// Allow the peer to send as much as fits in the free part of the receive buffer.
// Credits can't be taken back, so the buffer always has room for what arrives.
static int l2cap_give_credits(mp_bluetooth_zephyr_l2cap_channel_t *chan) {
    uint16_t credits = 0;
    // Each update is a packet on air, so collect some credits first.
    uint16_t batch = L2CAP_RX_BUF_SIZE / L2CAP_RX_MPS / 4;
    MICROPY_PY_BLUETOOTH_ENTER
    uint16_t target = (L2CAP_RX_BUF_SIZE - chan->rx_len) / L2CAP_RX_MPS;
    if (target > chan->rx_credits && (target - chan->rx_credits >= batch || chan->rx_credits < batch)) {
        credits = target - chan->rx_credits;
        // Count them first, the peer may use them before this function returns.
        chan->rx_credits = target;
    }
    MICROPY_PY_BLUETOOTH_EXIT
    if (credits == 0) {
        return 0;
    }
    return HOST_CALL(bt_l2cap_chan_give_credits(&chan->le_chan.chan, credits));
}

// Count SDUs that are sent. The sent callback can interrupt this on native Zephyr.
static void l2cap_add_in_flight(mp_bluetooth_zephyr_l2cap_channel_t *chan, int n) {
    MICROPY_PY_BLUETOOTH_ENTER
    chan->tx_in_flight += n;
    MICROPY_PY_BLUETOOTH_EXIT
}

// Called for each received PDU, with its offset in the current SDU.
static void l2cap_seg_recv_cb(struct bt_l2cap_chan *chan, size_t sdu_len,
    off_t seg_offset, struct net_buf_simple *seg) {
    DEBUG_printf("l2cap_seg_recv_cb: sdu_len=%d offset=%d seg_len=%d active=%d\n",
        (int)sdu_len, (int)seg_offset, (int)seg->len, mp_bluetooth_is_active());

    if (!mp_bluetooth_is_active()) {
        return;
    }

    mp_bluetooth_zephyr_l2cap_channel_t *l2cap_chan =
        CONTAINER_OF(BT_L2CAP_LE_CHAN(chan), mp_bluetooth_zephyr_l2cap_channel_t, le_chan);
    if (l2cap_chan->rx_credits == 0 || seg->len > L2CAP_RX_BUF_SIZE - l2cap_chan->rx_len) {
        // Not possible if the peer respects the credits and the MPS.
        bt_l2cap_chan_disconnect(chan);
        return;
    }
    l2cap_chan->rx_credits--;
    memcpy(l2cap_chan->rx_buf + l2cap_chan->rx_len, seg->data, seg->len);
    l2cap_chan->rx_len += seg->len;

    if ((size_t)seg_offset + seg->len >= sdu_len) {
        l2cap_chan->rx_complete_len = l2cap_chan->rx_len;
        #ifdef __ZEPHYR__
        mp_bluetooth_on_l2cap_recv(l2cap_chan_get_conn_handle(chan), l2cap_chan->le_chan.rx.cid);
        #else
        // The Python handler may send or disconnect, so call it from outside of
        // the host's receive path.
        l2cap_chan->rx_notify_pending = true;
        #endif
    }
}

#ifndef __ZEPHYR__
// Called when the work queue has been processed.
void mp_bluetooth_zephyr_l2cap_flush_recv_notify(void) {
    mp_bluetooth_zephyr_root_pointers_t *rp = MP_STATE_PORT(bluetooth_zephyr_root_pointers);
    if (!mp_bluetooth_is_active() || !rp || !rp->l2cap_chan || !rp->l2cap_chan->rx_notify_pending) {
        return;
    }
    mp_bluetooth_zephyr_l2cap_channel_t *chan = rp->l2cap_chan;
    chan->rx_notify_pending = false;
    mp_bluetooth_on_l2cap_recv(l2cap_chan_get_conn_handle(&chan->le_chan.chan), chan->le_chan.rx.cid);
}
#endif

// Sent callback - fires when an SDU has been fully transmitted.
// Decrements the in-flight counter and notifies Python that the channel is
// ready for more data.  The SEND_READY event accumulates harmlessly if Python
// is not currently waiting (it unblocks the next stalled send).
static void l2cap_sent_cb(struct bt_l2cap_chan *chan) {
    if (!mp_bluetooth_is_active()) {
        return;
    }

    struct bt_l2cap_le_chan *le_chan = BT_L2CAP_LE_CHAN(chan);
    mp_bluetooth_zephyr_l2cap_channel_t *l2cap_chan =
        CONTAINER_OF(le_chan, mp_bluetooth_zephyr_l2cap_channel_t, le_chan);
    if (l2cap_chan->tx_in_flight > 0) {
        l2cap_chan->tx_in_flight--;
    }
    DEBUG_printf("l2cap_sent_cb: tx_in_flight=%d credits=%d chunks_per=%d\n",
        l2cap_chan->tx_in_flight, (int)atomic_get(&le_chan->tx.credits),
        l2cap_chan->tx_chunks_per_send);

    // For single-SDU sends (raw API, tx_chunks_per_send <= 1), fire
    // SEND_READY on every completion so Python can pace individual SDUs.
    // For bulk/stream sends (tx_chunks_per_send > 1), gate on threshold
    // to prevent premature wakeups from exhausting the buffer pool.
    uint8_t cps = l2cap_chan->tx_chunks_per_send;
    bool fire_ready;
    if (cps <= 1) {
        fire_ready = true;
    } else {
        uint16_t threshold = 2 * cps;
        if (threshold > L2CAP_SDU_BUF_COUNT) {
            threshold = L2CAP_SDU_BUF_COUNT;
        }
        fire_ready = (l2cap_chan->tx_in_flight < threshold);
    }
    if (fire_ready) {
        uint16_t conn_handle = l2cap_chan_get_conn_handle(chan);
        mp_bluetooth_on_l2cap_send_ready(conn_handle, le_chan->rx.cid, 0);
    }
}

static int l2cap_server_accept_cb(struct bt_conn *conn, struct bt_l2cap_server *server,
    struct bt_l2cap_chan **chan) {
    DEBUG_printf("l2cap_server_accept_cb\n");

    if (!mp_bluetooth_is_active()) {
        return -ESHUTDOWN;
    }

    // Use static server structure (persists across soft resets)
    if (!mp_bluetooth_zephyr_l2cap_server_registered) {
        DEBUG_printf("l2cap_server_accept_cb: server not registered\n");
        return -EINVAL;
    }

    // Check that Python has called l2cap_listen() this session.
    // If not, reject the connection - the Zephyr server persists but Python
    // hasn't set up handlers yet.
    mp_bluetooth_zephyr_root_pointers_t *rp = MP_STATE_PORT(bluetooth_zephyr_root_pointers);
    if (!rp || !rp->l2cap_listening) {
        DEBUG_printf("l2cap_server_accept_cb: not listening this session\n");
        return -EINVAL;  // Use EINVAL instead of ENOENT for consistency
    }

    // On native Zephyr, this callback runs on the BT RX thread which doesn't
    // hold the MicroPython GIL. We need the GIL because l2cap_create_channel()
    // allocates from the GC heap (m_new) and mp_bluetooth_on_l2cap_accept()
    // invokes the Python IRQ handler. Zephyr mutexes are recursive, so this
    // is safe even though invoke_irq_handler also acquires the GIL.
    #if MICROPY_PY_BLUETOOTH_USE_SYNC_EVENTS_WITH_INTERLOCK
    mp_state_thread_t *ts_orig = mp_thread_get_state();
    mp_state_thread_t ts;
    if (ts_orig == NULL) {
        mp_thread_init_state(&ts, MICROPY_PY_BLUETOOTH_SYNC_EVENT_STACK_SIZE, NULL, NULL);
        MP_THREAD_GIL_ENTER();
    }
    #endif

    int result = -EINVAL;

    // Get connection handle (MicroPython connection index, not HCI handle)
    uint16_t conn_handle = mp_bt_zephyr_conn_to_handle(conn);
    if (conn_handle == 0xFF) {
        goto done;
    }

    // Create a channel for this incoming connection
    mp_bluetooth_zephyr_l2cap_channel_t *l2cap_chan;
    int ret = l2cap_create_channel(mp_bluetooth_zephyr_l2cap_static_server.mtu, &l2cap_chan);
    if (ret != 0) {
        result = -ENOMEM;
        goto done;
    }

    // Set the PSM on the channel
    l2cap_chan->le_chan.psm = mp_bluetooth_zephyr_l2cap_static_server.server.psm;

    // Let MicroPython decide whether to accept
    // Note: Zephyr doesn't give us peer MTU at accept time, so we use our MTU for both
    // Note: CID may not be assigned yet - we'll get the real CID in connected callback
    DEBUG_printf("l2cap_server_accept_cb: cid=%d (may be 0 at accept time)\n",
        l2cap_chan->le_chan.rx.cid);
    ret = mp_bluetooth_on_l2cap_accept(conn_handle,
        l2cap_chan->le_chan.rx.cid,
        mp_bluetooth_zephyr_l2cap_static_server.server.psm,
        l2cap_chan->mtu,                                  // our_mtu
        0);                                               // peer_mtu (not known yet)
    if (ret != 0) {
        // Application rejected the connection. The peer gets the same error as from NimBLE.
        rp->l2cap_chan = NULL;
        result = -ENOMEM;
        goto done;
    }

    // Credits given here are included in the connection response.
    result = l2cap_give_credits(l2cap_chan);
    if (result < 0) {
        DEBUG_printf("l2cap_accept: give_credits failed %d\n", result);
        rp->l2cap_chan = NULL;
        goto done;
    }

    // Return our channel to Zephyr
    *chan = &l2cap_chan->le_chan.chan;
    result = 0;

done:
    #if MICROPY_PY_BLUETOOTH_USE_SYNC_EVENTS_WITH_INTERLOCK
    if (ts_orig == NULL) {
        MP_THREAD_GIL_EXIT();
        mp_thread_set_state(ts_orig);
    }
    #endif
    return result;
}

// --- L2CAP API Functions ---

int mp_bluetooth_l2cap_listen(uint16_t psm, uint16_t mtu) {
    DEBUG_printf("mp_bluetooth_l2cap_listen: psm=%d mtu=%d\n", psm, mtu);

    if (!mp_bluetooth_is_active()) {
        return ERRNO_BLUETOOTH_NOT_ACTIVE;
    }

    mp_bluetooth_zephyr_root_pointers_t *rp = MP_STATE_PORT(bluetooth_zephyr_root_pointers);

    // Check if already listening (this session)
    if (rp->l2cap_listening) {
        return MP_EALREADY;
    }

    // Check if server was already registered (persists across soft reset)
    // Zephyr has no bt_l2cap_server_unregister() for LE L2CAP, so once registered
    // the PSM stays registered until hard reset.
    if (mp_bluetooth_zephyr_l2cap_server_registered) {
        if (mp_bluetooth_zephyr_l2cap_static_server.server.psm == psm) {
            // Same PSM - just update MTU and mark as listening
            DEBUG_printf("mp_bluetooth_l2cap_listen: reusing existing server for PSM %d\n", psm);
            mp_bluetooth_zephyr_l2cap_static_server.mtu = MIN(mtu, CONFIG_BT_L2CAP_TX_MTU);
            rp->l2cap_listening = true;
            return 0;
        } else {
            // Different PSM requested but another is already registered
            DEBUG_printf("mp_bluetooth_l2cap_listen: server already registered for PSM %d\n",
                mp_bluetooth_zephyr_l2cap_static_server.server.psm);
            return MP_EADDRINUSE;
        }
    }

    // Set up static server structure
    mp_bluetooth_zephyr_l2cap_static_server.server.psm = psm;
    mp_bluetooth_zephyr_l2cap_static_server.server.accept = l2cap_server_accept_cb;
    mp_bluetooth_zephyr_l2cap_static_server.server.sec_level = BT_SECURITY_L1;  // No encryption required
    mp_bluetooth_zephyr_l2cap_static_server.mtu = MIN(mtu, CONFIG_BT_L2CAP_TX_MTU);

    // Register the server
    int ret = bt_l2cap_server_register(&mp_bluetooth_zephyr_l2cap_static_server.server);
    if (ret != 0) {
        DEBUG_printf("mp_bluetooth_l2cap_listen: bt_l2cap_server_register failed %d\n", ret);
        return bt_err_to_errno(ret);
    }

    mp_bluetooth_zephyr_l2cap_server_registered = true;
    rp->l2cap_listening = true;
    DEBUG_printf("mp_bluetooth_l2cap_listen: listening on PSM %d\n", psm);
    return 0;
}

int mp_bluetooth_l2cap_connect(uint16_t conn_handle, uint16_t psm, uint16_t mtu) {
    DEBUG_printf("mp_bluetooth_l2cap_connect: conn_handle=%d psm=%d mtu=%d\n",
        conn_handle, psm, mtu);

    if (!mp_bluetooth_is_active()) {
        return ERRNO_BLUETOOTH_NOT_ACTIVE;
    }

    struct bt_conn *conn = mp_bt_zephyr_get_conn(conn_handle);
    if (conn == NULL) {
        return MP_ENOTCONN;
    }

    // Create channel structure
    mp_bluetooth_zephyr_l2cap_channel_t *chan;
    int ret = l2cap_create_channel(mtu, &chan);
    if (ret != 0) {
        return ret;
    }

    // Credits given here are included in the connection request.
    ret = l2cap_give_credits(chan);
    if (ret < 0) {
        DEBUG_printf("l2cap_connect: give_credits failed %d\n", ret);
        MP_STATE_PORT(bluetooth_zephyr_root_pointers)->l2cap_chan = NULL;
        return bt_err_to_errno(ret);
    }

    // Initiate connection
    ret = HOST_CALL(bt_l2cap_chan_connect(conn, &chan->le_chan.chan, psm));
    if (ret != 0) {
        DEBUG_printf("mp_bluetooth_l2cap_connect: bt_l2cap_chan_connect failed %d\n", ret);
        MP_STATE_PORT(bluetooth_zephyr_root_pointers)->l2cap_chan = NULL;
        return bt_err_to_errno(ret);
    }

    // Process work queue to send the connection request
    mp_zephyr_run_work();

    return 0;
}

int mp_bluetooth_l2cap_disconnect(uint16_t conn_handle, uint16_t cid) {
    DEBUG_printf("mp_bluetooth_l2cap_disconnect: conn_handle=%d cid=%d\n", conn_handle, cid);

    if (!mp_bluetooth_is_active()) {
        return ERRNO_BLUETOOTH_NOT_ACTIVE;
    }

    mp_bluetooth_zephyr_l2cap_channel_t *chan = l2cap_get_channel_for_conn_cid(conn_handle, cid);
    if (!chan) {
        return MP_EINVAL;
    }

    int ret = HOST_CALL(bt_l2cap_chan_disconnect(&chan->le_chan.chan));
    if (ret != 0) {
        DEBUG_printf("mp_bluetooth_l2cap_disconnect: bt_l2cap_chan_disconnect failed %d\n", ret);
        return bt_err_to_errno(ret);
    }

    // Process work queue
    mp_zephyr_run_work();

    return 0;
}

int mp_bluetooth_l2cap_send(uint16_t conn_handle, uint16_t cid,
    const uint8_t *buf, size_t len, bool *stalled) {
    DEBUG_printf("mp_bluetooth_l2cap_send: conn=%d cid=%d len=%d\n", conn_handle, cid, (int)len);
    #if ZEPHYR_BLE_DEBUG
    {
        mp_bluetooth_zephyr_l2cap_channel_t *dbg_chan = l2cap_get_channel_for_conn_cid(conn_handle, cid);
        if (dbg_chan) {
            DEBUG_printf("  pre-send: tx_in_flight=%d tx.credits=%d\n",
                dbg_chan->tx_in_flight, (int)atomic_get(&dbg_chan->le_chan.tx.credits));
        }
    }
    #endif

    if (!mp_bluetooth_is_active()) {
        return ERRNO_BLUETOOTH_NOT_ACTIVE;
    }

    mp_bluetooth_zephyr_l2cap_channel_t *chan = l2cap_get_channel_for_conn_cid(conn_handle, cid);
    if (!chan) {
        return MP_EINVAL;
    }

    struct bt_l2cap_le_chan *le_chan = &chan->le_chan;

    // Single-SDU send: cap at peer MTU to preserve L2CAP CoC message
    // boundaries.  Each l2cap_send call = one SDU on the wire.
    if (len > le_chan->tx.mtu || len > CONFIG_BT_L2CAP_TX_MTU) {
        return MP_EINVAL;
    }

    // Allocate buffer from pool.  K_NO_WAIT because we hold the GIL and
    // l2cap_sent_cb (which frees buffers) needs the GIL on native Zephyr.
    struct net_buf *sdu_buf = net_buf_alloc(&l2cap_sdu_pool, K_NO_WAIT);
    if (!sdu_buf) {
        // Pool exhausted, cannot accept data.  Return error so Python knows
        // the payload was NOT consumed (unlike *stalled which means "accepted
        // but wait before sending more").
        DEBUG_printf("mp_bluetooth_l2cap_send: pool exhausted\n");
        return MP_ENOMEM;
    }

    net_buf_reserve(sdu_buf, BT_L2CAP_SDU_CHAN_SEND_RESERVE);
    net_buf_add_mem(sdu_buf, buf, len);

    // Send, Zephyr handles credit-based flow control internally.
    // The SDU is queued and transmitted as credits become available.
    // l2cap_sent_cb fires when the SDU is fully consumed.
    // Count it first, the callback may run before this function returns.
    l2cap_add_in_flight(chan, 1);
    chan->tx_chunks_per_send = 1;
    int ret = bt_l2cap_chan_send(&le_chan->chan, sdu_buf);
    if (ret < 0) {
        l2cap_add_in_flight(chan, -1);
        DEBUG_printf("mp_bluetooth_l2cap_send: error %d\n", ret);
        net_buf_unref(sdu_buf);
        return bt_err_to_errno(ret);
    }

    // Send it now, and schedule a poll for the completion events.
    mp_zephyr_run_work();
    mp_zephyr_poll_now();

    *stalled = (chan->tx_in_flight >= L2CAP_SDU_BUF_COUNT - 1);
    DEBUG_printf("mp_bluetooth_l2cap_send: tx_in_flight=%d stalled=%d credits=%d\n",
        chan->tx_in_flight, *stalled, (int)atomic_get(&le_chan->tx.credits));

    return 0;
}

// How many chunks per batch for bulk send.  Limited by pool size.
#define L2CAP_BATCH_SIZE (L2CAP_SDU_BUF_COUNT / 3)

mp_int_t mp_bluetooth_l2cap_send_bulk(uint16_t conn_handle, uint16_t cid,
    const uint8_t *buf, size_t len) {
    DEBUG_printf("mp_bluetooth_l2cap_send_bulk: conn=%d cid=%d len=%d\n", conn_handle, cid, (int)len);

    if (!mp_bluetooth_is_active()) {
        return -ERRNO_BLUETOOTH_NOT_ACTIVE;
    }

    mp_bluetooth_zephyr_l2cap_channel_t *chan = l2cap_get_channel_for_conn_cid(conn_handle, cid);
    if (!chan) {
        return -MP_EINVAL;
    }

    struct bt_l2cap_le_chan *le_chan = &chan->le_chan;

    // Max SDU size that fits in a single ACL fragment (no view stall).
    // K-frame header: L2CAP_HDR(4) + SDU_LEN(2) = 6 bytes overhead.
    // Also capped by peer MPS: data + SDU_LEN(2) <= tx.mps.
    uint16_t acl_mtu = bt_dev.le.acl_mtu;
    uint16_t max_chunk = acl_mtu > 6 ? acl_mtu - 6 : 1;
    if (le_chan->tx.mps > 2 && (le_chan->tx.mps - 2) < max_chunk) {
        max_chunk = le_chan->tx.mps - 2;
    }

    // Each chunk is an independent L2CAP SDU from Zephyr's perspective.
    if (max_chunk > le_chan->tx.mtu) {
        max_chunk = le_chan->tx.mtu;
    }
    if (max_chunk > CONFIG_BT_L2CAP_TX_MTU) {
        max_chunk = CONFIG_BT_L2CAP_TX_MTU;
    }

    DEBUG_printf("mp_bluetooth_l2cap_send_bulk: acl_mtu=%d mps=%d max_chunk=%d len=%d\n",
        acl_mtu, le_chan->tx.mps, max_chunk, (int)len);

    // Record batch size so sent_cb knows when to fire SEND_READY.
    // Must be set before the send loop starts, sent_cb can fire from
    // a host thread within the loop on native Zephyr.
    uint16_t total_chunks = (len + max_chunk - 1) / max_chunk;
    uint16_t cps = total_chunks < L2CAP_BATCH_SIZE ? total_chunks : L2CAP_BATCH_SIZE;
    if (cps == 0) {
        cps = 1;
    }
    chan->tx_chunks_per_send = cps;

    // Streaming send loop: sends data in batches of up to L2CAP_BATCH_SIZE
    // chunks.  Between batches, drains the TX pipeline via hci_poll so
    // sent_cb frees buffers for the next batch.
    size_t offset = 0;
    while (offset < len) {
        size_t remaining = len - offset;
        uint16_t batch_chunks = (remaining + max_chunk - 1) / max_chunk;
        if (batch_chunks > L2CAP_BATCH_SIZE) {
            batch_chunks = L2CAP_BATCH_SIZE;
        }

        // Drain in-flight chunks until enough pool space is available.
        mp_uint_t drain_start = mp_hal_ticks_ms();
        for (;;) {
            // The channel can be gone after any wait or processing of work.
            if (l2cap_get_channel_for_conn_cid(conn_handle, cid) != chan) {
                return (offset > 0) ? (mp_int_t)offset : -MP_ENOTCONN;
            }
            if (chan->tx_in_flight + batch_chunks <= L2CAP_SDU_BUF_COUNT) {
                break;
            }
            mp_event_wait_ms(1);
            if (mp_hal_ticks_ms() - drain_start > 30000) {
                DEBUG_printf("mp_bluetooth_l2cap_send_bulk: drain timeout tx_in_flight=%d\n",
                    chan->tx_in_flight);
                return (offset > 0) ? (mp_int_t)offset : -MP_ETIMEDOUT;
            }
        }

        // Pre-allocate all buffers for this batch.
        struct net_buf *chunk_bufs[L2CAP_BATCH_SIZE];
        for (uint16_t i = 0; i < batch_chunks; i++) {
            chunk_bufs[i] = net_buf_alloc(&l2cap_sdu_pool, K_NO_WAIT);
            if (!chunk_bufs[i]) {
                for (uint16_t j = 0; j < i; j++) {
                    net_buf_unref(chunk_bufs[j]);
                }
                DEBUG_printf("mp_bluetooth_l2cap_send_bulk: pool exhausted at chunk %d/%d\n",
                    i, batch_chunks);
                return (offset > 0) ? (mp_int_t)offset : -MP_ENOMEM;
            }
        }

        // Fill and send each chunk.
        for (uint16_t i = 0; i < batch_chunks; i++) {
            size_t chunk_len = len - offset;
            if (chunk_len > max_chunk) {
                chunk_len = max_chunk;
            }

            net_buf_reserve(chunk_bufs[i], BT_L2CAP_SDU_CHAN_SEND_RESERVE);
            net_buf_add_mem(chunk_bufs[i], buf + offset, chunk_len);

            l2cap_add_in_flight(chan, 1);
            int ret = bt_l2cap_chan_send(&le_chan->chan, chunk_bufs[i]);
            if (ret < 0) {
                l2cap_add_in_flight(chan, -1);
                DEBUG_printf("mp_bluetooth_l2cap_send_bulk: send error %d at offset %d\n",
                    ret, (int)offset);
                for (uint16_t j = i; j < batch_chunks; j++) {
                    net_buf_unref(chunk_bufs[j]);
                }
                return (offset > 0) ? (mp_int_t)offset : -bt_err_to_errno(ret);
            }

            offset += chunk_len;
        }

        // Kick the TX pipeline after each batch.
        mp_zephyr_run_work();
        mp_zephyr_poll_now();
    }

    DEBUG_printf("mp_bluetooth_l2cap_send_bulk: done offset=%d tx_in_flight=%d\n",
        (int)offset, chan->tx_in_flight);

    return (mp_int_t)offset;
}

int mp_bluetooth_l2cap_recvinto(uint16_t conn_handle, uint16_t cid,
    uint8_t *buf, size_t *len) {
    DEBUG_printf("mp_bluetooth_l2cap_recvinto: conn_handle=%d cid=%d buf=%p len=%zu\n",
        conn_handle, cid, buf, buf ? *len : 0);

    if (!mp_bluetooth_is_active()) {
        return ERRNO_BLUETOOTH_NOT_ACTIVE;
    }

    mp_bluetooth_zephyr_l2cap_channel_t *chan = l2cap_get_channel_for_conn_cid(conn_handle, cid);
    if (!chan) {
        return MP_EINVAL;
    }

    MICROPY_PY_BLUETOOTH_ENTER

    // Leave the data of an incomplete SDU.
    size_t avail = chan->rx_complete_len;

    if (avail > 0) {
        if (buf == NULL) {
            // Just return the amount of data available
            *len = avail;
        } else {
            size_t to_copy = MIN(*len, avail);
            memcpy(buf, chan->rx_buf, to_copy);
            *len = to_copy;
            chan->rx_len -= to_copy;
            chan->rx_complete_len -= to_copy;
            memmove(chan->rx_buf, chan->rx_buf + to_copy, chan->rx_len);
        }
    } else {
        // No complete SDU data pending
        *len = 0;
    }

    MICROPY_PY_BLUETOOTH_EXIT

    if (buf != NULL && *len > 0) {
        l2cap_give_credits(chan);
        // Send the credits without waiting for the next poll.
        mp_zephyr_poll_now();
    }

    return 0;
}

int mp_bluetooth_l2cap_send_ready(uint16_t conn_handle, uint16_t cid, bool *ready) {
    if (!mp_bluetooth_is_active()) {
        return ERRNO_BLUETOOTH_NOT_ACTIVE;
    }

    mp_bluetooth_zephyr_l2cap_channel_t *chan = l2cap_get_channel_for_conn_cid(conn_handle, cid);
    if (!chan) {
        return MP_EINVAL;
    }

    // Matches stall condition in l2cap_send: ready if we can queue
    // at least one more SDU without exhausting the buffer pool.
    *ready = (chan->tx_in_flight < L2CAP_SDU_BUF_COUNT - 1);
    return 0;
}

int mp_bluetooth_l2cap_get_peer_mtu(uint16_t conn_handle, uint16_t cid, uint16_t *peer_mtu) {
    if (!mp_bluetooth_is_active()) {
        return ERRNO_BLUETOOTH_NOT_ACTIVE;
    }

    mp_bluetooth_zephyr_l2cap_channel_t *chan = l2cap_get_channel_for_conn_cid(conn_handle, cid);
    if (!chan) {
        return MP_EINVAL;
    }

    *peer_mtu = chan->le_chan.tx.mtu;
    return 0;
}

#endif // MICROPY_PY_BLUETOOTH_ENABLE_L2CAP_CHANNELS

MP_REGISTER_ROOT_POINTER(struct _mp_bluetooth_zephyr_root_pointers_t *bluetooth_zephyr_root_pointers);

#endif // MICROPY_PY_BLUETOOTH
