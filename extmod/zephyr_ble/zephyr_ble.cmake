# Create a target for the Zephyr BLE stack. Keep this the same as zephyr_ble.mk, except for the
# on-core controller, which is only for ports that use make.

set(ZEPHYR_LIB_DIR "${MICROPY_DIR}/lib/zephyr")
set(ZEPHYR_BLE_EXTMOD_DIR "${MICROPY_DIR}/extmod/zephyr_ble")

add_library(micropy_extmod_zephyr_ble INTERFACE)

# Generate Zephyr's options from .conf files. A board or variant adds its own files
# to ZEPHYR_BLE_CONF, they override the options in the files here. Also generate the
# other headers of a Zephyr build. This is done when CMake runs, so the headers exist
# before anything is compiled or preprocessed.
# They are not in genhdr, because "clean" removes that directory.
if(NOT UPDATE_SUBMODULES)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    set(ZEPHYR_BLE_KCONFIG_DIR ${ZEPHYR_BLE_EXTMOD_DIR}/kconfig)
    set(ZEPHYR_BLE_CONF_ALL ${ZEPHYR_BLE_KCONFIG_DIR}/common.conf)
    if(CMAKE_BUILD_TYPE STREQUAL "Debug")
        list(APPEND ZEPHYR_BLE_CONF_ALL ${ZEPHYR_BLE_KCONFIG_DIR}/debug.conf)
    endif()
    list(APPEND ZEPHYR_BLE_CONF_ALL ${ZEPHYR_BLE_CONF})
    execute_process(
        COMMAND ${Python3_EXECUTABLE} ${ZEPHYR_BLE_KCONFIG_DIR}/gen_autoconf.py --deps
            ${CMAKE_BINARY_DIR}/zephyr_ble/autoconf.h ${ZEPHYR_LIB_DIR} ${ZEPHYR_BLE_CONF_ALL}
        RESULT_VARIABLE ZEPHYR_BLE_KCONFIG_RESULT
        OUTPUT_VARIABLE ZEPHYR_BLE_KCONFIG_DEPS
        OUTPUT_STRIP_TRAILING_WHITESPACE
    )
    if(NOT ZEPHYR_BLE_KCONFIG_RESULT EQUAL 0)
        message(FATAL_ERROR "Zephyr BLE options are not valid, see the errors above.")
    endif()
    execute_process(
        COMMAND ${Python3_EXECUTABLE} ${ZEPHYR_BLE_KCONFIG_DIR}/gen_headers.py --deps
            ${ZEPHYR_LIB_DIR} ${CMAKE_BINARY_DIR}/zephyr_ble ${ZEPHYR_BLE_KCONFIG_DIR}/devicetree.h
        RESULT_VARIABLE ZEPHYR_BLE_HEADERS_RESULT
        OUTPUT_VARIABLE ZEPHYR_BLE_HEADERS_DEPS
        OUTPUT_STRIP_TRAILING_WHITESPACE
    )
    if(NOT ZEPHYR_BLE_HEADERS_RESULT EQUAL 0)
        message(FATAL_ERROR "Can't generate Zephyr's headers, see the errors above.")
    endif()
    # Run CMake again when one of the files that were read changes.
    string(REPLACE "\n" ";" ZEPHYR_BLE_DEPS "${ZEPHYR_BLE_KCONFIG_DEPS}\n${ZEPHYR_BLE_HEADERS_DEPS}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        ${ZEPHYR_BLE_DEPS} ${ZEPHYR_BLE_EXTMOD_DIR}/sources.txt)
endif()

# Sources.
file(STRINGS ${ZEPHYR_BLE_EXTMOD_DIR}/sources.txt ZEPHYR_BLE_SOURCES REGEX "\\.c$")
list(APPEND ZEPHYR_BLE_SOURCES
    lib/zephyr/subsys/bluetooth/host/crypto_psa.c
    extmod/zephyr_ble/soft_timer.c
)
list(TRANSFORM ZEPHYR_BLE_SOURCES PREPEND ${MICROPY_DIR}/)
target_sources(micropy_extmod_zephyr_ble INTERFACE ${ZEPHYR_BLE_SOURCES})

# Zephyr's own files don't have qstrs.
set(ZEPHYR_BLE_SOURCES_QSTR
    ${ZEPHYR_BLE_EXTMOD_DIR}/modbluetooth_zephyr.c
    ${ZEPHYR_BLE_EXTMOD_DIR}/poll.c
)

# Some of Zephyr's headers are replaced by ones in the include directory.
target_include_directories(micropy_extmod_zephyr_ble INTERFACE
    ${CMAKE_BINARY_DIR}/
    ${MICROPY_DIR}/
    ${MICROPY_PORT_DIR}/
    ${ZEPHYR_BLE_EXTMOD_DIR}/include
    ${CMAKE_BINARY_DIR}/zephyr_ble
    ${ZEPHYR_BLE_EXTMOD_DIR}/
    ${ZEPHYR_LIB_DIR}/include
    ${ZEPHYR_LIB_DIR}/kernel/include
    ${ZEPHYR_LIB_DIR}/subsys/bluetooth
    ${MICROPY_DIR}/lib/mynewt-nimble/ext/tinycrypt/include
)

# For iterable_sections.ld, which the linker script of the port includes in its .data.
target_link_directories(micropy_extmod_zephyr_ble INTERFACE ${ZEPHYR_BLE_EXTMOD_DIR})

# Set ZEPHYR_BLE_DEBUG=1 for debug output of the binding.
if(NOT DEFINED ZEPHYR_BLE_DEBUG)
    set(ZEPHYR_BLE_DEBUG 0)
endif()

target_compile_definitions(micropy_extmod_zephyr_ble INTERFACE
    MICROPY_BLUETOOTH_ZEPHYR=1
    MICROPY_PY_BLUETOOTH_USE_SYNC_EVENTS=1
    MICROPY_PY_BLUETOOTH_ENABLE_PAIRING_BONDING=1
    ZEPHYR_BLE_DEBUG=${ZEPHYR_BLE_DEBUG}
)

# Zephyr expects its options before all headers.
set_property(SOURCE ${ZEPHYR_BLE_SOURCES} APPEND_STRING PROPERTY
    COMPILE_FLAGS " -include zephyr/autoconf.h"
)

# Zephyr is compiled without these warnings.
set(ZEPHYR_BLE_SOURCES_ZEPHYR ${ZEPHYR_BLE_SOURCES})
list(FILTER ZEPHYR_BLE_SOURCES_ZEPHYR INCLUDE REGEX "/lib/zephyr/|(_wrapper|bond_keys)\\.c$|kernel/work\\.c$")
set_property(SOURCE ${ZEPHYR_BLE_SOURCES_ZEPHYR} APPEND_STRING PROPERTY
    COMPILE_FLAGS " -Wno-sign-compare -Wno-type-limits -Wno-unused-but-set-variable"
)
set_property(SOURCE ${MICROPY_DIR}/lib/mynewt-nimble/ext/tinycrypt/src/cmac_mode.c APPEND_STRING PROPERTY
    COMPILE_FLAGS " -Wno-old-style-declaration"
)

# lib/mbedtls has a <psa/crypto.h> too, so only these files get the path of this one.
set_property(SOURCE
    ${ZEPHYR_LIB_DIR}/subsys/bluetooth/host/crypto_psa.c
    ${ZEPHYR_LIB_DIR}/subsys/bluetooth/host/ecc.c
    ${ZEPHYR_LIB_DIR}/subsys/bluetooth/crypto/bt_crypto.c
    ${ZEPHYR_LIB_DIR}/subsys/bluetooth/crypto/bt_crypto_psa.c
    APPEND_STRING PROPERTY COMPILE_FLAGS
    " -I${ZEPHYR_BLE_EXTMOD_DIR}/crypto -include ${ZEPHYR_BLE_EXTMOD_DIR}/crypto/psa/crypto.h"
)
