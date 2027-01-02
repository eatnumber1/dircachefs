// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// DirCacheFS over a source on NFS: the names it hides removed files by, renames
// that the server's client gets in the way of, and changes that fail there.

#include <asm-generic/errno.h>
#include <endian.h>
#include <fcntl.h>
#include <linux/btrfs_tree.h>
#include <linux/fuse.h>
#include <linux/stat.h>
// include-cleaner looks for WIFEXITED in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <deque>
#include <iterator>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/log_severity.h"
#include "absl/cleanup/cleanup.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/any_invocable.h"
#include "absl/functional/function_ref.h"
#include "absl/log/check.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/string_view.h"
#include "absl/time/time.h"
#include "absl/types/source_location.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/fusectl.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "dcfs/backing.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/change_clock.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/file_handle.h"
#include "dcfs/hidden_files.h"
#include "dcfs/hidden_name_notes.h"
#include "dcfs/interrupts.h"
#include "dcfs/kernel_cache.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/migrate.h"
#include "dcfs/mount_fds.h"
#include "dcfs/mountpoints.h"
#include "dcfs/protocol_events.h"
#include "dcfs/rename_plan.h"
#include "dcfs/sql_statements.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "dcfs/testonly/dir_cache_fs_test_fixture.h"
#include "dcfs/testonly/fs_faults.h"
#include "dcfs/testonly/invariant_checker.h"
#include "dcfs/testonly/list_and_probe.h"
#include "dcfs/testonly/observers.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/coarse_clock.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::Contains;
using ::testing::Each;
using ::testing::ElementsAre;
using ::testing::ElementsAreArray;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::SizeIs;
using ::testing::UnorderedElementsAre;

// Counts the names that go, and how many descriptors this process has then of
// the files whose numbers are `files`.
class DescriptorsAtRemovals final : public ProtocolEvents {
 public:
  explicit DescriptorsAtRemovals(absl::flat_hash_set<ino_t> files)
      : files_(std::move(files)) {}
  void BackingCall(Context & /*ctx*/, std::string_view what,
                   absl::SourceLocation /*loc*/) override {
    if (what != "unlinkat") return;
    ++removals_;
    constexpr std::string_view kDescriptors = "/proc/self/fd";
    absl::StatusOr<std::vector<std::string>> fds = ListDirectory(kDescriptors);
    ASSERT_THAT(fds, IsOk());
    for (const std::string &fd : *fds) {
      absl::StatusOr<struct stat> st =
          syscalls::stat(absl::StrCat(kDescriptors, "/", fd));
      // The listing's own is gone.
      if (ErrnoOf(st.status()) == ENOENT) continue;
      ASSERT_THAT(st, IsOk());
      if (files_.contains(st->st_ino)) ++descriptors_;
    }
  }
  int removals() const { return removals_; }
  int descriptors() const { return descriptors_; }

 private:
  absl::flat_hash_set<ino_t> files_;
  int removals_ = 0;
  int descriptors_ = 0;
};

// The hidden names that a run leaves, as a kill does or a stop while programs
// have the files: the next one knows them by the directory's note, and tells no
// program of them.
class LeftHiddenNamesTest : public DirCacheFSTest {
 protected:
  // A run that ends with "removed" removed, which a program had, and "linked"
  // too, which has another name.
  void LeaveNames() {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
    WriteFile(Path("d/removed"), "text");
    WriteFile(Path("d/linked"));
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("e"), 0755), IsOk());
    ASSERT_THAT(BackingLinkat(DirFd::Cwd(), Path("d/linked"), DirFd::Cwd(),
                              Path("e/other"), 0),
                IsOk());
    Start();
    ASSERT_THAT(SetBootId(db_, "boot"), IsOk());
    HideRemovedFiles();
    InodeId dir = static_cast<InodeId>(Lookup(kRootInode, "d").second.nodeid);
    for (std::string_view name : {"removed", "linked"}) {
      InodeId id = static_cast<InodeId>(Lookup(dir, name).second.nodeid);
      ASSERT_EQ(Open(id, O_RDONLY).first.error, 0);
      ASSERT_EQ(Unlink(dir, name).error, 0);
    }
    ASSERT_THAT(HiddenIn(Path("d")), IsOkAndHolds(SizeIs(2)));
  }

  // The start of a run on `boot_id` that knows only what the notes say, with a
  // cache whose last run was on `cache_boot_id`.
  absl::Status Find(std::string_view boot_id,
                    std::optional<std::string_view> cache_boot_id = "boot") {
    AssertMayWaitForDisk();
    ASSIGN_OR_RETURN(sqlite3::Statement * last, db_.Prepared(kSqlSetBootId));
    RETURN_IF_ERROR(last->Bind(1, cache_boot_id));
    RETURN_IF_ERROR(last->ExecuteOnce());
    HideRemovedFiles(boot_id);
    RETURN_IF_ERROR(hidden_->BeginRun());
    return FindNamesOfEarlierRuns(ctx_, request_, *hidden_, boot_id);
  }

  // Removes the directory `dir`, at `path`, and `name`, its one name, if the
  // cache has listed that and nothing has looked it up.
  void RemoveOnceListed(InodeId dir, std::string_view path,
                        std::string_view name) {
    ASSERT_OK_AND_ASSIGN(std::vector<UnknownRow> listed,
                         ListUnknownRows(ctx_, dir, 0, 1));
    std::string file = absl::StrCat(path, "/", name);
    // (Already gone: a later call.)
    if (listed.empty() || !BackingUnlinkat(DirFd::Cwd(), Path(file), 0).ok()) {
      return;
    }
    ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path(path), AT_REMOVEDIR),
                IsOk());
  }

  // How long the kernel may keep what a LOOKUP of `name` in `dir` tells of it:
  // 0, or for ever.
  bool IsKept(InodeId dir, std::string_view name) {
    struct fuse_entry_out entry = Lookup(dir, name).second;
    EXPECT_NE(entry.nodeid, 0u) << name;
    return entry.attr_valid != 0;
  }

  uint32_t LinksOfOther() {
    InodeId e = static_cast<InodeId>(Lookup(kRootInode, "e").second.nodeid);
    return Lookup(e, "other").second.attr.nlink;
  }
};

TEST_F(LeftHiddenNamesTest, AfterACrashTheyGoOnceNoProgramHasTheFiles) {
  AssertMayWaitForDisk();
  LeaveNames();
  ASSERT_THAT(Find("boot"), IsOk());
  EXPECT_TRUE(hidden_->HasPrior());
  EXPECT_THAT(HiddenIn(Path("d")), IsOkAndHolds(SizeIs(2)));
  EXPECT_EQ(LinksOfOther(), 1u);
  FileDescriptor fusectl;
  fs_->KeepForDeadConnections(request_, {}, fusectl);
  // The one of a file with another name waits for a change.
  EXPECT_THAT(HiddenIn(Path("d")), IsOkAndHolds(SizeIs(1)));
  EXPECT_EQ(LinksOfOther(), 1u);
  InodeId dir = static_cast<InodeId>(Lookup(kRootInode, "d").second.nodeid);
  ASSERT_EQ(Mkdir(dir, "made").first.error, 0);
  EXPECT_THAT(HiddenIn(Path("d")), IsOkAndHolds(IsEmpty()));
  EXPECT_EQ(LinksOfOther(), 1u);
  // Its change time moved with the count of its links.
  InodeId e = static_cast<InodeId>(Lookup(kRootInode, "e").second.nodeid);
  struct fuse_attr attr = Lookup(e, "other").second.attr;
  ASSERT_OK_AND_ASSIGN(
      struct statx stx,
      BackingStatx(DirFd::Cwd(), Path("e/other"), 0, STATX_CTIME));
  EXPECT_EQ(std::pair(attr.ctime, attr.ctimensec),
            std::pair(static_cast<uint64_t>(stx.stx_ctime.tv_sec),
                      stx.stx_ctime.tv_nsec));
  // The next start finds none, and forgets the note.
  ASSERT_THAT(Find("boot"), IsOk());
  EXPECT_FALSE(hidden_->HasPrior());
  EXPECT_THAT(hidden_->Directories(), IsOkAndHolds(IsEmpty()));
}

// A program of an earlier run's mount may have the files for as long as that
// has its connection: neither this run's own removal of their other names, nor
// its stop, takes theirs.
class HiddenNamesOfALiveMountTest : public LeftHiddenNamesTest {
 protected:
  static constexpr uint32_t kConnection = 7;

  void TearDown() override {
    LeftHiddenNamesTest::TearDown();
    if (!connections_path_.empty()) RemoveAll(connections_path_);
  }

  void StartBesideIt() {
    LeaveNames();
    ASSERT_THAT(StopAndStart("boot"), IsOk());
    ASSERT_NO_FATAL_FAILURE(Start(/*after_startup=*/true));
    connections_path_ = absl::StrCat(source_, "-connections");
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), connections_path_, 0700), IsOk());
    ASSERT_OK_AND_ASSIGN(
        connections_,
        BackingOpenat(DirFd::Cwd(), connections_path_, O_RDONLY | O_DIRECTORY));
    ASSERT_THAT(BackingMkdirat(connections_, absl::StrCat(kConnection), 0700),
                IsOk());
    std::optional<DeadConnection> seen =
        LookAtConnection(connections_, kConnection);
    std::vector<DeadConnection> live;
    if (seen.has_value()) live.push_back(*seen);
    ASSERT_THAT(live, SizeIs(1));
    fs_->KeepForDeadConnections(request_, std::move(live), connections_);

    InodeId e = static_cast<InodeId>(Lookup(kRootInode, "e").second.nodeid);
    InodeId other = static_cast<InodeId>(Lookup(e, "other").second.nodeid);
    ASSERT_EQ(Unlink(e, "other").error, 0);
    Forget(other, LookupsHeld(fs_->bookkeeping(), other));
    fs_->CheckDeadConnections(request_);
    EXPECT_THAT(HiddenIn(Path("e")), IsOkAndHolds(IsEmpty()));
    EXPECT_THAT(HiddenIn(Path("d")), IsOkAndHolds(SizeIs(2)));
  }

  std::string connections_path_;
  FileDescriptor connections_;
};

TEST_F(HiddenNamesOfALiveMountTest, TheyGoWithTheConnection) {
  ASSERT_NO_FATAL_FAILURE(StartBesideIt());
  ASSERT_THAT(
      BackingUnlinkat(connections_, absl::StrCat(kConnection), AT_REMOVEDIR),
      IsOk());
  fs_->CheckDeadConnections(request_);
  EXPECT_THAT(HiddenIn(Path("d")), IsOkAndHolds(IsEmpty()));
}

// Where no earlier run hid a file, its connection holds nothing.
TEST_F(HiddenNamesOfALiveMountTest, WithoutHiddenNamesNothingWaitsForIt) {
  Start();
  HideRemovedFiles();
  connections_path_ = absl::StrCat(source_, "-connections");
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), connections_path_, 0700), IsOk());
  ASSERT_OK_AND_ASSIGN(
      connections_,
      BackingOpenat(DirFd::Cwd(), connections_path_, O_RDONLY | O_DIRECTORY));
  ASSERT_THAT(BackingMkdirat(connections_, absl::StrCat(kConnection), 0700),
              IsOk());
  std::optional<DeadConnection> seen =
      LookAtConnection(connections_, kConnection);
  std::vector<DeadConnection> live;
  if (seen.has_value()) live.push_back(*seen);
  ASSERT_THAT(live, SizeIs(1));
  fs_->KeepForDeadConnections(request_, std::move(live), connections_);
  EXPECT_FALSE(fs_->DeadConnectionEvents().valid());
}

TEST_F(HiddenNamesOfALiveMountTest, AStopLeavesThem) {
  AssertMayWaitForDisk();
  ASSERT_NO_FATAL_FAILURE(StartBesideIt());
  fs_->NoteMountGone();
  EXPECT_EQ(Send(FUSE_DESTROY, 0, "").error, 0);
  EXPECT_THAT(HiddenIn(Path("d")), IsOkAndHolds(SizeIs(2)));
  EXPECT_THAT(hidden_->Directories(), IsOkAndHolds(Not(IsEmpty())));
}

TEST_F(LeftHiddenNamesTest, AfterAnotherBootTheyWaitForAChange) {
  LeaveNames();
  ASSERT_THAT(Find("later boot"), IsOk());
  EXPECT_FALSE(hidden_->HasPrior());
  EXPECT_THAT(HiddenIn(Path("d")), IsOkAndHolds(SizeIs(2)));
  EXPECT_EQ(LinksOfOther(), 1u);
  InodeId dir = static_cast<InodeId>(Lookup(kRootInode, "d").second.nodeid);
  ASSERT_EQ(Mkdir(dir, "made").first.error, 0);
  EXPECT_THAT(HiddenIn(Path("d")), IsOkAndHolds(IsEmpty()));
}

// The daemon's own start does that, and before anything is told of a file.
TEST_F(LeftHiddenNamesTest, AStartFindsThem) {
  LeaveNames();
  ASSERT_THAT(StopAndStart("boot"), IsOk());
  EXPECT_TRUE(hidden_->HasPrior());
  EXPECT_EQ(hidden_->before(), (HiddenNameNotes::Before{.on_this_boot = true}));
  ASSERT_NO_FATAL_FAILURE(Start(/*after_startup=*/true));
  EXPECT_EQ(LinksOfOther(), 1u);
}

// What the cache had for its last run is asked before the start writes that it
// is this one.
TEST_F(LeftHiddenNamesTest, AStartSeesThatItsCacheMissedARun) {
  LeaveNames();
  ASSERT_THAT(db_.Exec("UPDATE cache_state SET boot_id = NULL"), IsOk());
  for (bool missed : {true, true, false}) {
    ASSERT_THAT(StopAndStart(missed ? "boot" : "later boot"), IsOk());
    EXPECT_EQ(hidden_->before().cache_missed_removals, missed);
    ASSERT_NO_FATAL_FAILURE(Start(/*after_startup=*/true));
  }
}

// The NFS client's own name for a removed file, which it removes when it will:
// a start on the same boot looks for them in the dirty directories before it
// tells anything of the file. After another boot no client has them, and they
// are files as any other.
TEST_F(LeftHiddenNamesTest, AStartListsForNamesOfTheClient) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("e"), 0755), IsOk());
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("gone"), 0755), IsOk());
  WriteFile(Path("d/file"));
  ASSERT_THAT(BackingLinkat(DirFd::Cwd(), Path("d/file"), DirFd::Cwd(),
                            Path("e/.nfs01"), 0),
              IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_OK_AND_ASSIGN(InodeId e, Id("e"));
  ASSERT_OK_AND_ASSIGN(InodeId gone, Id("gone"));
  InodeId dirty[] = {e, gone};
  ASSERT_THAT(MarkDirty(ctx_, dirty), IsOk());
  // An access time says nothing of a removal.
  ASSERT_THAT(MarkAtimeDirty(ctx_, d), IsOk());
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("gone"), AT_REMOVEDIR),
              IsOk());

  ASSERT_THAT(Find("later boot"), IsOk());
  EXPECT_FALSE(hidden_->MayHaveClientsName(e));

  ASSERT_THAT(Find("later boot", "later boot"), IsOk());
  EXPECT_TRUE(hidden_->MayHaveClientsName(e));
  EXPECT_FALSE(hidden_->MayHaveClientsName(gone));
  EXPECT_FALSE(hidden_->MayHaveClientsName(d));
  EXPECT_FALSE(IsKept(d, "file"));
  EXPECT_EQ(Lookup(d, "file").second.attr.nlink, 2u);
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("e/.nfs01"), 0), IsOk());
  EXPECT_EQ(Lookup(d, "file").second.attr.nlink, 1u);

  // Without the listing a link count could be wrong, so there is no start.
  StatxFailure() = EIO;
  EXPECT_THAT(Find("later boot", "later boot"), Not(IsOk()));
}

// A stop may come while the client has such a name, which it then removes with
// no dcfs to see it. The stop is clean, and the next start takes the cache's
// rows as they are, but it lists for such names all the same.
// No proof: what the start finds is the kernel's answers. Tried:
// formal/nfs_removal.tla, which has the rule
// (known_bugs/nfs_removal_stop_trusted) and not these rows.
TEST_F(LeftHiddenNamesTest, AStartAfterACleanStopListsForThemToo) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("e"), 0755), IsOk());
  WriteFile(Path("d/file"));
  ASSERT_THAT(BackingLinkat(DirFd::Cwd(), Path("d/file"), DirFd::Cwd(),
                            Path("e/.nfs01"), 0),
              IsOk());
  Start();
  ASSERT_THAT(SetBootId(db_, "boot"), IsOk());
  // As a start leaves it (Start() is without one the first time).
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_OK_AND_ASSIGN(InodeId e, Id("e"));
  ASSERT_THAT(MarkDirty(ctx_, {{e}}), IsOk());
  ASSERT_THAT(StopAndStart("boot"), IsOk());
  ASSERT_NO_FATAL_FAILURE(Start(/*after_startup=*/true));
  ASSERT_TRUE(hidden_->MayHaveClientsName(e));
  ASSERT_EQ(Lookup(d, "file").second.attr.nlink, 2u);

  EndSession(se_);
  se_ = nullptr;
  ASSERT_THAT(EndRun(), IsOk());
  ASSERT_THAT(GetCleanShutdown(db_), IsOkAndHolds(true));
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("e/.nfs01"), 0), IsOk());
  ASSERT_THAT(StopAndStart("boot"), IsOk());
  ASSERT_NO_FATAL_FAILURE(Start(/*after_startup=*/true));
  EXPECT_EQ(Lookup(e, ".nfs01").second.nodeid, 0u);
  EXPECT_EQ(Lookup(d, "file").second.attr.nlink, 1u);
  EXPECT_THAT(List(e, /*plus=*/false),
              IsOkAndHolds(UnorderedElementsAre(".", "..")));
}

// The client may remove its last name in a directory, and a program the
// directory, once a start has listed it and before it looks that name up: that
// fails no start. (Of a name that goes alone the lookup says only that there is
// none.) No proof, and none tried: earlier_names_*_proof_test
// (tools/parser_proof) has it with a stand-in of the lookup, and what the
// kernel says then is what this asks.
TEST_F(LeftHiddenNamesTest, ADirectoryThatGoesAfterItsListingFailsNoStart) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("e"), 0755), IsOk());
  WriteFile(Path("e/.nfs01"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId e, Id("e"));
  InodeId dirty[] = {e};
  ASSERT_THAT(MarkDirty(ctx_, dirty), IsOk());

  checker_->ObserveBackingCalls(
      [this, e](absl::SourceLocation) { RemoveOnceListed(e, "e", ".nfs01"); });
  EXPECT_THAT(Find("boot"), IsOk());
  checker_->ObserveBackingCalls({});
  EXPECT_EQ(
      ErrnoOf(BackingStatx(DirFd::Cwd(), Path("e"), 0, STATX_INO).status()),
      ENOENT);
}

// A cache that was made after a run of this boot knows no directory where the
// client may have a name: it records the times of one only once it was listed,
// and nothing of a file with several names.
TEST_F(LeftHiddenNamesTest, ACacheThatMissedRemovalsListsBeforeItRecords) {
  for (std::string_view dir : {"d", "e"}) {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path(dir), 0755), IsOk());
  }
  WriteFile(Path("d/one"));
  WriteFile(Path("d/two"));
  for (std::string_view name : {"d/other", "e/.nfs01"}) {
    ASSERT_THAT(
        BackingLinkat(DirFd::Cwd(), Path("d/two"), DirFd::Cwd(), Path(name), 0),
        IsOk());
  }
  WriteFile(Path("e/.nfs02"));
  Start();
  ASSERT_THAT(Find("boot", std::nullopt), IsOk());
  ASSERT_TRUE(hidden_->before().cache_missed_removals);

  EXPECT_FALSE(IsKept(kRootInode, "d"));
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_OK_AND_ASSIGN(InodeId e, Id("e"));
  EXPECT_TRUE(IsKept(d, "one"));
  EXPECT_FALSE(IsKept(d, "two"));
  EXPECT_THAT(IsDirty(ctx_, e), IsOkAndHolds(false));
  ASSERT_THAT(List(d, /*plus=*/false), IsOk());
  ASSERT_THAT(List(e, /*plus=*/false), IsOk());
  // The first look after the listing records them.
  Getattr(d);
  Getattr(e);
  EXPECT_TRUE(IsKept(kRootInode, "d"));
  EXPECT_FALSE(IsKept(kRootInode, "e"));
  EXPECT_THAT(IsDirty(ctx_, e), IsOkAndHolds(true));

  // The client removes its names.
  for (std::string_view name : {"e/.nfs01", "e/.nfs02"}) {
    ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path(name), 0), IsOk());
  }
  EXPECT_EQ(Lookup(d, "two").second.attr.nlink, 2u);
  EXPECT_THAT(List(e, /*plus=*/false),
              IsOkAndHolds(UnorderedElementsAre(".", "..")));
  Getattr(e);
  EXPECT_TRUE(IsKept(kRootInode, "e"));
}

// A run that was killed in a change of the directory "d", in a system call that
// the NFS server has yet to do: it does it once the next run is there.
class LateRequestTest : public LeftHiddenNamesTest {
 protected:
  void SetUp() override {
    AssertMayWaitForDisk();
    LeftHiddenNamesTest::SetUp();
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
    WriteFile(Path("d/old"), "text");
    WriteFile(Path("d/other"));
    for (std::string_view name : {"linked", "moved", "exchanged"}) {
      WriteFile(Path(name));
    }
    Start();
    ASSERT_THAT(SetBootId(db_, "boot"), IsOk());
    HideRemovedFiles();
    ASSERT_THAT(hidden_->BeginRun(), IsOk());
    ASSERT_OK_AND_ASSIGN(d_, Id("d"));
    ASSERT_THAT(List(d_, /*plus=*/true), IsOk());
  }

  // Killed in a rename of "old", and started again on `boot_id`.
  void KillInTheRename(std::string_view boot_id = "boot") {
    InodeId old = static_cast<InodeId>(Lookup(d_, "old").second.nodeid);
    EndSession(se_);
    se_ = nullptr;
    // As a start leaves it (Start() is without one the first time).
    ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());
    RenamePlan plan;
    plan.changed.Add(d_);
    plan.changed.Add(old);
    ASSERT_THAT(BeginRename(ctx_, d_, "old", d_, "new", plan).status(), IsOk());
    StartAgain(boot_id);
  }
  void StartAgain(std::string_view boot_id) {
    ASSERT_THAT(StopAndStart(boot_id), IsOk());
    ASSERT_NO_FATAL_FAILURE(Start(/*after_startup=*/true));
  }
  // (Without this the session ends in a kill.)
  void StopCleanly() {
    EndSession(se_);
    se_ = nullptr;
    ASSERT_THAT(EndRun(), IsOk());
  }
  void DoTheRename() {
    ASSERT_THAT(BackingRenameat2(DirFd::Cwd(), Path("d/old"), DirFd::Cwd(),
                                 Path("d/new"), 0),
                IsOk());
  }
  InodeId TopLevel(std::string_view name) {
    return static_cast<InodeId>(Lookup(kRootInode, name).second.nodeid);
  }
  static constexpr InodeId kNoRow = 1 << 30;
  // Room for one of the hidden names and for no other name with it.
  static constexpr uint32_t kReplyOfOneName = 100;
  static constexpr uint32_t kPlusReplyOfOneName = 300;

  // Whether the kernel may keep what a LOOKUP of `name` in "d" says: that it
  // is there (or not), and its attributes.
  bool KernelKeeps(std::string_view name) {
    struct fuse_entry_out entry = Lookup(d_, name).second;
    return entry.entry_valid != 0 || entry.attr_valid != 0;
  }

  InodeId d_ = 0;
};

// After a second kill these are all that the run between has made there, too.
TEST_F(LateRequestTest, TheLogNamesAFewAndCountsThem) {
  constexpr absl::LogSeverity kWarning = absl::LogSeverity::kWarning;
  constexpr int kNamed = 3;
  AllLogCapture log;
  KillInTheRename();
  EXPECT_EQ(log.Count(kWarning, "caches nothing of 2 objects"), 1);
  EXPECT_EQ(log.Count(kWarning, "/d, inode number"), 1);
  EXPECT_EQ(log.Count(kWarning, "/d/old, inode number"), 1);
  for (std::string_view name : {"a", "b", "c"}) {
    ASSERT_EQ(Mkdir(d_, name).first.error, 0);
  }
  log.lines.clear();
  KillInTheRename();
  EXPECT_EQ(log.Count(kWarning, "caches nothing of 5 objects"), 1);
  EXPECT_EQ(log.Count(kWarning, ", inode number"), kNamed) << log.Dump();
}

TEST_F(LateRequestTest, WhatItMayChangeIsAskedOfTheServerEachTime) {
  KillInTheRename();
  EXPECT_THAT(List(d_, /*plus=*/false),
              IsOkAndHolds(UnorderedElementsAre(".", "..", "old", "other")));
  EXPECT_FALSE(KernelKeeps("old"));
  EXPECT_FALSE(KernelKeeps("new"));

  DoTheRename();
  EXPECT_EQ(Lookup(d_, "old").second.nodeid, 0u);
  EXPECT_NE(Lookup(d_, "new").second.nodeid, 0u);
  for (bool plus : {false, true}) {
    EXPECT_THAT(List(d_, plus),
                IsOkAndHolds(UnorderedElementsAre(".", "..", "new", "other")));
  }
}

// Neither another kill on that boot nor a clean stop ends it.
TEST_F(LateRequestTest, LaterRunsOfTheBootAskTheServerToo) {
  KillInTheRename();
  ASSERT_THAT(List(d_, /*plus=*/true), IsOk());
  ASSERT_NO_FATAL_FAILURE(StartAgain("boot"));
  ASSERT_NO_FATAL_FAILURE(StopCleanly());
  ASSERT_NO_FATAL_FAILURE(StartAgain("boot"));
  EXPECT_FALSE(KernelKeeps("old"));

  DoTheRename();
  EXPECT_EQ(Lookup(d_, "old").second.nodeid, 0u);
  EXPECT_THAT(List(d_, /*plus=*/false),
              IsOkAndHolds(UnorderedElementsAre(".", "..", "new", "other")));
}

// The server has done, or dropped, every request of a client that has booted
// since (NfsFactsTest.ABootedClientWaitsForTheOldOnesCalls).
TEST_F(LateRequestTest, ABootEndsIt) {
  KillInTheRename("later boot");
  EXPECT_TRUE(KernelKeeps("old"));
  EXPECT_TRUE(KernelKeeps("new"));
}

// What the change makes is not known when it is killed: a file that is first
// seen in the directory may be it, and its attributes are asked for each time.
TEST_F(LateRequestTest, SoAreTheAttributesOfAFileFoundThere) {
  KillInTheRename();
  WriteFile(Path("d/made"));
  constexpr uint32_t kPermissions = 07777;
  auto mode = [&] {
    return Lookup(d_, "made").second.attr.mode & kPermissions;
  };
  ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("d/made"), 0600, 0), IsOk());
  EXPECT_EQ(mode(), 0600u);
  ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("d/made"), 0640, 0), IsOk());
  EXPECT_EQ(mode(), 0640u);
  // In the next run too, which finds a row of it.
  ASSERT_NO_FATAL_FAILURE(StopCleanly());
  ASSERT_NO_FATAL_FAILURE(StartAgain("boot"));
  EXPECT_EQ(mode(), 0640u);
  ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("d/made"), 0600, 0), IsOk());
  EXPECT_EQ(mode(), 0600u);
}

// The request goes by names: what this run has put at one of them, it changes
// too. (Here a change of the mode stands for the change that it makes.)
TEST_F(LateRequestTest, SoAreThoseOfWhatThisRunPutsThere) {
  KillInTheRename();
  ASSERT_EQ(Mkdir(d_, "made").first.error, 0);
  ASSERT_EQ(Link(TopLevel("linked"), d_, "link").error, 0);
  TopLevel("moved");
  ASSERT_EQ(Rename2(kRootInode, "moved", d_, "new", 0).error, 0);
  TopLevel("exchanged");
  ASSERT_EQ(
      Rename2(d_, "other", kRootInode, "exchanged", RENAME_EXCHANGE).error, 0);
  for (std::string_view name : {"made", "link", "new", "other"}) {
    SCOPED_TRACE(name);
    InodeId id = static_cast<InodeId>(Lookup(d_, name).second.nodeid);
    for (mode_t mode : {0700U, 0750U}) {
      ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path(absl::StrCat("d/", name)),
                                  mode, 0),
                  IsOk());
      EXPECT_EQ(Getattr(id).second.mode & 07777, mode);
    }
  }
}

// What this run changes there itself is no exception.
TEST_F(LateRequestTest, NorIsWhatThisRunChangesThereRecorded) {
  KillInTheRename();
  ASSERT_EQ(Chmod(d_, 0700).error, 0);
  ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("d"), 0750, 0), IsOk());
  EXPECT_EQ(Getattr(d_).second.mode & 07777, 0750U);
  ASSERT_EQ(Unlink(d_, "other").error, 0);
  WriteFile(Path("d/other"));
  EXPECT_NE(Lookup(d_, "other").second.nodeid, 0U);
}

// A rename into the directory takes the name's timeout with it
// (FuseHandlesTest.ARenamedNameKeepsItsTimeout), so no name has one.
TEST_F(LateRequestTest, NoNameThatMayMoveThereIsKept) {
  KillInTheRename();
  EXPECT_EQ(Lookup(kRootInode, "moved").second.entry_valid, 0u);
  ASSERT_NO_FATAL_FAILURE(StartAgain("later boot"));
  EXPECT_NE(Lookup(kRootInode, "moved").second.entry_valid, 0u);
}

// A listing of it takes as many replies as another's, with each name once, and
// has no name of dcfs's own.
TEST_F(LateRequestTest, ItsListingTakesManyReplies) {
  constexpr int kFiles = 200;
  std::vector<std::string> names = {"old", "other"};
  for (int i = 0; i < kFiles; ++i) {
    names.push_back(absl::StrCat("file", i));
    WriteFile(Path(absl::StrCat("d/", names.back())));
  }
  InodeId other = static_cast<InodeId>(Lookup(d_, "other").second.nodeid);
  ASSERT_EQ(Open(other, O_RDONLY).first.error, 0);
  ASSERT_EQ(Unlink(d_, "other").error, 0);
  std::erase(names, "other");
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> hidden, HiddenIn(Path("d")));
  ASSERT_THAT(hidden, SizeIs(1));
  // Of the same form, but made by another program.
  names.push_back(hidden.front());
  names.back().back() = names.back().back() == '0' ? '1' : '0';
  WriteFile(Path(absl::StrCat("d/", names.back())));
  KillInTheRename();
  for (bool plus : {false, true}) {
    EXPECT_THAT(ListAll(d_, plus), testing::UnorderedElementsAreArray(names));
    // One name or two in each reply, and none in one that has a hidden name
    // alone.
    EXPECT_THAT(ListAll(d_, plus, plus ? kPlusReplyOfOneName : kReplyOfOneName),
                testing::UnorderedElementsAreArray(names));
  }
}

// An NFS client of dcfs goes on with a listing over a kill and over a boot.
TEST_F(LateRequestTest, AReaderKeepsItsPlaceWhenItBeginsAndWhenItEnds) {
  constexpr int kFiles = 40;
  constexpr uint32_t kSomeNames = 1000;
  std::vector<std::string> names = {".", "..", "old", "other"};
  for (int i = 0; i < kFiles; ++i) {
    names.push_back(absl::StrCat("file", i));
    WriteFile(Path(absl::StrCat("d/", names.back())));
  }
  ASSERT_THAT(MarkDirComplete(ctx_, d_, false), IsOk());
  auto rest = [&](bool plus, ListingPart part) {
    std::vector<std::string> given = part.names;
    while (!part.names.empty()) {
      absl::StatusOr<ListingPart> next = ListPart(d_, plus, part.next);
      if (!next.ok()) {
        given.push_back(absl::StrCat("ended with ", next.status()));
        break;
      }
      part = *std::move(next);
      absl::c_copy(part.names, std::back_inserter(given));
    }
    return given;
  };
  std::string_view boot = "boot";
  for (auto [plus, next_boot] :
       {std::pair<bool, std::string_view>(false, "second"),
        std::pair<bool, std::string_view>(true, "third")}) {
    ASSERT_OK_AND_ASSIGN(ListingPart part, ListPart(d_, plus, 0, kSomeNames));
    ASSERT_THAT(part.names, SizeIs(testing::Lt(names.size())));
    ASSERT_NO_FATAL_FAILURE(KillInTheRename(boot));
    EXPECT_THAT(rest(plus, part), testing::UnorderedElementsAreArray(names));

    ASSERT_OK_AND_ASSIGN(part, ListPart(d_, plus, 0, kSomeNames));
    ASSERT_THAT(part.names, SizeIs(testing::Lt(names.size())));
    ASSERT_NO_FATAL_FAILURE(StartAgain(next_boot));
    EXPECT_THAT(hidden_->late(), IsEmpty());
    EXPECT_THAT(rest(plus, part), testing::UnorderedElementsAreArray(names));
    boot = next_boot;
  }
}

// An open directory has the names of its start until it is rewound.
TEST_F(LateRequestTest, AnOpenDirectoryReadsTheNamesAgainFromTheStart) {
  KillInTheRename();
  for (bool plus : {false, true}) {
    uint64_t fh = OpenDirectoryOf(d_);
    ASSERT_OK_AND_ASSIGN(
        ListingPart first,
        ListPart(d_, plus, 0, plus ? kPlusReplyOfOneName : kReplyOfOneName,
                 fh));
    std::string made = plus ? "made_plus" : "made";
    WriteFile(Path(absl::StrCat("d/", made)));
    ASSERT_OK_AND_ASSIGN(ListingPart rest, ListPart(d_, plus, first.next,
                                                    kRoomyListingBuffer, fh));
    EXPECT_THAT(rest.names, testing::Not(testing::Contains(made)));
    EXPECT_THAT(rest.names, testing::Contains("other"));
    ASSERT_OK_AND_ASSIGN(ListingPart again,
                         ListPart(d_, plus, 0, kRoomyListingBuffer, fh));
    EXPECT_THAT(again.names, testing::Contains(made));
  }
}

// The root may be such a directory, and is its own parent.
TEST_F(LateRequestTest, TheRootIsListedAsItsOwnParent) {
  ASSERT_THAT(MarkAttrsUnknown(ctx_, kRootInode), IsOk());
  InodeId changed[] = {kRootInode};
  ASSERT_THAT(NoteLateObjects(ctx_, *hidden_, changed), IsOk());
  ASSERT_THAT(FindLateRows(ctx_, *hidden_), IsOk());
  for (bool plus : {false, true}) {
    ASSERT_OK_AND_ASSIGN(ListingPart part, ListPart(kRootInode, plus, 0));
    ASSERT_EQ(part.names.size(), part.inos.size());
    for (size_t i = 0; i < part.names.size(); ++i) {
      if (part.names[i] != ".." && part.names[i] != ".") continue;
      EXPECT_EQ(part.inos[i], BackingIno(".")) << part.names[i];
    }
  }
}

// What the killed run had recorded is not of its last change.
TEST_F(LateRequestTest, WhatWasDoneBeforeIsKept) {
  InodeId other = static_cast<InodeId>(Lookup(d_, "other").second.nodeid);
  ASSERT_EQ(Chmod(other, 0600).error, 0);
  KillInTheRename();
  EXPECT_FALSE(hidden_->IsLate(other));
  EXPECT_TRUE(hidden_->IsLate(d_));
}

// The notes are not the cache's: one that has no row of what they are about, as
// a new one, asks each time too.
TEST_F(LateRequestTest, ACacheThatHasNoRowOfItAsksToo) {
  KillInTheRename();
  for (std::string_view rows :
       {"dentries", "dirty", "directories", "inodes WHERE id <> 1"}) {
    ASSERT_THAT(db_.Exec(absl::StrCat("DELETE FROM ", rows)), IsOk());
  }
  ASSERT_NO_FATAL_FAILURE(StartAgain("boot"));
  ASSERT_OK_AND_ASSIGN(d_, Id("d"));
  EXPECT_FALSE(KernelKeeps("old"));
  DoTheRename();
  EXPECT_EQ(Lookup(d_, "old").second.nodeid, 0u);
}

// The change may be done by the time of the next start, here a removal.
TEST_F(LateRequestTest, ItsObjectMayBeGone) {
  ASSERT_THAT(BackingRenameat2(DirFd::Cwd(), Path("d/other"), DirFd::Cwd(),
                               Path("d/old"), 0),
              IsOk());
  KillInTheRename();
  EXPECT_THAT(List(d_, /*plus=*/false),
              IsOkAndHolds(UnorderedElementsAre(".", "..", "old")));
}

// What it may change is read from the rows, and a start that cannot does not
// serve.
TEST_F(LateRequestTest, AMarkWhoseRowIsGoneIsOfNoLateObject) {
  InodeId changed[] = {kNoRow, d_};
  ASSERT_THAT(MarkAttrsUnknown(ctx_, d_), IsOk());
  ASSERT_THAT(NoteLateObjects(ctx_, *hidden_, changed), IsOk());
  EXPECT_THAT(hidden_->late(), SizeIs(1));
}

// The number may be of another object by now.
TEST_F(LateRequestTest, AnObjectWithTheNumberAloneIsNotIt) {
  ASSERT_OK_AND_ASSIGN(AttrAndHandle row, GetAttrAndHandle(ctx_, d_));
  LateObject other_type = {.object = row.handle, .ino = row.attr.backing_ino};
  ++other_type.object.handle_type;
  LateObject other_bytes = {.object = row.handle, .ino = row.attr.backing_ino};
  ++other_bytes.object.bytes.back();
  ASSERT_THAT(hidden_->AddLate(db_, {{other_type, other_bytes}}), IsOk());
  ASSERT_THAT(FindLateRows(ctx_, *hidden_), IsOk());
  EXPECT_FALSE(hidden_->IsLate(d_));
}

TEST_F(LateRequestTest, RowsThatCannotBeReadEndTheStart) {
  constexpr char kBreak[] = "ALTER TABLE inodes RENAME COLUMN handle TO taken";
  constexpr char kMend[] = "ALTER TABLE inodes RENAME COLUMN taken TO handle";
  InodeId changed[] = {d_};
  ASSERT_THAT(ctx_.db.Exec(kBreak), IsOk());
  EXPECT_THAT(NoteLateObjects(ctx_, *hidden_, changed), Not(IsOk()));
  EXPECT_THAT(FindLateRows(ctx_, *hidden_), IsOk());
  ASSERT_THAT(ctx_.db.Exec(kMend), IsOk());
  ASSERT_THAT(MarkAttrsUnknown(ctx_, d_), IsOk());
  ASSERT_THAT(NoteLateObjects(ctx_, *hidden_, changed), IsOk());
  EXPECT_THAT(FindLateRows(ctx_, *hidden_), IsOk());
  ASSERT_THAT(ctx_.db.Exec(kBreak), IsOk());
  EXPECT_THAT(FindLateRows(ctx_, *hidden_), Not(IsOk()));
  ASSERT_THAT(ctx_.db.Exec(kMend), IsOk());

  ASSERT_OK_AND_ASSIGN(sqlite3::Connection empty,
                       sqlite3::ConnectionFactory{.path = ":memory:"}.Open());
  Context no_tables{.db = empty, .mounts = mounts_, .rng = bitgen_};
  EXPECT_THAT(FindLateRows(no_tables, *hidden_), Not(IsOk()));
}

// What cannot be noted gets no name there. (Of a create it is known only once
// it has been made.)
TEST_F(LateRequestTest, WhatCannotBeNotedIsNotPutThere) {
  KillInTheRename();
  InodeId linked = TopLevel("linked");
  TopLevel("moved");
  TopLevel("exchanged");
  EXPECT_THAT(NoteNamedInLateDirectory(ctx_, d_, kNoRow), Not(IsOk()));
  auto change_names = [&] {
    return std::array{
        Link(linked, d_, "link").error,
        Rename2(kRootInode, "moved", d_, "new", 0).error,
        Rename2(d_, "other", kRootInode, "exchanged", RENAME_EXCHANGE).error,
    };
  };
  ASSERT_THAT(db_.Exec("ALTER TABLE late_objects RENAME TO away"), IsOk());
  EXPECT_THAT(change_names(), testing::Each(testing::Ne(0)));
  EXPECT_EQ(Mkdir(d_, "made").first.error, -EEXIST);
  ASSERT_THAT(db_.Exec("ALTER TABLE away RENAME TO late_objects"), IsOk());
  EXPECT_THAT(change_names(), testing::Each(0));
}

// The note goes with the transaction that records the object, if that fails (on
// a full disk, say), and is made again with the next.
TEST_F(LateRequestTest, WhatIsRecordedLaterIsNotedThen) {
  AssertMayWaitForDisk();
  KillInTheRename();
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse BEFORE INSERT ON "
                       "directories BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  ASSERT_NE(Mkdir(d_, "made").first.error, 0);
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse"), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId made, Id("made", d_));
  ASSERT_OK_AND_ASSIGN(AttrAndHandle row, GetAttrAndHandle(ctx_, made));
  ASSERT_OK_AND_ASSIGN(
      HiddenNameNotes notes,
      HiddenNameNotes::Open(ctx_.cache, [] { return HiddenNameKey(); }));
  EXPECT_THAT(notes.Late(),
              IsOkAndHolds(Contains(Field(&LateObject::object, row.handle))));
}

// A directory that is gone takes its note with it.
TEST_F(LeftHiddenNamesTest, ANotedDirectoryThatIsGoneIsForgotten) {
  AssertMayWaitForDisk();
  LeaveNames();
  ASSERT_THAT(HiddenIn(Path("d")), IsOkAndHolds(SizeIs(2)));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> names, HiddenIn(Path("d")));
  for (const std::string &name : names) {
    ASSERT_THAT(
        BackingUnlinkat(DirFd::Cwd(), Path(absl::StrCat("d/", name)), 0),
        IsOk());
  }
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("d"), AT_REMOVEDIR), IsOk());
  ASSERT_THAT(Find("boot"), IsOk());
  EXPECT_THAT(hidden_->Directories(), IsOkAndHolds(IsEmpty()));
}

// So does one that goes while the start looks into it. Where it cannot be read
// there is no start: the names could be told to a program.
TEST_F(LeftHiddenNamesTest, ANotedDirectoryThatGoesMeanwhileIsForgotten) {
  AssertMayWaitForDisk();
  LeaveNames();
  ASSERT_OK_AND_ASSIGN(std::vector<NotedDirectory> noted,
                       hidden_->Directories());
  ASSERT_THAT(noted, SizeIs(1));
  auto note = [&] {
    AssertMayWaitForDisk();
    return hidden_->Note(noted.front().directory, sqlite3::Durability::kNormal);
  };
  // Where two runs noted it, it is still listed once.
  BackingCalls one_note;
  observers_->Add(&one_note);
  ASSERT_THAT(Find("boot"), IsOk());
  observers_->Remove(&one_note);
  hidden_->SetConnection(1);
  ASSERT_THAT(note(), IsOk());
  ASSERT_THAT(hidden_->Directories(), IsOkAndHolds(SizeIs(2)));
  BackingCalls two_notes;
  observers_->Add(&two_notes);
  ASSERT_THAT(Find("boot"), IsOk());
  observers_->Remove(&two_notes);
  EXPECT_THAT(hidden_->Names(), SizeIs(2));
  EXPECT_EQ(absl::c_count(two_notes.calls, "getdents64"),
            absl::c_count(one_note.calls, "getdents64"));
  auto before_listing =
      std::count(two_notes.calls.begin(),
                 absl::c_find(two_notes.calls, "getdents64"), "statx");

  for (size_t bytes : kShortBy) {
    ShortGetdents() = bytes;
    EXPECT_THAT(Find("boot"), Not(IsOk()));
  }
  ShortGetdents() = 0;
  ASSERT_GT(before_listing, 1);
  for (ptrdiff_t gone_at : {ptrdiff_t{1}, before_listing}) {
    SCOPED_TRACE(gone_at);
    ASSERT_THAT(note(), IsOk());
    AtBackingCall gone("statx", [&](int count) {
      if (count == gone_at) StatxFailure() = ESTALE;
    });
    observers_->Add(&gone);
    EXPECT_THAT(Find("boot"), IsOk());
    observers_->Remove(&gone);
    EXPECT_THAT(hidden_->Directories(), IsOkAndHolds(IsEmpty()));
    EXPECT_FALSE(hidden_->HasPrior());
  }
}

// A run that ended between the two renames of a replacement: the file gets its
// name back, unless the other one has it already.
TEST_F(LeftHiddenNamesTest, AStartGivesANameBackThatWasTaken) {
  AssertMayWaitForDisk();
  for (std::string_view name : {"d", "e"}) {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path(name), 0755), IsOk());
  }
  WriteFile(Path("d/hidden"), "old");
  WriteFile(Path("e/hidden"), "old");
  WriteFile(Path("e/file"), "newer");
  Start();
  HideRemovedFiles();
  for (std::string name : {"d", "e"}) {
    SCOPED_TRACE(name);
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor fd,
        BackingOpenat(DirFd::Cwd(), Path(name), O_RDONLY | O_DIRECTORY));
    ASSERT_OK_AND_ASSIGN(FileHandle handle, FileHandle::FromFd(fd));
    ASSERT_THAT(hidden_->Take({.name = {.directory = 0, .name = "file"},
                               .hidden_name = "hidden"},
                              handle),
                IsOk());
    ASSERT_THAT(Find("boot"), IsOk());
    EXPECT_THAT(hidden_->TakenBefore(),
                IsOkAndHolds(testing::Eq(std::nullopt)));
    EXPECT_THAT(ReadFileToString(Path(absl::StrCat(name, "/file"))),
                IsOkAndHolds(name == "d" ? "old" : "newer"));
  }
}

// A stop leaves them if the mount is there, and a program may have the files;
// with the mount gone it leaves none, nor a note.
TEST_F(LeftHiddenNamesTest, AStopLeavesThemToPrograms) {
  AssertMayWaitForDisk();
  LeaveNames();
  EXPECT_EQ(Send(FUSE_DESTROY, 0, "").error, 0);
  EXPECT_THAT(HiddenIn(Path("d")), IsOkAndHolds(SizeIs(2)));
  EXPECT_THAT(hidden_->Directories(), IsOkAndHolds(SizeIs(1)));
}

// Nor has dcfs a file open as its name goes, which the NFS client would keep
// then; and the directory gets its time back.
TEST_F(LeftHiddenNamesTest, AStopWithTheMountGoneLeavesNone) {
  AssertMayWaitForDisk();
  LeaveNames();
  constexpr timespec kLongAgo = {.tv_sec = 1'000'000'000, .tv_nsec = 7};
  timespec times[] = {kLongAgo, kLongAgo};
  InodeId dir = static_cast<InodeId>(Lookup(kRootInode, "d").second.nodeid);
  ASSERT_THAT(BackingUtimensat(DirFd::Cwd(), Path("d"), times, 0), IsOk());
  ASSERT_THAT(MarkAttrsUnknown(ctx_, dir), IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> names, HiddenIn(Path("d")));
  absl::flat_hash_set<ino_t> files;
  for (const std::string &name : names) {
    files.insert(BackingIno(absl::StrCat("d/", name)));
  }
  DescriptorsAtRemovals removal(std::move(files));
  observers_->Add(&removal);
  // As there, where an unmount leaves the files open.
  ctx_.filesystem.inode_answers_from_memory = false;
  fs_->NoteMountGone();
  EXPECT_EQ(Send(FUSE_DESTROY, 0, "").error, 0);
  observers_->Remove(&removal);
  EXPECT_EQ(removal.removals(), 2);
  EXPECT_EQ(removal.descriptors(), 0);
  ASSERT_OK_AND_ASSIGN(struct statx stx,
                       BackingStatx(DirFd::Cwd(), Path("d"), 0, STATX_MTIME));
  EXPECT_EQ(stx.stx_mtime.tv_sec, kLongAgo.tv_sec);
  EXPECT_THAT(HiddenIn(Path("d")), IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(hidden_->Directories(), IsOkAndHolds(IsEmpty()));
}

// Calls `then` when the backing is asked for the parent of `dir`.
class AtParentLookup final : public ProtocolEvents {
 public:
  AtParentLookup(InodeId dir, absl::AnyInvocable<void()> then)
      : dir_(dir), then_(std::move(then)) {}
  void ParentLookupStarted(Context & /*ctx*/, Ino dir) override {
    if (static_cast<InodeId>(dir) == dir_) then_();
  }

 private:
  InodeId dir_;
  absl::AnyInvocable<void()> then_;
};

// The rules for mountpoints= (formal/README.md, "The names below model"),
// over SOURCE with "x", "only" and "sub/old" in "mp"; "y", another link of
// "mp/x"; "z"; and "f" and "e/g" in "d". A run with no names has cached and
// synced it all, and stopped. An NFS client's handles lead below.
class NamesBelowTest : public DirCacheFSTest {
 protected:
  static constexpr mode_t kOldMode = 0644;
  static constexpr mode_t kNewMode = 0604;
  static constexpr int64_t kNoMark = -1;
  static constexpr InodeId kNoSuchRow = 99999;
  using Names = absl::btree_set<std::string>;
  enum class Stop { kOrderly, kCrash };

  void SetUp() override {
    DirCacheFSTest::SetUp();
    for (std::string_view dir : {"mp", "mp/sub", "d", "d/e", "mp2"}) {
      ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path(dir), 0755), IsOk());
    }
    for (std::string_view file :
         {"mp/x", "mp/only", "mp/sub/old", "mp2/a", "z", "d/f", "d/e/g"}) {
      WriteFile(Path(file));
      ASSERT_NO_FATAL_FAILURE(ChangeMode(file, kOldMode));
    }
    ASSERT_THAT(
        BackingLinkat(DirFd::Cwd(), Path("mp/x"), DirFd::Cwd(), Path("y"), 0),
        IsOk());
    // Or a listing below could be in the tick of a directory's last change, and
    // the next one would still have its access time to move.
    ASSERT_THAT(WaitOutEveryStamp(), IsOk());
    Start();
    ASSERT_THAT(SetBootId(db_, "boot"), IsOk());
    ASSERT_THAT(SetMountId(db_, kMountId), IsOk());
    ASSERT_OK_AND_ASSIGN(mp_, Id("mp"));
    ASSERT_OK_AND_ASSIGN(sub_, Id("sub", mp_));
    ASSERT_OK_AND_ASSIGN(mp2_, Id("mp2"));
    ASSERT_OK_AND_ASSIGN(d_, Id("d"));
    ASSERT_OK_AND_ASSIGN(e_, Id("e", d_));
    for (InodeId dir : {kRootInode, mp_, sub_, mp2_, d_, e_}) {
      ASSERT_THAT(List(dir, true), IsOk());
    }
    ASSERT_OK_AND_ASSIGN(x_, Id("x", mp_));
    ASSERT_OK_AND_ASSIGN(only_, Id("only", mp_));
    ASSERT_OK_AND_ASSIGN(old_, Id("old", sub_));
    ASSERT_OK_AND_ASSIGN(z_, Id("z"));
    ASSERT_OK_AND_ASSIGN(f_, Id("f", d_));
    ASSERT_THAT(SyncWhole(ctx_), IsOk());
    ASSERT_THAT(Dirty(), IsEmpty());
  }

  // The daemon stops, or dies, and starts again with `names`, as main.cc
  // starts it.
  void StartAgain(const Names &names, Stop stop = Stop::kOrderly,
                  std::string_view boot_id = "boot") {
    ASSERT_THAT(TryStartAgain(names, stop, boot_id), IsOk());
    ASSERT_NO_FATAL_FAILURE(Start(/*after_startup=*/true));
  }
  absl::Status TryStartAgain(const Names &names, Stop stop,
                             std::string_view boot_id) {
    AssertMayWaitForDisk();
    if (se_ != nullptr) EndSession(se_);
    se_ = nullptr;
    if (stop == Stop::kOrderly) {
      RETURN_IF_ERROR(FinishRun(ctx_));
    } else {
      RETURN_IF_ERROR(SetCleanShutdown(db_, false));
    }
    fs_.reset();
    ctx_.mounts = MountFds();  // A new process's is empty.
    RETURN_IF_ERROR(SetNoAtime(ctx_.mounts));
    ctx_.mountpoints = {};
    ctx_.mountpoints.names = names;
    ASSIGN_OR_RETURN(FileDescriptor source, OpenSource());
    std::vector<std::string> list(names.begin(), names.end());
    ASSIGN_OR_RETURN(MountpointsOnBacking found,
                     CheckMountpointsOnBacking(ctx_.filesystem, source, list));
    FailsAStatement failure(db_, start_fails_at_, start_fails_in_);
    absl::Status started =
        Startup(ctx_, request_, std::move(source), boot_id, mount_id_,
                /*dead_connection_lives=*/false, found);
    start_failed_ = failure.failed();
    return started;
  }

  void ChangeMode(std::string_view path, mode_t mode) {
    ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path(path), mode, 0), IsOk());
  }
  void Move(std::string_view from, std::string_view to) {
    ASSERT_THAT(
        BackingRenameat2(DirFd::Cwd(), Path(from), DirFd::Cwd(), Path(to), 0),
        IsOk());
  }
  void Remove(std::string_view path) {
    ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path(path), 0), IsOk());
  }

  mode_t ModeOf(InodeId id) {
    auto [reply, attr] = Getattr(id);
    EXPECT_EQ(reply.error, 0) << id;
    return attr.mode & ALLPERMS;
  }
  // The node of `name` as a LOOKUP answers it: 0 if there is none.
  InodeId Find(InodeId dir, std::string_view name) {
    auto [reply, entry] = Lookup(dir, name);
    EXPECT_EQ(reply.error, 0) << name;
    return static_cast<InodeId>(entry.nodeid);
  }
  // What an OPENDIR with `flags` is answered.
  absl::StatusOr<struct fuse_open_out> OpenReplyAs(InodeId dir,
                                                   uint32_t flags) {
    Reply reply = Opendir(dir, flags);
    struct fuse_open_out out{};
    if (reply.error != 0 || reply.payload.size() != sizeof(out)) {
      return ErrnoToStatus(-reply.error, "opendir reply");
    }
    ReadBytes(reply.payload, out);
    return out;
  }
  // The open directory's handle.
  absl::StatusOr<uint64_t> OpenAs(InodeId dir, uint32_t flags) {
    ASSIGN_OR_RETURN(struct fuse_open_out out, OpenReplyAs(dir, flags));
    return out.fh;
  }
  Reply CloseDirectory(InodeId dir, uint64_t fh) {
    struct fuse_release_in in = {};
    in.fh = fh;
    std::string body;
    AppendBytes(body, in);
    return Send(FUSE_RELEASEDIR, static_cast<uint64_t>(dir), body);
  }
  std::vector<std::string> CallsOf(absl::FunctionRef<void()> requests) {
    BackingCalls calls;
    observers_->Add(&calls);
    requests();
    observers_->Remove(&calls);
    return std::move(calls.calls);
  }
  // What the mark of `id` needs, or kNoMark.
  int64_t Needs(InodeId id) {
    absl::StatusOr<sqlite3::Statement *> row =
        db_.Prepared("SELECT needs FROM dirty WHERE inode = ?");
    EXPECT_THAT(row, IsOk());
    EXPECT_THAT((*row)->Bind(1, id), IsOk());
    std::vector<int64_t> needs;
    EXPECT_THAT((*row)->ForEachRow([&](sqlite3::Statement &r) {
      needs.push_back(r.Column<int64_t>(0));
      return absl::OkStatus();
    }),
                IsOk());
    return needs.empty() ? kNoMark : needs.front();
  }
  bool Known(InodeId id) {
    absl::StatusOr<bool> known = KnownOutside(ctx_, id);
    EXPECT_THAT(known, IsOk());
    return known.ok() && *known;
  }

  // Where the next starts fail (FailsAStatement; 0: nowhere), and whether the
  // last one got there.
  int64_t start_fails_at_ = 0;
  std::vector<std::string_view> start_fails_in_;
  bool start_failed_ = false;
  InodeId mp_ = 0, sub_ = 0, mp2_ = 0, d_ = 0, e_ = 0;
  InodeId x_ = 0, only_ = 0, old_ = 0, z_ = 0, f_ = 0;
};

// What is outside for sure keeps its facts at a start with a new name: no mark,
// and no request on it asks the backing. All below is unknown, and so is "y",
// with its other link there; their rows and handles stay.
TEST_F(NamesBelowTest, AStartWithANewNameForgetsWhatMayBeBelow) {
  std::vector<std::string> calls =
      CallsOf([&] { ASSERT_NO_FATAL_FAILURE(StartAgain({"mp"})); });
  EXPECT_THAT(calls, Not(Contains("syncfs")));
  EXPECT_THAT(Dirty(), IsEmpty());
  EXPECT_THAT(CallsOf([&] {
                EXPECT_EQ(Find(kRootInode, "z"), z_);
                EXPECT_EQ(ModeOf(z_), kOldMode);
                EXPECT_EQ(Find(d_, "f"), f_);
                EXPECT_EQ(ModeOf(f_), kOldMode);
                EXPECT_THAT(List(d_, true), IsOk());
              }),
              IsEmpty());
  for (InodeId id : {mp_, sub_, x_, only_, old_}) {
    EXPECT_FALSE(Known(id)) << id;
  }
  // Changed natively, and read each time.
  for (mode_t mode : {kNewMode, kOldMode}) {
    for (std::string_view path : {"mp/x", "mp/only", "mp/sub/old"}) {
      ASSERT_NO_FATAL_FAILURE(ChangeMode(path, mode));
    }
    for (InodeId id : {x_, only_, old_}) EXPECT_EQ(ModeOf(id), mode) << id;
    EXPECT_EQ(Find(kRootInode, "y"), x_);
    EXPECT_EQ(Find(sub_, "old"), old_);
  }
  // The next start with it forgets nothing more, and reads as little.
  ASSERT_NO_FATAL_FAILURE(StartAgain({"mp"}));
  EXPECT_TRUE(Known(z_));
  EXPECT_THAT(Dirty(), IsEmpty());
}

// v0.3.0 recorded what is below a name as anything else. Its record has the
// rows of the names; an empty one may be of a name whose row it had lost.
TEST_F(NamesBelowTest, AnUpdateFindsTheNamesOfTheOldRecord) {
  ASSERT_THAT(SetClosedMountpoints(db_, absl::StrCat(mp_, ",", mp2_)), IsOk());
  // (After the name was taken out, or with it: the same.)
  ASSERT_NO_FATAL_FAILURE(ChangeMode("mp/x", kNewMode));
  ASSERT_NO_FATAL_FAILURE(ChangeMode("mp2/a", kNewMode));
  WriteFile(Path("mp/sub/new"));
  ASSERT_NO_FATAL_FAILURE(StartAgain({}));
  EXPECT_THAT(CallsOf([&] { EXPECT_EQ(ModeOf(z_), kOldMode); }), IsEmpty());
  EXPECT_EQ(ModeOf(Find(kRootInode, "y")), kNewMode);
  EXPECT_EQ(ModeOf(Find(mp2_, "a")), kNewMode);
  EXPECT_NE(Find(sub_, "new"), 0);
}

TEST_F(NamesBelowTest, AnUpdateWithTheNameStillSetForgetsWhatWasRecorded) {
  for (const std::string &record : {std::string(), absl::StrCat(mp_)}) {
    SCOPED_TRACE(record);
    ASSERT_NO_FATAL_FAILURE(StartAgain({}));
    ASSERT_OK_AND_ASSIGN(x_, Id("x", mp_));
    ASSERT_THAT(RefreshAttrs(ctx_, request_, x_), IsOk());
    ASSERT_THAT(SetClosedMountpoints(db_, record), IsOk());
    ASSERT_NO_FATAL_FAILURE(StartAgain({"mp"}));
    EXPECT_FALSE(Known(x_));
    EXPECT_TRUE(Known(z_));
    for (mode_t mode : {kNewMode, kOldMode}) {
      ASSERT_NO_FATAL_FAILURE(ChangeMode("mp/x", mode));
      EXPECT_EQ(ModeOf(Find(kRootInode, "y")), mode);
    }
  }
}

// An empty record, once in a cache's life: one sync, then what no name leads to
// is read again, as a file with a link that no name is known of. No mark, and
// no read of anything else.
TEST_F(NamesBelowTest, AnUpdateForgetsWhatALostNameMayHaveHad) {
  ASSERT_THAT(SetClosedMountpoints(db_, ""), IsOk());
  std::vector<std::string> calls =
      CallsOf([&] { ASSERT_NO_FATAL_FAILURE(StartAgain({})); });
  EXPECT_THAT(calls, Contains("syncfs").Times(1));
  EXPECT_THAT(Dirty(), IsEmpty());
  EXPECT_THAT(CallsOf([&] {
                for (InodeId id : {x_, only_, old_, z_, f_}) ModeOf(id);
                for (InodeId dir : {kRootInode, mp_, sub_, d_, e_}) {
                  EXPECT_THAT(List(dir, true), IsOk());
                }
              }),
              IsEmpty());
  EXPECT_THAT(CallsOf([&] { ASSERT_NO_FATAL_FAILURE(StartAgain({})); }),
              Not(Contains("syncfs")));

  // Now a name was there, and its row is lost.
  std::string name = "mp";
  ASSERT_THAT(MarkUnknown(ctx_, kRootInode, {&name, 1}), IsOk());
  ASSERT_THAT(SetClosedMountpoints(db_, ""), IsOk());
  ASSERT_NO_FATAL_FAILURE(ChangeMode("mp/x", kNewMode));
  ASSERT_NO_FATAL_FAILURE(ChangeMode("mp/only", kNewMode));
  WriteFile(Path("mp/sub/new"));
  ASSERT_NO_FATAL_FAILURE(StartAgain({}));
  EXPECT_THAT(Dirty(), IsEmpty());
  EXPECT_EQ(ModeOf(Find(kRootInode, "y")), kNewMode);
  EXPECT_EQ(ModeOf(only_), kNewMode);
  EXPECT_NE(Find(sub_, "new"), 0);
}

// A cache with nothing in it has nothing to read again.
TEST_F(NamesBelowTest, AnUpdateOfAnEmptyCacheSyncsNothing) {
  ASSERT_THAT(db_.Exec("DELETE FROM inodes WHERE id != 1"), IsOk());
  ASSERT_THAT(SetClosedMountpoints(db_, ""), IsOk());
  EXPECT_THAT(CallsOf([&] { ASSERT_NO_FATAL_FAILURE(StartAgain({})); }),
              Not(Contains("syncfs")));
  EXPECT_THAT(GetClosedMountpoints(db_), IsOkAndHolds("/"));
}

// If that sync fails, so does the start, and the record says so to the next.
TEST_F(NamesBelowTest, AnUpdateThatCannotSyncLeavesItsRecord) {
  ASSERT_THAT(SetClosedMountpoints(db_, ""), IsOk());
  SyncfsFailure() = EIO;
  EXPECT_EQ(StatusToErrno(TryStartAgain({}, Stop::kOrderly, "boot")), EIO);
  EXPECT_THAT(GetClosedMountpoints(db_), IsOkAndHolds(""));
  EXPECT_THAT(
      CallsOf([&] { ASSERT_NO_FATAL_FAILURE(StartAgain({}, Stop::kCrash)); }),
      Contains("syncfs").Times(1));
  EXPECT_THAT(GetClosedMountpoints(db_), IsOkAndHolds("/"));
}

// A SOURCE that does not say whether it is read-only fails the start, before
// the record changes.
TEST_F(NamesBelowTest, AStartThatCannotAskWhetherSourceIsReadOnlyFails) {
  ASSERT_THAT(SetClosedMountpoints(db_, ""), IsOk());
  // Only the start's own first question fails.
  AtBackingCall asked("fstatvfs",
                      [](int n) { StatvfsFailure() = n == 1 ? EIO : 0; });
  observers_->Add(&asked);
  EXPECT_EQ(StatusToErrno(TryStartAgain({}, Stop::kCrash, "boot")), EIO);
  observers_->Remove(&asked);
  StatvfsFailure() = 0;
  EXPECT_THAT(GetClosedMountpoints(db_), IsOkAndHolds(""));
  EXPECT_THAT(TryStartAgain({}, Stop::kOrderly, "boot"), IsOk());
  EXPECT_THAT(GetClosedMountpoints(db_), IsOkAndHolds("/"));
}

// Over a SOURCE that is read-only from the start there is nothing to sync, so
// the start goes on. What was changed before may be in memory alone, so the
// record says that a name was taken out: what is read again gets a mark.
TEST_F(NamesBelowTest, AnUpdateOverAReadOnlySourceStarts) {
  ASSERT_THAT(SetClosedMountpoints(db_, ""), IsOk());
  std::string name = "mp";
  ASSERT_THAT(MarkUnknown(ctx_, kRootInode, {&name, 1}), IsOk());
  StatvfsReadOnly() = true;
  EXPECT_THAT(TryStartAgain({}, Stop::kOrderly, "boot"), IsOk());
  EXPECT_THAT(GetClosedMountpoints(db_), IsOkAndHolds("./"));
  ASSERT_NO_FATAL_FAILURE(Start(/*after_startup=*/true));
  EXPECT_THAT(Dirty(), IsEmpty());
  ModeOf(only_);
  EXPECT_NE(Needs(only_), kNoMark);
  StatvfsReadOnly() = false;
}

TEST_F(NamesBelowTest, ARecordOfNoFormIsDamage) {
  for (std::string_view damaged : {"mp", "2,", "2;5", ".mp/"}) {
    ASSERT_THAT(SetClosedMountpoints(db_, damaged), IsOk());
    EXPECT_THAT(TryStartAgain({}, Stop::kCrash, "boot"),
                StatusIs(absl::StatusCode::kInvalidArgument,
                         HasSubstr("closed_mountpoints")))
        << damaged;
  }
}

// A name taken out opens what is below it again, whatever became of its
// directory, and whether another is set or stays set. What was changed natively
// may not be on the disk: the first record of each object says so.
TEST_F(NamesBelowTest, ANameTakenOutIsReadAgainAndMarked) {
  for (const auto &[before, after] :
       {std::pair(Names{"mp"}, Names{}), std::pair(Names{"mp"}, Names{"mp2"}),
        std::pair(Names{"mp", "mp2"}, Names{"mp2"})}) {
    SCOPED_TRACE(absl::StrCat(absl::StrJoin(before, ","), " to ",
                              absl::StrJoin(after, ",")));
    ASSERT_NO_FATAL_FAILURE(StartAgain(before));
    ASSERT_THAT(SyncWhole(ctx_), IsOk());
    ASSERT_NO_FATAL_FAILURE(ChangeMode("mp/x", kNewMode));
    ASSERT_NO_FATAL_FAILURE(ChangeMode("mp/only", kNewMode));
    WriteFile(Path("mp/sub/new"));
    ASSERT_NO_FATAL_FAILURE(StartAgain(after));
    EXPECT_NE(Find(sub_, "new"), 0);
    EXPECT_NE(Needs(sub_), kNoMark);
    EXPECT_EQ(Find(mp_, "only"), only_);
    EXPECT_EQ(ModeOf(only_), kNewMode);
    EXPECT_NE(Needs(only_), kNoMark);
    EXPECT_NE(Needs(mp_), kNoMark);
    EXPECT_EQ(ModeOf(Find(kRootInode, "y")), kNewMode);
    EXPECT_TRUE(Known(only_));
    EXPECT_THAT(CallsOf([&] { EXPECT_EQ(ModeOf(only_), kNewMode); }),
                IsEmpty());
    EXPECT_EQ(Needs(z_), kNoMark);
    // The next start on this boot still marks; not one after it.
    ASSERT_NO_FATAL_FAILURE(StartAgain(after));
    EXPECT_TRUE(ctx_.mountpoints.taken_out);
    ASSERT_NO_FATAL_FAILURE(
        StartAgain(after, Stop::kOrderly, absl::StrCat("after ", mp_)));
    EXPECT_FALSE(ctx_.mountpoints.taken_out);
    ASSERT_NO_FATAL_FAILURE(StartAgain({}));
    ASSERT_NO_FATAL_FAILURE(ChangeMode("mp/x", kOldMode));
    ASSERT_NO_FATAL_FAILURE(ChangeMode("mp/only", kOldMode));
    ASSERT_NO_FATAL_FAILURE(Remove("mp/sub/new"));
  }
}

// With a name set, what is found for the first time is marked, as the native
// change that brought it out may not be on the disk. A start over the same
// mount opens none of it; one over another mount opens each once by its handle,
// and the directory twice again, to list it and to look its names up in it.
TEST_F(NamesBelowTest, AStartOverAnotherMountOpensWhatWasFirstFound) {
  ASSERT_NO_FATAL_FAILURE(StartAgain({"mp", "mp2"}));
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  ASSERT_THAT(Dirty(), IsEmpty());
  ASSERT_NO_FATAL_FAILURE(StartAgain({"mp"}));
  InodeId a = Find(mp2_, "a");
  EXPECT_EQ(ModeOf(a), kOldMode);
  ASSERT_THAT(ListAndProbe(ctx_, mp2_), IsOk());
  EXPECT_THAT(Dirty(), UnorderedElementsAre(mp2_, a));
  auto opens = [&] {
    return absl::c_count(
        CallsOf([&] { ASSERT_NO_FATAL_FAILURE(StartAgain({"mp"})); }),
        "open_by_handle_at");
  };
  EXPECT_EQ(opens(), 0);
  EXPECT_THAT(Dirty(), UnorderedElementsAre(mp2_, a));
  ++mount_id_;
  EXPECT_EQ(opens(), 4);
}

// The names are recorded, not their rows: one whose directory went with it is
// seen by the next start all the same.
TEST_F(NamesBelowTest, ANameWhoseDirectoryIsGoneIsTakenOut) {
  ASSERT_NO_FATAL_FAILURE(StartAgain({"mp"}));
  ASSERT_NO_FATAL_FAILURE(ChangeMode("mp/x", kNewMode));
  ASSERT_NO_FATAL_FAILURE(Move("mp", "moved"));
  ASSERT_THAT(DeleteInode(ctx_, mp_), IsOk());
  ASSERT_NO_FATAL_FAILURE(StartAgain({}));
  EXPECT_TRUE(ctx_.mountpoints.taken_out);
  EXPECT_EQ(ModeOf(Find(kRootInode, "y")), kNewMode);
  EXPECT_NE(Needs(x_), kNoMark);
}

// A directory moved through dcfs while it was no name's, not synced; then a
// name covers it and goes. Its mark stays all the while, so once a power loss
// has undone the move, the cache does not have it.
TEST_F(NamesBelowTest, ADirtyDirectoryBelowKeepsItsMark) {
  EXPECT_EQ(Rename(sub_, "old", sub_, "new").error, 0);
  ASSERT_NE(Needs(sub_), kNoMark);
  ASSERT_NO_FATAL_FAILURE(StartAgain({"mp"}));
  EXPECT_NE(Needs(sub_), kNoMark);
  ASSERT_NO_FATAL_FAILURE(StartAgain({}));
  EXPECT_THAT(List(sub_, false),
              IsOkAndHolds(UnorderedElementsAre(".", "..", "new")));
  EXPECT_NE(Needs(sub_), kNoMark);
  ASSERT_NO_FATAL_FAILURE(Move("mp/sub/new", "mp/sub/old"));
  ASSERT_NO_FATAL_FAILURE(StartAgain({}, Stop::kCrash, "another boot"));
  EXPECT_THAT(List(sub_, false),
              IsOkAndHolds(UnorderedElementsAre(".", "..", "old")));
}

// Whatever a mark of a file below waits for.
TEST_F(NamesBelowTest, EveryMarkBelowStays) {
  ASSERT_THAT(MarkDirty(ctx_, {{x_}}, DirtyNeeds::kChanged), IsOk());
  ASSERT_THAT(MarkDirty(ctx_, {{only_}}, DirtyNeeds::kWritten), IsOk());
  ASSERT_THAT(MarkFailed(ctx_, old_), IsOk());
  ASSERT_THAT(MarkAtimeDirty(ctx_, mp2_), IsOk());
  ASSERT_NO_FATAL_FAILURE(StartAgain({"mp", "mp2"}));
  EXPECT_EQ(Needs(x_), static_cast<int64_t>(DirtyNeeds::kChanged));
  EXPECT_EQ(Needs(only_), static_cast<int64_t>(DirtyNeeds::kWritten));
  EXPECT_EQ(Needs(old_), static_cast<int64_t>(DirtyNeeds::kFailed));
  EXPECT_THAT(Dirty(), UnorderedElementsAre(x_, only_, old_, mp2_));
}

// A recovery does not know where what it recovers is: "z" was moved out of "mp"
// through dcfs, and the power loss undid that. The name it had when dcfs died
// does not show it to be outside. A new mount of SOURCE on the same boot too.
TEST_F(NamesBelowTest, ARecoveryDoubtsWhereItsObjectsAre) {
  for (bool new_boot : {true, false}) {
    SCOPED_TRACE(new_boot);
    ASSERT_NO_FATAL_FAILURE(StartAgain({"mp"}));
    EXPECT_EQ(Rename(mp_, "only", d_, "only").error, -EROFS);  // "mp" itself.
    ASSERT_NE(Find(sub_, "old"), 0);
    EXPECT_EQ(Rename(sub_, "old", d_, "old").error, 0);
    EXPECT_EQ(ModeOf(old_), kOldMode);
    EXPECT_TRUE(Known(old_));
    // The power loss, or the new mount after one, undid it.
    ASSERT_NO_FATAL_FAILURE(Move("d/old", "mp/sub/old"));
    if (!new_boot) ++mount_id_;
    ASSERT_NO_FATAL_FAILURE(
        StartAgain({"mp"}, Stop::kCrash, new_boot ? "second boot" : "boot"));
    EXPECT_EQ(Find(d_, "old"), 0);
    for (mode_t mode : {kNewMode, kOldMode}) {
      ASSERT_NO_FATAL_FAILURE(ChangeMode("mp/sub/old", mode));
      EXPECT_EQ(ModeOf(old_), mode);
    }
    EXPECT_FALSE(Known(old_));
    ASSERT_NO_FATAL_FAILURE(StartAgain({}));
    ASSERT_NO_FATAL_FAILURE(StartAgain({}, Stop::kOrderly, "boot"));
  }
}

// The access time that a program is shown of what is below is the backing's:
// not a later one that dcfs stamped in its cache before the name was set, nor
// one that a program turned back natively since.
TEST_F(NamesBelowTest, AnAccessTimeBelowIsTheBackings) {
  auto shown = [&](InodeId id) {
    auto [reply, attr] = Getattr(id);
    EXPECT_EQ(reply.error, 0);
    return absl::FromUnixSeconds(static_cast<int64_t>(attr.atime)) +
           absl::Nanoseconds(attr.atimensec);
  };
  SetTimes(Path("mp/sub"), kOldAtimeAgo, kOldMtimeAgo);
  ASSERT_THAT(MarkAttrsUnknown(ctx_, sub_), IsOk());
  ASSERT_THAT(DropAtimeStamp(ctx_, sub_), IsOk());
  ASSERT_THAT(List(sub_, true), IsOk());
  ASSERT_GT(shown(sub_), BackingAtime(Path("mp/sub")))
      << "stamped in the cache";
  ASSERT_NO_FATAL_FAILURE(StartAgain({"mp"}));
  EXPECT_EQ(shown(sub_), BackingAtime(Path("mp/sub")));
  SetTimes(Path("mp/sub"), 2 * kOldAtimeAgo, kOldMtimeAgo);
  EXPECT_EQ(shown(sub_), BackingAtime(Path("mp/sub")));
}

// A READLINK below stamps the source, which alone has the time, and says
// nothing: the cache is not meant to have it.
TEST_F(NamesBelowTest, AReadlinkBelowIsStampedOnTheSource) {
  ASSERT_THAT(BackingSymlinkat("target", DirFd::Cwd(), Path("mp/sub/link")),
              IsOk());
  SetTimes(Path("mp/sub/link"), kOldAtimeAgo, kOldMtimeAgo);
  absl::Time old = BackingAtime(Path("mp/sub/link"));
  ASSERT_THAT(MarkDirComplete(ctx_, sub_, false), IsOk());
  ASSERT_THAT(MarkUnknown(ctx_, sub_, {{"link"}}), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId link, Id("link", sub_));
  ASSERT_NO_FATAL_FAILURE(StartAgain({"mp"}));
  ASSERT_FALSE(Known(link));
  WarningCapture capture;
  EXPECT_EQ(Send(FUSE_READLINK, static_cast<uint64_t>(link), "").payload,
            "target");
  EXPECT_THAT(capture.lines, IsEmpty());
  EXPECT_GT(BackingAtime(Path("mp/sub/link")), old);
}

// A count of 0 of a file whose only link was below: the power loss undid its
// removal, and it is not outside for that (DoubtUnlinkedRows).
TEST_F(NamesBelowTest, AnUndoneRemovalBelowIsNotTakenForOneOutside) {
  ASSERT_NO_FATAL_FAILURE(StartAgain({"mp"}));
  // As the removal left it while the file was open.
  ASSERT_THAT(
      db_.Exec(absl::StrCat("UPDATE inodes SET nlink = 0 WHERE id = ", old_)),
      IsOk());
  ASSERT_NO_FATAL_FAILURE(StartAgain({"mp"}, Stop::kCrash, "another boot"));
  ASSERT_NO_FATAL_FAILURE(ChangeMode("mp/sub/old", kNewMode));
  EXPECT_FALSE(Known(old_));
  EXPECT_EQ(ModeOf(old_), kNewMode);
  ASSERT_NO_FATAL_FAILURE(ChangeMode("mp/sub/old", kOldMode));
  EXPECT_EQ(ModeOf(old_), kOldMode);
}

// How long the kernel may keep a reply: a rename or a link takes a file below
// with the timeout of its name and attributes, which its reply cannot change.
TEST_F(NamesBelowTest, WhatMayGoBelowIsNotKeptByTheKernel) {
  ASSERT_NO_FATAL_FAILURE(StartAgain({"mp"}));
  auto expect = [&](const struct fuse_entry_out &entry, bool name, bool attrs) {
    EXPECT_EQ(entry.entry_valid != 0 || entry.entry_valid_nsec != 0, name);
    EXPECT_EQ(entry.attr_valid != 0 || entry.attr_valid_nsec != 0, attrs);
  };
  struct Case {
    std::string_view what;
    InodeId dir;
    std::string_view name;
    bool keeps_name;
    bool keeps_attrs;
  };
  for (const Case &c : {
           Case{.what = "a directory",
                .dir = kRootInode,
                .name = "d",
                .keeps_name = true,
                .keeps_attrs = true},
           Case{.what = "a file",
                .dir = kRootInode,
                .name = "z",
                .keeps_name = false,
                .keeps_attrs = true},
           Case{.what = "a file with a link below",
                .dir = kRootInode,
                .name = "y",
                .keeps_name = false,
                .keeps_attrs = false},
           Case{.what = "no name",
                .dir = d_,
                .name = "none",
                .keeps_name = true,
                .keeps_attrs = false},
           Case{.what = "a file below",
                .dir = sub_,
                .name = "old",
                .keeps_name = false,
                .keeps_attrs = false},
           Case{.what = "no name below",
                .dir = sub_,
                .name = "none",
                .keeps_name = false,
                .keeps_attrs = false},
       }) {
    SCOPED_TRACE(c.what);
    auto [reply, entry] = Lookup(c.dir, c.name);
    ASSERT_EQ(reply.error, 0);
    expect(entry, c.keeps_name, c.keeps_attrs);
    if (entry.nodeid == 0) continue;
    ASSERT_OK_AND_ASSIGN(auto listed, PlusEntries(c.dir));
    ASSERT_TRUE(listed.contains(std::string(c.name)));
    expect(listed.at(std::string(c.name)), c.keeps_name, c.keeps_attrs);
  }
  // A directory below.
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("mp/sub/dir"), 0755), IsOk());
  expect(Lookup(sub_, "dir").second, false, false);
  // One made here, and a link.
  Created made = Create(d_, "made", O_RDWR);
  ASSERT_EQ(made.reply.error, 0);
  struct fuse_entry_out entry{};
  ReadBytes(made.reply.payload, entry);
  EXPECT_EQ(entry.entry_valid, 0U);
  EXPECT_EQ(Release(made.id, made.fh).error, 0);
  expect(LinkEntry(z_, d_, "z2").second, false, true);
  expect(LinkEntry(z_, sub_, "z3").second, false, false);
  // What dcfs makes outside needs no mark but its own.
  auto [mkdir, dir] = Mkdir(d_, "made too");
  ASSERT_EQ(mkdir.error, 0);
  EXPECT_EQ(Needs(dir), static_cast<int64_t>(DirtyNeeds::kCreated));
  EXPECT_TRUE(Known(dir));
  EXPECT_TRUE(Known(made.id));
}

// The kernel keeps an ACL whatever the timeout, unless its attributes are
// dropped while dcfs answers.
TEST_F(NamesBelowTest, AnAclOfWhatMayBeBelowIsNotKeptByTheKernel) {
  ASSERT_NO_FATAL_FAILURE(StartAgain({"mp"}));
  FakeKernelCache kernel;
  ctx_.kernel_cache = &kernel;
  absl::Cleanup restore = [this] { ctx_.kernel_cache = &NoKernelCache(); };
  for (std::string_view name :
       {"system.posix_acl_access", "system.posix_acl_default"}) {
    kernel.dropped.clear();
    Getxattr(z_, name);
    EXPECT_THAT(kernel.dropped, IsEmpty());
    Getxattr(old_, name);
    EXPECT_THAT(kernel.dropped, ElementsAre(old_));
  }
  kernel.dropped.clear();
  Getxattr(old_, "user.a");
  EXPECT_THAT(kernel.dropped, IsEmpty());
}

// A listing below is the backing's, each time, in parts and with its names
// changing between them; a name that is gone when its entry is asked for is
// listed as readdir(2) has it.
TEST_F(NamesBelowTest, AListingBelowIsTheBackings) {
  constexpr int kNames = 100;
  constexpr size_t kPadding = 200;
  constexpr uint32_t kPartBytes = 8 * 1024;  // Less than all of them.
  ASSERT_NO_FATAL_FAILURE(StartAgain({"mp"}));
  std::vector<std::string> names = {".", "..", "old"};
  for (int i = 0; i < kNames; ++i) {
    names.push_back(absl::StrCat("n", i, "_", std::string(kPadding, 'n')));
    WriteFile(Path(absl::StrCat("mp/sub/", names.back())));
  }
  for (bool plus : {false, true}) {
    SCOPED_TRACE(plus);
    std::vector<std::string> listed;
    int parts = 0;
    for (off_t at = 0;; ++parts) {
      ASSERT_OK_AND_ASSIGN(ListingPart part,
                           ListPart(sub_, plus, at, kPartBytes));
      if (part.names.empty()) break;
      listed.insert(listed.end(), part.names.begin(), part.names.end());
      at = part.next;
    }
    EXPECT_THAT(listed, testing::UnorderedElementsAreArray(names));
    EXPECT_GT(parts, 1);
    WriteFile(Path("mp/sub/later"));
    EXPECT_NE(Find(sub_, "later"), 0);
    EXPECT_EQ(Cached(sub_, "later").first, LookupResult::Kind::kUnknown);
    ASSERT_NO_FATAL_FAILURE(Remove("mp/sub/later"));
    EXPECT_EQ(Find(sub_, "later"), 0);
  }
  // (The first name asked for, whichever it is: "old" is gone by then, or was
  // found.)
  AtBackingCall gone("ProbeChild", [&](int n) {
    if (n == 1) Remove("mp/sub/old");
  });
  observers_->Add(&gone);
  EXPECT_THAT(List(sub_, true), IsOkAndHolds(Contains("old")));
  observers_->Remove(&gone);
  EXPECT_THAT(List(sub_, true), IsOkAndHolds(Not(Contains("old"))));
  EXPECT_THAT(IsDirComplete(ctx_, sub_), IsOkAndHolds(false));
}

// But for dcfs's own names, whose replies are not taken for the listing's end.
TEST_F(NamesBelowTest, AListingBelowHasNoHiddenNames) {
  // Room for one of the hidden names and for no other name with it.
  constexpr uint32_t kReplyOfOneName = 100;
  WriteFile(Path("mp/sub/shown"));
  HideRemovedFiles();
  ASSERT_EQ(Open(old_, O_RDONLY).first.error, 0);
  ASSERT_EQ(Unlink(sub_, "old").error, 0);
  // A later run, on another boot, leaves the name until a change there, which
  // no program can make below a name of mountpoints=.
  HideRemovedFiles("another boot");
  ASSERT_NO_FATAL_FAILURE(StartAgain({"mp"}, Stop::kCrash, "another boot"));
  ASSERT_THAT(HiddenIn(Path("mp/sub")), IsOkAndHolds(SizeIs(1)));
  std::vector<std::string> listed;
  for (off_t at = 0;;) {
    ASSERT_OK_AND_ASSIGN(ListingPart part,
                         ListPart(sub_, /*plus=*/false, at, kReplyOfOneName));
    if (part.names.empty()) break;
    absl::c_move(part.names, std::back_inserter(listed));
    at = part.next;
  }
  EXPECT_THAT(listed, UnorderedElementsAre(".", "..", "shown"));
}

// A name's directory is known from the start on by what it is, though the cache
// has lost the name that led to it: a handle of it may come before a look-up.
TEST_F(NamesBelowTest, ANameIsNotedByItsBackingDirectory) {
  ASSERT_THAT(ForgetName(ctx_, kRootInode, "mp"), IsOk());
  ASSERT_NO_FATAL_FAILURE(StartAgain({"mp"}));
  EXPECT_THAT(List(mp_, true), IsOkAndHolds(UnorderedElementsAre(".", "..")));
  EXPECT_EQ(Mkdir(mp_, "x").first.error, -EROFS);
  ASSERT_NO_FATAL_FAILURE(ChangeMode("mp/sub/old", kNewMode));
  EXPECT_EQ(ModeOf(old_), kNewMode);
}

// (A LINK of a file with no name yet has a reply of its own making.)
TEST_F(NamesBelowTest, ANewNameOfAnUnnamedFileIsNotKeptByTheKernel) {
  ASSERT_NO_FATAL_FAILURE(StartAgain({"mp"}));
  Created unnamed = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(unnamed.reply.error, 0);
  auto [reply, entry] = LinkEntry(unnamed.id, d_, "named");
  EXPECT_EQ(reply.error, 0);
  EXPECT_EQ(static_cast<InodeId>(entry.nodeid), unnamed.id);
  EXPECT_EQ(entry.entry_valid, 0U);
  EXPECT_EQ(Release(unnamed.id, unnamed.fh).error, 0);
}

// An open of a set name's directory does not let the kernel keep its listing
// (FOPEN_CACHE_DIR), be it a program's or the kernel's own walk. Of any other
// directory //tools/parser_proof:request_opendir proves it. No proof of this:
// tried there, but the set names are a B-tree and the walks a hash table, which
// the prover does not run.
TEST_F(NamesBelowTest, TheKernelKeepsNoListingOfASetName) {
  ASSERT_NO_FATAL_FAILURE(StartAgain({"mp"}));
  for (uint32_t flags : {kProgramOpen, 0U}) {
    SCOPED_TRACE(flags);
    ASSERT_OK_AND_ASSIGN(struct fuse_open_out out, OpenReplyAs(mp_, flags));
    EXPECT_EQ(out.open_flags, 0U);
  }
}

// To open a directory by its handle, the kernel reads its parent for its name
// and looks that up (HandleWalks): below a set name too, whose listing shows
// nobody else a name.
TEST_F(NamesBelowTest, TheKernelsOwnWalkFindsAChildItHolds) {
  ASSERT_NO_FATAL_FAILURE(StartAgain({"mp"}));
  // Not found, and the backing is not asked.
  auto expect_none = [&](std::string_view name) {
    EXPECT_THAT(
        CallsOf([&] { EXPECT_EQ(Lookup(mp_, name).first.error, -ENOENT); }),
        IsEmpty())
        << name;
  };
  EXPECT_EQ(Find(sub_, "."), sub_);
  expect_none("sub");
  ASSERT_OK_AND_ASSIGN(uint64_t walk, OpenAs(mp_, 0));
  ASSERT_OK_AND_ASSIGN(uint64_t program, OpenAs(mp_, kProgramOpen));
  for (bool plus : {false, true}) {
    // An empty directory's listing needs no disk.
    EXPECT_THAT(CallsOf([&] {
                  ASSERT_OK_AND_ASSIGN(
                      ListingPart part,
                      ListPart(mp_, plus, 0, kRoomyListingBuffer, program));
                  EXPECT_THAT(part.names, UnorderedElementsAre(".", ".."));
                }),
                IsEmpty());
    expect_none("sub");
  }
  for (bool plus : {false, true}) {
    ASSERT_OK_AND_ASSIGN(ListingPart part,
                         ListPart(mp_, plus, 0, kRoomyListingBuffer, walk));
    EXPECT_THAT(part.names, UnorderedElementsAre(".", "..", "sub"));
    ASSERT_OK_AND_ASSIGN(
        part, ListPart(mp_, plus, part.next, kRoomyListingBuffer, walk));
    EXPECT_THAT(part.names, IsEmpty());
  }
  EXPECT_EQ(CloseDirectory(mp_, walk).error, 0);
  EXPECT_EQ(CloseDirectory(mp_, program).error, 0);
  // (The kernel asks for the ACL of the directory before the name.)
  Getxattr(mp_, "system.posix_acl_access");
  for (bool again : {false, true}) {
    SCOPED_TRACE(again);
    auto [reply, entry] = Lookup(mp_, "sub");
    EXPECT_EQ(reply.error, 0);
    EXPECT_EQ(static_cast<InodeId>(entry.nodeid), sub_);
    EXPECT_EQ(entry.entry_valid, 0U);
    EXPECT_EQ(entry.attr_valid, 0U);
  }
  expect_none("x");
  Forget(sub_, 2);
  EXPECT_EQ(Find(mp_, "sub"), sub_);
  Forget(sub_, 2);
  expect_none("sub");
  // The last FORGET may come in a batch.
  EXPECT_EQ(Find(sub_, "."), sub_);
  ASSERT_OK_AND_ASSIGN(walk, OpenAs(mp_, 0));
  ASSERT_THAT(ListPart(mp_, true, 0, kRoomyListingBuffer, walk), IsOk());
  EXPECT_EQ(CloseDirectory(mp_, walk).error, 0);
  EXPECT_EQ(Find(mp_, "sub"), sub_);
  BatchForget({{sub_, 2}});
  expect_none("sub");
}

// The mount over the name renames and removes with no request to dcfs: a noted
// name leads to the child that was opened, or to nothing.
TEST_F(NamesBelowTest, ANotedNameThatLeadsElsewhereIsNotFound) {
  ASSERT_NO_FATAL_FAILURE(StartAgain({"mp"}));
  EXPECT_EQ(Find(only_, "."), only_);
  auto walk_there = [&] {
    ASSERT_OK_AND_ASSIGN(uint64_t walk, OpenAs(mp_, 0));
    ASSERT_THAT(ListPart(mp_, true, 0, kRoomyListingBuffer, walk), IsOk());
    EXPECT_EQ(CloseDirectory(mp_, walk).error, 0);
  };
  walk_there();
  EXPECT_EQ(Find(mp_, "only"), only_);
  ASSERT_NO_FATAL_FAILURE(Move("mp/only", "mp/moved"));
  EXPECT_EQ(Lookup(mp_, "only").first.error, -ENOENT);
  EXPECT_EQ(Lookup(mp_, "moved").first.error, -ENOENT);
  WriteFile(Path("mp/only"));
  EXPECT_EQ(Lookup(mp_, "only").first.error, -ENOENT);
  walk_there();
  EXPECT_EQ(Find(mp_, "moved"), only_);
  EXPECT_EQ(Lookup(mp_, "only").first.error, -ENOENT);
}

// The child's own row may have gone and be made again meanwhile.
TEST_F(NamesBelowTest, ANotedNameLeadsToItsChildWhoseRowWasMadeAgain) {
  ASSERT_NO_FATAL_FAILURE(StartAgain({"mp"}));
  EXPECT_EQ(Find(only_, "."), only_);
  ASSERT_OK_AND_ASSIGN(uint64_t walk, OpenAs(mp_, 0));
  ASSERT_THAT(ListPart(mp_, true, 0, kRoomyListingBuffer, walk), IsOk());
  EXPECT_EQ(CloseDirectory(mp_, walk).error, 0);
  ASSERT_THAT(InvalidateInode(ctx_, only_), IsOk());
  EXPECT_EQ(Find(mp_, "only"), only_);
}

// ... also if the other object has the child's inode number.
TEST_F(NamesBelowTest, ANotedNameOfAReusedInodeNumberIsNotFound) {
  ASSERT_NO_FATAL_FAILURE(StartAgain({"mp"}));
  EXPECT_EQ(Find(only_, "."), only_);
  ASSERT_OK_AND_ASSIGN(uint64_t walk, OpenAs(mp_, 0));
  ASSERT_THAT(ListPart(mp_, true, 0, kRoomyListingBuffer, walk), IsOk());
  EXPECT_EQ(CloseDirectory(mp_, walk).error, 0);
  uint64_t number = InoOf(Path("mp/only"));
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("mp/only"), 0), IsOk());
  WriteFile(Path("mp/only"));
  ASSERT_EQ(InoOf(Path("mp/only")), number) << "ext4 gives it again";
  EXPECT_EQ(Lookup(mp_, "only").first.error, -ENOENT);
}

// Whom a set name's directory lets in is for the kernel to check, by what the
// backing has each time it asks: the mount over it changes that with no
// request.
TEST_F(NamesBelowTest, ANamesOwnerModeAndXattrsAreTheBackings) {
  constexpr uid_t kUser = 1234;
  constexpr gid_t kGroup = 2345;
  constexpr mode_t kModes[] = {0750, 0711};
  uint8_t v[] = {'v'};
  ASSERT_THAT(BackingSetxattr(Path("mp"), "user.a", v, 0), IsOk());
  ASSERT_NO_FATAL_FAILURE(StartAgain({"mp"}));
  FakeKernelCache kernel;
  ctx_.kernel_cache = &kernel;
  absl::Cleanup restore = [this] { ctx_.kernel_cache = &NoKernelCache(); };
  uid_t uid = kUser;
  for (mode_t mode : kModes) {
    ASSERT_THAT(BackingFchownat(DirFd::Cwd(), Path("mp"), uid, kGroup, 0),
                IsOk());
    ASSERT_NO_FATAL_FAILURE(ChangeMode("mp", mode));
    auto [got, attr] = Getattr(mp_);
    auto [found, entry] = Lookup(kRootInode, "mp");
    auto [self, dot] = Lookup(mp_, ".");
    EXPECT_EQ(got.error, 0);
    EXPECT_EQ(found.error, 0);
    EXPECT_EQ(self.error, 0);
    EXPECT_EQ(entry.attr_valid, 0U);
    EXPECT_EQ(dot.attr_valid, 0U);
    for (const struct fuse_attr &a : {attr, entry.attr, dot.attr}) {
      EXPECT_EQ(a.mode, S_IFDIR | mode);
      EXPECT_EQ(a.uid, uid);
      EXPECT_EQ(a.gid, kGroup);
      EXPECT_EQ(a.nlink, 2U);
      EXPECT_EQ(a.size, 0U);
      EXPECT_EQ(a.mtime, 0U);
    }
    ++uid;
  }
  EXPECT_EQ(Getxattr(mp_, "user.a", 1).payload, "v");
  constexpr uint32_t kRoom = 1024;
  EXPECT_THAT(Listxattr(mp_, kRoom).payload, HasSubstr("user.a"));
  EXPECT_EQ(Chmod(mp_, kModes[0]).error, -EROFS);
  // The kernel keeps no ACL of it.
  kernel.dropped.clear();
  Getxattr(mp_, "system.posix_acl_access");
  EXPECT_THAT(kernel.dropped, ElementsAre(mp_));
  // The disk's error is what the program gets, with nothing made up for it.
  StatxFailure() = EIO;
  EXPECT_EQ(Getattr(mp_).first.error, -EIO);
  // A LOOKUP's error would unmount what is on the name (EntryOfKnownDirectory):
  // it has what was read last, which the kernel asks for again.
  StatxFailure() = EIO;
  auto [reply, entry] = Lookup(kRootInode, "mp");
  EXPECT_EQ(reply.error, 0);
  EXPECT_EQ(entry.attr_valid, 0U);
  EXPECT_EQ(entry.attr.nlink, 2U);
  EXPECT_EQ(entry.attr.mtime, 0U);
}

// A LOOKUP of a set name that is a subvolume asks the backing nothing: to find
// the subvolume can wake the disk though something is mounted on the name, and
// an error would unmount that. A stat reads it.
TEST_F(NamesBelowTest, ALookupOfASubvolumesSetNameReadsNothing) {
  constexpr mode_t kMode = 0710;
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("snaps"), 0755), IsOk());
  FakeSubvolume("snaps");
  ASSERT_NO_FATAL_FAILURE(StartAgain({"snaps"}));
  InodeId snaps = Find(kRootInode, "snaps");
  ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("snaps"), kMode, 0), IsOk());
  StatxFailure() = EIO;
  EXPECT_THAT(CallsOf([&] {
                auto [reply, entry] = Lookup(kRootInode, "snaps");
                EXPECT_EQ(reply.error, 0);
                EXPECT_EQ(static_cast<InodeId>(entry.nodeid), snaps);
                EXPECT_EQ(entry.attr_valid, 0U);
                EXPECT_EQ(entry.attr.mode & S_IFMT, S_IFDIR);
                EXPECT_EQ(entry.attr.nlink, 2U);
                EXPECT_EQ(entry.attr.mtime, 0U);
              }),
              IsEmpty());
  EXPECT_EQ(Getattr(snaps).first.error, -EIO);
  EXPECT_EQ(ModeOf(snaps), kMode);
}

// The root's listing gives a set name with no attributes: to read them is to
// wake the disk for a directory that the mount over it hides.
TEST_F(NamesBelowTest, AListingOfTheRootReadsNoSetName) {
  ASSERT_NO_FATAL_FAILURE(StartAgain({"mp"}));
  EXPECT_EQ(Find(kRootInode, "mp"), mp_);
  // Of "y", which has a link below, they are read each time.
  std::vector<std::string> of_y =
      CallsOf([&] { EXPECT_EQ(Getattr(x_).first.error, 0); });
  EXPECT_THAT(CallsOf([&] {
                EXPECT_THAT(List(kRootInode, true),
                            IsOkAndHolds(Contains("mp")));
              }),
              ElementsAreArray(of_y));
}

// The row of a name's directory went: the start makes it again, and all that is
// below stays below.
TEST_F(NamesBelowTest, ANameWithoutARowGetsOneAtTheStart) {
  ASSERT_THAT(DeleteInode(ctx_, mp_), IsOk());
  ASSERT_NO_FATAL_FAILURE(StartAgain({"mp"}));
  for (mode_t mode : {kNewMode, kOldMode}) {
    ASSERT_NO_FATAL_FAILURE(ChangeMode("mp/sub/old", mode));
    EXPECT_EQ(Find(sub_, "old"), old_);
    EXPECT_EQ(ModeOf(old_), mode);
  }
  EXPECT_FALSE(Known(old_));
}

// A listing's reply holds some of the names, and an empty one ends it: the
// kernel reads on until the child's comes, wherever it is.
TEST_F(NamesBelowTest, AWalkReadsPastTheNamesOfOthers) {
  constexpr int kNames = 200;
  constexpr uint32_t kPartBytes = 1024;
  for (int i = 0; i < kNames; ++i) {
    WriteFile(Path(absl::StrCat("mp/n", i)));
  }
  ASSERT_NO_FATAL_FAILURE(StartAgain({"mp"}));
  EXPECT_EQ(Find(sub_, "."), sub_);
  EXPECT_EQ(Find(only_, "."), only_);
  for (bool plus : {false, true}) {
    ASSERT_OK_AND_ASSIGN(uint64_t walk, OpenAs(mp_, 0));
    std::vector<std::string> listed;
    std::vector<std::string> calls = CallsOf([&] {
      for (off_t at = 0;;) {
        ASSERT_OK_AND_ASSIGN(ListingPart part,
                             ListPart(mp_, plus, at, kPartBytes, walk));
        if (part.names.empty()) break;
        listed.insert(listed.end(), part.names.begin(), part.names.end());
        at = part.next;
      }
    });
    EXPECT_THAT(listed, UnorderedElementsAre(".", "..", "sub", "only"));
    // Of all the names, only theirs were looked up.
    EXPECT_THAT(calls, Contains("ProbeChild").Times(2));
    EXPECT_EQ(CloseDirectory(mp_, walk).error, 0);
  }
}

// Whether `dir` is held to be below a name each time a look asks the backing
// for its parent.
class HeldBelowWhileAsked final : public ProtocolEvents {
 public:
  explicit HeldBelowWhileAsked(InodeId dir) : dir_(dir) {}
  void ParentLookupStarted(Context &ctx, Ino dir) override {
    if (static_cast<InodeId>(dir) == dir_) {
      held.push_back(ctx.mountpoints.Below(dir_));
    }
  }
  std::vector<bool> held;

 private:
  InodeId dir_;
};

// Of a directory whose way to the root is not known nothing is recorded, and
// its requests are served all the same.
TEST_F(NamesBelowTest, ADirectoryWhoseSideCannotBeToldIsServedUnrecorded) {
  ASSERT_NO_FATAL_FAILURE(StartAgain({"mp"}));
  ASSERT_THAT(ForgetSides(ctx_, {{e_}}), IsOk());
  std::string name = "e";
  ASSERT_THAT(MarkUnknown(ctx_, d_, {&name, 1}), IsOk());
  // The first open is the look for its parent.
  OpenByHandleFailures() = {EIO};
  EXPECT_NE(Find(e_, "g"), 0);
  EXPECT_FALSE(Known(e_));
  EXPECT_EQ(Cached(e_, "g").first, LookupResult::Kind::kUnknown);
  // Another's request leaves it as it is: a request of one directory says
  // nothing of another's side.
  EXPECT_EQ(Getattr(x_).first.error, 0);
  EXPECT_TRUE(ctx_.mountpoints.Below(e_));
  // The next request of it asks again, and until that has found the side it
  // is held to be below.
  HeldBelowWhileAsked asked(e_);
  ProtocolEvents *before_asked = ctx_.events;
  ctx_.events = &asked;
  absl::Cleanup restore = [&] { ctx_.events = before_asked; };
  // It finds it.
  uint64_t before = ctx_.answers.seq;
  EXPECT_NE(Find(e_, "g"), 0);
  EXPECT_THAT(asked.held, Each(true));
  EXPECT_THAT(asked.held, Not(IsEmpty()));
  EXPECT_FALSE(ctx_.mountpoints.Below(e_));
  EXPECT_TRUE(Known(e_));
  EXPECT_FALSE(ctx_.answers.UnchangedSince(e_, before));
  EXPECT_TRUE(ctx_.answers.UnchangedSince(d_, before));
  EXPECT_NE(Needs(e_), kNoMark);
  EXPECT_EQ(Cached(e_, "g").first, LookupResult::Kind::kFound);
}

// A GETATTR is not answered by the cache alone at a mountpoint, nor while the
// side of its directory is not known, nor if the cache cannot say. (No reply
// shows it today: of none of these are the attributes recorded as current.)
// No proof: the answer is SQLite's and that of the look at the source, and for
// both //tools/parser_proof has stand-ins, as it has for OwesNothingFor itself.
TEST_F(NamesBelowTest, WhereTheSideIsNotKnownARequestIsOwedALook) {
  ASSERT_NO_FATAL_FAILURE(StartAgain({"mp"}));
  auto owes_nothing = [&](InodeId id) {
    return fs_->OwesNothingFor({.op = Op::kGetattr, .ino = id});
  };
  ASSERT_EQ(Getattr(e_).first.error, 0);
  EXPECT_TRUE(owes_nothing(e_));
  EXPECT_FALSE(owes_nothing(mp_));
  {
    FailsAStatement failure(db_, 1, {kSqlModeIfNotKnownOutside});
    EXPECT_FALSE(owes_nothing(e_));
    EXPECT_TRUE(failure.failed());
  }
  ASSERT_THAT(ForgetSides(ctx_, {{e_}}), IsOk());
  EXPECT_FALSE(owes_nothing(e_));
  std::string name = "e";
  ASSERT_THAT(MarkUnknown(ctx_, d_, {&name, 1}), IsOk());
  OpenByHandleFailures() = {EIO};
  EXPECT_EQ(Getattr(e_).first.error, 0);
  ASSERT_TRUE(ctx_.mountpoints.unsettled.contains(e_));
  EXPECT_FALSE(owes_nothing(e_));
  EXPECT_EQ(Getattr(e_).first.error, 0);
  EXPECT_TRUE(owes_nothing(e_));
}

// So is one of which the cache itself cannot be asked where it is: a start that
// reads again what it forgot records nothing of it.
TEST_F(NamesBelowTest, ADirectoryThatTheCacheCannotPlaceIsNotRecorded) {
  ASSERT_THAT(MarkDirty(ctx_, {{sub_}}), IsOk());
  start_fails_in_ = {kSqlModeIfNotKnownOutside};
  start_fails_at_ = 1;
  ASSERT_NO_FATAL_FAILURE(StartAgain({"mp"}, Stop::kCrash));
  ASSERT_TRUE(start_failed_);
  EXPECT_FALSE(Known(sub_));
  EXPECT_THAT(ChildrenComplete(ctx_, sub_), IsOkAndHolds(false));
  EXPECT_EQ(Cached(sub_, "old").first, LookupResult::Kind::kUnknown);
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, sub_));
  EXPECT_FALSE(attr.valid);
  EXPECT_THAT(ListXattrs(ctx_, sub_), IsOkAndHolds(std::nullopt));
}

// A damaged cache whose names lead round in a ring is an error, not a request
// without an end.
TEST_F(NamesBelowTest, AWayThatLeadsBackIsAnError) {
  ASSERT_NO_FATAL_FAILURE(StartAgain({"mp"}));
  ASSERT_THAT(ForgetSides(ctx_, {{d_, e_}}), IsOk());
  std::string name = "d";
  ASSERT_THAT(MarkUnknown(ctx_, kRootInode, {&name, 1}), IsOk());
  ASSERT_THAT(LinkDentry(ctx_, d_, "e", e_), IsOk());
  ASSERT_THAT(LinkDentry(ctx_, e_, "d", d_), IsOk());
  absl::Status looked = LookAtSide(ctx_, request_, e_);
  EXPECT_EQ(StatusToErrno(looked), EIO);
  EXPECT_THAT(looked, StatusIs(testing::_, HasSubstr("below itself")));
}

// Rule C's mark of a directory, which nothing proves before the next boot where
// a filesystem tells of a failed write once: no timer comes back for it, and an
// fsync reads the directory again.
TEST_F(NamesBelowTest, AMarkThatNothingProvesDrivesNoSyncPoint) {
  scheme_ = SyncScheme::kEachObject;
  ASSERT_NO_FATAL_FAILURE(StartAgain({"mp"}));
  ASSERT_NO_FATAL_FAILURE(StartAgain({}));
  EXPECT_THAT(List(sub_, true), IsOk());
  EXPECT_EQ(Needs(sub_), static_cast<int64_t>(DirtyNeeds::kFailed));
  EXPECT_FALSE(ctx_.dirty.any);
  EXPECT_EQ(Fsyncdir(sub_).error, 0);
  EXPECT_EQ(Needs(sub_), static_cast<int64_t>(DirtyNeeds::kFailed));
}

// Whatever read of the cache fails, a request below a name replies an error or
// what the backing has.
TEST_F(NamesBelowTest, ARequestBelowWhoseCacheFailsIsAnErrorOrTheTruth) {
  ASSERT_NO_FATAL_FAILURE(StartAgain({"mp"}));
  FailEachStatement([&] {
    auto [reply, attr] = Getattr(only_);
    if (reply.error == 0) EXPECT_EQ(attr.mode & ALLPERMS, kOldMode);
  });
  FailEachStatement([&] {
    auto [reply, entry] = Lookup(sub_, "old");
    if (reply.error == 0) {
      EXPECT_EQ(static_cast<InodeId>(entry.nodeid), old_);
    }
  });
  for (bool plus : {false, true}) {
    SCOPED_TRACE(plus);
    FailEachStatement([&] {
      absl::StatusOr<std::vector<std::string>> names = List(sub_, plus);
      if (names.ok()) {
        EXPECT_THAT(*names, UnorderedElementsAre(".", "..", "old"));
      }
    });
    FailEachStatement([&] {
      absl::StatusOr<std::vector<std::string>> names = List(mp_, plus);
      if (names.ok()) EXPECT_THAT(*names, UnorderedElementsAre(".", ".."));
    });
    FailEachStatement([&] {
      absl::StatusOr<std::vector<std::string>> names = List(kRootInode, plus);
      if (names.ok()) EXPECT_THAT(*names, Contains("mp"));
    });
  }
}

// The kernel's own walk to a child that it holds, the same: the child's name,
// or none.
TEST_F(NamesBelowTest, AWalkWhoseCacheFailsFindsTheChildOrNone) {
  ASSERT_NO_FATAL_FAILURE(StartAgain({"mp"}));
  EXPECT_EQ(Find(sub_, "."), sub_);
  ASSERT_OK_AND_ASSIGN(uint64_t walk, OpenAs(mp_, 0));
  for (bool plus : {false, true}) {
    FailEachStatement([&] {
      absl::StatusOr<ListingPart> part =
          ListPart(mp_, plus, 0, kRoomyListingBuffer, walk);
      if (part.ok()) {
        EXPECT_THAT(part->names,
                    testing::AnyOf(UnorderedElementsAre(".", ".."),
                                   UnorderedElementsAre(".", "..", "sub")));
      }
    });
  }
  EXPECT_EQ(CloseDirectory(mp_, walk).error, 0);
  FailEachStatement([&] {
    auto [reply, entry] = Lookup(mp_, "sub");
    if (reply.error == 0) {
      EXPECT_EQ(static_cast<InodeId>(entry.nodeid), sub_);
    }
  });
}

// A change below a name whose record fails: what is read afterwards is the
// backing's.
TEST_F(NamesBelowTest, AChangeBelowWhoseCacheFailsIsReadFromTheBacking) {
  ASSERT_NO_FATAL_FAILURE(StartAgain({"mp"}));
  constexpr uint32_t kRoom = 1024;
  constexpr std::string_view kXattr = "user.a";
  // The value on the backing, "" for none.
  auto on_backing = [&] {
    std::string had(kRoom, '\0');
    absl::StatusOr<size_t> got =
        BackingGetxattr(Path("mp/only"), kXattr, had.data(), had.size());
    had.resize(got.ok() ? *got : 0);
    return had;
  };
  auto expect_the_backings = [&] {
    std::string had = on_backing();
    Reply reply = Getxattr(only_, kXattr, kRoom);
    EXPECT_EQ(reply.error, had.empty() ? -ENODATA : 0);
    if (reply.error == 0) EXPECT_EQ(reply.payload, had);
  };
  // (Another value each time: one longer.)
  FailEachStatement(
      [&] { Setxattr(only_, kXattr, absl::StrCat(on_backing(), "v")); }, [] {},
      expect_the_backings);
  FailEachStatement([&] {
    Reply reply = Listxattr(only_, kRoom);
    if (reply.error == 0) EXPECT_THAT(reply.payload, HasSubstr(kXattr));
  });
  FailEachStatement([&] { Removexattr(only_, kXattr); },
                    [&] { EXPECT_EQ(Setxattr(only_, kXattr, "v").error, 0); },
                    expect_the_backings);
  FailEachStatement(
      [&] { Link(z_, sub_, "z too"); }, [] {},
      [&] {
        bool there = BackingFstatat(DirFd::Cwd(), Path("mp/sub/z too")).ok();
        EXPECT_EQ(Find(sub_, "z too"), there ? z_ : 0);
        if (there) Remove("mp/sub/z too");
      });
}

// Below a name nothing is recorded as absent, but the look after a make that
// failed finds it so: the kernel is not told to ask again.
TEST_F(NamesBelowTest, AFailedMakeBelowOfANameThatIsNotThereIsNotAskedAgain) {
  ASSERT_NO_FATAL_FAILURE(StartAgain({"mp"}));
  ASSERT_THAT(SetImmutable(Path("z"), true), IsOk());
  absl::Cleanup mutable_again = [&] {
    EXPECT_THAT(SetImmutable(Path("z"), false), IsOk());
  };
  EXPECT_EQ(Link(z_, sub_, "z too").error, -EPERM);
  EXPECT_EQ(Find(sub_, "z too"), 0);
}

TEST_F(NamesBelowTest, ASubvolumesNameWhoseCacheFailsIsAnErrorOrItsDirectory) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("snaps"), 0755), IsOk());
  FakeSubvolume("snaps");
  ASSERT_NO_FATAL_FAILURE(StartAgain({"snaps"}));
  FailEachStatement([&] {
    auto [reply, entry] = Lookup(kRootInode, "snaps");
    if (reply.error == 0) EXPECT_EQ(entry.attr.mode & S_IFMT, S_IFDIR);
  });
}

// The kernel finds the name of a directory opened by handle by the inode number
// in its parent's listing, so a subvolume's there is the one its look-up shows.
TEST_F(NamesBelowTest, AListingBelowGivesASubvolumeTheNumberOfItsLookup) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("mp/sub/snaps"), 0755), IsOk());
  FakeSubvolume("mp/sub/snaps");
  ASSERT_NO_FATAL_FAILURE(StartAgain({"mp"}));
  ctx_.filesystem.empty_subvolume_dir_ino = BTRFS_EMPTY_SUBVOL_DIR_OBJECTID;
  ASSERT_OK_AND_ASSIGN(ListingPart part, ListPart(sub_, false, 0));
  auto [reply, entry] = Lookup(sub_, "snaps");
  ASSERT_EQ(reply.error, 0);
  ASSERT_NE(entry.attr.ino, InoOf(Path("mp/sub/snaps")));
  auto at = absl::c_find(part.names, "snaps");
  ASSERT_NE(at, part.names.end());
  EXPECT_EQ(part.inos[static_cast<size_t>(at - part.names.begin())],
            entry.attr.ino);
}

// The first record of what may have been below a name: whatever fails, it is
// not taken as known without its mark.
TEST_F(NamesBelowTest, AFirstRecordThatFailsIsMadeAgainWithItsMark) {
  for (const Names &names : {Names{}, Names{"mp2"}}) {
    SCOPED_TRACE(absl::StrJoin(names, ","));
    ASSERT_NO_FATAL_FAILURE(StartAgain({"mp"}));
    ASSERT_NO_FATAL_FAILURE(StartAgain(names));
    auto forget = [&] {
      ASSERT_OK_AND_ASSIGN(InodeId g, Id("g", e_));
      ASSERT_THAT(DeleteInode(ctx_, g), IsOk());
      ASSERT_THAT(ForgetSides(ctx_, {{d_, e_, f_}}), IsOk());
      std::string name = "d";
      ASSERT_THAT(MarkUnknown(ctx_, kRootInode, {&name, 1}), IsOk());
      ASSERT_THAT(db_.Exec("DELETE FROM dirty"), IsOk());
      ctx_.mountpoints.outside.clear();
    };
    auto expect_marked = [&] {
      InodeId g = Find(e_, "g");
      EXPECT_NE(g, 0);
      EXPECT_EQ(ModeOf(f_), kOldMode);
      EXPECT_EQ(Find(d_, "f"), f_);
      for (InodeId id : {d_, e_, f_, g}) {
        EXPECT_TRUE(!Known(id) || Needs(id) != kNoMark) << id;
      }
      EXPECT_TRUE(Known(e_));
    };
    for (bool plus : {false, true}) {
      FailEachStatement(
          [&] {
            absl::StatusOr<std::vector<std::string>> listed = List(e_, plus);
            if (listed.ok()) {
              EXPECT_THAT(*listed, UnorderedElementsAre(".", "..", "g"));
            }
          },
          forget, expect_marked);
    }
    FailEachStatement(
        [&] {
          auto [reply, entry] = Lookup(d_, "f");
          if (reply.error == 0) {
            EXPECT_EQ(static_cast<InodeId>(entry.nodeid), f_);
          }
        },
        forget, expect_marked);
  }
}

// A start whose cache fails has forgotten what may be below, or it fails and
// the next one does.
TEST_F(NamesBelowTest, AStartWhoseCacheFailsLeavesNothingOldBelow) {
  struct Case {
    std::string what;
    Names names;
    absl::AnyInvocable<void()> before;
  };
  // (`sub_` has no name left, and `e_` one that is not in the root.)
  std::string ids = absl::StrJoin({mp_, sub_, e_, kNoSuchRow}, ",");
  Case cases[] = {
      {.what = "v0.3.0's names",
       .names = {},
       .before = [&] { ASSERT_THAT(SetClosedMountpoints(db_, ids), IsOk()); }},
      {.what = "v0.3.0 without one",
       .names = {},
       .before = [&] { ASSERT_THAT(SetClosedMountpoints(db_, ""), IsOk()); }},
      {.what = "the same name again", .names = {"mp"}, .before = [] {}},
      {.what = "a name without a row",
       .names = {"mp"},
       .before =
           [&] {
             absl::StatusOr<InodeId> mp = Id("mp");
             if (mp.ok() && *mp != 0) {
               ASSERT_THAT(DeleteInode(ctx_, *mp), IsOk());
             }
           }},
  };
  // What only the start of a run with names asks; backing_fault_test fails each
  // of a start's others.
  start_fails_in_ = {
      kSqlLookup,        kSqlPresentDentryByInode, kSqlHasRowBelowRoot,
      kSqlHasDoubtedRow, kSqlDropDirtyOfAnother,   kSqlReinstateInode};
  ASSERT_NO_FATAL_FAILURE(StartAgain({"mp"}));
  mode_t mode = kOldMode;
  mode_t other = kNewMode;
  for (Case &c : cases) {
    SCOPED_TRACE(c.what);
    int64_t at = 0;
    do {
      SCOPED_TRACE(++at);
      ASSERT_NO_FATAL_FAILURE(c.before());
      std::swap(mode, other);
      ASSERT_NO_FATAL_FAILURE(ChangeMode("mp/only", mode));
      start_fails_at_ = at;
      absl::Status started = TryStartAgain(c.names, Stop::kCrash, "boot");
      bool reached = start_failed_;
      start_fails_at_ = 0;
      if (!started.ok()) {
        ASSERT_THAT(TryStartAgain(c.names, Stop::kCrash, "boot"), IsOk())
            << "after " << started;
      }
      ASSERT_NO_FATAL_FAILURE(Start(/*after_startup=*/true));
      EXPECT_EQ(ModeOf(only_), mode);
      EXPECT_EQ(ModeOf(z_), kOldMode);
      if (!reached || HasFailure()) break;
    } while (true);
    EXPECT_GT(at, 1);
  }
}

// The backing's own errors of a listing below come through.
TEST_F(NamesBelowTest, AListingBelowThatTheBackingRefusesIsItsError) {
  constexpr uint32_t kTooSmall = 8;  // For any name: EINVAL (getdents(2)).
  ASSERT_NO_FATAL_FAILURE(StartAgain({"mp"}));
  ASSERT_OK_AND_ASSIGN(uint64_t walk, OpenAs(mp_, 0));
  for (auto [dir, fh] : {std::pair(sub_, uint64_t{0}), std::pair(mp_, walk)}) {
    for (bool plus : {false, true}) {
      EXPECT_EQ(StatusToErrno(ListPart(dir, plus, 0, kTooSmall, fh).status()),
                EINVAL);
      OpenByHandleFailures() = {EIO};
      EXPECT_EQ(StatusToErrno(
                    ListPart(dir, plus, 0, kRoomyListingBuffer, fh).status()),
                EIO);
    }
  }
}

// Interrupted, a listing below ends before the name it would look up next, and
// goes on from there; its first name it always gives.
TEST_F(NamesBelowTest, AnInterruptedListingBelowGivesEachNameOnce) {
  for (std::string_view name : {"a", "b"}) {
    WriteFile(Path(absl::StrCat("mp/sub/", name)));
  }
  ASSERT_NO_FATAL_FAILURE(StartAgain({"mp"}));
  FakeInterrupts interrupts;
  ctx_.interrupts = &interrupts;
  absl::Cleanup restore = [this] { ctx_.interrupts = &NoInterrupts(); };
  size_t shortest = kRoomyListingBuffer;
  for (interrupts.at = 1;; ++interrupts.at) {
    interrupts.checkpoints = 0;
    ASSERT_OK_AND_ASSIGN(ListingPart part, ListPart(sub_, true, 0));
    bool interrupted = interrupts.checkpoints >= interrupts.at;
    ASSERT_THAT(part.names, Not(IsEmpty()));
    shortest = std::min(shortest, part.names.size());
    int at = std::exchange(interrupts.at, 0);
    ASSERT_OK_AND_ASSIGN(ListingPart rest, ListPart(sub_, true, part.next));
    interrupts.at = at;
    absl::c_copy(rest.names, std::back_inserter(part.names));
    EXPECT_THAT(part.names, UnorderedElementsAre(".", "..", "old", "a", "b"));
    if (!interrupted) break;
  }
  EXPECT_LT(shortest, 5U);
}

// A walk's reply that is full goes on at the next name; a name that leads to
// another object by the time it is looked up is not the child's.
TEST_F(NamesBelowTest, AWalkGoesOnAndTakesNoOtherObject) {
  constexpr uint32_t kTwoNames = 400;
  ASSERT_NO_FATAL_FAILURE(StartAgain({"mp"}));
  EXPECT_EQ(Find(sub_, "."), sub_);
  EXPECT_EQ(Find(only_, "."), only_);
  ASSERT_OK_AND_ASSIGN(uint64_t walk, OpenAs(mp_, 0));
  std::vector<std::string> listed;
  int parts = 0;
  for (off_t at = 0;; ++parts) {
    ASSERT_OK_AND_ASSIGN(ListingPart part,
                         ListPart(mp_, true, at, kTwoNames, walk));
    if (part.names.empty()) break;
    absl::c_copy(part.names, std::back_inserter(listed));
    at = part.next;
  }
  EXPECT_THAT(listed, UnorderedElementsAre(".", "..", "sub", "only"));
  EXPECT_GT(parts, 1);
  WriteFile(Path("mp/other"));
  AtBackingCall swap("ProbeChild", [&](int n) {
    if (n != 1) return;
    ASSERT_NO_FATAL_FAILURE(Move("mp/other", "mp/only"));
    ASSERT_NO_FATAL_FAILURE(Move("mp/sub", "mp/away"));
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("mp/sub"), 0755), IsOk());
  });
  observers_->Add(&swap);
  ASSERT_OK_AND_ASSIGN(ListingPart part,
                       ListPart(mp_, true, 0, kRoomyListingBuffer, walk));
  observers_->Remove(&swap);
  EXPECT_THAT(part.names, UnorderedElementsAre(".", ".."));
  EXPECT_EQ(CloseDirectory(mp_, walk).error, 0);
}

// While a change of a directory is under way nothing is recorded of it, so on
// which side it is stays unknown, and is an error.
TEST_F(NamesBelowTest, ADirectoryThatIsBeingChangedHasNoSideYet) {
  ASSERT_NO_FATAL_FAILURE(StartAgain({"mp"}));
  ASSERT_THAT(ForgetSides(ctx_, {{e_}}), IsOk());
  InodeId changed[] = {e_};
  {
    ASSERT_OK_AND_ASSIGN(Mutation mutation, BeginMutation(ctx_, changed, [] {
                           return absl::OkStatus();
                         }));
    EXPECT_THAT(LookAtSide(ctx_, request_, e_),
                StatusIs(absl::StatusCode::kFailedPrecondition));
    mutation.End();
  }
  // The next request finds it.
  EXPECT_NE(Find(e_, "g"), 0);
  EXPECT_TRUE(Known(e_));
}

// A directory's number may be another's by the time that the way to the root is
// known. So then nothing is noted of any on the way, and this request records
// nothing.
// No proof: none was tried of the way to the root, each step of which may read
// SQLite and ask the source. //tools/parser_proof has a stand-in for LookAtSide
// (dispatch_stubs.cc).
TEST_F(NamesBelowTest, ANumberThatIsAnothersByThenHasNoSide) {
  for (InodeId replaced : {e_, d_}) {
    SCOPED_TRACE(replaced);
    ASSERT_NO_FATAL_FAILURE(StartAgain({"mp"}));
    ASSERT_THAT(ForgetSides(ctx_, {{d_, e_}}), IsOk());
    ctx_.mountpoints.outside.clear();
    std::string names[] = {"d", "e"};
    ASSERT_THAT(MarkUnknown(ctx_, kRootInode, {&names[0], 1}), IsOk());
    ASSERT_THAT(MarkUnknown(ctx_, d_, {&names[1], 1}), IsOk());
    AtParentLookup replace(d_, [&] {
      constexpr uint32_t kAnotherGeneration = 12345;
      ASSERT_THAT(db_.Exec(absl::StrCat(
                      "UPDATE inodes SET fuse_gen = ", kAnotherGeneration,
                      " WHERE id = ", replaced)),
                  IsOk());
      AnswerMark mark(ctx_.answers, replaced);
      ASSERT_THAT(StartClean(ctx_, mark, replaced, kAnotherGeneration), IsOk());
    });
    observers_->Add(&replace);
    absl::Status looked = LookAtSide(ctx_, request_, e_);
    observers_->Remove(&replace);
    EXPECT_EQ(StatusToErrno(looked), ESTALE) << looked;
    EXPECT_TRUE(ctx_.mountpoints.Below(e_));
    EXPECT_TRUE(ctx_.mountpoints.outside.empty());
  }
}

// "mp", a name of mountpoints=, and "out" each hold "a/b", with
// directories "dir" and "dir2" and files "f" and "g" in it. An NFS client's
// handles lead below "mp".
class RenameAcrossTest : public DirCacheFSTest {
 protected:
  struct Side {
    std::string path;
    InodeId top = 0;   // "a"
    InodeId deep = 0;  // "a/b"
  };

  void SetUp() override {
    DirCacheFSTest::SetUp();
    for (Side *side : {&below_, &outside_}) {
      for (std::string_view dir : {"", "/a", "/a/b", "/a/b/dir", "/a/b/dir2"}) {
        ASSERT_THAT(BackingMkdirat(DirFd::Cwd(),
                                   Path(absl::StrCat(side->path, dir)), 0755),
                    IsOk());
      }
      WriteFile(Path(side->path + "/a/b/f"));
      WriteFile(Path(side->path + "/a/b/g"));
    }
    ctx_.mountpoints.names.insert("mp");
    Start();
    for (Side *side : {&below_, &outside_}) {
      InodeId name = Find(kRootInode, side->path);
      // (The handle of what is in "mp", from before it was a name.)
      ASSERT_OK_AND_ASSIGN(side->top, Id("a", name));
      side->deep = Find(side->top, "b");
      ASSERT_THAT(ListAndProbe(ctx_, side->top), IsOk());
      ASSERT_THAT(List(side->deep, true), IsOk());
    }
    ASSERT_THAT(SyncWhole(ctx_), IsOk());  // The marks of the first records.
  }

  // The node of `name` as a LOOKUP answers it.
  InodeId Find(InodeId dir, std::string_view name) {
    auto [reply, entry] = Lookup(dir, name);
    EXPECT_EQ(reply.error, 0) << name;
    return static_cast<InodeId>(entry.nodeid);
  }

  // The inode number at `name` in `side`'s "a/b".
  absl::StatusOr<ino_t> InoAt(const Side &side, std::string_view name) {
    ASSIGN_OR_RETURN(
        struct stat st,
        BackingFstatat(DirFd::Cwd(),
                       Path(absl::StrCat(side.path, "/a/b/", name)),
                       AT_SYMLINK_NOFOLLOW));
    return st.st_ino;
  }

  // A rename from `from`'s "a/b" to `to`'s that must be refused with EXDEV
  // before it changed or marked anything.
  void ExpectRefused(const Side &from, std::string_view name, const Side &to,
                     std::string_view newname, unsigned int flags) {
    SCOPED_TRACE(absl::StrCat(from.path, "/", name, " to ", to.path, "/",
                              newname, ", flags ", flags));
    ASSERT_OK_AND_ASSIGN(ino_t ino, InoAt(from, name));
    BackingCalls calls;
    observers_->Add(&calls);
    EXPECT_EQ(Rename2(from.deep, name, to.deep, newname, flags).error, -EXDEV);
    observers_->Remove(&calls);
    EXPECT_THAT(calls.calls, Not(Contains("renameat2")));
    EXPECT_THAT(InoAt(from, name), IsOkAndHolds(ino));
    for (InodeId dir : {from.deep, to.deep}) {
      EXPECT_THAT(IsDirty(ctx_, dir), IsOkAndHolds(false));
      EXPECT_THAT(IsDirComplete(ctx_, dir), IsOkAndHolds(dir == outside_.deep));
    }
  }

  // One that must go through, as on the backing.
  void ExpectRenamed(const Side &from, std::string_view name, const Side &to,
                     std::string_view newname, unsigned int flags = 0) {
    SCOPED_TRACE(absl::StrCat(from.path, "/", name, " to ", to.path, "/",
                              newname, ", flags ", flags));
    ASSERT_OK_AND_ASSIGN(ino_t ino, InoAt(from, name));
    EXPECT_EQ(Rename2(from.deep, name, to.deep, newname, flags).error, 0);
    EXPECT_THAT(InoAt(to, newname), IsOkAndHolds(ino));
  }

  Side below_ = {.path = "mp"};
  Side outside_ = {.path = "out"};
};

// It would take below, or bring out, all that is in it (formal/README.md, "The
// names below model").
TEST_F(RenameAcrossTest, ADirectoryIsRefused) {
  for (auto [from, to] :
       {std::pair(&below_, &outside_), std::pair(&outside_, &below_)}) {
    ExpectRefused(*from, "dir", *to, "new", 0);
    ExpectRefused(*from, "dir", *to, "new", RENAME_NOREPLACE);
    ExpectRefused(*from, "dir", *to, "dir", 0);
    ExpectRefused(*from, "dir", *to, "dir", RENAME_EXCHANGE);
    ExpectRefused(*from, "dir", *to, "f", RENAME_EXCHANGE);
    // The file goes one way, and the directory the other.
    ExpectRefused(*from, "f", *to, "dir", RENAME_EXCHANGE);
  }
}

TEST_F(RenameAcrossTest, AFileGoesThrough) {
  ExpectRenamed(outside_, "f", below_, "new");
  ExpectRenamed(below_, "new", outside_, "f");
  ExpectRenamed(below_, "f", outside_, "f");
  ExpectRenamed(outside_, "g", below_, "g", RENAME_EXCHANGE);
  ExpectRenamed(outside_, "g", below_, "g");
}

TEST_F(RenameAcrossTest, ADirectoryMovesWithinItsSide) {
  for (const Side &side : {below_, outside_}) {
    ExpectRenamed(side, "dir", side, "new");
    ExpectRenamed(side, "dir2", side, "new", RENAME_EXCHANGE);
    EXPECT_EQ(Rename(side.deep, "new", side.top, "up").error, 0);
    EXPECT_EQ(Rename(side.top, "up", side.deep, "dir").error, 0);
  }
}

// Where the cache has no way from a directory to the root, the backing is
// asked: a rename is refused only if it crosses, and always if it does.
TEST_F(RenameAcrossTest, AWayThatIsNotCachedIsAskedOfTheBacking) {
  auto forget_ways = [&] {
    for (const Side &side : {below_, outside_}) {
      EXPECT_THAT(MarkUnknown(ctx_, side.top, {{"b"}}), IsOk());
      EXPECT_THAT(MarkUnknown(ctx_, kRootInode, {{side.path}}), IsOk());
    }
  };
  for (auto [from, to] :
       {std::pair(&below_, &outside_), std::pair(&outside_, &below_)}) {
    forget_ways();
    EXPECT_EQ(Rename(from->deep, "dir", to->deep, "new").error, -EXDEV);
    forget_ways();
    ExpectRenamed(*from, "dir", *from, "new");
    forget_ways();
    EXPECT_EQ(Rename(from->deep, "new", from->top, "up").error, 0);
  }
}

// What a file's rename or link across leaves (formal/names_below.tla): the name
// outside is looked up in the same request, so that the next stat and listing
// there ask nothing; and what a native program did in between is what is found.
TEST_F(RenameAcrossTest, TheNameOutsideIsKnownAfterwards) {
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f", outside_.deep));
  ASSERT_THAT(List(outside_.deep, true), IsOk());
  // Out: "g" takes the place of "f".
  ExpectRenamed(below_, "g", outside_, "f");
  EXPECT_THAT(GetAttr(ctx_, f), StatusIs(absl::StatusCode::kNotFound))
      << "its last link was replaced";
  BackingCalls calls;
  observers_->Add(&calls);
  auto [lookup, entry] = Lookup(outside_.deep, "f");
  EXPECT_EQ(lookup.error, 0);
  EXPECT_EQ(Getattr(static_cast<InodeId>(entry.nodeid)).first.error, 0);
  EXPECT_THAT(List(outside_.deep, true), IsOk());
  // In.
  EXPECT_EQ(Rename(outside_.deep, "g", below_.deep, "g").error, 0);
  calls.calls.clear();
  StopTheClockLater();
  EXPECT_EQ(Lookup(outside_.deep, "g").second.nodeid, 0U);
  EXPECT_THAT(List(outside_.deep, true), IsOkAndHolds(UnorderedElementsAre(
                                             ".", "..", "dir", "dir2", "f")));
  observers_->Remove(&calls);
  // (SourceStamps, of the listing's access time: no disk is read for it.)
  EXPECT_THAT(calls.calls, ElementsAre("fstatvfs"));
}

// Below, the reply is the backing's each time: a native program changes what is
// at the name that the rename gave it.
TEST_F(RenameAcrossTest, ANativeChangeBelowTheNewNameIsFound) {
  ExpectRenamed(outside_, "f", below_, "f");
  WriteFile(Path("mp/a/b/other"));
  for (int i = 0; i < 2; ++i) {
    ASSERT_THAT(
        BackingRenameat2(DirFd::Cwd(), Path("mp/a/b/other"), DirFd::Cwd(),
                         Path("mp/a/b/f"), RENAME_EXCHANGE),
        IsOk());
    ASSERT_OK_AND_ASSIGN(ino_t ino, InoAt(below_, "f"));
    auto [lookup, entry] = Lookup(below_.deep, "f");
    ASSERT_EQ(lookup.error, 0);
    EXPECT_EQ(entry.attr.ino, ino);
    EXPECT_EQ(entry.entry_valid, 0U);
    EXPECT_EQ(entry.attr_valid, 0U);
  }
}

// A file that has a link below is not outside, whichever way it got there: by
// a rename over it, an exchange, or a LINK.
TEST_F(RenameAcrossTest, AFileWithALinkBelowIsReadEachTime) {
  auto changes_are_seen = [&](InodeId id, const std::string &path) {
    for (mode_t mode : {mode_t{0600}, mode_t{0640}}) {
      ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path(path), mode, 0), IsOk());
      EXPECT_EQ(Getattr(id).second.mode & ALLPERMS, mode) << path;
    }
  };
  // "f" gets a link below, and is then replaced outside.
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f", outside_.deep));
  EXPECT_EQ(LinkEntry(f, below_.deep, "linked").first.error, 0);
  changes_are_seen(f, "mp/a/b/linked");
  ExpectRenamed(outside_, "g", outside_, "f");
  changes_are_seen(f, "mp/a/b/linked");
  ExpectRenamed(below_, "g", outside_, "f");
  // Replaced by one from below, with a link there: its row stays.
  ASSERT_OK_AND_ASSIGN(InodeId g, Id("f", outside_.deep));
  EXPECT_EQ(LinkEntry(g, below_.deep, "g too").first.error, 0);
  ExpectRenamed(below_, "f", outside_, "f");
  changes_are_seen(g, "mp/a/b/g too");
  // Exchanged with one below.
  ASSERT_OK_AND_ASSIGN(InodeId out, Id("f", outside_.deep));
  ExpectRenamed(outside_, "f", below_, "linked", RENAME_EXCHANGE);
  changes_are_seen(out, "mp/a/b/linked");
  EXPECT_THAT(Id("f", outside_.deep), IsOkAndHolds(f));
  EXPECT_THAT(KnownOutside(ctx_, f), IsOkAndHolds(true));
}

// A file outside that a crossing rename replaces while it is open: served by
// its open until the last release, then its row goes.
TEST_F(RenameAcrossTest, AReplacedOpenFileLastsUntilItsRelease) {
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f", outside_.deep));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ExpectRenamed(below_, "f", outside_, "f");
  auto [getattr, attr] = Getattr(f);
  EXPECT_EQ(getattr.error, 0);
  EXPECT_EQ(attr.nlink, 0U);
  EXPECT_THAT(GetAttr(ctx_, f), IsOk());
  EXPECT_EQ(Release(f, fh).error, 0);
  Forget(f, 1);
  EXPECT_THAT(GetAttr(ctx_, f), StatusIs(absl::StatusCode::kNotFound));
}

// A rename of one link of a file over another does nothing: both stay.
TEST_F(RenameAcrossTest, ARenameOverAnotherLinkOfTheFileDoesNothing) {
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f", outside_.deep));
  EXPECT_EQ(LinkEntry(f, below_.deep, "same").first.error, 0);
  for (auto [from, name, to, newname] :
       {std::tuple(&below_, "same", &outside_, "f"),
        std::tuple(&outside_, "f", &below_, "same")}) {
    EXPECT_EQ(Rename(from->deep, name, to->deep, newname).error, 0);
    EXPECT_THAT(Id("f", outside_.deep), IsOkAndHolds(f));
    EXPECT_EQ(Getattr(f).second.nlink, 2U);
  }
}

// A row of "f" is durable, with nothing known of it, before the backing has the
// change: dcfs may die right after (formal/names_below.tla, Begin).
TEST_F(RenameAcrossTest, WhatCrossesIsForgottenBeforeTheCall) {
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f", outside_.deep));
  ASSERT_OK_AND_ASSIGN(InodeId g, Id("g", outside_.deep));
  FakeKernelCache kernel;
  ctx_.kernel_cache = &kernel;
  absl::Cleanup restore = [this] { ctx_.kernel_cache = &NoKernelCache(); };
  std::vector<bool> known;
  std::vector<int64_t> dropped;
  auto look = [&](InodeId id) {
    return [&, id](int /*n*/) {
      absl::StatusOr<bool> outside = KnownOutside(ctx_, id);
      EXPECT_THAT(outside, IsOk());
      known.push_back(outside.ok() && *outside);
      dropped.push_back(absl::c_count(kernel.dropped, id));
    };
  };
  AtBackingCall rename("renameat2", look(f));
  observers_->Add(&rename);
  EXPECT_EQ(Rename(outside_.deep, "f", below_.deep, "new").error, 0);
  observers_->Remove(&rename);
  AtBackingCall link("linkat", look(g));
  observers_->Add(&link);
  EXPECT_EQ(LinkEntry(g, below_.deep, "g too").first.error, 0);
  observers_->Remove(&link);
  EXPECT_THAT(known, ElementsAre(false, false));
  EXPECT_THAT(dropped, ElementsAre(1, 1));
}

// A native program may put another object in the file's place just before the
// call: what is found outside afterwards is that one, a directory too.
TEST_F(RenameAcrossTest, WhatWasPutInItsPlaceComesOut) {
  for (std::string_view other : {"g", "dir"}) {
    SCOPED_TRACE(other);
    std::string at = absl::StrCat("mp/a/b/", other);
    ASSERT_OK_AND_ASSIGN(ino_t ino, InoAt(below_, other));
    AtBackingCall swap("renameat2", [&](int n) {
      if (n != 1) return;
      ASSERT_THAT(BackingRenameat2(DirFd::Cwd(), Path(at), DirFd::Cwd(),
                                   Path("mp/a/b/f"), RENAME_EXCHANGE),
                  IsOk());
    });
    observers_->Add(&swap);
    std::string name = absl::StrCat("from ", other);
    EXPECT_EQ(Rename(below_.deep, "f", outside_.deep, name).error, 0);
    observers_->Remove(&swap);
    auto [lookup, entry] = Lookup(outside_.deep, name);
    EXPECT_EQ(lookup.error, 0);
    EXPECT_EQ(entry.attr.ino, ino);
    ASSERT_THAT(BackingRenameat2(DirFd::Cwd(), Path(at), DirFd::Cwd(),
                                 Path("mp/a/b/f"), 0),
                IsOk());
  }
}

// Both below, though of two names: no more is known of what is there after.
TEST_F(RenameAcrossTest, ADirectoryGoesFromBelowOneNameToBelowAnother) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("mp2"), 0755), IsOk());
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("mp2/a"), 0755), IsOk());
  ASSERT_THAT(ForgetNegativeDentries(ctx_, kRootInode), IsOk());
  ctx_.mountpoints.names.insert("mp2");
  ASSERT_OK_AND_ASSIGN(InodeId a, Id("a", Find(kRootInode, "mp2")));
  EXPECT_EQ(Rename(below_.deep, "dir", a, "dir").error, 0);
  EXPECT_THAT(BackingFstatat(DirFd::Cwd(), Path("mp2/a/dir")), IsOk());
}

// As the kernel, which looks both names up only after it has seen two mounts
// (BackingCallsFactsTest); but a file crosses, so a name that is not
// there is that first.
TEST_F(RenameAcrossTest, AMissingNameComesBeforeTheMounts) {
  EXPECT_EQ(Rename(outside_.deep, "none", below_.deep, "new").error, -ENOENT);
  EXPECT_EQ(
      Rename2(outside_.deep, "dir", below_.deep, "none", RENAME_EXCHANGE).error,
      -ENOENT);
}

// A rename asks nothing of the names themselves, and one that cannot be read
// stands in no other's way.
TEST_F(RenameAcrossTest, AnotherNamesErrorFailsNoRename) {
  ctx_.mountpoints.names.insert("unread");
  std::string unread = "unread";
  ASSERT_THAT(MarkUnknown(ctx_, kRootInode, {&unread, 1}), IsOk());
  BackingCalls calls;
  observers_->Add(&calls);
  EXPECT_EQ(Rename(outside_.deep, "dir", outside_.top, "dir").error, 0);
  observers_->Remove(&calls);
  EXPECT_THAT(Cached(kRootInode, "unread").first, LookupResult::Kind::kUnknown);
  EXPECT_THAT(calls.calls, Not(Contains("ProbeChild")));
}

// A rename of a directory whose side the request could not find asks once more,
// as it has to know.
TEST_F(RenameAcrossTest, ADirectoryWhoseSideIsUnknownIsAskedForAgain) {
  auto forget = [&] {
    ASSERT_THAT(ForgetSides(ctx_, {{outside_.deep}}), IsOk());
    ctx_.mountpoints.outside.clear();
    std::string name = "b";
    ASSERT_THAT(MarkUnknown(ctx_, outside_.top, {&name, 1}), IsOk());
  };
  auto rename = [&] {
    return Rename2(outside_.deep, "dir", outside_.top, "dir", 0).error;
  };
  ASSERT_NO_FATAL_FAILURE(forget());
  OpenByHandleFailures() = {EIO, EIO};
  EXPECT_EQ(rename(), -EIO);
  EXPECT_THAT(InoAt(outside_, "dir"), IsOk());
  ASSERT_NO_FATAL_FAILURE(forget());
  OpenByHandleFailures() = {EIO};
  EXPECT_EQ(rename(), 0);
  EXPECT_THAT(BackingFstatat(DirFd::Cwd(), Path("out/a/dir")), IsOk());
}

// Nor does an interrupt end that look: no request ends with it.
TEST_F(RenameAcrossTest, AnInterruptedRenameFindsADirectorysSide) {
  ASSERT_THAT(ForgetSides(ctx_, {{outside_.deep}}), IsOk());
  ctx_.mountpoints.outside.clear();
  std::string name = "b";
  ASSERT_THAT(MarkUnknown(ctx_, outside_.top, {&name, 1}), IsOk());
  FakeInterrupts interrupts;
  interrupts.at = 1;
  ctx_.interrupts = &interrupts;
  EXPECT_EQ(Rename(outside_.deep, "dir", outside_.top, "dir").error, 0);
  ctx_.interrupts = &NoInterrupts();
  EXPECT_THAT(BackingFstatat(DirFd::Cwd(), Path("out/a/dir")), IsOk());
}

// Whatever fails in the cache, a rename is refused or made, and what the names
// lead to afterwards is what the backing has.
TEST_F(RenameAcrossTest, ARenameWhoseCacheFailsIsReadFromTheBacking) {
  auto make = [&](const Side &side, std::string_view name) {
    Created made = Create(side.deep, name, O_WRONLY);
    ASSERT_THAT(made.reply.error, testing::AnyOf(0, -EEXIST, -ESTALE));
    if (made.reply.error == 0) {
      EXPECT_EQ(Release(made.id, made.fh).error, 0);
      Forget(made.id, 1);
    }
  };
  auto expect_the_backings = [&](const Side &side, std::string_view name) {
    absl::StatusOr<ino_t> ino = InoAt(side, name);
    auto [reply, entry] = Lookup(side.deep, name);
    ASSERT_EQ(reply.error, 0);
    EXPECT_EQ(entry.nodeid != 0, ino.ok());
    if (ino.ok()) EXPECT_EQ(entry.attr.ino, *ino);
  };
  struct Case {
    const Side &from;
    std::string_view name;
    const Side &to;
    std::string_view newname;
    unsigned int flags = 0;
  };
  for (const Case &c :
       {Case{.from = below_, .name = "f", .to = outside_, .newname = "g"},
        Case{.from = outside_, .name = "f", .to = below_, .newname = "g"},
        Case{.from = outside_, .name = "f", .to = outside_, .newname = "g"},
        Case{.from = outside_,
             .name = "f",
             .to = below_,
             .newname = "g",
             .flags = RENAME_EXCHANGE},
        Case{.from = below_,
             .name = "dir",
             .to = outside_,
             .newname = "dir",
             .flags = RENAME_EXCHANGE}}) {
    SCOPED_TRACE(absl::StrCat(c.from.path, "/", c.name, " to ", c.to.path, "/",
                              c.newname, ", flags ", c.flags));
    bool files = c.name == "f";
    FailEachStatement(
        [&] { Rename2(c.from.deep, c.name, c.to.deep, c.newname, c.flags); },
        [&] {
          if (!files) return;
          ASSERT_NO_FATAL_FAILURE(make(c.from, c.name));
          ASSERT_NO_FATAL_FAILURE(make(c.to, c.newname));
        },
        [&] {
          expect_the_backings(c.from, c.name);
          expect_the_backings(c.to, c.newname);
        });
  }
}

// A native program made the file below another link of the one outside just
// before the rename, which then does nothing: the name outside keeps its file.
TEST_F(RenameAcrossTest, ARenameThatDidNothingKeepsTheFileOutside) {
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f", outside_.deep));
  AtBackingCall link("renameat2", [&](int n) {
    if (n != 1) return;
    ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("mp/a/b/f"), 0), IsOk());
    ASSERT_THAT(BackingLinkat(DirFd::Cwd(), Path("out/a/b/f"), DirFd::Cwd(),
                              Path("mp/a/b/f"), 0),
                IsOk());
  });
  observers_->Add(&link);
  EXPECT_EQ(Rename(below_.deep, "f", outside_.deep, "f").error, 0);
  observers_->Remove(&link);
  EXPECT_EQ(Find(outside_.deep, "f"), f);
  EXPECT_EQ(Getattr(f).second.nlink, 2U);
}

// Names read when the cache's own listing failed may hold a hidden one, which
// that listing leaves out at each reply. It is in no reply of the other kind.
TEST_F(LateRequestTest, NamesOfAFailedListingAreReadAgainOnceItMovesThere) {
  std::string kept[] = {"kept"};
  KillInTheRename();
  for (std::string_view name : {"e", "f"}) {
    bool plus = name == "f";
    ASSERT_EQ(Mkdir(kRootInode, name).first.error, 0);
    InodeId dir = TopLevel(name);
    // Not known to be empty: the files are made behind the cache.
    ASSERT_THAT(MarkDirComplete(ctx_, dir, false), IsOk());
    WriteFile(Path(absl::StrCat(name, "/kept")));
    WriteFile(Path(absl::StrCat(name, "/removed")));
    InodeId removed =
        static_cast<InodeId>(Lookup(dir, "removed").second.nodeid);
    ASSERT_EQ(Open(removed, O_RDONLY).first.error, 0);
    ASSERT_EQ(Unlink(dir, "removed").error, 0);
    ASSERT_THAT(HiddenIn(Path(name)), IsOkAndHolds(SizeIs(1)));

    ASSERT_THAT(List(dir, plus), IsOk());
    uint64_t fh = OpenDirectoryOf(dir);
    ASSERT_THAT(MarkUnknown(ctx_, dir, kept), IsOk());
    NameToHandleFailure() = EIO;
    ASSERT_OK_AND_ASSIGN(ListingPart part,
                         ListPart(dir, plus, 0, kRoomyListingBuffer, fh));
    EXPECT_EQ(NameToHandleFailure(), 0) << "not probed";
    EXPECT_THAT(part.names, UnorderedElementsAre(".", "..", "kept"));
    ASSERT_EQ(Rename(kRootInode, name, d_, name).error, 0);
    // From behind the dots, as a reader that had only them.
    ASSERT_OK_AND_ASSIGN(part, ListPart(dir, plus, 2, kRoomyListingBuffer, fh));
    EXPECT_THAT(part.names, UnorderedElementsAre("kept"));
  }
}

// Fails the `failing`th read of attributes after the backing call `call`.
class FailedReadAfter final : public ProtocolEvents {
 public:
  FailedReadAfter(std::string_view call, int failing)
      : call_(call), failing_(failing) {}
  FailedReadAfter(const FailedReadAfter &) = delete;
  FailedReadAfter &operator=(const FailedReadAfter &) = delete;
  FailedReadAfter(FailedReadAfter &&) = delete;
  FailedReadAfter &operator=(FailedReadAfter &&) = delete;
  ~FailedReadAfter() override { StatxHook() = {}; }
  void BackingCall(Context & /*ctx*/, std::string_view what,
                   absl::SourceLocation /*loc*/) override {
    if (what == call_) AwaitRead();
  }
  int reads() const { return reads_; }

 private:
  void AwaitRead() {
    StatxHook() = [this] { Read(); };
  }
  void Read() {
    if (++reads_ == failing_) StatxFailure() = EIO;
    AwaitRead();
  }

  std::string call_;
  int failing_;
  int reads_ = 0;
};

// Fails the `failing`th statement after the backing call `call`.
class FailedStatementAfter final : public ProtocolEvents {
 public:
  FailedStatementAfter(sqlite3::Connection &db, std::string_view call,
                       int failing)
      : db_(db), call_(call), failing_(failing) {}
  void BackingCall(Context & /*ctx*/, std::string_view what,
                   absl::SourceLocation /*loc*/) override {
    if (what == call_) failure_.emplace(db_, failing_);
  }
  // Ends it. False if there was no such statement.
  bool End() {
    bool failed = failure_.has_value() && failure_->failed();
    failure_.reset();
    return failed;
  }

 private:
  sqlite3::Connection &db_;
  std::string call_;
  int failing_;
  std::optional<FailsAStatement> failure_;
};

// A name of dcfs's form is not listed if its file cannot be read. No failure of
// the cache or of the directory's own reading is taken for the listing's end.
TEST_F(LateRequestTest, AFailureLeavesOutTheNameOrFailsTheListing) {
  constexpr std::string_view kReadsNames = "getdents64";
  InodeId other = static_cast<InodeId>(Lookup(d_, "other").second.nodeid);
  ASSERT_EQ(Open(other, O_RDONLY).first.error, 0);
  ASSERT_EQ(Unlink(d_, "other").error, 0);
  KillInTheRename();
  FailedReadAfter read(kReadsNames, 1);
  observers_->Add(&read);
  EXPECT_THAT(List(d_, /*plus=*/false),
              IsOkAndHolds(UnorderedElementsAre(".", "..", "old")));
  observers_->Remove(&read);
  EXPECT_GT(read.reads(), 0);
  OpenByHandleFailures() = {EIO};
  EXPECT_EQ(StatusToErrno(ListPart(d_, /*plus=*/false, 0).status()), EIO);

  ASSERT_THAT(MarkAttrsUnknown(ctx_, kRootInode), IsOk());
  InodeId changed[] = {kRootInode};
  ASSERT_THAT(NoteLateObjects(ctx_, *hidden_, changed), IsOk());
  ASSERT_THAT(FindLateRows(ctx_, *hidden_), IsOk());
  ASSERT_OK_AND_ASSIGN(ListingPart whole, ListPart(kRootInode, false, 0));
  int failing = 0;
  bool failed = true;
  while (failed) {
    FailedStatementAfter statement(ctx_.db, kReadsNames, ++failing);
    observers_->Add(&statement);
    absl::StatusOr<ListingPart> part = ListPart(kRootInode, false, 0);
    observers_->Remove(&statement);
    failed = statement.End();
    if (part.ok()) {
      EXPECT_EQ(part->names, whole.names) << failing;
    }
  }
  EXPECT_GT(failing, 2);
}

class FailedReadTest : public RenameAcrossTest {
 protected:
  // Serves `request`, whose `failing`th read after its `call` fails. False if
  // it has no such read.
  bool ServeWithAFailedRead(std::string_view call, int failing,
                            absl::FunctionRef<int()> request) {
    FailedReadAfter read(call, failing);
    observers_->Add(&read);
    EXPECT_EQ(request(), 0);
    observers_->Remove(&read);
    EXPECT_GT(read.reads(), 0);
    return read.reads() >= failing;
  }

  void ExpectLinks(InodeId id, size_t links) {
    auto [reply, attr] = Getattr(id);
    EXPECT_EQ(reply.error, 0);
    EXPECT_EQ(attr.nlink, links);
  }

  // A new file outside with the names "to" and `left`.
  InodeId MakeLinked(std::span<const std::string> left) {
    // (Not for writes: dcfs would hold it for what was written.)
    Created made = Create(outside_.deep, "to", O_RDONLY);
    EXPECT_EQ(made.reply.error, 0);
    EXPECT_EQ(Release(made.id, made.fh).error, 0);
    for (const std::string &name : left) {
      EXPECT_EQ(LinkEntry(made.id, outside_.deep, name).first.error, 0);
    }
    // (Not listed: the look at one name lists them all.)
    EXPECT_THAT(ForgetNegativeDentries(ctx_, outside_.deep), IsOk());
    return made.id;
  }
  // Renames a file from below over "to". False if that has no `failing`th read.
  bool RenameOver(int failing) {
    WriteFile(Path("mp/a/b/from"));
    return ServeWithAFailedRead("renameat2", failing, [&] {
      return Rename(below_.deep, "from", outside_.deep, "to").error;
    });
  }

  // Replaces a file that has the names `left` too, and removes them. False if
  // the rename has no `failing`th read.
  bool ReplaceAFile(std::span<const std::string> left, int failing) {
    InodeId id = MakeLinked(left);
    bool failed = RenameOver(failing);
    if (!left.empty()) {
      absl::StatusOr<CachedAttr> row = GetAttr(ctx_, id);
      EXPECT_THAT(
          row, IsOkAndHolds(testing::Field(
                   &CachedAttr::st, testing::Field(&StatFields::st_nlink,
                                                   testing::Ge(left.size())))))
          << "the row of a file with a name";
    }
    ExpectLinks(id, left.size());
    EXPECT_EQ(Unlink(outside_.deep, "to").error, 0);
    ExpectLinks(id, left.size());
    EXPECT_EQ(GetAttr(ctx_, id).ok(), !left.empty());
    for (const std::string &name : left) {
      EXPECT_EQ(Unlink(outside_.deep, name).error, 0);
    }
    Forget(id, 1 + left.size());
    EXPECT_EQ(Getattr(id).first.error, -ESTALE);
    return failed;
  }

  // Replaces a file whose read at the next removal fails too. False if the
  // rename has no `failing`th read.
  bool ReplaceAFileThatStaysUnread(int failing) {
    InodeId id = MakeLinked({});
    bool failed = RenameOver(failing);
    FailedReadAfter retry("StatFd", 1);
    observers_->Add(&retry);
    EXPECT_EQ(Unlink(outside_.deep, "to").error, 0);
    observers_->Remove(&retry);
    ExpectLinks(id, 0);
    WriteFile(Path("mp/a/b/more"));
    EXPECT_EQ(Unlink(below_.deep, "more").error, 0);
    EXPECT_FALSE(GetAttr(ctx_, id).ok());
    ExpectLinks(id, 0);
    Forget(id, 1);
    return failed;
  }

  // Replaces a file. False if the rename has no `failing`th statement.
  bool ReplaceAFileWithAFailedStatement(int failing) {
    InodeId id = MakeLinked({});
    WriteFile(Path("mp/a/b/from"));
    FailedStatementAfter statement(db_, "renameat2", failing);
    observers_->Add(&statement);
    checker_->RecordViolations(true);
    EXPECT_EQ(Rename(below_.deep, "from", outside_.deep, "to").error, 0);
    bool failed = statement.End();
    observers_->Remove(&statement);
    EXPECT_THAT(checker_->violations(),
                testing::Each(HasSubstr("a check could not run")));
    checker_->RecordViolations(false);
    ExpectLinks(id, 0);
    EXPECT_EQ(Unlink(outside_.deep, "to").error, 0);
    EXPECT_FALSE(GetAttr(ctx_, id).ok());
    ExpectLinks(id, 0);
    Forget(id, 1);
    return failed;
  }

  // Replaces a file that a program opens by its other name before the next
  // removal. False if the rename has no `failing`th read.
  bool ReplaceAFileThatIsOpened(int failing) {
    std::string left[] = {"second"};
    InodeId id = MakeLinked(left);
    bool failed = RenameOver(failing);
    uint64_t fh = Open(id, O_RDONLY).second;
    EXPECT_EQ(Unlink(outside_.deep, "to").error, 0);
    ExpectLinks(id, 1);
    EXPECT_EQ(Unlink(outside_.deep, "second").error, 0);
    EXPECT_TRUE(GetAttr(ctx_, id).ok()) << "the row of an open file";
    EXPECT_EQ(Release(id, fh).error, 0);
    EXPECT_FALSE(GetAttr(ctx_, id).ok());
    ExpectLinks(id, 0);
    Forget(id, 2);
    return failed;
  }
};

// The look at the name outside reads the replaced file's other link, and so its
// new count; whichever read then fails, that count is not taken down again, nor
// the row of a file that has a name (row F3231). One with no name left is there
// for who holds it, and its row goes at the next removal.
TEST_F(FailedReadTest, AReplacedFilesLinkIsCountedOffOnce) {
  std::string names[] = {"second", "third"};
  for (size_t left = 0; left <= std::size(names); ++left) {
    SCOPED_TRACE(absl::StrCat(left, " left"));
    // Each read fails in turn, until there is no such read.
    int failing = 1;
    while (ReplaceAFile(std::span(names).first(left), failing)) {
      ASSERT_FALSE(HasFailure()) << "failing read " << failing;
      ++failing;
    }
  }
}

// The next removal reads the file again: if it cannot either, the one after it
// does, and of a file that is open its last release sees to the row.
TEST_F(FailedReadTest, AFileThatStaysUnreadIsReadAtALaterRemoval) {
  int failing = 1;
  while (ReplaceAFileThatStaysUnread(failing)) {
    ASSERT_FALSE(HasFailure()) << "failing read " << failing;
    ++failing;
  }
}

TEST_F(FailedReadTest, AFileOpenedWhileUnreadIsLeftToItsLastRelease) {
  int failing = 1;
  while (ReplaceAFileThatIsOpened(failing)) {
    ASSERT_FALSE(HasFailure()) << "failing read " << failing;
    ++failing;
  }
}

// Nor does a statement that fails after the rename take the replaced file from
// who holds it.
TEST_F(FailedReadTest, AFailedStatementKeepsWhatReachesTheReplacedFile) {
  int failing = 1;
  while (ReplaceAFileWithAFailedStatement(failing)) {
    ASSERT_FALSE(HasFailure()) << "failing statement " << failing;
    ++failing;
  }
  EXPECT_GT(failing, 1);
}

// How a request takes the name of a directory below a mountpoint name.
struct Taking {
  bool by_a_rename;
  // Whether a native program puts another there just before the call.
  bool swapped;
  // Whether the kernel holds the directory.
  bool held;
};

class DirectoryBelowTest : public FailedReadTest {
 protected:
  int Rmdir(std::string_view name) {
    return Send(FUSE_RMDIR, static_cast<uint64_t>(below_.deep), NameBody(name))
        .error;
  }
  std::string PathBelow(std::string_view name) const {
    return Path(absl::StrCat("mp/a/b/", name));
  }
  // Takes the name "to" of a new directory. False if the request has no
  // `failing`th read.
  bool TakeADirectory(const Taking &how, int failing) {
    for (std::string_view dir : {"from", "to", "other"}) {
      EXPECT_THAT(BackingMkdirat(DirFd::Cwd(), PathBelow(dir), 0755), IsOk());
    }
    auto [lookup, entry] = Lookup(below_.deep, "to");
    EXPECT_EQ(lookup.error, 0);
    auto to = static_cast<InodeId>(entry.nodeid);
    if (!how.held) Forget(to, 1);
    std::string_view call = how.by_a_rename ? "renameat2" : "unlinkat";
    AtBackingCall swap(call, [&](int /*n*/) {
      if (!how.swapped) return;
      EXPECT_THAT(
          BackingRenameat2(DirFd::Cwd(), PathBelow("other"), DirFd::Cwd(),
                           PathBelow("to"), RENAME_EXCHANGE),
          IsOk());
    });
    observers_->Add(&swap);
    bool failed = ServeWithAFailedRead(call, failing, [&] {
      if (!how.by_a_rename) return Rmdir("to");
      return Rename(below_.deep, "from", below_.deep, "to").error;
    });
    observers_->Remove(&swap);
    EXPECT_EQ(swap.count(), 1);
    if (how.swapped) {
      ExpectLivesOn(to, entry.attr.ino);
    } else {
      ExpectLinks(to, 0);
    }
    RemoveTheRest();
    if (how.held) Forget(to, 1);
    EXPECT_NE(Getattr(to).first.error, 0);
    return failed;
  }

 private:
  // The directory that is at "other" now.
  void ExpectLivesOn(InodeId id, ino_t ino) {
    EXPECT_THAT(GetAttr(ctx_, id).status(), IsOk());
    auto [reply, attr] = Getattr(id);
    EXPECT_EQ(reply.error, 0);
    EXPECT_EQ(attr.ino, ino);
    EXPECT_THAT(InoAt(below_, "other"), IsOkAndHolds(ino));
    EXPECT_EQ(Find(below_.deep, "other"), id);
    Forget(id, 1);
  }
  // The next removals, through dcfs and natively.
  void RemoveTheRest() {
    EXPECT_EQ(Rmdir("other"), 0);
    for (std::string_view dir : {"from", "to"}) {
      absl::Status removed =
          BackingUnlinkat(DirFd::Cwd(), PathBelow(dir), AT_REMOVEDIR);
      EXPECT_THAT(StatusToErrno(removed), testing::AnyOf(0, ENOENT));
    }
  }
};

// A native program put another directory at the name just before the call, and
// the one dcfs knows there lives on (row F3232): its row stays, whether dcfs
// could read it or not. One that is gone is gone, and there for who holds it.
TEST_F(DirectoryBelowTest, ItIsGoneOnlyIfTheBackingSaysSo) {
  for (const Taking &how :
       {Taking{.by_a_rename = true, .swapped = true, .held = true},
        Taking{.by_a_rename = true, .swapped = true, .held = false},
        Taking{.by_a_rename = true, .swapped = false, .held = true},
        Taking{.by_a_rename = false, .swapped = true, .held = true},
        Taking{.by_a_rename = false, .swapped = true, .held = false},
        Taking{.by_a_rename = false, .swapped = false, .held = true}}) {
    SCOPED_TRACE(absl::StrCat(how.by_a_rename ? "rename" : "rmdir",
                              how.swapped ? ", swapped" : "",
                              how.held ? ", held" : ""));
    // Each read after the call fails in turn, until there is no such read.
    int failing = 1;
    while (TakeADirectory(how, failing)) {
      ASSERT_FALSE(HasFailure()) << "failing read " << failing;
      ++failing;
    }
  }
}

}  // namespace
}  // namespace dcfs
