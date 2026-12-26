cmake_minimum_required(VERSION 3.20)
project(kid_backend LANGUAGES C ASM)

if(NOT ESP_GSP_COMPONENT_DIR AND DEFINED ENV{ESP_GSP_COMPONENT_DIR})
    set(ESP_GSP_COMPONENT_DIR "$ENV{ESP_GSP_COMPONENT_DIR}")
endif()
if(NOT ESP_GSP_COMPONENT_DIR)
    foreach(candidate IN ITEMS
            "${CMAKE_CURRENT_LIST_DIR}/../../../managed_components/espressif__esp-gsp")
        get_filename_component(candidate "${candidate}" ABSOLUTE)
        if(EXISTS "${candidate}/tools/sim_bridge/CMakeLists.txt")
            set(ESP_GSP_COMPONENT_DIR "${candidate}")
            break()
        endif()
    endforeach()
endif()
if(NOT EXISTS "${ESP_GSP_COMPONENT_DIR}/tools/sim_bridge/CMakeLists.txt")
    message(FATAL_ERROR
        "Install espressif/esp-gsp first, or set ESP_GSP_COMPONENT_DIR")
endif()

set(ESP_GSP_ROOT "${ESP_GSP_COMPONENT_DIR}")
include("${ESP_GSP_ROOT}/cmake/gsp_toolchain.cmake")
include("${ESP_GSP_ROOT}/cmake/gsp_compatibility.cmake")
include("${ESP_GSP_ROOT}/cmake/gsp_example_assets.cmake")
gsp_example_assets_prepare("${ESP_GSP_ROOT}" gsp_example_assets_target)
esp_gsp_resolve_gspc("${ESP_GSP_ROOT}" gspc_command gspc_dependencies gspc_source)
esp_gsp_check_gspc_command(gspc_version ${gspc_command})
message(STATUS "kid sim: using ${gspc_version} from ${gspc_source}")

add_subdirectory("${ESP_GSP_ROOT}/tools/sim_bridge" sim_bridge)

set(kid_backend kid_backend)
set(kid_scene "${CMAKE_CURRENT_LIST_DIR}/../ui/main.json")
set(kid_font "${CMAKE_CURRENT_LIST_DIR}/../ui/fonts/NotoSansSC-Medium.ttf")
get_filename_component(kid_scene "${kid_scene}" ABSOLUTE)
get_filename_component(kid_font "${kid_font}" ABSOLUTE)
file(TO_CMAKE_PATH "${kid_font}" kid_font_cmake)
set(kid_generated "${CMAKE_CURRENT_BINARY_DIR}/${kid_backend}_assets")
file(MAKE_DIRECTORY "${kid_generated}")

set(STORY_FONT_PATH "${kid_font_cmake}")
configure_file("${CMAKE_CURRENT_LIST_DIR}/story_font_embed.S.in"
    "${kid_generated}/kid_font_embed.S" @ONLY)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${kid_scene}" "${kid_font}")

add_custom_target(${kid_backend}_bundle
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${kid_generated}"
    COMMAND ${gspc_command} pack "${kid_scene}" --deployable
        --profile "${ESP_GSP_ROOT}/tools/sim_bridge/profiles/rgb565.yaml"
        --gen-dir "${kid_generated}"
        --api-header "${kid_generated}/bundle_gsp.h"
        --symbol bridge_bundle
        --dynamic-font-symbol bridge_dynamic_font
        -o "${kid_generated}/app.gspb"
    DEPENDS ${gsp_example_assets_target}
    BYPRODUCTS "${kid_generated}/bundle_gsp.h"
               "${kid_generated}/app.gspb"
    VERBATIM)

add_executable(${kid_backend}
    ../app_kid.c
    platform_pc.c
    "${kid_generated}/kid_font_embed.S"
    "${ESP_GSP_ROOT}/tools/sim_bridge/src/main.c")
add_dependencies(${kid_backend} ${kid_backend}_bundle)
target_link_libraries(${kid_backend} PRIVATE esp_gsp::sim_bridge)
target_include_directories(${kid_backend} PRIVATE
    "${kid_generated}"
    "${CMAKE_CURRENT_LIST_DIR}/../include"
    "${CMAKE_CURRENT_LIST_DIR}/../generated")
target_compile_features(${kid_backend} PRIVATE c_std_11)
target_compile_definitions(${kid_backend} PRIVATE
    APP_KID_FONT_SYMBOL=bridge_dynamic_font)

file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/${kid_backend}-$<CONFIG>.json"
    CONTENT "{\"version\":1,\"component_root\":\"${ESP_GSP_ROOT}\",\"executable\":\"$<TARGET_FILE:${kid_backend}>\",\"bundle\":\"${kid_generated}/app.gspb\"}\n")
