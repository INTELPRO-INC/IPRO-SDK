# IPRO7AI Reef voice control example: wake word + speech recognition + command
# model on the board. The four model files in model/ come from the IPRO7AI
# Voice Training Kit; replace them and rebuild to use your own (README.md).

__component_add_include_dirs(.)
__component_add_include_dirs(voice)
__component_add_include_dirs(model)      # kws_model_params.h, asr_model_params.h

target_compile_options(app PRIVATE -Werror)

target_sources(app PRIVATE
    app_commands.c
    app_led.c
    voice/voice_asr.c
    voice/voice_llm.c
    voice/voice_command.c
    voice/voice_cli.c
    voice/voice_blobs.S
    voice/asr_fbank.c
    voice/asr_ctc.c
    voice/kws.c
    voice/xz_unpack.c
    # The Reef's WS2812 driver, shared with the out-of-box demo.
    ${CMAKE_SOURCE_DIR}/apps/platform/ipro7ai_reef_demo/src/rgb_led.c
)

# .incbin finds the models through the include path; rebuild when one changes.
set(MODEL_DIR ${CMAKE_CURRENT_SOURCE_DIR}/model)
set_property(SOURCE voice/voice_blobs.S TARGET_DIRECTORY app
             APPEND PROPERTY COMPILE_OPTIONS -I${MODEL_DIR})
set_property(SOURCE voice/voice_blobs.S TARGET_DIRECTORY app APPEND PROPERTY OBJECT_DEPENDS
             "${MODEL_DIR}/kws.inm;${MODEL_DIR}/asr.inm;${MODEL_DIR}/commands_lm.slz;${MODEL_DIR}/commands.iplz")

target_include_directories(app PRIVATE
    ${CMAKE_SOURCE_DIR}/bsp/hal/inc
    ${CMAKE_SOURCE_DIR}/apps/platform/ipro7ai_reef_demo/src
    ${CMAKE_SOURCE_DIR}/components/ai/src/core/include
    ${CMAKE_SOURCE_DIR}/components/ai/src/inst/include
    ${CMAKE_SOURCE_DIR}/components/ai/runtime/include
)

set_property(GLOBAL APPEND PROPERTY SDK_LIBS app)
set_property(GLOBAL APPEND PROPERTY SDK_WHOLE_ARCHIVE_LIBS app)
__set_main_file(main.c)
setup_project(ipro_reef_voice_control)
