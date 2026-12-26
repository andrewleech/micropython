#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
#
# Build the nRF5340 network core image (Zephyr hci_ipc, SW split link layer):
#   ports/nrf/build-PCA10095-netcore/zephyr/zephyr.hex
#
# Before releasing NETWORK.FORCEOFF the (secure) application core must:
#  - mark the network core secure: SPU EXTDOMAIN[0].PERM secure, so it can
#    access shared RAM (nrf53_cpunet_mgmt.c);
#  - set P0.00/P0.01 PIN_CNF.MCUSEL to Peripheral and set the LFXO load caps
#    (internal 7 pF on the DK); the network core runs from LFXO (soc.c);
#  - set the HFXO load caps (XOSC32MCAPS) if internal ones are used (soc.c);
#  - route IPC RECEIVE[10] to IPC SEND[11] over DPPI (RTC pretick, anomaly 165,
#    soc.c rtc_pretick_cpuapp_init);
#  - initialise the app->net icmsg region.
#
# Environment: ZEPHYR_SDK_INSTALL_DIR (default ~/zephyr-sdk-<version>, with the
# version from lib/zephyr/SDK_VERSION).

set -euo pipefail

src_dir=$(cd "$(dirname "$0")" && pwd)
top=$(cd "$src_dir/../../../../.." && pwd)
build_dir=$top/ports/nrf/build-PCA10095-netcore

export ZEPHYR_BASE=$top/lib/zephyr
export ZEPHYR_TOOLCHAIN_VARIANT=zephyr
export ZEPHYR_SDK_INSTALL_DIR=${ZEPHYR_SDK_INSTALL_DIR:-$HOME/zephyr-sdk-$(cat "$ZEPHYR_BASE/SDK_VERSION")}

# Use the module checkout in lib/modules, else fetch the west.yml revision.
# Args: west project name, GitHub repository name. Sets module_dir.
find_module() {
    local name=$1 repo=$2 path rev
    read -r rev path < <(awk -v name="$name" '
        $1 == "-" && $2 == "name:" { found = ($3 == name) }
        found && $1 == "revision:" { rev = $2 }
        found && $1 == "path:" { print rev, $2; exit }
    ' "$ZEPHYR_BASE/west.yml")

    module_dir=$top/lib/$path
    if [ -f "$module_dir/zephyr/module.yml" ]; then
        return
    fi

    module_dir=$build_dir/modules/$name
    if [ "$(git -C "$module_dir" rev-parse HEAD 2>/dev/null)" != "$rev" ]; then
        git init -q "$module_dir"
        git -C "$module_dir" fetch -q --depth 1 "https://github.com/zephyrproject-rtos/$repo" "$rev"
        git -C "$module_dir" checkout -q FETCH_HEAD
    fi
}

modules=
for spec in hal_nordic:hal_nordic cmsis:cmsis cmsis_6:CMSIS_6; do
    find_module "${spec%:*}" "${spec#*:}"
    modules+=${modules:+;}$module_dir
done

cmake -GNinja -S "$ZEPHYR_BASE/samples/bluetooth/hci_ipc" -B "$build_dir" \
    -DBOARD=nrf5340dk/nrf5340/cpunet \
    -DZEPHYR_MODULES="$modules" \
    -DEXTRA_DTC_OVERLAY_FILE="$src_dir/hci_ipc.overlay" \
    -DEXTRA_CONF_FILE="$src_dir/hci_ipc.conf"
cmake --build "$build_dir"
