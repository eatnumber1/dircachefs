// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Which guest scripts a guest script needs in its guest: the ones it names,
// and the ones those name in turn (row F1479). make_scripts_archive, run in the
// action that builds a test's scripts archive, reads the scripts and makes
// the archive and the list of what it holds, so no list of dependencies is
// kept by hand and a change to a script no test names changes no archive.
#ifndef TEST_QEMU_GUEST_CLOSURE_H_
#define TEST_QEMU_GUEST_CLOSURE_H_

#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"

namespace dcfs {

// The text of each guest script, by file name ("lib.sh", "init").
using GuestClosureTexts = std::map<std::string, std::string>;

// The files of `texts` that `text` names in a line that is not a comment: a
// word that is a file name, whether the script sources it, runs it or passes
// it on. This is what the archive holds. Sorted.
std::vector<std::string> GuestClosureNames(std::string_view text,
                                           const GuestClosureTexts &texts);

// The files each of `texts` but "init" needs, every one it names and every
// one those name, itself left out; by file name, sorted.
std::map<std::string, std::vector<std::string>> GuestClosures(
    const GuestClosureTexts &texts);

struct GuestClosureScripts {
  // The uncompressed cpio archive of the scripts the guest gets after the
  // image: /tests/<name> for each of `list` that the image does not hold.
  std::string archive;
  // The file names of the test's scripts and everything they need, those of
  // the image too. Sorted.
  std::vector<std::string> list;
};

// What the guest of the test that runs `script` (a file name) gets: the
// script, its closure, and the scripts guest/init adds for RAM disks
// (ramdisk_lib.sh) and a systemd image (systemd_install.sh), less `image`,
// the scripts the image holds. An error if guest/init names a script other
// than those of `image` and the two, if an image script needs another, or if
// `script` is not one of `texts`. An empty `script` is a test that runs a
// binary of its systemd image: the archive holds what the image needs alone.
absl::StatusOr<GuestClosureScripts> GuestClosureScriptsFor(
    const GuestClosureTexts &texts, std::string_view script, bool ram_disks,
    bool systemd, const std::vector<std::string> &image);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_CLOSURE_H_
