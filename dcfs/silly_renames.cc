// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/silly_renames.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/log/log.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/fd.h"
#include "bedrock/proc_file.h"
#include "bedrock/status.h"

namespace dcfs {
namespace {

// Whether `line` begins the block of an NFS mount whose numbers are in the
// order below: "device D mounted on P with fstype nfs4 statvers=1.1"
// (fs/proc_namespace.c:show_vfsstat, fs/nfs/super.c:nfs_show_stats; a space in
// a name is escaped).
// Pinned: NfsFactsTest.TheSillyRenameCountSaysWhetherARemovalMadeANfsName
bool BeginsAnNfsMount(std::string_view line) {
  return absl::StartsWith(line, "device ") &&
         (absl::StrContains(line, " with fstype nfs4 statvers=1.1") ||
          absl::StrContains(line, " with fstype nfs statvers=1.1"));
}

}  // namespace

absl::StatusOr<uint64_t> SillyRenamesIn(std::string_view mountstats) {
  // Of the numbers after "events:", those of enum nfs_stat_eventcounters
  // (include/linux/nfs_iostat.h: "User-space visible declarations").
  // Pinned: NfsFactsTest.TheSillyRenameCountSaysWhetherARemovalMadeANfsName
  constexpr size_t kSillyRename = 21;
  bool in_block = false;
  for (std::string_view line : absl::StrSplit(mountstats, '\n')) {
    if (absl::StartsWith(line, "device ")) in_block = BeginsAnNfsMount(line);
    line = absl::StripLeadingAsciiWhitespace(line);
    if (!in_block || !absl::ConsumePrefix(&line, "events:")) continue;
    std::vector<std::string_view> events =
        absl::StrSplit(line, ' ', absl::SkipWhitespace());
    uint64_t count = 0;
    if (events.size() <= kSillyRename ||
        !absl::SimpleAtoi(events[kSillyRename], &count)) {
      return FailedPreconditionErrorBuilder()
             << "the NFS client shows its counts as: " << line;
    }
    return count;
  }
  return NotFoundErrorBuilder() << "no counts of an NFS mount";
}

absl::StatusOr<SillyRenames> SillyRenames::Make(FileDescriptor mountstats) {
  ASSIGN_OR_RETURN(std::string text, ReadProcFile(mountstats));
  ASSIGN_OR_RETURN(uint64_t count, SillyRenamesIn(text));
  return SillyRenames(std::move(mountstats), count);
}

bool SillyRenames::MayHaveMadeOne() {
  absl::StatusOr<uint64_t> count = [&]() -> absl::StatusOr<uint64_t> {
    ASSIGN_OR_RETURN(std::string text, ReadProcFile(mountstats_));
    return SillyRenamesIn(text);
  }();
  if (!count.ok()) {
    LOG(WARNING) << "could not ask the NFS client whether it kept a removed "
                    "file by a name of its own: "
                 << count.status();
    return true;
  }
  return std::exchange(count_, *count) != *count;
}

}  // namespace dcfs
