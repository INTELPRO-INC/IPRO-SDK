# IPRO NOW: connectionless data link between IPRO6 boards over Wi-Fi (see README.md)
#
#   include/          public API (ipro_now.h)
#   src/ipro_now_frame.c   protocol core: frames, peers, duplicates, channel choice (host-tested)
#   src/ipro_now.c         on the Wi-Fi stack: remain-on-channel, raw frames, receiver gain
#   src/ipro_now_shell.c   `inow` shell command (CONFIG_IPRO_NOW_SHELL)
#   test_host/             host tests: sh components/wireless/ipro_now/test_host/run.sh
#
# Per-app .config files do not resolve Kconfig `depends on`, so the prerequisites are checked here.

__component_add_include_dirs(include)

if(NOT CONFIG_COMPONENTS_IPRO_NOW_ENABLE)
    return()
endif()

if(NOT CONFIG_IPRO6 OR NOT CONFIG_WIFI6)
    message(FATAL_ERROR "CONFIG_COMPONENTS_IPRO_NOW_ENABLE needs CONFIG_IPRO6=y and CONFIG_WIFI6=y")
endif()
if(NOT CONFIG_FREERTOS)
    message(FATAL_ERROR "CONFIG_COMPONENTS_IPRO_NOW_ENABLE needs FreeRTOS")
endif()
if(CONFIG_PHY_LPFW)
    # the channel width (phy_set_narrowband) is in the normal PHY, phy.c, not in phy_lp.c
    message(FATAL_ERROR "CONFIG_COMPONENTS_IPRO_NOW_ENABLE needs the normal PHY (CONFIG_PHY_LPFW off)")
endif()
if(NOT CONFIG_WIFI_RAW_LONG_CNT OR NOT CONFIG_WIFI_RAW_TXFRAME_CNT)
    message(WARNING "IPRO NOW: set CONFIG_WIFI_RAW_LONG_CNT (frames in flight, e.g. 4) and "
                    "CONFIG_WIFI_RAW_TXFRAME_CNT (e.g. 6); without them one frame is in flight at a time")
endif()

__generate_library()

__component_add_private_compile_options(-Wall -Wextra -Wno-cast-function-type) # the shell export macro casts

__component_add_private_include_dirs(src)
__component_add_sources(src/ipro_now_frame.c)
__component_add_sources(src/ipro_now.c)
if(CONFIG_IPRO_NOW_SHELL)
    __component_add_sources(src/ipro_now_shell.c)
    # nothing calls the shell command: keep the linker from dropping it with the rest of the archive
    __component_whole_archive()
endif()
