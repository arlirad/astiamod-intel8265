# astiamod-intel8265 - Intel 8265 Wi-Fi driver for Astia.
#
# Builds either as a subdirectory of an Astia kernel build (the usual
# case) or standalone against an Astia checkout:
#
#   cmake -S . -B build -DASTIA_KERNEL_SOURCE_DIR=/path/to/astia \
#         -DARCH=x86_64 -DCMAKE_CXX_COMPILER=...
#
# Builds the Intel 8265 loadable module (intel8265.km); the wifi module in
# the Astia tree provides the control plane and the shared device API.

cmake_minimum_required(VERSION 3.20)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(astiamod_intel8265 LANGUAGES CXX)
endif()

if(NOT DEFINED ASTIA_KERNEL_SOURCE_DIR)
    message(FATAL_ERROR
        "Set ASTIA_KERNEL_SOURCE_DIR to an Astia kernel checkout")
endif()

if(NOT DEFINED ARCH)
    set(ARCH x86_64)
endif()

if(NOT DEFINED ASTIA_WIFI_INCLUDE_DIR)
    set(ASTIA_WIFI_INCLUDE_DIR ${ASTIA_KERNEL_SOURCE_DIR}/modules/wifi/include)
endif()

if(NOT DEFINED ASTIA_ARCH_INCLUDE_DIR)
    set(ASTIA_ARCH_INCLUDE_DIR
        ${ASTIA_KERNEL_SOURCE_DIR}/include/arch/${ARCH})
endif()

if(NOT COMMAND astia_add_host_unit)
    include(${ASTIA_KERNEL_SOURCE_DIR}/cmake/AstiaCompile.cmake)
endif()

if(NOT COMMAND astia_add_test_label)
    include(${ASTIA_KERNEL_SOURCE_DIR}/cmake/AstiaCTest.cmake)
endif()

if(ASTIA_BUILD_TESTS)
    enable_testing()
endif()


set(ASTIA_INTEL8265_UNIT ${CMAKE_CURRENT_BINARY_DIR}/intel8265_unit)

astia_add_host_unit(
        OUTPUT ${ASTIA_INTEL8265_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                -I${CMAKE_CURRENT_SOURCE_DIR}
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/firmware_test.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/firmware.cpp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/firmware.hpp)

add_custom_target(intel8265_unit_target ALL DEPENDS ${ASTIA_INTEL8265_UNIT})

set(ASTIA_INTEL8265_TRANSPORT_UNIT ${CMAKE_CURRENT_BINARY_DIR}/intel8265_transport_unit)

astia_add_host_unit(
        OUTPUT ${ASTIA_INTEL8265_TRANSPORT_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                -I${CMAKE_CURRENT_SOURCE_DIR}
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/transport_test.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/transport.cpp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/transport.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/platform.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/registers.hpp)

add_custom_target(intel8265_transport_unit_target ALL
        DEPENDS ${ASTIA_INTEL8265_TRANSPORT_UNIT})

set(ASTIA_INTEL8265_LOADER_UNIT
        ${CMAKE_CURRENT_BINARY_DIR}/intel8265_firmware_loader_unit)

astia_add_host_unit(
        OUTPUT ${ASTIA_INTEL8265_LOADER_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                -I${CMAKE_CURRENT_SOURCE_DIR}
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/firmware_loader_test.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/firmware_loader.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/transport.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/log_stub.cpp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/firmware_loader.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/firmware.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/transport.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/platform.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/registers.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/fake_platform.hpp)

add_custom_target(intel8265_firmware_loader_unit_target ALL
        DEPENDS ${ASTIA_INTEL8265_LOADER_UNIT})

set(ASTIA_INTEL8265_RX_UNIT ${CMAKE_CURRENT_BINARY_DIR}/intel8265_rx_unit)

astia_add_host_unit(
        OUTPUT ${ASTIA_INTEL8265_RX_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                -I${CMAKE_CURRENT_SOURCE_DIR}
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/rx_test.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/rx.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/transport.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/log_stub.cpp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/rx.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/transport.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/platform.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/registers.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/fake_platform.hpp)

add_custom_target(intel8265_rx_unit_target ALL DEPENDS ${ASTIA_INTEL8265_RX_UNIT})

set(ASTIA_INTEL8265_TX_UNIT ${CMAKE_CURRENT_BINARY_DIR}/intel8265_tx_unit)

astia_add_host_unit(
        OUTPUT ${ASTIA_INTEL8265_TX_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                -I${CMAKE_CURRENT_SOURCE_DIR}
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/tx_test.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/tx.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/transport.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/log_stub.cpp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tx.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/transport.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/platform.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/registers.hpp
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/fake_platform.hpp)

add_custom_target(intel8265_tx_unit_target ALL DEPENDS ${ASTIA_INTEL8265_TX_UNIT})

set(ASTIA_INTEL8265_ALIVE_UNIT ${CMAKE_CURRENT_BINARY_DIR}/intel8265_alive_unit)

astia_add_host_unit(
        OUTPUT ${ASTIA_INTEL8265_ALIVE_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                -I${CMAKE_CURRENT_SOURCE_DIR}
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/alive_test.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/alive.cpp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/alive.hpp)

add_custom_target(intel8265_alive_unit_target ALL DEPENDS ${ASTIA_INTEL8265_ALIVE_UNIT})

set(ASTIA_INTEL8265_MVM_UNIT ${CMAKE_CURRENT_BINARY_DIR}/intel8265_mvm_unit)

astia_add_host_unit(
        OUTPUT ${ASTIA_INTEL8265_MVM_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                -I${CMAKE_CURRENT_SOURCE_DIR}
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/mvm_test.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/mvm.cpp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/mvm.hpp)

add_custom_target(intel8265_mvm_unit_target ALL DEPENDS ${ASTIA_INTEL8265_MVM_UNIT})

set(ASTIA_INTEL8265_SCAN_UNIT ${CMAKE_CURRENT_BINARY_DIR}/intel8265_scan_unit)

astia_add_host_unit(
        OUTPUT ${ASTIA_INTEL8265_SCAN_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                -I${CMAKE_CURRENT_SOURCE_DIR}
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/scan_test.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/scan.cpp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/scan.hpp)

add_custom_target(intel8265_scan_unit_target ALL DEPENDS ${ASTIA_INTEL8265_SCAN_UNIT})

if(ASTIA_BUILD_TESTS)
    add_test(NAME intel8265_unit COMMAND ${ASTIA_INTEL8265_UNIT})
    astia_add_test_label(intel8265_unit "module;intel8265;host;deterministic")
    astia_add_test_label(intel8265_unit "sanitizer-host")

    add_test(NAME intel8265_transport_unit
            COMMAND ${ASTIA_INTEL8265_TRANSPORT_UNIT})
    astia_add_test_label(intel8265_transport_unit
            "module;intel8265;host;deterministic")
    astia_add_test_label(intel8265_transport_unit "sanitizer-host")

    add_test(NAME intel8265_firmware_loader_unit
            COMMAND ${ASTIA_INTEL8265_LOADER_UNIT})
    astia_add_test_label(intel8265_firmware_loader_unit
            "module;intel8265;host;deterministic")
    astia_add_test_label(intel8265_firmware_loader_unit "sanitizer-host")

    add_test(NAME intel8265_rx_unit COMMAND ${ASTIA_INTEL8265_RX_UNIT})
    astia_add_test_label(intel8265_rx_unit "module;intel8265;host;deterministic")
    astia_add_test_label(intel8265_rx_unit "sanitizer-host")

    add_test(NAME intel8265_tx_unit COMMAND ${ASTIA_INTEL8265_TX_UNIT})
    astia_add_test_label(intel8265_tx_unit "module;intel8265;host;deterministic")
    astia_add_test_label(intel8265_tx_unit "sanitizer-host")

    add_test(NAME intel8265_alive_unit COMMAND ${ASTIA_INTEL8265_ALIVE_UNIT})
    astia_add_test_label(intel8265_alive_unit "module;intel8265;host;deterministic")
    astia_add_test_label(intel8265_alive_unit "sanitizer-host")

    add_test(NAME intel8265_mvm_unit COMMAND ${ASTIA_INTEL8265_MVM_UNIT})
    astia_add_test_label(intel8265_mvm_unit "module;intel8265;host;deterministic")
    astia_add_test_label(intel8265_mvm_unit "sanitizer-host")

    add_test(NAME intel8265_scan_unit COMMAND ${ASTIA_INTEL8265_SCAN_UNIT})
    astia_add_test_label(intel8265_scan_unit "module;intel8265;host;deterministic")
    astia_add_test_label(intel8265_scan_unit "sanitizer-host")
endif()

# The loadable module: every driver source plus the module entry point is
# compiled as a kernel module object and linked into intel8265.km.
set(ASTIAMOD_INTEL8265_HEADERS
        alive.hpp
        dma.hpp
        dma_regions.hpp
        driver.hpp
        firmware.hpp
        firmware_loader.hpp
        mvm.hpp
        nvm_gt.hpp
        phy_db_gt.hpp
        platform.hpp
        registers.hpp
        rx.hpp
        transport.hpp
        tx.hpp)

set(ASTIAMOD_INTEL8265_SOURCES
        driver.cpp
        transport.cpp
        firmware.cpp
        firmware_loader.cpp
        alive.cpp
        mvm.cpp
        rx.cpp
        scan.cpp
        tx.cpp
        module_main.cpp)

# The no-XMM rule is an x86 concern; ARM has no MMX/SSE register file and
# rejects the flags.  32-bit x86 keeps x87 for libc++ headers.
if(ARCH STREQUAL "x86_64")
    set(ASTIAMOD_INTEL8265_REGISTER_FLAGS -mno-sse -mno-mmx -mgeneral-regs-only)
elseif(ARCH STREQUAL "i686")
    set(ASTIAMOD_INTEL8265_REGISTER_FLAGS -mno-sse -mno-mmx)
else()
    set(ASTIAMOD_INTEL8265_REGISTER_FLAGS "")
endif()

set(ASTIAMOD_INTEL8265_OBJECTS)

foreach(_astiamod_source IN LISTS ASTIAMOD_INTEL8265_SOURCES)
    get_filename_component(_astiamod_name ${_astiamod_source} NAME_WE)
    set(_astiamod_object ${CMAKE_CURRENT_BINARY_DIR}/${_astiamod_name}.module.o)
    astia_add_module_object(
            OUTPUT ${_astiamod_object}
            SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/${_astiamod_source}
            COMPILE_OPTIONS
                    -std=c++20 -O2
                    -ffreestanding -fno-builtin -fno-pic -fno-pie
                    -fno-exceptions -fno-rtti -fno-threadsafe-statics
                    -fno-stack-protector -fno-omit-frame-pointer -mno-red-zone
                    -mcmodel=large -fno-asynchronous-unwind-tables
                    -fno-use-cxa-atexit -DASTIA_MODULE_ET_REL=1
                    -Wall -Wextra -Werror -pedantic
                    -I${ASTIA_KERNEL_SOURCE_DIR}/include
                    -I${ASTIA_ARCH_INCLUDE_DIR}
                    -I${CMAKE_CURRENT_SOURCE_DIR}
                    -I${ASTIA_WIFI_INCLUDE_DIR}
                    ${ASTIAMOD_INTEL8265_REGISTER_FLAGS}
            DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/${ASTIAMOD_INTEL8265_HEADERS}
            COMMENT "Compiling Intel 8265 module ${_astiamod_source}")
    list(APPEND ASTIAMOD_INTEL8265_OBJECTS ${_astiamod_object})
endforeach()

set(ASTIAMOD_INTEL8265_MODULE ${CMAKE_CURRENT_BINARY_DIR}/intel8265.km)

add_custom_command(
        OUTPUT ${ASTIAMOD_INTEL8265_MODULE}
        COMMAND ${CMAKE_LINKER} -r ${ASTIAMOD_INTEL8265_OBJECTS}
                -o ${ASTIAMOD_INTEL8265_MODULE}
        DEPENDS ${ASTIAMOD_INTEL8265_OBJECTS}
        COMMENT "Linking Intel 8265 loadable module"
        VERBATIM)

add_custom_target(intel8265_module ALL DEPENDS ${ASTIAMOD_INTEL8265_MODULE})
