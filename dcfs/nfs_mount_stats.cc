// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/nfs_mount_stats.h"

#include <string_view>

#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"

namespace dcfs {
namespace {

// Whether `line`, of a device, begins the block of an NFS mount whose numbers
// are in the order that dcfs knows: "device D mounted on P with fstype nfs4
// statvers=1.1" (fs/proc_namespace.c:show_vfsstat,
// fs/nfs/super.c:nfs_show_stats; a space in a name is escaped).
// Pinned: NfsFactsTest.TheSillyRenameCountSaysWhetherARemovalMadeANfsName
bool BeginsAnNfsMount(std::string_view line) {
  return absl::StrContains(line, " with fstype nfs4 statvers=1.1") ||
         absl::StrContains(line, " with fstype nfs statvers=1.1");
}

}  // namespace

absl::StatusOr<std::string_view> NfsMountStat(std::string_view mountstats,
                                              std::string_view name) {
  bool in_block = false;
  for (std::string_view line : absl::StrSplit(mountstats, '\n')) {
    if (absl::StartsWith(line, "device ")) in_block = BeginsAnNfsMount(line);
    line = absl::StripAsciiWhitespace(line);
    if (in_block && absl::ConsumePrefix(&line, name)) {
      return absl::StripLeadingAsciiWhitespace(line);
    }
  }
  return NotFoundErrorBuilder() << "no " << name << " of an NFS mount";
}

}  // namespace dcfs
