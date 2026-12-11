# Keep the installed SDK and the registry cache pristine. Override only the
# components changed for the firmware, using copies inside this build directory.
include(FetchContent)
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()
set(tab5_deps "${CMAKE_BINARY_DIR}/tab5-deps")

function(tab5_registry_component namespace name version digest)
    set(pkg "${namespace}__${name}")
    set(url "https://components-file.espressif.com/components/${namespace}/${name}/${version}/${pkg}-v${version}.zip")
    FetchContent_Declare(${pkg} URL "${url}" URL_HASH "SHA256=${digest}"
        SOURCE_DIR "${tab5_deps}/managed_components/${pkg}"
        SOURCE_SUBDIR "_idf_registers_this_component")
    FetchContent_MakeAvailable(${pkg})
endfunction()

tab5_registry_component(espressif esp_hosted 1.4.0 030402f7453e8418a8f8c6bf17e9983ef344017e868d335d069feb6cbeeec542)
tab5_registry_component(espressif esp_lvgl_port 2.5.0 eb20859c415c8e0e3620b1de9728a65fc0ccd37d7f62f8ecab287a33e8b631de)
tab5_registry_component(espressif usb_host_cdc_acm 2.4.1 7f99b2e2b1fc0469d11309f1c0e86caf0e32873bc94b7a637c6355507f738da8)
tab5_registry_component(lvgl lvgl 9.2.2 088ecd39d31ac3514dec4a8e1a6f2d1564a7563bcdf76862c118914c9bb61c62)

idf_build_get_property(idf_python PYTHON)
execute_process(COMMAND "${idf_python}" "${CMAKE_CURRENT_LIST_DIR}/prepare_patches.py" "${tab5_deps}"
    COMMAND_ERROR_IS_FATAL ANY)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_LIST_DIR}/prepare_patches.py"
    "${CMAKE_CURRENT_LIST_DIR}/patches/tab5.patch"
    "${CMAKE_CURRENT_LIST_DIR}/patches/sha256.json")
list(APPEND EXTRA_COMPONENT_DIRS "${tab5_deps}/components" "${tab5_deps}/managed_components")
