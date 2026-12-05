# Ardens

Ardens is an [Arduboy](https://www.arduboy.com/) simulator, player, profiler, and debugger. It runs Arduboy games on desktop and in the browser, with extra tooling for inspecting CPU state, display state, EEPROM, FX flash, serial output, sound, source symbols, and performance hotspots.

![Ardens debugger screenshot](img/screenshot.png)

## Try It Online

- [Full debugger](https://tiberiusbrown.github.io/Ardens/)
- [Minimal player](https://tiberiusbrown.github.io/Ardens/player.html)
- [Flashcart player](https://tiberiusbrown.github.io/Ardens/flashcart.html)

Drag and drop an Arduboy game onto the page, or use a `file=` URL parameter. Supported game inputs include `.hex`, `.elf`, `.arduboy`, `.bin` FX data, and `.snapshot` files created by Ardens.

Example player links:

- [ArduChess](https://tiberiusbrown.github.io/Ardens/player.html?file=https://raw.githubusercontent.com/tiberiusbrown/arduchess/master/arduchess/arduchess.hex)
- [ArduGolf](https://tiberiusbrown.github.io/Ardens/player.html?file=https://raw.githubusercontent.com/tiberiusbrown/arduboy_minigolf/master/ardugolf.hex)
- [ArduRogue](https://tiberiusbrown.github.io/Ardens/player.html?file=https://raw.githubusercontent.com/tiberiusbrown/ardurogue/master/ardurogue.hex)

For Arduboy FX games, pass both the program and FX data:

```text
https://tiberiusbrown.github.io/Ardens/player.html?file=https://example.com/game.hex&file=https://example.com/fxdata.bin
```

## Applications

Ardens builds several related targets:

| Target | Purpose |
| --- | --- |
| `Ardens` | Full debugger, profiler, and player UI. |
| `ArdensPlayer` | Minimal player UI for running games. |
| `ArdensFlashcart` | Browser flashcart player using `src/boot/flashcart.zip`. |
| `ardens_libretro` | Libretro core for frontends such as RetroArch. |
| `integration_tests` | Test executable for emulator behavior. |
| `Ardens_benchmark` | Optional benchmark executable. |
| `Ardens_cycles` | Optional cycle-counting utility. |

## Features

- AVR/ATmega32U4 Arduboy simulation with Arduboy, Arduboy FX, FX dev kit, and Arduboy Mini FX-port modes.
- Program loading from Intel HEX, ELF, `.arduboy` packages, FX `.bin` data, and Ardens snapshots.
- Native ELF loading and source-level debugging for linked AVR ELF32 firmware with embedded DWARF 2–5.
- Instruction-level profiler with inclusive CPU load and raw cycle count views.
- Live CPU usage graph, disassembly, source view, symbols, globals, locals, and call stack.
- RAM and register inspector with live editing, stack tracking, data breakpoints, and display-buffer visualization.
- Simulation controls for pause, continue, reset, speed control, step into/over/out, and time-travel debugging with backward stepping and a recent-history timeline.
- Runtime auto-breaks for common errors such as stack overflow, invalid memory access, invalid PC, SPI write collision, and FX busy access.
- GDB remote debugging over loopback TCP in the desktop debugger.
- Serial monitor, LEDs, EEPROM editor, FX data editor, save-file view, and program-memory view.
- SSD1306, SSD1309, and SH1106 display models with optional temporal filtering and row-driver current modeling.
- Display palettes, pixel grids, rotation, integer scaling, ScaleNx and HQx filters.
- Sound waveform and frequency views.
- PNG screenshots, GIF recording, optional WAV audio recording, and full-state snapshots.
- Optional linked secondary Arduboy simulation for I2C/link testing.
- Desktop, web, distributable embedded-game, and libretro builds.

## Controls

| Key | Action |
| --- | --- |
| Arrow keys | Arduboy directional buttons |
| `A` / `Z` | Arduboy A button |
| `S` / `X` / `B` | Arduboy B button |
| `F1` | Desktop debugger: screenshot entire window |
| `F2` | Save display screenshot |
| `F3` | Toggle GIF recording |
| `F4` | Debugger: save snapshot |
| `F5` | Debugger: pause or continue |
| `F8` | Reset |
| `F11` | Toggle fullscreen |
| `O` | Debugger: settings window |
| `P` | Debugger: toggle player/full-zoom mode |
| `R` | Rotate display |

## GDB Remote Debugging

Load the firmware in the desktop debugger and click **Start GDB Server** in the top toolbar. The server listens on `127.0.0.1:1234` by default. To use a different port, stop the server and edit **GDB Server Port** under **Tools → Settings → Interface**.

Open the matching ELF in AVR GDB and connect:

```text
avr-gdb game.elf
(gdb) target remote 127.0.0.1:1234
```

Attaching pauses the primary emulator. GDB can continue, interrupt, single-step, set instruction breakpoints, inspect registers and flash, and edit registers and SRAM. `detach` resumes the emulator and leaves the server available for another connection. Resetting or replacing the firmware, or swapping the primary and secondary emulators, disconnects GDB. The **Stop GDB Server** toolbar button shows the active port and closes the listener when clicked.

### VS Code without the Ardens extension

1. Install Microsoft's [C/C++ extension](https://marketplace.visualstudio.com/items?itemName=ms-vscode.cpptools) and make `avr-gdb` available on `PATH`, or note its full path.
2. Build your firmware with debug symbols (`-g`). In Ardens, load the same ELF you will give VS Code. For an FX game, also load its FX data `.bin` after the ELF.
3. Click **Start GDB Server** in Ardens. Use the port displayed in the toolbar for `miDebuggerServerAddress`.
4. Add `.vscode/launch.json` to your project and select **Ardens (AVR GDB)** in **Run and Debug**. Press **F5** to connect. The emulator stays paused until you continue or step.

```json
{
  "version": "0.2.0",
  "configurations": [
    {
      "name": "Ardens (AVR GDB)",
      "type": "cppdbg",
      "request": "launch",
      "program": "${workspaceFolder}/build/game.elf",
      "cwd": "${workspaceFolder}",
      "MIMode": "gdb",
      "miDebuggerPath": "avr-gdb",
      "miDebuggerServerAddress": "127.0.0.1:1234",
      "stopAtConnect": true,
      "launchCompleteCommand": "None"
    }
  ]
}
```

Adjust `program` for your build output. Set `miDebuggerPath` to the full path if AVR GDB is inside your Arduino toolchain. In JSON on Windows, use forward slashes or double backslashes. Use `sourceFileMap` when DWARF refers to source paths on another machine. [C/C++ launch configuration reference](https://code.visualstudio.com/docs/cpp/launch-json-reference)

To catch early startup code, launch Ardens with the firmware and the GDB listener enabled. This starts the emulator paused at its reset state. FX `.bin` files can follow the ELF as additional `--file` arguments.

```text
Ardens --gdb-port 1234 --file build/game.elf --file fxdata/fxdata.bin
```

### One-click debugging from VS Code

The [Ardens extension](vscode-extension/README.md) launches the desktop simulator and connects VS Code to it in one action. It automatically looks for `avr-gdb` in Arduino installations and supports optional FX data and save images.

## Command Line Usage

Desktop builds accept options as `key=value`, `--key value`, or `--key=value`,
followed by one or more files. These forms can be mixed:

```text
Ardens palette=highcontrast grid=normal current=true file=game.hex file=fxdata.bin
```

The same options using separate arguments:

```text
Ardens --palette highcontrast --grid normal --current true --file game.hex --file fxdata.bin
```

Any argument whose key is not a recognized parameter is treated as a file path.
Positional file paths also work. Use `save=path` or `--save path` to load a save
file, and quote paths containing spaces. Options require a value, except the
bare `--screen-hash` flag.

The debugger can run without creating a window and write only emulated serial
output to stdout. Pass the number of simulated milliseconds with `headless`:

```text
Ardens headless=5000 file=game.hex > serial.txt
```

The process exits after the requested simulated duration, or earlier if the
program executes an AVR `break` instruction. Diagnostics are written to stderr.

Headless runs also accept two optional output flags:

```bash
Ardens --headless 5000 --profile-json profile.json file=game.elf
```

`--profile-json <path>` writes profiler totals, CPU usage, and ELF symbol cycle
counts as compact single-line JSON to the specified file at the end of the run,
overwriting an existing file. The output path is required. Programs without symbol
data produce an empty `symbols` array. Profiling is enabled only when this flag is
used. File errors are reported on stderr with a nonzero exit status.
The equivalent option is `profile-json=profile.json`.

```bash
Ardens --headless 5000 --screen-hash file=game.elf
```

`--screen-hash` emits a deterministic 64-bit FNV-1a hash of the final 1024-byte
display RAM as `screen-hash=` followed by 16 lowercase hexadecimal digits.
It also accepts `screen-hash=true` or `--screen-hash true`; use `false` to disable
the output.

Both flags can be used together; JSON is written to the file and the screen hash
is printed to stdout:

```bash
Ardens --headless 5000 --profile-json profile.json --screen-hash file=game.elf
```

Emulated serial output stays on stdout. The screen hash starts on a fresh line,
even if the serial output did not end with a newline.

## URL and CLI Parameters

The web debugger, web player, and desktop applications accept the same runtime
parameters. In URLs, append parameters after `?` and separate them with `&`. On
desktop, use any of the command-line option forms shown above.

| Parameter | Values |
| --- | --- |
| `file` | URL or path to a game, FX data, or snapshot. May be repeated. |
| `save` | URL or path to save data. |
| `z` | Toggle player/full-zoom mode: `0`, `1`, `false`, `true`, `off`, `on`, `no`, `yes`. |
| `g`, `grid` | Pixel grid: `none`, `normal`, `red`, `green`, `blue`, `cyan`, `magenta`, `yellow`, `white`, or numeric value. |
| `p`, `palette` | Display palette: `default`, `retro`, `lowcontrast`, `highcontrast`, or numeric value. |
| `af`, `autofilter` | Temporal display filtering for grayscale games: boolean value. |
| `f`, `filter` | Upscaling filter: `none`, `scale2x`, `scale3x`, `scale4x`, `hq2x`, `hq3x`, `hq4x`, or numeric value. |
| `ds`, `downsample` | Integer downsample ratio after filtering: `1` to `4`. |
| `ori`, `orientation` | Display rotation: `0`/`normal`, `90`/`cw`/`cw90`, `180`/`flip`, `270`/`ccw`/`ccw90`, or `0` to `3`. |
| `v`, `volume` | Audio gain from `0` to `200`; default is `100`. |
| `i`, `intscale` | Restrict display scaling to integer factors: boolean value. |
| `c`, `current` | Display current model: `0`/`off`, `1`/`subtle`, `2`/`normal`, `3`/`exaggerated`, or boolean value. |
| `fxport` | Flash select port: `0`/`d1`/`fx`, `1`/`d2`/`fxdevkit`, `2`/`e2`/`mini`. |
| `display` | Display type: `0`/`ssd1306`, `1`/`ssd1309`, `2`/`sh1106`. |
| `usb`, `usb_connected` | Emulated USB bus connection state: boolean value. |
| `touch` | Always show touch controls: boolean value. |
| `size` | Desktop only: overrides the remembered window size, such as `800x400`. |
| `headless` | Debugger only: simulate for this many milliseconds, stream serial output to stdout, then exit. |
| `gdb-port` | Desktop debugger only. Load firmware, pause, and listen for GDB on loopback. Use `0` for an available port. Ardens prints `ARDENS_GDB_READY <port>` after it starts listening. |
| `gdb-exit-on-disconnect` | Desktop debugger only. With `gdb-port`, use `true` to close Ardens after the first GDB client disconnects. |

Boolean parameters accept `0`, `1`, `false`, `true`, `off`, `on`, `no`, and `yes`.

## Build From Source

Clone with submodules:

```sh
git clone --recursive https://github.com/tiberiusbrown/Ardens.git
cd Ardens
```

If the repository was already cloned, initialize submodules with:

```sh
git submodule update --init --recursive
```

Configure and build the default desktop targets:

```sh
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
```

On Windows with Visual Studio, select an architecture during configure if needed:

```sh
cmake -B build -A x64 -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
```

The debugger includes native ELF/DWARF support by default. To disable it:

```sh
cmake -B build -DCMAKE_BUILD_TYPE=Release -DARDENS_ELF_DEBUG=OFF
cmake --build build --config Release
```

Linux desktop builds require the usual C++/CMake toolchain plus graphics/audio development libraries used by SDL/OpenGL. The CI installs `libpulse-dev` and `libgl1-mesa-dev`.

## CMake Options

| Option | Default | Description |
| --- | --- | --- |
| `ARDENS_ELF_DEBUG` | `ON` | Enable native AVR ELF and DWARF support in the debugger. |
| `ARDENS_DEBUGGER` | `ON` | Build the full `Ardens` debugger. |
| `ARDENS_PLAYER` | `ON` | Build `ArdensPlayer`. |
| `ARDENS_FLASHCART` | `ON` | Build `ArdensFlashcart`. |
| `ARDENS_LIB` | `OFF` | Build the emulator core static library. |
| `ARDENS_LIBRETRO` | `OFF` | Build the libretro core. Disables desktop app targets. |
| `ARDENS_DIST` | `OFF` | Build standalone distributable players from `dist/*.arduboy`. |
| `ARDENS_BENCHMARK` | `OFF` | Build benchmark executables. |
| `ARDENS_CYCLES` | `OFF` | Build the cycle-counting utility. |
| `ARDENS_SDL` | `ON` on desktop | Use the SDL backend. |
| `ARDENS_WEB_JS` | `OFF` on Emscripten | Build JavaScript-only output instead of WebAssembly. |

## Tests and Benchmarks

Build and run the integration and command-line parsing tests:

```sh
cmake -B build-tests -DCMAKE_BUILD_TYPE=Release -DARDENS_DEBUGGER=OFF -DARDENS_PLAYER=OFF -DARDENS_LIBRETRO=OFF
cmake --build build-tests --config Release --target integration_tests cli_args_tests
./build-tests/integration_tests
./build-tests/cli_args_tests
```

On Windows, the executable is usually under the configuration directory:

```powershell
.\build-tests\Release\integration_tests.exe
.\build-tests\Release\cli_args_tests.exe
```

Optional benchmark targets:

```sh
cmake -B build-bench -DCMAKE_BUILD_TYPE=Release -DARDENS_BENCHMARK=ON
cmake --build build-bench --config Release --target Ardens_benchmark Ardens_benchmark_debugger
```

## Web Builds

Web builds use Emscripten. The CI currently uses Emscripten 3.1.64 and builds both JS-only and WebAssembly packages.

Example configure command:

```sh
source /path/to/emsdk/emsdk_env.sh
emcmake cmake -B build-web -DCMAKE_BUILD_TYPE=Release -DARDENS_WEB_JS=OFF
cmake --build build-web --config Release --target Ardens ArdensPlayer ArdensFlashcart
```

## Libretro Core

Build the libretro core with:

```sh
cmake -B build-libretro -DCMAKE_BUILD_TYPE=Release -DARDENS_LIBRETRO=ON
cmake --build build-libretro --config Release --target ardens_libretro
```

The libretro core supports `.hex` and `.arduboy` content, savestates, and no BIOS/firmware requirement. Metadata lives in `src/libretro_core/ardens_libretro.info`.

## Distributable Game Builds

Place one or more `.arduboy` packages in `dist/`, then build with `ARDENS_DIST=ON`. Each package is embedded into its own standalone player target.

```sh
cmake -B dist/build -DARDENS_ELF_DEBUG=OFF -DARDENS_DEBUGGER=OFF -DARDENS_PLAYER=OFF -DARDENS_DIST=ON -DCMAKE_BUILD_TYPE=Release
cmake --build dist/build --config Release
```

Helper scripts are provided:

- `dist/build_windows.bat`
- `dist/build_macos.sh`
- `dist/build_linux.sh`

## Repository Layout

| Path | Contents |
| --- | --- |
| `src/` | Emulator core, debugger/player UI, platform backends, web HTML shells, and libretro core. |
| `src/boot/` | Embedded bootloader/menu assets and flashcart package. |
| `tests/` | Integration tests, ROM fixtures, expected serial output, and reference material. |
| `bench/` | Benchmark and cycle-counting inputs. |
| `deps/` | Third-party dependencies. Some are vendored; some are git submodules. |
| `cmake/` | CMake helpers and Linux distribution build scripts. |
| `dist/` | Standalone game distribution scripts and input `.arduboy` packages. |
| `img/` | Icons, resources, and README screenshot. |

## Dependencies

Ardens uses the following third-party libraries:

- [SDL](https://github.com/libsdl-org/SDL) - zlib
- [sokol](https://github.com/floooh/sokol) - zlib
- [Dear ImGui](https://github.com/ocornut/imgui) - MIT
- [ImPlot](https://github.com/epezent/implot) - MIT
- [imgui_markdown](https://github.com/juliettef/imgui_markdown) - zlib
- [ImGuiColorTextEdit](https://github.com/BalazsJako/ImGuiColorTextEdit) - MIT
- [Simple-FFT](https://github.com/d1vanov/Simple-FFT) - MIT
- [brunexgeek/hqx](https://github.com/brunexgeek/hqx) - Apache 2.0
- [{fmt}](https://github.com/fmtlib/fmt) - MIT
- [RapidJSON](https://github.com/Tencent/rapidjson) - MIT
- [Miniz](https://github.com/richgel999/miniz) - MIT
- [Bitsery](https://github.com/fraillt/bitsery) - MIT
- [stb_image_write](https://github.com/nothings/stb/blob/master/stb_image_write.h) - public domain
- [gifenc](https://github.com/lecram/gifenc) - public domain
- [AudioFile](https://github.com/adamstark/AudioFile) - MIT
- [Emscripten Browser File Library](https://github.com/Armchair-Software/emscripten-browser-file) - MIT
- [Filewatch](https://github.com/ThomasMonkman/filewatch) - MIT
- [yyjson](https://github.com/ibireme/yyjson) - MIT
- [Google Benchmark](https://github.com/google/benchmark) - Apache 2.0
- [LZAV](https://github.com/avaneev/lzav) - MIT

## License

Ardens is released under the MIT License. See [LICENSE.txt](LICENSE.txt).
