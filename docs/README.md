# Documentation

The documents of the emulator, by kind ([Diátaxis](https://diataxis.fr)): guides do one task, references are facts to look up, and explanations say why.

The emulator is one of the members of [revenant](https://github.com/revenant-ios/revenant). Paths in these documents are relative to this repository when they begin with `src/`, `include/`, `tests/` or `tools/`. Paths that begin with `packages/`, `frameworks/` or `.claude/` are in revenant. Paths written `toolchain:<path>` are in [revenant-ios/toolchain](https://github.com/revenant-ios/toolchain).

## Emulator

| Document | About |
| --- | --- |
| [Build, run and test](guides/build-and-test.md) | requirements, options, boot and usage |
| [Contributor guide](guides/contributing.md) | the layout, what bites, the conventions |
| [How it works](explanation/how-it-works.md) | what is emulated and how the pieces fit |
| [Where the time goes](explanation/performance.md) | why the emulator is as slow as it is, and why not another emulator |
| [Snapshot and restore](explanation/snapshot.md) | the implemented save and restore of a booted machine, what it holds, and its costs |
| [Performance measurements](reference/performance.md) | the runs and the counters of a boot |
| [Shared translation](explanation/shared-translation.md) | the design for translating the shared cache once |
| [Guest memory under parallel execution](explanation/memory-model.md) | the design for two-core guests to use the page tables, the exclusive monitor, and what is still open |
| [Load average and interface records](explanation/load-average-and-link-sysctl.md) | the `vm.loadavg` and `net.link.generic` answers, and what is not modelled |
| [Directory attribute listing](explanation/directory-attributes.md) | `getdirentriesattr`: what is matched to XNU, and what is not |
| [Volumes and file identifiers](explanation/volumes-and-file-identifiers.md) | device numbers, volume attributes and the path of a file identifier, measured on a phone |
| [iOS 6.1.3](explanation/ios-6.1.3.md) | what kept 6.1.3 from booting, and what fixed it |
| [Control surface](reference/control-surface.md) | the `--control-stdin` commands and the log lines |
| [Sessions in the app and on the command line](reference/sessions.md) | the ended and lost events, reconnects, download states in New Session, and the exit codes |
| [Fatal-fault report](reference/fault-report.md) | the fields of the fatal line and the fault words, and how their addresses are named |
| [Guest tests](reference/guest-tests.md) | the guest programs that check what only a running guest shows |
| [Graphics](reference/graphics.md) | the shader limits, the Vulkan driver path and the Core Image path |
| [Install](reference/install.md) | installing an application or a `.deb` into a running session, what is refused, and where its data lives |
| [Third-party](reference/third-party.md) | what is bundled or linked, and under which license |
| [Notice](reference/notice.md) | the notices to ship with a binary |
