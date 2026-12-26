// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_THIRD_PARTY_DEBIAN_DEBS_LOCK_H_
#define DCFS_THIRD_PARTY_DEBIAN_DEBS_LOCK_H_

#include <string>
#include <string_view>

#include "absl/status/statusor.h"

namespace dcfs {

// The .deb files of the dependency set `set` (an apt.install of MODULE.bazel),
// one sorted line `<file name> <sha256>` each: the packages the set names and
// all that they depend on, from `module_lock`, the text of MODULE.bazel.lock.
// A set that is not there, and a package that no repository fetches, are
// errors. debs.lock and trixie_*.lock hold this text, checked in so that a
// change of pin is a diff to review.
absl::StatusOr<std::string> LockedDebs(std::string_view module_lock,
                                       std::string_view set);

// The text of pinned.json, from which pinned.bzl makes the repositories of the
// Debian packages: what the resolver recorded in `module_lock` for the package
// sets of MODULE.bazel. A lock with no set, or with sets that were not resolved
// together, is an error.
absl::StatusOr<std::string> PinnedPackages(std::string_view module_lock);

}  // namespace dcfs

#endif  // DCFS_THIRD_PARTY_DEBIAN_DEBS_LOCK_H_
