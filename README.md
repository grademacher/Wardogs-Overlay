# Wardogs Lite — development copy

The original unsigned executable is deliberately excluded. Build this copy to produce its own `bin/WardogsLite.exe`. Bundled dependency DLLs and `info.db` are copied unchanged; rebuilding the application does not independently authenticate those dependencies.

## Build

Requires Windows 10 version 1607 or later, Visual Studio C++ tools (2022/v143 or 2026/v145), and the Windows SDK. Run `BUILD.cmd`, or run `./build.ps1` from PowerShell. The script selects the installed toolset automatically. Output: `bin/WardogsLite.exe`. Intermediate build files stay in this project's `build/` folder.

## Project map

- `src/main.cpp`: startup, settings, menu, rendering, and worker coordination.
- `src/LibrarySecurity.h`: dependency fingerprint verification and restricted loading.
- `src/Radar.h`: camera-relative radar projection and enemy filtering.
- `src/Dma.h`: memory transport.
- `src/Reader.h` and `src/MotionReader.h`: player discovery and updates.
- `src/VisualMotion.h`: motion smoothing.
- `src/MapOverlay.h` and `src/MapProbe.h`: tactical-map support.
- `src/Offsets.h`: game-build-specific definitions, currently labeled 516586.
- `vendor/`: bundled interface source and memory-library headers/import library.
- `bin/`: dependency DLLs and data; builds also place the executable here.

## Starting priorities

1. Build and validate the DLL-loading hardening and existing synthetic tests.
2. Review and constrain dependency network/plugin capabilities.

Live health and player value are unavailable in the inherited implementation. Map support is experimental. The security review is preliminary and is not a guarantee that the package is safe.

## Existing test modes

The source includes `--self-test`, `--overlay-test`, `--black-overlay-test`, and `--colors-test`. These use synthetic players instead of opening DMA. They still execute compiled application code and Windows graphics functionality. `--check-runtime` loads the bundled DLLs, and `--check-dma` opens the hardware connection; these are not passive checks.

`--verify-runtime` checks bundled DLL fingerprints without loading those DLLs. After building, run `./tests/dll-security.ps1` for missing, tampered, and write-open DLL rejection tests. Add `-LoadVerifiedRuntime` to also test loading the genuine reviewed DLLs without DMA.
