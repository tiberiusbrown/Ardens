# Ardens for VS Code

Click **Debug in Ardens** in the status bar to launch the simulator and debug AVR firmware through VS Code. You can also select **Ardens: Debug Firmware** in the Command Palette or right-click an `.elf` in the Explorer and select **Ardens: Debug Firmware**.

1. Install the extension with **Extensions → Install from VSIX…**. The extension uses Microsoft's C/C++ debug adapter and a native copy of `avr-gdb`.
2. Build your Arduboy firmware with debug symbols (`-g`) and open its project folder in desktop VS Code.
3. Click **Debug in Ardens**. The extension uses a configured ELF, the last ELF you selected in the workspace, or the only ELF it finds. If there are several, choose one from the list.
4. Set source breakpoints and use **Continue** or **Step**. Ardens opens in its own window. Ending the debug session closes the simulator launched by the extension.

### Simulator and Arduino toolchain

Use the Ardens desktop debugger build from this repository. A VSIX with a bundled binary works as installed. Otherwise put `Ardens` on `PATH` or set `ardens.executable` to the executable. On macOS, an installed app's executable is typically `/Applications/Ardens.app/Contents/MacOS/Ardens`.

The extension looks for `avr-gdb` in Arduino Board Manager packages and common Arduino IDE installations, including portable installations. It checks the Arduino CLI data directory when the CLI is available and falls back to `PATH`. Set `ardens.arduinoPath` for a custom IDE directory, CLI executable, or data directory. It also recognizes `arduino.path` from the Arduino extension. If your Arduino AVR toolchain ships without GDB, install an AVR GDB build and put it on `PATH` or set `ardens.avrGdbPath` to override discovery.

### Arduboy FX

With automatic FX discovery enabled, the extension looks for `fxdata.bin` or `fxdata/fxdata.bin` beside the ELF and then in the workspace root. Set `ardens.fxData` to choose a different raw FX data `.bin` file. Set `ardens.fxSave` to load an optional raw FX save seed after the data image. Paths can be absolute or relative to the workspace. Use `"ardens.fxData": false` to turn off discovery.

Example `.vscode/settings.json` for an FX project:

```json
{
  "ardens.firmware": "build/game.elf",
  "ardens.fxData": "fxdata/fxdata.bin",
  "ardens.fxSave": "fxdata/fxsave.bin"
}
```

Check **View → Output → Ardens** for the selected debugger, FX files, and simulator startup messages. For a `launch.json` workflow, see [GDB Remote Debugging](https://github.com/tiberiusbrown/Ardens#gdb-remote-debugging).

### Build a VSIX

Run this from `vscode-extension` with `vsce` installed:

```sh
vsce package --no-dependencies
```

The GitHub workflows build VSIX packages for Windows x64, Linux x64, and macOS x64 and arm64. Find them in the native build artifacts and alongside the corresponding GitHub release downloads.

To bundle a debugger locally, put `Ardens.exe`, `Ardens.AppImage`, or `Ardens.app` in `vscode-extension/bin/` and run `vsce package --no-dependencies --target <platform>`. Keep the AppImage or app executable when staging it. [VS Code platform targets](https://code.visualstudio.com/api/working-with-extensions/publishing-extension#platform-specific-extensions)
