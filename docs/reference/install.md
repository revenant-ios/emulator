# Installing into a running session

`revenant-emulator install PACKAGE [--session SEL] [--timeout SECONDS]` puts an application or a `.deb` into a session that
is running. `revenant-emulator launch BUNDLE-ID` starts an application through SpringBoard. The host side is the client
library (`src/session_client/client.cpp`); the guest side is `revenant-installer` and `revenant-sblaunch`, which the emulator
places in the session's copy of the root when it starts.

## What an install does

An `.app` folder or an `.ipa` (unpacked by the host, its `Payload` application taken):

1. The host reads `Info.plist` and the Mach-O slices of the executable. It refuses, with one plain sentence and exit 1:
   an executable that is encrypted (`LC_ENCRYPTION_INFO` with `cryptid` other than 0, an App Store app); a `MinimumOSVersion`
   above the session's release; an executable with no ARMv6 or ARMv7 slice.
2. The host copies the application to `/Applications/<Name>.app` in the session's copy of the root, sets the modes of a
   package (folders 0755, files 0644, Mach-O files 0755), and signs the executable ad hoc with `ldid -S` only when it has no
   code signature.
3. The guest gives the folder to root, registers it with LaunchServices (`-[LSApplicationWorkspace registerApplication:]`),
   removes the installation cache `/private/var/mobile/Library/Caches/com.apple.mobile.installation.plist`, restarts installd
   so that it rebuilds its maps, and posts `com.apple.mobile.application_installed`.

A `.deb`:

- When the root has `/usr/bin/dpkg`, the guest runs `dpkg -i` on it.
- When it has no dpkg, its data is unpacked into the root. A package with maintainer scripts (`preinst`, `postinst`,
  `prerm`, `postrm`) is refused, because only dpkg runs them and the root has none. The paths the data creates are given to
  root by the guest.

## Where an installed application keeps its data

installd installs an application into `/private/var/mobile/Applications/<UUID>/`, with its own container for `Documents`,
`Library` and `tmp`, and records it in the installation cache. An install here does not: the application is in
`/Applications`, which is the place Cydia packages and system applications use. Its data lives under `/private/var/mobile`
in the shared folders (`Library`, `Documents` of the application's identifier when it creates them), with no sandbox
container, and installd keeps no record of it except what it rebuilds from `/Applications`. A `.deb` writes the paths its
data names.

## Limits

- A host-backed root cannot take root ownership: the guest's `lchown` is best effort, and the owner the host shows is the
  user who runs the emulator.
- SpringBoard does not show the new icon on the home screen without a restart; the application still launches by identifier.
- `launch` needs the device unlocked, and a session that starts without `--setup-version` runs Setup.app first, which keeps
  the device locked for launches.
- The ad-hoc signature is not an Apple signature; SpringBoard and the kernel accept it only with
  `--boot-args cs_enforcement_disable=1`, the boot a jailbreak leaves.
