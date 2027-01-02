# mgs.core

Metal Gear Solid, this decompilation on [psyz](https://github.com/esp-cpp/psyz), as an
[emulator SDK](https://github.com/esp-cpp/emu-sdk) core: one file, `mgs.core`, which a firmware loads from the SD
card. The same source is for both boards:

| | [tab5-emu](https://github.com/esp-cpp/tab5-emu) (ESP32-P4) | [esp-box-emu](https://github.com/esp-cpp/esp-box-emu) (ESP32-S3) |
|---|---|---|
| Memory | 6 MB lent by the firmware, and what it needs of 32 MB | 4 MB lent, and most of the 4 MB beside it |
| Textures while drawing | unpacked copies, a byte a texel | copies as in VRAM (`FRONT_PACKED`) |
| Drawing loops | C | assembler for the S3, in internal RAM |
| In internal RAM | the tasks' control blocks | also 43 KB of code: drawing, 3D maths, sound |
| Colours for the display | vector unit | the CPU |
| Read ahead of the disc | 384 KB | 128 KB |
| L2 / R2, the item and weapon windows | on its pads | SELECT held, and left / right |
| Save states | yes | yes |

The game's own saves (Mei Ling, 140.96 on the codec) work on both.

**Save states** are the memory of the running program, so they load only in the program that wrote them. The same
sources give the same `mgs.core`, wherever it is built: states stay good until the code, the tools or the settings
change.

## Building

```sh
cmake -S sdk -B build-sdk -G Ninja -DEMU_SDK_DIR=<emu-sdk> -DEMU_SDK_ESPP_DIR=<espp> \
      -DCMAKE_TOOLCHAIN_FILE=<emu-sdk>/cmake/toolchain-esp32p4.cmake   # or -esp32s3
cmake --build build-sdk        # -> build-sdk/mgs.core, for /sdcard/cores/
```

psyz is looked for next to this repository (`../psyz`), else `-DPSYZ_DIR=<psyz>`.
`-DMGS_START_STAGE=s01a` begins in a stage of its own, for a test (the names: `port/stage_union.c`).

## Files

| | |
|---|---|
| `mgs_core.cpp` | the SDK's side: start, stop, states |
| `mgs.cpp`, `include/mgs.hpp` | start, pause, reset and end of the game; save states |
| `mgs_platform.cpp` | buttons, sound, picture |
| `bgr555.cpp`, `bgr555.S` | VRAM's colours to the display's (The Phantom Menace's core uses them, too) |
| `include/tab5-emu.hpp` | the board's calls the code above was written for, on the SDK |
| `mgs_statics_*.c` | where the game's variables begin and end: they are put back for a new start |
| `shim/` | three headers the original port took from elsewhere |
| `psyq_sources.cmake` | the PSY-Q library sources that build |

## Differences between discs and code

The code is Metal Gear Solid Integral's, the disc the US version's. Where the game read what is not there, a
console went on, since every address of its memory is readable. These boards stop, so the port has a check
(`#ifdef __psyz`): the option screen's texts, the mission log's lines, the noise on a codec portrait, and the memory
the camera item packs its photo in.

The console also has all of its memory at two addresses, and the game marks things with the top bit of an
address: a floor and not a wall, a life bar in red. No address has a bit to spare here, so the port keeps those marks
beside it (`HZD_IS_WALL`, `BAR_IS_RED`).

The sights (rifle, Stinger, binoculars, goggles) come from the disc as finished drawing commands. psyz's have a word
more, so `source/thing/sight.c` draws translated copies.
