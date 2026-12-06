# Wardogs Lite — development copy

## `raw-reads` branch

This branch builds `bin/WardogsLite-Raw.exe`, an overlay without prediction: every displayed frame reads the camera and the drawn players in one scatter and draws exactly what was read. It exists to compare raw reads against the prediction build from `main` by eye. It keeps its own settings (`WardogsLite-Raw.ini`, starting from defaults; copying `WardogsLite.ini` over works) and its own log (`WardogsLite-Raw-console.log`). Never run it at the same time as `WardogsLite.exe` (one DMA session at a time).

The original unsigned executable is deliberately excluded. Build this copy to produce its own `bin/WardogsLite.exe`. Bundled dependency DLLs and `info.db` are copied unchanged; rebuilding the application does not independently authenticate those dependencies.

## Build

Requires Windows 10 version 1607 or later, Visual Studio C++ tools (2022/v143 or 2026/v145), and the Windows SDK. Run `BUILD.cmd`, or run `./build.ps1` from PowerShell. The script selects the installed toolset automatically and builds both executables: `bin/WardogsLite.exe` (ESP/radar overlay) and `bin/WardogsTools.exe` (console diagnostics). Intermediate build files stay in this project's `build/` folder.

## Project map

The code is split into two executables over a shared core:

- `src/core/`: headers shared by both programs — `Reader.h`/`MotionReader`-side player discovery, `Dma.h` memory transport, `Offsets.h` (game-build-specific definitions, currently labeled 516586), `MapProbe.h`, `Console.h` (logging/DMA/runtime startup), `ActorArray.h`, `LibrarySecurity.h` (dependency fingerprint verification and restricted loading).
- `src/overlay/`: `WardogsLite.exe` — ESP/radar overlay. `main.cpp` (startup, settings, menu, rendering, worker coordination) plus `Radar.h` (camera-relative radar projection and enemy filtering), `MotionReader.h`, `VisualMotion.h` (motion smoothing), `MapOverlay.h` (tactical map).
- `src/tools/`: `WardogsTools.exe` — console-only diagnostic and investigative modes (`--probe-*`, `--find-*`, `--dump-*`, `--watch-*`). `main.cpp` (mode dispatch) plus `Dumper.h` and `Anchors.h`. Builds without ImGui/D3D.
- `vendor/`: bundled interface source and memory-library headers/import library.
- `bin/`: dependency DLLs and data; builds also place both executables here.

## Starting priorities

1. Build and validate the DLL-loading hardening and existing synthetic tests.
2. Review and constrain dependency network/plugin capabilities.

## Existing test modes

The overlay (`WardogsLite.exe`) includes `--self-test`, `--overlay-test`, `--black-overlay-test`, and `--colors-test`. These use synthetic players instead of opening DMA. They still execute compiled application code and Windows graphics functionality. The diagnostic modes (`--check-runtime`, `--check-dma`, and all `--probe-*`/`--find-*`/`--dump-*`/`--watch-*` modes) live in `WardogsTools.exe`; run it without arguments for the full list. `--check-runtime` loads the bundled DLLs, and `--check-dma` opens the hardware connection; these are not passive checks.

`--verify-runtime` checks bundled DLL fingerprints without loading those DLLs. After building, run `./tests/dll-security.ps1` for missing, tampered, and write-open DLL rejection tests. Add `-LoadVerifiedRuntime` to also test loading the genuine reviewed DLLs without DMA.
