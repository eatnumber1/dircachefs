// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// What the stand-ins of //tools/parser_proof say of UpdateAttr
// (dcfs/metadata_cache.cc), over the real SQLite. If it says OK there was such
// a row, whose attributes are now the statx's and known, or as they were and
// not known where a time of the statx is no time; if it says NotFound there was
// none; any other error is of a call that failed. Without OK the row is as it
// was, and every other one always is. A run is of every nodeid, or, with
// A_CALL_FAILS, of a file while any one system call fails with EIO.
#include <linux/stat.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>

#include <cstdint>
#include <ctime>
#include <span>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "bedrock/proof/crucible.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "tools/sqlite_proof/proof_only/cache_world.h"
#include "tools/sqlite_proof/proof_only/os_ghost.h"

namespace dcfs {
namespace {

#ifdef A_CALL_FAILS
constexpr std::span<const WorldRow> kRows = std::span(kWorldRows).last<1>();
#else
constexpr std::span<const WorldRow> kRows = kWorldRows;
#endif

// What the statx says: of a file; of a directory with an access time before the
// one that inode 3 has, and no time of birth; or a time that is no time. One a
// run: of all of them at once a run takes 29 GB.
enum class Kind : uint8_t { kFile, kDirectory, kNoTime };
#ifdef A_DIRECTORY
constexpr Kind kKind = Kind::kDirectory;
#elif defined(NO_TIME)
constexpr Kind kKind = Kind::kNoTime;
#else
constexpr Kind kKind = Kind::kFile;
#endif

// What the row of an inode says after it, but what was the row's own.
constexpr WorldRow kOfFile = {
    .valid = true,
    .mode = 0100600,
    .nlink = 50,
    .uid = 51,
    .gid = 52,
    .rdev = 53,
    .size = (int64_t{1} << 41) + 54,
    .blocks = 55,
    .blksize = 56,
    .times = {.atime = {.tv_sec = 20, .tv_nsec = 57},
              .mtime = {.tv_sec = 58, .tv_nsec = 59},
              .ctime = {.tv_sec = 60, .tv_nsec = 61},
              .btime = {.tv_sec = 62, .tv_nsec = 63}}};

constexpr int64_t kNoNanoseconds = 1'000'000'000;

struct statx TheStatx() {
  auto time = [](timespec at) {
    struct statx_timestamp stamp = {};
    stamp.tv_sec = at.tv_sec;
    stamp.tv_nsec = static_cast<uint32_t>(at.tv_nsec);
    return stamp;
  };
  struct statx stx = {};
  stx.stx_mask = kKind == Kind::kDirectory ? STATX_BASIC_STATS
                                           : STATX_BASIC_STATS | STATX_BTIME;
  stx.stx_mode = static_cast<uint16_t>(
      kKind == Kind::kDirectory ? S_IFDIR | S_IRWXU : kOfFile.mode);
  stx.stx_nlink = kOfFile.nlink;
  stx.stx_uid = kOfFile.uid;
  stx.stx_gid = kOfFile.gid;
  stx.stx_rdev_major = gnu_dev_major(kOfFile.rdev);
  stx.stx_rdev_minor = gnu_dev_minor(kOfFile.rdev);
  stx.stx_size = static_cast<uint64_t>(kOfFile.size);
  stx.stx_blocks = static_cast<uint64_t>(kOfFile.blocks);
  stx.stx_blksize = static_cast<uint32_t>(kOfFile.blksize);
  stx.stx_atime = time(kOfFile.times.atime);
  stx.stx_mtime = time(kOfFile.times.mtime);
  stx.stx_ctime = time(kOfFile.times.ctime);
  stx.stx_btime = time(kOfFile.times.btime);
  if (kKind == Kind::kNoTime) stx.stx_mtime.tv_nsec = kNoNanoseconds;
  return stx;
}

// Whether `ctx` says of `row` what an update of it with TheStatx() is to
// leave.
bool SaysUpdated(Context &ctx, const WorldRow &row) {
  if (kKind == Kind::kNoTime) return Says(ctx, row, /*marked=*/true);
  WorldRow now = kOfFile;
  now.id = row.id;
  now.backing_ino = row.backing_ino;
  now.backing_gen = row.backing_gen;
  now.fuse_gen = row.fuse_gen;
  absl::StatusOr<CachedAttr> attr = GetAttr(ctx, row.id);
  if (kKind == Kind::kDirectory) {
    now.mode = S_IFDIR | S_IRWXU;
    // The later access time of a directory stays, and a time of birth.
    if (S_ISDIR(row.mode)) now.times.atime = row.times.atime;
    if (row.valid) {
      now.times.btime = row.times.btime;
    } else if (attr.ok()) {
      if (attr->btime.has_value()) return false;
      attr->btime = absl::TimeFromTimespec(now.times.btime);
    }
  }
  return attr.ok() && Is(*attr, now, /*marked=*/false);
}

// Not covered: what harness_get_row.cc does not; a statx of other numbers; a
// symlink's access time; the rules for mountpoint names (RecordAttrs); a call
// in an open transaction; and with a failed call, any other row than that of
// the file, or another kind of statx.
void Prove() {
#ifdef A_CALL_FAILS
  InodeId id = kRows.back().id;
  g_os.fail_at = CrucibleInt64("the call that fails");
#else
  InodeId id = CrucibleInt64("id");
#endif
  g_os.armed = true;
  absl::Status updated = UpdateAttr(World(), id, TheStatx());
  g_os.armed = false;
  if (!updated.ok()) {
    if (absl::IsNotFound(updated)) {
      Check(RowOf(id) == nullptr, "not-found-though-there");
    } else {
      Check(g_os.failed, "an-error-with-no-failure");
    }
    CheckRows(kRows, /*unknown=*/0);
#ifdef VACUITY_REFUSE
    Check(false, "vacuity-refuse");
#endif
    return;
  }
  Check(RowOf(id) != nullptr, "updated-though-not-there");
  for (const WorldRow &row : kRows) {
    if (row.id == id) {
      Check(SaysUpdated(World(), row) && SaysUpdated(Reader(), row), "its-row");
    } else {
      Check(Says(World(), row, /*marked=*/false) &&
                Says(Reader(), row, /*marked=*/false),
            "another-row");
    }
  }
#ifdef VACUITY_ACCEPT
  Check(false, "vacuity-accept");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
