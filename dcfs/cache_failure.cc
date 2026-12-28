// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/cache_failure.h"

#include <fcntl.h>
#include <sys/types.h>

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
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/fusectl.h"
#include "bedrock/proc_file.h"
#include "bedrock/ret_check.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "dcfs/held_mounts.h"
#include "dcfs/migrate.h"
#include "dcfs/mount_dcfs.h"
#include "dcfs/sip_hash.h"

namespace dcfs {
namespace {

// The first line: this and the numbers, or kNotKnown.
constexpr std::string_view kConnections = "connections:";
constexpr std::string_view kNotKnown = " not known";

// The connections that the record `text` names; nullopt if it says that they
// are not known, or is cut short.
std::optional<std::vector<uint32_t>> ConnectionsIn(std::string_view text) {
  size_t end = text.find('\n');
  if (end == std::string_view::npos) return std::nullopt;
  std::string_view line = text.substr(0, end);
  if (!absl::ConsumePrefix(&line, kConnections)) return std::nullopt;
  std::vector<uint32_t> connections;
  for (std::string_view word : absl::StrSplit(line, ' ', absl::SkipEmpty())) {
    uint32_t number = 0;
    if (!absl::SimpleAtoi(word, &number)) return std::nullopt;
    connections.push_back(number);
  }
  return connections;
}

}  // namespace

CacheFailureRecord::CacheFailureRecord(FileDescriptor lock_dir,
                                       std::string_view cache_db)
    : dir_(std::move(lock_dir)),
      cache_db_(cache_db),
      // A path can be longer than a name, and has slashes. The key keeps
      // nothing secret: only root writes here.
      name_(absl::StrFormat("cache-%016x.failed",
                            SipHash(SipHashKey{}, BlobOf(cache_db)))) {}

absl::Status CacheFailureRecord::Write(
    const absl::Status &failure,
    std::optional<std::span<const uint32_t>> connections) {
  // Root's alone, as the lock files beside it are.
  constexpr mode_t kMode = 0600;
  std::string text =
      absl::StrCat(kConnections,
                   connections.has_value()
                       ? absl::StrCat(" ", absl::StrJoin(*connections, " "))
                       : kNotKnown,
                   "\n", cache_db_, ": ", failure.ToString(), "\n");
  ASSIGN_OR_RETURN(
      FileDescriptor file,
      BackingOpenat(dir_, name_,
                    O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC,
                    kMode),
      _ << "making " << Path());
  ASSIGN_OR_RETURN(size_t written, BackingWrite(file, text.data(), text.size()),
                   _ << "writing " << Path());
  RET_CHECK_EQ(written, text.size()) << "writing " << Path();
  is_made_ = true;
  return absl::OkStatus();
}

absl::StatusOr<std::optional<CacheFailure>> CacheFailureRecord::Read() const {
  absl::StatusOr<FileDescriptor> file =
      BackingOpenat(dir_, name_, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
  if (StatusToErrno(file.status()) == ENOENT) return std::nullopt;
  RETURN_IF_ERROR(file.status()) << "opening " << Path();
  ASSIGN_OR_RETURN(std::string text, ReadProcFile(*file),
                   _ << "reading " << Path());
  return CacheFailure{.connections = ConnectionsIn(text)};
}

absl::Status CacheFailureRecord::Remove() {
  RETURN_IF_ERROR(BackingUnlinkat(dir_, name_, 0)) << "removing " << Path();
  return absl::OkStatus();
}

std::string CacheFailureRecord::Path() const {
  return absl::StrCat(kDaemonLockDir, "/", name_);
}

std::string FailedCacheAdvice(std::string_view cache_db) {
  return absl::StrCat(
      "the disk of the cache failed a write since the last boot, so what the "
      "kernel shows of the cache may not be on the disk. Mend or replace the "
      "disk. Then reboot, which keeps the cache; or ",
      DeleteDatabaseAdvice(cache_db));
}

absl::Status RefuseFailedCache(CacheFailureRecord &record,
                               std::string_view cache_db,
                               const FileDescriptor &database,
                               const FileDescriptor &fusectl) {
  ASSIGN_OR_RETURN(std::optional<CacheFailure> failure, record.Read());
  if (!failure.has_value()) return absl::OkStatus();
  ASSIGN_OR_RETURN(struct stat st, BackingFstat(database));
  if (st.st_size != 0) {
    return FailedPreconditionErrorBuilder()
           << "Cache database " << cache_db
           << " is not used: " << FailedCacheAdvice(cache_db);
  }
  if (!failure->connections.has_value()) {
    return FailedPreconditionErrorBuilder()
           << "Cache database " << cache_db
           << " is new, and whether a dcfs mount of the one before it still "
              "lives is not known: reboot";
  }
  std::vector<DeadConnection> live =
      LookAtHeldMounts(*failure->connections, fusectl).live;
  if (!live.empty()) {
    return FailedPreconditionErrorBuilder()
           << "Cache database " << cache_db << " is new, but "
           << LiveMountsClause(live) << "; " << kUnmountBeforeDeleting
           << ", then mount again. If that connection is another filesystem's "
              "by now, delete "
           << record.Path() << " instead\n"
           << LiveMountHolders(live);
  }
  return record.Remove();
}

}  // namespace dcfs
