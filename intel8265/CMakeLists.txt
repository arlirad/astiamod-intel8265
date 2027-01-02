
get_filename_component(ASTIA_INTEL8265_SOURCE_DIR
        "${CMAKE_CURRENT_SOURCE_DIR}/../src" ABSOLUTE)
get_filename_component(ASTIA_INTEL8265_TESTS_DIR
        "${CMAKE_CURRENT_SOURCE_DIR}/../tests" ABSOLUTE)

if(NOT EXISTS "${ASTIA_WIFI_INCLUDE_DIR}/wifi.hpp")
    message(FATAL_ERROR
            "Astia: wifi.hpp not found; set ASTIA_WIFI_INCLUDE_DIR to "
            "astiamod-wifi/src/include")
endif()

set(ASTIA_INTEL8265_UNIT ${CMAKE_CURRENT_BINARY_DIR}/intel8265_unit)

astia_add_host_unit(
        OUTPUT ${ASTIA_INTEL8265_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                -I${ASTIA_INTEL8265_SOURCE_DIR}
        SOURCES ${ASTIA_INTEL8265_TESTS_DIR}/firmware_test.cpp
                ${ASTIA_INTEL8265_SOURCE_DIR}/firmware.cpp
        DEPENDS ${ASTIA_INTEL8265_SOURCE_DIR}/firmware.hpp)

add_custom_target(intel8265_unit_target ALL DEPENDS ${ASTIA_INTEL8265_UNIT})

set(ASTIA_INTEL8265_TRANSPORT_UNIT ${CMAKE_CURRENT_BINARY_DIR}/intel8265_transport_unit)

astia_add_host_unit(
        OUTPUT ${ASTIA_INTEL8265_TRANSPORT_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                -I${ASTIA_INTEL8265_SOURCE_DIR}
        SOURCES ${ASTIA_INTEL8265_TESTS_DIR}/transport_test.cpp
                ${ASTIA_INTEL8265_SOURCE_DIR}/transport.cpp
        DEPENDS ${ASTIA_INTEL8265_SOURCE_DIR}/transport.hpp
                ${ASTIA_INTEL8265_SOURCE_DIR}/platform.hpp
                ${ASTIA_INTEL8265_SOURCE_DIR}/registers.hpp)

add_custom_target(intel8265_transport_unit_target ALL
        DEPENDS ${ASTIA_INTEL8265_TRANSPORT_UNIT})

set(ASTIA_INTEL8265_LOADER_UNIT
        ${CMAKE_CURRENT_BINARY_DIR}/intel8265_firmware_loader_unit)

astia_add_host_unit(
        OUTPUT ${ASTIA_INTEL8265_LOADER_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                -I${ASTIA_INTEL8265_SOURCE_DIR}
        SOURCES ${ASTIA_INTEL8265_TESTS_DIR}/firmware_loader_test.cpp
                ${ASTIA_INTEL8265_SOURCE_DIR}/firmware_loader.cpp
                ${ASTIA_INTEL8265_SOURCE_DIR}/transport.cpp
                ${ASTIA_INTEL8265_TESTS_DIR}/log_stub.cpp
        DEPENDS ${ASTIA_INTEL8265_SOURCE_DIR}/firmware_loader.hpp
                ${ASTIA_INTEL8265_SOURCE_DIR}/firmware.hpp
                ${ASTIA_INTEL8265_SOURCE_DIR}/transport.hpp
                ${ASTIA_INTEL8265_SOURCE_DIR}/platform.hpp
                ${ASTIA_INTEL8265_SOURCE_DIR}/registers.hpp
                ${ASTIA_INTEL8265_TESTS_DIR}/fake_platform.hpp)

add_custom_target(intel8265_firmware_loader_unit_target ALL
        DEPENDS ${ASTIA_INTEL8265_LOADER_UNIT})

set(ASTIA_INTEL8265_RX_UNIT ${CMAKE_CURRENT_BINARY_DIR}/intel8265_rx_unit)

astia_add_host_unit(
        OUTPUT ${ASTIA_INTEL8265_RX_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                -I${ASTIA_INTEL8265_SOURCE_DIR}
        SOURCES ${ASTIA_INTEL8265_TESTS_DIR}/rx_test.cpp
                ${ASTIA_INTEL8265_SOURCE_DIR}/rx.cpp
                ${ASTIA_INTEL8265_SOURCE_DIR}/transport.cpp
                ${ASTIA_INTEL8265_TESTS_DIR}/log_stub.cpp
        DEPENDS ${ASTIA_INTEL8265_SOURCE_DIR}/rx.hpp
                ${ASTIA_INTEL8265_SOURCE_DIR}/transport.hpp
                ${ASTIA_INTEL8265_SOURCE_DIR}/platform.hpp
                ${ASTIA_INTEL8265_SOURCE_DIR}/registers.hpp
                ${ASTIA_INTEL8265_TESTS_DIR}/fake_platform.hpp)

add_custom_target(intel8265_rx_unit_target ALL DEPENDS ${ASTIA_INTEL8265_RX_UNIT})

set(ASTIA_INTEL8265_TX_UNIT ${CMAKE_CURRENT_BINARY_DIR}/intel8265_tx_unit)

astia_add_host_unit(
        OUTPUT ${ASTIA_INTEL8265_TX_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                -I${ASTIA_INTEL8265_SOURCE_DIR}
        SOURCES ${ASTIA_INTEL8265_TESTS_DIR}/tx_test.cpp
                ${ASTIA_INTEL8265_SOURCE_DIR}/tx.cpp
                ${ASTIA_INTEL8265_SOURCE_DIR}/transport.cpp
                ${ASTIA_INTEL8265_TESTS_DIR}/log_stub.cpp
        DEPENDS ${ASTIA_INTEL8265_SOURCE_DIR}/tx.hpp
                ${ASTIA_INTEL8265_SOURCE_DIR}/transport.hpp
                ${ASTIA_INTEL8265_SOURCE_DIR}/platform.hpp
                ${ASTIA_INTEL8265_SOURCE_DIR}/registers.hpp
                ${ASTIA_INTEL8265_TESTS_DIR}/fake_platform.hpp)

add_custom_target(intel8265_tx_unit_target ALL DEPENDS ${ASTIA_INTEL8265_TX_UNIT})

set(ASTIA_INTEL8265_ALIVE_UNIT ${CMAKE_CURRENT_BINARY_DIR}/intel8265_alive_unit)

astia_add_host_unit(
        OUTPUT ${ASTIA_INTEL8265_ALIVE_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                -I${ASTIA_INTEL8265_SOURCE_DIR}
        SOURCES ${ASTIA_INTEL8265_TESTS_DIR}/alive_test.cpp
                ${ASTIA_INTEL8265_SOURCE_DIR}/alive.cpp
        DEPENDS ${ASTIA_INTEL8265_SOURCE_DIR}/alive.hpp)

add_custom_target(intel8265_alive_unit_target ALL DEPENDS ${ASTIA_INTEL8265_ALIVE_UNIT})

set(ASTIA_INTEL8265_MVM_UNIT ${CMAKE_CURRENT_BINARY_DIR}/intel8265_mvm_unit)

astia_add_host_unit(
        OUTPUT ${ASTIA_INTEL8265_MVM_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                -I${ASTIA_INTEL8265_SOURCE_DIR}
        SOURCES ${ASTIA_INTEL8265_TESTS_DIR}/mvm_test.cpp
                ${ASTIA_INTEL8265_SOURCE_DIR}/mvm.cpp
        DEPENDS ${ASTIA_INTEL8265_SOURCE_DIR}/mvm.hpp)

add_custom_target(intel8265_mvm_unit_target ALL DEPENDS ${ASTIA_INTEL8265_MVM_UNIT})

set(ASTIA_INTEL8265_SCAN_UNIT ${CMAKE_CURRENT_BINARY_DIR}/intel8265_scan_unit)

astia_add_host_unit(
        OUTPUT ${ASTIA_INTEL8265_SCAN_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                -I${ASTIA_INTEL8265_SOURCE_DIR}
        SOURCES ${ASTIA_INTEL8265_TESTS_DIR}/scan_test.cpp
                ${ASTIA_INTEL8265_SOURCE_DIR}/scan.cpp
        DEPENDS ${ASTIA_INTEL8265_SOURCE_DIR}/scan.hpp)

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
        delay.hpp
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

set(ASTIAMOD_INTEL8265_HEADER_PATHS ${ASTIA_WIFI_INCLUDE_DIR}/wifi.hpp)
foreach(_astiamod_header IN LISTS ASTIAMOD_INTEL8265_HEADERS)
    list(APPEND ASTIAMOD_INTEL8265_HEADER_PATHS
            ${ASTIA_INTEL8265_SOURCE_DIR}/${_astiamod_header})
endforeach()

set(ASTIAMOD_INTEL8265_OBJECTS)

foreach(_astiamod_source IN LISTS ASTIAMOD_INTEL8265_SOURCES)
    get_filename_component(_astiamod_name ${_astiamod_source} NAME_WE)
    set(_astiamod_object ${CMAKE_CURRENT_BINARY_DIR}/${_astiamod_name}.module.o)
    astia_add_module_object(
            OUTPUT ${_astiamod_object}
            SOURCE ${ASTIA_INTEL8265_SOURCE_DIR}/${_astiamod_source}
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
                    -I${ASTIA_INTEL8265_SOURCE_DIR}
                    -I${ASTIA_WIFI_INCLUDE_DIR}
                    ${ASTIAMOD_INTEL8265_REGISTER_FLAGS}
            DEPENDS ${ASTIAMOD_INTEL8265_HEADER_PATHS}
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
