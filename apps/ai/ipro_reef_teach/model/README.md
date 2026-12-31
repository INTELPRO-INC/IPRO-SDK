# Voiceprint model

`model_b.spkb` is the voiceprint model for the voice mode of the Teach firmware
(`apps/ai/ipro_reef_teach`).

| | |
|---|---|
| Name in the blob | `b3-e12` |
| Size | 437,200 B |
| CRC-32 (what the board and IPRO AI Studio report) | `db073b9e` |
| SHA-256 | `3d1937399e6aa3a4a1df4e4356a994c6d023885f7c0e26d41b69328ffcbf2b9b` |
| Format | SPKB: `.inm` trunk for the NPU (16 of 16 layers), float16 head, quantisation parameters, CRC (`spkb_hdr_t` in `../src/spk_model.c`) |
| Voiceprint | 192 values (`CONFIG_AI_SPK_EMBEDDING_DIM=192`) |

It is linked into the firmware (`../voice/spk_blob.S`, since 2026-12-01): building
and flashing `ipro_reef_teach` is all it takes, and replacing this file and
rebuilding is how the model is changed. It has no mfg slot any more, so it is
not flashed with `--mfg` and cannot be deployed over USB.
