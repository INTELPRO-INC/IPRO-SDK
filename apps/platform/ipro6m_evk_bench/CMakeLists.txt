# IPRO6M EVK Wi-Fi performance and power measurement firmware.
# PC side: tools/ipro6m_evk_bench (iperf runs, power analyser capture, results table).
set(CONFIG_USE_GENERATED_LINKER_SCRIPT ON)

__component_add_include_dirs(.)
__component_add_include_dirs(src)

target_compile_options(app PRIVATE -Werror)

target_sources(app PRIVATE
    src/bench_parse.c
    src/bench_wifi.c
    src/bench_pwr.c
    src/bench_cmd.c
    wl_board_cfg.c
)

# ipro6_demo's low-power framework: DTIM standby (FreeRTOS tickless idle, PDS between beacons while
# the lp_fw Stage-1 image follows them), timer PDS and HBN. Same set as ipro6_tls_upload_bench.
set(LP_DEMO_DIR ${IPRO_SDK_BASE}/apps/platform/ipro6_demo/demo/soc/lowpower)
__component_add_include_dirs(${LP_DEMO_DIR})
target_sources(app PRIVATE
    ${LP_DEMO_DIR}/lp_demo.c
    ${LP_DEMO_DIR}/lp_demo_cli.c
    ${LP_DEMO_DIR}/lp_tcpdtim.c
    ${LP_DEMO_DIR}/lp_tickless.c
)

# lp_fw Stage-1 image, as in apps/platform/ipro6_demo/CMakeLists.txt: always re-enter the sub-make
# (it tracks its own sources), then embed the bin with .incbin. Without the lp_fw sources the
# prebuilt image is used.
set(LPFW_DIR ${CMAKE_SOURCE_DIR}/apps/platform/ipro6_lpfw)
if(EXISTS ${LPFW_DIR}/Makefile)
    set(LPFW_BIN ${LPFW_DIR}/build/ipro6_lpfw.bin)
    add_custom_target(bench_lpfw_image ALL
        COMMAND make -C ${LPFW_DIR} CROSS=${CROSS_COMPILE} LP_AGGRESSIVE=
        BYPRODUCTS ${LPFW_BIN}
        COMMENT "Building lp_fw Stage-1 image -> ${LPFW_BIN}"
        VERBATIM
    )
else()
    set(LPFW_BIN ${CMAKE_SOURCE_DIR}/bsp/hal/lp_framework/ipro6/prebuilt/ipro6_lpfw.bin)
endif()
set(LPFW_BLOB_S ${CMAKE_CURRENT_BINARY_DIR}/lpfw_blob.S)
configure_file(${LP_DEMO_DIR}/lpfw_blob.S.in ${LPFW_BLOB_S} @ONLY)
add_library(lpfw_blob STATIC ${LPFW_BLOB_S})
set_source_files_properties(${LPFW_BLOB_S} PROPERTIES OBJECT_DEPENDS "${LPFW_BIN}")
if(TARGET bench_lpfw_image)
    add_dependencies(lpfw_blob bench_lpfw_image)
endif()
set_property(GLOBAL APPEND PROPERTY SDK_LIBS lpfw_blob)
set_property(GLOBAL APPEND PROPERTY SDK_WHOLE_ARCHIVE_LIBS lpfw_blob)

set_property(GLOBAL APPEND PROPERTY SDK_LIBS app)
set_property(GLOBAL APPEND PROPERTY SDK_WHOLE_ARCHIVE_LIBS app)

__set_main_file(main.c)
setup_project(ipro6m_evk_bench)
