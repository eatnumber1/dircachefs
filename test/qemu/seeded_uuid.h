// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The UUID and the directory hash seed a test disk's ext4 is formatted with,
// derived from a seed and the disk's letter, so that the order of a directory
// listing and the inode numbers reached through it are the same in every run
// (rows F1540 and F4017). The UML images (uml_images.h) and run-qemu.sh
// (through pressure_probe --mke2fs-words) use this one derivation.
#ifndef TEST_QEMU_SEEDED_UUID_H_
#define TEST_QEMU_SEEDED_UUID_H_

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dcfs {

// A UUID (version 4 layout, lower case) that is a function of `seed`, the
// disk's letter and `purpose`: stable across runs and processes, and
// different for two disks of one seed.
std::string UmlSeededUuid(std::string_view seed, char disk_letter,
                          std::string_view purpose);

// The ext4 mke2fs words that make an image a function of the seed: its UUID
// and its directory hash seed. Empty for an empty `seed`.
std::vector<std::string> UmlExt4Pins(std::string_view seed, char disk_letter);

// The same for a named device ("vdb", "sdb"): the whole name is the
// distinguisher, so two disks of one guest never share a UUID.
std::string UmlSeededUuid(std::string_view seed, std::string_view disk,
                          std::string_view purpose);

// `words` (mke2fs options) with the pins of the seed and the device: -U, and
// the hash seed in the one -E (mke2fs takes the last -E alone), which is added
// at the end if `words` has none.
std::vector<std::string> UmlExt4Words(std::string_view seed,
                                      std::string_view disk,
                                      std::vector<std::string> words);

// The whole argument list (after the tool) of the mkfs tool of `fstype`
// ("ext4", "xfs" or "btrfs") for the device `disk`: -q, -f (-F -t ext4 for
// ext4), `words`, and the UUID (xfs: -m uuid=, btrfs: -U) from the seed. For
// xfs the words are comma lists. Nothing for another fstype.
std::optional<std::vector<std::string>> UmlMkfsWords(
    std::string_view seed, std::string_view fstype, std::string_view disk,
    const std::vector<std::string> &words);

}  // namespace dcfs

#endif  // TEST_QEMU_SEEDED_UUID_H_
