// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/mount_flags.h"

#include <sys/statvfs.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"

namespace dcfs {

MountFlags MountFlagsOf(const struct statvfs &vfs) {
  return {.nosuid = (vfs.f_flag & ST_NOSUID) != 0,
          .nodev = (vfs.f_flag & ST_NODEV) != 0,
          .noexec = (vfs.f_flag & ST_NOEXEC) != 0};
}

namespace {

// The flag after `backing_has` and what was asked of it, or the refusal of a
// looser request than the backing allows, naming `looser`.
absl::StatusOr<bool> ApplyOne(bool backing_has, FlagRequest request,
                              std::string_view looser,
                              std::string_view stricter) {
  if (request == FlagRequest::kLooser && backing_has) {
    return absl::InvalidArgumentError(
        absl::StrCat(looser, " is refused: the backing mount is ", stricter,
                     ", and dcfs mounts no looser than the backing"));
  }
  return backing_has || request == FlagRequest::kStricter;
}

}  // namespace

absl::StatusOr<MountFlags> ApplyRequest(const MountFlags &backing,
                                        const MountFlagRequest &request) {
  MountFlags flags;
  ASSIGN_OR_RETURN(flags.nosuid,
                   ApplyOne(backing.nosuid, request.nosuid, "suid", "nosuid"));
  ASSIGN_OR_RETURN(flags.nodev,
                   ApplyOne(backing.nodev, request.nodev, "dev", "nodev"));
  ASSIGN_OR_RETURN(flags.noexec,
                   ApplyOne(backing.noexec, request.noexec, "exec", "noexec"));
  return flags;
}

std::vector<std::string> LibfuseMountFlags(const MountFlags &flags) {
  return {flags.nosuid ? "nosuid" : "suid", flags.nodev ? "nodev" : "dev",
          flags.noexec ? "noexec" : "exec"};
}

// Not yet: libfuse still mounts (F440 slice f's next commit).
uint64_t MountFlagWord(const MountFlags & /*flags*/, bool /*read_only*/) {
  return 0;
}

}  // namespace dcfs
