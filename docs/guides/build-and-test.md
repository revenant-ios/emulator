# Build, run and test the emulator

## Requirements

- macOS on Apple silicon, xmake 3.1.2 or later, and a C++20 compiler (Apple clang).
- Every library comes as an xmake package, installed by the first configure. Dynarmic, Boost, OpenSSL, libplist and
  SwiftShader come from revenant's package repository, `packages/`, and libplist from the toolchain's, `toolchain@libplist`; libpng,
  libjpeg-turbo, the Vulkan headers, loader and memory allocator, and the glslang library (the shader compiler of
  `src/glsl`), come from xmake's. SDL2 (a window) and FFmpeg (compressed audio) are optional.
- Nothing to install to draw. The build takes SwiftShader (Revenant's `swiftshader` package, a Vulkan driver on the
  CPU) and puts `libvk_swiftshader.dylib` beside the program, which loads it through the Vulkan loader by path, next
  to any driver the system has. Without a usable Vulkan driver a boot draws with the built-in reference renderer and
  logs one `[gles-renderer] Vulkan unavailable (...)` line saying why. The first install of the `swiftshader`
  package builds SwiftShader with CMake; an install already in xmake's package store is reused.
- A root filesystem of the firmware to run: the `rootfs` folder of an `iphoneos-firmware` package.

## Build

The emulator is a standalone xmake project and builds from the top of this repository:

```sh
xmake f -P . -y -m release
xmake build -P . emulator
xmake test -P . 'emulator_runtime_*/*' 'emulator_kernel_*/*'
xmake test -P .
```

The configure takes the emulator's packages from revenant's package repository, at the commit `xmake.lua` names in its
`add_repositories`. The options are `--emulator_vulkan` (on), `--emulator_sdl`, `--emulator_ffmpeg`, `--emulator_lto` (on, release only)
and `--emulator_dynarmic_test_emit_failure`, given to `xmake f -P .`; `xmake f -P . --menu` lists them. Boost is the 1.81.0 release.

The toolchain, [revenant-ios/toolchain](https://github.com/revenant-ios/toolchain), takes this repository as its package `emulator`, pinned to one commit in its `packages/e/emulator/xmake.lua`, and `xmake emulate` runs the program that package builds; the port's task is described in [the emulator skill](https://github.com/revenant-ios/revenant/blob/main/.claude/skills/emulator-session/SKILL.md).

The program is `build/macosx/arm64/release/emulator`.

## Run

```sh
build/macosx/arm64/release/emulator profile --list
build/macosx/arm64/release/emulator boot --rootfs "$ROOTFS" --device iPhone4,1 --display headless --gles-backend software
```

`emulator --help` lists every verb: `profile`, `abi`, `inspect`, `catalog`, `firmware prepare`, `disasm`, `boot`,
`smoke` and `benchmark`.

`--boot-args ARGUMENTS` sets the kernel's boot arguments, which a guest reads as `kern.bootargs`; without it they are empty,
as on a device that nobody changed. `launchctl` of iOS 6 loads a job that is not Apple's only with
`cs_enforcement_disable=1` among them, which is what a jailbreak leaves there.

`--control-stdin` reads commands such as `status`, `threads NAME` and `snapshot PATH` from standard input while a
guest runs; [the control surface](../reference/control-surface.md) lists them. `--gdb PORT` waits for a
debugger. A guest runs slower than a device, so `--time-scale 10` makes its clocks run at a tenth of the host's,
which the guest's own watchdogs need.
