# Building

Project Zohar builds with CMake and Ninja, and Clang compiles the game code. One configure step fetches every third-party component at a pinned version, so a fresh clone builds without anything installed beyond the compilers, the build tools and, on Linux, the system's development headers. The build makes the base libraries, the libraries of each game module, the program `zohar`, the converter and the other tools, the project data pack of each game, and the tests. A separate target packs a release archive.

[Automated checks](checks.md) covers the tests that the build registers. [Running the program](running.md) starts where this page ends.

[← Back to the index](../README.md)

## Requirements

| Tool | Why |
| --- | --- |
| CMake 3.25 or newer | The build system. The presets file uses version 6 of the presets format |
| Ninja | The generator of every preset |
| Clang | The compiler of every preset except `gcc`. The game code builds with Clang only |
| Git | The configure step clones the pinned components |
| Python 3 | The rule checks and the scans that `ctest` runs. Without Python they are not registered, and the rest of the build works |
| A network connection | For the first configure, which downloads the components into a cache |

On Linux, building SDL from its source (always the case with the `release` preset) needs the development packages of the window systems, the input devices and the audio servers. On Debian or Ubuntu these are the packages the continuous integration file `.github/workflows/ci.yml` installs: the Wayland, xkbcommon and X11 libraries with their extensions, ALSA, PulseAudio, PipeWire, D-Bus, udev and libdecor. With `ZOHAR_SYSTEM_SDL` on (the default for the other presets) and an SDL 3.4 package installed, those are not needed.

## A first build

```sh
cmake --preset dev
cmake --build --preset dev
ctest --preset dev
```

The program is then `build/dev/app/zohar`, with the project data pack `x1.project.zpk` and the folder `lang/` beside it, and the converter is `build/dev/tools/zconv`. [From a disc to a running game](getting-started.md) continues from there.

## Presets

`CMakePresets.json` defines the configure presets below. Each one uses Ninja and builds into `build/<preset>`. Every preset has a build preset of the same name. The presets `dev`, `asan` and `gcc` also have a test preset, which prints the output of a failing test.

| Preset | Build type | Compiler | Purpose |
| --- | --- | --- | --- |
| `dev` | `RelWithDebInfo` | Clang | The everyday build: optimised, with debug information |
| `debug` | `Debug` | Clang | Unoptimised, for stepping through code |
| `release` | `Release` | Clang | The build of the release archive. SDL is built from the pinned source and linked statically (`ZOHAR_SYSTEM_SDL=OFF`) |
| `asan` | `Debug` | Clang | The address and undefined behaviour sanitizers (`ZOHAR_SANITIZE=ON`). The test preset passes the suppression files in `tools/ci/` |
| `float-trap` | `RelWithDebInfo` | Clang | For runs with `--float-trap` (`ZOHAR_FLOAT_TRAP=ON`): the game code computes no float operation it does not ask for ([the float checks](checks.md#the-float-checks)) |
| `gcc` | `RelWithDebInfo` | GCC | The base, the converter, the tools and their tests, built with a second compiler |

The game code builds with Clang only, and the configure step warns when another compiler is chosen. A GCC build therefore has no game libraries, and without them no program `zohar` and no release archive. It still checks that the base and the tools are portable C and C++.

## Build options

These cache variables change what the configure step does. Pass them with `-D` after the preset, for example `cmake --preset dev -DZOHAR_BUILD_TESTS=OFF`.

| Variable | Default | Meaning |
| --- | --- | --- |
| `ZOHAR_SYSTEM_SDL` | `ON` | Use an installed SDL 3.4 package when CMake finds one, and build SDL from the pinned source otherwise |
| `ZOHAR_BUILD_TESTS` | `ON` | Build the tests and register them with `ctest` |
| `ZOHAR_SANITIZE` | `OFF` | Build everything with the address and undefined behaviour sanitizers, at `-O1` with frame pointers |
| `ZOHAR_FLOAT_TRAP` | `OFF` | Build the game code for runs with `--float-trap` |
| `ZOHAR_DEP_CACHE` | `third_party/_cache` | Where downloads and the movie decoding library are kept |
| `ZOHAR_WGPU_ROOT` | empty | A folder of a graphics library build (with `include/webgpu/webgpu.h` and `lib/`) to use in place of the pinned binary |
| `ZOHAR_X1_DATA_DIR` | `out/x1` | The folder of converted Episode I data that the tests read. Tests that need it skip when its packs are absent |

## How the code is compiled

The base, the program and the tools are written in C++20 with public headers in C17. They compile with `-Wall -Wextra -Werror`, so a warning stops the build. The game code is C17 with GNU extensions and compiles with a set of flags of its own, set in `games/CMakeLists.txt`: no assumptions about strict aliasing, wrapping signed arithmetic, signed `char`, automatic variables that start at zero, and errors for the mistakes that matter on a 64-bit computer, such as an integer used as a pointer or a function called without a declaration.

Two policies affect results, not just warnings:

- Floating point operations are never fused. Compilers combine a multiply and an add into one instruction by default on ARM64 and on x86-64 with the right flags, and that instruction rounds once where the console rounded twice. The interface library `zohar_fp_strict` turns fusion off for the game code, the code of the game modules that connects them to the base, and the base's runtime, script and vertex stage sources. The game state then comes out the same on every processor and matches the original.
- Unused code is dropped at link time (`-ffunction-sections -fdata-sections` with `--gc-sections`, or `-dead_strip` on macOS). Besides making the program smaller, this removes imports that nothing calls. The prebuilt graphics library carries a runtime with network functions, and the release rule against network code is checked on the linked program.

The libraries of a game module are linked into `zohar` whole. A game module has stand-ins, placeholder functions that report when they are reached, for parts it does not have yet. They are weak symbols. A normal link would take the stand-in and never pull the object that holds the real function out of the library, so `app/CMakeLists.txt` links every library of the module whole and the real function always wins.

Source file names that the code keeps as text, in assertions and log lines, are written relative to the source and build folders (`-fmacro-prefix-map`). No program names a folder of the machine it was built on.

## Third-party components

The configure step fetches every component at a pinned version, so two builds of the same commit use the same code. `cmake/Dependencies.cmake` holds the pins. Every component except the graphics library and the shader compiler of Direct3D 12 is cloned from its Git repository at a fixed commit through CMake's `FetchContent` and built as a static library from source. The graphics library, wgpu-native, and on Windows the shader compiler come as prebuilt archives that the configure step downloads and checks against a SHA-256 hash. The pinned binaries exist for Linux on x86-64 and ARM64, Windows on x86-64 and ARM64 and macOS on x86-64 and ARM64. Any other combination stops the configure step with an error.

| Component | What the project uses it for |
| --- | --- |
| SDL 3 | The window, events, gamepads, audio output, file dialogs and the user folders |
| wgpu-native | The graphics interface: Vulkan, Direct3D 12 or Metal under one API |
| DirectX Shader Compiler | Windows only: `dxcompiler.dll`, which compiles the shaders for Direct3D 12. Microsoft's prebuilt release, fetched by hash and copied beside the program |
| Dear ImGui | The launcher, the settings screens and the debug panels |
| Zstandard | Compression of the data packs |
| LZ4 | Reading compressed disc images of the `.zso` kind |
| tomlc17 | Reading the settings file and the interface language files |
| xxHash | Hashes that identify discs, files, saves and the state of a run |
| libchdr | Reading compressed disc images, with its bundled LZMA decoder and miniz |
| stb | Reading and writing pictures |
| FFmpeg with dav1d | Decoding the movies. Built separately, see below |

`licenses/README.md` is the inventory: each component's exact version and commit, its license, the form it takes in a release and the programs that use it. The launcher's About section is generated from that table at configure time, and the configure step stops when the table names a folder that `licenses/` lacks. A new component therefore needs a row there and a folder with its license texts.

The downloads go to `third_party/_cache` (or `ZOHAR_DEP_CACHE`), and the cloned sources to `build/<preset>/_deps`. Neither is tracked, and a later configure reuses them.

## The movie decoding library

Movies are decoded by FFmpeg (avformat, avcodec, swresample and avutil), with dav1d inside it for AV1. FFmpeg is under the LGPL, so it is built as shared libraries that sit beside the program and that a player may replace. The configure step does not build it. `tools/build/build_ffmpeg.sh` does:

```sh
sh tools/build/build_ffmpeg.sh        # optional argument: the number of parallel jobs
```

The script clones FFmpeg and dav1d at pinned tags, checks their commits, and builds a small fixed set of components with every network component and everything under the GPL or not free disabled. It needs Git, a C compiler, make, nasm, meson, ninja and pkg-config. The result goes to `third_party/_cache/ffmpeg-<tag>-<components>-<system>-<processor>/`, where `<components>` names the set of components the script enables, so that a change of the set builds again, marked complete by a file `.complete`, and the script does nothing when that folder is complete already.

`cmake/FFmpeg.cmake` looks for that folder at every configure. When it is there, the base links the libraries and the program can play movies. When it is not, the configure step prints that movies are disabled in this build, and everything else works. Run the script first and configure again to add movies to an existing build.

## Platform notes

The project is developed and run on Linux. The Windows and macOS code is written, and the build files and the continuous integration file have their steps, but neither system has run the program yet.

**Linux.** The presets work as they are. The program finds the movie decoding library through a run path that CMake records, both in the build tree and in the release archive (`$ORIGIN/lib`).

**Windows.** The build uses Clang from LLVM with Ninja, and the programs link the Microsoft C runtime as DLLs because the pinned graphics library does. A computer that runs them needs the Visual C++ Redistributable for x64 (versions 2015 to 2022). The movie decoding library builds in an MSYS2 shell of the CLANG64 or UCRT64 environment. Windows has no run path, so the build copies the FFmpeg DLLs beside every program it links, and the release archive puts all shared libraries beside the program.

**macOS.** Both x86-64 and ARM64 have a pinned graphics library, and a build targets the processor of the machine that runs it. Installing the release files changes the run path to `@executable_path/lib` and strips the programs, which breaks the signature that the linker gives every ARM64 program, so the install step signs the programs and libraries again with a local signature that names no one.

## The release archive

The release archive is what a player downloads: the program, the converter and what they need to run, with no game data. It is made from the `release` preset:

```sh
cmake --preset release
cmake --build --preset release
cmake --build --preset release --target zohar_archive
```

The target `zohar_archive` installs the release files into `build/release/package/stage/`, strips the programs where the toolchain has a strip tool, and packs the folder as `build/release/package/zohar-<version>-<system>-<processor>.tar.gz` (a `.zip` on Windows). `cmake/Package.cmake` defines what goes in:

| Part | Source |
| --- | --- |
| `zohar`, `zconv`, `zmod` | The program, the converter that a player runs on their own disc, and the modding tool ([Modding](../modding/README.md)) |
| `x1.project.zpk` | The project data pack of Episode I, made by the build from `games/x1/text/` |
| `lang/` | The interface translations from `app/lang/` |
| `lib/` | Shared libraries that are not part of the system: the movie decoding library, and SDL when the build used a shared SDL from outside the system folders. Beside the programs on Windows |
| `LICENSE.txt` | The project's license |
| `README.txt` | The player's guide, made from `app/package/README.txt.in` |
| `licenses/` | The folders of `licenses/` with the license and notice texts of every component, and the index |

The archive never holds game data. A test checks that: when Python is present, `ctest` writes the archive and runs `tools/ci/legal_scan.py archive` on it, which unpacks it and fails on any file that is not a release file, any disc data, any forbidden name, any network import, a missing license text, a library that belongs to no listed component, a run path that does not stay inside the archive, or a file that names a folder of the build machine. [Automated checks](checks.md) describes the scan.

