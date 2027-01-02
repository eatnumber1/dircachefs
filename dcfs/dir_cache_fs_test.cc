// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What DirCacheFS answers and does, asked by forged requests of a harness with
// no kernel and no mount (dcfs/testonly/dir_cache_fs_test_fixture.h, which also
// says how a test runs one request inside another).

#include "dcfs/dir_cache_fs.h"

#include <asm-generic/errno.h>
#include <bits/types/struct_iovec.h>  // struct iovec, for include-cleaner
#include <endian.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <linux/fuse.h>
#include <linux/magic.h>
#include <linux/stat.h>
#include <sys/ioctl.h>  // IWYU pragma: keep (FS_IOC_* macros)
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/sysmacros.h>
#include <sys/types.h>
#include <sys/xattr.h>  // IWYU pragma: keep (XATTR_* macros)
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <deque>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/log_severity.h"
#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/cleanup/cleanup.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/any_invocable.h"
#include "absl/functional/function_ref.h"
#include "absl/log/check.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/clock_reading.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/span_of.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_environment.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/case_name.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/thread_at_fsuid.h"
#include "dcfs/backing.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/context.h"
#include "dcfs/fuse_dispatch.h"
#include "dcfs/fuse_request.h"
#include "dcfs/handle_identity.h"
#include "dcfs/interrupts.h"
#include "dcfs/kernel_cache.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/migrate.h"
#include "dcfs/mountpoints.h"
#include "dcfs/protocol_events.h"
#include "dcfs/session_loop.h"
#include "dcfs/sync_point.h"
#include "dcfs/testonly/cache_rows.h"
#include "dcfs/testonly/cost_counter.h"
#include "dcfs/testonly/dir_cache_fs_test_fixture.h"
#include "dcfs/testonly/fs_faults.h"
#include "dcfs/testonly/invariant_checker.h"
#include "dcfs/testonly/list_and_probe.h"
#include "dcfs/testonly/observers.h"
#include "dcfs/testonly/own_request.h"
#include "dcfs/testonly/trace_recorder.h"
#include "fusewire/fuse_wire.h"
#include "fusewire/init_choice.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "sqlite3.h"
#include "test/qemu/guest/coarse_clock.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::SizeIs;
using ::testing::UnorderedElementsAre;

// The unique of a request's header reaches the request that a served operation
// begins with (the join key of the kernel's trace): the request-begin observers
// see it.
TEST_F(DirCacheFSTest, ARequestCarriesThePublishedUnique) {
  Start();
  UniqueRecorder recorder;
  observers_->Add(&recorder);
  uint64_t getattr = NextUnique();
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);
  observers_->Remove(&recorder);
  EXPECT_THAT(recorder.begun, ::testing::ElementsAre(getattr));
  EXPECT_THAT(recorder.checked, ::testing::ElementsAre(getattr));
}

// Likewise for FORGET and BATCH_FORGET, which begin no protocol-event frame.
TEST_F(DirCacheFSTest, AForgetCarriesThePublishedUnique) {
  WriteFile(Path("a"));
  Start();
  auto [first, entry] = Lookup(kRootInode, "a");
  ASSERT_EQ(first.error, 0);
  // A second lookup: each forget below spends one.
  ASSERT_EQ(Lookup(kRootInode, "a").first.error, 0);
  InodeId id = static_cast<InodeId>(entry.nodeid);
  UniqueRecorder recorder;
  observers_->Add(&recorder);
  uint64_t forget = NextUnique();
  Forget(id, 1);
  uint64_t batch_forget = NextUnique();
  BatchForget({{id, 1}});
  observers_->Remove(&recorder);
  // Neither is a protocol-event frame: only the invariant checks see them.
  EXPECT_THAT(recorder.checked, ::testing::ElementsAre(forget, batch_forget));
}

// A BATCH_FORGET naming no inode (libfuse hands the op a count of 0) still
// carries its unique.
TEST_F(DirCacheFSTest, AnEmptyBatchForgetCarriesThePublishedUnique) {
  Start();
  UniqueRecorder recorder;
  observers_->Add(&recorder);
  uint64_t batch_forget = NextUnique();
  BatchForget({});
  observers_->Remove(&recorder);
  EXPECT_THAT(recorder.checked, ::testing::ElementsAre(batch_forget));
}

// After a DESTROY the session awaits an INIT (libfuse's _do_destroy clears
// got_init): everything else is answered EIO, a second DESTROY included,
// and runs no second Destroy. Nor does the session's end.
TEST_F(DirCacheFSTest, ASecondDestroyIsAnsweredEioAndRunsNoDestroy) {
  Start();
  DestroyCounter counter;
  observers_->Add(&counter);
  EXPECT_EQ(Send(FUSE_DESTROY, 0, "").error, 0);
  EXPECT_EQ(counter.destroying, 1);
  EXPECT_EQ(Send(FUSE_DESTROY, 0, "").error, -EIO);
  EXPECT_EQ(counter.destroying, 1);
  LoopFor(se_).Finish();
  observers_->Remove(&counter);
  EXPECT_EQ(counter.destroying, 1);
}

// Nor does a request after a DESTROY reach DirCacheFS: it is answered EIO
// before any operation begins.
TEST_F(DirCacheFSTest, ARequestAfterADestroyIsAnsweredEioAndReachesNothing) {
  Start();
  EXPECT_EQ(Send(FUSE_DESTROY, 0, "").error, 0);
  UniqueRecorder recorder;
  observers_->Add(&recorder);
  EXPECT_EQ(Getattr(kRootInode).first.error, -EIO);
  observers_->Remove(&recorder);
  EXPECT_THAT(recorder.checked, ::testing::IsEmpty());
  EXPECT_THAT(recorder.begun, ::testing::IsEmpty());
}

// An INIT after a DESTROY is answered (libfuse sets got_init again), but
// the DESTROY has spent the session's Destroy: its end runs none
// (fuse_session_destroy looks at got_destroy too).
TEST_F(DirCacheFSTest, AnInitAfterADestroyIsAnsweredAndTheEndRunsNoDestroy) {
  Start();
  DestroyCounter counter;
  observers_->Add(&counter);
  EXPECT_EQ(Send(FUSE_DESTROY, 0, "").error, 0);
  EXPECT_EQ(Send(FUSE_INIT, 0, init_body_).error, 0);
  LoopFor(se_).Finish();
  observers_->Remove(&counter);
  EXPECT_EQ(counter.destroying, 1);
}

TEST_F(DirCacheFSTest, TheEndOfASessionWithAnAnsweredInitRunsDestroy) {
  Start();
  DestroyCounter counter;
  observers_->Add(&counter);
  LoopFor(se_).Finish();
  observers_->Remove(&counter);
  EXPECT_EQ(counter.destroying, 1);
}

TEST_F(DirCacheFSTest, TheEndOfASessionWithNoAnsweredInitRunsNoDestroy) {
  Start();
  DestroyCounter counter;
  observers_->Add(&counter);
  // A second session over the same DirCacheFS, which no INIT reached.
  TestSession *se = NewSession(fs_.get());
  ASSERT_NE(se, nullptr);
  EndSession(se);
  fs_->set_device(se_->device);  // NewSession gave it the other one.
  observers_->Remove(&counter);
  EXPECT_EQ(counter.destroying, 0);
}

// --- Phase 1 refuses nothing ----------------------------------------------
//
// An unlink or a rename acts on what its name holds, and only a change of
// the name's directory's entries can change that. The kernel holds that
// directory's lock from before it sends the request until dcfs replies, and
// every change of its entries takes the lock, so what the request's resolve
// found is what the name holds at its phase 1 (the invariant checker's
// no-phase-1-refusal, which every test checks). The backing filesystem
// refuses neither for what the lock lets through, and dcfs does not either:
// an open of the file, a writable open and its release, a chmod of it, a
// mutation elsewhere, a rename of the directory in its own parent. Each
// comes before or during (MutateDuringFills) the resolve of "a" in d, which
// probes (its dentry is gone; d's listing is complete), and the request (an
// unlink, or a rename to "b": the parameter) succeeds, resolving "a" once.
class NoRefusalTest
    : public DirCacheFSTest,
      public testing::WithParamInterface<bedrock::NamedInput<bool>> {
 protected:
  void Build() {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
    WriteFile(Path("d/a"));
    ino_ = InoOf(Path("d/a"));
    Start();
    ASSERT_OK_AND_ASSIGN(d_, Id("d"));
    ASSERT_THAT(ListAndProbe(ctx_, d_), IsOk());
    ASSERT_OK_AND_ASSIGN(a_, Id("a", d_));
    ASSERT_THAT(MarkUnknown(ctx_, d_, std::vector<std::string>{"a"}), IsOk());
  }

  // The request, where d's path is `dir` by then; `nested`: how many
  // requests run inside its resolve.
  void ExpectDone(int nested, std::string_view dir = "d") {
    bool rename = GetParam().input;
    RetryCounter counter;
    observers_->Add(&counter);
    Reply reply = rename ? Rename(d_, "a", d_, "b") : Unlink(d_, "a");
    observers_->Remove(&counter);
    EXPECT_EQ(reply.error, 0);
    EXPECT_EQ(absl::c_count(counter.resolved, "a"), 1)
        << "phase 1 refused what it resolved";
    EXPECT_EQ(counter.requests, 1 + nested) << "the hook did not run";
    EXPECT_FALSE(
        BackingFstatat(DirFd::Cwd(), Path(absl::StrCat(dir, "/a"))).ok());
    if (rename) EXPECT_EQ(InoOf(Path(absl::StrCat(dir, "/b"))), ino_);
    EXPECT_NE(Cached(d_, "a").first, LookupResult::Kind::kFound);
  }

  void OpenForWriting() {
    auto [opened, fh] = Open(a_, O_RDWR);
    EXPECT_EQ(opened.error, 0);
    fh_ = fh;
  }

  InodeId d_ = 0;
  InodeId a_ = 0;
  uint64_t ino_ = 0;
  uint64_t fh_ = 0;
};

// The resolve records the open file's row, which touches its fill guard:
// the code that verified refused its own resolve.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(NoRefusalTest, OfAnOpenFile) {
  Build();
  auto [opened, fh] = Open(a_, O_RDONLY);
  ASSERT_EQ(opened.error, 0);
  ExpectDone(/*nested=*/0);
  EXPECT_EQ(Release(a_, fh).error, 0);
}

// A writable open begins a mutation of the file, in flight until its
// release.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(NoRefusalTest, DuringAWritableOpen) {
  Build();
  MutateDuringFills(1, [this](int) { OpenForWriting(); });
  ExpectDone(/*nested=*/1);
  EXPECT_EQ(Release(a_, fh_).error, 0);
}

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(NoRefusalTest, DuringAWritableRelease) {
  Build();
  auto [opened, fh] = Open(a_, O_RDWR);
  ASSERT_EQ(opened.error, 0);
  MutateDuringFills(1,
                    [this, fh](int) { EXPECT_EQ(Release(a_, fh).error, 0); });
  ExpectDone(/*nested=*/1);
}

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(NoRefusalTest, DuringAChmodOfTheFile) {
  Build();
  MutateDuringFills(
      1, [this](int) { EXPECT_EQ(Chmod(a_, S_IRUSR | S_IWUSR).error, 0); });
  ExpectDone(/*nested=*/1);
}

// The fill guards' table is full (FillGuards::max_touched), so the
// second mkdir's directory, a new one, clears it: that raises the floor
// past every fill snapshot taken before.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(NoRefusalTest, DuringAMutationElsewhere) {
  Build();
  ctx_.fills.max_touched = 1;
  MutateDuringFills(1, [this](int) {
    auto [made, e] = Mkdir(kRootInode, "e");
    ASSERT_EQ(made.error, 0);
    EXPECT_EQ(Mkdir(e, "f").first.error, 0);
  });
  ExpectDone(/*nested=*/2);
  EXPECT_THAT(BackingFstatat(DirFd::Cwd(), Path("e/f")), IsOk());
}

// vfs_rename locks a directory it moves only between two parents.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(NoRefusalTest, DuringARenameOfTheDirectoryInItsParent) {
  Build();
  MutateDuringFills(1, [this](int) {
    EXPECT_EQ(Rename(kRootInode, "d", kRootInode, "d2").error, 0);
  });
  ExpectDone(/*nested=*/1, "d2");
  EXPECT_THAT(BackingFstatat(DirFd::Cwd(), Path("d2")), IsOk());
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, NoRefusalTest,
    testing::Values(bedrock::NamedInput<bool>{"Unlink", false},
                    bedrock::NamedInput<bool>{"Rename", true}),
    bedrock::CaseName());

// --- Writable opens vs. sync points (review of R4, finding 1) -----------
//
// The kernel writes a file open for writing through passthrough, which
// dcfs never sees, from the writable open (DirCacheFS::BeginWriting, a
// durable phase 1) until the last writable RELEASE. A sync point may clear
// the file's dirty row only if its syncfs began after the last of those
// writes, i.e. after that RELEASE: before, the writes may not be durable,
// and a power loss could keep the attributes the RELEASE recorded and lose
// the writes, with nothing left for recovery to forget.

// A whole open, write and RELEASE of a file come while the sync point waits
// on its fsync. When the row would go the file has no writer any more: that
// the writes began or ended since is what the fill guards tell.
TEST_F(DirCacheFSTest, ReleaseDuringASyncPointKeepsTheDirtyRow) {
  WriteFile(Path("f"));
  scheme_ = SyncScheme::kEachObjectAndAsk;  // Its steps are what is watched.
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_EQ(Chmod(f, 0600).error, 0);
  ASSERT_THAT(Dirty(), Contains(f));

  StartTrace();
  std::optional<Reply> release;
  DuringSyncOf hook(f, [&] {
    auto [open, fh] = Open(f, O_RDWR);
    ASSERT_EQ(open.error, 0);
    AppendToFile(Path("f"), "late");
    release = Release(f, fh);
  });
  observers_->Add(&hook);
  EXPECT_THAT(SyncWhole(ctx_), IsOk());
  observers_->Remove(&hook);
  EXPECT_FALSE(release.has_value()) << "the syncfs covered the chmod";

  ASSERT_EQ(Chmod(f, 0640).error, 0);
  observers_->Add(&hook);
  SyncPoint point({.mutation = ctx_.dirty.seq});
  EXPECT_THAT(point.Step(ctx_, request_), IsOkAndHolds(true));
  observers_->Remove(&hook);
  ASSERT_TRUE(release.has_value()) << "the hook did not run";
  EXPECT_EQ(release->error, 0);
  EXPECT_THAT(Dirty(), Contains(f));

  // The next sync point began after the last write: now it may go.
  EXPECT_THAT(SyncWhole(ctx_), IsOk());
  EXPECT_THAT(Dirty(), Not(Contains(f)));
}

// The same event as seen by a fill: attributes read while the file was
// open for writing (the kernel may write at any moment) must not be
// recorded as current once the last RELEASE is past, since the RELEASE
// read fresher ones (recorded current at the last FORGET).
TEST_F(DirCacheFSTest, ReleaseEndsTheWritesForAFillThatBeganBefore) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);

  // A fill begins and reads f's attributes; then a write, the RELEASE and
  // the last FORGET.
  const CacheFill snapshot = BeginFill(ctx_);
  ASSERT_OK_AND_ASSIGN(
      struct statx stale,
      BackingStatx(DirFd::Cwd(), Path("f"), AT_SYMLINK_NOFOLLOW,
                   STATX_BASIC_STATS | STATX_BTIME));
  AppendToFile(Path("f"), "late");
  ASSERT_EQ(Release(f, fh).error, 0);
  Forget(f, 1);
  ASSERT_OK_AND_ASSIGN(CachedAttr fresh, GetAttr(ctx_, f));
  ASSERT_TRUE(fresh.valid);
  ASSERT_EQ(fresh.st.st_size, 4);

  EXPECT_THAT(FillAttr(ctx_, snapshot, f, stale), IsOkAndHolds(false));
  ASSERT_OK_AND_ASSIGN(CachedAttr after, GetAttr(ctx_, f));
  EXPECT_EQ(after.st.st_size, 4);
}

// A writable CREATE: its new row is dirty only through phase 3's MarkDirty,
// which no fill guard sees, and the old code added the inode to the
// writable opens only after more suspension points (here MakeBackingFile's
// open_by_handle_at), at which a whole sync point could clear that row.
// The writes after the reply then had no dirty row.
TEST_F(DirCacheFSTest, WritableCreateIsDirtyWhenReplied) {
  Start();
  StartTrace();
  std::optional<absl::Status> sync;
  OpenByHandleHook() = [&] { sync = SyncWhole(ctx_); };
  Created created = Create(kRootInode, "new", O_RDWR | O_CREAT | O_EXCL);
  ASSERT_TRUE(sync.has_value()) << "the hook did not run";
  EXPECT_THAT(*sync, IsOk());
  ASSERT_EQ(created.reply.error, 0);
  EXPECT_THAT(Dirty(), Contains(created.id));

  // Written, released, synced: the row goes.
  AppendToFile(Path("new"), "data");
  ASSERT_EQ(Release(created.id, created.fh).error, 0);
  EXPECT_THAT(Dirty(), Contains(created.id));
  EXPECT_THAT(SyncWhole(ctx_), IsOk());
  EXPECT_THAT(Dirty(), Not(Contains(created.id)));
}

// --- formal/ finding sync_during_mutation --------------------------------
//
// The model's counterexample, through the real request path: the root is
// dirty; a sync point takes its snapshot and waits on syncfs;
// meanwhile a whole MKDIR in the root runs (phase 1, mkdirat, phase 3, its
// end). The syncfs may have begun before the mkdirat, so the clear must
// keep the root's row (in the snapshot, but mutated since), and with it the
// rows of both new directories, which the root's next fsync covers.
TEST_F(DirCacheFSTest, MkdirDuringASyncPointKeepsItsDirtyRows) {
  scheme_ = SyncScheme::kEachObjectAndAsk;  // Its steps are what is watched.
  Start();
  StartTrace();
  auto [first, first_id] = Mkdir(kRootInode, "first");
  ASSERT_EQ(first.error, 0);
  ASSERT_THAT(Dirty(), UnorderedElementsAre(kRootInode, first_id));

  std::optional<std::pair<Reply, InodeId>> mkdir;
  DuringSyncOf hook(kRootInode, [&] { mkdir = Mkdir(kRootInode, "new"); });
  observers_->Add(&hook);
  SyncPoint point({.mutation = ctx_.dirty.seq});
  EXPECT_THAT(point.Step(ctx_, request_), IsOkAndHolds(true));
  observers_->Remove(&hook);
  ASSERT_TRUE(mkdir.has_value()) << "the hook did not run";
  ASSERT_EQ(mkdir->first.error, 0);
  EXPECT_THAT(point.Step(ctx_, request_), IsOkAndHolds(false));
  EXPECT_EQ(point.cleared(), 0);
  EXPECT_THAT(Dirty(),
              UnorderedElementsAre(kRootInode, first_id, mkdir->second));

  // The next sync point began after the mkdirat: now both may go.
  EXPECT_THAT(SyncWhole(ctx_), IsOk());
  EXPECT_THAT(Dirty(), ::testing::IsEmpty());
}

// The common requests in a directory, one at a time: lookups (served, and
// resolved), readdir and readdirplus, getattr, a mkdir that fails (EEXIST)
// and one that succeeds, a rename and an unlink (and both again, ENOENT),
// and a sync point.
TEST_F(DirCacheFSTest, CommonRequestsMatchTheModel) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/a"));
  WriteFile(Path("d/b"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));

  StartTrace();
  EXPECT_THAT(List(d, true),
              IsOkAndHolds(UnorderedElementsAre(".", "..", "a", "b")));
  EXPECT_THAT(List(d, false),
              IsOkAndHolds(UnorderedElementsAre(".", "..", "a", "b")));
  struct fuse_getattr_in getattr = {};
  std::string body;
  AppendBytes(body, getattr);
  EXPECT_EQ(Send(FUSE_GETATTR, static_cast<uint64_t>(d), body).error, 0);
  EXPECT_EQ(Mkdir(d, "a").first.error, -EEXIST);
  EXPECT_EQ(Mkdir(d, "c").first.error, 0);
  EXPECT_EQ(Rename(d, "a", d, "e").error, 0);
  EXPECT_EQ(Unlink(d, "b").error, 0);
  EXPECT_EQ(Unlink(d, "b").error, -ENOENT);
  EXPECT_EQ(Rename(d, "b", d, "f").error, -ENOENT);
  // Changes of d's own attributes (the model's attrchange, step 12.11).
  EXPECT_EQ(Chmod(d, 0750).error, 0);
  EXPECT_EQ(Setxattr(d, "user.k", "v").error, 0);
  EXPECT_THAT(List(d, true),
              IsOkAndHolds(UnorderedElementsAre(".", "..", "c", "e")));
  EXPECT_THAT(SyncWhole(ctx_), IsOk());
  EXPECT_THAT(Dirty(), Not(Contains(d)));
}

// Renames with the flags the model has (RenameFlags) and a refusal by
// renameat2 (RenameCanRefuse, P6-S1): a RENAME_NOREPLACE onto a name
// (EEXIST) and onto none, a RENAME_EXCHANGE of two names and one with a
// name that is not there (ENOENT, before phase 1), and a rename from a
// caller who may not write the directory (EACCES).
TEST_F(DirCacheFSTest, RenameFlagsAndRefusalsMatchTheModel) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/a"));
  WriteFile(Path("d/b"));
  WriteFile(Path("d/c"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_THAT(ListAndProbe(ctx_, d), IsOk());

  StartTrace();
  EXPECT_EQ(Rename2(d, "a", d, "b", RENAME_NOREPLACE).error, -EEXIST);
  EXPECT_EQ(Rename2(d, "a", d, "e", RENAME_NOREPLACE).error, 0);
  EXPECT_EQ(Rename2(d, "e", d, "b", RENAME_EXCHANGE).error, 0);
  EXPECT_EQ(Rename2(d, "b", d, "x", RENAME_EXCHANGE).error, -ENOENT);
  EXPECT_EQ(Rename2(d, "c", d, "b", 0, 1000, 1000).error, -EACCES);
  EXPECT_THAT(List(d, true),
              IsOkAndHolds(UnorderedElementsAre(".", "..", "b", "c", "e")));
}

// RENAME_WHITEOUT (followups row F321; the model's `whiteout` flag): the
// source name holds the backing's whiteout, not "missing", and the
// destination holds the source object.
TEST_F(DirCacheFSTest, AWhiteoutRenameLeavesTheWhiteoutAtTheOldName) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/a"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_OK_AND_ASSIGN(InodeId a, Id("a", d));

  EXPECT_EQ(Rename2(d, "a", d, "b", RENAME_WHITEOUT).error, 0);

  // The old name is unknown, as the model's WhiteoutEntry leaves it (phase 3
  // cannot know the object the backing put there), and the backing holds the
  // whiteout, a character device 0/0, not `a`.
  EXPECT_EQ(Cached(d, "a").first, LookupResult::Kind::kUnknown);
  ASSERT_OK_AND_ASSIGN(
      struct stat whiteout_stat,
      BackingFstatat(DirFd::Cwd(), Path("d/a"), AT_SYMLINK_NOFOLLOW));
  EXPECT_EQ(whiteout_stat.st_mode & S_IFMT, static_cast<mode_t>(S_IFCHR));
  EXPECT_EQ(whiteout_stat.st_rdev, 0U);

  EXPECT_EQ(Cached(d, "b"),
            std::make_pair(LookupResult::Kind::kFound, InoOf(Path("d/b"))));
  ASSERT_OK_AND_ASSIGN(InodeId b, Id("b", d));
  EXPECT_EQ(b, a);
  ASSERT_OK_AND_ASSIGN(InodeId whiteout, Id("a", d));
  EXPECT_NE(whiteout, a);
}

// The same onto a file that has another link: the old name does not get the
// object that the new one held, which only an exchange gives it.
TEST_F(DirCacheFSTest, AWhiteoutRenameOntoALinkedFileLeavesNoneAtTheOldName) {
  WriteFile(Path("a"));
  WriteFile(Path("b"));
  ASSERT_THAT(
      BackingLinkat(DirFd::Cwd(), Path("b"), DirFd::Cwd(), Path("c"), 0),
      IsOk());
  Start();
  ASSERT_THAT(Id("a"), IsOk());
  ASSERT_THAT(Id("b"), IsOk());
  EXPECT_EQ(Rename2(kRootInode, "a", kRootInode, "b", RENAME_WHITEOUT).error,
            0);
  EXPECT_EQ(Cached(kRootInode, "a").first, LookupResult::Kind::kUnknown);
}

// A rename of a source that is not there is ENOENT (the model's
// RenameErrorAtomic, the missing-source check of
// DirCacheFS::Rename), before phase 1: the source's
// negative dentry is recorded, the destination's is untouched, and the
// check reads nothing from the backing through the cache.
TEST_F(DirCacheFSTest, ARenameOfAMissingSourceIsNoent) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/b"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_THAT(ListAndProbe(ctx_, d), IsOk());

  StartTrace();
  EXPECT_EQ(Rename(d, "missing", d, "b").error, -ENOENT);
  counter_.Reset();
  EXPECT_THAT(LookupOrPopulate(ctx_, request_, d, "missing"), IsOk());
  EXPECT_THAT(Id("b", d), IsOk());
  EXPECT_EQ(Cached(d, "missing").first, LookupResult::Kind::kNegative);
  EXPECT_EQ(Cached(d, "b"),
            std::make_pair(LookupResult::Kind::kFound, InoOf(Path("d/b"))));
  EXPECT_EQ(counter_.counts().backing_calls, 0);
}

// A RENAME_EXCHANGE with no destination is ENOENT (the model's
// RenameErrorAtomic, the exchange check of
// DirCacheFS::Rename), before phase 1: the source's
// dentry is untouched, the destination's negative dentry is recorded, and
// the check reads nothing from the backing through the cache.
TEST_F(DirCacheFSTest, AnExchangeWithAMissingDestinationIsNoent) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/a"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_THAT(ListAndProbe(ctx_, d), IsOk());

  StartTrace();
  EXPECT_EQ(Rename2(d, "a", d, "missing", RENAME_EXCHANGE).error, -ENOENT);
  counter_.Reset();
  EXPECT_THAT(Id("a", d), IsOk());
  EXPECT_THAT(LookupOrPopulate(ctx_, request_, d, "missing"), IsOk());
  EXPECT_EQ(Cached(d, "a"),
            std::make_pair(LookupResult::Kind::kFound, InoOf(Path("d/a"))));
  EXPECT_EQ(Cached(d, "missing").first, LookupResult::Kind::kNegative);
  EXPECT_EQ(counter_.counts().backing_calls, 0);
}

// A rename the backing refuses (EACCES, a caller who may not write the
// directory) is returned unchanged (the model's RenameErrorAtomic with
// RenameCanRefuse on), after a best-effort re-resolve
// (DirCacheFS::ReresolveAfterFailure) that restores both names: the cache's
// entries for both equal the backing's, and the check reads nothing from the
// backing through the cache.
TEST_F(DirCacheFSTest, ARefusedRenameReresolvesBothNames) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/b"));
  WriteFile(Path("d/c"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_THAT(ListAndProbe(ctx_, d), IsOk());
  ASSERT_THAT(Id("c", d), IsOk());

  StartTrace();
  EXPECT_EQ(Rename2(d, "c", d, "b", 0, 1000, 1000).error, -EACCES);
  counter_.Reset();
  EXPECT_THAT(Id("c", d), IsOk());
  EXPECT_THAT(Id("b", d), IsOk());
  EXPECT_EQ(Cached(d, "c"),
            std::make_pair(LookupResult::Kind::kFound, InoOf(Path("d/c"))));
  EXPECT_EQ(Cached(d, "b"),
            std::make_pair(LookupResult::Kind::kFound, InoOf(Path("d/b"))));
  EXPECT_EQ(counter_.counts().backing_calls, 0);
}

// The errno of each failed backing call of the mutating operations is the
// backing's own: the night's mutation run replied a failed unlink as success,
// and no unit test said so (row F3091). The errnos asked for elsewhere in this
// file are not asked for again, nor those of the requests that change names,
// which are proved (tools/parser_proof/proof_only/harness_remove_child.cc,
// harness_rename.cc, harness_link.cc, harness_make.cc).
class FailedBackingCallTest : public DirCacheFSTest {
 protected:
  // The directory "d" (0755), holding the file "f" (0644) and the empty
  // directory "e", as the cache knows them.
  void SetUp() override {
    DirCacheFSTest::SetUp();
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), kDirectoryMode),
                IsOk());
    WriteFile(Path("d/f"));
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d/e"), kDirectoryMode),
                IsOk());
    Start();
    ASSERT_OK_AND_ASSIGN(d_, Id("d"));
    for (std::string_view name : {"f", "e"}) {
      ASSERT_THAT(Id(name, d_), IsOk());
    }
  }

  // The request of a caller who is not the owner and may not write d.
  static constexpr uid_t kStranger = 1000;
  static constexpr mode_t kDirectoryMode = 0755;

  Reply SendTo(uint32_t opcode, InodeId id, std::string_view body,
               uid_t uid = 0, gid_t gid = 0) {
    return Send(opcode, static_cast<uint64_t>(id), body, uid, gid);
  }

  InodeId d_ = 0;
};

TEST_F(FailedBackingCallTest, ASetattrTheBackingRefusesRepliesItsErrno) {
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f", d_));
  struct fuse_setattr_in chown = {};
  chown.valid = FATTR_UID;
  chown.uid = kStranger;
  std::string chown_body;
  AppendBytes(chown_body, chown);
  EXPECT_EQ(SendTo(FUSE_SETATTR, f, chown_body, kStranger, kStranger).error,
            -EPERM);
  // A size of a directory (the kernel sends none; the backing says EISDIR).
  ASSERT_OK_AND_ASSIGN(InodeId e, Id("e", d_));
  struct fuse_setattr_in resize = {};
  resize.valid = FATTR_SIZE;
  std::string resize_body;
  AppendBytes(resize_body, resize);
  EXPECT_EQ(SendTo(FUSE_SETATTR, e, resize_body).error, -EISDIR);
}

// A getattr and a readdirplus of directories whose attributes are unknown
// (left so by the setup): each refreshes them (its statx, then a fill).
TEST_F(DirCacheFSTest, UnknownAttributesAreRefreshed) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d1"), 0755), IsOk());
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d2"), 0755), IsOk());
  WriteFile(Path("d2/a"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d1, Id("d1"));
  ASSERT_OK_AND_ASSIGN(InodeId d2, Id("d2"));
  ASSERT_THAT(ListAndProbe(ctx_, d2), IsOk());
  ASSERT_THAT(MarkAttrsUnknown(ctx_, d1), IsOk());
  ASSERT_THAT(MarkAttrsUnknown(ctx_, d2), IsOk());

  StartTrace();
  struct fuse_getattr_in getattr = {};
  std::string body;
  AppendBytes(body, getattr);
  EXPECT_EQ(Send(FUSE_GETATTR, static_cast<uint64_t>(d1), body).error, 0);
  EXPECT_THAT(List(d2, true),
              IsOkAndHolds(UnorderedElementsAre(".", "..", "a")));
  for (InodeId id : {d1, d2}) {
    ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, id));
    EXPECT_TRUE(attr.valid);
  }
}

// --- Scenarios for trace validation's fault builds ------------------------
//
// Requests with no expectations of their own: a fault build
// (dcfs/BUILD.bazel's DIR_CACHE_FS_FAULTS) breaks what they do, and only
// trace validation is to notice. The normal build validates their traces
// with the others.

// An unlink of a cached name in the root.
TEST_F(DirCacheFSTest, TraceScenarioUnlink) {
  WriteFile(Path("a"));
  WriteFile(Path("b"));
  Start();
  ASSERT_THAT(ListAndProbe(ctx_, kRootInode), IsOk());

  StartTrace();
  Unlink(kRootInode, "a");
}

// A rename of a cached name over another in the root.
TEST_F(DirCacheFSTest, TraceScenarioRename) {
  WriteFile(Path("a"));
  WriteFile(Path("b"));
  Start();
  ASSERT_THAT(ListAndProbe(ctx_, kRootInode), IsOk());

  StartTrace();
  Rename(kRootInode, "a", kRootInode, "b");
}

// A mkdir in the root during a sync point's syncfs (as
// MkdirDuringASyncPointKeepsItsDirtyRows, without its expectations).
TEST_F(DirCacheFSTest, TraceScenarioMkdirDuringSync) {
  scheme_ = SyncScheme::kEachObjectAndAsk;  // A program's sync clears the rows.
  Start();
  StartTrace();
  Mkdir(kRootInode, "first");
  SyncfsHook() = [&] { Mkdir(kRootInode, "new"); };
  EXPECT_THAT(SyncWhole(ctx_), IsOk());
}

// A mkdir in a directory whose listing is complete. Phase 1 marks the new
// name unknown, and the trace shows it. Trace validation's fault-injection
// test (//dcfs:trace_fault_skip_mark_unknown_test) runs this test alone in a
// build whose phase 1 skips that write (testonly/skip_mark_unknown.cc), and
// requires validation to reject its trace at that phase 1.
TEST_F(DirCacheFSTest, CreateMarksItsNameUnknown) {
  WriteFile(Path("a"));
  Start();
  ASSERT_THAT(ListAndProbe(ctx_, kRootInode), IsOk());
  ASSERT_THAT(IsDirComplete(ctx_, kRootInode), IsOkAndHolds(true));

  StartTrace();
  EXPECT_EQ(Mkdir(kRootInode, "new").first.error, 0);
  EXPECT_EQ(Cached(kRootInode, "new").first, LookupResult::Kind::kFound);
}

// --- copy_file_range, ioctls, O_TMPFILE (step 23.4) -----------------------

// For trace validation against the revalidation model (formal/reval.tla):
// a chmod through dcfs of a file open for writing, chattr +a through dcfs,
// a chmod the backing filesystem refuses (the file is append-only), the
// writable opens the flag decides, chattr -a and a chmod again.
TEST_F(DirCacheFSTest, ChmodAndChattrOfAnOpenFileMatchTheRevalModel) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  StartTrace();
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  EXPECT_EQ(Chmod(f, 0600).error, 0);
  Reply get = Ioctl(f, FS_IOC_GETFLAGS, "", sizeof(int));
  ASSERT_EQ(get.error, 0);
  int flags = 0;
  ReadBytes(get.payload, flags, sizeof(struct fuse_ioctl_out));
  auto as_bytes = [](const int &v) {
    return std::string(reinterpret_cast<const char *>(&v), sizeof(v));
  };
  const int append_only = flags | FS_APPEND_FL;
  ASSERT_EQ(Ioctl(f, FS_IOC_SETFLAGS, as_bytes(append_only), 0).error, 0);
  EXPECT_EQ(Chmod(f, 0644).error, -EPERM);
  EXPECT_EQ(Open(f, O_WRONLY).first.error, -EPERM);
  auto [app, app_fh] = Open(f, O_WRONLY | O_APPEND);
  EXPECT_EQ(app.error, 0);
  ASSERT_EQ(Ioctl(f, FS_IOC_SETFLAGS, as_bytes(flags), 0).error, 0);
  EXPECT_EQ(Chmod(f, 0644).error, 0);
  for (uint64_t h : {fh, app_fh}) {
    if (h != 0) {
      EXPECT_EQ(Release(f, h).error, 0);
    }
  }
}

// For trace validation against the revalidation model (formal/reval.tla):
// a flag change the backing filesystem refuses (FS_IOC_FSSETXATTR of a
// project id, which an ext4 without the project feature answers with
// EOPNOTSUPP, changing nothing), and the append-only flag set and cleared
// through FS_IOC_FSSETXATTR, with the writable opens it decides in between.
TEST_F(DirCacheFSTest, RefusedAndFsxattrFlagChangesMatchTheRevalModel) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  StartTrace();
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  Reply getx = Ioctl(f, FS_IOC_FSGETXATTR, "", sizeof(struct fsxattr));
  ASSERT_EQ(getx.error, 0);
  struct fsxattr fsx{};
  ReadBytes(getx.payload, fsx, sizeof(struct fuse_ioctl_out));
  auto as_bytes = [](const struct fsxattr &v) {
    return std::string(reinterpret_cast<const char *>(&v), sizeof(v));
  };
  struct fsxattr project = fsx;
  ++project.fsx_projid;
  EXPECT_EQ(Ioctl(f, FS_IOC_FSSETXATTR, as_bytes(project), 0).error,
            -EOPNOTSUPP);
  struct fsxattr append_only = fsx;
  append_only.fsx_xflags |= FS_XFLAG_APPEND;
  ASSERT_EQ(Ioctl(f, FS_IOC_FSSETXATTR, as_bytes(append_only), 0).error, 0);
  EXPECT_EQ(Open(f, O_WRONLY).first.error, -EPERM);
  auto [app, app_fh] = Open(f, O_WRONLY | O_APPEND);
  EXPECT_EQ(app.error, 0);
  ASSERT_EQ(Ioctl(f, FS_IOC_FSSETXATTR, as_bytes(fsx), 0).error, 0);
  auto [rw, rw_fh] = Open(f, O_WRONLY);
  EXPECT_EQ(rw.error, 0);
  for (uint64_t h : {fh, app_fh, rw_fh}) {
    if (h != 0) {
      EXPECT_EQ(Release(f, h).error, 0);
    }
  }
}

// An unnamed file (O_TMPFILE) has a row but no name; linking it into a
// name is, to the directory, a create (the model's "linkcreate", which
// trace validation checks here: the second link is EEXIST).
TEST_F(DirCacheFSTest, TmpfileLinkedIntoANameIsACreate) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/taken"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_THAT(ListAndProbe(ctx_, d), IsOk());
  StartTrace();
  Created tmp = Tmpfile(d, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_TRUE(fs_->IsUnnamedTmpfile(tmp.id));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, tmp.id));
  EXPECT_FALSE(attr.valid);  // Open for writing, and nlink 0.
  EXPECT_THAT(Dirty(), Contains(tmp.id));
  EXPECT_THAT(List(d, true),
              IsOkAndHolds(UnorderedElementsAre(".", "..", "taken")));

  EXPECT_EQ(Link(tmp.id, d, "taken").error, -EEXIST);
  EXPECT_TRUE(fs_->IsUnnamedTmpfile(tmp.id));
  EXPECT_EQ(Link(tmp.id, d, "named").error, 0);
  EXPECT_FALSE(fs_->IsUnnamedTmpfile(tmp.id));
  ASSERT_OK_AND_ASSIGN(attr, GetAttr(ctx_, tmp.id));
  EXPECT_EQ(Cached(d, "named"),
            std::make_pair(LookupResult::Kind::kFound, attr.backing_ino));
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);
  ASSERT_OK_AND_ASSIGN(attr, GetAttr(ctx_, tmp.id));
  // Kept unknown until the last FORGET, and read from the backing.
  EXPECT_FALSE(attr.valid);
  EXPECT_EQ(Getattr(tmp.id).second.nlink, 1u);
  EXPECT_EQ(InoOf(Path("d/named")), attr.backing_ino);
}

// What a create reads of the object it made is recorded with its row: a
// symlink's target, and that an unnamed file has no xattr dcfs has not seen.
TEST_F(DirCacheFSTest, ACreateRecordsTheTargetAndTheXattrsOfWhatItMade) {
  Start();
  ASSERT_EQ(
      Send(FUSE_SYMLINK, kRootInode, NameBody("link") + NameBody("t")).error,
      0);
  ASSERT_OK_AND_ASSIGN(LookupResult link,
                       CachedLookup(ctx_, kRootInode, "link"));
  EXPECT_THAT(CachedReadlink(ctx_, link.id), IsOkAndHolds("t"));
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_THAT(GetXattr(ctx_, tmp.id, "user.x").status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound))
      << "known to be absent";
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);
}

// One never linked: its last release retires its row (nlink 0), and the
// kernel's reference keeps it readable until the last FORGET.
TEST_F(DirCacheFSTest, TmpfileNeverLinkedLeavesNoRow) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_WRONLY | O_EXCL);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);
  EXPECT_THAT(GetAttr(ctx_, tmp.id).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
  EXPECT_FALSE(fs_->IsUnnamedTmpfile(tmp.id));
  auto [getattr, attr] = Getattr(tmp.id);
  ASSERT_EQ(getattr.error, 0);
  EXPECT_EQ(attr.nlink, 0u);
  Forget(tmp.id, 1);
  EXPECT_EQ(Getattr(tmp.id).first.error, -ESTALE);
  EXPECT_THAT(List(kRootInode, false),
              IsOkAndHolds(UnorderedElementsAre(".", "..")));
}

// One whose attributes cannot be read was not made, for the program; and an
// open file's, that its GETATTR fails.
TEST_F(DirCacheFSTest, AnUnnamedFileThatCannotBeReadIsAFailure) {
  Start();
  StatxFailure() = EIO;
  EXPECT_EQ(Tmpfile(kRootInode, O_RDWR).reply.error, -EIO);
  EXPECT_EQ(StatxFailure(), 0) << "no statx";
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  StatxFailure() = EIO;
  EXPECT_EQ(Getattr(tmp.id).first.error, -EIO);
  EXPECT_EQ(StatxFailure(), 0) << "no statx";
  EXPECT_EQ(Getattr(tmp.id).first.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);
}

// The trace of a create that cannot be recorded (its EEXIST after a
// syscall that succeeded) ends with a "failed" cut, a step the model
// does not have, not with a reply line T_Reply would reject (the model's
// create replies success there; step 12.7b). The recorder writes to a file
// of the test's own, not the harness's traces: the trace shards allow no
// cut.
TEST_F(DirCacheFSTest, CreateThatCannotBeRecordedEndsItsTraceFailed) {
  Start();
  std::optional<std::string> tmpdir = syscalls::getenv("TEST_TMPDIR");
  if (!tmpdir.has_value()) FAIL() << "TEST_TMPDIR is not set";
  const std::string path = absl::StrCat(*tmpdir, "/create_not_recorded.trace");
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor fd,
      BackingOpenat(DirFd::Cwd(), path, O_WRONLY | O_CREAT | O_TRUNC, 0600));
  recorder_ = std::make_unique<TraceRecorder>(
      fd, "selfcheck", /*files=*/false, /*lifetimes=*/false,
      /*identities=*/false, /*directories=*/true);
  // The recorder refers to `fd`, which dies with this body: a failed
  // assertion below must not leave the fixture's recorder behind it.
  absl::Cleanup drop_recorder = [this] {
    if (recorder_ == nullptr) return;
    observers_->Remove(recorder_.get());
    recorder_.reset();
  };
  observers_->Add(recorder_.get());
  recorder_->BeginAll(ctx_);
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER no_insert BEFORE INSERT ON inodes "
                       "BEGIN SELECT RAISE(ABORT, 'cache full'); END"),
              IsOk());
  EXPECT_EQ(Mkdir(kRootInode, "newdir").first.error, -EEXIST);
  ASSERT_THAT(db_.Exec("DROP TRIGGER no_insert"), IsOk());
  observers_->Remove(recorder_.get());
  recorder_.reset();
  std::vector<std::string> root;
  for (std::string_view line :
       absl::StrSplit(ReadWholeFile(path), '\n', absl::SkipEmpty())) {
    if (absl::StartsWith(
            line, absl::StrCat("DCFS-TRACE selfcheck ", kRootInode, " "))) {
      root.emplace_back(line);
    }
  }
  ASSERT_FALSE(root.empty());
  EXPECT_THAT(root.back(),
              AllOf(HasSubstr("\"ev\":\"cut\""),
                    HasSubstr("failed: a create whose object could not be "
                              "recorded")));
  EXPECT_THAT(root, Not(Contains(HasSubstr("\"ev\":\"reply\""))));
  EXPECT_THAT(root, Not(Contains(HasSubstr("\"ev\":\"unexplained\""))));
}

// Unlinks `path` when the request's phase-2 syscall returns: the created
// object is gone again before the probe looks at it.
class UnlinkAfterSyscall : public ProtocolEvents {
 public:
  explicit UnlinkAfterSyscall(std::string path) : path_(std::move(path)) {}
  void MutationSyscall(Context &, const absl::Status &status) override {
    if (status.ok()) {
      unlinked = BackingUnlinkat(DirFd::Cwd(), path_, 0).ok();
    }
  }
  void NewChildProbed(Context &, Ino, std::string_view,
                      const NameProbe &probe) override {
    probes.push_back(probe.kind);
  }
  bool unlinked = false;
  std::vector<NameProbe::Kind> probes;

 private:
  std::string path_;
};

// A create whose probe finds the name gone (ENOENT before any statx saw the
// object) replies the probe's own error: EEXIST would not be true.
TEST_F(DirCacheFSTest, CreateWhoseObjectIsGoneRepliesEnoent) {
  Start();
  UnlinkAfterSyscall remover(Path("fifo"));
  observers_->Add(&remover);
  const int error = Send(FUSE_MKNOD, kRootInode, MknodBody("fifo")).error;
  observers_->Remove(&remover);
  ASSERT_TRUE(remover.unlinked);
  EXPECT_EQ(error, -ENOENT);
  EXPECT_THAT(remover.probes, ElementsAre(NameProbe::Kind::kAbsent))
      << "the model's CreateProbe found nothing";
}

// What each lookup's probe found, as ResolveProbed reports it to the trace
// model (formal/Trace.tla's ResolveProbe).
class ProbesSeen : public ProtocolEvents {
 public:
  void ResolveProbed(Context & /*ctx*/, Ino /*parent*/, std::string_view name,
                     const NameProbe &probe) override {
    probes.emplace_back(std::string(name), probe.kind);
  }
  std::vector<std::pair<std::string, NameProbe::Kind>> probes;
};

// A lookup's probe reports the name present, absent (ENOENT) or refused (a
// subvolume boundary), each as what it found.
TEST_F(DirCacheFSTest, ALookupReportsWhatItsProbeFound) {
  WriteFile(Path("f"));
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("mp"), 0755), IsOk());
  Start();
  FakeSubvolume("mp");
  // A complete listing, whose unknown names are resolved one by one.
  ASSERT_THAT(List(kRootInode, false), IsOk());
  ASSERT_THAT(MarkUnknown(ctx_, kRootInode,
                          std::vector<std::string>{"f", "missing", "mp"}),
              IsOk());
  ProbesSeen seen;
  observers_->Add(&seen);
  EXPECT_EQ(Lookup(kRootInode, "f").first.error, 0);
  EXPECT_EQ(Lookup(kRootInode, "missing").first.error, 0);
  EXPECT_EQ(Lookup(kRootInode, "mp").first.error, 0);
  observers_->Remove(&seen);
  EXPECT_THAT(seen.probes,
              ElementsAre(::testing::Pair("f", NameProbe::Kind::kPresent),
                          ::testing::Pair("missing", NameProbe::Kind::kAbsent),
                          ::testing::Pair("mp", NameProbe::Kind::kRefused)));
}

// A lookup whose directory's listing cannot be recorded is answered from the
// listing itself, caching nothing: the name is found, or is not there.
TEST_F(DirCacheFSTest, ALookupWhoseListingCannotBeRecordedIsAnsweredFromIt) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  for (auto [name, found] : {std::pair(std::string_view("f"), true),
                             std::pair(std::string_view("none"), false)}) {
    SCOPED_TRACE(name);
    MutateWhilePopulating mutate;
    observers_->Add(&mutate);
    auto [reply, entry] = Lookup(d, name);
    observers_->Remove(&mutate);
    ASSERT_EQ(reply.error, 0);
    EXPECT_EQ(entry.nodeid != 0, found) << "0: a negative entry";
    EXPECT_THAT(ChildrenComplete(ctx_, d), IsOkAndHolds(false));
  }
}

// A name resolved while its directory changed is not recorded: that it is not
// there is answered all the same, but a boundary's stub needs its row.
TEST_F(DirCacheFSTest, ANameResolvedDuringAChangeStaysUnknown) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("mp"), 0755), IsOk());
  Start();
  FakeSubvolume("mp");
  ASSERT_THAT(List(kRootInode, false), IsOk());
  std::vector<std::string> names = {"missing", "mp"};
  ASSERT_THAT(MarkUnknown(ctx_, kRootInode, names), IsOk());
  MutateAfterTheProbe mutate;
  observers_->Add(&mutate);
  auto [missing, entry] = Lookup(kRootInode, "missing");
  Reply boundary = Lookup(kRootInode, "mp").first;
  observers_->Remove(&mutate);
  EXPECT_EQ(missing.error, 0);
  EXPECT_EQ(entry.nodeid, 0u) << "a negative entry";
  EXPECT_EQ(boundary.error, -EAGAIN);
  for (const std::string &name : names) {
    EXPECT_EQ(Cached(kRootInode, name).first, LookupResult::Kind::kUnknown)
        << name;
  }
}

// Changes of a file open for writing whose phase 1 cannot forget
// security.capability (the cache refuses the write; the writable open
// left it unknown, so each forgets it): a fallocate, a copy_file_range
// into it, dcfs's own write (the declined path) and a SETATTR of its size
// and access time (BeginAtimeSet) each fail before the backing syscall
// with the cache's error (a constraint's ABORT is FAILED_PRECONDITION,
// EBUSY), which leaves the backing file as it was.
TEST_F(DirCacheFSTest, AChangeWhosePhase1CannotForgetTheCapabilityFails) {
  WriteFile(Path("f"), "data");
  WriteFile(Path("g"), "more");
  Start();
  // chosen: two pages to allocate; an access time of 1,000,000 s.
  constexpr off_t kAllocated = 8192;
  constexpr uint64_t kAtimeSeconds = 1000000;
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_OK_AND_ASSIGN(InodeId g, Id("g"));
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  auto [in, in_fh] = Open(g, O_RDONLY);
  ASSERT_EQ(in.error, 0);
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER no_unknown BEFORE INSERT ON "
                       "xattrs WHEN NEW.state = 'unknown' "
                       "BEGIN SELECT RAISE(ABORT, 'cache full'); END"),
              IsOk());
  EXPECT_EQ(Fallocate(f, fh, 0, 0, kAllocated).error, -EBUSY);
  EXPECT_EQ(CopyFileRange(g, in_fh, f, fh, 4), -EBUSY);
  EXPECT_EQ(Write(f, fh, "x", 8).error, -EBUSY);
  struct fuse_setattr_in set = {};
  set.valid = FATTR_SIZE | FATTR_ATIME;
  set.size = 1;
  set.atime = kAtimeSeconds;
  std::string body;
  AppendBytes(body, set);
  EXPECT_EQ(Send(FUSE_SETATTR, static_cast<uint64_t>(f), body).error, -EBUSY);
  ASSERT_THAT(db_.Exec("DROP TRIGGER no_unknown"), IsOk());
  EXPECT_EQ(ReadWholeFile(Path("f")), "data");
  EXPECT_EQ(Release(g, in_fh).error, 0);
  EXPECT_EQ(Release(f, fh).error, 0);
}

// A create whose reply cannot refresh the new file's attributes (its last
// statx fails) is replied as done, from the row's last attributes
// (EntryAfterPhase2), not failed.
TEST_F(DirCacheFSTest, CreateWhoseRefreshFailsIsRepliedFromTheRow) {
  Start();
  int calls = 0;
  auto count = std::make_shared<absl::AnyInvocable<void()>>();
  *count = [&, count] {
    ++calls;
    StatxHook() = [count] { (*count)(); };
  };
  StatxHook() = [count] { (*count)(); };
  ASSERT_EQ(Create(kRootInode, "w1", O_RDWR).reply.error, 0);
  StatxHook() = {};
  ASSERT_GT(calls, 0);
  int seen = 0;
  auto fail_last = std::make_shared<absl::AnyInvocable<void()>>();
  *fail_last = [&, fail_last] {
    if (++seen == calls) {
      StatxFailure() = EIO;
    } else {
      StatxHook() = [fail_last] { (*fail_last)(); };
    }
  };
  StatxHook() = [fail_last] { (*fail_last)(); };
  EXPECT_EQ(Create(kRootInode, "w2", O_RDWR).reply.error, 0);
  EXPECT_EQ(seen, calls);
  StatxHook() = {};
}

// --- ESTALE from open_by_handle_at (step 11.3b) ------------------------------
//
// xfs and btrfs answer ESTALE also for an inode the device cannot read. dcfs
// asks the parent by name: the same inode still there (or a failed check)
// is EIO with the row kept and unknown; only a positive absence forgets it.

TEST_F(DirCacheFSTest, EstaleWithTheNameStillThereRepliesEio) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_THAT(MarkAttrsUnknown(ctx_, f), IsOk());
  OpenByHandleFailures() = {ESTALE};
  EXPECT_EQ(Getattr(f).first.error, -EIO);
  ExpectKeptUnknown(ctx_, f, kRootInode, "f");
  EXPECT_EQ(Getattr(f).first.error, 0);  // The device reads again.
}

// An NFS client says ESTALE of a file that its server does not find for a
// moment, and the kernel makes a call by path once more then, not after EIO.
// The row stays as above, and what the program asked for is done at once.
TEST_F(DirCacheFSTest, OnNfsEstaleWithTheNameStillThereIsPassedOn) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ctx_.filesystem.passes_on_a_stale_handle = true;
  ASSERT_THAT(MarkAttrsUnknown(ctx_, f), IsOk());
  OpenByHandleFailures() = {ESTALE};
  EXPECT_EQ(Getattr(f).first.error, -ESTALE);
  ExpectKeptUnknown(ctx_, f, kRootInode, "f");
  EXPECT_EQ(Getattr(f).first.error, 0);

  OpenByHandleFailures() = {ESTALE};
  EXPECT_EQ(Chmod(f, 0600).error, -ESTALE);
  EXPECT_EQ(Chmod(f, 0600).error, 0);

  // Any other error is as elsewhere.
  ASSERT_THAT(MarkAttrsUnknown(ctx_, f), IsOk());
  OpenByHandleFailures() = {EIO};
  EXPECT_EQ(Getattr(f).first.error, -EIO);
}

// The directory of a new name too, whose make the kernel then sends again.
TEST_F(DirCacheFSTest, OnNfsAMakeInAStaleDirectoryIsMadeWhenAskedAgain) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0700), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ctx_.filesystem.passes_on_a_stale_handle = true;
  OpenByHandleFailures() = {ESTALE};
  EXPECT_EQ(Mkdir(d, "new").first.error, -ESTALE);
  EXPECT_EQ(Mkdir(d, "new").first.error, 0);
}

// And a link's, though the directory cannot be looked at either, after which a
// program is told of the error by the second asking (AskedAgain).
TEST_F(DirCacheFSTest, OnNfsALinkOfAStaleFileIsMadeWhenAskedAgain) {
  WriteFile(Path("f"));
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0700), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ctx_.filesystem.passes_on_a_stale_handle = true;
  OpenByHandleFailures() = {ESTALE, EIO, EIO, EIO, EIO};
  EXPECT_EQ(Link(f, d, "g").error, -ESTALE);
  OpenByHandleFailures().clear();
  EXPECT_EQ(Link(f, d, "g").error, 0);
}

TEST_F(DirCacheFSTest, EstaleWithTheNameCheckFailingRepliesEio) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_THAT(MarkAttrsUnknown(ctx_, f), IsOk());
  OpenByHandleFailures() = {ESTALE};
  NameToHandleFailure() = EIO;  // The name check's handle read.
  EXPECT_EQ(Getattr(f).first.error, -EIO);
  ExpectKeptUnknown(ctx_, f, kRootInode, "f");
}

TEST_F(DirCacheFSTest, EstaleWithTheNameGoneForgetsTheRow) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("f"), 0), IsOk());
  OpenByHandleFailures() = {ESTALE};
  EXPECT_EQ(Chmod(f, 0600).error, -ESTALE);
  EXPECT_THAT(GetAttr(ctx_, f).status(), StatusIs(absl::StatusCode::kNotFound));
}

TEST_F(DirCacheFSTest, EstaleWithTheNameReplacedForgetsTheRow) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_THAT(
      BackingRenameat2(DirFd::Cwd(), Path("f"), DirFd::Cwd(), Path("g"), 0),
      IsOk());
  WriteFile(Path("f"));  // Another object under the name.
  OpenByHandleFailures() = {ESTALE};
  EXPECT_EQ(Chmod(f, 0600).error, -ESTALE);
  EXPECT_THAT(GetAttr(ctx_, f).status(), StatusIs(absl::StatusCode::kNotFound));
}

// The same ESTALE for the object itself is confirmed the same way: its name
// still holds it: EIO, and the row is kept.
TEST_F(DirCacheFSTest, AStaleStatxWithTheNameStillThereRepliesEio) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_THAT(MarkAttrsUnknown(ctx_, f), IsOk());
  StatxFailure() = ESTALE;
  EXPECT_EQ(Getattr(f).first.error, -EIO);
  ExpectKeptUnknown(ctx_, f, kRootInode, "f");
  EXPECT_EQ(Getattr(f).first.error, 0);
}

// And a name that is gone forgets the row, as after an ESTALE of the open.
TEST_F(DirCacheFSTest, AStaleStatxWithTheNameGoneForgetsTheRow) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_THAT(MarkAttrsUnknown(ctx_, f), IsOk());
  ASSERT_THAT(
      BackingRenameat2(DirFd::Cwd(), Path("f"), DirFd::Cwd(), Path("g"), 0),
      IsOk());
  StatxFailure() = ESTALE;
  EXPECT_EQ(Getattr(f).first.error, -ESTALE);
  EXPECT_THAT(GetAttr(ctx_, f).status(), StatusIs(absl::StatusCode::kNotFound));
}

// No name at all: nothing says that the object is gone (a crash's recovery
// drops the names of live ones), whichever call says ESTALE: that is the reply,
// as whoever asks has its handle or a descriptor. The row is kept, its
// attributes unknown, and the next request finds the object.
TEST_F(DirCacheFSTest, EstaleWithNoNameKeepsTheRow) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_THAT(db_.Exec("DELETE FROM dentries WHERE name = CAST('f' AS BLOB)"),
              IsOk());
  for (bool open : {true, false}) {
    ASSERT_THAT(MarkAttrsUnknown(ctx_, f), IsOk());
    if (open) {
      OpenByHandleFailures() = {ESTALE};
    } else {
      StatxFailure() = ESTALE;
    }
    EXPECT_EQ(Getattr(f).first.error, -ESTALE) << open;
    EXPECT_THAT(GetAttr(ctx_, f),
                IsOkAndHolds(testing::Field(&CachedAttr::valid, false)))
        << open;
    EXPECT_EQ(Getattr(f).first.error, 0) << open;
  }
}

// An ESTALE of the root's own open says nothing of what the root holds, nor
// of the root, whose row never goes: EIO for both.
TEST_F(DirCacheFSTest, AStaleRootRepliesEio) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_THAT(MarkAttrsUnknown(ctx_, f), IsOk());
  OpenByHandleFailures() = {ESTALE};
  RootOpenFailure() = ESTALE;
  EXPECT_EQ(Getattr(f).first.error, -EIO);
  EXPECT_EQ(RootOpenFailure(), 0) << "the root was not opened";
  ExpectKeptUnknown(ctx_, f, kRootInode, "f");
  ASSERT_THAT(MarkAttrsUnknown(ctx_, kRootInode), IsOk());
  RootOpenFailure() = ESTALE;
  EXPECT_EQ(Getattr(kRootInode).first.error, -EIO);
  EXPECT_EQ(RootOpenFailure(), 0) << "the root was not opened";
  EXPECT_THAT(GetAttr(ctx_, kRootInode), IsOk());
}

// An ESTALE of the generation's ioctl, where that is asked, is one of the
// handle's as well.
TEST_F(DirCacheFSTest, EstaleOfTheGenerationKeepsTheRow) {
  WriteFile(Path("f"));
  counted_nodeids_ = true;
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_THAT(MarkAttrsUnknown(ctx_, f), IsOk());
  FsIoctl() = {.enabled = true, .cmd = FS_IOC_GETVERSION, .err = ESTALE};
  EXPECT_EQ(Getattr(f).first.error, -EIO);
  EXPECT_GE(FsIoctl().calls, 1);
  FsIoctl() = {};
  ExpectKeptUnknown(ctx_, f, kRootInode, "f");
}

// Whether an object is on the source as its row has it: only with its inode
// number and its change time, and not once it is gone; what cannot be asked is
// an error, no answer.
TEST_F(DirCacheFSTest, AnObjectIsUnchangedByItsNumberAndChangeTime) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  ASSERT_OK_AND_ASSIGN(
      AttrAndHandle row,
      GetAttrAndHandle(ctx_, static_cast<InodeId>(entry.nodeid)));
  if (!row.attr.times.has_value()) FAIL() << "the row has no times";
  CachedObject as_it_is = {.handle = row.handle,
                           .ino = row.attr.backing_ino,
                           .ctime = row.attr.times->ctime};
  ASSERT_OK_AND_ASSIGN(FileDescriptor source, OpenSource());
  EXPECT_THAT(LookAtObject(ctx_, request_, source, as_it_is),
              IsOkAndHolds(ObjectNow::kUnchanged));
  CachedObject object = as_it_is;
  object.ino += 1;
  EXPECT_THAT(LookAtObject(ctx_, request_, source, object),
              IsOkAndHolds(ObjectNow::kChanged));
  object = as_it_is;
  object.ctime += absl::Nanoseconds(1);
  EXPECT_THAT(LookAtObject(ctx_, request_, source, object),
              IsOkAndHolds(ObjectNow::kChanged));
  // No change time, or one that the filesystem made up.
  NotATime().ctime = true;
  EXPECT_THAT(LookAtObject(ctx_, request_, source, as_it_is),
              IsOkAndHolds(ObjectNow::kNoAnswer));
  NotATime() = {.ctime_in_second_0 = true};
  EXPECT_THAT(LookAtObject(ctx_, request_, source, as_it_is),
              IsOkAndHolds(ObjectNow::kNoAnswer));
  ASSERT_OK_AND_ASSIGN(RootIdentity root, ProbeRoot(ctx_, request_, source));
  EXPECT_EQ(root.ctime, std::nullopt);
  NotATime() = {};
  // The client's inode opens, and the server does not know it.
  StatxFailure() = ESTALE;
  EXPECT_THAT(LookAtObject(ctx_, request_, source, as_it_is),
              IsOkAndHolds(ObjectNow::kNoAnswer));
  StatxFailure() = EIO;
  EXPECT_EQ(
      StatusToErrno(LookAtObject(ctx_, request_, source, as_it_is).status()),
      EIO);
  EXPECT_EQ(
      StatusToErrno(
          LookAtObject(ctx_, request_, FileDescriptor(), as_it_is).status()),
      EBADF);
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("f"), 0), IsOk());
  // The kernel's last inode of it goes with the lookup.
  Forget(static_cast<InodeId>(entry.nodeid), 1);
  EXPECT_THAT(LookAtObject(ctx_, request_, source, as_it_is),
              IsOkAndHolds(ObjectNow::kNoAnswer));
}

TEST_F(DirCacheFSTest, CopyFileRangeCopiesOnTheBackingFiles) {
  WriteFile(Path("src"));
  AppendToFile(Path("src"), "0123456789");
  WriteFile(Path("dst"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId src, Id("src"));
  ASSERT_OK_AND_ASSIGN(InodeId dst, Id("dst"));
  auto [in, in_fh] = Open(src, O_RDONLY);
  auto [out, out_fh] = Open(dst, O_WRONLY);
  ASSERT_EQ(in.error, 0);
  ASSERT_EQ(out.error, 0);
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  EXPECT_EQ(CopyFileRange(src, in_fh, dst, out_fh, 100), 10);
  EXPECT_EQ(FileSize(Path("dst")).value_or(-1), 10);
  EXPECT_THAT(Dirty(), Contains(dst));  // The copy's phase 1.
  EXPECT_EQ(Release(dst, out_fh).error, 0);
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, dst));
  // Kept unknown until the last FORGET, and read from the backing.
  EXPECT_FALSE(attr.valid);
  EXPECT_EQ(Getattr(dst).second.size, 10u);

  // A failure the backing filesystem reports is replied, and leaves the
  // attributes right: here a destination whose shared backing fd is
  // read-only (the file was immutable when it was opened).
  int flags = 0;
  ASSERT_OK_AND_ASSIGN(FileDescriptor raw_fd,
                       BackingOpenat(DirFd::Cwd(), Path("dst"), O_RDONLY));
  ASSERT_THAT(BackingIoctl<FS_IOC_GETFLAGS>(raw_fd, &flags), IsOk());
  const int immutable = flags | FS_IMMUTABLE_FL;
  ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(raw_fd, &immutable), IsOk());
  auto [ro, ro_fh] = Open(dst, O_RDONLY);
  ASSERT_EQ(ro.error, 0);
  ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(raw_fd, &flags), IsOk());
  EXPECT_EQ(CopyFileRange(src, in_fh, dst, ro_fh, 100), -EBADF);
  // That of an fallocate as well.
  EXPECT_EQ(Fallocate(dst, ro_fh, 0, 0, 100).error, -EBADF);
  EXPECT_EQ(FileSize(Path("dst")).value_or(-1), 10);
  EXPECT_EQ(Release(dst, ro_fh).error, 0);
  EXPECT_EQ(Release(src, in_fh).error, 0);
}

// On ext4 a copy is made in pieces, and a signal to its caller ends it between
// two of them, with what is copied (row F3081).
// No proof: tried in tools/parser_proof's change_copy, which proves what is
// asked of the filesystem, for two pieces at most. That the bytes arrive is the
// filesystem's, and crux has none.
TEST_F(DirCacheFSTest, ASignalEndsACopyBetweenTwoPieces) {
  constexpr int kPiece = 8 << 20;
  constexpr int kSize = kPiece + 10;
  WriteFile(Path("src"));
  ASSERT_THAT(BackingTruncate(Path("src"), kSize), IsOk());
  WriteFile(Path("dst"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId src, Id("src"));
  ASSERT_OK_AND_ASSIGN(InodeId dst, Id("dst"));
  auto [in, in_fh] = Open(src, O_RDONLY);
  auto [out, out_fh] = Open(dst, O_WRONLY);
  ASSERT_EQ(in.error, 0);
  ASSERT_EQ(out.error, 0);

  FakeInterrupts interrupts;
  ctx_.interrupts = &interrupts;
  interrupts.at = 1;
  EXPECT_EQ(CopyFileRange(src, in_fh, dst, out_fh, kSize), kPiece);
  EXPECT_THAT(FileSize(Path("dst")), IsOkAndHolds(kPiece));
  interrupts.at = 0;
  EXPECT_EQ(CopyFileRange(src, in_fh, dst, out_fh, size_t{2} * kSize), kSize);
  EXPECT_THAT(FileSize(Path("dst")), IsOkAndHolds(kSize));

  // Where a signal ends no copy, it is made whole.
  ctx_.filesystem.copy_ends_at_a_signal = false;
  interrupts.at = 1;
  EXPECT_EQ(CopyFileRange(src, in_fh, dst, out_fh, kSize), kSize);
  interrupts.at = 0;
  ctx_.filesystem.copy_ends_at_a_signal = true;

  // A piece that fails after another ends it so too.
  ASSERT_OK_AND_ASSIGN(FileDescriptor raw_fd,
                       BackingOpenat(DirFd::Cwd(), Path("dst"), O_RDONLY));
  int flags = 0;
  ASSERT_THAT(BackingIoctl<FS_IOC_GETFLAGS>(raw_fd, &flags), IsOk());
  int immutable = flags | FS_IMMUTABLE_FL;
  AtBackingCall fail("CopyFileRangeFd", [&](int n) {
    if (n != 2) return;
    EXPECT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(raw_fd, &immutable), IsOk());
  });
  observers_->Add(&fail);
  EXPECT_EQ(CopyFileRange(src, in_fh, dst, out_fh, kSize), kPiece);
  observers_->Remove(&fail);
  EXPECT_EQ(fail.count(), 2);
  ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(raw_fd, &flags), IsOk());
  ctx_.interrupts = &NoInterrupts();
  EXPECT_EQ(Release(dst, out_fh).error, 0);
  EXPECT_EQ(Release(src, in_fh).error, 0);
}

// F1442: a stop of the backing filesystem through dcfs (its FS_IOC_SHUTDOWN,
// which the probe answers: nothing is stopped), after a mkdir whose row is
// dirty; then the clean shutdown (the source reads as read-only, as a
// stopped one makes SyncfsMadeDurable fail, and the stop does not look), and
// the next start. Trace validation follows it through formal/Trace.tla's
// T_BackingStop, T_StopFlag and T_Restart.
TEST_F(DirCacheFSTest, TraceScenarioBackingStop) {
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  StartTrace();
  ASSERT_EQ(Mkdir(kRootInode, "new").first.error, 0);
  {
    auto unprobe = ProbeIoctl(static_cast<uint32_t>(kFsIocShutdown));
    FsIoctl().answer = "";
    uint32_t flag = kShutdownNologflush;
    ASSERT_EQ(IoctlResult(ShutdownIoctl(kRootInode, &flag, FUSE_IOCTL_DIR)), 0);
  }
  // The stop looks at nothing of the backing: clean (Trace.tla's StopFlag).
  // The start after the administrator's remount is over another instance
  // (a new unique mount id: RemountRestart), so it recovers. DESTROY comes
  // before the stop as the session loop's end sends it: the kernel holds no
  // nodeid at the clean restart (LifetimeTrace.tla's T_LifeRestart).
  EXPECT_EQ(Send(FUSE_DESTROY, 0, "").error, 0);
  StatvfsReadOnly() = true;
  EXPECT_THAT(EndRun(), IsOk());
  StatvfsReadOnly() = false;
  mount_id_ = kMountId + 1;
  ASSERT_THAT(Restart("boot"), IsOk());
}

// A file attribute set that succeeds drops the kernel's cached attributes of
// its inode before the reply, since the kernel keeps them after a fileattr
// set (fs/fuse/ioctl.c:fuse_fileattr_set (Linux v7.3-rc7)), and so does one the
// backing filesystem fails; a get and a refused set drop nothing. A drop that
// fails leaves the set's success alone: the backing change happened.
TEST_F(DirCacheFSTest, AFileAttributeSetDropsTheKernelsCachedAttributes) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  FakeKernelCache kernel;
  ctx_.kernel_cache = &kernel;
  absl::Cleanup restore = [this] { ctx_.kernel_cache = &NoKernelCache(); };
  auto as_bytes = [](const int &v) {
    return std::string(reinterpret_cast<const char *>(&v), sizeof(v));
  };
  Reply get = Ioctl(f, FS_IOC_GETFLAGS, "", sizeof(int));
  ASSERT_EQ(get.error, 0);
  int flags = 0;
  ReadBytes(get.payload, flags, sizeof(struct fuse_ioctl_out));
  EXPECT_THAT(kernel.dropped, IsEmpty());

  EXPECT_EQ(Ioctl(f, FS_IOC_SETFLAGS, as_bytes(flags | FS_NODUMP_FL), 0).error,
            0);
  EXPECT_THAT(kernel.dropped, ElementsAre(f));

  Reply getx = Ioctl(f, FS_IOC_FSGETXATTR, "", sizeof(struct fsxattr));
  ASSERT_EQ(getx.error, 0);
  EXPECT_EQ(Ioctl(f, FS_IOC_FSSETXATTR,
                  getx.payload.substr(sizeof(struct fuse_ioctl_out)), 0)
                .error,
            0);
  EXPECT_THAT(kernel.dropped, ElementsAre(f, f));

  EXPECT_EQ(
      Ioctl(f, FS_IOC_SETFLAGS, as_bytes(flags | FS_CASEFOLD_FL), 0).error,
      -EOPNOTSUPP);
  EXPECT_THAT(kernel.dropped, ElementsAre(f, f));
  EXPECT_NE(Ioctl(f, FS_IOC_SETFLAGS, as_bytes(-1), 0).error, 0);
  EXPECT_THAT(kernel.dropped, ElementsAre(f, f));
  // A flag that no filesystem has set (fs/ext4/ioctl.c:ext4_fileattr_set).
  EXPECT_EQ(Ioctl(f, FS_IOC_SETFLAGS, as_bytes(flags | FS_IMAGIC_FL), 0).error,
            -EOPNOTSUPP);
  EXPECT_THAT(kernel.dropped, ElementsAre(f, f, f));

  // A failed drop (EINVAL: the connection was aborted, the one cause a set's
  // handler can meet) is one ERROR saying what is known, and the reply is
  // the backing's.
  kernel.dropped.clear();
  kernel.result = ErrnoToStatus(EINVAL, "fuse_lowlevel_notify_inval_inode");
  WarningCapture capture;
  EXPECT_EQ(Ioctl(f, FS_IOC_SETFLAGS, as_bytes(flags), 0).error, 0);
  EXPECT_THAT(kernel.dropped, ElementsAre(f));
  EXPECT_THAT(capture.errors,
              ElementsAre(AllOf(
                  HasSubstr(absl::StrCat("the drop of inode ", f,
                                         "'s cached attributes failed")),
                  HasSubstr("EINVAL"),
                  HasSubstr("the kernel may keep the old attributes unless "
                            "the connection was aborted"))));
}

// --- the kernel's attributes after a change (formal/kcache.tla) ------------
//
// dcfs drops the kernel's cached attributes of every inode a change through
// it touched, after the change (the backing call, its record, its writer
// state) and before the reply: formal/README.md, "The gaps, and the proposed
// fixes" (drop_at_open, drop_after_change, error_paths). So too after a change
// whose backing call failed: the error does not say that nothing changed
// (DirCacheFS::MutationReturned). ExpectDrops checks
// both ends of that order for each drop. The kernel's own side (what a stat
// through the mount shows after each) is test/qemu/guest/
// kernel_cache_test.cc's.

// A writable open drops the file's: a writable MAP_SHARED mapping's stores
// change its modify fields with no request, and the kernel marks only the
// access time (formal/kcache.tla's map_store). A read-only open and a
// release drop nothing.
TEST_F(DirCacheFSTest, AWritableOpenDropsTheFilesCachedAttributes) {
  WriteFile(Path("f"));
  MakeOld("f");
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  WatchDrops();
  auto [read_only, read_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(read_only.error, 0);
  ExpectDrops({});
  auto [writable, write_fh] = Open(f, O_RDWR);
  ASSERT_EQ(writable.error, 0);
  // While it is open: a GETATTR at the drop saw the writer's zero timeout.
  ExpectDrops({f});
  EXPECT_EQ(Release(f, write_fh).error, 0);
  EXPECT_EQ(Release(f, read_fh).error, 0);
  ExpectDrops({});
}

// A create drops its parent's (formal/kcache.tla's getattr_race: the
// kernel marks the parent's modify fields without moving its attr_version,
// so a GETATTR answered before the create would be installed after it), and
// so does one whose backing syscall failed.
TEST_F(DirCacheFSTest, ACreateDropsItsParentsCachedAttributes) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  MakeOld("d");
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  WatchDrops();
  auto dir = static_cast<uint64_t>(d);
  ASSERT_EQ(Send(FUSE_MKNOD, dir, MknodBody("fifo")).error, 0);
  ExpectDrops({d});
  ASSERT_EQ(Mkdir(d, "sub").first.error, 0);
  ExpectDrops({d});
  ASSERT_EQ(Send(FUSE_SYMLINK, dir, NameBody("link") + NameBody("t")).error, 0);
  ExpectDrops({d});
  Created created = Create(d, "new", O_RDWR | O_CREAT);
  ASSERT_EQ(created.reply.error, 0);
  ExpectDrops({d});
  EXPECT_EQ(Release(created.id, created.fh).error, 0);
  EXPECT_EQ(Mkdir(d, "sub").first.error, -EEXIST);
  ExpectDrops({d});
}

// A change of names that fails reads the attributes it made unknown again while
// the disk is awake: the kernel has dropped its own, and the next stat would
// have to wake the disk for them.
TEST_F(DirCacheFSTest, AFailedChangeOfNamesLeavesTheAttributesKnown) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d/full"), 0755), IsOk());
  WriteFile(Path("d/full/f"));
  WriteFile(Path("d/x"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_OK_AND_ASSIGN(InodeId full, Id("full", d));
  ASSERT_OK_AND_ASSIGN(InodeId x, Id("x", d));
  auto known = [&](InodeId id) {
    absl::StatusOr<CachedAttr> row = GetAttr(ctx_, id);
    return row.ok() && row->valid;
  };
  EXPECT_EQ(Mkdir(d, "x").first.error, -EEXIST);
  EXPECT_TRUE(known(d));
  EXPECT_EQ(Send(FUSE_RMDIR, static_cast<uint64_t>(d), NameBody("full")).error,
            -ENOTEMPTY);
  EXPECT_TRUE(known(d));
  EXPECT_TRUE(known(full));
  EXPECT_EQ(Rename2(d, "x", d, "full", RENAME_NOREPLACE).error, -EEXIST);
  EXPECT_TRUE(known(d));
  EXPECT_TRUE(known(full));
  EXPECT_TRUE(known(x));
}

// A rename drops both parents' and the moved, replaced or exchanged
// objects', and so does one that the backing refuses; one that finds nothing
// drops nothing.
TEST_F(DirCacheFSTest, ARenameDropsEveryInodeItChanged) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("e"), 0755), IsOk());
  for (std::string_view name : {"a", "b", "x", "y"}) {
    WriteFile(Path(absl::StrCat("d/", name)));
    MakeOld(absl::StrCat("d/", name));
  }
  MakeOld("d");
  MakeOld("e");
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_OK_AND_ASSIGN(InodeId e, Id("e"));
  ASSERT_OK_AND_ASSIGN(InodeId a, Id("a", d));
  ASSERT_OK_AND_ASSIGN(InodeId b, Id("b", d));
  ASSERT_OK_AND_ASSIGN(InodeId x, Id("x", d));
  ASSERT_OK_AND_ASSIGN(InodeId y, Id("y", d));
  WatchDrops();
  ASSERT_EQ(Rename(d, "a", d, "c").error, 0);
  ExpectDrops({d, a});
  ASSERT_EQ(Rename(d, "c", d, "b").error, 0);
  ExpectDrops({d, a, b});
  ASSERT_EQ(Rename(d, "b", e, "a").error, 0);
  ExpectDrops({d, e, a});
  ASSERT_EQ(Rename2(d, "x", d, "y", RENAME_EXCHANGE).error, 0);
  ExpectDrops({d, x, y});
  EXPECT_EQ(Rename(d, "gone", d, "z").error, -ENOENT);
  ExpectDrops({});
  EXPECT_EQ(Rename2(d, "x", d, "y", RENAME_NOREPLACE).error, -EEXIST);
  ExpectDrops({d, x, y});
}

// A link drops the new parent's, a link of a closed O_TMPFILE file
// (LinkRemoved) too. (The linked object's attributes come in the reply,
// whose install moves its attr_version; one that fails drops them as well.)
TEST_F(DirCacheFSTest, ALinkDropsTheNewParentsCachedAttributes) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("e"), 0755), IsOk());
  WriteFile(Path("f"));
  MakeOld("e");
  MakeOld("");
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId e, Id("e"));
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  WatchDrops();
  ASSERT_EQ(Link(f, e, "g").error, 0);
  ExpectDrops({e});
  EXPECT_EQ(Link(f, e, "g").error, -EEXIST);
  ExpectDrops({e, f});
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);  // Closed, no name: retired.
  ExpectDrops({});
  EXPECT_EQ(Link(tmp.id, e, "g").error, -EEXIST);
  ExpectDrops({e, tmp.id});
  ASSERT_EQ(Link(tmp.id, kRootInode, "t").error, 0);
  ExpectDrops({kRootInode});
}

// A SETATTR that fails drops the file's (formal/kcache.tla's setattr_error:
// the kernel keeps what it had on an error reply), a removed file's too
// (SetattrRemoved), whether an earlier step, here the size, changed it or none
// did. The failure is a real one: a caller without CAP_CHOWN giving the file
// away.
TEST_F(DirCacheFSTest, ASetattrThatFailsAfterAChangeDropsTheFile) {
  WriteFile(Path("f"), "data");
  ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("f"), 0666, 0), IsOk());
  MakeOld("f");
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  WatchDrops();
  // chosen: a uid other than the caller's.
  constexpr uid_t kOther = kThreadFsuid + 1;
  auto give_away = [&](uint32_t valid) {
    struct fuse_setattr_in in = {};
    in.valid = valid;
    in.size = 1;
    in.uid = kOther;
    std::string body;
    AppendBytes(body, in);
    ThreadAtFsuid thread(kThreadFsuid, CapFsetid::kDropped);
    request_pid_ = thread.tid();
    Reply reply = Send(FUSE_SETATTR, static_cast<uint64_t>(f), body,
                       kThreadFsuid, kThreadFsuid);
    request_pid_.reset();
    return reply;
  };
  EXPECT_EQ(give_away(FATTR_UID).error, -EPERM);
  ExpectDrops({f});
  EXPECT_EQ(give_away(FATTR_SIZE | FATTR_UID).error, -EPERM);
  ASSERT_OK_AND_ASSIGN(struct stat st, BackingFstatat(DirFd::Cwd(), Path("f")));
  ASSERT_EQ(st.st_size, 1) << "the size changed before the chown failed";
  ExpectDrops({f});

  // Removed while the kernel holds it: answered through its descriptor.
  // `held` is the test's own, to give the size back behind dcfs's back.
  ASSERT_OK_AND_ASSIGN(FileDescriptor held,
                       BackingOpenat(DirFd::Cwd(), Path("f"), O_RDWR));
  // The kernel's lookup: what it holds is a removed object after the
  // unlink (HoldForRemoval).
  ASSERT_NE(Lookup(kRootInode, "f").second.nodeid, 0u);
  ASSERT_EQ(Unlink(kRootInode, "f").error, 0);
  ExpectDrops({kRootInode, f});
  ASSERT_THAT(BackingFtruncate(held, 4), IsOk());
  OutOfBand(f);
  EXPECT_EQ(give_away(FATTR_UID).error, -EPERM);
  ExpectDrops({f});
  EXPECT_EQ(give_away(FATTR_SIZE | FATTR_UID).error, -EPERM);
  ASSERT_OK_AND_ASSIGN(st, BackingFstat(held));
  ASSERT_EQ(st.st_size, 1) << "the size changed before the chown failed";
  ExpectDrops({f});
}

// Makes the file at `path` when the request's phase-2 syscall has failed: a
// file system can have made the name and return an error all the same
// (fs/ext4/namei.c:ext4_add_nondir, Linux v6.18).
class MakeAfterFailedSyscall : public ProtocolEvents {
 public:
  explicit MakeAfterFailedSyscall(std::string path) : path_(std::move(path)) {}
  void MutationSyscall(Context &, const absl::Status &status) override {
    ++syscalls;
    answer = status;
    if (!answer.ok()) WriteFile(path_);
  }
  int syscalls = 0;
  absl::Status answer = absl::OkStatus();

 private:
  std::string path_;
};

// Makes of names that the backing refuses, and makes all the same.
class FailedMakeTest : public DirCacheFSTest {
 protected:
  struct Make {
    std::string name;
    uint32_t opcode = 0;
    std::string body;
    int error = EACCES;  // the backing's
  };
  // Not the directory's owner: the backing refuses it.
  static constexpr uid_t kStranger = 1000;

  static Make Mknod(const std::string &name, mode_t type) {
    struct fuse_mknod_in in = {};
    in.mode = type | S_IRUSR;
    std::string body;
    AppendBytes(body, in);
    return {.name = name, .opcode = FUSE_MKNOD, .body = body + NameBody(name)};
  }
  static Make Symlink(const std::string &name, std::string_view target) {
    return {.name = name,
            .opcode = FUSE_SYMLINK,
            .body = NameBody(name) + NameBody(target)};
  }
  static Make Creat(const std::string &name) {
    struct fuse_create_in in = {};
    in.flags = O_WRONLY;
    in.mode = S_IFREG | S_IRUSR;
    std::string body;
    AppendBytes(body, in);
    return {.name = name, .opcode = FUSE_CREATE, .body = body + NameBody(name)};
  }
  static Make Mkdir(const std::string &name) {
    struct fuse_mkdir_in in = {};
    in.mode = S_IRWXU;
    std::string body;
    AppendBytes(body, in);
    return {.name = name, .opcode = FUSE_MKDIR, .body = body + NameBody(name)};
  }
  static Make Link(const std::string &name, InodeId file) {
    struct fuse_link_in in = {};
    in.oldnodeid = static_cast<uint64_t>(file);
    std::string body;
    AppendBytes(body, in);
    return {.name = name,
            .opcode = FUSE_LINK,
            .body = body + NameBody(name),
            .error = EPERM};
  }

  // Starts with two files that the backing links for nobody, for they are
  // immutable: one that has a name, and one that has none but that the kernel
  // knows, as it does an O_TMPFILE file that is closed.
  void StartWithFilesThatCannotBeLinked() {
    WriteFile(Path("f"));
    WriteFile(Path("removed"));
    ASSERT_THAT(SetImmutable(Path("f"), true), IsOk());
    ASSERT_OK_AND_ASSIGN(held_,
                         BackingOpenat(DirFd::kCwd, Path("removed"), O_RDONLY));
    Start();
    named_ = static_cast<InodeId>(Lookup(kRootInode, "f").second.nodeid);
    removed_ =
        static_cast<InodeId>(Lookup(kRootInode, "removed").second.nodeid);
    ASSERT_EQ(Send(FUSE_UNLINK, kRootInode, NameBody("removed")).error, 0);
    ASSERT_THAT(SetImmutable(ProcFdPath(held_), true), IsOk());
  }
  void TearDown() override {
    if (named_ != 0) EXPECT_THAT(SetImmutable(Path("f"), false), IsOk());
    DirCacheFSTest::TearDown();
  }

  int Ask(const Make &make, uid_t uid = kStranger) {
    return Send(make.opcode, kRootInode, make.body, uid, uid).error;
  }
  // `make`'s answer, with the name made as the backing's call fails.
  int AskAndMake(const Make &make, uid_t uid = kStranger) {
    MakeAfterFailedSyscall maker(Path(make.name));
    observers_->Add(&maker);
    int error = Ask(make, uid);
    observers_->Remove(&maker);
    EXPECT_EQ(maker.syscalls, 1);
    EXPECT_FALSE(maker.answer.ok());
    return error;
  }
  // As the maker's thread, which alone is told of what its make left.
  int LookupError(std::string_view name) {
    return Send(FUSE_LOOKUP, kRootInode, NameBody(name), kStranger, kStranger)
        .error;
  }
  // The next LOOKUP of `name` finds the object that was made.
  void ExpectFound(std::string_view name) {
    auto [reply, entry] = Lookup(kRootInode, name);
    EXPECT_EQ(reply.error, 0);
    EXPECT_NE(entry.nodeid, 0u);
  }

  InodeId named_ = 0;
  InodeId removed_ = 0;

 private:
  FileDescriptor held_;
};

// The kernel answers ESTALE by making the call again, once, and asks for the
// name first. That LOOKUP, or the same make (overlayfs repeats that), gets the
// backing's error, which reaches the program; the next request of the name
// finds the object. Any other error would leave the kernel with the name as
// absent for good.
TEST_F(FailedMakeTest, AMakeThatFailsWithItsNameMadeIsAskedAgain) {
  StartWithFilesThatCannotBeLinked();
  Make makes[] = {Mknod("fifo", S_IFIFO), Symlink("link", "t"),
                  Creat("file"),          Mkdir("dir"),
                  Link("hard", named_),   Link("named", removed_)};
  for (const Make &make : makes) {
    for (bool make_again : {false, true}) {
      SCOPED_TRACE(absl::StrCat(make.name, make_again ? " made again" : ""));
      EXPECT_EQ(AskAndMake(make), -ESTALE);
      EXPECT_EQ(make_again ? Ask(make) : LookupError(make.name), -make.error);
      ExpectFound(make.name);
      ASSERT_EQ(Send(FUSE_UNLINK, kRootInode, NameBody(make.name)).error, 0);
    }
  }
}

// The repeated call walks to the name again: what that asks of a directory and
// of a symlink on the way leaves the error to the LOOKUP of the name.
TEST_F(FailedMakeTest, TheErrorWaitsForTheWalkToTheName) {
  ASSERT_THAT(BackingMkdirat(DirFd::kCwd, Path("d"), S_IRWXU), IsOk());
  ASSERT_THAT(BackingSymlinkat(".", DirFd::kCwd, Path("to_root")), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_OK_AND_ASSIGN(InodeId to_root, Id("to_root"));
  Make fifo = Mknod("fifo", S_IFIFO);
  request_pid_ = PidOf(kStranger);  // root's requests too: one thread
  ASSERT_EQ(AskAndMake(fifo), -ESTALE);
  EXPECT_EQ(LookupError("d"), 0);
  EXPECT_EQ(Getattr(d).first.error, 0);
  EXPECT_EQ(Getxattr(d, "system.posix_acl_access", 0).error, -ENODATA);
  EXPECT_EQ(LookupError("to_root"), 0);
  EXPECT_EQ(Send(FUSE_READLINK, static_cast<uint64_t>(to_root), "").error, 0);
  EXPECT_EQ(LookupError("fifo"), -EACCES);
  ExpectFound("fifo");
}

// Nor does a request end the wait that the kernel sent with nobody waiting for
// it, for what the thread did before the make: it may come this late.
// No proof, and none was tried: formal/failed_make.tla shows that this order
// does no harm, and these are its requests as they come.
TEST_F(FailedMakeTest, TheErrorOutlastsWhatTheThreadDidBefore) {
  WriteFile(Path("f"), "data");
  ASSERT_THAT(BackingMkdirat(DirFd::kCwd, Path("d"), S_IRWXU), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  uint64_t file = Open(f, O_RDWR).second;
  Make fifo = Mknod("fifo", S_IFIFO);
  request_pid_ = PidOf(kStranger);  // root's requests too: one thread
  ASSERT_EQ(AskAndMake(fifo), -ESTALE);
  EXPECT_EQ(Write(f, file, "x", 0).error, 0);
  std::string read;
  struct fuse_read_in in = {};
  in.fh = file;
  in.size = 1;
  AppendBytes(read, in);
  EXPECT_EQ(Send(FUSE_READ, static_cast<uint64_t>(f), read).error, 0);
  EXPECT_EQ(Release(f, file).error, 0);
  EXPECT_EQ(Releasedir(d).error, 0);
  EXPECT_EQ(LookupError("fifo"), -EACCES);
  ExpectFound("fifo");
}

// Nothing else that the thread does meets the error later.
TEST_F(FailedMakeTest, AnotherChangeOfTheThreadEndsTheWait) {
  Start();
  request_pid_ = PidOf(kStranger);  // root's requests too: one thread
  ASSERT_EQ(AskAndMake(Mknod("fifo", S_IFIFO)), -ESTALE);
  EXPECT_EQ(Ask(Mknod("other", S_IFIFO), /*uid=*/0), 0);
  ExpectFound("fifo");

  // Of the same name too.
  ASSERT_EQ(AskAndMake(Mknod("again", S_IFIFO)), -ESTALE);
  EXPECT_EQ(Send(FUSE_UNLINK, kRootInode, NameBody("again")).error, 0);
  EXPECT_EQ(LookupError("again"), 0);
}

// Another thread finds the name at once, and leaves the error where it is, as
// does a later make of it.
TEST_F(FailedMakeTest, TheErrorIsTheMakersOwn) {
  Start();
  ThreadAtFsuid other(kStranger, CapFsetid::kDropped);
  ASSERT_EQ(AskAndMake(Mknod("fifo", S_IFIFO)), -ESTALE);
  request_pid_ = other.tid();
  ExpectFound("fifo");
  request_pid_.reset();
  EXPECT_EQ(LookupError("fifo"), -EACCES);

  ASSERT_EQ(AskAndMake(Mknod("first", S_IFIFO)), -ESTALE);
  request_pid_ = other.tid();
  ASSERT_EQ(AskAndMake(Mknod("second", S_IFIFO)), -ESTALE);
  request_pid_.reset();
  EXPECT_EQ(LookupError("first"), -EACCES);
  request_pid_ = other.tid();
  EXPECT_EQ(LookupError("second"), -EACCES);
  request_pid_.reset();
}

// Where nobody makes the call again, the backing's own error is the answer. The
// kernel then keeps the name as absent until it is asked to make it once more
// (FuseAbsentNameFactsTest, FuseUnderNfsdFactsTest): a known difference
// (F3207).
TEST_F(FailedMakeTest, WhereNobodyRepeatsTheBackingsErrorIsTheAnswer) {
  Start();
  // bind(2) of a Unix socket.
  EXPECT_EQ(AskAndMake(Mknod("socket", S_IFSOCK)), -EACCES);
  ExpectFound("socket");
  // kthreadd, a kernel thread as nfsd's are, a caller of another pid namespace,
  // and one that /proc does not show: no pid is above PID_MAX_LIMIT
  // (include/linux/threads.h).
  constexpr pid_t kKthreadd = 2;
  constexpr pid_t kNobody = (4 << 20) + 1;
  // dcfs knows no groups of these, so else what the mode allows would be the
  // kernel's alone to refuse.
  ctx_.filesystem.checks_the_requester = true;
  for (pid_t pid : {kKthreadd, pid_t{0}, kNobody}) {
    std::string name = absl::StrCat("by_", pid);
    SCOPED_TRACE(name);
    request_pid_ = pid;
    EXPECT_EQ(AskAndMake(Creat(name)), -EACCES);
    ExpectFound(name);
    request_pid_.reset();
  }
}

// On NFS too, but that where nobody repeats the call it is EEXIST, on which the
// kernel drops its entry: the server may have made a name and not said so.
TEST_F(FailedMakeTest, OnNfsAMakeThatNobodyRepeatsSaysThatTheNameIsThere) {
  Start();
  HideRemovedFiles();
  EXPECT_EQ(AskAndMake(Creat("file")), -ESTALE);
  EXPECT_EQ(LookupError("file"), -EACCES);
  ExpectFound("file");
  EXPECT_EQ(AskAndMake(Mknod("socket", S_IFSOCK)), -EEXIST);
  ExpectFound("socket");
}

// A make that failed with nothing made has nothing to ask again.
TEST_F(FailedMakeTest, AnAbsentNameIsNotAskedAgain) {
  Start();
  EXPECT_EQ(Ask(Creat("file")), -EACCES);
  EXPECT_EQ(LookupError("file"), 0);
  EXPECT_EQ(Lookup(kRootInode, "file").second.nodeid, 0u);
}

// Production's Context::now is the coarse clock's time: between two reads of it
// that are one it has no other to give.
TEST_F(DirCacheFSTest, NowIsTheClockOfFiles) {
  absl::Time before = absl::InfinitePast();
  absl::Time after = absl::InfiniteFuture();
  absl::Time now = before;
  // It ends: only a tick within three reads makes the two differ, and ticks
  // come a thousand times as far apart as the reads take.
  while (before != after) {
    ASSERT_OK_AND_ASSIGN(before, CoarseNow());
    ASSERT_OK_AND_ASSIGN(now, ctx_.now().ToStatusOr());
    ASSERT_OK_AND_ASSIGN(after, CoarseNow());
  }
  EXPECT_EQ(now, before);
  EXPECT_THAT(ctx_.fine_now().ToStatusOr(), IsOkAndHolds(testing::Ge(now)))
      << "the coarse one is behind it";
}

// An ENOSYS the kernel no longer waits for (its write fails with ENOENT:
// the request was interrupted, or the connection aborted) is no failure of
// dcfs: no ERROR, as for any other reply (ReplyFailureAndLogIfNotOk).
TEST_F(DirCacheFSTest, AnUnsupportedOpcodesReplyNobodyWaitsForLogsNoError) {
  Start();
  AllLogCapture log;
  fail_next_reply_ = ENOENT;
  EXPECT_EQ(Send(FUSE_POLL, static_cast<uint64_t>(kRootInode),
                 std::string(sizeof(struct fuse_poll_in), '\0'))
                .error,
            -ENOSYS);
  EXPECT_EQ(log.Count(absl::LogSeverity::kError), 0) << log.Dump();
}

// SessionLoop hands no INIT or DESTROY (libfuse's) and no INTERRUPT (its
// own) to the dispatcher. One handed on all the same is dcfs's bug: logged
// at ERROR, and answered as any internal error is (ELIBBAD: StatusToErrno),
// so that no caller waits on it.
TEST_F(DirCacheFSTest, TheDispatcherAnswersASessionsOwnMessageAsABug) {
  Start();
  // The error of the last reply written to it.
  class LastError final : public ReplySink {
   public:
    absl::Status Write(std::span<const struct iovec> parts) override {
      error = Load<fuse_out_header>(
                  SpanOf(static_cast<const char *>(parts[0].iov_base),
                         parts[0].iov_len))
                  .error;
      return absl::OkStatus();
    }
    int error = 0;
  };
  FuseDispatch dispatch(*fs_);
  AllLogCapture log;
  std::pair<uint32_t, RequestBody> own[] = {
      {FUSE_INIT, InitRequest{}},
      {FUSE_DESTROY, DestroyRequest{}},
      {FUSE_INTERRUPT, InterruptRequest{}}};
  for (const auto &[opcode, body] : own) {
    SCOPED_TRACE(opcode);
    LastError sink;
    dispatch.Serve(
        {.header = {.opcode = opcode, .unique = NextUnique()}, .body = body},
        sink);
    EXPECT_EQ(sink.error, -StatusToErrno(absl::InternalError("a bug")));
  }
  EXPECT_EQ(log.Count(absl::LogSeverity::kError, "reached the dispatcher"),
            static_cast<int>(std::size(own)))
      << log.Dump();
}

// A read of the cache database that its filesystem refuses (ext4 after an
// error under errors=remount-ro on Linux 6.6 to 6.14, which shuts the
// filesystem down: fs/ext4/super.c:704, Linux v6.12) reaches the caller as
// the cache disk's EIO, as a failed write does, although SQLite reports it
// as a corrupt database: its unix VFS turns a pread's EIO into
// SQLITE_CORRUPT. The invariant checks that could not read the database
// find no violation.
TEST_F(DirCacheFSTest, RefusedCacheReadIsEio) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  Start();
  checker_->RecordViolations(true);
  PreadFailsFor() = {DbInode(), WalInode()};
  // The pages the requests so far read are in SQLite's cache: drop them, as
  // SQLite itself does after a failed commit, so that the next request
  // reads.
  sqlite3_db_release_memory(db_.Get());

  EXPECT_EQ(Lookup(kRootInode, "d").first.error, -EIO);

  PreadFailsFor().clear();
  EXPECT_THAT(checker_->violations(), ::testing::IsEmpty());
}

// A stub whose row cannot be read (a stored birth time with nanoseconds of a
// second or more, which GetSubvolume refuses) is refused like any other stub:
// the request gets ENOTSUP, and the log names the stub as unreadable, not
// gone.
TEST_F(DirCacheFSTest, AStubWhoseRowCannotBeReadIsStillRefused) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("mp"), 0755), IsOk());
  Start();
  FakeSubvolume("mp");
  auto [lookup, entry] = Lookup(kRootInode, "mp");
  ASSERT_EQ(lookup.error, 0);
  InodeId stub = static_cast<InodeId>(entry.nodeid);
  ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE subvolumes SET btime_ns = ",
                                    kNanosPerSecond, " WHERE id = ", stub)),
              IsOk());
  AllLogCapture log;
  EXPECT_EQ(Mkdir(stub, "x").first.error, -ENOTSUP);
  EXPECT_EQ(
      log.Count(absl::LogSeverity::kError,
                "refusing mkdir on or inside the boundary stub (unreadable)"),
      1)
      << log.Dump();
}

constexpr uint32_t kReaddirBufferBytes = 64 * 1024;

// A backing statx whose modification time is no time (a nanosecond field of
// a second or more): the getattr replies it as the backing reported it, with
// no attribute timeout so the kernel asks again, logs a warning naming the
// inode, the field and the raw value, and leaves the row unknown: nothing of
// the statx is cached.
TEST_F(DirCacheFSTest, ABackingStatxWithANotATimeIsRepliedAsReportedUncached) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_OK_AND_ASSIGN(CachedAttr before, GetAttr(ctx_, f));
  ASSERT_TRUE(before.valid);
  ASSERT_THAT(MarkAttrsUnknown(ctx_, f), IsOk());
  NotATime().mtime = true;
  AllLogCapture log;
  struct fuse_getattr_in in = {};
  std::string body;
  AppendBytes(body, in);
  Reply reply = Send(FUSE_GETATTR, static_cast<uint64_t>(f), body);
  ASSERT_EQ(reply.error, 0);
  struct fuse_attr_out out{};
  ASSERT_GE(reply.payload.size(), sizeof(out));
  ReadBytes(reply.payload, out);
  EXPECT_EQ(out.attr.mtimensec, kNotATimeNanoseconds) << "as reported";
  EXPECT_EQ(out.attr_valid, 0u);
  EXPECT_EQ(out.attr_valid_nsec, 0u);
  EXPECT_GT(log.Count(absl::LogSeverity::kWarning,
                      absl::StrCat("inode ", f, ": the backing reports")),
            0)
      << log.Dump();
  EXPECT_GT(log.Count(absl::LogSeverity::kWarning, "mtime"), 0) << log.Dump();
  EXPECT_GT(log.Count(absl::LogSeverity::kWarning, "1000000000"), 0)
      << log.Dump();
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_FALSE(attr.valid) << "nothing cached";
  // Asked again, and a good statx is cached and replied with a timeout.
  NotATime().mtime = false;
  EXPECT_EQ(Getattr(f).first.error, 0);
  ASSERT_OK_AND_ASSIGN(attr, GetAttr(ctx_, f));
  EXPECT_TRUE(attr.valid);
  // A statx that fails answers its failure.
  ASSERT_THAT(MarkAttrsUnknown(ctx_, f), IsOk());
  StatxFailure() = EIO;
  EXPECT_EQ(Getattr(f).first.error, -EIO);
}

// LOOKUP replies an entry for a name whose statx has a time that is no time
// as reported, with no attribute timeout, as a GETATTR does.
TEST_F(DirCacheFSTest, ALookupWithANotATimeRepliesAsReportedUncached) {
  WriteFile(Path("f"));
  WriteFile(Path("g"));
  Start();
  NotATime().mtime = true;
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  EXPECT_EQ(entry.attr.mtimensec, kNotATimeNanoseconds);
  EXPECT_EQ(entry.attr_valid, 0u);
  EXPECT_EQ(entry.attr_valid_nsec, 0u);

  // READDIRPLUS: its entries are replied the same way.
  struct fuse_read_in in = {};
  in.size = kReaddirBufferBytes;
  std::string body;
  AppendBytes(body, in);
  Reply plus = Send(FUSE_READDIRPLUS, static_cast<uint64_t>(kRootInode), body);
  ASSERT_EQ(plus.error, 0);
  size_t pos = 0;
  int seen = 0;
  while (pos + sizeof(struct fuse_direntplus) <= plus.payload.size()) {
    struct fuse_direntplus entry_plus{};
    ReadBytes(plus.payload, entry_plus, pos);
    std::string name = plus.payload.substr(pos + FUSE_NAME_OFFSET_DIRENTPLUS,
                                           entry_plus.dirent.namelen);
    pos += FUSE_DIRENT_ALIGN(FUSE_NAME_OFFSET_DIRENTPLUS +
                             entry_plus.dirent.namelen);
    if (name != "g") continue;
    ++seen;
    EXPECT_EQ(entry_plus.entry_out.attr.mtimensec, kNotATimeNanoseconds);
    EXPECT_EQ(entry_plus.entry_out.attr_valid, 0u);
    EXPECT_EQ(entry_plus.entry_out.attr_valid_nsec, 0u);
  }
  EXPECT_EQ(seen, 1);
}

// The mutation happened on the backing: a SETATTR whose refresh reads a time
// that is no time replies it as reported, with no attribute timeout, and
// caches nothing of it.
TEST_F(DirCacheFSTest, ASetattrWhoseRefreshReadsANotATimeRepliesItUncached) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  NotATime().mtime = true;
  struct fuse_setattr_in truncate = {};
  truncate.valid = FATTR_SIZE;
  truncate.size = 0;
  std::string body;
  AppendBytes(body, truncate);
  Reply reply = Send(FUSE_SETATTR, static_cast<uint64_t>(f), body);
  ASSERT_EQ(reply.error, 0) << "the truncate happened on the backing";
  struct fuse_attr_out out{};
  ASSERT_GE(reply.payload.size(), sizeof(out));
  ReadBytes(reply.payload, out);
  EXPECT_EQ(out.attr.mtimensec, kNotATimeNanoseconds);
  EXPECT_EQ(out.attr_valid, 0u);
  EXPECT_EQ(out.attr_valid_nsec, 0u);
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_FALSE(attr.valid) << "nothing cached";
}

// A link of a closed O_TMPFILE file whose relink statx reports a time that
// is no time replies it as reported with no attribute timeout.
TEST_F(DirCacheFSTest, ALinkWhoseRelinkReadsANotATimeRepliesItUncached) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);  // Closed, no name: retired.
  NotATime().mtime = true;
  auto [reply, entry] = LinkEntry(tmp.id, kRootInode, "t");
  ASSERT_EQ(reply.error, 0) << "the link happened on the backing";
  EXPECT_EQ(entry.attr.mtimensec, kNotATimeNanoseconds);
  EXPECT_EQ(entry.attr_valid, 0u);
  EXPECT_EQ(entry.attr_valid_nsec, 0u);
}

// A directory changed behind dcfs's back is detected at a handle open even
// when its statx time is no time: the time cannot be compared, so it counts
// as a difference, and the cached negative entry for the new name is
// forgotten.
TEST_F(DirCacheFSTest, ADirectoryChangedBehindWithANotATimeIsRelisted) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), kDirMode), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_EQ(Lookup(d, "new").second.nodeid, 0u) << "a negative entry";
  ASSERT_THAT(CachedLookup(ctx_, d, "new"),
              IsOkAndHolds(testing::Field(&LookupResult::kind,
                                          LookupResult::Kind::kNegative)));
  WriteFile(Path("d/new"));
  // An fsync of the directory opens it, and the handle check compares the
  // statx it reads with the row.
  NotATime().mtime = true;
  EXPECT_EQ(Fsyncdir(d).error, 0);
  NotATime().mtime = false;
  EXPECT_NE(Lookup(d, "new").second.nodeid, 0u)
      << "the stale negative entry was forgotten";
}

// A child row a listing inserts from a statx whose times are not times is
// left unknown (UpsertInode gives it the statx's other attributes and no
// times, its time columns NULL, and marks it unknown), so the trace must not
// say its attributes were filled: the model's getattr of it then refreshes
// them.
TEST_F(DirCacheFSTest, AChildListedWithANotATimeIsUnknownInTheTrace) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), kDirMode), IsOk());
  Start();
  StartTrace();
  NotATime().mtime = true;
  auto [lookup, entry] = Lookup(kRootInode, "d");
  ASSERT_EQ(lookup.error, 0);
  NotATime().mtime = false;
  InodeId d = static_cast<InodeId>(entry.nodeid);
  EXPECT_EQ(Getattr(d).first.error, 0);
  EXPECT_EQ(Getattr(d).first.error, 0);
}

// The same for the root a start records from a statx with such a time.
TEST_F(DirCacheFSTest, ARootStartedWithANotATimeIsUnknownInTheTrace) {
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  StartTrace();
  NotATime().mtime = true;
  ASSERT_THAT(Restart("another boot"), IsOk());
  NotATime().mtime = false;
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);
}

// A statx whose time is no time, landing its fill on a row that a good getattr
// of the same inode made valid meanwhile, takes the row to unknown: the
// model's DFillRow, and the trace validates it.
TEST_F(DirCacheFSTest, ANotATimeFillOverAValidRowTakesItToUnknownInTheTrace) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_THAT(MarkAttrsUnknown(ctx_, f), IsOk());
  StartTrace();
  NotATime().mtime = true;
  StatxHook() = [this, entry] {
    NotATime().mtime = false;
    EXPECT_EQ(Getattr(static_cast<InodeId>(entry.nodeid)).first.error, 0);
    NotATime().mtime = true;
  };
  EXPECT_EQ(Getattr(f).first.error, 0);
  NotATime().mtime = false;
  EXPECT_EQ(Getattr(f).first.error, 0);
}

// A SETATTR of a removed object that changed it but whose reply cannot be
// made (the read of its descriptor fails) replies the error after a drop
// of its attributes: the kernel keeps them on an error reply.
TEST_F(DirCacheFSTest, ASetattrOfARemovedFileWhoseReplyFailsDropsIt) {
  WriteFile(Path("f"), "data");
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_OK_AND_ASSIGN(FileDescriptor held,
                       BackingOpenat(DirFd::Cwd(), Path("f"), O_RDONLY));
  // Removed while the kernel holds it (HoldForRemoval).
  ASSERT_EQ(Unlink(kRootInode, "f").error, 0);
  WatchDrops();
  struct fuse_setattr_in in = {};
  in.valid = FATTR_SIZE;
  in.size = 1;
  std::string body;
  AppendBytes(body, in);
  // Every statx fails once the truncate has reached the backing.
  StatxHook() = FailEveryStatxFrom([&held] {
    absl::StatusOr<struct stat> st = BackingFstat(held);
    return st.ok() && st->st_size == 1;
  });
  Reply reply = Send(FUSE_SETATTR, static_cast<uint64_t>(f), body);
  StatxHook() = {};
  ASSERT_OK_AND_ASSIGN(struct stat st, BackingFstat(held));
  ASSERT_EQ(st.st_size, 1) << "the truncate reached the backing";
  EXPECT_EQ(reply.error, -EIO);
  EXPECT_THAT(TakeDropsBeforeReply(), ElementsAre(f));
}

// A SETATTR whose phase-3 statx and refresh both fail still replies what
// happened, from the row's last attributes, with no attribute timeout.
TEST_F(DirCacheFSTest, ASetattrWhoseStatxesFailRepliesWithNoTimeout) {
  WriteFile(Path("f"), "data");
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  struct fuse_setattr_in truncate = {};
  truncate.valid = FATTR_SIZE;
  truncate.size = 0;
  std::string body;
  AppendBytes(body, truncate);
  std::string path = Path("f");
  StatxHook() =
      FailEveryStatxFrom([path] { return FileSize(path).value_or(-1) == 0; });
  Reply reply = Send(FUSE_SETATTR, static_cast<uint64_t>(f), body);
  StatxHook() = {};
  ASSERT_EQ(reply.error, 0) << "the truncate happened on the backing";
  struct fuse_attr_out out{};
  ASSERT_GE(reply.payload.size(), sizeof(out));
  ReadBytes(reply.payload, out);
  EXPECT_EQ(out.attr_valid, 0u);
  EXPECT_EQ(out.attr_valid_nsec, 0u);
}

// A MKDIR whose probe reads a time that is no time inserts the row with no
// times (its time columns NULL), unknown; when the refresh after it fails,
// the reply is still what the backing reported (the probe's statx), with no
// attribute timeout and a warning.
TEST_F(DirCacheFSTest, ACreateWhoseRefreshFailsRepliesTheProbedNotATime) {
  Start();
  NotATime().mtime = true;
  // Once the directory exists, the first statx (the create's probe) is let
  // through and every later one fails.
  std::string path = Path("d");
  StatxHook() = FailEveryStatxFrom([path] { return BackingHas(path); },
                                   /*let_through=*/1);
  struct fuse_mkdir_in in = {};
  in.mode = kDirMode;
  std::string body;
  AppendBytes(body, in);
  AllLogCapture log;
  Reply reply = Send(FUSE_MKDIR, kRootInode, body + NameBody("d"));
  StatxHook() = {};
  NotATime().mtime = false;
  ASSERT_EQ(reply.error, 0) << "the mkdir happened on the backing";
  struct fuse_entry_out entry{};
  ASSERT_GE(reply.payload.size(), sizeof(entry));
  ReadBytes(reply.payload, entry);
  EXPECT_EQ(entry.attr.mtimensec, kNotATimeNanoseconds) << "as reported";
  EXPECT_EQ(entry.attr_valid, 0u);
  EXPECT_EQ(entry.attr_valid_nsec, 0u);
  EXPECT_GT(
      log.Count(absl::LogSeverity::kWarning,
                absl::StrCat("inode ", entry.nodeid, ": the backing reports")),
      0)
      << log.Dump();
  // The parent's statx failed too: logged, the reply not failed.
  EXPECT_EQ(log.Count(absl::LogSeverity::kError,
                      "create: the backing change happened, but recording it"),
            1)
      << log.Dump();
  ASSERT_OK_AND_ASSIGN(CachedAttr attr,
                       GetAttr(ctx_, static_cast<InodeId>(entry.nodeid)));
  EXPECT_FALSE(attr.valid) << "nothing cached";
}

// A SETATTR on a row inserted from a statx whose time is no time, which no
// statx has filled since, whose every statx after the change fails: the row
// has no times to reply (its time columns are NULL, not the epoch), so the
// reply is the refresh's error, never a stand-in time.
TEST_F(DirCacheFSTest, ASetattrWithNoTimesToReplyRepliesTheRefreshError) {
  constexpr mode_t kBefore = 0644;
  constexpr mode_t kAfter = 0600;
  constexpr mode_t kPermissions = 07777;
  WriteFile(Path("f"));
  ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("f"), kBefore, 0), IsOk());
  Start();
  NotATime().mtime = true;
  auto [lookup, entry] = Lookup(kRootInode, "f");
  NotATime().mtime = false;
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  WatchDrops();
  std::string path = Path("f");
  StatxHook() = FailEveryStatxFrom([path] {
    absl::StatusOr<struct stat> st = BackingFstatat(DirFd::Cwd(), path);
    return st.ok() && (st->st_mode & kPermissions) == kAfter;
  });
  Reply reply = Chmod(f, S_IFREG | kAfter);
  StatxHook() = {};
  ASSERT_OK_AND_ASSIGN(struct stat st, BackingFstatat(DirFd::Cwd(), path));
  ASSERT_EQ(st.st_mode & kPermissions, kAfter)
      << "the chmod reached the backing";
  struct fuse_attr_out out{};
  if (reply.error == 0 && reply.payload.size() >= sizeof(out)) {
    ReadBytes(reply.payload, out);
  }
  EXPECT_EQ(reply.error, -EIO)
      << "replied mtime " << out.attr.mtime << "." << out.attr.mtimensec;
  // The chmod happened: the kernel, which keeps its cache on an error reply
  // (fs/fuse/dir.c:fuse_do_setattr, Linux v7.3-rc7), is told to drop it.
  EXPECT_THAT(TakeDropsBeforeReply(), ElementsAre(f));
}

// The daemon's own compares take a statx time that is no time for no answer
// and cache nothing of it: the last release's record leaves the row
// unknown, the out-of-band detector at a handle open has no time to
// compare, and the FORGET reconciliation leaves the row unknown.
TEST_F(DirCacheFSTest, ANotATimeMakesTheDaemonComparesRecordNothing) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  // The last release of a read-only open whose statx reports a time that
  // is no time records nothing and leaves the attributes unknown, the row
  // dirty (formal/dcfs_atime.tla, HeldFill: TimeRecordable).
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  NotATime().mtime = true;
  EXPECT_EQ(Release(f, fh).error, 0) << "a close does not fail over it";
  ASSERT_OK_AND_ASSIGN(CachedAttr held, GetAttr(ctx_, f));
  EXPECT_FALSE(held.valid) << "the release recorded nothing of the bad time";
  EXPECT_THAT(Dirty(), Contains(f));

  // The out-of-band detector at a cold open's handle check: no time to
  // compare, the open succeeds, and its probe's statx is not recorded: the
  // row goes unknown rather than hold the time.
  NotATime().mtime = false;
  ASSERT_EQ(Getattr(f).first.error, 0);
  NotATime().mtime = true;
  auto [cold_open, cold_fh] = Open(f, O_RDONLY);
  EXPECT_EQ(cold_open.error, 0);
  EXPECT_EQ(Release(f, cold_fh).error, 0);
  ASSERT_OK_AND_ASSIGN(CachedAttr kept, GetAttr(ctx_, f));
  EXPECT_FALSE(kept.valid) << "the open recorded nothing of the bad time";

  // The FORGET reconciliation: its compare is no answer either, the row
  // goes unknown and durably dirty, and nothing is refreshed or cached; the
  // next access reads the backing again.
  NotATime().mtime = false;
  auto [rewrite, wfh] = Open(f, O_RDWR);
  ASSERT_EQ(rewrite.error, 0);
  ASSERT_EQ(Release(f, wfh).error, 0);
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  NotATime().mtime = true;
  AllLogCapture log;
  Forget(f, 1);
  ASSERT_OK_AND_ASSIGN(CachedAttr unknown, GetAttr(ctx_, f));
  EXPECT_FALSE(unknown.valid)
      << "the reconciliation recorded nothing of the bad time";
  EXPECT_THAT(Dirty(), Contains(f));
  // The warning of a FORGET, which sends no reply, says nothing was cached
  // and claims no reply.
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning,
                      absl::StrCat("inode ", f,
                                   ": the backing reports a time that is no "
                                   "time")),
            1)
      << log.Dump();
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning,
                      "; caching nothing of it (a reply carries it as "
                      "reported)"),
            1)
      << log.Dump();
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, "replying"), 0)
      << log.Dump();
}

// A row whose access, modification or change time is no time (a nanosecond
// field of a second or more) is corrupt: a getattr over it answers EIO, as
// a read of a corrupt cache disk does, and never the bad time.
TEST_F(DirCacheFSTest, ARowWithANotATimeAnswersEio) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  for (std::string_view column : {"atime_ns", "mtime_ns", "ctime_ns"}) {
    ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE inodes SET ", column, " = ",
                                      kNanosPerSecond, " WHERE id = ", f)),
                IsOk());
    EXPECT_EQ(Getattr(f).first.error, -EIO);
    ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE inodes SET ", column,
                                      " = 0 WHERE id = ", f)),
                IsOk());
  }
  EXPECT_EQ(Getattr(f).first.error, 0);
}

// --v=1: one line per request that reached the backing filesystem; --v=2:
// every request with its reply; nothing of either by default.
TEST_F(DirCacheFSTest, VerboseLevelsShowRequestsAndTheirReplies) {
  WriteFile(Path("f"));
  Start();
  {
    AllLogCapture capture;
    auto [lookup, entry] = Lookup(kRootInode, "f");
    ASSERT_EQ(lookup.error, 0);
    EXPECT_EQ(capture.Count(absl::LogSeverity::kInfo, "Lookup(ino="), 0)
        << "--v=0\n"
        << capture.Dump();
  }
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_THAT(MarkAttrsUnknown(ctx_, f), IsOk());
  {
    ScopedVerbosity v(1);
    AllLogCapture capture;
    ASSERT_EQ(Getattr(f).first.error, 0);
    EXPECT_EQ(capture.Count(
                  absl::LogSeverity::kInfo,
                  absl::StrCat("Getattr(ino=", f, ") reached the backing: ")),
              1)
        << "--v=1\n"
        << capture.Dump();
    EXPECT_EQ(capture.Count(absl::LogSeverity::kInfo, ") -> "), 0)
        << "--v=1 shows no replies\n"
        << capture.Dump();
    ASSERT_EQ(Getattr(f).first.error, 0);  // cached now
    EXPECT_EQ(capture.Count(absl::LogSeverity::kInfo, "reached the backing"), 1)
        << "a cached request is not shown at --v=1\n"
        << capture.Dump();
  }
  {
    ScopedVerbosity v(2);
    AllLogCapture capture;
    ASSERT_EQ(Getattr(f).first.error, 0);
    EXPECT_EQ(capture.Count(absl::LogSeverity::kInfo,
                            absl::StrCat("Getattr(ino=", f, ") -> OK")),
              1)
        << "--v=2\n"
        << capture.Dump();
    EXPECT_EQ(Getattr(9999).first.error, -ESTALE);
    EXPECT_EQ(capture.Count(absl::LogSeverity::kInfo, "Getattr(ino=9999) -> "),
              1)
        << capture.Dump();
    EXPECT_EQ(
        capture.Count(absl::LogSeverity::kInfo, "Getattr(ino=9999) -> OK"), 0)
        << "a failed reply shows its status\n"
        << capture.Dump();
  }
}

// docs/style.md 1.7: an error dcfs produced is logged once, at ERROR, by
// the handler that replies, and not again by the function below it. Here a
// mkdir whose backing change succeeds but whose record fails (the old code
// logged "created ... could not record it" at WARNING and the handler
// logged the same status at ERROR). Since step 11.4 it replies EEXIST
// (CreatedButNotCompleted), an errno dcfs chose.
TEST_F(DirCacheFSTest, AnErrorDcfsProducedIsLoggedOnceAtError) {
  Start();
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER no_new_inodes BEFORE INSERT ON "
                       "inodes BEGIN SELECT RAISE(ABORT, 'no inserts'); END"),
              IsOk());
  AllLogCapture capture;
  auto [reply, id] = Mkdir(kRootInode, "d");
  ASSERT_THAT(db_.Exec("DROP TRIGGER no_new_inodes"), IsOk());
  EXPECT_EQ(reply.error, -EEXIST);
  EXPECT_EQ(capture.Count(absl::LogSeverity::kWarning), 1) << capture.Dump();
  EXPECT_EQ(capture.Count(absl::LogSeverity::kError,
                          "Could not complete a create that reached the "
                          "backing filesystem"),
            1)
      << capture.Dump();
  EXPECT_EQ(capture.Count(absl::LogSeverity::kError, "for d in directory 1"), 1)
      << capture.Dump();
}

// An errno the backing filesystem answered with is the answer, not a
// failure of dcfs: no ERROR line. (A mkdir of an existing name fails in
// mkdirat with EEXIST, which CreateChild returns as a Status.)
TEST_F(DirCacheFSTest, AnErrnoFromTheBackingIsNotLoggedAtError) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("e"), 0755), IsOk());
  Start();
  AllLogCapture capture;
  EXPECT_EQ(Mkdir(kRootInode, "e").first.error, -EEXIST);
  EXPECT_EQ(capture.Count(absl::LogSeverity::kWarning), 0) << capture.Dump();
}

// The create happened but recording it failed with an errno of the backing
// filesystem: still dcfs's failure to record a backing change, so logged
// once at ERROR, not dropped as a forwarded errno.
TEST_F(DirCacheFSTest, ABackingErrnoWhileRecordingACreateIsLoggedAtError) {
  Start();
  // The first statx of the request is RecordNewChild's probe of the new
  // directory.
  StatxFailure() = EIO;
  AllLogCapture capture;
  auto [reply, id] = Mkdir(kRootInode, "d");
  EXPECT_NE(reply.error, 0) << capture.Dump();
  EXPECT_EQ(capture.Count(absl::LogSeverity::kWarning), 1) << capture.Dump();
  EXPECT_EQ(
      capture.Count(absl::LogSeverity::kError, "while probing the new child"),
      1)
      << capture.Dump();
}

// A ProducedErrnoToStatus status, through the whole request: one ERROR line, at
// the handler (RefuseReservedIno no longer logs itself).
TEST_F(DirCacheFSTest, ADcfsErrnoStatusIsLoggedOnceAtErrorByTheHandler) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(struct statx stx,
                       BackingStatx(DirFd::Cwd(), Path("f"), 0, STATX_INO));
  FakeInodeNumbers()[stx.stx_ino] = kDerivedNodeidBase;
  AllLogCapture capture;
  EXPECT_EQ(Lookup(kRootInode, "f").first.error, -ENOTSUP) << capture.Dump();
  EXPECT_EQ(capture.Count(absl::LogSeverity::kWarning), 1) << capture.Dump();
  EXPECT_EQ(capture.Count(absl::LogSeverity::kError, "2^62"), 1)
      << capture.Dump();
}

// --v=3: the SQL statements, and one line per step with its outcome.
TEST_F(DirCacheFSTest, VerbosityThreeShowsSqlAndSteps) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  {
    AllLogCapture capture;
    ASSERT_EQ(Getattr(f).first.error, 0);
    EXPECT_EQ(capture.Count(absl::LogSeverity::kInfo, "sqlite3_step"), 0)
        << "--v=0\n"
        << capture.Dump();
  }
  constexpr int kSqlAndSteps = 3;
  ScopedVerbosity v(kSqlAndSteps);
  AllLogCapture capture;
  ASSERT_EQ(Getattr(f).first.error, 0);
  EXPECT_GE(capture.Count(absl::LogSeverity::kInfo, "sqlite3_step: SELECT"), 1)
      << capture.Dump();
  EXPECT_GE(capture.Count(absl::LogSeverity::kInfo, "sqlite3_step: -> "), 1)
      << capture.Dump();
}

// The missing-capability branch of Init: a kernel that does not offer
// passthrough (the harness's INIT does not) is a WARNING, once.
TEST_F(DirCacheFSTest, NoPassthroughIsAWarningAtInit) {
  AllLogCapture capture;
  Start();
  EXPECT_EQ(capture.Count(absl::LogSeverity::kWarning,
                          "FUSE_PASSTHROUGH NOT granted"),
            1)
      << capture.Dump();
}

// A row invalidated while a mutation's phase 3 refreshes it (NotFound: it is
// gone, nothing to record) is not "a backing change that could not be
// recorded".
TEST_F(DirCacheFSTest, ARowGoneDuringPhase3IsNotLoggedAsAFailure) {
  WriteFile(Path("a"));
  Start();
  ASSERT_THAT(ListAndProbe(ctx_, kRootInode), IsOk());
  auto [lookup, entry] = Lookup(kRootInode, "a");
  ASSERT_EQ(lookup.error, 0);
  const InodeId a = static_cast<InodeId>(entry.nodeid);
  // The first statx after the rename is the root's refresh; the row of the
  // renamed file goes then, before its own refresh.
  StatxHook() = [&] { EXPECT_THAT(DeleteInode(ctx_, a), IsOk()); };
  AllLogCapture capture;
  EXPECT_EQ(Rename(kRootInode, "a", kRootInode, "b").error, 0)
      << capture.Dump();
  EXPECT_EQ(capture.Count(absl::LogSeverity::kWarning), 0) << capture.Dump();
}

// Another mutation of the file that begins and ends between a SETXATTR's
// syscall and its phase 3 (Mutation::Owns false): the change is not recorded
// (the file's attributes and the name stay unknown), which is no failure,
// so nothing is logged at ERROR.
class OverlapAfterSyscall : public ProtocolEvents {
 public:
  explicit OverlapAfterSyscall(InodeId id) : id_(id) {}
  void MutationSyscall(Context &ctx, const absl::Status & /*status*/) override {
    absl::StatusOr<Mutation> other = BeginAttrChange(ctx, id_);
    ASSERT_THAT(other, IsOk());
    other->End();
    overlapped = true;
  }
  bool overlapped = false;

 private:
  InodeId id_;
};

TEST_F(DirCacheFSTest, ASetxattrOverlappedByAnotherMutationIsNoFailure) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  OverlapAfterSyscall overlap(f);
  observers_->Add(&overlap);
  AllLogCapture log;
  EXPECT_EQ(Setxattr(f, "user.k", "v").error, 0);
  observers_->Remove(&overlap);
  ASSERT_TRUE(overlap.overlapped);
  EXPECT_EQ(log.Count(absl::LogSeverity::kError), 0) << log.Dump();
  EXPECT_THAT(GetXattr(ctx_, f, "user.k"), IsOkAndHolds(std::nullopt));
  EXPECT_EQ(Getxattr(f, "user.k").error, 0) << "read from the backing";
}

// copy_file_range into, and ioctls of, a removed object (no row: no
// bookkeeping, through its descriptor).
TEST_F(DirCacheFSTest, RemovedFileCopyAndIoctl) {
  WriteFile(Path("src"));
  AppendToFile(Path("src"), "abc");
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId src, Id("src"));
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_OK_AND_ASSIGN(FileDescriptor held_fd,
                       BackingOpenat(DirFd::Cwd(), Path("f"), O_PATH));
  ASSERT_EQ(Unlink(kRootInode, "f").error, 0);

  Reply get = Ioctl(f, FS_IOC_GETFLAGS, "", sizeof(int));
  EXPECT_EQ(get.error, 0);
  auto [in, in_fh] = Open(src, O_RDONLY);
  auto [out, out_fh] = Open(f, O_RDWR);
  ASSERT_EQ(in.error, 0);
  ASSERT_EQ(out.error, 0);
  EXPECT_EQ(CopyFileRange(src, in_fh, f, out_fh, 100), 3);
  ASSERT_OK_AND_ASSIGN(struct stat st, BackingFstat(held_fd));
  EXPECT_EQ(st.st_size, 3);
  // What the backing refuses: a copy onto itself, an allocation of nothing.
  EXPECT_EQ(CopyFileRange(f, out_fh, f, out_fh, 2, /*uid=*/0, /*gid=*/0,
                          /*off_in=*/0, /*off_out=*/1),
            -EINVAL);
  EXPECT_EQ(Fallocate(f, out_fh, 0, 0, 0).error, -EINVAL);
  // Set the flags it has (ext4 refuses to clear its extents flag).
  const std::string set = get.payload.substr(sizeof(struct fuse_ioctl_out));
  ASSERT_EQ(set.size(), sizeof(int));
  EXPECT_EQ(Ioctl(f, FS_IOC_SETFLAGS, set, 0).error, 0);
  EXPECT_EQ(Release(f, out_fh).error, 0);
  EXPECT_EQ(Release(src, in_fh).error, 0);
}

// A fill of a removed object that began before a change of it through its
// handler may not record after that change: the change has no row to mark,
// but it still moves the fill guards of the id.
enum class RemovedHandler {
  kSetattr,
  kSetxattr,
  kRemovexattr,
  kWrite,
  kFallocate,
  kCopyFileRange,
  kIoctl,
  kLink,
};

class RemovedHandlerFillTest
    : public DirCacheFSTest,
      public testing::WithParamInterface<bedrock::NamedInput<RemovedHandler>> {
};

// No proof: tried none, as a handler runs over the database and a real file
// system, which crux-llvm does not run.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(RemovedHandlerFillTest, AFillBegunBeforeTheChangeMayNotRecord) {
  RemovedHandler handler = GetParam().input;
  InodeId id = 0;
  uint64_t fh = 0;
  InodeId src = 0;
  uint64_t src_fh = 0;
  if (handler == RemovedHandler::kLink) {
    Start();
    Created tmp = Tmpfile(kRootInode, O_RDWR);
    ASSERT_EQ(tmp.reply.error, 0);
    ASSERT_EQ(Release(tmp.id, tmp.fh).error, 0);
    id = tmp.id;
  } else {
    WriteFile(Path("f"), "data");
    if (handler == RemovedHandler::kRemovexattr) {
      uint8_t v[] = {'v'};
      ASSERT_THAT(BackingSetxattr(Path("f"), "user.k", v, 0), IsOk());
    }
    if (handler == RemovedHandler::kCopyFileRange) {
      WriteFile(Path("src"));
      AppendToFile(Path("src"), "abc");
    }
    Start();
    auto [lookup, entry] = Lookup(kRootInode, "f");
    ASSERT_EQ(lookup.error, 0);
    id = static_cast<InodeId>(entry.nodeid);
    ASSERT_EQ(Unlink(kRootInode, "f").error, 0);
    if (handler == RemovedHandler::kWrite ||
        handler == RemovedHandler::kFallocate ||
        handler == RemovedHandler::kCopyFileRange) {
      auto [opened, opened_fh] = Open(id, O_RDWR);
      ASSERT_EQ(opened.error, 0);
      fh = opened_fh;
    }
    if (handler == RemovedHandler::kCopyFileRange) {
      ASSERT_OK_AND_ASSIGN(src, Id("src"));
      auto [opened, opened_fh] = Open(src, O_RDONLY);
      ASSERT_EQ(opened.error, 0);
      src_fh = opened_fh;
    }
  }

  CacheFill fill = BeginFill(ctx_);
  ASSERT_TRUE(CanFill(ctx_, fill, id));

  switch (handler) {
    case RemovedHandler::kSetattr:
      EXPECT_EQ(Chmod(id, 0600).error, 0);
      break;
    case RemovedHandler::kSetxattr:
      EXPECT_EQ(Setxattr(id, "user.k", "v").error, 0);
      break;
    case RemovedHandler::kRemovexattr:
      EXPECT_EQ(Removexattr(id, "user.k").error, 0);
      break;
    case RemovedHandler::kWrite:
      EXPECT_EQ(Write(id, fh, "x", 0).error, 0);
      break;
    case RemovedHandler::kFallocate:
      EXPECT_EQ(Fallocate(id, fh, 0, 0, 8).error, 0);
      break;
    case RemovedHandler::kCopyFileRange:
      EXPECT_EQ(CopyFileRange(src, src_fh, id, fh, 3), 3);
      break;
    case RemovedHandler::kIoctl: {
      Reply get = Ioctl(id, FS_IOC_GETFLAGS, "", sizeof(int));
      ASSERT_EQ(get.error, 0);
      std::string set = get.payload.substr(sizeof(struct fuse_ioctl_out));
      ASSERT_EQ(set.size(), sizeof(int));
      EXPECT_EQ(Ioctl(id, FS_IOC_SETFLAGS, set, 0).error, 0);
      break;
    }
    case RemovedHandler::kLink:
      EXPECT_EQ(Link(id, kRootInode, "named").error, 0);
      break;
  }

  EXPECT_FALSE(CanFill(ctx_, fill, id));
  if (fh != 0) EXPECT_EQ(Release(id, fh).error, 0);
  if (src_fh != 0) EXPECT_EQ(Release(src, src_fh).error, 0);
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Handlers, RemovedHandlerFillTest,
    testing::Values(
        bedrock::NamedInput<RemovedHandler>{"Setattr",
                                            RemovedHandler::kSetattr},
        bedrock::NamedInput<RemovedHandler>{"Setxattr",
                                            RemovedHandler::kSetxattr},
        bedrock::NamedInput<RemovedHandler>{"Removexattr",
                                            RemovedHandler::kRemovexattr},
        bedrock::NamedInput<RemovedHandler>{"Write", RemovedHandler::kWrite},
        bedrock::NamedInput<RemovedHandler>{"Fallocate",
                                            RemovedHandler::kFallocate},
        bedrock::NamedInput<RemovedHandler>{"CopyFileRange",
                                            RemovedHandler::kCopyFileRange},
        bedrock::NamedInput<RemovedHandler>{"Ioctl", RemovedHandler::kIoctl},
        bedrock::NamedInput<RemovedHandler>{"Link", RemovedHandler::kLink}),
    bedrock::CaseName());

// A removexattr of a fifo: the kernel keeps user.* xattrs to regular files
// and directories (fs/xattr.c:xattr_permission, Linux v7.3-rc7), so the
// test uses trusted.*, which the daemon (root, CAP_SYS_ADMIN) may change on
// any object. A fifo cannot be reopened as a file, so the backing call goes
// through its O_PATH descriptor (RemoveXattrOPath, by /proc/self/fd).
TEST_F(DirCacheFSTest, RemovexattrOfAFifoReachesTheBackingThroughItsOPathFd) {
  ASSERT_THAT(BackingMknodat(DirFd::Cwd(), Path("p"), S_IFIFO | 0644, 0),
              IsOk());
  uint8_t v[] = {'v'};
  ASSERT_THAT(BackingSetxattr(Path("p"), "trusted.k", v, 0), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId p, Id("p"));
  char buf[sizeof(v)];
  ASSERT_THAT(BackingGetxattr(Path("p"), "trusted.k", buf, sizeof(buf)),
              IsOkAndHolds(sizeof(v)));
  ASSERT_EQ(Getxattr(p, "trusted.k", uint32_t{sizeof(buf)}).error, 0);

  EXPECT_EQ(Removexattr(p, "trusted.k").error, 0);

  // The backing lost it, and the cache agrees.
  EXPECT_EQ(
      ErrnoOf(
          BackingGetxattr(Path("p"), "trusted.k", buf, sizeof(buf)).status()),
      ENODATA);
  EXPECT_EQ(Getxattr(p, "trusted.k", uint32_t{sizeof(buf)}).error, -ENODATA);
  EXPECT_THAT(ListXattrs(ctx_, p),
              IsOkAndHolds(::testing::Optional(IsEmpty())));
}

// --- Changing removed objects (step 23.2) ---------------------------------
//
// An object removed while the kernel still holds its nodeid (an O_PATH
// descriptor on an unlinked file, a removed working directory) has no row;
// its removed_ record answers the kernel. Changes to it are applied through
// the descriptor the record holds, and every read of it goes to that
// descriptor, so nothing cached can be stale after one.

TEST_F(DirCacheFSTest, RemovedFileCanBeChanged) {
  WriteFile(Path("f"));
  AppendToFile(Path("f"), "hello");
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  // Keep the object alive as the kernel's reference would (the record
  // holds its own descriptor; this one lets the test look at the object).
  ASSERT_OK_AND_ASSIGN(FileDescriptor held_fd,
                       BackingOpenat(DirFd::Cwd(), Path("f"), O_PATH));
  ASSERT_EQ(Unlink(kRootInode, "f").error, 0);
  ASSERT_THAT(GetAttr(ctx_, f).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));

  EXPECT_EQ(Chmod(f, S_IFREG | 0600).error, 0);
  struct fuse_setattr_in truncate = {};
  truncate.valid = FATTR_SIZE;
  truncate.size = 2;
  std::string body;
  AppendBytes(body, truncate);
  EXPECT_EQ(Send(FUSE_SETATTR, static_cast<uint64_t>(f), body).error, 0);
  EXPECT_EQ(Setxattr(f, "user.k", "v").error, 0);
  ASSERT_OK_AND_ASSIGN(struct stat st, BackingFstat(held_fd));
  EXPECT_EQ(st.st_mode & 07777, 0600u);
  EXPECT_EQ(st.st_size, 2);
  EXPECT_EQ(st.st_nlink, 0u);
  auto [getattr, attr] = Getattr(f);
  ASSERT_EQ(getattr.error, 0);
  EXPECT_EQ(attr.mode & 07777, 0600u);
  EXPECT_EQ(attr.size, 2u);
  Reply value = Getxattr(f, "user.k");
  ASSERT_EQ(value.error, 0);
  struct fuse_getxattr_out size{};
  ASSERT_GE(value.payload.size(), sizeof(size));
  ReadBytes(value.payload, size);
  EXPECT_EQ(size.size, 1u);

  std::string name = "user.k";
  name.push_back('\0');
  EXPECT_EQ(Send(FUSE_REMOVEXATTR, static_cast<uint64_t>(f), name).error, 0);
  EXPECT_EQ(Getxattr(f, "user.k").error, -ENODATA);

  // A change the backing filesystem refuses is replied as it refused it.
  struct fuse_setxattr_in replace = {};
  replace.size = 1;
  replace.flags = XATTR_REPLACE;
  std::string replace_body(reinterpret_cast<const char *>(&replace),
                           FUSE_COMPAT_SETXATTR_IN_SIZE);
  replace_body.append("user.absent");
  replace_body.push_back('\0');
  replace_body.append("v");
  EXPECT_EQ(Send(FUSE_SETXATTR, static_cast<uint64_t>(f), replace_body).error,
            -ENODATA);

  // Reopened (an open of /proc/<pid>/fd/<n>): through the held descriptor.
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  EXPECT_TRUE(fs_->HasOpenFiles(f));
  EXPECT_EQ(Fsync(f, fh).error, 0);
  // A fallocate has no row to begin a mutation on: it goes through the open's
  // descriptor, and the object grows.
  constexpr int64_t kGrownSize = 4096;
  struct fuse_fallocate_in falloc = {};
  falloc.fh = fh;
  falloc.length = kGrownSize;
  std::string falloc_body;
  AppendBytes(falloc_body, falloc);
  EXPECT_EQ(Send(FUSE_FALLOCATE, static_cast<uint64_t>(f), falloc_body).error,
            0);
  ASSERT_OK_AND_ASSIGN(struct stat grown, BackingFstat(held_fd));
  EXPECT_EQ(grown.st_size, kGrownSize);
  EXPECT_EQ(Release(f, fh).error, 0);
  EXPECT_FALSE(fs_->HasOpenFiles(f));
  // Still answered after the release, until the kernel forgets it.
  EXPECT_EQ(Getattr(f).first.error, 0);
  Forget(f, 1);
  EXPECT_EQ(Getattr(f).first.error, -ESTALE);
  EXPECT_EQ(Chmod(f, S_IFREG | 0644).error, -ESTALE);
}

TEST_F(DirCacheFSTest, RemovedDirectoryCanBeChanged) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "d");
  ASSERT_EQ(lookup.error, 0);
  const InodeId d = static_cast<InodeId>(entry.nodeid);
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor held_fd,
      BackingOpenat(DirFd::Cwd(), Path("d"), O_RDONLY | O_DIRECTORY));
  std::string body = "d";
  body.push_back('\0');
  ASSERT_EQ(Send(FUSE_RMDIR, kRootInode, body).error, 0);

  EXPECT_EQ(Chmod(d, S_IFDIR | 0700).error, 0);
  EXPECT_EQ(Setxattr(d, "user.k", "v").error, 0);
  ASSERT_OK_AND_ASSIGN(struct stat st, BackingFstat(held_fd));
  EXPECT_EQ(st.st_mode & 07777, 0700u);
  auto [getattr, attr] = Getattr(d);
  ASSERT_EQ(getattr.error, 0);
  EXPECT_EQ(attr.mode & 07777, 0700u);
  // A truncate of a directory: the backing filesystem's EISDIR.
  struct fuse_setattr_in truncate = {};
  truncate.valid = FATTR_SIZE;
  std::string truncate_body;
  AppendBytes(truncate_body, truncate);
  EXPECT_EQ(Send(FUSE_SETATTR, static_cast<uint64_t>(d), truncate_body).error,
            -EISDIR);
  // fsync of the removed directory (through an OPENDIR'd handle).
  ASSERT_EQ(Opendir(d).error, 0);
  EXPECT_EQ(Fsyncdir(d).error, 0);
}

// Step 23.9: LINK of a removed object answers what the backing filesystem
// answers for the same object: a link of the descriptor dcfs holds
// (linkat AT_EMPTY_PATH). An unlinked file: ENOENT (vfs_link refuses an
// inode with no link that O_TMPFILE did not make linkable); a removed
// directory: EPERM (no directory is hard-linked). Each is compared with the
// same operation on the backing filesystem, through a descriptor the test
// holds on the same object.
TEST_F(DirCacheFSTest, LinkOfARemovedObjectAnswersAsTheBacking) {
  WriteFile(Path("f"));
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  Start();
  auto [lookup_f, entry_f] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup_f.error, 0);
  auto [lookup_d, entry_d] = Lookup(kRootInode, "d");
  ASSERT_EQ(lookup_d.error, 0);
  ASSERT_OK_AND_ASSIGN(FileDescriptor f_fd,
                       BackingOpenat(DirFd::Cwd(), Path("f"), O_PATH));
  ASSERT_OK_AND_ASSIGN(FileDescriptor d_fd,
                       BackingOpenat(DirFd::Cwd(), Path("d"), O_PATH));
  ASSERT_OK_AND_ASSIGN(FileDescriptor root_fd,
                       BackingOpenat(DirFd::Cwd(), Path(""), O_RDONLY));
  ASSERT_EQ(Unlink(kRootInode, "f").error, 0);
  std::string rmdir_body = "d";
  rmdir_body.push_back('\0');
  ASSERT_EQ(Send(FUSE_RMDIR, kRootInode, rmdir_body).error, 0);

  const int f_backing =
      ErrnoOf(BackingLinkat(f_fd, "", root_fd, "f-back", AT_EMPTY_PATH));
  EXPECT_EQ(f_backing, ENOENT) << "the backing filesystem's answer";
  EXPECT_EQ(
      Link(static_cast<InodeId>(entry_f.nodeid), kRootInode, "f-link").error,
      -f_backing)
      << "an unlinked file";
  const int d_backing =
      ErrnoOf(BackingLinkat(d_fd, "", root_fd, "d-back", AT_EMPTY_PATH));
  EXPECT_EQ(d_backing, EPERM) << "the backing filesystem's answer";
  EXPECT_EQ(
      Link(static_cast<InodeId>(entry_d.nodeid), kRootInode, "d-link").error,
      -d_backing)
      << "a removed directory";
  // Neither name appeared, and the cache says so after the failed links:
  // the failed link's mutation has ended, so the name's resolution after it
  // recorded the negative entry, and newparent's attributes (which phase 1
  // made unknown) were read again.
  EXPECT_EQ(
      ErrnoOf(BackingFstatat(DirFd::Cwd(), Path("f-link"), AT_SYMLINK_NOFOLLOW)
                  .status()),
      ENOENT);
  EXPECT_EQ(Cached(kRootInode, "f-link").first, LookupResult::Kind::kNegative);
  ASSERT_OK_AND_ASSIGN(CachedAttr root_attr, GetAttr(ctx_, kRootInode));
  EXPECT_TRUE(root_attr.valid);
  EXPECT_EQ(Lookup(kRootInode, "f-link").second.nodeid, 0u)
      << "a negative entry (nodeid 0)";
  EXPECT_EQ(Lookup(kRootInode, "d-link").second.nodeid, 0u)
      << "a negative entry (nodeid 0)";
}

// Step 23.9 (review): the one removed object Linux links back: an
// O_TMPFILE file (not O_EXCL) that was closed without a name while the
// kernel still holds it (an O_PATH descriptor through /proc/self/fd). Its
// last release retired its row into a removed record; the LINK succeeds on
// the backing filesystem as it does there, and is recorded as a create is:
// the record's nodeid comes back with its row, the name links to it, and
// the row is dirty (a power loss that loses the link must not leave it
// valid).
TEST_F(DirCacheFSTest, LinkOfAClosedTmpfileGivesItsNodeidAName) {
  Start();
  // The backing filesystem's own answer, for the same sequence.
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor ref,
      BackingOpenat(DirFd::Cwd(), Path(""), O_TMPFILE | O_RDWR, 0644));
  ASSERT_OK_AND_ASSIGN(FileDescriptor ref_path,
                       BackingOpenat(DirFd::Cwd(), ProcFdPath(ref), O_PATH));
  ref = FileDescriptor();
  EXPECT_THAT(
      BackingLinkat(ref_path, "", DirFd::Cwd(), Path("ref"), AT_EMPTY_PATH),
      IsOk())
      << "the backing filesystem links it";

  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);  // Closed, no name: retired.
  EXPECT_THAT(GetAttr(ctx_, tmp.id).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
  auto [reply, entry] = LinkEntry(tmp.id, kRootInode, "t");
  ASSERT_EQ(reply.error, 0) << "as the backing filesystem";
  EXPECT_EQ(entry.nodeid, static_cast<uint64_t>(tmp.id)) << "its own nodeid";
  // The name is cached for good, as every entry reply's (the kernel's cache
  // is dropped on change); the attributes of the written file the relink
  // made are asked for again.
  EXPECT_EQ(
      std::make_tuple(entry.entry_valid, entry.entry_valid_nsec),
      std::make_tuple(std::numeric_limits<uint64_t>::max(), 999'999'999u));
  EXPECT_EQ(entry.attr_valid, 0u);
  EXPECT_EQ(entry.attr_valid_nsec, 0u);
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, tmp.id));
  EXPECT_EQ(attr.backing_ino, InoOf(Path("t")));
  EXPECT_EQ(Cached(kRootInode, "t"),
            std::make_pair(LookupResult::Kind::kFound, attr.backing_ino));
  EXPECT_THAT(Dirty(), Contains(tmp.id)) << "a created row is dirty";
  ASSERT_OK_AND_ASSIGN(CachedAttr parent, GetAttr(ctx_, kRootInode));
  EXPECT_TRUE(parent.valid) << "the link's own read of its directory";
}

// A generation that cannot be read is an error, of the start and of the look
// for a directory's parent, not one that is unknown, where dcfs cannot read the
// handles, and so asks for it.
TEST_F(DirCacheFSTest, AGenerationThatCannotBeReadIsAnError) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d/e"), 0755), IsOk());
  counted_nodeids_ = true;
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_OK_AND_ASSIGN(InodeId e, Id("e", d));
  ASSERT_OK_AND_ASSIGN(FileDescriptor source, OpenSource());
  FakeFilesystemType() = TMPFS_MAGIC;
  ReadReopenFailure() = EIO;
  EXPECT_EQ(StatusToErrno(ProbeRoot(ctx_, request_, source).status()), EIO);
  FakeFilesystemType() = std::nullopt;
  ReadReopenFailure() = EIO;
  EXPECT_EQ(StatusToErrno(OpenNode(ctx_, request_, d, O_PATH).status()), EIO);
  WriteFile(Path("new"));
  ReadReopenFailure() = EIO;
  EXPECT_EQ(Lookup(kRootInode, "new").first.error, -EIO);
  std::string name = "e";
  ASSERT_THAT(MarkUnknown(ctx_, d, {&name, 1}), IsOk());
  AtBackingCall fail("FileHandle::FromFd, ReadGeneration",
                     [](int /*n*/) { ReadReopenFailure() = EIO; });
  observers_->Add(&fail);
  EXPECT_EQ(StatusToErrno(ParentOf(ctx_, request_, e, std::nullopt).status()),
            EIO);
  observers_->Remove(&fail);
  EXPECT_THAT(ParentOf(ctx_, request_, e, std::nullopt), IsOkAndHolds(d));
  name = "d";
  ReadReopenFailure() = EIO;
  EXPECT_EQ(StatusToErrno(
                CheckMountpointsOnBacking(ctx_.filesystem, source, {&name, 1})
                    .status()),
            EIO);
}

// A handle that holds its object's generation opens no other, so the open asks
// for none: that would open the file once more, at which ext4 writes its
// superblock (row F3045).
// No proof, and none tried: that nothing is opened is a count of the calls,
// and the proofs of the opens (tools/parser_proof) say what is answered.
TEST_F(DirCacheFSTest, AnOpenByHandleAsksForNoGeneration) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ReadReopenFailure() = EIO;
  EXPECT_THAT(OpenNode(ctx_, request_, f, O_RDONLY), IsOk());
  EXPECT_EQ(ReadReopenFailure(), EIO) << "the file was opened again";
}

// --- Nodeids' lifetimes (formal/lifetime.tla) ------------------------------
//
// Forged FORGETs with any nlookup, batches, removals and a crash: what dcfs
// keeps for a nodeid (its row, a removed record, the written_ entry and its
// held descriptor) must go exactly when the model says. Each records its
// trace, which //dcfs:dir_cache_fs_trace_test validates against
// formal/LifetimeTrace.tla (formal/trace_tests/life_*.log keep some of them
// for the known-bug variants).

// Identity (formal/ident.tla): a reopen by handle that reaches another
// object than the row's answers ESTALE and forgets the row (OpenNode's
// VerifyBackingIdentity). Here the row's recorded generation is made not
// the object's: what an inode number recycled behind dcfs's back looks
// like where the handle carries no generation (on ext4 the handle itself
// would be refused: OutOfBandReplacementGetsEstaleFromItsHandle). An NFS
// client's handle for the nodeid (its LOOKUP(nodeid, ".")) then gets a new row,
// of the object's own generation, which is what the first one had here, and so
// does the name. Its identity
// trace is formal/trace_tests/ident_mismatch.log.
TEST_F(DirCacheFSTest, IdentityCheckRefusesAnotherObjectBehindTheHandle) {
  WriteFile(Path("f"));
  Start();
  StartTrace(Traced::kIdentities);
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  // An NFS client's reconnection, answered from the row.
  auto [dot, dot_entry] = Lookup(f, ".");
  ASSERT_EQ(dot.error, 0);
  EXPECT_EQ(dot_entry.generation, entry.generation);
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  ASSERT_NE(attr.backing_gen, 0u) << "ext4 reports generations";
  ASSERT_OK_AND_ASSIGN(
      sqlite3::Statement * doctor,
      db_.Prepared("UPDATE inodes SET backing_gen = ? WHERE id = ?"));
  ASSERT_THAT(doctor->BindAll(attr.backing_gen + 1, f), IsOk());
  ASSERT_THAT(doctor->ExecuteOnce(), IsOk());

  EXPECT_EQ(Open(f, O_RDONLY).first.error, -ESTALE);
  EXPECT_THAT(GetAttr(ctx_, f).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
  EXPECT_EQ(Getattr(f).first.error, -ESTALE);
  // (The kernel sends this only when it has no inode for the nodeid.)
  Forget(f, 2);
  auto [found, found_entry] = Lookup(f, ".");
  ASSERT_EQ(found.error, 0);
  EXPECT_EQ(found_entry.generation, entry.generation);
  auto [again, again_entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(again.error, 0);
  EXPECT_EQ(again_entry.nodeid, entry.nodeid);
  EXPECT_EQ(again_entry.generation, entry.generation);
  ASSERT_OK_AND_ASSIGN(CachedAttr new_row, GetAttr(ctx_, f));
  EXPECT_EQ(new_row.backing_gen, attr.backing_gen);
  Forget(f, 2);
}

// The birth time tells apart objects that share an inode number and a
// generation: a row whose birth time differs from the object's in its
// nanoseconds alone, or whose seconds are 0, is another object's.
TEST_F(DirCacheFSTest, IdentityCheckRefusesAnotherBirthTimeBehindTheHandle) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  struct timespec btime = BtimeOrZero(attr);
  ASSERT_NE(btime.tv_sec, 0) << "ext4 reports birth times";
  ASSERT_OK_AND_ASSIGN(
      sqlite3::Statement * doctor,
      db_.Prepared("UPDATE inodes SET btime_s = ?, btime_ns = ? WHERE id = ?"));
  ASSERT_THAT(doctor->BindAll(int64_t{0}, int64_t{5}, f), IsOk());
  ASSERT_THAT(doctor->ExecuteOnce(), IsOk());

  EXPECT_EQ(Open(f, O_RDONLY).first.error, -ESTALE);
  EXPECT_THAT(GetAttr(ctx_, f).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
  Forget(f, 1);
}

TEST_F(DirCacheFSTest, IdentityCheckRefusesABirthTimeOffByANanosecond) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  struct timespec btime = BtimeOrZero(attr);
  ASSERT_NE(btime.tv_sec, 0) << "ext4 reports birth times";
  ASSERT_OK_AND_ASSIGN(
      sqlite3::Statement * doctor,
      db_.Prepared("UPDATE inodes SET btime_ns = ? WHERE id = ?"));
  ASSERT_THAT(doctor->BindAll(static_cast<int64_t>(btime.tv_nsec ^ 1), f),
              IsOk());
  ASSERT_THAT(doctor->ExecuteOnce(), IsOk());

  EXPECT_EQ(Open(f, O_RDONLY).first.error, -ESTALE);
  Forget(f, 1);
}

// The inodes whose out-of-band change dcfs noticed (ReconcileAttrs).
class OutOfBandRecorder final : public ProtocolEvents {
 public:
  void OutOfBandChange(Context &, Ino id) override { noticed.push_back(id); }
  std::vector<Ino> noticed;
};

// A listing that finds the row's inode and generation but another birth
// time (a nanosecond off, or a second) does not reuse the row: the name gets
// a new object. The row's size is doctored too, so that reusing the row would
// be seen: ReconcileAttrs would notice the size and report an out-of-band
// change of the row.
TEST_F(DirCacheFSTest, ListingDoesNotReuseARowWithAnotherBirthTime) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/x"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  for (const std::string &doctoring : std::vector<std::string>{
           "btime_ns = btime_ns + 1", "btime_s = btime_s + 1"}) {
    ASSERT_OK_AND_ASSIGN(InodeId x, Id("x", d));
    ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, x));
    ASSERT_TRUE(attr.valid);
    ASSERT_NE(BtimeOrZero(attr).tv_sec, 0) << "ext4 reports birth times";
    ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE inodes SET ", doctoring,
                                      ", size = size + 1 WHERE id = ", x)),
                IsOk());
    OutOfBandRecorder recorder;
    observers_->Add(&recorder);
    absl::Cleanup drop_recorder = [this, &recorder] {
      observers_->Remove(&recorder);
    };
    ASSERT_THAT(MarkDirComplete(ctx_, d, false), IsOk());

    absl::StatusOr<std::vector<std::string>> names = List(d, false);
    ASSERT_OK_AND_ASSIGN(InodeId x_again, Id("x", d));
    EXPECT_THAT(names, IsOkAndHolds(UnorderedElementsAre(".", "..", "x")))
        << doctoring;
    ASSERT_OK_AND_ASSIGN(CachedAttr again, GetAttr(ctx_, x_again));
    EXPECT_EQ(BtimeOrZero(again).tv_sec, BtimeOrZero(attr).tv_sec);
    EXPECT_EQ(BtimeOrZero(again).tv_nsec, BtimeOrZero(attr).tv_nsec);
    EXPECT_THAT(recorder.noticed, Not(Contains(x))) << doctoring;
  }
}

// A row that holds no birth time (NULL) cannot tell the object from another
// by it: the check goes by the inode number and the generation, and the
// reopen succeeds.
TEST_F(DirCacheFSTest, IdentityCheckPassesARowWithoutABirthTime) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_OK_AND_ASSIGN(CachedAttr before, GetAttr(ctx_, f));
  ASSERT_NE(BtimeOrZero(before).tv_sec, 0) << "ext4 reports birth times";
  ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE inodes SET btime_s = NULL, "
                                    "btime_ns = NULL WHERE id = ",
                                    f)),
              IsOk());

  auto [open, fh] = Open(f, O_RDONLY);
  EXPECT_EQ(open.error, 0);
  // The row kept its attributes through the check: the hold copied them
  // as current (they are unknown while held).
  EXPECT_THAT(HeldRow(f), IsHeldRow(true));
  EXPECT_EQ(Release(f, fh).error, 0);
  Forget(f, 1);
}

// ... and a file replaced behind dcfs's back (unlinked and created again,
// which on ext4 usually recycles its inode number): its handle is stale
// (open_by_handle_at: ESTALE, the handle's generation or a freed inode),
// the row goes, and the nodeid the kernel holds answers ESTALE from then
// on, never the new file. A handle's LOOKUP(nodeid, ".") says which object has
// the number now: another generation, which the kernel compares.
TEST_F(DirCacheFSTest, OutOfBandReplacementGetsEstaleFromItsHandle) {
  WriteFile(Path("f"));
  Start();
  StartTrace(Traced::kIdentities);
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("f"), 0), IsOk());
  WriteFile(Path("f"));

  EXPECT_EQ(Open(f, O_RDONLY).first.error, -ESTALE);
  EXPECT_THAT(GetAttr(ctx_, f).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
  EXPECT_EQ(Getattr(f).first.error, -ESTALE);
  ASSERT_EQ(InoOf(Path("f")), attr.backing_ino) << "ext4 gives it again";
  Forget(f, 1);
  auto [dot, dot_entry] = Lookup(f, ".");
  ASSERT_EQ(dot.error, 0);
  EXPECT_NE(dot_entry.generation, entry.generation);
  Forget(f, 1);
}

// Identity (formal/ident.tla, OneObjectOneNodeid): the backing reuses an
// inode number for another object, out of band, while the kernel still holds
// the nodeid that the number makes. Once a listing has recorded the new
// object, whose row the kernel has been told nothing of, a request on the
// nodeid means the old one: ESTALE, and nothing of the new one. An entry reply
// tells the kernel the new generation, and from then on the nodeid is the new
// object's. The identity trace cannot tell this from a removed file regaining
// its name (its "gone" line has no cause: row F3008).
TEST_F(DirCacheFSTest, AHeldNodeidIsNotTheObjectThatHasItsNumberNow) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/f"), "old");
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  auto [lookup, entry] = Lookup(d, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("d/f"), 0), IsOk());
  WriteFile(Path("d/f"), "newer");
  ASSERT_EQ(kDerivedNodeidBase + InoOf(Path("d/f")), entry.nodeid)
      << "ext4 reuses the freed inode number";
  ASSERT_THAT(MarkDirComplete(ctx_, d, false), IsOk());
  ASSERT_THAT(ListAndProbe(ctx_, d), IsOk());
  ASSERT_THAT(GetAttr(ctx_, f), IsOk()) << "the new object's row";

  EXPECT_EQ(Getattr(f).first.error, -ESTALE);
  EXPECT_EQ(Open(f, O_RDONLY).first.error, -ESTALE);
  EXPECT_EQ(Rename(d, "f", f, "g").error, -ESTALE);
  auto [again, again_entry] = Lookup(d, "f");
  ASSERT_EQ(again.error, 0);
  EXPECT_EQ(again_entry.nodeid, entry.nodeid);
  EXPECT_NE(again_entry.generation, entry.generation);
  EXPECT_EQ(Getattr(f).second.size, 5U);
  Forget(f, 2);
}

// The row of the object itself, gone and read again, has the generation that
// the kernel knows.
TEST_F(DirCacheFSTest, AHeldNodeidIsStillItsObjectsWhenItsRowIsReadAgain) {
  WriteFile(Path("f"), "same");
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_THAT(InvalidateInode(ctx_, f), IsOk());
  ASSERT_THAT(ListAndProbe(ctx_, kRootInode), IsOk());
  ASSERT_THAT(GetAttr(ctx_, f), IsOk());
  auto [reply, attr] = Getattr(f);
  EXPECT_EQ(reply.error, 0);
  EXPECT_EQ(attr.size, 4U);
  Forget(f, 1);
}

// The kernel sends a LOOKUP of "." for a file handle of an inode it does not
// know, and compares the generation itself.
TEST_F(DirCacheFSTest, AHandlesLookupIsOfTheObjectThatIsThere) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/f"), "old");
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  auto [lookup, entry] = Lookup(d, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("d/f"), 0), IsOk());
  WriteFile(Path("d/f"), "newer");
  ASSERT_THAT(MarkDirComplete(ctx_, d, false), IsOk());
  ASSERT_THAT(ListAndProbe(ctx_, d), IsOk());
  auto [dot, dot_entry] = Lookup(f, ".");
  ASSERT_EQ(dot.error, 0);
  EXPECT_NE(dot_entry.generation, entry.generation);
  Forget(f, 2);
}

// ... and the same after a retirement that keeps no removed record: an
// rmdir of a directory the kernel holds whose descriptor could not be
// opened (HoldForRemoval) deletes the row and keeps nothing
// (RetiredInMemory). The kernel's nodeid answers ESTALE, also while a new
// directory has the inode number, until an entry reply has given the kernel
// that one's generation.
TEST_F(DirCacheFSTest, ARetirementWithNoRecordNeverHandsTheIdentityOutAgain) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "d");
  ASSERT_EQ(lookup.error, 0);
  InodeId d = static_cast<InodeId>(entry.nodeid);
  ASSERT_OK_AND_ASSIGN(CachedAttr before, GetAttr(ctx_, d));
  OpenByHandleFailures() = {EIO};
  AllLogCapture capture;
  ASSERT_EQ(Send(FUSE_RMDIR, kRootInode, NameBody("d")).error, 0);
  OpenByHandleFailures().clear();
  EXPECT_EQ(capture.Count(absl::LogSeverity::kWarning, "cannot be held"), 1)
      << capture.Dump();
  EXPECT_FALSE(fs_->bookkeeping().IsRemoved(d)) << "no record was kept";
  EXPECT_THAT(GetAttr(ctx_, d).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
  EXPECT_EQ(Getattr(d).first.error, -ESTALE);
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  ASSERT_THAT(MarkDirComplete(ctx_, kRootInode, false), IsOk());
  ASSERT_THAT(ListAndProbe(ctx_, kRootInode), IsOk());
  ASSERT_OK_AND_ASSIGN(CachedAttr row, GetAttr(ctx_, d));
  ASSERT_EQ(row.backing_ino, before.backing_ino)
      << "ext4 reuses the freed inode number";
  EXPECT_NE(row.fuse_gen, before.fuse_gen);
  EXPECT_EQ(Getattr(d).first.error, -ESTALE);
  auto [again, again_entry] = Lookup(kRootInode, "d");
  ASSERT_EQ(again.error, 0);
  EXPECT_EQ(again_entry.generation, row.fuse_gen);
  EXPECT_EQ(Getattr(d).first.error, 0);
  Forget(d, 2);
}

// An unlinked file the kernel holds two lookups of is answered from its
// removed record until both are forgotten, one at a time.
TEST_F(DirCacheFSTest, RemovedFileIsServedUntilItsLastForget) {
  WriteFile(Path("f"));
  Start();
  StartTrace();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  ASSERT_EQ(Lookup(kRootInode, "f").first.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_EQ(Unlink(kRootInode, "f").error, 0);
  EXPECT_THAT(GetAttr(ctx_, f).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
  EXPECT_EQ(Getattr(f).second.nlink, 0u);
  Forget(f, 1);
  EXPECT_EQ(Getattr(f).first.error, 0);
  Forget(f, 1);
  EXPECT_EQ(Getattr(f).first.error, -ESTALE);
}

// A FORGET_MULTI takes each entry's nlookup off its nodeid's count: both
// are forgotten, and the removed one's record goes.
TEST_F(DirCacheFSTest, ForgetMultiTakesOffEachEntrysCount) {
  WriteFile(Path("f"));
  WriteFile(Path("g"));
  Start();
  StartTrace();
  InodeId f = 0, g = 0;
  for (int i = 0; i < 2; ++i) {
    auto [lf, ef] = Lookup(kRootInode, "f");
    auto [lg, eg] = Lookup(kRootInode, "g");
    ASSERT_EQ(lf.error, 0);
    ASSERT_EQ(lg.error, 0);
    f = static_cast<InodeId>(ef.nodeid);
    g = static_cast<InodeId>(eg.nodeid);
  }
  ASSERT_EQ(Unlink(kRootInode, "g").error, 0);
  EXPECT_EQ(Getattr(g).first.error, 0);
  BatchForget({{f, 2}, {g, 2}});
  EXPECT_EQ(Getattr(g).first.error, -ESTALE);
  // f's row stays (a named object's row is a cache record), and the next
  // lookups count from 0 again, by its name or as ".", which an NFS
  // handle's reconnection sends.
  EXPECT_THAT(GetAttr(ctx_, f), IsOk());
  ASSERT_EQ(Lookup(kRootInode, "f").first.error, 0);
  ASSERT_EQ(Lookup(f, ".").first.error, 0);
  Forget(f, 2);
}

// One that leaves the kernel a lookup of a removed file leaves its record too.
TEST_F(DirCacheFSTest, ForgetMultiOfSomeLookupsKeepsTheRemovedRecord) {
  WriteFile(Path("f"));
  Start();
  ASSERT_EQ(Lookup(kRootInode, "f").first.error, 0);
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  auto f = static_cast<InodeId>(entry.nodeid);
  ASSERT_EQ(Unlink(kRootInode, "f").error, 0);
  BatchForget({{f, 1}});
  EXPECT_EQ(Getattr(f).first.error, 0);
  BatchForget({{f, 1}});
  EXPECT_EQ(Getattr(f).first.error, -ESTALE);
}

// A rename over an open file keeps its row until its last release (with
// nlink 0 in it), which retires it into a removed record while the kernel
// holds the nodeid.
TEST_F(DirCacheFSTest, RenameOverAnOpenFileRetiresItAtTheLastRelease) {
  WriteFile(Path("f"));
  WriteFile(Path("g"));
  Start();
  StartTrace();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Rename(kRootInode, "g", kRootInode, "f").error, 0);
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_FALSE(attr.valid);
  EXPECT_EQ(attr.st.st_nlink, 0u);
  ASSERT_EQ(Release(f, fh).error, 0);
  EXPECT_THAT(GetAttr(ctx_, f).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
  EXPECT_EQ(Getattr(f).first.error, 0);
  Forget(f, 1);
  EXPECT_EQ(Getattr(f).first.error, -ESTALE);
}

// DESTROY lets go of every nodeid: a written file's held descriptor and
// written_ entry with them (its reconciliation is
// DestroyReconcilesWrittenFiles's). With no writable open left the
// shutdown is clean, and the next start sweeps nothing.
TEST_F(DirCacheFSTest, DestroyLetsGoOfEveryNodeid) {
  WriteFile(Path("f"));
  WriteFile(Path("g"));
  Start();
  // A running daemon's flag (StartRun clears it), boot and instance (it
  // records them): the trace begins in a run, which FinishRun ends, and the
  // start after it, on the same boot and instance, carries the dirty rows.
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());
  ASSERT_THAT(SetBootId(db_, "boot"), IsOk());
  ASSERT_THAT(SetMountId(db_, kMountId), IsOk());
  StartTrace();
  auto [lf, ef] = Lookup(kRootInode, "f");
  ASSERT_EQ(lf.error, 0);
  const InodeId f = static_cast<InodeId>(ef.nodeid);
  auto [open, fh] = Open(f, O_WRONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Release(f, fh).error, 0);
  ASSERT_EQ(Lookup(kRootInode, "g").first.error, 0);
  ASSERT_EQ(Unlink(kRootInode, "g").error, 0);
  ASSERT_GT(LookupsHeld(fs_->bookkeeping(), f), 0u);
  EXPECT_EQ(Send(FUSE_DESTROY, 0, "").error, 0);
  EXPECT_EQ(LookupsHeld(fs_->bookkeeping(), f), 0u)
      << "the kernel holds no nodeid after DESTROY";
  EXPECT_THAT(GetAttr(ctx_, f), IsOk());
  ASSERT_THAT(EndRun(), IsOk());
  ASSERT_THAT(GetCleanShutdown(db_), IsOkAndHolds(true));
  ASSERT_THAT(StartRun(ctx_, request_, "boot", kMountId), IsOk());
  EXPECT_THAT(GetAttr(ctx_, f), IsOk());
}

// A FORGET, which has no reply, ends as a request all the same: its end is
// where the checks and the counters look (CheckRequestEnd).
TEST_F(DirCacheFSTest, AForgetEndsLikeAnyRequest) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  counter_.Reset();
  Forget(static_cast<InodeId>(entry.nodeid), 1);
  auto ended = counter_.counts().ended.find("FORGET");
  ASSERT_NE(ended, counter_.counts().ended.end());
  EXPECT_EQ(ended->second, 1);
}

// A crash between an unlink's backing syscall and its phase 3 (here: phase
// 1 and the unlink made by hand), then the start that follows a crash, in
// main.cc's order (Restart): the removed file's row, its nlink column still
// 1, is probed by handle (it was in the dirty set) and goes, as phase 3
// would have deleted it: another program still has the file open, so its
// handle finds it with no link; a dirty directory removed the same way goes
// too, and a dirty file that still exists stays
// (formal/known_bugs/lifetime_crash_before_settle). Recorded from the
// crash on: the directory's trace ends ("gone") at the probe, and the kept
// file's nodeid trace has its probe.
TEST_F(DirCacheFSTest, CrashBetweenUnlinkAndPhase3LeavesNoRow) {
  WriteFile(Path("f"));
  WriteFile(Path("kept"));
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_OK_AND_ASSIGN(InodeId kept, Id("kept"));
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  // More than one, which would keep a file's row, says nothing of a directory.
  ASSERT_OK_AND_ASSIGN(CachedAttr directory, GetAttr(ctx_, d));
  EXPECT_EQ(directory.st.st_nlink, 2u);
  ASSERT_OK_AND_ASSIGN(const int64_t before, InodeRows(db_));
  for (const auto &[name, id] : {std::pair<std::string, InodeId>{"f", f},
                                 std::pair<std::string, InodeId>{"d", d}}) {
    ASSERT_OK_AND_ASSIGN(Mutation phase1,
                         BeginRemove(ctx_, kRootInode, name, id));
    phase1.End();  // In memory only: the database keeps phase 1 alone.
  }
  ASSERT_OK_AND_ASSIGN(FileDescriptor open_f,
                       BackingOpenat(DirFd::Cwd(), Path("f"), O_RDONLY));
  ASSERT_OK_AND_ASSIGN(FileDescriptor open_d,
                       BackingOpenat(DirFd::Cwd(), Path("d"), O_RDONLY));
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("f"), 0), IsOk());
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("d"), AT_REMOVEDIR), IsOk());
  const InodeId touched[] = {kept};
  ASSERT_THAT(MarkDirty(ctx_, touched), IsOk());
  StartTrace();
  ASSERT_EQ(Lookup(kRootInode, "kept").first.error, 0);

  ASSERT_THAT(Restart("boot"), IsOk());
  EXPECT_THAT(GetAttr(ctx_, f).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(GetAttr(ctx_, d).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(GetAttr(ctx_, kept), IsOk());
  EXPECT_THAT(InodeRows(db_), IsOkAndHolds(before - 2));
}

// Step 23.11, born-dirty create, path B (the review of its model half): a
// create whose phase 3 cannot record the new row (here no row can be
// inserted) replies EEXIST (CreatedButNotCompleted) and leaves the name
// unknown and the parent dirty; the kernel drops its negative dentry, and
// the next lookup's fill inserts the row. While the create may still be
// lost (no sync point since), that row must be born dirty: otherwise a
// power loss that loses the create leaves a clean row with the attributes
// of an object that is gone, answered by nodeid (formal/known_bugs/
// borndirty_fill_unmarked_after_failed_phase3). The power loss is the
// object's removal on the backing filesystem, then a start with another
// boot id: the start makes a dirty row's attributes unknown.
TEST_F(DirCacheFSTest, ARowAFillInsertsAfterAFailedPhase3IsBornDirty) {
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER no_new_inodes BEFORE INSERT ON "
                       "inodes BEGIN SELECT RAISE(ABORT, 'no inserts'); END"),
              IsOk());
  EXPECT_EQ(Mkdir(kRootInode, "f").first.error, -EEXIST);
  ASSERT_THAT(db_.Exec("DROP TRIGGER no_new_inodes"), IsOk());
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId id = static_cast<InodeId>(entry.nodeid);
  EXPECT_THAT(HasMutationMark(ctx_, id), IsOkAndHolds(true));

  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("f"), AT_REMOVEDIR), IsOk());
  ASSERT_THAT(Restart("another boot"), IsOk());
  EXPECT_THAT(GetAttr(ctx_, id),
              IsOkAndHolds(Field(&CachedAttr::valid, false)));
  EXPECT_EQ(Getattr(id).first.error, -ESTALE);
}

// Step 23.11, path A: as above, but the create's phase 3 never ran (the
// daemon died between its syscall and its phase 3; the same boot). The
// start keeps the parent dirty (its phase 1 was durable), and the first
// lookup of the name after it inserts the row, which must be born dirty
// (formal/known_bugs/borndirty_fill_unmarked_after_crash).
TEST_F(DirCacheFSTest, ARowAFillInsertsAfterACrashBeforePhase3IsBornDirty) {
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  {
    ASSERT_OK_AND_ASSIGN(Mutation phase1, BeginCreate(ctx_, kRootInode, "f"));
    phase1.End();  // In memory only: the database keeps phase 1 alone.
  }
  WriteFile(Path("f"));                  // The create's syscall.
  ASSERT_THAT(Restart("boot"), IsOk());  // A daemon crash: the same boot.
  // From here ctx_ stands for the restarted process's memory (as in
  // CrashDuringRecoveryRecoversAgain): nothing is durably dirty in it.
  ctx_.dirty.durable.clear();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId id = static_cast<InodeId>(entry.nodeid);
  EXPECT_THAT(HasMutationMark(ctx_, id), IsOkAndHolds(true));

  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("f"), 0), IsOk());
  ASSERT_THAT(Restart("another boot"), IsOk());
  EXPECT_THAT(GetAttr(ctx_, id),
              IsOkAndHolds(Field(&CachedAttr::valid, false)));
  EXPECT_EQ(Getattr(id).first.error, -ESTALE);
}

// --- Phase 3 as one transaction (row F1513) ------------------------------
//
// A mutation's phase 3 records what it read (the names, its directories'
// attributes, a removed file's row) in one transaction, each record in a
// savepoint of its own. The trigger below stands for a record the cache
// refuses: RAISE(ABORT) undoes the one statement, as a failing write does;
// RAISE(ROLLBACK) undoes the whole transaction, as SQLite does for a full
// disk or an I/O error (https://sqlite.org/lang_transaction.html, "Response
// To Errors Within A Transaction"). Phase 3 failing whole is the model's
// CRecFailed and U3Failed (formal/dcfs_ns_mutations.tla), and what a crash
// right after the syscall leaves: the names and attributes stay unknown, as
// phase 1 left them. In-memory bookkeeping that mirrors a record (a removed
// file's record, Context::dirty.durable for a born-dirty row) changes only
// once the record is committed; the invariant checker's removed-record and
// dirty-set checks, at the request's end, refuse it otherwise.

// The trigger that refuses recording the root's attributes as valid, with
// `action` (ABORT or ROLLBACK).
std::string RefuseRootAttrs(std::string_view action) {
  return absl::StrCat(
      "CREATE TEMP TRIGGER refuse_root_attrs BEFORE UPDATE ON inodes WHEN "
      "NEW.id = ",
      kRootInode, " AND NEW.attrs_valid = 1 BEGIN SELECT RAISE(", action,
      ", 'refused'); END");
}

// One record of an unlink's phase 3 refused (the parent's attributes):
// logged, it alone is undone; the name is still recorded absent and the
// removed file's row deleted.
TEST_F(DirCacheFSTest, APhase3RecordThatFailsIsUndoneAlone) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_THAT(db_.Exec(RefuseRootAttrs("ABORT")), IsOk());
  AllLogCapture capture;
  EXPECT_EQ(Unlink(kRootInode, "f").error, 0);
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_root_attrs"), IsOk());
  EXPECT_EQ(capture.Count(absl::LogSeverity::kError,
                          "recording it in the cache failed"),
            1)
      << capture.Dump();
  EXPECT_EQ(Cached(kRootInode, "f").first, LookupResult::Kind::kNegative);
  EXPECT_THAT(GetAttr(ctx_, f).status(), StatusIs(absl::StatusCode::kNotFound));
  ASSERT_OK_AND_ASSIGN(CachedAttr root, GetAttr(ctx_, kRootInode));
  EXPECT_FALSE(root.valid);
}

// An unlink whose phase 3 is rolled back whole records nothing: the name
// stays unknown and the file's row stays (no removed record stands for it:
// the checker's removed-record check), as phase 1 left them; the unlink
// happened, so it replies 0, and the next lookup finds the name gone.
TEST_F(DirCacheFSTest, AnUnlinkWhosePhase3RollsBackRecordsNothing) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_THAT(db_.Exec(RefuseRootAttrs("ROLLBACK")), IsOk());
  AllLogCapture capture;
  EXPECT_EQ(Unlink(kRootInode, "f").error, 0);
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_root_attrs"), IsOk());
  EXPECT_EQ(capture.Count(absl::LogSeverity::kError,
                          "recording it in the cache failed"),
            1)
      << capture.Dump();
  EXPECT_EQ(Cached(kRootInode, "f").first, LookupResult::Kind::kUnknown);
  ASSERT_OK_AND_ASSIGN(CachedAttr row, GetAttr(ctx_, f));
  EXPECT_FALSE(row.valid);
  EXPECT_EQ(Lookup(kRootInode, "f").first.error, 0);  // negative: no error
  EXPECT_EQ(Cached(kRootInode, "f").first, LookupResult::Kind::kNegative);
}

// A removed file's row that cannot be deleted (a refused record of an
// unlink's phase 3) stays, with no removed record standing for it (the
// checker's removed-record check); the name is still recorded absent.
TEST_F(DirCacheFSTest, AnUnlinkedRowThatCannotBeDeletedStays) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER no_delete BEFORE DELETE ON inodes "
                       "BEGIN SELECT RAISE(ABORT, 'no deletes'); END"),
              IsOk());
  AllLogCapture capture;
  EXPECT_EQ(Unlink(kRootInode, "f").error, 0);
  ASSERT_THAT(db_.Exec("DROP TRIGGER no_delete"), IsOk());
  EXPECT_EQ(capture.Count(absl::LogSeverity::kError,
                          "recording it in the cache failed"),
            1)
      << capture.Dump();
  EXPECT_EQ(Cached(kRootInode, "f").first, LookupResult::Kind::kNegative);
  EXPECT_THAT(GetAttr(ctx_, f), IsOk());
  // Leave the cache as the checker expects it.
  ASSERT_THAT(DeleteInode(ctx_, f), IsOk());
}

// A link that failed leaves the name and the directory's attributes unknown if
// what would make them known fails too, which --v=1 says: of a file with a name
// and of a closed O_TMPFILE file (LinkRemoved).
TEST_F(DirCacheFSTest, AFailedLinksFailedRefreshesAreSaidAtV1) {
  WriteFile(Path("f"));
  WriteFile(Path("taken"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);  // Closed, no name: retired.
  AtBackingCall link("linkat", [&](int /*n*/) {
    ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER no_known BEFORE UPDATE ON inodes "
                         "WHEN NEW.attrs_valid = 1 "
                         "BEGIN SELECT RAISE(ABORT, 'refused'); END"),
                IsOk());
  });
  observers_->Add(&link);
  for (InodeId linked : {f, tmp.id}) {
    ScopedVerbosity v(1);
    AllLogCapture capture;
    EXPECT_EQ(Link(linked, kRootInode, "taken").error, -EEXIST);
    ASSERT_THAT(db_.Exec("DROP TRIGGER no_known"), IsOk());
    // Of the directory, and of the file that has a name.
    EXPECT_EQ(
        capture.Count(absl::LogSeverity::kInfo,
                      "refresh after a failed change of names failed too"),
        1)
        << capture.Dump();
    EXPECT_EQ(capture.Count(absl::LogSeverity::kInfo,
                            "refresh after a failed link failed too"),
              linked == f ? 1 : 0)
        << capture.Dump();
    EXPECT_EQ(capture.Count(absl::LogSeverity::kInfo,
                            "resolving a name after a failure failed too"),
              1)
        << capture.Dump();
  }
  observers_->Remove(&link);
}

// An unlink that can neither read the file it removed nor the file's row does
// not know whether the row can go: it stays, with its count off. Each failure
// is said: the directory's read, the file's and the row's.
TEST_F(DirCacheFSTest, AnUnlinkedRowThatCannotBeReadIsSaid) {
  WriteFile(Path("f"));
  Start();
  checker_->RecordViolations(true);
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  AtBackingCall unlink("unlinkat", [&](int /*n*/) {
    ASSERT_THAT(db_.Exec(absl::StrCat(
                    "UPDATE inodes SET atime_ns = 2000000000 WHERE id = ", f)),
                IsOk());
  });
  AtBackingCall stat("statx", [](int /*n*/) { StatxFailure() = EIO; });
  observers_->Add(&unlink);
  observers_->Add(&stat);
  WarningCapture capture;
  EXPECT_EQ(Unlink(kRootInode, "f").error, 0);
  observers_->Remove(&stat);
  observers_->Remove(&unlink);
  auto said = [](std::string_view why) {
    return AllOf(HasSubstr("recording it in the cache failed"), HasSubstr(why));
  };
  EXPECT_THAT(capture.errors,
              ElementsAre(said("statx"), said("statx"), said("hold no time")));
  RepairRows();
  EXPECT_THAT(GetAttr(ctx_, f), IsOk());
  EXPECT_EQ(Release(f, fh).error, 0);
}

// A link whose new name cannot be recorded (a refused record of its phase
// 3) still replies 0 with the linked file's entry, not EEXIST: the link
// names an object the cache has a row for (the model's CRecFailedReply).
// The name stays unknown; the rest of phase 3 is recorded.
TEST_F(DirCacheFSTest, ALinkWhoseNameCannotBeRecordedRepliesItsEntry) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER no_present BEFORE INSERT ON "
                       "dentries WHEN NEW.state = 'present' BEGIN SELECT "
                       "RAISE(ABORT, 'refused'); END"),
              IsOk());
  AllLogCapture capture;
  auto [link, linked] =
      LinkEntry(static_cast<InodeId>(entry.nodeid), kRootInode, "g");
  ASSERT_THAT(db_.Exec("DROP TRIGGER no_present"), IsOk());
  EXPECT_EQ(link.error, 0);
  EXPECT_EQ(linked.nodeid, entry.nodeid);
  EXPECT_EQ(capture.Count(absl::LogSeverity::kError,
                          "recording it in the cache failed"),
            1)
      << capture.Dump();
  EXPECT_EQ(Cached(kRootInode, "g").first, LookupResult::Kind::kUnknown);
}

// A link whose phase 3 is rolled back whole records nothing (the new name
// stays unknown) and replies 0 with the linked file's entry, as above.
TEST_F(DirCacheFSTest, ALinkWhosePhase3RollsBackRepliesItsEntry) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  ASSERT_THAT(db_.Exec(RefuseRootAttrs("ROLLBACK")), IsOk());
  auto [link, linked] =
      LinkEntry(static_cast<InodeId>(entry.nodeid), kRootInode, "g");
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_root_attrs"), IsOk());
  EXPECT_EQ(link.error, 0);
  EXPECT_EQ(linked.nodeid, entry.nodeid);
  EXPECT_EQ(Cached(kRootInode, "g").first, LookupResult::Kind::kUnknown);
}

// Row F1513 (review T1): an unlink whose phase 3 reached its last step (the
// removed file's row deleted) and whose COMMIT then fails records nothing:
// the row stays, so no removed record stands for it, and the descriptor held
// across the unlink waits for the retry of the delete (PendingDeletes), or
// the last FORGET.
TEST_F(DirCacheFSTest, AnUnlinkWhosePhase3CommitFailsKeepsNoRecord) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  int fds = OpenFdCount();
  FailCommitsFromTheNextStatx();
  AllLogCapture capture;
  EXPECT_EQ(Unlink(kRootInode, "f").error, 0);
  sqlite3_commit_hook(HarnessDb(), nullptr, nullptr);
  EXPECT_EQ(capture.Count(absl::LogSeverity::kError,
                          "recording it in the cache failed"),
            1)
      << capture.Dump();
  EXPECT_THAT(GetAttr(ctx_, f), IsOk());
  EXPECT_EQ(Cached(kRootInode, "f").first, LookupResult::Kind::kUnknown);
  EXPECT_EQ(OpenFdCount(), fds + 1) << "the held descriptor waits";
  Forget(f, 1);
  EXPECT_EQ(OpenFdCount(), fds) << "the held descriptor is still open";
}

// ... and so does a rename over a file the kernel looked up.
TEST_F(DirCacheFSTest, ARenameOverAFileWhosePhase3CommitFailsKeepsNoRecord) {
  WriteFile(Path("a"));
  WriteFile(Path("f"));
  Start();
  ASSERT_EQ(Lookup(kRootInode, "a").first.error, 0);
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  int fds = OpenFdCount();
  FailCommitsFromTheNextStatx();
  AllLogCapture capture;
  EXPECT_EQ(Rename(kRootInode, "a", kRootInode, "f").error, 0);
  sqlite3_commit_hook(HarnessDb(), nullptr, nullptr);
  EXPECT_EQ(capture.Count(absl::LogSeverity::kError,
                          "recording it in the cache failed"),
            1)
      << capture.Dump();
  EXPECT_THAT(GetAttr(ctx_, f), IsOk());
  EXPECT_EQ(Cached(kRootInode, "f").first, LookupResult::Kind::kUnknown);
  EXPECT_EQ(OpenFdCount(), fds + 1) << "the held descriptor waits";
  Forget(f, 1);
  EXPECT_EQ(OpenFdCount(), fds) << "the held descriptor is still open";
}

// Row F1513 (review): a removed file neither open nor held is read by its
// handle in phase 3 (ReadRemovedAttrs). A handle that no longer
// decodes, with the row's last link removed, retires the row ...
TEST_F(DirCacheFSTest, AnUnlinkedFileWhoseHandleIsStaleIsForgotten) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  OpenByHandleFailures().push_back(ESTALE);
  EXPECT_EQ(Unlink(kRootInode, "f").error, 0);
  EXPECT_THAT(OpenByHandleFailures(), IsEmpty()) << "no open by handle";
  EXPECT_THAT(GetAttr(ctx_, f).status(), StatusIs(absl::StatusCode::kNotFound));
  EXPECT_EQ(Cached(kRootInode, "f").first, LookupResult::Kind::kNegative);
}

// ... but with another link known (the row's link count above 1), ESTALE
// is no evidence the object is gone (xfs and btrfs answer it for an inode
// they cannot read, as OpenNode says): the row stays, its attributes
// unknown.
TEST_F(DirCacheFSTest, AnUnlinkedFileWithAnotherLinkKeepsItsRowOnEstale) {
  WriteFile(Path("f"));
  ASSERT_THAT(
      BackingLinkat(DirFd::Cwd(), Path("f"), DirFd::Cwd(), Path("g"), 0),
      IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  OpenByHandleFailures().push_back(ESTALE);
  EXPECT_EQ(Unlink(kRootInode, "f").error, 0);
  EXPECT_THAT(OpenByHandleFailures(), IsEmpty()) << "no open by handle";
  ASSERT_OK_AND_ASSIGN(CachedAttr row, GetAttr(ctx_, f));
  EXPECT_FALSE(row.valid);
  EXPECT_EQ(Cached(kRootInode, "f").first, LookupResult::Kind::kNegative);
}

// ... and when the row's link count was already unknown before the unlink
// (a link whose phase 3 never ran: its phase 1 alone), the row stays (review
// F2 of row F1513): that phase 1 counted the link
TEST_F(DirCacheFSTest, AnUnlinkedFileWhoseLinkCountWasUnknownKeepsItsRow) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_THAT(
      BackingLinkat(DirFd::Cwd(), Path("f"), DirFd::Cwd(), Path("g"), 0),
      IsOk());
  {
    ASSERT_OK_AND_ASSIGN(Mutation link, BeginLink(ctx_, f, kRootInode, "g"));
    link.End();
  }
  OpenByHandleFailures().push_back(ESTALE);
  EXPECT_EQ(Unlink(kRootInode, "f").error, 0);
  EXPECT_THAT(OpenByHandleFailures(), IsEmpty()) << "no open by handle";
  ASSERT_OK_AND_ASSIGN(CachedAttr row, GetAttr(ctx_, f));
  EXPECT_FALSE(row.valid);
  EXPECT_EQ(row.st.st_nlink, 1u) << "g's";
}

// The same where a removal holds nothing (BackingFilesystem::
// removal_renames_held_files) and the kernel has the nodeid: ESTALE of a file
// that had two links keeps its row, and the name that is left leads to it. One
// whose count was unknown may lose its last name, so it is hidden, and is held.
TEST_F(DirCacheFSTest, EstaleOfAnUnheldFileKeepsTheRowUnlessItHadOneLink) {
  WriteFile(Path("two"));
  WriteFile(Path("unknown"));
  for (std::string_view name : {"two", "unknown"}) {
    ASSERT_THAT(BackingLinkat(DirFd::Cwd(), Path(name), DirFd::Cwd(),
                              Path(absl::StrCat(name, "_left")), 0),
                IsOk());
  }
  Start();
  HideRemovedFiles();
  for (std::string_view name : {"two", "unknown"}) {
    SCOPED_TRACE(name);
    auto [found, entry] = Lookup(kRootInode, name);
    ASSERT_EQ(found.error, 0);
    InodeId file = static_cast<InodeId>(entry.nodeid);
    bool unknown = name == "unknown";
    if (unknown) {
      // As a LINK whose phase 3 failed leaves it.
      ASSERT_OK_AND_ASSIGN(Mutation link, BeginAttrChange(ctx_, file));
      link.End();
    } else {
      OpenByHandleFailures().push_back(ESTALE);
    }
    EXPECT_EQ(Unlink(kRootInode, name).error, 0);
    EXPECT_THAT(OpenByHandleFailures(), IsEmpty()) << "no open by handle";
    EXPECT_THAT(HiddenIn(source_), IsOkAndHolds(SizeIs(unknown ? 1 : 0)));
    ASSERT_OK_AND_ASSIGN(CachedAttr row, GetAttr(ctx_, file));
    EXPECT_EQ(row.valid, unknown);
    auto [left, attr] = Getattr(file);
    EXPECT_EQ(left.error, 0);
    EXPECT_EQ(attr.nlink, 1u);
    auto [other, same] = Lookup(kRootInode, absl::StrCat(name, "_left"));
    EXPECT_EQ(other.error, 0);
    EXPECT_EQ(same.nodeid, entry.nodeid);
  }
}

// An NFS client that still has the inode opens the handle of a file that is
// gone, and says ESTALE at the statx: the handle is as stale.
TEST_F(DirCacheFSTest, AnEstaleOfTheStatxIsAStaleHandle) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  StatxFailure() = ESTALE;
  ASSERT_OK_AND_ASSIGN(RemovedRead read, ReadRemovedAttrs(ctx_, request_, f));
  EXPECT_TRUE(read.stale);
  EXPECT_FALSE(read.stx.has_value());
  StatxFailure() = EIO;
  EXPECT_EQ(StatusToErrno(ReadRemovedAttrs(ctx_, request_, f).status()), EIO);
}

// A stale handle whose row is kept (another link known) says nothing to the
// identity model: its stale_handle resolve makes the row go next
// (formal/IdentTrace.tla's T_IdResolve), so the kept row's next line, the
// entry reply of its other name, would be refused (review F1 of row F1513).
// Its identity trace runs through //dcfs:dir_cache_fs_trace_test.
TEST_F(DirCacheFSTest, AStaleHandleOfAKeptRowLeavesItsIdentityTrace) {
  WriteFile(Path("f"));
  ASSERT_THAT(
      BackingLinkat(DirFd::Cwd(), Path("f"), DirFd::Cwd(), Path("g"), 0),
      IsOk());
  Start();
  StartTrace(Traced::kIdentities);
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  Forget(f, 1);  // Not held: phase 3 reads it by its handle.
  OpenByHandleFailures().push_back(ESTALE);
  EXPECT_EQ(Unlink(kRootInode, "f").error, 0);
  EXPECT_THAT(OpenByHandleFailures(), IsEmpty()) << "no open by handle";
  auto [again, again_entry] = Lookup(kRootInode, "g");
  ASSERT_EQ(again.error, 0);
  EXPECT_EQ(again_entry.nodeid, entry.nodeid);
}

// The same when the retire runs (the last link known, the handle stale)
// but the row's delete is refused alone (a step of phase 3 that fails by
// itself): the row stays, so no stale_handle resolve may be sent for it,
// or its next identity line (the start's probe, whose reopen finds
// the handle stale) is refused (review D1 of the stale-handle
// fix). Its identity trace runs through //dcfs:dir_cache_fs_trace_test.
TEST_F(DirCacheFSTest, ARefusedRetireLeavesTheIdentityTraceWhole) {
  WriteFile(Path("f"));
  Start();
  StartTrace(Traced::kIdentities);
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  Forget(f, 1);  // Not held: phase 3 reads it by its handle.
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER no_delete BEFORE DELETE ON inodes "
                       "BEGIN SELECT RAISE(ABORT, 'no deletes'); END"),
              IsOk());
  OpenByHandleFailures().push_back(ESTALE);
  AllLogCapture capture;
  EXPECT_EQ(Unlink(kRootInode, "f").error, 0);
  ASSERT_THAT(db_.Exec("DROP TRIGGER no_delete"), IsOk());
  EXPECT_THAT(OpenByHandleFailures(), IsEmpty()) << "no open by handle";
  EXPECT_EQ(capture.Count(absl::LogSeverity::kError,
                          "recording it in the cache failed"),
            1)
      << capture.Dump();
  ASSERT_THAT(GetAttr(ctx_, f), IsOk());
  // The nodeid again: a getattr of its unknown attributes reopens it by
  // its handle (OpenNode), which is stale; with no name to ask, that forgets
  // nothing.
  EXPECT_EQ(Getattr(f).first.error, -ESTALE);
  EXPECT_THAT(GetAttr(ctx_, f), IsOk());
  // Nor does the next start after a crash, which probes the row.
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());
  ASSERT_THAT(Restart("boot"), IsOk());
  EXPECT_THAT(GetAttr(ctx_, f), IsOk());
}

// Step 23.11, rule 1: only a row that the create's phase 3 itself inserts
// is born dirty, durably (Context::dirty.durable), so that BeginWriting on
// it needs no WAL fsync. Here a lookup of the new name (inside the
// create's probe) inserts the row first, born dirty, and a sync point then
// covers the create and clears that row's mark; a crash may still leave
// the row clean, so the writable create's BeginWriting must commit with a
// WAL fsync of its own (formal/known_bugs/borndirty_not_born_here): two in
// all, its phase 1's and BeginWriting's.
TEST_F(DirCacheFSTest, AWritableCreateWhoseRowAFillInsertedSyncsBeginWriting) {
  Start();
  NameToHandleHook() = [&] {
    EXPECT_EQ(Lookup(kRootInode, "f").first.error, 0);
    EXPECT_THAT(SyncWhole(ctx_), IsOk());
  };
  counter_.Reset();
  Created c = Create(kRootInode, "f", O_WRONLY);
  ASSERT_EQ(c.reply.error, 0);
  EXPECT_EQ(counter_.counts().durable_transactions, 2);
  Release(c.id, c.fh);
}

// A backing filesystem that went read-only during the run (by itself, after
// an error) answers syncfs with success without making anything durable: a
// sync point must keep the dirty set (fault_shutdown_test's
// "ro"), which a start over the instance mounted again recovers
// (StopStartTest.AnotherInstanceRecoversTheCarriedRows). Once it is
// writable again a sync point clears it.
TEST_F(DirCacheFSTest, SyncPointKeepsTheDirtySetIfTheBackingWentReadOnly) {
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  ASSERT_EQ(Mkdir(kRootInode, "new").first.error, 0);
  ASSERT_THAT(Dirty(), Contains(kRootInode));
  StatvfsReadOnly() = true;
  for (bool asked : {false, true}) {
    absl::Status synced = asked ? SyncBacking(ctx_, request_) : SyncDirty(ctx_);
    EXPECT_THAT(GetErrnoFromStatus(synced), IsOkAndHolds(EROFS));
    EXPECT_THAT(synced, StatusIs(absl::StatusCode::kPermissionDenied,
                                 HasSubstr("read-only")));
    EXPECT_THAT(Dirty(), Contains(kRootInode));
  }
  StatvfsReadOnly() = false;
  EXPECT_THAT(SyncWhole(ctx_), IsOk());
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(testing::IsEmpty()));
}

// A source read-only at the start but remounted read-write during the run
// can lose changes again: the exemption ends at the first sync point that
// finds it writable, and a later one that finds it read-only fails.
TEST_F(DirCacheFSTest, ReadOnlyAtStartExemptionEndsOnceWritable) {
  Start();
  ctx_.source_read_only_at_start = true;
  ASSERT_EQ(Mkdir(kRootInode, "old").first.error, 0);
  EXPECT_THAT(SyncDirty(ctx_), IsOk());  // Found writable.
  ASSERT_EQ(Mkdir(kRootInode, "new").first.error, 0);
  StatvfsReadOnly() = true;
  EXPECT_THAT(GetErrnoFromStatus(SyncDirty(ctx_)), IsOkAndHolds(EROFS));
  EXPECT_THAT(Dirty(), Contains(kRootInode));
}

// An ext4 that stopped (FS_IOC_SHUTDOWN, or its own error under
// errors=remount-ro) answers syncfs with success on Linux 6.12 while making
// nothing durable, and fails every fsync. Here syncfs is the real one, the
// Context says the kernel is such a 6.12 whatever the guest runs, and the
// source's fsync fails as a stopped ext4's does: the sync point must keep the
// dirty set (which a start over the instance mounted again recovers), and
// once an fsync succeeds again a sync point clears it.
TEST_F(DirCacheFSTest, SyncPointKeepsTheDirtySetIfTheBackingFailsFsync) {
  scheme_ = SyncScheme::kEachObjectAndAsk;
  Start();
  ctx_.syncfs_fails_if_stopped = false;
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  ASSERT_EQ(Mkdir(kRootInode, "new").first.error, 0);
  ASSERT_THAT(Dirty(), Contains(kRootInode));
  ASSERT_OK_AND_ASSIGN(struct stat source,
                       BackingFstatat(DirFd::Cwd(), source_));
  FsyncFailsFor() = source.st_ino;
  for (bool asked : {false, true}) {
    EXPECT_THAT(GetErrnoFromStatus(asked ? SyncBacking(ctx_, request_)
                                         : SyncDirty(ctx_)),
                IsOkAndHolds(EIO));
    EXPECT_THAT(Dirty(), Contains(kRootInode));
  }
  FsyncFailsFor() = 0;
  EXPECT_THAT(SyncWhole(ctx_), IsOk());
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(testing::IsEmpty()));
}

// A program's sync of one read-only from the start is answered OK, as natively,
// with no fsync, which a read-only filesystem may not have (erofs has none of a
// directory, fs/erofs/dir.c:125, so fsync fails with EINVAL: fs/sync.c:182;
// both Linux v7.3-rc7).
TEST_F(DirCacheFSTest, ASyncOfASourceReadOnlyFromTheStartIsOkWithNoFsync) {
  scheme_ = SyncScheme::kEachObjectAndAsk;
  Start();
  ctx_.syncfs_fails_if_stopped = false;  // As on 6.12: the fsync is due.
  ctx_.source_read_only_at_start = true;
  StatvfsReadOnly() = true;
  ASSERT_OK_AND_ASSIGN(struct stat source,
                       BackingFstatat(DirFd::Cwd(), source_));
  FsyncFailsFor() = source.st_ino;
  ASSERT_THAT(Dirty(), IsEmpty());
  EXPECT_THAT(SyncBacking(ctx_, request_), IsOk());
  EXPECT_THAT(SyncDirty(ctx_), IsOk());
}

// One read-only from the start that took a change since (an administrator made
// it writable), and is read-only again before any sync point: an error may have
// kept the change from the disk, so a program's sync fails.
TEST_F(DirCacheFSTest, ASyncOfASourceThatTookAChangeSinceTheStartFails) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  int nodump = FS_NODUMP_FL;
  std::string flags(reinterpret_cast<const char *>(&nodump), sizeof(nodump));
  auto make = [this] { return Mkdir(kRootInode, "new").first.error; };
  auto open_to_write = [this, f] {
    auto [reply, opened] = Open(f, O_RDWR);
    return reply.error != 0 ? reply.error : Release(f, opened).error;
  };
  auto set_flags = [this, f, &flags] {
    return Ioctl(f, FS_IOC_SETFLAGS, flags, 0, 0).error;
  };
  for (absl::FunctionRef<int()> change :
       std::to_array<absl::FunctionRef<int()>>(
           {make, open_to_write, set_flags})) {
    ctx_.source_read_only_at_start = true;
    StatvfsReadOnly() = false;
    EXPECT_EQ(change(), 0);
    StatvfsReadOnly() = true;
    EXPECT_THAT(GetErrnoFromStatus(SyncBacking(ctx_, request_)),
                IsOkAndHolds(EROFS));
  }
  StatvfsReadOnly() = false;
}

// A generation that is the source's own may be 0: mkfs.ext4's lost+found's is.
TEST_F(DirCacheFSTest, AnObjectOfGenerationZeroIsServed) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_THAT(
      db_.Exec(absl::StrCat("UPDATE inodes SET fuse_gen = 0 WHERE id = ", f)),
      IsOk());
  auto [lookup, entry] = Lookup(kRootInode, "f");
  EXPECT_EQ(lookup.error, 0);
  EXPECT_EQ(entry.generation, 0U);
}

// The exemption itself: DESTROY with a file still open for writing (a lazy
// unmount, a SIGTERM) passes, although Destroy emptied written_ and ended
// the file's writes while its opens are still counted.
TEST_F(DirCacheFSTest, DestroyWithAFileStillOpenForWriting) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_EQ(Open(f, O_RDWR).first.error, 0);
  EndSession(se_);  // Would abort on a violation.
  se_ = nullptr;
  EXPECT_EQ(fs_->bookkeeping().WrittenEntries(), 0u);
}

// DESTROY with a removed object open for writing (its last link gone, the
// kernel still holding its nodeid): it has no row for DESTROY's phase 1 to
// mark, which is no failure, so its writes end there as any other's.
TEST_F(DirCacheFSTest, DestroyEndsTheWritesOfARemovedObject) {
  WriteFile(Path("f"));
  WriteFile(Path("g"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Rename(kRootInode, "g", kRootInode, "f").error, 0);
  ASSERT_EQ(Release(f, fh).error, 0);
  ASSERT_THAT(GetAttr(ctx_, f).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
  ASSERT_EQ(Open(f, O_WRONLY).first.error, 0);
  ASSERT_TRUE(fs_->bookkeeping().IsOpenForWrite(f));
  EXPECT_EQ(Send(FUSE_DESTROY, 0, "").error, 0);
  EXPECT_FALSE(fs_->bookkeeping().IsOpenForWrite(f));
}

// A check whose update of the checker's view of the dirty table fails (a
// read the cache's storage refuses) leaves it unknown, and the next request's
// end reads the table whole: a row the failed update was to see, under a
// flag forged false, is found then.
TEST_F(DirCacheFSTest, AFailedReadOfADirtyRowIsRedoneAtTheNextRequest) {
  Start();
  checker_->RecordViolations(true);
  ASSERT_EQ(Getattr(kRootInode).first.error, 0);  // The table is read.
  ASSERT_THAT(
      db_.Exec("INSERT INTO dirty VALUES (1, 'mutation', 1, 0, 1, 0, NULL)"),
      IsOk());
  {
    // The update, as the pages of the table are refused.
    PreadFailsFor() = {DbInode(), WalInode()};
    sqlite3_db_release_memory(db_.Get());
    EXPECT_THAT(checker_->CheckChanged(ctx_, Book(), {}), Not(IsOk()));
    PreadFailsFor().clear();
  }
  ctx_.dirty.any = false;  // False, over the row the update could not read.
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);
  EXPECT_THAT(checker_->violations(),
              Contains(HasSubstr("dirty-set: Context::dirty.any is false")));
  ctx_.dirty.any = true;
}

// --- 8.2: survivors of the first mutation run (tools/mutation) -----------

// A tmpfile whose create fails after its row was recorded takes the row
// back (ForgetRemoved). Here the row is already gone by then (invalidated
// meanwhile): "already gone is fine", the create's own error is replied and
// the undo reports nothing.
TEST_F(DirCacheFSTest, TmpfileUndoToleratesARowThatIsAlreadyGone) {
  Start();
  // RecordTmpfile's probe calls name_to_handle_at after its own statx; the next
  // statx is the reply's attribute refresh, which fails; just before it the row
  // goes.
  NameToHandleHook() = [&] {
    StatxHook() = [&] {
      ASSERT_THAT(db_.Exec("DELETE FROM inodes WHERE id <> 1"), IsOk());
      StatxFailure() = EIO;
    };
  };
  WarningCapture capture;
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  EXPECT_EQ(tmp.reply.error, -EIO);
  // (The create's own error is logged too, at ERROR, when replied.)
  EXPECT_THAT(capture.lines, Not(Contains(HasSubstr("Tmpfile undo"))))
      << absl::StrJoin(capture.lines, "\n");
}

// Trace validation of a copy_file_range: the files' trace (formal/reval.tla)
// has its open, write and releases. (A missing End of the copy's mutation is
// not in any trace: neither model has an event for the end of an attribute
// change, so no fault build can make validation reject it; the proof
// //tools/parser_proof:change_copy_two_files_proof_test is what catches it.)
TEST_F(DirCacheFSTest, TraceScenarioCopyFileRange) {
  WriteFile(Path("src"));
  AppendToFile(Path("src"), "0123456789");
  WriteFile(Path("dst"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId src, Id("src"));
  ASSERT_OK_AND_ASSIGN(InodeId dst, Id("dst"));

  StartTrace();  // and the files' (formal/reval.tla)
  auto [in, in_fh] = Open(src, O_RDONLY);
  auto [out, out_fh] = Open(dst, O_WRONLY);
  ASSERT_EQ(in.error, 0);
  ASSERT_EQ(out.error, 0);
  EXPECT_EQ(CopyFileRange(src, in_fh, dst, out_fh, 100), 10);
  EXPECT_EQ(Release(dst, out_fh).error, 0);
  EXPECT_EQ(Release(src, in_fh).error, 0);
}

// What lseek(2) answers on the native `fd`: the offset, or the errno negated.
int64_t NativeLseek(const FileDescriptor &fd, off_t offset, int whence) {
  absl::StatusOr<off_t> result = BackingLseek(fd, offset, whence);
  if (!result.ok()) return -StatusToErrno(result.status());
  return *result;
}

// chosen: a file of this size, with a block of data at each end and a hole
// between, as a copy by data ranges walks it.
constexpr off_t kLseekSize = 1 << 20;
constexpr off_t kLseekBlock = 4096;

// Makes the file `path`: kLseekSize long, a block of data at each end.
void MakeSparseFile(const std::string &path) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                       syscalls::open(path, O_RDWR | O_CREAT | O_EXCL, 0644));
  ASSERT_THAT(BackingFtruncate(fd, kLseekSize), IsOk());
  std::string block(kLseekBlock, 'x');
  ASSERT_THAT(BackingPwrite(fd, block.data(), block.size(), 0).status(),
              IsOk());
  ASSERT_THAT(
      BackingPwrite(fd, block.data(), block.size(), kLseekSize - kLseekBlock)
          .status(),
      IsOk());
}

// lseek's SEEK_DATA and SEEK_HOLE on an open file that dcfs passes through
// (read-only here: the harness grants no passthrough, and dcfs answers for a
// writable open itself then: tools/parser_proof's ask_lseek)
// are the backing filesystem's answers, from every kind of offset: in data,
// in the hole, in the last data, at the end. The kernel answers them itself,
// as a file with no holes, when the daemon has no lseek operation
// (fs/fuse/file.c: fuse_lseek). Each answer, ENXIO past the last data
// included, is compared with the backing's, which depends on the disk's
// extents.
TEST_F(DirCacheFSTest, LseekSeeksDataAndHolesAsTheBackingDoes) {
  MakeSparseFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_OK_AND_ASSIGN(FileDescriptor native,
                       syscalls::open(Path("f"), O_RDONLY));

  int64_t hole = NativeLseek(native, 0, SEEK_HOLE);
  ASSERT_GT(hole, 0) << "the test's disk keeps no holes";
  ASSERT_LT(hole, kLseekSize) << "the test's disk keeps no holes";
  for (off_t offset : {off_t{0}, off_t{1}, hole, kLseekSize / 2,
                       kLseekSize - kLseekBlock, kLseekSize - 1, kLseekSize}) {
    for (int whence : {SEEK_DATA, SEEK_HOLE}) {
      EXPECT_EQ(Lseek(f, fh, offset, whence),
                NativeLseek(native, offset, whence))
          << (whence == SEEK_DATA ? "SEEK_DATA" : "SEEK_HOLE") << " at "
          << offset;
    }
  }
  // From inside the hole: the next data, and the same offset.
  EXPECT_GT(Lseek(f, fh, kLseekSize / 2, SEEK_DATA), kLseekSize / 2);
  EXPECT_EQ(Lseek(f, fh, kLseekSize / 2, SEEK_HOLE), kLseekSize / 2);
  // Past the end, and not a whence the kernel sends.
  EXPECT_EQ(Lseek(f, fh, kLseekSize + 1, SEEK_HOLE), -ENXIO);
  EXPECT_EQ(Lseek(f, fh, 0, 12345), -EINVAL);
  EXPECT_EQ(Release(f, fh).error, 0);
}

// A file removed while it is open is seeked as before: its shared backing fd
// outlives the name, and answers as a native descriptor opened before the
// unlink does.
TEST_F(DirCacheFSTest, LseekOfAnOpenFileRemovedSeeksAsBefore) {
  MakeSparseFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_OK_AND_ASSIGN(FileDescriptor native,
                       syscalls::open(Path("f"), O_RDONLY));
  ASSERT_EQ(Unlink(kRootInode, "f").error, 0);
  for (off_t offset :
       {off_t{0}, kLseekSize / 2, kLseekSize - kLseekBlock, kLseekSize}) {
    for (int whence : {SEEK_DATA, SEEK_HOLE}) {
      EXPECT_EQ(Lseek(f, fh, offset, whence),
                NativeLseek(native, offset, whence))
          << (whence == SEEK_DATA ? "SEEK_DATA" : "SEEK_HOLE") << " at "
          << offset;
    }
  }
  EXPECT_EQ(Release(f, fh).error, 0);
}

// A MKNOD's device number and type, a SYMLINK's target (a long one, and a
// name of multi-byte characters), a SETXATTR's value with a NUL inside, and a
// STATFS of a directory that is neither the root nor a stub, reach the backing
// as the request carries them.
TEST_F(DirCacheFSTest, MknodSymlinkSetxattrAndStatfsCarryTheirArguments) {
  constexpr unsigned kMajor = 3;
  constexpr unsigned kMinor = 9;
  constexpr size_t kLongTarget = 200;
  constexpr unsigned kMinorBits = 8;  // The kernel's new_encode_dev.
  constexpr size_t kValueSize = 3;
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));

  struct fuse_mknod_in node = {};
  node.mode = S_IFCHR | S_IRUSR | S_IWUSR;
  node.rdev = (kMajor << kMinorBits) | kMinor;
  std::string node_body;
  AppendBytes(node_body, node);
  node_body += NameBody("dev");
  ASSERT_EQ(Send(FUSE_MKNOD, static_cast<uint64_t>(d), node_body).error, 0);
  ASSERT_OK_AND_ASSIGN(struct stat made,
                       BackingFstatat(DirFd::Cwd(), Path("d/dev")));
  EXPECT_TRUE(S_ISCHR(made.st_mode));
  EXPECT_EQ(made.st_rdev, makedev(kMajor, kMinor));

  std::string target(kLongTarget, 'x');
  std::string name = "l\xc3\xafnk-\xe2\x82\xac";
  ASSERT_EQ(Send(FUSE_SYMLINK, static_cast<uint64_t>(d),
                 NameBody(name) + NameBody(target))
                .error,
            0);
  std::string read_back(kLongTarget + 1, '\0');
  ASSERT_OK_AND_ASSIGN(size_t length,
                       BackingReadlinkat(DirFd::Cwd(), Path("d/" + name),
                                         read_back.data(), read_back.size()));
  EXPECT_EQ(read_back.substr(0, length), target);

  std::string value("a\0b", kValueSize);
  ASSERT_EQ(Setxattr(f, "user.nul", value).error, 0);
  char buf[kValueSize + 1] = {};
  ASSERT_THAT(BackingGetxattr(Path("f"), "user.nul", buf, sizeof(buf)),
              IsOkAndHolds(value.size()));
  EXPECT_EQ(std::string(buf, value.size()), value);

  ASSERT_OK_AND_ASSIGN(
      FileDescriptor root_fd,
      BackingOpenat(DirFd::Cwd(), source_, O_RDONLY | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(struct statfs backing, BackingFstatfs(root_fd));
  Reply stats = Send(FUSE_STATFS, static_cast<uint64_t>(d), "");
  ASSERT_EQ(stats.error, 0);
  struct fuse_statfs_out out{};
  ASSERT_GE(stats.payload.size(), sizeof(out));
  ReadBytes(stats.payload, out);
  EXPECT_EQ(out.st.bsize, static_cast<uint32_t>(backing.f_bsize));
  EXPECT_EQ(out.st.blocks, static_cast<uint64_t>(backing.f_blocks));
  EXPECT_EQ(out.st.namelen, static_cast<uint32_t>(backing.f_namelen));
}

// A request that needs a directory's attributes refreshes them though it is
// interrupted: a GETATTR, an OPENDIR, a LOOKUP of "." and one of ".." (from a
// directory, and from a boundary stub).
TEST_F(DirCacheFSTest, AnInterruptedRequestRefreshesWhatItNeeds) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d/e"), 0755), IsOk());
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d/mp"), 0755), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  FakeSubvolume("d/mp");
  ASSERT_OK_AND_ASSIGN(InodeId e, Id("e", d));
  auto [mp, mp_entry] = Lookup(d, "mp");
  ASSERT_EQ(mp.error, 0);
  InodeId stub = static_cast<InodeId>(mp_entry.nodeid);
  FakeInterrupts interrupts;
  ctx_.interrupts = &interrupts;
  interrupts.at = 1;
  CountBackingCalls opens("open_by_handle_at");
  observers_->Add(&opens);
  std::vector<std::pair<std::string, absl::AnyInvocable<int()>>> requests;
  requests.emplace_back("getattr", [&] { return Getattr(d).first.error; });
  requests.emplace_back("opendir", [&] { return Opendir(d).error; });
  requests.emplace_back("lookup of .",
                        [&] { return Lookup(d, ".").first.error; });
  requests.emplace_back("lookup of ..",
                        [&] { return Lookup(e, "..").first.error; });
  requests.emplace_back("lookup of .. from a stub",
                        [&] { return Lookup(stub, "..").first.error; });
  for (auto &[what, request] : requests) {
    ASSERT_THAT(MarkAttrsUnknown(ctx_, d), IsOk());
    opens.count = 0;
    EXPECT_EQ(request(), 0) << what;
    EXPECT_GE(opens.count, 1) << what;
    ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, d));
    EXPECT_TRUE(attr.valid) << what;
  }
  observers_->Remove(&opens);
  ctx_.interrupts = &NoInterrupts();
}

// Interrupted once its syscall has run (here: during its phase 3), a
// mutation completes and replies success: the change exists.
TEST_F(DirCacheFSTest, MutationInterruptedAfterItsSyscallCompletes) {
  WriteFile(Path("f"));
  Start();
  ASSERT_THAT(List(kRootInode, false), IsOk());  // f cached, no lookup.
  FakeInterrupts interrupts;
  ctx_.interrupts = &interrupts;
  StartTrace();
  // The first open by handle comes after the interruption point: the backing
  // unlink's or phase 3's.
  OpenByHandleHook() = [&] { interrupts.at = 1; };
  EXPECT_EQ(Unlink(kRootInode, "f").error, 0);
  EXPECT_NE(interrupts.at, 0) << "the hook did not run";
  EXPECT_THAT(BackingFstatat(DirFd::Cwd(), Path("f")).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
  EXPECT_EQ(Cached(kRootInode, "f").first, LookupResult::Kind::kNegative);
  ctx_.interrupts = &NoInterrupts();
}

// main.cc gives the DirCacheFS its FUSE device (set_device) before the loop
// serves: an open or a tmpfile, which may register a backing file on it,
// served without one fails its RET_CHECK (a failed invariant, answered as
// any internal error is: ELIBBAD, StatusToErrno) and asks the kernel
// nothing.
TEST_F(DirCacheFSTest, AnOpenOrTmpfileWithNoDeviceFailsItsRetCheck) {
  WriteFile(Path("f"));
  Start();
  Passthrough().enabled = true;
  // A start after a stop (Start(true)), but the session's device is never
  // given to the DirCacheFS.
  EndSession(se_);
  ASSERT_OK_AND_ASSIGN(absl::Time started, ctx_.now().ToStatusOr());
  fs_ = std::make_unique<DirCacheFS>(ctx_, options_, started);
  se_ = AddSession(Dispatch(fs_.get()));
  ASSERT_NE(se_, nullptr);
  ASSERT_EQ(Send(FUSE_INIT, 0, init_body_).error, 0);
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  int internal = -StatusToErrno(absl::InternalError("RET_CHECK"));
  EXPECT_EQ(Open(f, O_RDONLY).first.error, internal);
  EXPECT_EQ(Tmpfile(kRootInode, O_RDWR).reply.error, internal);
  EXPECT_EQ(Passthrough().asked, 0);
}

// FORGET and BATCH_FORGET reply with fuse_reply_none, once: nothing is
// written to the device, and nothing is logged.
TEST_F(DirCacheFSTest, ForgetRepliesOnceAndLogsNothing) {
  WriteFile(Path("f"));
  WriteFile(Path("g"));
  Start();
  auto [lf, ef] = Lookup(kRootInode, "f");
  auto [lg, eg] = Lookup(kRootInode, "g");
  ASSERT_EQ(lf.error, 0);
  ASSERT_EQ(lg.error, 0);
  WarningCapture capture;
  const uint64_t forget = NextUnique();
  Forget(static_cast<InodeId>(ef.nodeid), 1);
  const uint64_t batch = NextUnique();
  BatchForget({{static_cast<InodeId>(eg.nodeid), 1}});
  EXPECT_EQ(TakeReply(forget).error, -EIO) << "a reply was written";
  EXPECT_EQ(TakeReply(batch).error, -EIO) << "a reply was written";
  EXPECT_THAT(capture.lines, ::testing::IsEmpty());
}

// FuseRequest on live requests: a session of the test's own handlers, each
// wrapping its request in a FuseRequest.
struct LiveReplies {
  absl::Status first;
  absl::Status second;
  DirCacheFS *absl_nullable fs = nullptr;
};
LiveReplies &Live() {
  static absl::NoDestructor<LiveReplies> live;
  return *live;
}

// The test's own handlers: a GETATTR replies twice, a STATFS first calls
// ReplyFailure with an OK status, and a FORGET and a BATCH_FORGET reply
// before handing the request to DirCacheFS.
class LiveHandler final : public RequestHandler {
 public:
  void Serve(const DecodedRequest &request, ReplySink &sink) override {
    FuseRequest fr(sink, request);
    OwnRequest state;
    auto node = static_cast<InodeId>(request.header.nodeid);
    if (std::holds_alternative<GetattrRequest>(request.body)) {
      Live().first = fr.ReplyErrno(ENOENT);
      Live().second = fr.ReplyErrno(0);
    } else if (std::holds_alternative<StatfsRequest>(request.body)) {
      Live().first = fr.ReplyFailure(absl::OkStatus());
      Live().second = fr.ReplyErrno(EPERM);
    } else if (const auto *forget = std::get_if<ForgetRequest>(&request.body)) {
      fr.ReplyNone();
      Live().fs->Forget(state, fr, node, forget->nlookup);
    } else if (const auto *batch =
                   std::get_if<BatchForgetRequest>(&request.body)) {
      fr.ReplyNone();
      Live().fs->ForgetMulti(state, fr, batch->forgets);
    } else {
      ADD_FAILURE() << "opcode " << request.header.opcode
                    << " sent to the live session";
      fr.ReplyUnsupported().IgnoreError();
    }
  }
  bool AfterRequest() override { return false; }
  bool ForgetsFirst() const override { return false; }
  // The live session's INIT and end are DirCacheFS's, as the daemon's.
  absl::StatusOr<InitChoice> Init(const InitOffer &offer) override {
    return Live().fs->Init(offer);
  }
  void Destroy() override { FuseDispatch(*Live().fs).Destroy(); }
};

class FuseRequestLiveTest : public DirCacheFSTest {
 protected:
  // A session served by LiveHandler; it has seen FUSE_INIT.
  TestSession *LiveSession() {
    Live().fs = fs_.get();
    TestSession *se = NewSession(fs_.get(), &live_);
    if (se == nullptr) return nullptr;
    QueueInit();
    QueueDeviceGone();
    // INIT served, then the device's end; the tests go on sending on it
    // (SendOn).
    EXPECT_THAT(LoopFor(se).Run(), IsOk());
    return se;
  }

 private:
  LiveHandler live_;
};

// A request replied to twice: the first reply goes to the kernel, the second
// is refused (Internal) instead of reaching libfuse with a freed request.
TEST_F(FuseRequestLiveTest, ReplyOnASpentRequestFailsRatherThanCrashing) {
  Start();
  TestSession *se = LiveSession();
  ASSERT_NE(se, nullptr);
  struct fuse_getattr_in in = {};
  std::string body;
  AppendBytes(body, in);
  EXPECT_EQ(SendOn(se, FUSE_GETATTR, kRootInode, body).error, -ENOENT);
  EXPECT_THAT(Live().first, IsOk());
  EXPECT_EQ(Live().second.code(), absl::StatusCode::kInternal);
  EndSession(se);
}

// ReplyFailure with an OK status is refused without consuming the request,
// which a later reply still answers.
TEST_F(FuseRequestLiveTest, ReplyFailureRejectsAnOkStatus) {
  Start();
  TestSession *se = LiveSession();
  ASSERT_NE(se, nullptr);
  EXPECT_EQ(SendOn(se, FUSE_STATFS, kRootInode, "").error, -EPERM);
  EXPECT_EQ(Live().first.code(), absl::StatusCode::kInternal);
  EXPECT_THAT(Live().second, IsOk());
  EndSession(se);
}

// A FORGET handed a request already replied to (a bug in its caller): the
// single-reply invariant keeps a second fuse_reply_none from libfuse's freed
// request, and DirCacheFS, which has no reply to carry the failure in, logs
// it once. The same for BATCH_FORGET.
TEST_F(FuseRequestLiveTest, ForgetOfASpentRequestLogsOnce) {
  WriteFile(Path("f"));
  Start();
  auto [looked_up, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(looked_up.error, 0);
  auto [again, entry_again] = Lookup(kRootInode, "f");
  ASSERT_EQ(again.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  TestSession *se = LiveSession();
  ASSERT_NE(se, nullptr);
  WarningCapture capture;
  ForgetOn(se, f, 1);
  BatchForgetOn(se, {{f, 1}});
  EXPECT_THAT(capture.lines, ElementsAre(HasSubstr("already replied"),
                                         HasSubstr("already replied")))
      << absl::StrJoin(capture.lines, "\n");
  EndSession(se);
}

// The kernel sends ACCESS only when default_permissions is not in effect
// (fuse_permission, fs/fuse/dir.c). dcfs checks no permissions itself, so
// one arriving is denied, loudly: ENOSYS would make the kernel allow every
// later access(2) without asking (fc->no_access). One on a mountpoint's
// directory is denied too, not told that the directory is read-only as a
// change is. No other test in this process may send an ACCESS: the line is
// logged at most once a minute, whichever test's it is (TransactionCountTest,
// which sends one, has a target of its own).
TEST_F(DirCacheFSTest, AccessFailsClosed) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("mp"), 0755), IsOk());
  ctx_.mountpoints.names.insert("mp");
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "mp");
  ASSERT_EQ(lookup.error, 0);
  WarningCapture capture;
  struct fuse_access_in in = {};
  in.mask = R_OK;
  std::string body;
  AppendBytes(body, in);
  EXPECT_EQ(Send(FUSE_ACCESS, kRootInode, body).error, -EACCES);
  EXPECT_THAT(capture.lines,
              Contains(HasSubstr(
                  "ACCESS received: default_permissions is not in effect")))
      << absl::StrJoin(capture.lines, "\n");
  EXPECT_EQ(Send(FUSE_ACCESS, entry.nodeid, body).error, -EACCES);
}

// A mkdir whose syscall fails (EEXIST, a step the model has) replies its own
// error though it is interrupted, and looks at the name again as it always
// does, traced.
TEST_F(DirCacheFSTest, AnInterruptedFailureIsReplied) {
  WriteFile(Path("a"));
  WriteFile(Path("b"));
  Start();
  ASSERT_THAT(List(kRootInode, false), IsOk());
  FakeInterrupts interrupts;
  ctx_.interrupts = &interrupts;
  interrupts.at = 1;
  StartTrace();
  EXPECT_EQ(Mkdir(kRootInode, "a").first.error, -EEXIST);
  EXPECT_EQ(Cached(kRootInode, "a").first, LookupResult::Kind::kFound);
  EXPECT_EQ(Rename2(kRootInode, "a", kRootInode, "b", RENAME_NOREPLACE).error,
            -EEXIST);
  EXPECT_EQ(Cached(kRootInode, "a").first, LookupResult::Kind::kFound);
  EXPECT_EQ(Cached(kRootInode, "b").first, LookupResult::Kind::kFound);
  ctx_.interrupts = &NoInterrupts();
}

// What an interruption point drains besides the interrupt: the first other
// message ends the drain (one read ahead, the rest left to the kernel) and is
// served after the interrupted request (SessionLoop::Run).
TEST_F(DirCacheFSTest, DrainedRequestIsServedAfterTheInterruptedOne) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  constexpr int kFiles = 40;
  for (int i = 0; i < kFiles; ++i) WriteFile(Path(absl::StrCat("d/f", i)));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  SessionLoop &loop = LoopFor(se_);
  ctx_.interrupts = &loop;
  UniqueRecorder recorder;
  observers_->Add(&recorder);
  const uint64_t readdir = NextUnique();
  struct fuse_getattr_in getattr_in = {};
  std::string getattr_body;
  AppendBytes(getattr_body, getattr_in);
  uint64_t first = 0, second = 0;
  NameToHandleHook() = [&] {
    QueueInterrupt(readdir);
    first = QueueRequest(FUSE_GETATTR, kRootInode, getattr_body);
    second = QueueRequest(FUSE_GETATTR, static_cast<uint64_t>(d), getattr_body);
  };
  // The readdir is the outer request, served under its unique.
  EXPECT_THAT(List(d, true), IsOkAndHolds(Not(IsEmpty())));
  EXPECT_THAT(recorder.begun, ::testing::Contains(readdir));
  // The interrupt and the first GETATTR were read; the second was not.
  EXPECT_EQ(KernelReadsLeft(), 1u);
  EXPECT_EQ(TakeReply(first).error, -EIO);  // not served yet
  QueueDeviceGone();
  // The loop serves the queued GETATTR, then reads the next one, then the
  // device's end.
  EXPECT_THAT(loop.Run(), IsOk());
  EXPECT_EQ(TakeReply(first).error, 0);
  EXPECT_EQ(TakeReply(second).error, 0);
  // Each queued request began under its own unique.
  EXPECT_THAT(recorder.begun, ::testing::IsSupersetOf({first, second}));
  observers_->Remove(&recorder);
  ctx_.interrupts = &NoInterrupts();
}

// A request that changes something, or makes a change durable, is carried out
// though it is interrupted from its arrival, as on a local disk: a signal ends
// none of these syscalls there once it is made.
class InterruptedChangeTest;

struct InterruptedChange {
  std::string name;
  // Sends the request (handles opened before are in `fh`); its reply.
  Reply (*send)(DirCacheFSTest &, InodeId f, uint64_t fh, uint64_t fh2);
  bool needs_open = false;  // f open O_RDWR (fh), g O_RDWR (fh2)
};

class InterruptedChangeTest
    : public DirCacheFSTest,
      public ::testing::WithParamInterface<InterruptedChange> {
 public:
  using DirCacheFSTest::Chmod;
  using DirCacheFSTest::CopyFileRange;
  using DirCacheFSTest::Fsyncdir;
  using DirCacheFSTest::Ioctl;
  using DirCacheFSTest::Link;
  using DirCacheFSTest::Open;
  using DirCacheFSTest::Path;
  using DirCacheFSTest::Rename;
  using DirCacheFSTest::Send;
  using DirCacheFSTest::Setxattr;

  // Expects the backing filesystem to have the change of that name, if it
  // shows one.
  void ExpectHappened(std::string_view change) {
    std::string f = Path("f");
    std::vector<uint8_t> value(1);
    if (change == "rename") {
      EXPECT_THAT(BackingFstatat(DirFd::Cwd(), Path("h")), IsOk());
      EXPECT_EQ(ErrnoOf(BackingFstatat(DirFd::Cwd(), f).status()), ENOENT);
    } else if (change == "link") {
      EXPECT_THAT(BackingFstatat(DirFd::Cwd(), Path("l")), IsOk());
    } else if (change == "setattr") {
      ASSERT_OK_AND_ASSIGN(struct stat st, BackingFstatat(DirFd::Cwd(), f));
      EXPECT_EQ(st.st_mode & ALLPERMS, kNewMode);
    } else if (change == "setxattr") {
      EXPECT_THAT(BackingGetxattr(f, "user.new", value.data(), value.size()),
                  IsOkAndHolds(1));
    } else if (change == "removexattr") {
      EXPECT_EQ(
          ErrnoOf(BackingGetxattr(f, "user.old", value.data(), value.size())
                      .status()),
          ENODATA);
    } else if (change == "write") {
      EXPECT_EQ(ReadWholeFile(f), "xello");
    } else if (change == "fallocate") {
      ASSERT_OK_AND_ASSIGN(struct stat st, BackingFstatat(DirFd::Cwd(), f));
      EXPECT_EQ(st.st_size, kGrownSize);
    } else if (change == "copy_file_range") {
      EXPECT_EQ(ReadWholeFile(f), "helloworld");
    }
  }
  static constexpr mode_t kNewMode = 0600;
  static constexpr int64_t kGrownSize = 1 << 20;
  // What f and g hold before the change.
  static constexpr std::string_view kOfF = "hello";
  static constexpr std::string_view kOfG = "world";
};

const InterruptedChange kInterruptedChanges[] = {
    {
        .name = "rename",
        .send =
            [](DirCacheFSTest &t, InodeId, uint64_t, uint64_t) {
              return static_cast<InterruptedChangeTest &>(t).Rename(
                  kRootInode, "f", kRootInode, "h");
            },
    },
    {
        .name = "link",
        .send =
            [](DirCacheFSTest &t, InodeId f, uint64_t, uint64_t) {
              return static_cast<InterruptedChangeTest &>(t).Link(f, kRootInode,
                                                                  "l");
            },
    },
    {
        .name = "setattr",
        .send =
            [](DirCacheFSTest &t, InodeId f, uint64_t, uint64_t) {
              return static_cast<InterruptedChangeTest &>(t).Chmod(
                  f, S_IFREG | InterruptedChangeTest::kNewMode);
            },
    },
    {
        .name = "setxattr",
        .send =
            [](DirCacheFSTest &t, InodeId f, uint64_t, uint64_t) {
              return static_cast<InterruptedChangeTest &>(t).Setxattr(
                  f, "user.new", "v");
            },
    },
    {
        .name = "removexattr",
        .send =
            [](DirCacheFSTest &t, InodeId f, uint64_t, uint64_t) {
              std::string name = "user.old";
              name.push_back('\0');
              return static_cast<InterruptedChangeTest &>(t).Send(
                  FUSE_REMOVEXATTR, static_cast<uint64_t>(f), name);
            },
    },
    {.name = "write",
     .send =
         [](DirCacheFSTest &t, InodeId f, uint64_t fh, uint64_t) {
           struct fuse_write_in in = {};
           in.fh = fh;
           in.size = 1;
           return static_cast<InterruptedChangeTest &>(t).Send(
               FUSE_WRITE, static_cast<uint64_t>(f), FuseBody(in, "x"));
         },
     .needs_open = true},
    {.name = "fallocate",
     .send =
         [](DirCacheFSTest &t, InodeId f, uint64_t fh, uint64_t) {
           struct fuse_fallocate_in in = {};
           in.fh = fh;
           in.length = InterruptedChangeTest::kGrownSize;
           return static_cast<InterruptedChangeTest &>(t).Send(
               FUSE_FALLOCATE, static_cast<uint64_t>(f), FuseBody(in));
         },
     .needs_open = true},
    {.name = "copy_file_range",
     .send =
         [](DirCacheFSTest &t, InodeId f, uint64_t fh, uint64_t fh2) {
           struct fuse_copy_file_range_in in = {};
           in.fh_in = fh2;
           in.nodeid_out = static_cast<uint64_t>(f);
           in.fh_out = fh;
           in.len = InterruptedChangeTest::kOfG.size();
           in.off_out = InterruptedChangeTest::kOfF.size();
           return static_cast<InterruptedChangeTest &>(t).Send(
               FUSE_COPY_FILE_RANGE, static_cast<uint64_t>(f), FuseBody(in));
         },
     .needs_open = true},
    {.name = "ioctl",
     .send =
         [](DirCacheFSTest &t, InodeId f, uint64_t /*fh*/, uint64_t) {
           const int flags = FS_NODUMP_FL;
           return static_cast<InterruptedChangeTest &>(t).Ioctl(
               f, FS_IOC_SETFLAGS,
               std::string_view(reinterpret_cast<const char *>(&flags),
                                sizeof(flags)),
               0);
         },
     .needs_open = true},
    {.name = "cold_open",
     .send =
         [](DirCacheFSTest &t, InodeId f, uint64_t, uint64_t) {
           return static_cast<InterruptedChangeTest &>(t).Open(f, O_RDWR).first;
         }},
    {.name = "fsync",
     .send =
         [](DirCacheFSTest &t, InodeId f, uint64_t fh, uint64_t) {
           struct fuse_fsync_in in = {};
           in.fh = fh;
           return static_cast<InterruptedChangeTest &>(t).Send(
               FUSE_FSYNC, static_cast<uint64_t>(f), FuseBody(in));
         },
     .needs_open = true},
    {.name = "fsyncdir",
     .send =
         [](DirCacheFSTest &t, InodeId, uint64_t, uint64_t) {
           return static_cast<InterruptedChangeTest &>(t).Fsyncdir(kRootInode);
         }},
};

TEST_P(InterruptedChangeTest, IsCarriedOutThoughInterrupted) {
  const InterruptedChange &c = GetParam();
  WriteFile(Path("f"));
  AppendToFile(Path("f"), kOfF);
  WriteFile(Path("g"));
  AppendToFile(Path("g"), kOfG);
  const uint8_t v[] = {'v'};
  ASSERT_THAT(BackingSetxattr(Path("f"), "user.old", v, 0), IsOk());
  Start();
  ASSERT_THAT(List(kRootInode, false), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_OK_AND_ASSIGN(InodeId g, Id("g"));
  uint64_t fh = 0, fh2 = 0;
  if (c.needs_open) {
    auto [open, h] = Open(f, O_RDWR);
    ASSERT_EQ(open.error, 0);
    fh = h;
    auto [open2, h2] = Open(g, O_RDWR);
    ASSERT_EQ(open2.error, 0);
    fh2 = h2;
  }
  ASSERT_THAT(SyncWhole(ctx_), IsOk());  // A sync point: all clean.
  FakeInterrupts interrupts;
  ctx_.interrupts = &interrupts;
  interrupts.at = 1;
  EXPECT_THAT(c.send(*this, f, fh, fh2).error, ::testing::Ge(0));
  EXPECT_EQ(interrupts.checkpoints, 0);
  EXPECT_TRUE(ctx_.fills.inflight.empty());
  EXPECT_FALSE(ctx_.db.InTransaction());
  ctx_.interrupts = &NoInterrupts();
  ExpectHappened(c.name);
}

INSTANTIATE_TEST_SUITE_P(
    EveryCheckpoint, InterruptedChangeTest,
    ::testing::ValuesIn(kInterruptedChanges),
    [](const ::testing::TestParamInfo<InterruptedChange> &checkpoint) {
      return checkpoint.param.name;
    });

// Interrupts the request when its syscall has failed and made the name.
class InterruptAfterFailedMake final : public MakeAfterFailedSyscall {
 public:
  using MakeAfterFailedSyscall::MakeAfterFailedSyscall;
  void MutationSyscall(Context &ctx, const absl::Status &status) override {
    MakeAfterFailedSyscall::MutationSyscall(ctx, status);
    interrupts.pending = true;
  }
  SweepInterrupts interrupts;
};

// An interrupt after the call has failed changes nothing of that: the name is
// looked at, and the kernel told of it.
TEST_F(FailedMakeTest, AnInterruptedLookFindsTheName) {
  StartWithFilesThatCannotBeLinked();
  for (const Make &make : {Mknod("fifo", S_IFIFO), Mkdir("dir"),
                           Link("hard", named_), Link("named", removed_)}) {
    SCOPED_TRACE(make.name);
    InterruptAfterFailedMake maker(Path(make.name));
    observers_->Add(&maker);
    ctx_.interrupts = &maker.interrupts;
    EXPECT_EQ(Ask(make), -ESTALE);
    EXPECT_EQ(maker.syscalls, 1);
    EXPECT_EQ(LookupError(make.name), -make.error);
    ExpectFound(make.name);
    ctx_.interrupts = &NoInterrupts();
    observers_->Remove(&maker);
  }
}

// The same of a create that met a symlink, which the kernel then follows.
TEST_F(FailedMakeTest, AnInterruptedLookFindsASymlink) {
  Start();
  ASSERT_THAT(BackingSymlinkat("target", DirFd::Cwd(), Path("link")), IsOk());
  InterruptAfterFailedMake maker(Path("target"));
  observers_->Add(&maker);
  ctx_.interrupts = &maker.interrupts;
  EXPECT_EQ(Ask(Creat("link"), /*uid=*/0), -ESTALE);
  EXPECT_EQ(LookupError("link"), 0);
  ExpectFound("link");
  ctx_.interrupts = &NoInterrupts();
  observers_->Remove(&maker);
}

// A row without times has no stamp to put back after a set of the access time
// that the backing refused: the next stat shows the backing's time.
TEST_F(DirCacheFSTest, ASetThatDidNotHappenPutsBackNoStampOfARowWithoutTimes) {
  constexpr absl::Time kSet = absl::FromUnixSeconds(1'000'000'000);
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  ASSERT_THAT(SetImmutable(Path("d"), true), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_THAT(db_.Exec(absl::StrCat(
                  "UPDATE inodes SET atime_s = NULL, atime_ns = NULL, "
                  "mtime_s = NULL, mtime_ns = NULL, ctime_s = NULL, "
                  "ctime_ns = NULL WHERE id = ",
                  d)),
              IsOk());
  EXPECT_EQ(SetAtime(d, kSet).error, -EPERM);
  auto [reply, attr] = Getattr(d);
  ASSERT_EQ(reply.error, 0);
  EXPECT_EQ(absl::FromUnixSeconds(static_cast<int64_t>(attr.atime)) +
                absl::Nanoseconds(attr.atimensec),
            BackingAtime(Path("d")));
  ASSERT_THAT(SetImmutable(Path("d"), false), IsOk());
}

}  // namespace
}  // namespace dcfs
