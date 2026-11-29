# IPRO6M EVK image link: camera -> JPEG -> UDP over Wi-Fi -> band decode -> LCD (tracker/ipro6#76).
set(CONFIG_USE_GENERATED_LINKER_SCRIPT ON)

__component_add_include_dirs(.)
__component_add_include_dirs(src)

target_compile_options(app PRIVATE -Werror)

# LAN settings for development (`link rx lan`, `link tx lan <ip>`) live in the gitignored
# link_local_config.h; the board-to-board link needs none.
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/link_local_config.h)
    target_compile_definitions(app PRIVATE LINK_HAVE_LOCAL_CONFIG=1)
endif()

target_sources(app PRIVATE
    src/link_proto.c
    src/link_wifi.c
    src/link_common.c
    src/link_recv.c
    src/link_cam.c
    src/link_now.c
    src/link_now_rx.c
    src/link_pair.c
    src/link_pair_store.c
    src/link_rate.c
    src/link_app.c
    src/now_probe.c
    wl_board_cfg.c
)

set_property(GLOBAL APPEND PROPERTY SDK_LIBS app)
set_property(GLOBAL APPEND PROPERTY SDK_WHOLE_ARCHIVE_LIBS app)

__set_main_file(main.c)
setup_project(ipro6m_evk_imagelink)
