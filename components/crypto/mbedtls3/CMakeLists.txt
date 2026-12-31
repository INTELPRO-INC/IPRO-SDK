# mbedtls 3.6 LTS (CONFIG_MBEDTLS_V3): the PSA apps, and with
# CONFIG_MBEDTLS_V3_TLS the TLS clients that need 3.x (the Tuya cloud
# builds). Whoever selects it gives mbedtls3_config.h on the include path. Our code is CMakeLists.txt,
# port/ and UPSTREAM.md; mbedtls/ is a verbatim upstream subset.
__generate_library()

__component_add_include_dirs(mbedtls/include)
__component_add_private_include_dirs(mbedtls/library)
__component_add_compile_definitions(
    MBEDTLS_CONFIG_FILE=\"mbedtls3_config.h\")

# The crypto library/*.c, never the host-only files; TLS and X.509 only
# with CONFIG_MBEDTLS_V3_TLS. The config selects what each file compiles to.
file(GLOB MBEDTLS3_SRCS ${CMAKE_CURRENT_SOURCE_DIR}/mbedtls/library/*.c)
if(CONFIG_MBEDTLS_V3_TLS)
    list(FILTER MBEDTLS3_SRCS EXCLUDE REGEX
        "/(mps_[^/]*|pkcs7|entropy_poll|net_sockets|timing)\\.c$")
else()
    list(FILTER MBEDTLS3_SRCS EXCLUDE REGEX
        "/(ssl_[^/]*|x509[^/]*|mps_[^/]*|debug|pkcs7|entropy_poll|net_sockets|timing)\\.c$")
endif()
__component_add_sources(${MBEDTLS3_SRCS} port/entropy_hw_poll.c)
