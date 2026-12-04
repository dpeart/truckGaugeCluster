# Shared build recipe for one gauge variant. A components/gauge_variantN/CMakeLists.txt
# sets GAUGE_VARIANT_ID and includes this file.
#
# Every variant's EEZ output defines the same global names (objects, ui_init,
# ui_font_*, styles ...). To link all five into one image, the variant is
# compiled as its own library, which a post-build step turns into a single
# relocatable object where every symbol is local except g_gauge_variant_N.
# The shared firmware reaches the variant only through that descriptor.

get_filename_component(_main_src "${CMAKE_CURRENT_LIST_DIR}/../main/src" ABSOLUTE)
set(_vdir "${_main_src}/smallGauge${GAUGE_VARIANT_ID}")

# EEZ regenerates ui/; pick up whatever it produced. CONFIGURE_DEPENDS re-runs
# CMake when files are added or removed (not allowed in IDF's early script pass).
if(CMAKE_SCRIPT_MODE_FILE)
    file(GLOB _ui_srcs "${_vdir}/ui/*.c")
else()
    file(GLOB _ui_srcs CONFIGURE_DEPENDS "${_vdir}/ui/*.c")
endif()

idf_component_register(
    SRCS
        "${_vdir}/updateUI.c"
        "${_vdir}/small_gauge.cpp"
        "${_main_src}/variant/gauge_variant_def.c"
        ${_ui_srcs}
    PRIV_INCLUDE_DIRS
        "${_vdir}"
        "${_vdir}/ui"
        "${_main_src}/variant"
    PRIV_REQUIRES lvgl vehicle_protocol gauge_core esp_timer log
)

target_compile_definitions(${COMPONENT_LIB} PRIVATE GAUGE_VARIANT_ID=${GAUGE_VARIANT_ID})

set(_lib "$<TARGET_FILE:${COMPONENT_LIB}>")
set(_merged "${CMAKE_CURRENT_BINARY_DIR}/gauge_variant${GAUGE_VARIANT_ID}_merged.o")
add_custom_command(TARGET ${COMPONENT_LIB} POST_BUILD
    COMMAND ${CMAKE_C_COMPILER} -r -nostdlib -Wl,--unique
            -Wl,--whole-archive ${_lib} -Wl,--no-whole-archive -o ${_merged}
    COMMAND ${CMAKE_OBJCOPY} --keep-global-symbol=g_gauge_variant_${GAUGE_VARIANT_ID} ${_merged}
    COMMAND ${CMAKE_COMMAND} -E rm -f ${_lib}
    COMMAND ${CMAKE_AR} rcs ${_lib} ${_merged}
    COMMENT "Gauge variant ${GAUGE_VARIANT_ID}: hiding all symbols but g_gauge_variant_${GAUGE_VARIANT_ID}"
    VERBATIM
)
