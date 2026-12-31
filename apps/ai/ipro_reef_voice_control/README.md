# ipro_reef_voice_control

Voice control on the IPRO7AI Reef, entirely on the board: no network, no cloud. Say the wake
word, say a command in Mandarin, and the application gets the command with its arguments.

This is the example to start your own product from. It is small on purpose: the "product" is a
fan, and the fan is the Reef's RGB LED.

| You say | The application gets | The LED |
|---|---|---|
| IPRO7 (the wake word) | `on_wake()` | cyan, following your voice |
| 開電扇 | `fan_power(action=on)` | green |
| 風速三段 | `fan_speed(speed=3)` | green, brighter with the speed |
| 三十分鐘後關電扇 | `fan_timer(minutes=30)` | unchanged; off after 30 minutes |
| 風速三段然後定時半小時 | `fan_speed(speed=3)` then `fan_timer(minutes=30)` | |
| 關電扇 | `fan_power(action=off)` | dark |
| 今天天氣如何 (not a command) | `on_no_command()` | two red blinks |

## How it works

```
PDM microphone -> log-mel -> wake-word model (NPU)            model/kws.inm
                          -> acoustic model (NPU) -> syllables model/asr.inm + commands_lm.slz
syllables -> command model -> commands with arguments         model/commands.iplz
commands -> app_commands.c                                    your code
```

| Path | What it is | Do you edit it? |
|---|---|---|
| `main.c` | start-up; the pipeline's callbacks drive the LED | yes |
| `app_commands.c` | one handler per command | **yes: this is your product** |
| `app_led.c` | the LED feedback | yes |
| `model/` | the four model files and their two parameter headers | replace with your own |
| `voice/voice.h` | the pipeline's API: `voice_init()` and the callbacks | no |
| `voice/` | the pipeline | no |

The command model runs on `components/ipro_llm`.

## Build and flash

In IPRO Workbench select the application and press Build (on Windows this is the way to build),
or on macOS / Linux:

```bash
make -C apps/ai/ipro_reef_voice_control
```

The image with its four models is about 1.2 MB, so it needs the Reef's 2 MB flash and its own
partition table:

```bash
TOOL=<IntelProCube dir>/ipro_iot_tool_macos
$TOOL --chipname ipro7 --chip-variant IPRO7AI --port <download UART> --baudrate 921600 \
    --skip-ota --pt apps/ai/ipro_reef_voice_control/partition_cfg_2M_voice_control.toml \
    --firmware apps/ai/ipro_reef_voice_control/build/build_out/ipro_reef_voice_control_IPRO7.bin
```

The tool exits 0 even when it fails; look for `[All Success]`.

At boot the console (115200 baud) ends with these lines (the model lines between them are left out):

```
[CMD] ready: 3 tools: fan_power fan_speed fan_timer
[ASR] ready: say the wake word, or hold SW4 and speak
[APP] ready, try: voice help
```

## Try it

1. Say **IPRO7**. The LED turns cyan.
2. Say **開電扇**. The console prints what was heard (`[ASR] ... "kai dian shan"`), what was
   understood (`[CMD] "kai dian shan" -> fan_power(action=on)`) and what the handler did
   (`[FAN] on`), and the LED turns green.

Instead of the wake word you can hold **SW4** while you speak.

Shell commands:

| Command | What it does |
|---|---|
| `voice listen` | record one request now, as after the wake word |
| `voice say <syllables>` | run the command model on typed syllables: `voice say feng su san duan` |
| `voice stat` | timings of the last request and the wake-word counters |
| `voice kws on` / `off` | print the wake-word scores near the threshold |

`voice say` needs no microphone, which makes it the quickest check of a new command model.
Syllables are pinyin without tones, separated by spaces.

## Test on the PC

`test_host/run.sh` runs syllables through the command model in `model/` and into the handlers of
`app_commands.c`, with no board. Run it after you change the command set or a handler, and replace
the cases in `test_host/commands_host.c` with your own commands:

```bash
sh apps/ai/ipro_reef_voice_control/test_host/run.sh
```

It ends with `ALL TESTS PASSED`. It needs `sh`, Python 3 and a C compiler. On Windows run it in
WSL (Ubuntu, `sudo apt install -y gcc python3`), from the SDK root under `/mnt/c/...`.

## Use your own models

All four model files come from the **IPRO7AI Voice Training Kit** (three Colab notebooks). Train
only what you want to change; the other files stay.

| To change | Notebook | Copy into `model/` |
|---|---|---|
| the commands | `03_command_set` | `commands.iplz`, `commands_lm.slz` |
| the wake word | `01_wake_word` | `kws.inm`, `kws_model_params.h` |
| recognition of your users' voices | `02_speech_recognition` | `asr.inm`, `asr_model_params.h` |

The wake-word and acoustic notebooks give `.tflite` files. Convert each one with IPRO AI Studio
before copying it:

```bash
python3 -m ipro_ai convert kws.tflite -o kws.inm
python3 -m ipro_ai convert asr.tflite -o asr.inm
```

Then rebuild and flash. The build picks up a changed model file by itself.

### New commands, step by step

1. Write the command-set YAML (start from `examples/minimal_fan.yaml` in the kit) and run
   notebook `03_command_set`. It ends with `commands.zip`.
2. Copy `commands.iplz` and `commands_lm.slz` from the zip into `model/`.
3. In `app_commands.c`, write one handler per tool of your YAML and list them in `COMMANDS`:

   ```c
   /* YAML:  - name: light        params: { room: {values: [living, bedroom]}, level: {int: [0, 100]} } */
   static void light(const voice_command_t *cmd)
   {
       const voice_arg_t *room = arg(cmd, "room");      /* room->word is "living" or "bedroom" */
       const voice_arg_t *level = arg(cmd, "level");    /* level->value is 0..100 */
       ...
   }

   static const struct { ... } COMMANDS[] = {
       {"light", light},
   };
   ```

   An argument the user did not say is not in the list, so check `arg()` for NULL. A number
   outside the range of the YAML arrives with `out_of_range` set: tell the user, do not act.
4. Build, flash, and check with `voice say` before you speak to it. At boot the `[CMD] ready`
   line lists the tools the model knows; a tool with no handler prints
   `no handler for "<tool>"` when it is called.

## Tuning

| Symptom | Where to look |
|---|---|
| wakes by itself | raise `KWS_THRESHOLD` in `model/kws_model_params.h`; watch `voice kws on` |
| does not wake | lower `KWS_THRESHOLD`; if scores stay low, train the wake word with more of your users |
| request cut short or ends late | `END_SILENCE`, `ONSET_WAIT_MS` at the top of `voice/voice_asr.c` |
| quiet speech ignored | `MIN_PEAK`, `KWS_MIN_PEAK`, the microphone gain in `voice_init()` |
| syllables right, command wrong | add those sentences to the YAML and train again |
| syllables wrong | fine-tune the acoustic model on recordings of your users (notebook 02) |

## The full demo (firmware image)

The SDK package also carries the complete voice panel demo as a ready-made image in
`demo_firmware/`: a coffee machine, an elevator and a home hub on the Reef's LCD (Waveshare
3.5inch RPi LCD (G) on the 40-pin header), with spoken replies on the speaker. It shows what the
same pipeline does with a larger command set. Flash it the same way, with its own partition table:

```bash
$TOOL --chipname ipro7 --chip-variant IPRO7AI --port <download UART> --baudrate 921600 \
    --skip-ota --pt apps/ai/ipro_reef_voice_control/demo_firmware/partition_cfg_2M_voice_panel.toml \
    --firmware apps/ai/ipro_reef_voice_control/demo_firmware/ipro_reef_voice_panel_IPRO7.bin
```

## Hardware

| Part | Pins |
|---|---|
| PDM microphone (on board) | GPIO16 / 17 |
| RGB LED (LED1, WS2812) | GPIO24 |
| SW4 (push to talk) | GPIO27 |

## Memory

PSRAM is required (`CONFIG_USE_PSRAM=y`): the command model is unpacked into it at start-up, and
the NPU's working buffers live there.
