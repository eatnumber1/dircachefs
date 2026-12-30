// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Fixtures of the tests of access times and of files that a dead connection
// holds, which the tests of sync points and of restarts build on.

#ifndef DCFS_TESTONLY_ATIME_FIXTURE_H_
#define DCFS_TESTONLY_ATIME_FIXTURE_H_

#include <fcntl.h>
#include <sys/mount.h>  // IWYU pragma: keep (MS_* macros)

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/functional/any_invocable.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/fusectl.h"
#include "bedrock/sqlite.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "dcfs/cache_mark.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/mount_fds.h"
#include "dcfs/protocol_events.h"
#include "dcfs/testonly/dir_cache_fs_test_fixture.h"
#include "dcfs/testonly/list_and_probe.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {

// Counts the objects sync points sync. A new directory in the root is one: the
// root's fsync covers both rows.
class SyncCount : public ProtocolEvents {
 public:
  void ObjectSyncing(Context & /*ctx*/, Ino /*id*/) override;
  int count = 0;
};

// The kernel's default expiry, and a period the kernel's settings may change
// to (ClockTest's own is the kernel's default, 5 s).
inline constexpr absl::Duration kExpiry = WritebackSettings::kKernelExpiry;

// --- access times -----------------------------------------------------------
//
// Reads go through passthrough: dcfs never sees them, and the backing
// filesystem stamps the access time itself. While dcfs holds a backing
// descriptor for a file (its passthrough opens), the attributes it serves
// come from a statx of that descriptor: at FLUSH, at RELEASE, and for an
// attribute request while it is held. Nothing is predicted. The harness has
// no kernel passthrough: a test reads the backing file through a descriptor
// of its own, which moves the same inode's access time as a passthrough read
// would.

// Whether inode `id`'s attributes are known in the cache at the end of a
// start's probe (RecoveryDone), before anything the start reads after it.
class AttrsAtTheProbesEnd final : public ProtocolEvents {
 public:
  explicit AttrsAtTheProbesEnd(InodeId id) : id_(id) {}
  void RecoveryDone(Context &ctx) override;
  std::optional<bool> valid;

 private:
  InodeId id_;
};

class AtimeTest : public DirCacheFSTest {
 protected:
  // A file "f" with contents, its atime two days old and its mtime three:
  // any read moves the atime under relatime.
  void MakeOldFile() { MakeOldFileAt(Path("f")); }

  // The access time a GETATTR of `id` replies.
  absl::Time ServedAtime(InodeId id) {
    auto [reply, attr] = Getattr(id);
    EXPECT_EQ(reply.error, 0);
    return absl::FromUnixSeconds(static_cast<int64_t>(attr.atime)) +
           absl::Nanoseconds(attr.atimensec);
  }

  // The access time in `id`'s row, which must be current.
  absl::Time CachedAtime(InodeId id) {
    absl::StatusOr<CachedAttr> attr = GetAttr(ctx_, id);
    EXPECT_THAT(attr, ::absl_testing::IsOk());
    if (!attr.ok()) return absl::InfinitePast();
    EXPECT_TRUE(attr->valid);
    EXPECT_THAT(attr->times, ::testing::Ne(std::nullopt));
    if (!attr->times.has_value()) return absl::InfinitePast();
    return attr->times->atime;
  }

  // Deletes `id`'s held_inodes row and refuses each write of one (trigger
  // refuse_held, until the test drops it): the row a failed write of it
  // leaves missing, which FileHolds::Reconcile writes again (its writable open
  // wrote the written hold, so the test makes the loss).
  void LoseTheHeldRowOf(InodeId id) {
    ASSERT_THAT(
        db_.Exec(absl::StrCat("DELETE FROM held_inodes WHERE inode = ", id)),
        ::absl_testing::IsOk());
    ASSERT_THAT(
        db_.Exec("CREATE TEMP TRIGGER refuse_held BEFORE INSERT ON "
                 "held_inodes BEGIN SELECT RAISE(FAIL, 'refused'); END"),
        ::absl_testing::IsOk());
  }

  // Opens `id` with `flags` and releases it.
  void OpenAndRelease(InodeId id, int flags) {
    auto [open, fh] = Open(id, flags);
    ASSERT_EQ(open.error, 0);
    ASSERT_EQ(Release(id, fh).error, 0);
  }

  // Remounts the disk the source is on with `flag` (MS_RELATIME,
  // MS_STRICTATIME, MS_NOATIME), and back to relatime at TearDown.
  void RemountSource(unsigned long flag) {
    ASSERT_THAT(BackingMount(nullptr, ::testing::TempDir(), nullptr,
                             MS_REMOUNT | flag, nullptr),
                ::absl_testing::IsOk());
    remounted_ = true;
  }

  void TearDown() override;

  bool remounted_ = false;
};

// What `id`'s dirty row needs (dirty.needs), or nullopt if it has none.
absl::StatusOr<std::optional<DirtyNeeds>> NeedsIn(sqlite3::Connection &db,
                                                  InodeId id);

// Option 1 (row F1630; formal/dcfs_steps.tla): FUSE connections of earlier
// runs that outlive them. A directory of the test's own stands for dcfs's
// fusectl mount: a connection lives while its entry, named by its number,
// is there (ConnectionLives reads either the same way).
class DeadConnectionTest : public AtimeTest {
 protected:
  // chosen: two connection numbers.
  static constexpr uint32_t kConnection = 7;
  static constexpr uint32_t kOtherConnection = 8;

  void SetUp() override;

  void TearDown() override;

  // A connection numbered `number` that lives until EndConnection, as the
  // start looks at it.
  absl::StatusOr<DeadConnection> MakeConnection(uint32_t number) {
    RETURN_IF_ERROR(BackingMkdirat(connections_, absl::StrCat(number), 0700));
    std::optional<DeadConnection> seen = LookAtConnection(connections_, number);
    if (!seen.has_value()) return absl::InternalError("no connection");
    return *seen;
  }
  void EndConnection(uint32_t number) {
    ASSERT_THAT(
        BackingUnlinkat(connections_, absl::StrCat(number), AT_REMOVEDIR),
        ::absl_testing::IsOk());
  }

  // The daemon stopped (its DESTROY: the files still open stay on the dead
  // mount; FinishRun, clean or not) and started again over the same cache,
  // as main.cc starts it: Startup, told whether a connection lives, a new
  // DirCacheFS and session, and the connections handed to it.
  void StopAndStart(std::string_view boot_id,
                    std::vector<DeadConnection> connections) {
    EndSession(se_);
    se_ = nullptr;
    FinishRun(ctx_).IgnoreError();  // Not clean with writers left.
    fs_.reset();
    if (ctx_.mark != nullptr) ASSERT_NO_FATAL_FAILURE(NewMark());
    if (between_runs_) std::exchange(between_runs_, {})();
    // A new process's MountFds is empty (Startup sets the source's).
    ctx_.mounts = MountFds();
    ASSERT_THAT(SetNoAtime(ctx_.mounts), ::absl_testing::IsOk());
    ASSERT_OK_AND_ASSIGN(FileDescriptor source, OpenSource());
    ASSERT_THAT(
        Startup(ctx_, ctx_.request, std::move(source), boot_id, kMountId,
                /*dead_connection_lives=*/!connections.empty()),
        ::absl_testing::IsOk());
    ASSERT_NO_FATAL_FAILURE(Start(/*after_startup=*/true));
    if (!connections.empty()) {
      fs_->KeepForDeadConnections(fs_->context().request,
                                  std::move(connections), connections_);
    }
  }

  std::string DbDirectory() const {
    std::string db = DbPath();
    return db.substr(0, db.rfind('/'));
  }

  // The mark beside the cache database, as a new process has it: with no
  // memory of what it was.
  void NewMark() {
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor dir,
        BackingOpenat(DirFd::Cwd(), DbDirectory(), O_RDONLY | O_DIRECTORY));
    std::string db = DbPath();
    mark_.emplace(std::move(dir),
                  std::string_view(db).substr(DbDirectory().size() + 1));
    ctx_.mark = &*mark_;
  }

  // The file "f" (made by the caller) held for reading at a stop, and a
  // start that finds kConnection alive: f is kept for it.
  absl::StatusOr<InodeId> KeepAHeldFile() {
    Start();
    RETURN_IF_ERROR(ListAndProbe(ctx_, kRootInode));
    ASSIGN_OR_RETURN(InodeId f, Id("f"));
    if (Open(f, O_RDONLY).first.error != 0) {
      return absl::InternalError("the open failed");
    }
    ASSIGN_OR_RETURN(DeadConnection conn, MakeConnection(kConnection));
    StopAndStart("boot", {conn});
    return f;
  }

  std::string connections_path_;
  FileDescriptor connections_;
  std::optional<CacheMark> mark_;
  // What StopAndStart does between the two processes, once.
  absl::AnyInvocable<void()> between_runs_;
};

}  // namespace dcfs

#endif  // DCFS_TESTONLY_ATIME_FIXTURE_H_
