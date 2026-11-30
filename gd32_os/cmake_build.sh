#!/bin/bash
set -e

# Build a vendor MSDK application selected through the APP mechanism.
#
# Usage, from platform/GD32/gd32_os:
#   ./cmake_build.sh vw553_at_gateway
#   ./cmake_build.sh vw553_at_gateway clean
#
# Optional overrides:
#   TOOLCHAIN_PATH=/path/to/nuclei/bin

SCRIPT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
PLATFORM_DIR=$(cd "${SCRIPT_DIR}/.." && pwd)

if [[ "${1:-}" == "clean" ]]; then
    APP=app
    USER_CMD=clean
else
    APP=${1:-app}
    USER_CMD=${2:--j}
fi

if [[ ! -d "${SCRIPT_DIR}/MSDK/${APP}" ]]; then
    echo "build app error: ${SCRIPT_DIR}/MSDK/${APP} does not exist" >&2
    exit 1
fi

TOOLCHAIN_FILE=${PLATFORM_DIR}/gd32_sdk_toolchain.cmake
if [[ ! -f "${TOOLCHAIN_FILE}" ]]; then
    echo "build app error: toolchain file not found: ${TOOLCHAIN_FILE}" >&2
    exit 1
fi

if [[ -n "${TOOLCHAIN_PATH}" && -d "${TOOLCHAIN_PATH}" ]]; then
    export PATH="${PATH}:${TOOLCHAIN_PATH}"
fi

if ! command -v cmake >/dev/null 2>&1; then
    echo "build app error: cmake not found" >&2
    exit 1
fi

if ! command -v make >/dev/null 2>&1; then
    echo "build app error: make not found" >&2
    exit 1
fi

if ! command -v python3 >/dev/null 2>&1; then
    echo "build app error: python3 not found" >&2
    exit 1
fi

BUILD_DIR=${SCRIPT_DIR}/cmake_build
if [[ "${USER_CMD}" == "clean" ]]; then
    rm -rf "${BUILD_DIR}"
    exit 0
fi

VW553_GATEWAY_TRANSPORT=${VW553_GATEWAY_TRANSPORT:-UART}
if [[ "${APP}" == "vw553_at_gateway" && "${VW553_GATEWAY_TRANSPORT}" != "UART" && "${VW553_GATEWAY_TRANSPORT}" != "SPI" ]]; then
    echo "build app error: VW553_GATEWAY_TRANSPORT must be UART or SPI" >&2
    exit 1
fi

mkdir -p "${BUILD_DIR}"
cd "${BUILD_DIR}"

cmake -G "Unix Makefiles" \
    -S "${SCRIPT_DIR}" \
    -B "${BUILD_DIR}" \
    -DAPP="${APP}" \
    -DVW553_GATEWAY_TRANSPORT="${VW553_GATEWAY_TRANSPORT}" \
    -DVW553_GATEWAY_SPI_CS_ONLY="${VW553_GATEWAY_SPI_CS_ONLY:-OFF}" \
    -DVW553_GATEWAY_SPI_DESK_BUDDY_PINS="${VW553_GATEWAY_SPI_DESK_BUDDY_PINS:-OFF}" \
    -DVW553_GATEWAY_DIAGNOSTICS="${VW553_GATEWAY_DIAGNOSTICS:-OFF}" \
    -DVW553_GATEWAY_LOG_UART="${VW553_GATEWAY_LOG_UART:-UART1}" \
    -DTARGET_EXE=MSDK \
    -DCONFIG_BLE_FEATURE=MAX \
    -DCONFIG_MBEDTLS_VERSION=3.6.2 \
    -DCMAKE_BUILD_TYPE=MinSizeRel \
    -DCMAKE_TOOLCHAIN_FILE="${TOOLCHAIN_FILE}"

make ${USER_CMD}
