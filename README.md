# RP2040-Zero Sky Portal

A DIY Skylanders Portal of Power emulator for the Waveshare RP2040-Zero. No screen, extra buttons or wiring: just the board and a USB cable.

## Features

- Appears to the game as a wired Portal of Power (USB ID `1430:0150`)
- Built-in 1.5 MB drive for your figure files (up to 200)
- Swap Force swappers (top and bottom together)
- One magic item or adventure pack alongside your character
- Game progress is saved back into the figure file
- Controlled with the BOOT button, with LED colour feedback

## Compatibility

| Setup | Status |
|---|---|
| RPCS3 on Windows, Skylanders SWAP Force | Working |
| Other games, Dolphin, Cemu, Linux | Untested |
| Real PS3, Wii, Wii U | Untested |
| Xbox 360 | Not supported |

## Flashing

1. Get `zero_portal.uf2` from the Releases page, or build it (see below).
2. Hold **BOOT** while plugging in the board.
3. Drag the UF2 onto the `RPI-RP2` drive.

## Adding figures

1. Hold **BOOT** for 3 seconds until the LED turns white, then let go.
2. Copy your figure files into the top folder of the `SKYLANDERS` drive. They must be raw 1024-byte dumps ending in `.bin`, `.sky`, `.dmp` or `.dump`.
3. Eject the drive. The board restarts as a portal.

Figures are ordered by filename, so number them (`01 ...`, `02 ...`). For a swapper, put the two halves next to each other (`03a bottom.bin`, `03b top.bin`). Items are recognised by their ID.

Back up the drive regularly, because your progress lives in those files.

## Controls

| BOOT button | Action |
|---|---|
| Tap | Next character |
| Double tap | Previous character |
| Triple tap | Next item, then none |
| Hold 1–3 s, release | Lift character off / put back |
| Hold 3 s, release | Drive mode |

A white flash means the item changed. A red flash means there are no items on the drive. With an empty drive, the board offers two blank test figures.

## RPCS3 setup (Windows)

1. Open [Zadig](https://zadig.akeo.ie/) and tick **Options > List All Devices**.
2. Select the portal (**Spyro Porta**), and check that the ID is `1430 0150`.
3. Install the **WinUSB** driver. Do not change any other device.
4. Plug in the board, then start the game.

To undo this, uninstall the device in Device Manager and replug it.

## Troubleshooting

- In `RPCS3.log`, `Found device: Skylanders Portal` means your board is in use. `Emulating device: Skylanders Portal` means RPCS3 is using its own empty portal.
- To log what the game sends, set this in the RPCS3 config, then remove it afterwards:

  ```yaml
  Log:
    sys_usbd: Trace
  ```

## Building

You need CMake, the Arm GNU toolchain (`arm-none-eabi-gcc`) and the [Pico SDK](https://github.com/raspberrypi/pico-sdk) (tested with 2.1.1).

```sh
git clone -b 2.1.1 https://github.com/raspberrypi/pico-sdk
git -C pico-sdk submodule update --init lib/tinyusb
export PICO_SDK_PATH="$PWD/pico-sdk"

cd rp2040-sky-portal
cmake -B build
cmake --build build
```

The firmware is written to `build/portal.uf2`.

## Project layout

| File | Contents |
|---|---|
| `main.c` | Portal protocol, figure handling, button, LED, USB descriptors |
| `disk.c`, `disk.h` | FAT12 drive in flash and figure file scanning |
| `ws2812.pio` | Driver for the onboard RGB LED |
| `tusb_config.h` | TinyUSB settings |
| `tools/test_portal.py` | Simple PC test that reads the figure IDs on the portal |

The test script needs `pip install -r tools/requirements.txt` and the default Windows HID driver, so it will not work while WinUSB is installed.

## How it works

The game sends one-letter commands (`R` reset, `A` activate, `Q` read block, `W` write block). The board replies, and otherwise sends a status report listing which figures are on the portal. The flash holds the firmware in the first 512 KB and the figure drive in the remaining 1.5 MB.

## Contributing

Issues and pull requests are welcome. Please say which game, console or emulator and OS you tested with. **Never upload figure dumps, game files or keys.**

Ideas: a PC control page for choosing tops, bottoms and items; two-player support; testing on real consoles.

## Credits

- [KAOS](https://github.com/NicoAICP/KAOS) by NicoAICP, for the USB descriptors
- [Dolphin](https://github.com/dolphin-emu/dolphin) and [RPCS3](https://github.com/RPCS3/rpcs3), for the portal protocol and figure format
- [Pico SDK](https://github.com/raspberrypi/pico-sdk) and [TinyUSB](https://github.com/hathach/tinyusb)

## Disclaimer

This is an unofficial hobby project, not affiliated with or endorsed by Activision. Skylanders is a trademark of its owner. No game data or figure dumps are included. Use dumps of figures you own.
