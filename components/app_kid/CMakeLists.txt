idf_component_register(SRCS "app_kid.c"
    INCLUDE_DIRS "include" "generated"
    REQUIRES esp-gsp)
target_compile_definitions(${COMPONENT_LIB} PRIVATE
    APP_KID_FONT_SYMBOL=bundle_dynamic_font)

set(kid_scene "${CMAKE_CURRENT_LIST_DIR}/ui/main.json")
set(kid_font "${CMAKE_CURRENT_LIST_DIR}/ui/fonts/NotoSansSC-Medium.ttf")
gsp_add_bundle(${COMPONENT_LIB}
    SCENES "${kid_scene}"
    PIXEL_FORMAT rgb565
    DYNAMIC_FONT "${kid_font}"
    DEPLOYABLE
    SYMBOL bundle)

set(kid_bundle_dir "${CMAKE_CURRENT_BINARY_DIR}/gsp_gen_bundle")
set(kid_bundle_path "${kid_bundle_dir}/bundle.gspb")
set(kid_embed_source "${kid_bundle_dir}/bundle_embed.S")
set(kid_mosaico_tools "${MOSAICO_UTILS_ROOT}/mosaico-tools/tools")
if(CMAKE_HOST_WIN32)
    idf_build_get_property(build_python PYTHON)
    set(depfile_normalizer "${kid_mosaico_tools}/normalize_gsp_depfile.py")
    if(EXISTS "${kid_bundle_dir}/bundle.d")
        execute_process(COMMAND "${build_python}" "${depfile_normalizer}"
            "${kid_bundle_dir}/bundle.d"
            --repair-ninja-cache "${CMAKE_BINARY_DIR}"
            RESULT_VARIABLE depfile_result)
        if(NOT depfile_result EQUAL 0)
            message(FATAL_ERROR "Could not repair Windows GSP dependency paths")
        endif()
    endif()
    add_custom_command(OUTPUT "${kid_bundle_path}" APPEND
        COMMAND "${build_python}" "${depfile_normalizer}"
            "${kid_bundle_dir}/bundle.d"
        DEPENDS "${depfile_normalizer}"
        VERBATIM)
endif()
if(NOT EXISTS "${kid_embed_source}")
    message(FATAL_ERROR
        "ESP-GSP did not generate the expected embed source: "
        "${kid_embed_source}")
endif()
set_source_files_properties("${kid_embed_source}"
    PROPERTIES HEADER_FILE_ONLY TRUE)

partition_table_get_partition_info(kid_ui_apps_size
    "--partition-name ui_apps" "size")
if(NOT kid_ui_apps_size)
    message(FATAL_ERROR "The ui_apps partition is missing from partitions.csv")
endif()
idf_build_get_property(build_python PYTHON)
set(kid_ui_apps_image "${CMAKE_BINARY_DIR}/ui_apps.bin")
set(kid_ui_apps_packer "${kid_mosaico_tools}/pack_gsp_partition.py")
add_custom_command(
    OUTPUT "${kid_ui_apps_image}"
    COMMAND "${build_python}" "${kid_ui_apps_packer}"
        --bundle "${kid_bundle_path}"
        --output "${kid_ui_apps_image}"
        --max-size "${kid_ui_apps_size}"
    DEPENDS "${kid_bundle_path}" "${kid_ui_apps_packer}"
    COMMENT "Packing deployable GSPB into ui_apps.bin"
    VERBATIM)
add_custom_target(kid-ui-apps-image ALL DEPENDS "${kid_ui_apps_image}")
set_property(GLOBAL PROPERTY MOSAICO_SYSTEM_UPDATE_UI_APPS_IMAGE
    "${kid_ui_apps_image}")
set_property(GLOBAL PROPERTY MOSAICO_SYSTEM_UPDATE_UI_APPS_TARGET
    kid-ui-apps-image)
