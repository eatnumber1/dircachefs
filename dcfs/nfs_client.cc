// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/nfs_client.h"

#include <sys/types.h>

#include <cerrno>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/credentials.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "dcfs/as_caller.h"
#include "dcfs/nfs_mount_stats.h"

namespace dcfs {

namespace {

constexpr std::string_view kNoSupportYet =
    " (dcfs does not support NFS yet in any case: dcfs(8), \"Network "
    "backings\")";

// The value of the option `key` ("vers=") in `shown`, if it is there.
std::optional<std::string_view> ValueOf(
    const std::vector<std::string_view> &shown, std::string_view key) {
  for (std::string_view option : shown) {
    if (absl::ConsumePrefix(&option, key)) return option;
  }
  return std::nullopt;
}

// Whether `version` is 4.1 or a later 4.
bool IsSupportedVersion(std::string_view version) {
  uint32_t minor = 0;
  return absl::ConsumePrefix(&version, "4.") &&
         absl::SimpleAtoi(version, &minor) && minor >= 1;
}

absl::Status RefuseOption(std::string_view shown, std::string_view why,
                          std::string_view instead) {
  return FailedPreconditionErrorBuilder()
         << "SOURCE is on NFS, mounted with " << shown << ": " << why
         << "; refusing to start: unmount SOURCE and mount it with " << instead
         << kNoSupportYet;
}

}  // namespace

absl::Status RefuseMountOptions(std::string_view options) {
  std::vector<std::string_view> shown = absl::StrSplit(options, ',');
  // Pinned: NfsFactsTest.TheMountTableNamesTheVersion
  std::optional<std::string_view> version = ValueOf(shown, "vers=");
  if (!version.has_value() || !IsSupportedVersion(*version)) {
    return RefuseOption(
        version.has_value() ? absl::StrCat("vers=", *version) : "no vers=",
        "dcfs needs NFSv4.1 or a later 4", "vers=4.2 (or 4.1)");
  }
  for (std::string_view soft : {"soft", "softerr"}) {
    if (absl::c_linear_search(shown, soft)) {
      return RefuseOption(soft,
                          "a request that the server does not answer in time "
                          "fails, and the server may still carry it out later",
                          "hard");
    }
  }
  if (absl::c_linear_search(shown, "softreval")) {
    return RefuseOption("softreval",
                        "while the server does not answer, the client shows "
                        "what it knew before, and dcfs would record that",
                        "hard, and without softreval");
  }
  // Linux v6.12 has no such option, and no such errors.
  std::string_view fatal = ValueOf(shown, "fatal_neterrors=").value_or("none");
  if (fatal != "none") {
    return RefuseOption(absl::StrCat("fatal_neterrors=", fatal),
                        "requests fail while the network is away, and not only "
                        "wait (the default in a container)",
                        "fatal_neterrors=none, once every other mount of that "
                        "server in this network namespace is unmounted too, as "
                        "the first of them sets it for all");
  }
  std::optional<std::string_view> security = ValueOf(shown, "sec=");
  if (security != "sys") {
    return RefuseOption(
        security.has_value() ? absl::StrCat("sec=", *security) : "no sec=",
        "the server has to know users by their numbers, as dcfs does, and as "
        "root what root asks",
        "sec=sys");
  }
  return absl::OkStatus();
}

absl::Status RefuseIdsByName(const absl::StatusOr<std::string> &read) {
  std::string found;
  if (read.ok()) {
    std::string_view setting = absl::StripAsciiWhitespace(*read);
    if (setting == "Y") return absl::OkStatus();
    found = absl::StrCat("says \"", setting, "\"");
  } else {
    found = absl::StrCat("cannot be read (", read.status(), ")");
  }
  return FailedPreconditionErrorBuilder()
         << "SOURCE is on NFS, and " << kNumericIdsFile << " " << found
         << ", not Y: the NFS client may send users' names in place of their "
            "numbers, and a file could get another owner; refusing to start: "
            "write Y to that file, take nfs4_disable_idmapping=N out of "
            "/etc/modprobe.d and the kernel's command line; then unmount every "
            "mount of that export or of a directory in it, those in containers "
            "too, and mount SOURCE again, as a mount keeps what the file said "
            "when it was made"
         << kNoSupportYet;
}

absl::Status RefuseMountWithIdsByName(
    const absl::StatusOr<std::string> &mountstats) {
  RETURN_IF_ERROR(mountstats.status());
  // NFS_CAP_UIDGID_NOMAP of the capabilities that nfs_show_stats prints
  // ("caps=0x3ffbffff,wtmult=512,..."), the same bit in Linux v6.12, v6.18 and
  // v7.3 (include/linux/nfs_fs_sb.h).
  // Pinned: NfsFactsTest.AMountShowsWhetherItSendsIdsAsNumbers
  constexpr uint32_t kIdsAsNumbers = uint32_t{1} << 15;
  ASSIGN_OR_RETURN(std::string_view shown, NfsMountStat(*mountstats, "caps:"));
  std::string_view number = shown.substr(0, shown.find(','));
  uint32_t caps = 0;
  if (!absl::ConsumePrefix(&number, "caps=") ||
      !absl::SimpleHexAtoi(number, &caps)) {
    return FailedPreconditionErrorBuilder()
           << "SOURCE is on NFS, and the NFS client shows what the mount can "
              "do as: "
           << shown << kNoSupportYet;
  }
  if ((caps & kIdsAsNumbers) != 0) return absl::OkStatus();
  return FailedPreconditionErrorBuilder()
         << "SOURCE is on NFS, and its mount sends users' names in place of "
            "their numbers, so a file could get another owner: it was made "
            "while "
         << kNumericIdsFile
         << " said N, or its server has refused a number since (the kernel's "
            "log then says \"does not accept raw uid/gids\"); refusing to "
            "start: let the server take numbers (for Linux's, Y in "
            "/sys/module/nfsd/parameters/nfs4_disable_idmapping), unmount "
            "every mount of that export or of a directory in it, those in "
            "containers too, and mount SOURCE again"
         << kNoSupportYet;
}

absl::Status RemoveNobodysXattr(const FileDescriptor &directory) {
  // nogroup, which a squashed root has already: it lets nobody write more.
  constexpr gid_t kNoGroup = 65534;
  Credentials root = {
      .uid = 0, .gid = 0, .groups = {kNoGroup}, .capabilities = {}};
  return AsCaller(root, [&directory] {
    return BackingRemovexattr(ProcFdPath(directory),
                              "user.dcfs.is_root_squashed");
  });
}

absl::Status RefuseSquashedRoot(const absl::Status &removal) {
  if (CarriedErrno(removal) != EACCES) return absl::OkStatus();
  return FailedPreconditionErrorBuilder()
         << "SOURCE is on NFS, and its server takes this machine's root for "
            "another user ("
         << removal
         << "): dcfs reads and writes as root; refusing to start: export "
            "SOURCE with no_root_squash and without all_squash (exports(5): "
            "root_squash is the default), and mount it again"
         << kNoSupportYet;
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
           << "): mount sysfs on /sys and start again" << kNoSupportYet;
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
            "again, as a mount that was in use may have old names already"
         << kNoSupportYet;
}

}  // namespace dcfs
