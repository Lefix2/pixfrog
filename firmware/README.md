# The firmware

What runs on the ESP32-P4 of the box, in C++17 on ESP-IDF. How it works is in
[ARCHITECTURE](../docs/ARCHITECTURE.md), the rules to change it in [AGENT.md](../AGENT.md).

| | |
|---|---|
| `main/` | the boot, and the two tasks that make the frames |
| `components/` | one folder per job: outputs, network inputs, scenes, settings, screen, web page |
| `boards/` | the pins |
| `tests/` | the firmware on a PC |
| `tools/` | emulator, checks on a real board, generators of fonts and images |

Every command below runs from this folder.

## Build

With ESP-IDF 5.5 or later:

```bash
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

or without installing it. The whole repository is mounted, because the version of the firmware
comes from git:

```bash
docker run --rm -v "$PWD/..":/project -w /project/firmware -u "$(id -u):$(id -g)" -e HOME=/tmp \
    espressif/idf:v5.5 idf.py build
docker run --rm --device /dev/ttyACM0 -v "$PWD/..":/project -w /project/firmware \
    espressif/idf:v5.5 idf.py -p /dev/ttyACM0 flash
```

The default build is for the NV3007 bar display. The others have a build directory of their own:

| Display | Build |
|---|---|
| NV3007, 428×142 | `idf.py build` |
| ST7789V or ILI9341, 320×240 | `idf.py -B build.st7789 -D SDKCONFIG=build.st7789/sdkconfig -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.ci.st7789" build` |
| SSD1306, 128×64 OLED | `idf.py -B build.oled -D SDKCONFIG=build.oled/sdkconfig -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.ci.oled" build` |

`sdkconfig.bench.v2` makes a V1 board behave as if it had the V2 shield, with RibBit lines that
do not exist, another one on each output. It is for trying [RibBit](../docs/RIBBIT.md) without the
boards, never for a show:

```bash
idf.py -B build.v2 -D SDKCONFIG=build.v2/sdkconfig -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.bench.v2" build
```

> `sdkconfig` is generated once. After a change of `sdkconfig.defaults` or of display, delete it.

## Test

| | |
|---|---|
| `cmake -S tests -B build/tests && cmake --build build/tests -j && ctest --test-dir build/tests` | the firmware on a PC, no IDF needed ([tests](tests/README.md)) |
| `tools/emulator` | the screen and the knob, in a window ([emulator](tools/emulator/README.md)) |
| `tools/hw_validate/run_all.py` | every feature, on a real board ([hw_validate](tools/hw_validate/README.md)) |
| `./tools/ci-local.sh` | all of CI, before a push |

Timings, gamma and frame content have been checked bit for bit with a logic analyser on the
dev-kit.

## Release

A `v*` tag builds the firmware and publishes it. The site then redeploys with that
image, which is what the browser flasher writes.
