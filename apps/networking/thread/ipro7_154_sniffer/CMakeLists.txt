# IPRO7 802.15.4 sniffer: promiscuous radio, frames as binary records on the console UART.
# Bare MAC driver (no OpenThread).

__component_add_include_dirs(.)
__component_add_include_dirs(./src)

target_sources(app PRIVATE
    src/sniffer.c
    src/sniffer_proto.c
)

target_compile_options(app PRIVATE -Werror)

# the shell command table needs the app archive linked whole
set_property(GLOBAL APPEND PROPERTY SDK_LIBS app)
set_property(GLOBAL APPEND PROPERTY SDK_WHOLE_ARCHIVE_LIBS app)
__set_main_file(main.c)
setup_project(ipro7_154_sniffer)
