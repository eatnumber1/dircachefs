// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What dcfs may forget and what it may not (dcfs/testonly/forget_list.h), of
// the rows that the scenario of forget_harness_test does not have or that a
// Kept entry holds back at every point of it. A Kept entry has a case that
// forgets the row all the same and shows its harm, beside one where the entry
// does not hold and the answers stay right. On btrfs, which alone has the
// placeholders of a snapshot.

#include <asm-generic/errno.h>
#include <fcntl.h>
#include <linux/stat.h>

#include <cerrno>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "dcfs/context.h"
#include "dcfs/protocol_events.h"
#include "dcfs/testonly/forget_list.h"
#include "dcfs/testonly/in_process_mount.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/daemon_costs.h"
#include "test/qemu/guest/forget_harness.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/wipe_world.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;

// AT_STATX_FORCE_SYNC: the kernel asks the daemon.
constexpr int kForceSync = 0x2000;

// The first column of the first row of `sql`, as text; "" if there is no row
// or it is NULL.
absl::StatusOr<std::string> ReadCell(sqlite3::Connection &db,
                                     std::string_view sql) {
  ASSIGN_OR_RETURN(sqlite3::Statement * st, db.Prepared(sql));
  ASSIGN_OR_RETURN(bool found, st->Step());
  std::string text = found ? st->Column<std::string>(0) : "";
  RETURN_IF_ERROR(st->Reset());
  return text;
}

absl::Status ReadCellInto(sqlite3::Connection &db, std::string_view sql,
                          std::string &text) {
  ASSIGN_OR_RETURN(text, ReadCell(db, sql));
  return absl::OkStatus();
}

// The inode row that the name `name` leads to, into `key`.
absl::Status FindRow(Context &ctx, std::string_view name, RowKey &key) {
  ASSIGN_OR_RETURN(
      sqlite3::Statement * st,
      ctx.db.Prepared("SELECT inode FROM dentries WHERE name = ?1"));
  std::vector<uint8_t> bytes(name.begin(), name.end());
  RETURN_IF_ERROR(st->Bind(1, std::span<const uint8_t>(bytes)));
  ASSIGN_OR_RETURN(bool found, st->Step());
  if (found) key.inode = st->Column<int64_t>(0);
  RETURN_IF_ERROR(st->Reset());
  if (!found) return InternalErrorBuilder() << "no name " << name;
  return absl::OkStatus();
}

using ForgetRef = absl::FunctionRef<absl::Status(Context &, const RowKey &)>;
using HeldRef = absl::FunctionRef<absl::StatusOr<bool>(
    Context &, const Bookkeeping &, const RowKey &)>;

absl::Status AskThenForget(Context &ctx, const Bookkeeping &fs,
                           ForgetRef forget, HeldRef held, const RowKey &key,
                           bool &was_held) {
  ASSIGN_OR_RETURN(was_held, held(ctx, fs, key));
  return forget(ctx, key);
}

// The inode number, type, mode, links, owner, size and times of a stat, or its
// errno.
std::string StatText(const absl::StatusOr<struct statx> &x) {
  if (!x.ok()) return absl::StrCat("errno=", StatusToErrno(x.status()));
  return absl::StrFormat(
      "ino=%u mode=%o nlink=%u uid=%u gid=%u size=%u atime=%d.%u mtime=%d.%u "
      "ctime=%d.%u",
      x->stx_ino, x->stx_mode, x->stx_nlink, x->stx_uid, x->stx_gid,
      x->stx_size, x->stx_atime.tv_sec, x->stx_atime.tv_nsec,
      x->stx_mtime.tv_sec, x->stx_mtime.tv_nsec, x->stx_ctime.tv_sec,
      x->stx_ctime.tv_nsec);
}

std::string StatOfPath(const std::string &path) {
  return StatText(BackingStatx(
      DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW | kForceSync, STATX_BASIC_STATS));
}

std::string StatOfFd(const FileDescriptor &fd) {
  return StatText(
      BackingStatx(fd, "", AT_EMPTY_PATH | kForceSync, STATX_BASIC_STATS));
}

// A mount served in this process, whose rows a test forgets while it serves.
class ForgetCasesTest : public testing::Test {
 protected:
  void SetUp() override {
    dir_ = absl::StrCat(
        TestTmp(), "/",
        testing::UnitTest::GetInstance()->current_test_info()->name());
    ASSERT_THAT(MakeDirectory(dir_), IsOk());
  }

  absl::Status Serve() {
    RETURN_IF_ERROR(MakeDirectory(Mount()));
    ASSIGN_OR_RETURN(mount_,
                     InProcessMount::Start(Source(), Mount(),
                                           absl::StrCat(dir_, "/cache.db")));
    return absl::OkStatus();
  }

  std::string Source(std::string_view rel = "") const {
    return absl::StrCat(dir_, "/src", rel.empty() ? "" : "/", rel);
  }
  std::string Mount(std::string_view rel = "") const {
    return absl::StrCat(dir_, "/mnt", rel.empty() ? "" : "/", rel);
  }

  // The kernel's caches dropped, and every FORGET of it read by the daemon,
  // which is idle with `opens` files open.
  absl::Status Settle(uint64_t opens) {
    mount_->progress().AwaitIdleHolding(opens);
    RETURN_IF_ERROR(DropKernelCaches());
    for (int i = 0; i < kForgetBarriers; ++i) {
      RETURN_IF_ERROR(syscalls::statfs(Mount()).status());
    }
    mount_->progress().AwaitIdleHolding(opens);
    return absl::OkStatus();
  }

  // The first column of the first row of `sql`, from the serving thread.
  absl::StatusOr<std::string> Cell(std::string_view sql) {
    std::string text;
    RETURN_IF_ERROR(mount_->Between([&](Context &ctx, const Bookkeeping &) {
      return ReadCellInto(ctx.db, sql, text);
    }));
    return text;
  }

  // The id of the inode row that a name leads to.
  absl::StatusOr<RowKey> RowOf(std::string_view name) {
    RowKey key;
    RETURN_IF_ERROR(mount_->Between([&](Context &ctx, const Bookkeeping &) {
      return FindRow(ctx, name, key);
    }));
    return key;
  }

  // Runs `forget` on the row whatever holds it, and returns what `held` (a
  // Kept entry's function) said of it just before.
  absl::StatusOr<bool> Forget(ForgetRef forget, HeldRef held,
                              const RowKey &key) {
    bool was_held = false;
    RETURN_IF_ERROR(mount_->Between([&](Context &ctx, const Bookkeeping &fs) {
      return AskThenForget(ctx, fs, forget, held, key, was_held);
    }));
    return was_held;
  }

  std::string dir_;
  absl_nullable std::unique_ptr<InProcessMount> mount_;
};

// The entry of `inodes` for what the kernel holds: the row of a directory that
// a program has open is all that leads from its node id to the object. Not
// held, the same row may go: the name is looked up again.
TEST_F(ForgetCasesTest, TheRowOfAHeldInodeGoneMakesItsDescriptorStale) {
  ASSERT_THAT(MakeDirectory(Source()), IsOk());
  ASSERT_THAT(MakeDirectory(Source("free")), IsOk());
  ASSERT_THAT(MakeDirectory(Source("held")), IsOk());
  ASSERT_THAT(Serve(), IsOk());
  ASSERT_EQ(StatOfPath(Mount("free")), StatOfPath(Source("free")));
  {
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor held,
        BackingOpenat(DirFd::kCwd, Mount("held"), O_PATH | O_DIRECTORY));
    ASSERT_THAT(Settle(0), IsOk());
    ASSERT_OK_AND_ASSIGN(RowKey free_row, RowOf("free"));
    ASSERT_OK_AND_ASSIGN(RowKey held_row, RowOf("held"));
    EXPECT_THAT(Forget(ForgetInodeRow, KernelHoldsInode, free_row),
                IsOkAndHolds(false));
    EXPECT_EQ(StatOfPath(Mount("free")), StatOfPath(Source("free")));
    ASSERT_EQ(StatOfFd(held), StatOfPath(Source("held")));
    EXPECT_THAT(Forget(ForgetInodeRow, KernelHoldsInode, held_row),
                IsOkAndHolds(true));
    EXPECT_EQ(StatOfFd(held), absl::StrCat("errno=", ESTALE));
  }
  EXPECT_THAT(mount_->Stop(), IsOk());
}

// The entry of `inodes` for the promised handles: a handle that somebody has
// still opens once the row went, as the row is made again from the file's own
// numbers.
TEST_F(ForgetCasesTest, ARowGoneIsMadeAgainForTheFilesHandle) {
  ASSERT_THAT(MakeDirectory(Source()), IsOk());
  ASSERT_THAT(WriteStringToFile(Source("f"), "data"), IsOk());
  ASSERT_THAT(Serve(), IsOk());
  ASSERT_OK_AND_ASSIGN(Handle handle, Handle::Of(Mount("f")));
  ASSERT_THAT(Settle(0), IsOk());
  EXPECT_EQ(handle.OpenOn(Mount()), 0) << "the control";
  ASSERT_THAT(Settle(0), IsOk());
  ASSERT_OK_AND_ASSIGN(RowKey row, RowOf("f"));
  EXPECT_THAT(Forget(ForgetInodeRow, KernelHoldsInode, row),
              IsOkAndHolds(false));
  EXPECT_THAT(
      Cell(absl::StrCat("SELECT count(*) FROM inodes WHERE id = ", row.inode)),
      IsOkAndHolds("0"));
  EXPECT_EQ(handle.OpenOn(Mount()), 0);
  EXPECT_EQ(StatOfPath(Mount("f")), StatOfPath(Source("f")));
  EXPECT_THAT(mount_->Stop(), IsOk());
}

// held_inodes.copied and the attributes beside it: what the last release
// compares with. Gone, the release takes the file for changed and marks it
// dirty; every answer is the source's either way, with the file changed while
// it was open or not.
TEST_F(ForgetCasesTest, TheCopyOfAHeldFileForgottenCostsADirtyRowOnly) {
  constexpr std::string_view kDirtyRows = "SELECT count(*) FROM dirty";
  constexpr mode_t kOtherMode = 0600;
  ASSERT_THAT(MakeDirectory(Source()), IsOk());
  // By the source: a file written through dcfs has a hold with no copy.
  for (std::string_view name : {"kept", "gone", "changed"}) {
    ASSERT_THAT(WriteStringToFile(Source(name), "data"), IsOk());
  }
  ASSERT_THAT(Serve(), IsOk());
  for (std::string_view name : {"kept", "gone", "changed"}) {
    SCOPED_TRACE(name);
    // Known, so that the open copies it.
    ASSERT_EQ(StatOfPath(Mount(name)), StatOfPath(Source(name)));
    {
      ASSERT_OK_AND_ASSIGN(FileDescriptor open,
                           BackingOpenat(DirFd::kCwd, Mount(name), O_RDONLY));
      mount_->progress().AwaitIdleHolding(1);
      EXPECT_THAT(Cell("SELECT copied FROM held_inodes"), IsOkAndHolds("1"));
      if (name != "kept") {
        ASSERT_OK_AND_ASSIGN(RowKey row, RowOf(name));
        EXPECT_THAT(Forget(ForgetHeldCopy, KernelHoldsInode, row), IsOk());
        EXPECT_THAT(Cell("SELECT copied FROM held_inodes"), IsOkAndHolds("0"));
      }
      EXPECT_EQ(StatOfFd(open), StatOfPath(Source(name))) << "while open";
      if (name == "changed") {
        ASSERT_THAT(BackingFchmodat(DirFd::kCwd, Mount(name), kOtherMode, 0),
                    IsOk());
        EXPECT_EQ(StatOfFd(open), StatOfPath(Source(name))) << "changed";
      }
    }
    mount_->progress().AwaitIdleHolding(0);
    EXPECT_THAT(Cell("SELECT count(*) FROM held_inodes"), IsOkAndHolds("0"));
    if (name == "kept") EXPECT_THAT(Cell(kDirtyRows), IsOkAndHolds("0"));
    if (name == "gone") EXPECT_THAT(Cell(kDirtyRows), IsOkAndHolds("1"));
    ASSERT_THAT(Settle(0), IsOk());
    EXPECT_EQ(StatOfPath(Mount(name)), StatOfPath(Source(name)));
  }
  EXPECT_THAT(mount_->Stop(), IsOk());
}

// cache_state.last_placeholder_id: with a placeholder's row there, or one that
// the kernel holds, the next placeholder would get its id. Two directories then
// have one inode number, and the descriptor of the first fails once the second
// is looked up. With neither, the number may go.
TEST_F(ForgetCasesTest, TheLastPlaceholderForgottenGivesAnIdOutTwice) {
  constexpr std::string_view kLast =
      "SELECT last_placeholder_id FROM cache_state";
  ASSERT_THAT(MakeSourceWithPlaceholders(dir_), IsOk());
  ASSERT_THAT(Serve(), IsOk());
  auto ino_of = [](const std::string &path) -> uint64_t {
    absl::StatusOr<struct statx> x = BackingStatx(
        DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW | kForceSync, STATX_INO);
    return x.ok() ? x->stx_ino : 0;
  };
  // Nothing holds it: the rows below s1 are gone with s1's.
  uint64_t first = ino_of(Mount("s1/n"));
  ASSERT_NE(first, 0U);
  ASSERT_THAT(Settle(0), IsOk());
  ASSERT_OK_AND_ASSIGN(RowKey s1, RowOf("s1"));
  EXPECT_THAT(Forget(ForgetInodeRow, KernelHoldsInode, s1),
              IsOkAndHolds(false));
  ASSERT_THAT(Cell("SELECT count(*) FROM subvolumes"), IsOkAndHolds("0"));
  EXPECT_THAT(Forget(ForgetLastPlaceholder, KernelHoldsAPlaceholder, {}),
              IsOkAndHolds(false));
  EXPECT_THAT(Cell(kLast), IsOkAndHolds(""));
  EXPECT_NE(ino_of(Mount("s2/n")), ino_of(Mount("s1/n")));

  // The first's row is there and the kernel holds it; the second has none.
  ASSERT_THAT(Settle(0), IsOk());
  ASSERT_OK_AND_ASSIGN(RowKey s2, RowOf("s2"));
  EXPECT_THAT(Forget(ForgetInodeRow, KernelHoldsInode, s2),
              IsOkAndHolds(false));
  {
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor held,
        BackingOpenat(DirFd::kCwd, Mount("s1/n"), O_PATH | O_DIRECTORY));
    uint64_t held_ino = ino_of(Mount("s1/n"));
    ASSERT_THAT(Settle(0), IsOk());
    // Until the number is the held one's again, the next is another.
    EXPECT_THAT(Forget(ForgetLastPlaceholder, KernelHoldsAPlaceholder, {}),
                IsOkAndHolds(true));
    std::vector<uint64_t> next = {ino_of(Mount("s2/n"))};
    if (next.back() != held_ino) {
      ASSERT_THAT(Settle(0), IsOk());
      ASSERT_OK_AND_ASSIGN(RowKey again, RowOf("s2"));
      ASSERT_THAT(Forget(ForgetInodeRow, KernelHoldsInode, again), IsOk());
      next.push_back(ino_of(Mount("s2/n")));
    }
    EXPECT_EQ(next.back(), held_ino);
    EXPECT_EQ(StatOfFd(held), absl::StrCat("errno=", EIO));
  }
  EXPECT_THAT(mount_->Stop(), IsOk());
}

// cache_state.closed_mountpoints: the directories of mountpoints= that a
// start closed. Forgotten while dcfs is stopped, the next start closes them
// again, and no answer changes.
TEST_F(ForgetCasesTest, TheClosedMountpointsForgottenAreClosedAgain) {
  constexpr std::string_view kClosed =
      "SELECT closed_mountpoints FROM cache_state";
  ASSERT_THAT(MakeDirectory(Source()), IsOk());
  ASSERT_THAT(MakeDirectory(Source("m")), IsOk());
  ASSERT_THAT(WriteStringToFile(Source("m/below"), "data"), IsOk());
  ASSERT_THAT(WriteStringToFile(Source("beside"), "data"), IsOk());
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<WipeWorld> world,
                       WipeWorld::Create(dir_, Source(), {"mountpoints=m"}));
  auto answers = [&]() -> std::vector<std::string> {
    return {StatOfPath(world->Mount("beside")), StatOfPath(world->Mount("m")),
            StatOfPath(world->Mount("m/below"))};
  };
  auto closed = [&]() -> absl::StatusOr<std::string> {
    ASSIGN_OR_RETURN(
        sqlite3::Connection db,
        sqlite3::ConnectionFactory{.path = world->CacheDb()}.Open());
    return ReadCell(db, kClosed);
  };
  // The first look gives `m` its row, which a later start closes.
  std::vector<std::string> before = answers();
  ASSERT_THAT(world->Restart(StopHow::kInOrder, /*wipe=*/false), IsOk());
  EXPECT_EQ(answers(), before) << "the control";
  ASSERT_THAT(world->Stop(StopHow::kInOrder), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string first, closed());
  EXPECT_NE(first, "");
  ASSERT_THAT(ForgetInAStoppedCache(world->CacheDb(), ForgetClosedMountpoints,
                                    RowKey{}),
              IsOk());
  EXPECT_THAT(closed(), IsOkAndHolds(""));
  ASSERT_THAT(world->StartDaemon(), IsOk());
  EXPECT_EQ(answers(), before);
  ASSERT_THAT(world->Stop(StopHow::kInOrder), IsOk());
  EXPECT_THAT(closed(), IsOkAndHolds(first));
}

}  // namespace
}  // namespace dcfs
