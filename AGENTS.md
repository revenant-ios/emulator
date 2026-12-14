# emulator

Revenant's emulator, MPL-2.0, a standalone xmake project for macOS arm64. Revenant's `AGENTS.md` (in `revenant-ios/revenant`) holds the rules of the platform; these apply here too:

- Build with `xmake`: `xmake f -P . -m release`, `xmake build -P . emulator`; host tests `xmake test -P .`.
- Source files carry no comments, except licence notices and lines a tool reads.
- Speed and memory on the A5 are correctness: a hot-path change carries a before and after measurement.
- Fix the cause: no stubs, hard-coded answers, special cases for one test, silenced errors or loosened checks.
- Upstream code comes from revenant's package repository, pinned by commit; nothing third-party is vendored here.
- Git: no rebase, amend, reset, stash or force push; commit messages in English; one commit per change.
- Scratch goes to `.cache/scratch/<task>/`; tests never use `/tmp`. Tracked files hold no path, account or device identifier of a machine.
