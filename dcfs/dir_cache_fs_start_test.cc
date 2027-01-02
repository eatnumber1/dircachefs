// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// How DirCacheFS starts: INIT, what it refuses to serve, the recovery after a
// crash and the syncs that a start owes.

#include <endian.h>
#include <fcntl.h>
#include <linux/fuse.h>
#include <sys/types.h>

#include <array>
#include <cerrno>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <deque>
#include <memory>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/base/log_severity.h"
#include "absl/base/nullability.h"
#include "absl/container/flat_hash_map.h"
#include "absl/functional/any_invocable.h"
#include "absl/log/check.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/escaping.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/string_view.h"
#include "absl/time/time.h"
#include "absl/types/source_location.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "dcfs/backing.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/context.h"
#include "dcfs/dcfs_ioctl.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/fuse_init_policy.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/migrate.h"
#include "dcfs/mount_fds.h"
#include "dcfs/mounts_below.h"
#include "dcfs/protocol_events.h"
#include "dcfs/session_loop.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "dcfs/testonly/cache_rows.h"
#include "dcfs/testonly/dir_cache_fs_test_fixture.h"
#include "dcfs/testonly/fs_faults.h"
#include "dcfs/testonly/fuse_wire_cases.h"
#include "dcfs/testonly/list_and_probe.h"
#include "dcfs/testonly/observers.h"
#include "fusewire/fuse_wire.h"
#include "fusewire/init_choice.h"
#include "fusewire/proc_dir.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::UnorderedElementsAre;

// An unnamed file left by a crash (no release ever came) is forgotten at
// the next start after an unclean shutdown, as the row-lifetime rule would
// have at its last release; so is any non-directory row with no link and
// no name (review L5). Rows with a name, or with links, stay.
TEST_F(DirCacheFSTest, StartupAfterACrashForgetsUnnamedRows) {
  WriteFile(Path("named"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId named, Id("named"));
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_THAT(GetAttr(ctx_, tmp.id), IsOk());
  // The daemon "crashes": no release; the next start finds an unclean
  // shutdown.
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());
  ASSERT_THAT(StartRun(ctx_, request_, "boot", kMountId), IsOk());
  EXPECT_THAT(GetAttr(ctx_, tmp.id).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(GetAttr(ctx_, named), IsOk());
  EXPECT_THAT(GetAttr(ctx_, kRootInode), IsOk());
}

// The sweep of unnamed rows is best effort: if it fails, startup goes on
// (the rows cost only a re-probe), logged, not a failed mount.
TEST_F(DirCacheFSTest, StartupGoesOnIfTheUnnamedRowSweepFails) {
  WriteFile(Path("named"));
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER no_delete BEFORE DELETE ON inodes "
                       "BEGIN SELECT RAISE(ABORT, 'no deletes'); END"),
              IsOk());
  EXPECT_THAT(StartRun(ctx_, request_, "boot", kMountId), IsOk());
  ASSERT_THAT(db_.Exec("DROP TRIGGER no_delete"), IsOk());
  EXPECT_THAT(GetAttr(ctx_, tmp.id), IsOk());  // Left for next time.
}

// A server's handles may be longer than the client can hand on (NFS: 12 bytes
// of its own, then the server's): the start says so, not a bare errno.
TEST_F(DirCacheFSTest, ASourceWhoseHandlesAreTooLongIsRefusedSayingSo) {
  Start();
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor proc,
      BackingOpenat(DirFd::Cwd(), "/proc", O_RDONLY | O_DIRECTORY));
  EXPECT_THAT(ProbeRoot(ctx_, request_, proc),
              StatusIs(absl::StatusCode::kUnimplemented))
      << "no UUID";
  ASSERT_OK_AND_ASSIGN(FileDescriptor source, OpenSource());
  NameToHandleFailure() = EOVERFLOW;
  EXPECT_THAT(ProbeRoot(ctx_, request_, source),
              StatusIs(testing::_, HasSubstr("handles are longer than Linux "
                                             "takes (128 bytes")));
}

// What the start or a STATFS cannot read of the source is its error: the
// root's handle, which xattrs it has, and the mount fd nothing has set.
TEST_F(DirCacheFSTest, ASourceThatCannotBeReadIsAnError) {
  Start();
  ASSERT_OK_AND_ASSIGN(FileDescriptor source, OpenSource());
  NameToHandleFailure() = EIO;
  EXPECT_EQ(StatusToErrno(InitRoot(ctx_, request_, std::move(source))), EIO);
  ASSERT_OK_AND_ASSIGN(source, OpenSource());
  GetxattrFailures() = {{"user.", EIO}};
  EXPECT_EQ(StatusToErrno(InitRoot(ctx_, request_, std::move(source))), EIO);
  ctx_.mounts = MountFds();
  EXPECT_EQ(Send(FUSE_STATFS, kRootInode, "").error, -ENOENT);
}

// Recovery says what it probed: the INFO summary counts the rows probed (the
// root's and the three files'), the ones gone (f, which something else has
// open), those whose handle says ESTALE and the ones that could not be probed.
TEST_F(DirCacheFSTest, RecoveryLogsItsProbeSummary) {
  AssertMayWaitForDisk();
  WriteFile(Path("f"));
  WriteFile(Path("kept"));
  WriteFile(Path("stale"));
  Start();
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor held,
      BackingOpenat(DirFd::Cwd(), Path("f"), O_RDONLY | O_CLOEXEC));
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_OK_AND_ASSIGN(InodeId stale, Id("stale"));
  ASSERT_OK_AND_ASSIGN(InodeId kept, Id("kept"));
  ASSERT_OK_AND_ASSIGN(Mutation phase1, BeginRemove(ctx_, kRootInode, "f", f));
  phase1.End();  // In memory only: the database keeps phase 1 alone.
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("f"), 0), IsOk());
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("stale"), 0), IsOk());
  const InodeId dirty[] = {kept, stale};
  ASSERT_THAT(MarkDirty(ctx_, dirty), IsOk());
  AllLogCapture capture;
  ASSERT_THAT(Restart("boot"), IsOk());
  EXPECT_EQ(capture.Count(absl::LogSeverity::kInfo,
                          "recovery: probed 4 recovered rows, 1 gone, 0 "
                          "could not be probed"),
            1)
      << capture.Dump();
  EXPECT_EQ(capture.Count(absl::LogSeverity::kWarning, "forgot 1 rows"), 1)
      << capture.Dump();
  EXPECT_EQ(capture.Count(absl::LogSeverity::kWarning,
                          "recovery: kept 1 rows whose handles answer ESTALE"),
            1)
      << capture.Dump();
}

// A recovered row whose object has no link left is forgotten by the probe and
// counted as gone, with the lifetime model's probe (formal/lifetime.tla's
// ProbeRow) told so.
TEST_F(DirCacheFSTest, RecoveryCountsARowWhoseObjectIsGone) {
  AssertMayWaitForDisk();
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor held,
      BackingOpenat(DirFd::Cwd(), Path("f"), O_RDONLY | O_CLOEXEC));
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_OK_AND_ASSIGN(Mutation phase1, BeginRemove(ctx_, kRootInode, "f", f));
  phase1.End();  // In memory only: the database keeps phase 1 alone.
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("f"), 0), IsOk());
  LifetimeSteps steps;
  observers_->Add(&steps);
  AllLogCapture capture;
  ASSERT_THAT(Restart("boot"), IsOk());
  observers_->Remove(&steps);
  EXPECT_EQ(capture.Count(absl::LogSeverity::kInfo,
                          "recovery: probed 2 recovered rows, 1 gone, 0 "
                          "could not be probed"),
            1)
      << capture.Dump();
  EXPECT_EQ(capture.Count(absl::LogSeverity::kWarning, "forgot 1 rows"), 1)
      << capture.Dump();
  EXPECT_THAT(GetAttr(ctx_, f).status(), StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(steps.steps, Contains(::testing::Pair(LifetimeStep::kProbed, 1u)))
      << "the probe reports the row as gone";
}

// A recovered row the start's sweep already took (an unlinked file whose
// last release never came: ForgetUnnamedRows) is not probed: it is neither
// gone nor a failure in the summary.
TEST_F(DirCacheFSTest, RecoveryDoesNotProbeARowTheSweepTook) {
  WriteFile(Path("f"));
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_EQ(Open(f, O_RDONLY).first.error, 0);
  ASSERT_EQ(Unlink(kRootInode, "f").error, 0);
  ASSERT_THAT(Dirty(), Contains(f));
  LifetimeSteps steps;
  observers_->Add(&steps);
  AllLogCapture capture;
  ASSERT_THAT(Restart("boot"), IsOk());
  observers_->Remove(&steps);
  EXPECT_THAT(GetAttr(ctx_, f).status(), StatusIs(absl::StatusCode::kNotFound));
  EXPECT_EQ(capture.Count(absl::LogSeverity::kInfo,
                          "recovery: probed 2 recovered rows, 0 gone, 0 "
                          "could not be probed"),
            1)
      << capture.Dump();
  EXPECT_THAT(steps.steps,
              Not(Contains(::testing::Pair(LifetimeStep::kProbed, 1u))));
}

// A row that cannot be probed (here its handle cannot be opened) is an ERROR
// of its own and counts in the summary.
TEST_F(DirCacheFSTest, RecoveryCountsTheRowsItCouldNotProbe) {
  WriteFile(Path("f"));
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  const InodeId dirty[] = {f};
  ASSERT_THAT(MarkDirty(ctx_, dirty), IsOk());
  OpenByHandleFailures() = {EIO};
  AllLogCapture capture;
  ASSERT_THAT(Restart("boot"), IsOk());
  EXPECT_THAT(OpenByHandleFailures(), IsEmpty());
  EXPECT_EQ(capture.Count(absl::LogSeverity::kError,
                          "could not probe recovered inode"),
            1)
      << capture.Dump();
  EXPECT_EQ(capture.Count(absl::LogSeverity::kInfo,
                          "recovery: probed 1 recovered rows, 0 gone, 1 "
                          "could not be probed"),
            1)
      << capture.Dump();
  EXPECT_EQ(capture.Count(absl::LogSeverity::kWarning, "forgot"), 0)
      << "no row was forgotten\n"
      << capture.Dump();
  EXPECT_THAT(GetAttr(ctx_, f), IsOk());  // Left for next time.
  ASSERT_THAT(DeleteInode(ctx_, f), IsOk());
}

// Counts the syncfs calls announced (ProtocolEvents::BackingCall).
class SyncfsCalls final : public ProtocolEvents {
 public:
  void BackingCall(Context & /*ctx*/, std::string_view what,
                   absl::SourceLocation /*loc*/) override {
    if (what == "syncfs") ++count;
  }
  int count = 0;
};

// Takes the source of a start for btrfs's, once the start has looked.
class SourceOnBtrfs final : public ProtocolEvents {
 public:
  void BackingCall(Context &ctx, std::string_view what,
                   absl::SourceLocation /*loc*/) override {
    if (what == "syncfs") ctx.filesystem.sync_scheme = SyncScheme::kOneCommit;
  }
};

// A fresh start over an older cache first makes the backing durable, once
// (one syncfs): a fresh cache has no dirty set to say what an earlier run
// changed, so nothing the new cache reads may be lost by a power loss after
// it. So over a clean older cache too.
TEST_F(DirCacheFSTest, AFreshStartOverAnOlderCacheSyncsTheSourceOnce) {
  WriteFile(Path("f"));
  Start();
  ASSERT_EQ(Lookup(kRootInode, "f").first.error, 0);
  ASSERT_OK_AND_ASSIGN(FileDescriptor source, OpenSource());
  ASSERT_OK_AND_ASSIGN(RootIdentity root, ProbeRoot(ctx_, request_, source));
  // An older cache whose run did not end cleanly.
  ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE cache_state SET schema_version = ",
                                    kTooOld, ", clean_shutdown = 0")),
              IsOk());
  ASSERT_THAT(Migrate(db_, root), IsOk());
  SyncfsCalls unclean;
  ctx_.events = &unclean;
  ASSERT_THAT(Restart("boot"), IsOk());
  EXPECT_EQ(unclean.count, 1);
  // Owed once: the next start over the same cache syncs nothing.
  SyncfsCalls again;
  ctx_.events = &again;
  ASSERT_THAT(Restart("boot"), IsOk());
  EXPECT_EQ(again.count, 0);

  // A clean older cache: a syncfs too.
  ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE cache_state SET schema_version = ",
                                    kTooOld, ", clean_shutdown = 1")),
              IsOk());
  ASSERT_THAT(db_.Exec("DELETE FROM dirty"), IsOk());
  ASSERT_THAT(Migrate(db_, root), IsOk());
  SyncfsCalls clean;
  ctx_.events = &clean;
  ASSERT_THAT(Restart("boot"), IsOk());
  EXPECT_EQ(clean.count, 1);
  ctx_.events = &NoProtocolEvents();
}

// The order of a start's syncfs calls and its recording of the root.
class StartOrder final : public ProtocolEvents {
 public:
  void BackingCall(Context & /*ctx*/, std::string_view what,
                   absl::SourceLocation /*loc*/) override {
    if (what == "syncfs") events.emplace_back("syncfs");
  }
  void RootRecorded(Context & /*ctx*/, bool /*filled*/) override {
    events.emplace_back("root");
  }
  std::vector<std::string> events;
};

// The sync a fresh database owes comes before the start caches anything it
// read from the backing (the root's attributes, InitRoot): a fill committed
// before it could reach the cache's disk while the backing's state it read
// was still only in the page cache, and a power loss would then leave the
// cache naming a state the backing lost, with no dirty row to say so.
TEST_F(DirCacheFSTest, AFreshDatabaseSyncsTheBackingBeforeItRecordsTheRoot) {
  Start();
  ASSERT_OK_AND_ASSIGN(FileDescriptor source, OpenSource());
  ASSERT_OK_AND_ASSIGN(RootIdentity root, ProbeRoot(ctx_, request_, source));
  // An older cache, so that Migrate starts a fresh one.
  ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE cache_state SET schema_version = ",
                                    kTooOld, ", clean_shutdown = 1")),
              IsOk());
  ASSERT_THAT(Migrate(db_, root), IsOk());
  StartOrder order;
  ctx_.events = &order;

  ASSERT_THAT(Restart("boot"), IsOk());

  EXPECT_THAT(order.events, ElementsAre("syncfs", "root"));
  ctx_.events = &NoProtocolEvents();
}

// The sync a fresh start owes, failed: the backing went read-only during it
// (SyncfsMadeDurable: its syncfs made nothing durable), so the start fails
// and the debt stays; the next start pays it, once.
TEST_F(DirCacheFSTest, AnOwedSyncThatFailsFailsTheStartAndStaysOwed) {
  Start();
  ASSERT_OK_AND_ASSIGN(FileDescriptor source, OpenSource());
  ASSERT_OK_AND_ASSIGN(RootIdentity root, ProbeRoot(ctx_, request_, source));
  ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE cache_state SET schema_version = ",
                                    kTooOld, ", clean_shutdown = 0")),
              IsOk());
  ASSERT_THAT(Migrate(db_, root), IsOk());
  SyncfsHook() = [] { StatvfsReadOnly() = true; };
  SyncfsCalls failed;
  ctx_.events = &failed;
  EXPECT_EQ(ErrnoOf(Restart("boot")), EROFS);
  EXPECT_EQ(failed.count, 1);
  EXPECT_THAT(GetSyncOwed(db_), IsOkAndHolds(true));
  StatvfsReadOnly() = false;

  // On btrfs the START_SYNC after it tells (SyncScheme::kOneCommit).
  BtrfsSync() = {.enabled = true, .fail_at = 1};
  SourceOnBtrfs on_btrfs;
  ctx_.events = &on_btrfs;
  EXPECT_EQ(ErrnoOf(Restart("boot")), EROFS);
  EXPECT_THAT(GetSyncOwed(db_), IsOkAndHolds(true));
  BtrfsSync() = {};

  SyncfsCalls paid;
  ctx_.events = &paid;
  ASSERT_THAT(Restart("boot"), IsOk());
  EXPECT_EQ(paid.count, 1);
  EXPECT_THAT(GetSyncOwed(db_), IsOkAndHolds(false));
  ctx_.events = &NoProtocolEvents();
}

// A cache is made on the boot whose start pays the sync, though an earlier
// boot's start, which has recorded its boot, could not pay: what it then
// caches is doubted on the next boot (cache_state.made_on_boot), if SOURCE's
// filesystem says that a write may have failed.
// No proof: it is StartRun and InitRoot over the real database. Tried:
// //tools/parser_proof:start_run_* prove StartRun's part over stubs.
TEST_F(DirCacheFSTest, ACacheIsMadeOnTheBootWhoseStartPaysTheSync) {
  Start();
  ASSERT_THAT(SetSyncOwed(db_, true), IsOk());
  SyncfsFailure() = EIO;
  EXPECT_EQ(ErrnoOf(Restart("first")), EIO);
  ASSERT_THAT(GetBootId(db_),
              IsOkAndHolds(::testing::Optional(std::string("first"))));
  SyncfsFailure() = 0;
  AllLogCapture capture;
  SyncfsHook() = [] { RootOpenFailure() = EIO; };
  ASSERT_THAT(Restart("second"), IsOk());
  SyncfsHook() = nullptr;
  EXPECT_EQ(RootOpenFailure(), 0) << "the filesystem was not asked";
  EXPECT_EQ(capture.Count(absl::LogSeverity::kWarning, "may have failed"), 1)
      << capture.Dump();
  EXPECT_THAT(GetMadeOnBoot(db_), IsOkAndHolds(true));
  ASSERT_THAT(Restart("third"), IsOk());
  EXPECT_THAT(GetMadeOnBoot(db_), IsOkAndHolds(false));
}

// From the syncfs on SOURCE's mount maps ids, and `proc` is where its
// filesystem is looked for.
class IdmappedFromTheSync final : public ProtocolEvents {
 public:
  IdmappedFromTheSync(FileDescriptor source, const ProcDir *absl_nullable proc)
      : source_(std::move(source)), proc_(proc) {}
  void BackingCall(Context &ctx, std::string_view what,
                   absl::SourceLocation /*loc*/) override {
    if (what != "syncfs" || !source_.valid()) return;
    ctx.mounts.SetNoAtime(std::move(source_), /*id_map=*/"0 1000 1");
    ctx.proc = proc_;
  }

 private:
  FileDescriptor source_;
  const ProcDir *absl_nullable proc_;
};

// A new cache over an idmapped SOURCE whose filesystem cannot be found to ask
// it is not doubted.
// No proof: it is InitRoot over the real database. Tried:
// //tools/parser_proof:owed_sync_* prove it over stubs, of a source that is not
// idmapped.
TEST_F(DirCacheFSTest, AnIdmappedSourceThatIsNotFoundIsNotDoubted) {
  Start();
  ProcDir closed;
  for (const ProcDir *proc : {static_cast<const ProcDir *>(nullptr),
                              static_cast<const ProcDir *>(&closed)}) {
    ASSERT_THAT(SetSyncOwed(db_, true), IsOk());
    ASSERT_OK_AND_ASSIGN(FileDescriptor source, OpenSource());
    IdmappedFromTheSync idmapped(std::move(source), proc);
    ctx_.events = &idmapped;
    AllLogCapture capture;
    ASSERT_THAT(Restart("boot"), IsOk());
    EXPECT_EQ(capture.Count(absl::LogSeverity::kWarning, "did not say"), 1)
        << capture.Dump();
    EXPECT_THAT(GetMadeOnBoot(db_), IsOkAndHolds(false));
  }
  ctx_.events = &NoProtocolEvents();
}

// A file that the filesystem says nothing of may be one that the disk has
// otherwise: its row is made as after an fsync that failed.
// No proof: it is the lookup over the real database. Tried:
// //tools/parser_proof:disk_record_* prove the comparison, and
// //tools/sqlite_proof:upsert_inode_made_lost_* what the row gets.
TEST_F(DirCacheFSTest, AFileThatTheFilesystemSaysNothingOfIsNotBelieved) {
  WriteFile(Path("f"));
  WriteFile(Path("idmapped"));
  Start();
  // The source is an ext4, which answers xfs's question with ENOTTY.
  ctx_.filesystem.disk_record = DiskRecord::kXfsBulkstat;
  AllLogCapture capture;
  auto [reply, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(reply.error, 0);
  EXPECT_EQ(capture.Count(absl::LogSeverity::kWarning, "did not say"), 1)
      << capture.Dump();
  // One that is idmapped is not asked at all with no /proc to find it in.
  ASSERT_OK_AND_ASSIGN(FileDescriptor source, OpenSource());
  ctx_.mounts.SetNoAtime(std::move(source), /*id_map=*/"0 1000 1");
  auto [idmapped_reply, idmapped] = Lookup(kRootInode, "idmapped");
  ASSERT_EQ(idmapped_reply.error, 0);
  EXPECT_EQ(capture.Count(absl::LogSeverity::kWarning, "no /proc"), 1)
      << capture.Dump();
  ASSERT_OK_AND_ASSIGN(sqlite3::Statement * row,
                       db_.Prepared("SELECT inode FROM dirty WHERE needs = ?"));
  ASSERT_THAT(row->BindAll(static_cast<int64_t>(DirtyNeeds::kFailed)), IsOk());
  std::vector<InodeId> failed;
  ASSERT_THAT(row->ForEachRow([&](sqlite3::Statement &r) {
    failed.push_back(r.Column<int64_t>(0));
    return absl::OkStatus();
  }),
              IsOk());
  EXPECT_THAT(failed, UnorderedElementsAre(entry.nodeid, idmapped.nodeid));
}

// Counts the syncfs calls, and from the first on takes the source for one like
// an NFS mount, once a start has looked at what it is.
class SyncfsCallsOnNfs final : public ProtocolEvents {
 public:
  void BackingCall(Context &ctx, std::string_view what,
                   absl::SourceLocation /*loc*/) override {
    if (what != "syncfs") return;
    ++count;
    ctx.filesystem.syncfs_leaves_commits = true;
  }
  int count = 0;
};

// The next syncfs succeeds; the one after it hears of a COMMIT that failed.
void FailTheSecondSyncfs() {
  SyncfsHook() = [] { SyncfsFailure() = EIO; };
}

// On NFS the first of a fresh start's two syncfs may leave a COMMIT under way
// (formal/known_bugs/nfs_sync_one_syncfs), so the debt is paid once the second
// has succeeded too.
TEST_F(DirCacheFSTest, AFreshStartOnNfsSyncsTheSourceTwice) {
  Start();
  ASSERT_THAT(SetSyncOwed(db_, true), IsOk());
  FailTheSecondSyncfs();
  SyncfsCallsOnNfs failed;
  ctx_.events = &failed;
  EXPECT_EQ(ErrnoOf(Restart("boot")), EIO);
  EXPECT_EQ(failed.count, 2);
  EXPECT_THAT(GetSyncOwed(db_), IsOkAndHolds(true));

  SyncfsCallsOnNfs paid;
  ctx_.events = &paid;
  ASSERT_THAT(Restart("boot"), IsOk());
  EXPECT_EQ(paid.count, 2);
  EXPECT_THAT(GetSyncOwed(db_), IsOkAndHolds(false));
  ctx_.events = &NoProtocolEvents();
}

// The same of what a program is promised by DCFS_IOC_SYNC.
TEST_F(DirCacheFSTest, WhatDcfsPromisesOnNfsNeedsTwoSyncfs) {
  Start();
  auto ask = [&] {
    return Ioctl(kRootInode, kDcfsIocSync, "", 0, FUSE_IOCTL_DIR).error;
  };
  SyncfsCallsOnNfs calls;
  ctx_.events = &calls;
  EXPECT_EQ(ask(), 0);
  EXPECT_EQ(calls.count, 2);
  FailTheSecondSyncfs();
  EXPECT_EQ(ask(), -EIO);
  ctx_.events = &NoProtocolEvents();
}

// The start's checkpoint (Migrate's first step), failed: the cache
// filesystem refuses the fsync of the database file that ends the copy of
// the WAL's frames. The start fails with the cache disk's EIO, a Status
// main.cc returns before it serves, and a start after the fault clears
// succeeds over the same database.
TEST_F(DirCacheFSTest, AFailedCheckpointAtStartFailsTheStart) {
  Start();
  ASSERT_EQ(Mkdir(kRootInode, "d").first.error, 0) << "a commit, in the WAL";
  ASSERT_OK_AND_ASSIGN(FileDescriptor source, OpenSource());
  ASSERT_OK_AND_ASSIGN(RootIdentity root, ProbeRoot(ctx_, request_, source));

  FsyncFailsFor() = DbInode();
  absl::Status started = Migrate(db_, root);
  FsyncFailsFor() = 0;
  EXPECT_EQ(ErrnoOf(started), EIO) << started;
  EXPECT_THAT(started,
              StatusIs(::testing::_, HasSubstr("the start's checkpoint")));

  // The next start is another program, with its own connection: the one that
  // saw the failed sync keeps the failure.
  StopChecking();
  db_ = sqlite3::Connection();  // It has the database to itself.
  ASSERT_NO_FATAL_FAILURE(OpenCache());
  EXPECT_THAT(Migrate(db_, root), IsOk());
}

// Recovery may stop anywhere and run again, and what it recovered stays dirty
// until a sync point, whose syncfs alone makes the crashed run's changes
// durable. Here a crash came between an unlink's syscall and its phase 3; the
// next start probes the file's row away, as its handle finds no link (another
// program has the file open). Built with DCFS_CRASH_DURING_RECOVERY
// (//dcfs:dir_cache_fs_crash_during_recovery_test, whose traces are validated;
// trace_tests/recover_crash.log keeps the root's), the first start dies in
// RecoverDirty, the second's probe of the row fails, and the third's does it.
TEST_F(DirCacheFSTest, CrashDuringRecoveryRecoversAgain) {
  AssertMayWaitForDisk();
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("f"));
  WriteFile(Path("g"));
  Start();
  ASSERT_THAT(ListAndProbe(ctx_, kRootInode), IsOk());
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_THAT(IsDirComplete(ctx_, kRootInode), IsOkAndHolds(true));
  {
    ASSERT_OK_AND_ASSIGN(Mutation phase1,
                         BeginRemove(ctx_, kRootInode, "f", f));
    phase1.End();  // In memory only: the database keeps phase 1 alone.
  }
  ASSERT_OK_AND_ASSIGN(FileDescriptor held,
                       BackingOpenat(DirFd::Cwd(), Path("f"), O_RDONLY));
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("f"), 0), IsOk());
  StartTrace();

#ifdef DCFS_CRASH_DURING_RECOVERY
  // The daemon dies in RecoverDirty: nothing of it was recorded.
  ASSERT_FALSE(Restart("boot").ok());
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(Contains(kRootInode)));
  // The next start's probe of the file's row fails: the row stays, its
  // attributes unknown, and dirty, for the next start.
  ASSERT_THAT(Restart("boot"), IsOk());
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_FALSE(attr.valid);
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(Contains(f)));
#endif
  ASSERT_THAT(Restart("boot"), IsOk());
  EXPECT_THAT(GetAttr(ctx_, f).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
  // The start's re-read listed the root again, as the backing has it.
  EXPECT_THAT(IsDirComplete(ctx_, kRootInode), IsOkAndHolds(true));
  EXPECT_THAT(CachedLookup(ctx_, kRootInode, "g"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kFound)));
  // Still dirty until a sync point: the unlink may not be durable yet.
  EXPECT_THAT(ListDirty(ctx_),
              IsOkAndHolds(::testing::IsSupersetOf({kRootInode, f})));
  // Meanwhile the cache answers from the backing filesystem. (Through
  // ctx_, given the memory the last start's process had: Restart's Context
  // is gone, and ctx_'s is the crashed process's.)
  ctx_.dirty.durable.clear();
  ctx_.dirty.any = true;
  EXPECT_THAT(LookupOrPopulate(ctx_, request_, kRootInode, "f"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kNegative)));
  EXPECT_THAT(LookupOrPopulate(ctx_, request_, kRootInode, "g"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kFound)));
  EXPECT_THAT(ListDirty(ctx_),
              IsOkAndHolds(::testing::IsSupersetOf({kRootInode, f})));
  // The first sync point (syncfs, then ClearDirty) takes them out.
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(::testing::IsEmpty()));
}

// DESTROY while an unlinked file is still open for reading (SIGTERM, a
// lazy unmount): its row, kept by phase 3 with nlink 0 until the last
// release that never comes, goes at the next start although that start is
// clean (no writable open kept anything dirty)
// (formal/known_bugs/lifetime_destroy_with_open_files, fixed).
TEST_F(DirCacheFSTest, CleanStartSweepsTheRowOfAFileOpenAtDestroy) {
  WriteFile(Path("f"));
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Unlink(kRootInode, "f").error, 0);
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  ASSERT_EQ(attr.st.st_nlink, 0u);
  // The unlink's mutation row made durable and cleared first: the stop
  // keeps a held file's mutation row (StopKeepsF), and this stop is to be
  // clean.
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  EXPECT_EQ(Send(FUSE_DESTROY, 0, "").error, 0);
  ASSERT_THAT(EndRun(), IsOk());
  ASSERT_THAT(GetCleanShutdown(db_), IsOkAndHolds(true));
  ASSERT_THAT(StartRun(ctx_, request_, "boot", kMountId), IsOk());
  EXPECT_THAT(GetAttr(ctx_, f).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
}

// An O_TMPFILE file left open by a crash: the next start (unclean) sweeps
// its row.
TEST_F(DirCacheFSTest, TmpfileRowGoesAtTheStartAfterACrash) {
  Start();
  // A running daemon's flag (StartRun clears it): the trace begins in a
  // run, and the crash is the daemon's dying with the tmpfile open.
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());
  StartTrace();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_THAT(StartRun(ctx_, request_, "boot", kMountId), IsOk());
  EXPECT_THAT(GetAttr(ctx_, tmp.id).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
}

// default_permissions is required (dcfs(8), "Flags"): a DirCacheFS whose
// mount options lack it refuses the mount, naming the option, and the loop
// ends with -EPROTO as for any refused INIT.
TEST_F(DirCacheFSTest, MountWithoutDefaultPermissionsIsRefused) {
  Start();
  MountFds mounts;
  Context ctx{.db = db_, .mounts = mounts, .rng = bitgen_};
  DirCacheFS::Options options = options_;
  options.mount_options = {"allow_other", "suid"};
  DirCacheFS other(ctx, options, absl::UnixEpoch());
  TestSession *se = NewSession(&other);
  ASSERT_NE(se, nullptr);
  WarningCapture capture;
  QueueInit();
  {
    EXPECT_EQ(ErrnoOf(LoopFor(se).Run()), EPROTO);
  }
  EndSession(se);
  EXPECT_THAT(capture.lines, Contains(HasSubstr("default_permissions")))
      << absl::StrJoin(capture.lines, "\n");
}

// A DirCacheFS made without mount options (a caller that forgot them) is
// refused like one whose options lack default_permissions: a missing value
// fails closed.
TEST_F(DirCacheFSTest, DefaultOptionsAreRefused) {
  Start();
  MountFds mounts;
  Context ctx{.db = db_, .mounts = mounts, .rng = bitgen_};
  DirCacheFS other(ctx, DirCacheFS::Options{}, absl::UnixEpoch());
  TestSession *se = NewSession(&other);
  ASSERT_NE(se, nullptr);
  QueueInit();
  {
    EXPECT_EQ(ErrnoOf(LoopFor(se).Run()), EPROTO);
  }
  EndSession(se);
}

// A kernel that does not offer FUSE_DONT_MASK (or FUSE_POSIX_ACL)
// would check permissions differently from the backing filesystem: Init()
// fails, naming it, and the INIT is refused.
TEST_F(DirCacheFSTest, InitWithoutDontMaskIsRefused) {
  Start();
  MountFds mounts;
  Context ctx{.db = db_, .mounts = mounts, .rng = bitgen_};
  DirCacheFS other(ctx, options_, absl::UnixEpoch());
  TestSession *se = NewSession(&other);
  ASSERT_NE(se, nullptr);
  WarningCapture capture;
  QueueInit(FUSE_POSIX_ACL);
  {
    EXPECT_EQ(ErrnoOf(LoopFor(se).Run()), EPROTO);
  }
  EndSession(se);
  EXPECT_THAT(capture.lines, Contains(AllOf(HasSubstr("FAILED_PRECONDITION"),
                                            HasSubstr("FUSE_DONT_MASK"))))
      << absl::StrJoin(capture.lines, "\n");
}

// A kernel that does not offer FUSE_HANDLE_KILLPRIV_V2 (protocol 7.33,
// Linux 5.11, older than every kernel dcfs supports) would
// remove setuid and setgid by its own pre-6.2 rule, which dcfs no longer
// works around: Init() fails, naming it, and the INIT is refused.
TEST_F(DirCacheFSTest, InitWithoutHandleKillprivV2IsRefused) {
  Start();
  MountFds mounts;
  Context ctx{.db = db_, .mounts = mounts, .rng = bitgen_};
  DirCacheFS other(ctx, options_, absl::UnixEpoch());
  TestSession *se = NewSession(&other);
  ASSERT_NE(se, nullptr);
  WarningCapture capture;
  QueueInit(FUSE_POSIX_ACL | FUSE_DONT_MASK);
  {
    EXPECT_EQ(ErrnoOf(LoopFor(se).Run()), EPROTO);
  }
  EndSession(se);
  EXPECT_THAT(capture.lines,
              Contains(AllOf(HasSubstr("FAILED_PRECONDITION"),
                             HasSubstr("FUSE_HANDLE_KILLPRIV_V2"))))
      << absl::StrJoin(capture.lines, "\n");
}

// The body of an INIT of protocol `major`.`minor` offering what
// DirCacheFS::Init requires.
std::string InitBody(uint32_t major, uint32_t minor) {
  struct fuse_init_in in = {};
  in.major = major;
  in.minor = minor;
  in.flags = FUSE_POSIX_ACL | FUSE_DONT_MASK | FUSE_HANDLE_KILLPRIV_V2;
  std::string body;
  AppendBytes(body, in);
  return body;
}

// The oldest kernel dcfs serves is Linux 6.12, protocol 7.41
// (docs/plan/notes/own-fuse-protocol-2026-12-19.md, section 3): the
// decoder assumes its layout, so an older kernel's INIT is refused with
// EPROTO and an ERROR naming the minimum, not served.
TEST_F(DirCacheFSTest, AnInitBelowMinor41IsRefusedWithEproto) {
  Start();
  MountFds mounts;
  Context ctx{.db = db_, .mounts = mounts, .rng = bitgen_};
  DirCacheFS other(ctx, options_, absl::UnixEpoch());
  TestSession *se = NewSession(&other);
  ASSERT_NE(se, nullptr);
  WarningCapture capture;
  // chosen: Linux 6.11's minor, the newest refused.
  constexpr uint32_t kMinor611 = 40;
  EXPECT_EQ(
      SendOn(se, FUSE_INIT, 0, InitBody(FUSE_KERNEL_VERSION, kMinor611)).error,
      -EPROTO);
  EndSession(se);
  EXPECT_THAT(capture.lines,
              Contains(AllOf(HasSubstr("7.40"), HasSubstr("Linux 6.12"))))
      << absl::StrJoin(capture.lines, "\n");
}

// Protocol 7 is the only major there is (include/uapi/linux/fuse.h,
// FUSE_KERNEL_VERSION, Linux v7.3-rc7): an INIT of any other is refused
// with EPROTO. libfuse answered a higher one with its own version, for a
// kernel that would then send a second INIT (lib/fuse_lowlevel.c:_do_init,
// libfuse 3.18.2); no kernel dcfs serves does. The session still awaits an
// INIT: a DESTROY is answered EIO, and neither it nor the session's end
// runs Destroy.
TEST_F(DirCacheFSTest, AnInitOfAnotherMajorIsRefusedWithEproto) {
  Start();
  constexpr uint32_t kOurs = FUSE_KERNEL_VERSION;
  for (uint32_t major : {kOurs - 1, kOurs + 1}) {
    SCOPED_TRACE(major);
    MountFds mounts;
    DestroyCounter counter;
    Context ctx{.db = db_, .mounts = mounts, .rng = bitgen_};
    ctx.events = &counter;
    DirCacheFS other(ctx, options_, absl::UnixEpoch());
    TestSession *se = NewSession(&other);
    ASSERT_NE(se, nullptr);
    EXPECT_EQ(
        SendOn(se, FUSE_INIT, 0, InitBody(major, FUSE_KERNEL_MINOR_VERSION))
            .error,
        -EPROTO);
    EXPECT_EQ(SendOn(se, FUSE_DESTROY, 0, "").error, -EIO);
    EndSession(se);
    EXPECT_EQ(counter.destroying, 0);
  }
}

// The INIT reply to each tested kernel's recorded offer is dcfs's
// encoding of its choice (fuse_init_policy.h), byte for byte, for the stack
// depth DirCacheFS declares, with dcfs's protocol minor
// (kFuseProtocolMinor).
TEST_F(DirCacheFSTest, TheInitReplyIsTheEncodedChoiceForEachRecordedOffer) {
  Start();
  // A depth known exactly is declared as it is, 0 included (a backing
  // directly on a disk: ext4, xfs); one not known exactly as at least one
  // layer, libfuse's FUSE_BACKING_STACKED_OVER, or more if more is known.
  struct Depth {
    StackDepth backing;
    uint32_t declared = 0;
  };
  // The kernel may keep a symlink's target only where no read of it moves an
  // access time, and keeps the order of closes on NFS alone.
  struct Rule {
    AtimePolicy atime = AtimePolicy::kRelative;
    SymlinkRereads rereads = SymlinkRereads::kDcfs;
    // A source without ACLs has the kernel check none.
    std::vector<std::string> unsupported_xattrs = {};
    PosixAcls acls = PosixAcls::kKernel;
    CloseOrder close_order = CloseOrder::kMayBePassed;
  };
  std::array rules = {
      Rule{}, Rule{.atime = AtimePolicy::kStrict},
      Rule{.atime = AtimePolicy::kNever, .rereads = SymlinkRereads::kKernel},
      Rule{.unsupported_xattrs = {"system.posix_acl_access"},
           .acls = PosixAcls::kNobody},
      Rule{.close_order = CloseOrder::kKept}};
  auto check = [&](const InitCase &c, const Rule &rule) {
    for (const Depth &depth :
         {Depth{.backing = {.at_least =
                                static_cast<int>(c.max_backing_stack_depth),
                            .exact = true},
                .declared = c.max_backing_stack_depth},
          Depth{.backing = {.at_least = 0, .exact = true}, .declared = 0},
          Depth{.backing = {.at_least = 0, .exact = false}, .declared = 1},
          Depth{.backing = {.at_least = 2, .exact = false}, .declared = 2}}) {
      SCOPED_TRACE(absl::StrCat(c.name, " ", depth.backing));
      MountFds mounts;
      Context ctx{.db = db_, .mounts = mounts, .rng = bitgen_};
      ctx.atime = rule.atime;
      ctx.unsupported_xattrs = rule.unsupported_xattrs;
      ctx.filesystem.removal_renames_held_files =
          rule.close_order == CloseOrder::kKept;
      DirCacheFS::Options options = options_;
      options.backing_stack_depth = depth.backing;
      DirCacheFS other(ctx, options, absl::UnixEpoch());
      TestSession *se = NewSession(&other);
      ASSERT_NE(se, nullptr);
      InitOffer offer = {.major = kFuseProtocolMajor,
                         .minor = c.minor,
                         .max_readahead = c.max_readahead,
                         .flags = c.flags};
      ASSERT_OK_AND_ASSIGN(
          InitChoice choice,
          ChooseInit(offer, depth.declared,
                     static_cast<uint32_t>(syscalls::page_size()), rule.rereads,
                     rule.acls, rule.close_order));
      WireBytes<kFuseInitOutSize> expected =
          EncodeInit(choice.grants, choice.limits);
      struct fuse_init_in in = {};
      in.major = kFuseProtocolMajor;
      in.minor = c.minor;
      in.max_readahead = c.max_readahead;
      in.flags = static_cast<uint32_t>(c.flags);
      // flags2 is the upper half of the 64-bit flags.
      constexpr int kFlags2Shift = 32;
      in.flags2 = static_cast<uint32_t>(c.flags >> kFlags2Shift);
      std::string body;
      AppendBytes(body, in);
      Reply reply = SendOn(se, FUSE_INIT, 0, body);
      EXPECT_EQ(reply.error, 0);
      EXPECT_EQ(absl::BytesToHexString(reply.payload),
                absl::BytesToHexString(
                    std::string_view(expected.data(), expected.size())));
      EndSession(se);
    }
  };
  for (const InitCase &c : InitCases()) {
    for (const Rule &rule : rules) {
      ASSERT_NO_FATAL_FAILURE(check(c, rule));
    }
  }
}

}  // namespace
}  // namespace dcfs
