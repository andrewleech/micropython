# Makefile directives for Zephyr BLE component

ifeq ($(MICROPY_BLUETOOTH_ZEPHYR),1)

CFLAGS_EXTMOD += -DMICROPY_BLUETOOTH_ZEPHYR=1

ZEPHYR_LIB_DIR = lib/zephyr
ZEPHYR_BLE_EXTMOD_DIR = extmod/zephyr_ble

GIT_SUBMODULES += lib/zephyr lib/mynewt-nimble

# Set ZEPHYR_BLE_DEBUG=1 for debug output of the binding.
ZEPHYR_BLE_DEBUG ?= 0
CFLAGS_EXTMOD += -DZEPHYR_BLE_DEBUG=$(ZEPHYR_BLE_DEBUG)

CFLAGS_EXTMOD += -DMICROPY_PY_BLUETOOTH_USE_SYNC_EVENTS=1
CFLAGS_EXTMOD += -DMICROPY_PY_BLUETOOTH_ENABLE_PAIRING_BONDING=1
CFLAGS_EXTMOD += -DMICROPY_PY_BLUETOOTH_ENABLE_L2CAP_CHANNELS=1

# Sources.
zephyr_ble_sources = $(shell grep '\.c$$' $(TOP)/$(ZEPHYR_BLE_EXTMOD_DIR)/$(1))
ZEPHYR_BLE_SRC := $(call zephyr_ble_sources,sources.txt)
ifeq ($(MICROPY_BLUETOOTH_ZEPHYR_CONTROLLER),1)
ZEPHYR_BLE_SRC += $(call zephyr_ble_sources,sources_controller.txt)
else
ZEPHYR_BLE_SRC += $(ZEPHYR_LIB_DIR)/subsys/bluetooth/host/crypto_psa.c
endif
# Set this to 0 if the port has its own mp_zephyr_port_poll_in_ms().
ZEPHYR_BLE_SOFT_TIMER ?= 1
ifeq ($(ZEPHYR_BLE_SOFT_TIMER),1)
ZEPHYR_BLE_SRC += $(ZEPHYR_BLE_EXTMOD_DIR)/soft_timer.c
endif

# Zephyr's own files don't have qstrs.
ZEPHYR_BLE_SRC_QSTR = $(addprefix $(ZEPHYR_BLE_EXTMOD_DIR)/,modbluetooth_zephyr.c poll.c)
SRC_EXTMOD_C += $(ZEPHYR_BLE_SRC_QSTR)
SRC_THIRDPARTY_C += $(filter-out $(ZEPHYR_BLE_SRC_QSTR),$(ZEPHYR_BLE_SRC))

# Include paths. Some of Zephyr's headers are replaced by ones in the first directory.
INC += -I$(TOP)/$(ZEPHYR_BLE_EXTMOD_DIR)/include
INC += -I$(BUILD)/zephyr_ble
INC += -I$(TOP)/$(ZEPHYR_BLE_EXTMOD_DIR)
INC += -I$(TOP)/$(ZEPHYR_LIB_DIR)/include
INC += -I$(TOP)/$(ZEPHYR_LIB_DIR)/kernel/include
INC += -I$(TOP)/$(ZEPHYR_LIB_DIR)/subsys/bluetooth
INC += -I$(TOP)/lib/mynewt-nimble/ext/tinycrypt/include

ifeq ($(MICROPY_BLUETOOTH_ZEPHYR_CONTROLLER),1)
CFLAGS_EXTMOD += -DMICROPY_BLUETOOTH_ZEPHYR_CONTROLLER=1
ZEPHYR_CTLR_DIR = $(ZEPHYR_LIB_DIR)/subsys/bluetooth/controller
INC += -I$(TOP)/$(ZEPHYR_CTLR_DIR)
INC += -I$(TOP)/$(ZEPHYR_CTLR_DIR)/include
INC += -I$(TOP)/$(ZEPHYR_CTLR_DIR)/ll_sw
INC += -I$(TOP)/$(ZEPHYR_CTLR_DIR)/ll_sw/nordic
INC += -I$(TOP)/$(ZEPHYR_CTLR_DIR)/ll_sw/nordic/hal/nrf5
INC += -I$(TOP)/$(ZEPHYR_CTLR_DIR)/ll_sw/nordic/hci
INC += -I$(TOP)/$(ZEPHYR_CTLR_DIR)/ll_sw/nordic/lll
INC += -I$(TOP)/$(ZEPHYR_LIB_DIR)/drivers/flash
INC += -I$(TOP)/$(ZEPHYR_LIB_DIR)/soc/nordic/common
endif

# For iterable_sections.ld, which the linker script of the port includes in its .data.
LDFLAGS += -L $(TOP)/$(ZEPHYR_BLE_EXTMOD_DIR)

# Zephyr expects its options before all headers.
ZEPHYR_BLE_CFLAGS_CONF = -include zephyr/autoconf.h
$(BUILD)/$(ZEPHYR_LIB_DIR)/%.o: CFLAGS += $(ZEPHYR_BLE_CFLAGS_CONF)
$(BUILD)/$(ZEPHYR_BLE_EXTMOD_DIR)/%.o: CFLAGS += $(ZEPHYR_BLE_CFLAGS_CONF)

# Zephyr is compiled without these warnings.
ZEPHYR_BLE_CFLAGS = -Wno-sign-compare -Wno-type-limits -Wno-unused-but-set-variable
$(BUILD)/$(ZEPHYR_LIB_DIR)/%.o: CFLAGS += $(ZEPHYR_BLE_CFLAGS)
$(addprefix $(BUILD)/$(ZEPHYR_BLE_EXTMOD_DIR)/,att_wrapper.o buf_wrapper.o gatt_wrapper.o bond_keys.o kernel/work.o): \
	CFLAGS += $(ZEPHYR_BLE_CFLAGS)
# More for the controller. In Zephyr the header comes from its configuration of nrfx.
ZEPHYR_CTLR_CFLAGS = -include zephyr/sys/util.h -Wno-pointer-sign -Wno-unused-variable
$(BUILD)/$(ZEPHYR_LIB_DIR)/subsys/bluetooth/controller/%.o: CFLAGS += $(ZEPHYR_CTLR_CFLAGS)
$(BUILD)/$(ZEPHYR_BLE_EXTMOD_DIR)/controller/%.o: CFLAGS += $(ZEPHYR_BLE_CFLAGS) $(ZEPHYR_CTLR_CFLAGS)

$(BUILD)/lib/mynewt-nimble/ext/tinycrypt/src/cmac_mode.o: CFLAGS += -Wno-old-style-declaration

# lib/mbedtls has a <psa/crypto.h> too, so only these files get the path of this one.
ZEPHYR_BLE_PSA_DIR = $(TOP)/$(ZEPHYR_BLE_EXTMOD_DIR)/crypto
$(addprefix $(BUILD)/$(ZEPHYR_LIB_DIR)/subsys/bluetooth/,host/crypto_psa.o host/ecc.o crypto/bt_crypto.o crypto/bt_crypto_psa.o): \
	CFLAGS += -I$(ZEPHYR_BLE_PSA_DIR) -include $(ZEPHYR_BLE_PSA_DIR)/psa/crypto.h

# Generate Zephyr's options from .conf files. A board or variant adds its own files
# to ZEPHYR_BLE_CONF, they override the options in the files here.
# This always runs, but doesn't change the header if the contents are the same.
ZEPHYR_BLE_KCONFIG_DIR = $(TOP)/$(ZEPHYR_BLE_EXTMOD_DIR)/kconfig
ZEPHYR_BLE_AUTOCONF = $(BUILD)/zephyr_ble/autoconf.h
ZEPHYR_BLE_CONF_ALL = $(addprefix $(ZEPHYR_BLE_KCONFIG_DIR)/,\
	common.conf \
	$(if $(filter 1,$(MICROPY_BLUETOOTH_ZEPHYR_CONTROLLER)),controller_nrf52.conf) \
	$(if $(filter-out 0,$(DEBUG)),debug.conf) \
	) $(ZEPHYR_BLE_CONF)

$(ZEPHYR_BLE_AUTOCONF): FORCE
	$(Q)$(PYTHON) $(ZEPHYR_BLE_KCONFIG_DIR)/gen_autoconf.py $@ $(TOP)/$(ZEPHYR_LIB_DIR) $(ZEPHYR_BLE_CONF_ALL)

# Generate the other headers that a Zephyr build generates.
ZEPHYR_BLE_DEVICETREE = $(ZEPHYR_BLE_KCONFIG_DIR)/devicetree$(if $(filter 1,$(MICROPY_BLUETOOTH_ZEPHYR_CONTROLLER)),_nrf52).h
ZEPHYR_BLE_HEADERS = $(BUILD)/zephyr_ble/headers.stamp
$(ZEPHYR_BLE_HEADERS): $(ZEPHYR_BLE_KCONFIG_DIR)/gen_headers.py $(ZEPHYR_BLE_DEVICETREE) \
		$(TOP)/$(ZEPHYR_LIB_DIR)/VERSION \
		$(shell grep -rl --include='*.h' __syscall $(TOP)/$(ZEPHYR_LIB_DIR)/include 2>/dev/null)
	$(Q)$(PYTHON) $< $(TOP)/$(ZEPHYR_LIB_DIR) $(BUILD)/zephyr_ble $(ZEPHYR_BLE_DEVICETREE)
	$(Q)$(TOUCH) $@

# All objects need the qstr header, so this makes these headers before any of them.
QSTR_GLOBAL_DEPENDENCIES += $(ZEPHYR_BLE_AUTOCONF) $(ZEPHYR_BLE_HEADERS)

endif
