// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/nfs_client.h"

#include <cerrno>
#include <string>
#include <string_view>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "dcfs/status.h"

namespace dcfs {

// Pinned: NfsFactsTest.TheMountTableNamesTheVersion
bool SpeaksNfs4(std::string_view options) {
  return !absl::c_linear_search(absl::StrSplit(options, ','), "vers=3");
}

absl::Status RefuseDirectoryDelegations(const absl::StatusOr<std::string> &read,
                                        const absl::Status &modules) {
  std::string found;
  if (read.ok()) {
    std::string_view setting = absl::StripAsciiWhitespace(*read);
    if (setting == "N") return absl::OkStatus();
    found = absl::StrCat("says \"", setting, "\"");
  } else if (StatusToErrno(read.status()) != ENOENT) {
    found = absl::StrCat("cannot be read (", read.status(), ")");
  } else {
    if (modules.ok()) return absl::OkStatus();
    return FailedPreconditionErrorBuilder()
           << "SOURCE is on NFS, and dcfs cannot ask whether the NFS client "
              "takes delegations of directories, as there is no "
           << kModulesDirectory << " (" << modules
           << "): mount sysfs on /sys and start again (dcfs does not support "
              "NFS yet in any case: README, \"Network backings\")";
  }
  return FailedPreconditionErrorBuilder()
         << "SOURCE is on NFS, and " << kDirectoryDelegationsFile << " "
         << found
         << ", not N: an NFS client that takes delegations of directories can "
            "go on showing a directory's old names after it has changed on the "
            "server; refusing to start: write N to that file, and \"options "
            "nfsv4 directory_delegations=N\" to a file in /etc/modprobe.d (or "
            "nfsv4.directory_delegations=N to the kernel's command line); then "
            "unmount every mount of that export or of a directory in it, those "
            "in containers too, and mount SOURCE again, or start the machine "
            "again, as a mount that was in use may have old names already "
            "(dcfs does not support NFS yet in any case: README, \"Network "
            "backings\")";
}

}  // namespace dcfs
