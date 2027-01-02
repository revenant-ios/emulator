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
   removes installd's installation cache `/private/var/mobile/Library/Caches/com.apple.mobile.installation.plist`, and
   restarts installd with SIGKILL. installd rebuilds its maps when it starts, scanning `/Applications`, so the guest then asks
   `MobileInstallationLookup` for the System applications and checks that the new identifier is among them. Only then does it
   post `com.apple.mobile.application_installed`, which SpringBoard handles by adding the icon to its icon state (the next
   free place on the last page). A notification posted before installd's rebuild leaves SpringBoard with the old list.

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

## Listing and launching

- `revenant-emulator apps` prints the applications installd lists, System and User, from the same lookup SpringBoard uses
  for its icons: identifier, type, path and name. An application in the list has an icon.
- `revenant-emulator launch BUNDLE-ID` starts an application through `revenant-sblaunch`. Launching needs the device unlocked.

## Session defaults set by the host

A session's copy of the root is prepared when it starts, as the toolchain's emulator module prepares an image:

- Setup.app is skipped. The host reads the firmware's `SetupVersion` from the Setup binary (the code of Setup stores it with
  `setObject:forKey:`) and writes the setup records. A firmware without one stored value leaves Setup.app to run, as on a
  device. `--setup-version N` overrides the reading.
  The value is a constant in Setup's code: no plist, record or file of the 6.1.3 firmware root holds it (searched; the other
  releases were not searched), and Setup writes the value to `com.apple.purplebuddy` only after a completed setup, so the host has to read
  the constant from the binary. The reader checks every offset against the file's size; a truncated, foreign or unrecognised
  binary gives no value, the session's copy is left unset, and Setup.app runs at first boot, as on a device. The decoder is
  tested on truncated and invented inputs (`emulator_setup_version_test`).
- Auto-Lock is set to Never in every session's copy: `autoLockTime` is -1 in `com.apple.springboard.plist`, the value the
  Settings pane writes for Never. The firmware's own files are not changed, and the Lock button still locks the session.
- The display stays lit: `SBDisableAutoDim` is true in the same file. SpringBoard's own switch turns off its automatic dimming
  and the turn-off that follows it; without it the display goes dark about a minute after the unlock, and the device locks.
  Both keys are merged into the file the session copy already holds, so its other preferences are kept. They are written
  when the session prepares its root, before SpringBoard starts (`src/session_client/screen.cpp`).
- `--boot-args` is passed only when given. An ad-hoc signed application runs in the emulator without
  `cs_enforcement_disable=1`: the kernel accepts it, and the install path needs no boot argument either. installd refuses
  an ad-hoc application when it installs one itself, which is why the host copies the application and the guest does the rest.

## Reaching the root from the host

The session's root is a copy the guest can change at any time, so the host never follows a path in it by name. `RootFolder`
(`src/session_client/rootfs.cpp`) resolves each component from a directory descriptor with `AT_SYMLINK_NOFOLLOW` and
`O_NOFOLLOW`. A link the firmware has is followed inside the root, as a chroot would: an absolute link restarts at the root,
and `..` above the root stays there. A link the guest made is followed by the same rule, never out of the root.

- Reads and writes open without blocking and check that the descriptor is a regular file before they read or truncate, so a
  FIFO at a name cannot hang the host. A read refuses more than 16 MiB.
- A deb's folders keep the modes the package gives them: a folder that does not exist is made owner-only, then given its
  package mode after its contents are placed; a folder that already exists keeps its own mode.

## Requests to the guest

A request is a file in `/private/var/revenant/install/requests`. The guest reads each `<token>.request` by name and writes
`<token>.result` (and any output: `.apps`, `.state`, `.log`) when it is done. It never removes any of them, so the host owns
their cleanup:

- The host reads an answer before it removes anything. An unanswered request is withdrawn by unlinking it, which is atomic for
  the guest. An answer that arrives during the withdrawal is used. The guest has no step that claims a request, so a request
  the guest read just before the withdrawal cannot be told apart from one it did not read; the host reports the latter.
- Every request ends with a `deadline=` line (Unix seconds). The guest ignores it. A request whose deadline has passed, and
  any output whose request is gone, is swept by the next request. A temporary (`.tmp`) is swept once it is older than ten
  minutes, so a write in progress is never removed.

## Limits

- A host-backed root cannot take root ownership: the guest's `lchown` is best effort, and the owner the host shows is the
  user who runs the emulator.
- An application that installd does not list after the rebuild is reported as an error by the guest; the notification is
  then not posted.
- An application without an icon file in its bundle still gets SpringBoard's blank icon.
