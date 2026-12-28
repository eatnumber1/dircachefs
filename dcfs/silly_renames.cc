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
#include "absl/strings/numbers.h"
#include "absl/strings/str_split.h"
#include "bedrock/fd.h"
#include "bedrock/proc_file.h"
#include "bedrock/status.h"
#include "dcfs/nfs_mount_stats.h"

namespace dcfs {

absl::StatusOr<uint64_t> SillyRenamesIn(std::string_view mountstats) {
  // Of the numbers after "events:", those of enum nfs_stat_eventcounters
  // (include/linux/nfs_iostat.h: "User-space visible declarations").
  // Pinned: NfsFactsTest.TheSillyRenameCountSaysWhetherARemovalMadeANfsName
  constexpr size_t kSillyRename = 21;
  ASSIGN_OR_RETURN(std::string_view line, NfsMountStat(mountstats, "events:"));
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

namespace {

absl::StatusOr<uint64_t> CountNow(const FileDescriptor &mountstats) {
  ASSIGN_OR_RETURN(std::string text, ReadProcFile(mountstats));
  return SillyRenamesIn(text);
}

}  // namespace

absl::StatusOr<SillyRenames> SillyRenames::Make(FileDescriptor mountstats) {
  ASSIGN_OR_RETURN(uint64_t count, CountNow(mountstats));
  return SillyRenames(std::move(mountstats), count);
}

bool SillyRenames::MayHaveMadeOne() {
  absl::StatusOr<uint64_t> count = CountNow(mountstats_);
  if (!count.ok()) {
    LOG(WARNING) << "could not ask the NFS client whether it kept a removed "
                    "file by a name of its own: "
                 << count.status();
    return true;
  }
  return std::exchange(count_, *count) != *count;
}

}  // namespace dcfs
