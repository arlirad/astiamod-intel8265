# astiamod-intel8265 - Intel 8265 Wi-Fi driver module for Astia.
#
# The kernel build picks this checkout up through ASTIA_EXTERNAL_MODULE_REPOS
# (or as a sibling astiamod-* checkout).  Standalone use expects a sibling
# ../astiakrn checkout (or ASTIA_KERNEL_SOURCE_DIR) and the wifi module header
# from a sibling ../astiamod-wifi checkout (or ASTIA_WIFI_INCLUDE_DIR).

cmake_minimum_required(VERSION 3.20)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(astiamod_intel8265 LANGUAGES CXX)
endif()

if(NOT DEFINED ASTIA_KERNEL_SOURCE_DIR)
    get_filename_component(
            ASTIA_KERNEL_SOURCE_DIR
            "${CMAKE_CURRENT_SOURCE_DIR}/../astiakrn" ABSOLUTE)
endif()

if(NOT DEFINED ARCH)
    set(ARCH x86_64)
endif()

if(NOT DEFINED ASTIA_WIFI_INCLUDE_DIR)
    get_filename_component(ASTIA_WIFI_INCLUDE_DIR
            "${CMAKE_CURRENT_SOURCE_DIR}/../astiamod-wifi/src/include" ABSOLUTE)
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

add_subdirectory(intel8265)
