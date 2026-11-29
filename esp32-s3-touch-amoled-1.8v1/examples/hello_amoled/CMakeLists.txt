# Example project for the ESP32-S3-Touch-AMOLED-1.8 BSP.
#
# The BSP lives two levels up from this example directory and is itself a
# component, so point EXTRA_COMPONENT_DIRS straight at it.
cmake_minimum_required(VERSION 3.16)

set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../..")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
idf_build_set_property(
    BOOTLOADER_EXTRA_COMPONENT_DIRS
    "${CMAKE_CURRENT_LIST_DIR}/../../bootloader_components/boot_splash"
    APPEND
)
project(hello_amoled)
