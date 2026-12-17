// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The disk images uml_runner makes for a UML guest: formatted by the pinned
// mkfs tools, and copied for each boot (row F1540).
//
// Two boots of a seeded `time-travel=ext` guest log the same bytes only from
// the same disk, so uml_runner formats each disk once and gives each boot a
// copy. ext4 is also pinned to the seed (UmlMakeImage); no option pins xfs or
// btrfs, which differ from run to run (test/qemu/README.md, "uml_images.h").
#ifndef TEST_QEMU_UML_IMAGES_H_
#define TEST_QEMU_UML_IMAGES_H_

#include <string>
#include <string_view>
#include <vector>

#include "test/qemu/uml_verdict.h"

namespace dcfs {

// A process's environment, one "NAME=value" string for each variable.
using UmlEnvironment = std::vector<std::string>;

// Gives `name` the value `value` in `environment`, replacing an earlier one.
void UmlSetEnvironment(UmlEnvironment *environment, std::string_view name,
                       std::string_view value);

// The paths of the mkfs tools and what they are told (uml_runner's --mke2fs,
// --mke2fs-conf, --mkfs-xfs, --mkfs-xfs-options and --mkfs-btrfs).
struct UmlMkfsTools {
  std::string mke2fs;
  std::string mke2fs_conf;
  std::string mkfs_xfs;
  std::string mkfs_xfs_options;
  std::string mkfs_btrfs;
};

// A UUID (version 4 layout, lower case) that is a function of `seed`, the
// disk's letter and `purpose`: stable across runs and processes, and
// different for two disks of one seed.
std::string UmlSeededUuid(std::string_view seed, char disk_letter,
                          std::string_view purpose);

// The ext4 mke2fs words that make an image a function of the seed: its UUID
// and its directory hash seed. Empty for an empty `seed`.
std::vector<std::string> UmlExt4Pins(std::string_view seed, char disk_letter);

// The time mke2fs puts in a pinned image (E2FSPROGS_FAKE_TIME: seconds since
// the epoch).
inline constexpr std::string_view kUmlExt4FakeTime = "1700000000";

// Makes `path`: a sparse file of the disk's size, formatted by the tool for
// its fstype ("raw" is left as it is). A non-empty `seed` pins what an ext4
// image would otherwise take from the clock and the randomness (the other
// file systems cannot be pinned: see above). "" on success, else why not.
std::string UmlMakeImage(const UmlMkfsTools &tools,
                         const UmlEnvironment &environment, const UmlDisk &disk,
                         const std::string &path, std::string_view seed);

// Copies the image `from` to `to` (replacing it) as a file the owner may
// write: the same size, the same bytes, and a hole wherever `from` has one,
// so a 320 MiB image of a few MiB of data costs a few MiB. "" on success, else
// why not.
std::string UmlCopySparseImage(const std::string &from, const std::string &to);

}  // namespace dcfs

#endif  // TEST_QEMU_UML_IMAGES_H_
