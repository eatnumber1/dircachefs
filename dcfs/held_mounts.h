// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_HELD_MOUNTS_H_
#define DCFS_HELD_MOUNTS_H_

// The earlier mounts of a cache database that still live (row F1630): its
// held_mounts rows (schema.sql), each looked up in dcfs's own fusectl mount
// (bedrock/fusectl.h). Through a file a program holds open on such a mount it
// can change the source with no daemon to see it. A cache that knows of the
// mount keeps the files it may change unknown; a new cache would not, so
// nothing replaces a database while one lives: not a start over a cache of
// an older schema (RefuseColdStartOverLiveMount), nor fsck.dcfs's repair.

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "bedrock/fusectl.h"
#include "bedrock/sqlite.h"

namespace dcfs {

// The kernel's random per-boot UUID, which cache_state.boot_id holds of the
// last start: no connection of another boot lives. Read by path, before the
// mount.
absl::StatusOr<std::string> ReadBootId();

// The connections `held` (ListHeldMounts), each looked at once in `fusectl`
// (LookAtConnection): those that live, and the numbers of those that do not.
struct HeldMountsSeen {
  std::vector<DeadConnection> live;
  std::vector<uint32_t> gone;
};
HeldMountsSeen LookAtHeldMounts(std::span<const uint32_t> held,
                                const FileDescriptor &fusectl);

// The FUSE connections of earlier runs of the cache `db` that still live; the
// rows of the others are deleted. Before this run's mount: none of them can
// be this run's own.
absl::StatusOr<std::vector<DeadConnection>> LiveDeadConnections(
    sqlite3::Connection &db, const FileDescriptor &fusectl);

// The connections that `db`, of any schema, records of this boot: none if it
// has no held_mounts (older than schema 10, which first had it) or was last
// started on another boot (ReadBootId). An error if the table cannot be read
// by today's column, which every schema that had the table has, or if this
// boot's id cannot be read.
absl::StatusOr<std::vector<uint32_t>> HeldMountsOfThisBoot(
    sqlite3::Connection &db);

// Why nothing replaces a cache database while `live`, its earlier mounts, are
// not empty: a clause that names the first connection.
std::string LiveMountsClause(std::span<const DeadConnection> live);

// The programs that keep `live`, for the end of a refusal (NameMountHolders).
std::string LiveMountHolders(std::span<const DeadConnection> live);

// Refuses (FailedPrecondition, saying what to do) to replace `cache_db`,
// opened as `db`, with a cold cache while an earlier mount of it lives, or
// while its held_mounts cannot be read, so that none is known to be gone.
// `why` completes "Cache database ...". Only reads `db`. For
// StartFacts::may_start_cold.
absl::Status RefuseColdStartOverLiveMount(sqlite3::Connection &db,
                                          std::string_view cache_db,
                                          const FileDescriptor &fusectl,
                                          std::string_view why);

}  // namespace dcfs

#endif  // DCFS_HELD_MOUNTS_H_
