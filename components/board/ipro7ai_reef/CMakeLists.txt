# IPRO7AI Reef board library: the standard LCD (Waveshare 3.5inch RPi LCD (G), ST7796S on SPI0),
# its XPT2046 touch, the WS2812 that shares SPI0 (always), LVGL glue (CONFIG_REEF_LVGL), shell
# commands (CONFIG_REEF_SHELL).
#
# The shell commands live only in their FSymTab section and are never referenced, so the archive
# is force-linked whole when they are on.

if(NOT CONFIG_IPRO7AI_REEF)
    message(FATAL_ERROR "CONFIG_COMPONENTS_IPRO7AI_REEF_ENABLE needs CONFIG_IPRO7AI_REEF=y (the Reef board header)")
endif()

__generate_library()

__component_add_include_dirs(include)

__component_add_sources(src/reef_lcd.c)
__component_add_sources(src/reef_touch.c)
__component_add_sources(src/reef_touch_gesture.c)
__component_add_sources(src/reef_rgb.c)

if(CONFIG_REEF_LVGL)
    if(NOT CONFIG_COMPONENTS_LVGL_ENABLE)
        message(FATAL_ERROR "CONFIG_REEF_LVGL needs CONFIG_COMPONENTS_LVGL_ENABLE=y")
    endif()
    __component_add_sources(src/reef_lvgl.c)
endif()

if(CONFIG_REEF_SHELL)
    # SHELL_CMD_EXPORT_ALIAS casts int(*)(int,char**) to the shell's generic syscall_func; that is
    # the shell's contract.
    foreach(src reef_lcd.c reef_touch.c reef_rgb.c reef_lvgl.c)
        set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/src/${src}
            PROPERTIES COMPILE_OPTIONS -Wno-cast-function-type)
    endforeach()
    __component_whole_archive()
endif()
