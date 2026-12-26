// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/xfstests_mount_options.h"

#include <sys/mount.h>  // IWYU pragma: keep (MS_* macros)

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_builder.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/status.h"
#include "dcfs/mount_dcfs.h"
#include "dcfs/mounts_below.h"

namespace dcfs {

bool IsRemount(std::span<const std::string> args) {
  for (size_t i = 0; i + 1 < args.size(); ++i) {
    if (args[i] != "-o") continue;
    for (std::string_view option : absl::StrSplit(args[i + 1], ',')) {
      if (option == "remount") return true;
    }
  }
  return false;
}

absl::StatusOr<uint64_t> TimeFlags(std::string_view times) {
  uint64_t flags = 0;
  for (std::string_view option :
       absl::StrSplit(times, ',', absl::SkipEmpty())) {
    if (option == "noatime") {
      flags |= MS_NOATIME;
    } else if (option == "relatime") {
      flags |= MS_RELATIME;
    } else if (option == "strictatime") {
      flags |= MS_STRICTATIME;
    } else if (option == "nodiratime") {
      flags |= MS_NODIRATIME;
    } else if (option == "lazytime") {
      flags |= MS_LAZYTIME;
    } else if (option == "nosuid") {
      flags |= MS_NOSUID;
    } else if (option != "diratime") {
      return InvalidArgumentErrorBuilder()
             << "DCFS_XFSTESTS_TIMES: unknown option " << option;
    }
  }
  return flags;
}

absl::StatusOr<Backing> BackingOf(std::string_view backings,
                                  std::string_view source) {
  std::string_view dir = source.substr(0, source.rfind('/'));
  for (std::string_view entry :
       absl::StrSplit(backings, ',', absl::SkipEmpty())) {
    std::pair<std::string_view, std::string_view> dir_dev =
        absl::StrSplit(entry, absl::MaxSplits('=', 1));
    if (dir_dev.first == dir) {
      return Backing{.dir = std::string(dir_dev.first),
                     .device = std::string(dir_dev.second)};
    }
  }
  return FailedPreconditionErrorBuilder()
         << "the dcfs source " << source
         << " is not in a backing directory DCFS_BACKINGS names (" << backings
         << ")";
}

absl::StatusOr<std::string> MountedType(std::string_view mountinfo,
                                        std::string_view dir) {
  std::optional<MountEntry> mounted = TopmostMountEntry(mountinfo, dir);
  if (!mounted.has_value()) {
    return FailedPreconditionErrorBuilder()
           << "the backing directory " << dir << " is not a mount point";
  }
  return mounted->fstype;
}

std::optional<std::string> DcfsMountPoint(std::string_view mountinfo,
                                          std::string_view source) {
  // A line's fields up to the optional ones: mount ID, parent ID,
  // major:minor, root, mount point and mount options (proc_pid_mountinfo(5)
  // fields 1 to 6); after the optional ones, "-", the type and the source.
  constexpr size_t kFixedFields = 6;
  constexpr size_t kMountPoint = 4;
  std::optional<std::string> mount_point;
  for (std::string_view line :
       absl::StrSplit(mountinfo, '\n', absl::SkipEmpty())) {
    std::vector<std::string_view> fields =
        absl::StrSplit(line, ' ', absl::SkipEmpty());
    for (size_t i = kFixedFields; i + 2 < fields.size(); ++i) {
      if (fields[i] != "-") continue;
      if (fields[i + 1] == "fuse.dcfs" &&
          UnescapeMountinfoPath(fields[i + 2]) == source) {
        mount_point = UnescapeMountinfoPath(fields[kMountPoint]);
      }
      break;
    }
  }
  return mount_point;
}

bool DcfsMountListed(std::string_view mountinfo, std::string_view source) {
  return DcfsMountPoint(mountinfo, source).has_value();
}

absl::StatusOr<std::string> CgroupProcsPath(std::string_view cost_cgroup) {
  if (cost_cgroup.empty()) {
    return FailedPreconditionErrorBuilder()
           << "COST_CGROUP is not set: the daemon's CPU time would go "
              "uncounted";
  }
  return absl::StrCat(cost_cgroup, "/cgroup.procs");
}

absl::StatusOr<bool> UnmountVerdict(const absl::Status &unmounted,
                                    bool dcfs_mount_listed,
                                    const Backing &backing) {
  if (unmounted.ok()) return true;
  if (StatusToErrno(unmounted) != EBUSY) {
    return absl::StatusBuilder(unmounted)
           << "unmounting the backing filesystem at " << backing.dir;
  }
  if (dcfs_mount_listed) return false;
  return FailedPreconditionErrorBuilder()
         << "the backing filesystem at " << backing.dir
         << " is busy and no dcfs mount of its source is listed";
}

absl::Status RemountVerdict(const absl::Status &claim,
                            const absl::Status &mounted,
                            const Backing &backing) {
  std::string restored =
      mounted.ok() ? absl::StrCat(backing.dir, " is mounted on it again")
                   : absl::StrCat("mounting it at ", backing.dir,
                                  " again failed (", mounted.ToString(),
                                  "), so ", backing.dir, " is left unmounted");
  if (claim.ok()) {
    if (mounted.ok()) return absl::OkStatus();
    return absl::StatusBuilder(mounted) << "mounting " << backing.device
                                        << " at " << backing.dir << " again";
  }
  if (StatusToErrno(claim) != EBUSY) {
    return absl::StatusBuilder(claim)
           << "opening " << backing.device << " exclusively after "
           << backing.dir << " was unmounted; " << restored;
  }
  return FailedPreconditionErrorBuilder()
         << "a superblock still holds " << backing.device << " after "
         << backing.dir << " was unmounted: " << restored
         << ", and this mount fails";
}

}  // namespace dcfs
