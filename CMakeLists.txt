cmake_minimum_required(VERSION 3.22)
set(IDF_TARGET esp32p4)
set(PROJECT_VER "v2.3.1-dev.21")
include("$ENV{IDF_PATH}/tools/cmake/project.cmake")
if(NOT "$ENV{IDF_VERSION}" STREQUAL "5.5.5")
    message(FATAL_ERROR "Select ESP-IDF v5.5.5 for this Tab5 release.")
endif()

include("${CMAKE_CURRENT_LIST_DIR}/tools/dependencies.cmake")
idf_build_set_property(COMPILE_DEFINITIONS "-DLV_ATTRIBUTE_LARGE_RAM_ARRAY=EXT_RAM_BSS_ATTR" APPEND)
project(qmx_panadapter)

idf_build_get_property(idf_python PYTHON)
add_custom_target(kx3-update
    COMMAND "${idf_python}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/kx3_usb_update.py" "${CMAKE_BINARY_DIR}"
    DEPENDS app partition-table
    USES_TERMINAL VERBATIM)
