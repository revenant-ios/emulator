# The emulator

**Revenant's emulator for legacy iPhone OS and iOS userlands, on macOS arm64.**

The emulator boots a firmware's own userland (launchd, the daemons, SpringBoard and the applications) over an emulated XNU kernel, on a JIT-translated ARM CPU ([Dynarmic](https://github.com/MC-XiaoXiao/dynarmic), with our patches). Software built for old iPhones, iPods and iPads can be started and tested on a Mac before it goes to a device.

## Build and test

From the top of this repository:

```sh
xmake f -P . -y -m release
xmake build -P . emulator
xmake test -P .
```

Requirements, options and how to boot a root filesystem are in [build, run and test](docs/guides/build-and-test.md). How the app and the command line treat a lost connection, the download states and the exit codes of `log --follow` are in [sessions](docs/reference/sessions.md). Every document is listed in [the documentation index](docs/README.md). Revenant, [github.com/revenant-ios/revenant](https://github.com/revenant-ios/revenant), runs this repository as its package `emulator` for `xmake emulate`; the commit it pins is in the toolchain's `packages/e/emulator/xmake.lua`.

## Origin

The emulator is based on [iLEmu](https://github.com/MC-XiaoXiao/iLEmu) by MC-XiaoXiao and its contributors.

## License

MPL-2.0. The licence text is in [LICENSE](LICENSE), and [the notice](docs/reference/notice.md) holds the notices to ship with a binary.

Built with Claude (Anthropic). This project is developed with AI assistance, openly; see the commit history.
