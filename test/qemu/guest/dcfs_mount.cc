// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/dcfs_mount.h"

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/strip.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {

absl::StatusOr<std::unique_ptr<DaemonMount> absl_nonnull> StartDcfsMount(
    MountSpec spec) {
  // A path as the daemon sees it: below its root, if it has one.
  auto inside = [&spec](const std::string &path) {
    return std::string(absl::StripPrefix(path, spec.root));
  };
  std::string options = absl::StrCat("cache_db=", inside(spec.cache_db),
                                     spec.foreground ? ",foreground" : "");
  for (const std::string &flag : spec.flags) {
    absl::StrAppend(&options, ",", flag);
  }
  for (const std::string &flag : spec.generic_flags) {
    absl::StrAppend(&options, ",", flag);
  }
  std::vector<std::string> argv = spec.run_under;
  if (argv.empty()) argv.emplace_back("mount.dcfs");
  argv.insert(argv.end(), spec.helper_flags.begin(), spec.helper_flags.end());
  argv.emplace_back("-o");
  argv.push_back(std::move(options));
  argv.push_back(inside(spec.source));
  argv.push_back(inside(spec.mountpoint));
  return DaemonMount::Start({.program = spec.run_under.empty()
                                            ? std::string(kDcfsBinary)
                                            : spec.run_under[0],
                             .argv = std::move(argv),
                             .type = "fuse.dcfs",
                             .mountpoint = std::move(spec.mountpoint),
                             .root = std::move(spec.root),
                             .log_to_socket = spec.log_to_socket});
}

}  // namespace dcfs
