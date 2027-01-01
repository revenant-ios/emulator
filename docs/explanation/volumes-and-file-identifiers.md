# Volumes and file identifiers

The guest sees each `hfs` line of the firmware's `fstab` as a volume (`src/filesystem/hfs_volume_layout.cpp`).

- Each volume has a device number, 14,1 for the system and 14,2 for the next. `stat`, `statfs` and `getattrlist` report the
  same one, and the file system identifier is the device number followed by the type, 17.
- The volume's UUID is computed from its name and device, so it is the same on every start.
- `fsgetpath` (syscall 427, from iOS 4) gives the present path of a file from its volume and identifier, after a move too.
  Identifier 2 is the volume's root. Paths under `/.vol` do not exist, as on the phone.

Foundation builds on these for `-[NSURL fileReferenceURL]`, and Core Data needs that to open a store that keeps attributes in
external files.

## Measured

A probe asked an iPhone 4S with iOS 6.1.3 for every volume attribute and every common attribute of a volume, one bit at a time,
and the emulator gives the same errors and sizes of the fixed part.

- `ATTR_VOL_INFO` may be left out of the request.
- A volume has no access time: `ATTR_CMN_ACCTIME` with a volume attribute is `EINVAL`.
- `fsgetpath` returns the length with the final zero; `ENOSPC` for a short buffer, `ENOENT` for an unknown identifier, `ENOTSUP`
  for an unknown volume.
- `pathconf` and `fpathconf` (191, 192) give the phone's answer for every name on a volume, `/dev`, a device, and a pipe or socket
  (`src/filesystem/include/filesystem/path_limits.hpp`).

## Not matched

- The root of the second volume has an identifier of its own in `stat`; the phone reports 2.
- A rename from one volume to another succeeds; the phone refuses it with `EXDEV`.
- On a Linux host the path of an identifier is found by a walk through the whole guest file system.
