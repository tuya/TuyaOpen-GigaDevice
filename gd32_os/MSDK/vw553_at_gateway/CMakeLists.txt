cmake_minimum_required(VERSION 3.15)

if(NOT TARGET ${TARGET_EXE})
    message(FATAL_ERROR "TARGET_EXE '${TARGET_EXE}' does not exist")
endif()

set(_VW553_AT_GATEWAY_DIR ${CMAKE_CURRENT_LIST_DIR})
set(_VW553_ATCMD_DIR ${_VW553_AT_GATEWAY_DIR}/atcmd)
set(_VW553_BLE_DIR ${_VW553_AT_GATEWAY_DIR}/ble)

option(VW553_GATEWAY_DIAGNOSTICS "Enable binary loopback diagnostic AT command" OFF)
option(VW553_GATEWAY_SPI_CS_ONLY "SPI v2 active-low CS polling without READY" OFF)
option(VW553_GATEWAY_SPI_DESK_BUDDY_PINS "SPI MOSI PA4 AF2 / MISO PA5 AF4" OFF)
set(VW553_GATEWAY_LOG_UART "UART1" CACHE STRING "Log UART: UART1 PB15/PA8 or UART2 PA6/PA7")
set_property(CACHE VW553_GATEWAY_LOG_UART PROPERTY STRINGS UART1 UART2)
if(NOT VW553_GATEWAY_LOG_UART MATCHES "^UART[12]$")
    message(FATAL_ERROR "VW553_GATEWAY_LOG_UART must be UART1 or UART2")
endif()
if(VW553_GATEWAY_SPI_DESK_BUDDY_PINS AND NOT VW553_GATEWAY_SPI_CS_ONLY)
    message(FATAL_ERROR "Desk Buddy PA4 MOSI requires CS_ONLY (legacy READY also uses PA4)")
endif()
if(VW553_GATEWAY_DIAGNOSTICS)
    target_compile_definitions(${TARGET_EXE} PRIVATE VW553_GATEWAY_DIAGNOSTICS=1)
endif()

if(NOT DEFINED VW553_GATEWAY_TRANSPORT)
    set(VW553_GATEWAY_TRANSPORT "UART")
endif()
if(NOT VW553_GATEWAY_TRANSPORT STREQUAL "UART" AND NOT VW553_GATEWAY_TRANSPORT STREQUAL "SPI")
    message(FATAL_ERROR "VW553_GATEWAY_TRANSPORT must be UART or SPI, got '${VW553_GATEWAY_TRANSPORT}'")
endif()
if(VW553_GATEWAY_LOG_UART STREQUAL "UART2" AND VW553_GATEWAY_TRANSPORT STREQUAL "UART")
    message(FATAL_ERROR "UART2 logging requires SPI AT; UART AT already owns PA6/PA7")
endif()

# image_prebuild.sh and image_afterbuild.sh use this canonical application
# configuration for BLE selection, UART settings and the build-date header.
set(VW553_APP_CONFIG_PATH ${_VW553_AT_GATEWAY_DIR}/app_cfg.h)
set(VW553_APP_CONFIG_PATH ${VW553_APP_CONFIG_PATH} PARENT_SCOPE)

foreach(_required
        ${_VW553_AT_GATEWAY_DIR}/main.c
        ${_VW553_AT_GATEWAY_DIR}/gateway_entry.c
        ${_VW553_AT_GATEWAY_DIR}/cmd_shell.c
        ${_VW553_AT_GATEWAY_DIR}/ping.c
        ${_VW553_AT_GATEWAY_DIR}/gateway_tx_queue.c
        ${_VW553_ATCMD_DIR}/atcmd.c
        ${_VW553_ATCMD_DIR}/atcmd_tcpip.c
        ${_VW553_ATCMD_DIR}/atcmd_wifi.c
        ${_VW553_BLE_DIR}/atcmd_ble.c
        ${_VW553_BLE_DIR}/app_adv_mgr.c
        ${_VW553_BLE_DIR}/app_adv_mgr.h
        ${_VW553_BLE_DIR}/ble_datatrans_common.h
        ${_VW553_BLE_DIR}/ble_datatrans_common_force.h
        ${_VW553_BLE_DIR}/ble_compile_force.h
        ${_VW553_BLE_DIR}/ble_datatrans_srv.c)
    if(NOT EXISTS ${_required})
        message(FATAL_ERROR "VW553 AT gateway source is missing: ${_required}")
    endif()
endforeach()

# The gateway owns its entry point, CLI helper, ping helper and AT source. It
# never compiles files from the vendor MSDK/app application.
target_sources(${TARGET_EXE} PRIVATE
    ${_VW553_AT_GATEWAY_DIR}/main.c
    ${_VW553_AT_GATEWAY_DIR}/gateway_entry.c
    ${_VW553_AT_GATEWAY_DIR}/cmd_shell.c
    ${_VW553_AT_GATEWAY_DIR}/ping.c
    ${_VW553_AT_GATEWAY_DIR}/gateway_spi_protocol.c
    ${_VW553_AT_GATEWAY_DIR}/gateway_tcp_options.c
    ${_VW553_AT_GATEWAY_DIR}/gateway_tx_queue.c
    ${_VW553_ATCMD_DIR}/atcmd.c
)
if(VW553_GATEWAY_TRANSPORT STREQUAL "SPI")
    target_sources(${TARGET_EXE} PRIVATE
        ${_VW553_AT_GATEWAY_DIR}/gateway_spi_transport.c
    )
endif()

set(_VW553_GATEWAY_TARGETS ${TARGET_EXE})
foreach(_target bsp riscv ble_app_profile lwIP wifi_mgmt util rtos freertos mbedtls fatfs gd32vw55x_peripheral)
    if(TARGET ${_target})
        list(APPEND _VW553_GATEWAY_TARGETS ${_target})
    endif()
endforeach()

# Compile the guard using lwIP's own flags, not just the gateway flags. Both
# sides must use the same app_cfg.h: LWIP_TCP_KEEPALIVE changes tcp_pcb layout.
if(TARGET lwIP)
    target_sources(lwIP PRIVATE ${_VW553_AT_GATEWAY_DIR}/gateway_lwip_config_guard.c)
endif()

foreach(_target IN LISTS _VW553_GATEWAY_TARGETS)
    target_include_directories(${_target} BEFORE PRIVATE
        ${_VW553_AT_GATEWAY_DIR}
        ${_VW553_ATCMD_DIR}
        ${_VW553_BLE_DIR}
    )
    if(VW553_GATEWAY_TRANSPORT STREQUAL "SPI")
        target_include_directories(${_target} BEFORE PRIVATE
            ${_VW553_AT_GATEWAY_DIR}/../plf/src/spi
        )
    endif()
    target_compile_definitions(${_target} PRIVATE
        VW553_AT_GATEWAY=1
        LOG_UART=${VW553_GATEWAY_LOG_UART}
        AT_UART=UART2
        DEFAULT_LOG_BAUDRATE=BAUDRATE_115200
        AT_UART_BAUDRATE=115200
    )
    if(VW553_GATEWAY_TRANSPORT STREQUAL "SPI")
        target_compile_definitions(${_target} PRIVATE VW553_GATEWAY_SPI=1)
        if(VW553_GATEWAY_SPI_CS_ONLY)
            target_compile_definitions(${_target} PRIVATE VW553_GATEWAY_SPI_CS_ONLY=1)
        endif()
        if(VW553_GATEWAY_SPI_DESK_BUDDY_PINS)
            target_compile_definitions(${_target} PRIVATE VW553_GATEWAY_SPI_DESK_BUDDY_PINS=1)
        endif()
    endif()
    if(_target STREQUAL "ble_app_profile")
        target_compile_options(${_target} PRIVATE
            -include ${_VW553_BLE_DIR}/ble_compile_force.h
        )
    else()
        target_compile_options(${_target} PRIVATE
            -include ${_VW553_AT_GATEWAY_DIR}/app_cfg.h
        )
    endif()
endforeach()

# Gateway-side BLE callers use the local app_adv_mgr and Tuya UUID header.
if(TARGET ble_app_profile_api)
    target_include_directories(ble_app_profile_api BEFORE INTERFACE
        ${_VW553_BLE_DIR}
    )
endif()

# ble_app_profile globs the vendor app_adv_mgr.c and ble_datatrans_srv.c. Replace
# those two translation units with the gateway versions. atcmd_ble.c is
# included by MSDK/vw553_at_gateway/atcmd/atcmd.c and must not be a separate TU.
if(TARGET ble_app_profile)
    get_target_property(_BLE_APP_SOURCES ble_app_profile SOURCES)
    if(_BLE_APP_SOURCES)
        list(FILTER _BLE_APP_SOURCES EXCLUDE REGEX "/MSDK/ble/app/app_adv_mgr\\.c$")
        list(FILTER _BLE_APP_SOURCES EXCLUDE REGEX "/MSDK/ble/profile/datatrans/ble_datatrans_srv\\.c$")
        set_property(TARGET ble_app_profile PROPERTY SOURCES "${_BLE_APP_SOURCES}")
    endif()
    target_sources(ble_app_profile PRIVATE
        ${_VW553_BLE_DIR}/app_adv_mgr.c
        ${_VW553_BLE_DIR}/ble_datatrans_srv.c
    )
endif()

message(STATUS "VW553 AT gateway app: ${_VW553_AT_GATEWAY_DIR}")
message(STATUS "VW553 AT gateway LOG=${VW553_GATEWAY_LOG_UART} @115200; UART1 PB15/PA8, UART2 PA6/PA7")
message(STATUS "VW553 AT gateway transport: ${VW553_GATEWAY_TRANSPORT}")
