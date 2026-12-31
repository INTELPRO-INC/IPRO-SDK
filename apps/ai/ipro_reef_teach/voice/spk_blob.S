/*
 * spk_blob.S - the voiceprint model (model/model_b.spkb) linked into the firmware
 * (REEF_VOICE_BUILTIN). voice/spk_model.c reads it in place over XIP.
 */

    .section .rodata.spk_model_blob, "a", @progbits
    .balign 64
    .global g_spk_model_blob
g_spk_model_blob:
    .incbin "model_b.spkb"
    .global g_spk_model_blob_end
g_spk_model_blob_end:
