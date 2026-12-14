// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the guest needs of its busybox, Alpine's busybox-static:
// it is statically linked and has every applet the guest scripts use (grep
// test/qemu/guest/*.sh and guest/init before adding or removing one in
// busybox_check.cc). Alpine's busybox replaced a source build whose Kconfig
// fragment chose the applets; now the package's choice is checked against
// what the guests need.
#ifndef DCFS_THIRD_PARTY_ALPINE_BUSYBOX_CHECK_H_
#define DCFS_THIRD_PARTY_ALPINE_BUSYBOX_CHECK_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"

namespace dcfs::busybox {

// The guest scripts' needs, by hand: a missing applet is a gap in Alpine's
// package for this branch, or a new need to add to the list.
const std::vector<std::string> &RequiredApplets();

// The required applets that `list` (the output of `busybox --list`, one applet
// a line) does not have, in the order of RequiredApplets().
std::vector<std::string> MissingApplets(std::string_view list);

// The message of the applet check: that the list is missing required applets
// and which, or empty if none is missing.
std::string MissingAppletsMessage(std::string_view list);

// Whether the ELF file at `path` has no PT_INTERP segment, which is what
// "statically linked" means (a static-pie executable has none either).
absl::StatusOr<bool> IsStaticallyLinked(std::string_view path);

}  // namespace dcfs::busybox

#endif  // DCFS_THIRD_PARTY_ALPINE_BUSYBOX_CHECK_H_
