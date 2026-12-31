/*
 * voice_blobs.S - link the four model files of model/ into the image.
 *
 *   kws.inm           wake-word model       read in place by the NPU runtime
 *   asr.inm           acoustic model        read in place by the NPU runtime
 *   commands_lm.slz   syllable language model of the command set, unpacked at start-up
 *   commands.iplz     command model, unpacked into PSRAM at start-up
 *
 * To use your own models, replace the files in model/ and rebuild (README.md).
 */

    .section .rodata.kws_inm, "a", @progbits
    .balign 16
    .global g_kws_inm
g_kws_inm:
    .incbin "kws.inm"
    .global g_kws_inm_end
g_kws_inm_end:

    .section .rodata.asr_inm, "a", @progbits
    .balign 16
    .global g_asr_inm
g_asr_inm:
    .incbin "asr.inm"
    .global g_asr_inm_end
g_asr_inm_end:

    .section .rodata.asr_lm, "a", @progbits
    .balign 4
    .global g_asr_lm
g_asr_lm:
    .incbin "commands_lm.slz"
    .global g_asr_lm_end
g_asr_lm_end:

    .section .rodata.llm_blob, "a", @progbits
    .balign 16
    .global g_llm_blob
g_llm_blob:
    .incbin "commands.iplz"
    .global g_llm_blob_end
g_llm_blob_end:
