# tools/wifi/imagelink — PC side of the IPRO6M EVK image link

Stands in for either board of [`apps/platform/ipro6m_evk_imagelink`](../../../apps/platform/ipro6m_evk_imagelink/README.md)
(tracker/ipro6#76). Standard-library Python 3. The datagram format and reassembly rules in
`linkproto.py` are the firmware's (`src/link_proto.c`).

| Command | Stands in for | Board side |
|---|---|---|
| `imagelink.py recv [--save DIR] [--seconds N]` | the receiver: checks every JPEG, prints fps / size / losses once a second, saves frames | camera board: `link tx lan <this PC's address>` |
| `imagelink.py recv --hello 192.168.4.1` | the receiver, with this PC joined to the camera's soft-AP `IPRO6M-LINK` | camera board: `link tx` |
| `imagelink.py send --to <board> --dir DIR [--fps 30]` | the camera: replays saved `.jpg` frames in a loop | receiver board: `link rx lan` (prints its address) |

The `lan` modes need `LINK_LAN_SSID` / `LINK_LAN_PSK` in the app's `link_local_config.h`. The app's
README explains how to set them.

## Steps

1. Camera board → PC, on a shared network:

   ```bash
   python3 tools/wifi/imagelink/imagelink.py recv --save frames --keep 20 --seconds 70
   ```

   Then on the camera board's console: `link preview 0` (if it has no LCD) and
   `link tx lan <this PC's address>`. You should see one line a second, then a total:

   ```
     30.1 s  from 192.168.1.50   30.0 fps    9.4 KB  lost 17  late 0  bad 0  not JPEG 0
   total: 1752 frames in 70.0 s (25.0 fps), 1752 valid JPEG, avg 8.3 KB, lost 34 (of 1786), late 0, dup 0, bad 0, saved 20 to frames
   ```

   The exit code is 0 when frames arrived and every one is a valid JPEG.

2. PC → receiver board: `link rx lan` on the board, then

   ```bash
   python3 tools/wifi/imagelink/imagelink.py send --to <board address> --dir frames --seconds 30
   ```

   The board's LCD shows the replayed frames and the PC prints `sent <n> frames in <t> s (<fps> fps)`.
   The EVK camera stores its frames upside down (`EVK_CAM_DEFAULT_VFLIP`) and says so in each header;
   `send` sets the same flag, unless you give `--no-vflip` for upright pictures.

## Tests

```bash
python3 -m unittest discover -s tools/wifi/imagelink/tests
```

You should see `OK` (10 tests: header bytes against the firmware layout, fragment counts, reassembly
in order, out of order, with duplicates, loss, late datagrams, id wrap, sender restart, restart in the
middle of a frame, hello).
