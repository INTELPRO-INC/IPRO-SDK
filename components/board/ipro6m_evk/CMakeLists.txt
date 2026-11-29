# IPRO6M EVK V1.0 board library: ILI9341 panel + row-compositing gfx, keys, LED and eFuse info
# (always), OV5640 camera on DVP2 (CONFIG_IPRO6M_EVK_CAMERA), the `evk` shell command
# (CONFIG_IPRO6M_EVK_SHELL). The C API follows components/board/ipro7ai_evk.
#
# The shell command lives only in its FSymTab section and is never referenced, so the archive is
# force-linked whole when it is on.

if(NOT CONFIG_IPRO6)
    message(FATAL_ERROR "components/board/ipro6m_evk is the IPRO6M EVK library: it needs CONFIG_IPRO6=y")
endif()

__generate_library()

__component_add_include_dirs(include)

__component_add_sources(src/evk.c)
__component_add_sources(src/ili9341.c)
__component_add_sources(src/font5x7.c)
__component_add_sources(src/evk_gfx.c)
__component_add_sources(src/evk_keys.c)
__component_add_sources(src/evk_led.c)
__component_add_sources(src/evk_info.c)

if(CONFIG_IPRO6M_EVK_CAMERA)
    if(NOT CONFIG_COMPONENTS_SENSOR_ENABLE)
        message(FATAL_ERROR "CONFIG_IPRO6M_EVK_CAMERA needs CONFIG_COMPONENTS_SENSOR_ENABLE=y (it builds bsp/hal/src/hal_cam.c)")
    endif()
    __component_add_sources(src/evk_cam.c)
endif()

if(CONFIG_IPRO6M_EVK_JPEG)
    __component_add_sources(src/evk_jpeg.c)
endif()

if(CONFIG_IPRO6M_EVK_SHELL)
    if(NOT CONFIG_SHELL)
        message(FATAL_ERROR "CONFIG_IPRO6M_EVK_SHELL needs CONFIG_SHELL=y")
    endif()
    __component_add_sources(src/evk_shell.c)
    # SHELL_CMD_EXPORT_ALIAS casts int(*)(int,char**) to the shell's generic syscall_func.
    set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/src/evk_shell.c
        PROPERTIES COMPILE_OPTIONS -Wno-cast-function-type)
    __component_whole_archive()
endif()
