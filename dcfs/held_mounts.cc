// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/held_mounts.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "bedrock/fd.h"
#include "bedrock/fusectl.h"
#include "bedrock/proc_file.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "dcfs/migrate.h"
#include "dcfs/mount_holders.h"

namespace dcfs {

absl::StatusOr<std::string> ReadBootId() {
  ASSIGN_OR_RETURN(std::string text,
                   ReadProcFile("/proc/sys/kernel/random/boot_id"));
  return std::string(absl::StripAsciiWhitespace(text));
}

HeldMountsSeen LookAtHeldMounts(std::span<const uint32_t> held,
                                const FileDescriptor &fusectl) {
  HeldMountsSeen seen;
  for (uint32_t number : held) {
    std::optional<DeadConnection> connection =
        LookAtConnection(fusectl, number);
    if (connection.has_value()) {
      seen.live.push_back(*connection);
    } else {
      seen.gone.push_back(number);
    }
  }
  return seen;
}

absl::StatusOr<std::vector<DeadConnection>> LiveDeadConnections(
    sqlite3::Connection &db, const FileDescriptor &fusectl) {
  ASSIGN_OR_RETURN(std::vector<uint32_t> held, ListHeldMounts(db));
  HeldMountsSeen seen = LookAtHeldMounts(held, fusectl);
  for (uint32_t number : seen.gone) {
    RETURN_IF_ERROR(RemoveHeldMount(db, number));
  }
  return seen.live;
}

absl::StatusOr<std::vector<uint32_t>> HeldMountsOfThisBoot(
    sqlite3::Connection &db) {
  ASSIGN_OR_RETURN(bool has_table, HasHeldMounts(db));
  if (!has_table) return std::vector<uint32_t>();
  ASSIGN_OR_RETURN(std::string boot_id, ReadBootId());
  // A boot id that cannot be read, or was never written, is no evidence of
  // another boot.
  absl::StatusOr<std::optional<std::string>> last = GetBootId(db);
  if (last.ok() && last->has_value() && **last != boot_id) {
    return std::vector<uint32_t>();
  }
  return ListHeldMounts(db);
}

namespace {

std::vector<uint32_t> Numbers(std::span<const DeadConnection> connections) {
  std::vector<uint32_t> numbers;
  for (const DeadConnection &connection : connections) {
    numbers.push_back(connection.number);
  }
  return numbers;
}

}  // namespace

std::string LiveMountsClause(std::span<const DeadConnection> live) {
  return absl::StrCat(
      "a program may still write through an earlier dcfs mount of it, which a "
      "new cache would not know (its FUSE connection, ",
      live.front().number, " in /sys/fs/fuse/connections, is still there)");
}

std::string LiveMountHolders(std::span<const DeadConnection> live) {
  return NameMountHolders(Numbers(live), kProcRoot);
}

absl::Status RefuseColdStartOverLiveMount(sqlite3::Connection &db,
                                          std::string_view cache_db,
                                          const FileDescriptor &fusectl,
                                          std::string_view why) {
  absl::StatusOr<std::vector<uint32_t>> held = HeldMountsOfThisBoot(db);
  // The cache's disk failing is no fault of the file, nor cured by deleting it,
  // and SQLite may call that corrupt.
  if (!held.ok()) {
    if (sqlite3::IsStorageFailure(held.status()) ||
        !SaysDamage(held.status())) {
      return held.status();
    }
    return FailedPreconditionErrorBuilder()
           << "Cache database " << cache_db << " " << why
           << ", and whether an earlier dcfs mount of it still lives cannot be "
              "read ("
           << held.status() << "); " << DeleteDatabaseAdvice(cache_db);
  }
  std::vector<DeadConnection> live = LookAtHeldMounts(*held, fusectl).live;
  if (live.empty()) return absl::OkStatus();
  return FailedPreconditionErrorBuilder()
         << "Cache database " << cache_db << " " << why
         << ", so this start would replace it with a cold cache, but "
         << LiveMountsClause(live) << "; " << kUnmountBeforeDeleting
         << ", then mount again. If that connection is another filesystem's by "
            "now, delete the database "
         << cache_db << " instead\n"
         << LiveMountHolders(live);
}

}  // namespace dcfs
