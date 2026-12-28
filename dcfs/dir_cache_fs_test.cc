// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What DirCacheFS answers and does, asked by forged requests of a harness with
// no kernel and no mount (dcfs/testonly/dir_cache_fs_test_fixture.h, which also
// says how a test runs one request inside another).

#include "dcfs/dir_cache_fs.h"

#include <asm-generic/errno.h>
#include <bits/time.h>
#include <bits/types/struct_iovec.h>  // struct iovec, for include-cleaner
#include <endian.h>
#include <fcntl.h>
#include <linux/btrfs.h>
#include <linux/falloc.h>
#include <linux/fs.h>
#include <linux/fuse.h>
#include <linux/stat.h>

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
// include-cleaner looks for WIFEXITED in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <stdlib.h>
#include <sys/ioctl.h>  // IWYU pragma: keep (FS_IOC_* macros)
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/sysmacros.h>
#include <sys/types.h>
#include <sys/xattr.h>  // IWYU pragma: keep (XATTR_* macros)
#include <unistd.h>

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
#include <functional>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/log_severity.h"
#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/cleanup/cleanup.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/debugging/stacktrace.h"
#include "absl/functional/any_invocable.h"
#include "absl/functional/function_ref.h"
#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/log/log_entry.h"
#include "absl/log/log_sink.h"
#include "absl/log/log_sink_registry.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/escaping.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "absl/time/time.h"
#include "absl/types/source_location.h"
#include "absl/types/span.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/clock_reading.h"
#include "bedrock/dirents.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/thread_at_fsuid.h"
#include "dcfs/backing.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/context.h"
#include "dcfs/dcfs_ioctl.h"
#include "dcfs/exit_status.h"
#include "dcfs/file_handle.h"
#include "dcfs/fuse_dispatch.h"
#include "dcfs/fuse_init_policy.h"
#include "dcfs/handle_identity.h"
#include "dcfs/hidden_files.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/migrate.h"
#include "dcfs/mount_fds.h"
#include "dcfs/mountpoints.h"
#include "dcfs/mounts_below.h"
#include "dcfs/protocol_events.h"
#include "dcfs/sql_statements.h"
#include "dcfs/sqlite.h"
#include "dcfs/sync_point.h"
#include "dcfs/testonly/cache_rows.h"
#include "dcfs/testonly/cache_vs_backing.h"
#include "dcfs/testonly/cost_counter.h"
#include "dcfs/testonly/dir_cache_fs_test_fixture.h"
#include "dcfs/testonly/fs_faults.h"
#include "dcfs/testonly/fuse_wire_cases.h"
#include "dcfs/testonly/invariant_checker.h"
#include "dcfs/testonly/observers.h"
#include "dcfs/testonly/trace_recorder.h"
#include "fusewire/fuse_request.h"
#include "fusewire/fuse_wire.h"
#include "fusewire/init_choice.h"
#include "fusewire/interrupts.h"
#include "fusewire/kernel_cache.h"
#include "fusewire/session_loop.h"
#include "gmock/gmock.h"
#include "gtest/gtest-spi.h"
#include "gtest/gtest.h"
#include "sqlite3.h"
#include "test/qemu/guest/coarse_clock.h"

#ifdef DCFS_INSTRUCTION_COUNTS
// The instruction-counts test (the end of this file), built into its own
// target alone: it is x86-64 only, as its valgrind and cpuid are.
#include <sys/personality.h>

#include "bedrock/subprocess.h"
#include "bedrock/testonly/syscalls_extra.h"
#include "callgrind.h"
#include "dcfs/testonly/instruction_pins.h"
#include "dcfs/testonly/synthetic_cpu.h"
#include "fusewire/proc_dir.h"
#endif  // DCFS_INSTRUCTION_COUNTS

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::ElementsAreArray;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Key;
using ::testing::Not;
using ::testing::Optional;
using ::testing::SizeIs;
using ::testing::UnorderedElementsAre;

// While it lives this process may have `files` files open (RLIMIT_NOFILE).
class OpenFileLimit {
 public:
  explicit OpenFileLimit(rlim_t files) {
    absl::StatusOr<struct rlimit> got = syscalls::getrlimit(RLIMIT_NOFILE);
    EXPECT_THAT(got, IsOk());
    saved_ = got.ok() ? *got : saved_;
    struct rlimit changed = {.rlim_cur = files,
                             .rlim_max = std::max(files, saved_.rlim_max)};
    EXPECT_THAT(syscalls::setrlimit(RLIMIT_NOFILE, changed), IsOk());
  }
  OpenFileLimit(const OpenFileLimit &) = delete;
  OpenFileLimit &operator=(const OpenFileLimit &) = delete;
  OpenFileLimit(OpenFileLimit &&) = delete;
  OpenFileLimit &operator=(OpenFileLimit &&) = delete;
  ~OpenFileLimit() {
    EXPECT_THAT(syscalls::setrlimit(RLIMIT_NOFILE, saved_), IsOk());
  }

 private:
  struct rlimit saved_{};
};

// --- formal/ finding readdirplus_unlocked --------------------------------
//
// A listing is served from the cache only while the directory is complete
// (IsDirComplete: complete, and no row unknown); ListDir itself
// skips every row that is not present. So the completeness check and the
// listing it vouches for must not have a suspension point between them: a
// name made unknown in between (a mutation's phase 1) would be left out
// although it may still exist.

// Readdirplus answers "." with EntryFor, which refreshes the directory's
// attributes from the backing filesystem when they are unknown: a
// suspension point (OpenNode; the root would be reached through its mount
// fd instead, so this uses a subdirectory). An unlink of "x" begins there
// and is still in flight (its unlinkat has not run) when the old code built
// the listing.
TEST_F(DirCacheFSTest, ReaddirplusListsWhatWasCompleteWhenChecked) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/x"));
  WriteFile(Path("d/y"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_THAT(PopulateDirectory(ctx_, d), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId x, Id("x", d));
  ASSERT_THAT(IsDirComplete(ctx_, d), IsOkAndHolds(true));
  ASSERT_THAT(MarkAttrsUnknown(ctx_, d), IsOk());

  std::optional<Mutation> unlink;
  OpenByHandleHook() = [&] {
    absl::StatusOr<Mutation> m = BeginRemove(ctx_, d, "x", x);
    ASSERT_THAT(m, IsOk());
    unlink.emplace(*std::move(m));
  };
  absl::StatusOr<std::vector<std::string>> names = List(d, true);
  ASSERT_TRUE(unlink.has_value()) << "the hook did not run";
  // "x" still exists on the backing filesystem.
  EXPECT_THAT(names, IsOkAndHolds(UnorderedElementsAre(".", "..", "x", "y")));
  unlink.reset();
}

// Readdir of a directory whose own dentry is unknown resolves ".." from the
// backing filesystem (ParentOf): a suspension point too.
TEST_F(DirCacheFSTest, ReaddirListsWhatWasCompleteWhenChecked) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/x"));
  WriteFile(Path("d/y"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_THAT(PopulateDirectory(ctx_, d), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId x, Id("x", d));
  ASSERT_THAT(IsDirComplete(ctx_, d), IsOkAndHolds(true));
  ASSERT_THAT(MarkUnknown(ctx_, kRootInode, std::vector<std::string>{"d"}),
              IsOk());

  std::optional<Mutation> unlink;
  OpenByHandleHook() = [&] {
    absl::StatusOr<Mutation> m = BeginRemove(ctx_, d, "x", x);
    ASSERT_THAT(m, IsOk());
    unlink.emplace(*std::move(m));
  };
  absl::StatusOr<std::vector<std::string>> names = List(d, false);
  ASSERT_TRUE(unlink.has_value()) << "the hook did not run";
  EXPECT_THAT(names, IsOkAndHolds(UnorderedElementsAre(".", "..", "x", "y")));
  unlink.reset();
}

// Step 23.11: a row ParentOf inserts is born dirty (ParentOf; it
// cannot see the grandparent's mark). Here a's row goes (b's dentry with
// it; b's row stays, unnamed), so b's listing resolves ".." from the
// backing filesystem and inserts a's row again. Traced (after the
// invalidation): the recorder's begin line of a's new row is a "parent"
// one, which Trace.tla's OriginOK requires dirty.
TEST_F(DirCacheFSTest, ARowParentOfInsertsIsBornDirty) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("a"), 0755), IsOk());
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("a/b"), 0755), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId a, Id("a"));
  ASSERT_OK_AND_ASSIGN(InodeId b, Id("b", a));
  ASSERT_THAT(InvalidateInode(ctx_, a), IsOk());
  ASSERT_THAT(Dirty(), ::testing::IsEmpty());
  // Traced from here: the invalidation is no model step (the root's trace
  // would end at an "invalidated" cut), and the traces begin in the state
  // it left.
  StartTrace();

  ASSERT_THAT(List(b, /*plus=*/false), IsOkAndHolds(Contains("..")));
  ASSERT_OK_AND_ASSIGN(InodeId new_a, Id("a"));
  EXPECT_EQ(new_a, a);
  EXPECT_THAT(HasMutationMark(ctx_, new_a), IsOkAndHolds(true));
}

// The other side: while a mutation of the directory is in flight, what a
// resolve of its name finds cannot be recorded, so no listing gives it; after
// one resolve the request fails with EAGAIN (TODO(coroutines): wait instead).
TEST_F(DirCacheFSTest, ReaddirplusIsNotServedWhileAMutationIsInFlight) {
  WriteFile(Path("a"));
  WriteFile(Path("b"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId a, Id("a"));
  ASSERT_OK_AND_ASSIGN(Mutation unlink, BeginRemove(ctx_, kRootInode, "a", a));
  for (bool plus : {false, true}) {
    // What the backing lists before "a" is given first.
    std::vector<std::string> given;
    absl::StatusOr<ListingPart> part = ListPart(kRootInode, plus, 0);
    while (part.ok() && !part->names.empty()) {
      absl::c_copy(part->names, std::back_inserter(given));
      part = ListPart(kRootInode, plus, part->next);
    }
    EXPECT_EQ(ErrnoOf(part.status()), EAGAIN);
    EXPECT_THAT(given, Not(Contains("a")));
  }
  unlink.End();
  EXPECT_THAT(List(kRootInode, true),
              IsOkAndHolds(UnorderedElementsAre(".", "..", "a", "b")));
}

// Counts what a request does again: the resolves of each name an unlink or
// a rename resolves (one more after each refused phase 1, in the code that
// had one), the populations of a directory, and the requests.
class RetryCounter final : public ProtocolEvents {
 public:
  void RequestBegin(Context &, const ProtocolRequest &) override { ++requests; }
  void NameResolved(Context &, Ino, std::string_view name, bool) override {
    resolved.emplace_back(name);
  }
  void PopulateStarted(Context &, Ino) override { ++populations; }
  int requests = 0;
  std::vector<std::string> resolved;
  int populations = 0;
};

// The unique of a request's header, which SessionLoop publishes in
// ctx_.request_unique while it serves it, reaches the request a served
// operation begins with (the join key of the kernel's trace): the
// request-begin observers see it, and the slot holds 0 again after.
TEST_F(DirCacheFSTest, ARequestCarriesThePublishedUnique) {
  Start();
  UniqueRecorder recorder;
  observers_->Add(&recorder);
  uint64_t getattr = NextUnique();
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);
  observers_->Remove(&recorder);
  EXPECT_THAT(recorder.begun, ::testing::ElementsAre(getattr));
  EXPECT_THAT(recorder.checked, ::testing::ElementsAre(getattr));
  EXPECT_EQ(ctx_.request_unique, 0);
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
// carries the published unique.
TEST_F(DirCacheFSTest, AnEmptyBatchForgetCarriesThePublishedUnique) {
  Start();
  UniqueRecorder recorder;
  observers_->Add(&recorder);
  uint64_t batch_forget = NextUnique();
  BatchForget({});
  observers_->Remove(&recorder);
  EXPECT_THAT(recorder.checked, ::testing::ElementsAre(batch_forget));
}

// --- DirCacheFS::Destroy, once per answered INIT ----------------------------
//
// libfuse 3.18.2's rule, which SessionLoop keeps
// (docs/plan/notes/own-fuse-protocol-2026-12-19.md, section 2.6): a DESTROY
// runs Destroy (lib/fuse_lowlevel.c:_do_destroy), and the session's end
// (SessionLoop::Finish) runs it only if an INIT was answered and no DESTROY
// came (fuse_session_destroy). Only fuseblk and virtiofs mounts get a
// DESTROY; a dcfs mount's Destroy is its session's end (main.cc).

// Counts the Destroys begun (ProtocolEvents::CheckDestroying).
class DestroyCounter final : public ProtocolEvents {
 public:
  void CheckDestroying(Context &, const Bookkeeping &) override {
    ++destroying;
  }
  int destroying = 0;
};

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
// unlink, or a rename to "b") succeeds, resolving "a" once.
class NoRefusalTest : public DirCacheFSTest {
 protected:
  void Build() {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
    WriteFile(Path("d/a"));
    ino_ = InoOf(Path("d/a"));
    Start();
    ASSERT_OK_AND_ASSIGN(d_, Id("d"));
    ASSERT_THAT(PopulateDirectory(ctx_, d_), IsOk());
    ASSERT_OK_AND_ASSIGN(a_, Id("a", d_));
    ASSERT_THAT(MarkUnknown(ctx_, d_, std::vector<std::string>{"a"}), IsOk());
  }

  // The request, where d's path is `dir` by then; `nested`: how many
  // requests run inside its resolve.
  void ExpectDone(bool rename, int nested, std::string_view dir = "d") {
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

  // The resolve records the open file's row, which touches its fill guard:
  // the code that verified refused its own resolve.
  void OfAnOpenFile(bool rename) {
    Build();
    auto [opened, fh] = Open(a_, O_RDONLY);
    ASSERT_EQ(opened.error, 0);
    ExpectDone(rename, /*nested=*/0);
    EXPECT_EQ(Release(a_, fh).error, 0);
  }

  // A writable open begins a mutation of the file, in flight until its
  // release.
  void DuringAWritableOpen(bool rename) {
    Build();
    MutateDuringFills(1, [this](int) { OpenForWriting(); });
    ExpectDone(rename, /*nested=*/1);
    EXPECT_EQ(Release(a_, fh_).error, 0);
  }

  void DuringAWritableRelease(bool rename) {
    Build();
    auto [opened, fh] = Open(a_, O_RDWR);
    ASSERT_EQ(opened.error, 0);
    MutateDuringFills(1,
                      [this, fh](int) { EXPECT_EQ(Release(a_, fh).error, 0); });
    ExpectDone(rename, /*nested=*/1);
  }

  void DuringAChmodOfTheFile(bool rename) {
    Build();
    MutateDuringFills(
        1, [this](int) { EXPECT_EQ(Chmod(a_, S_IRUSR | S_IWUSR).error, 0); });
    ExpectDone(rename, /*nested=*/1);
  }

  // The fill guards' table is full (FillGuards::max_touched), so the
  // second mkdir's directory, a new one, clears it: that raises the floor
  // past every fill snapshot taken before.
  void DuringAMutationElsewhere(bool rename) {
    Build();
    ctx_.fills.max_touched = 1;
    MutateDuringFills(1, [this](int) {
      auto [made, e] = Mkdir(kRootInode, "e");
      ASSERT_EQ(made.error, 0);
      EXPECT_EQ(Mkdir(e, "f").first.error, 0);
    });
    ExpectDone(rename, /*nested=*/2);
    EXPECT_THAT(BackingFstatat(DirFd::Cwd(), Path("e/f")), IsOk());
  }

  // vfs_rename locks a directory it moves only between two parents.
  void DuringARenameOfTheDirectoryInItsParent(bool rename) {
    Build();
    MutateDuringFills(1, [this](int) {
      EXPECT_EQ(Rename(kRootInode, "d", kRootInode, "d2").error, 0);
    });
    ExpectDone(rename, /*nested=*/1, "d2");
    EXPECT_THAT(BackingFstatat(DirFd::Cwd(), Path("d2")), IsOk());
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

TEST_F(NoRefusalTest, UnlinkOfAnOpenFile) { OfAnOpenFile(false); }
TEST_F(NoRefusalTest, RenameOfAnOpenFile) { OfAnOpenFile(true); }
TEST_F(NoRefusalTest, UnlinkDuringAWritableOpen) { DuringAWritableOpen(false); }
TEST_F(NoRefusalTest, RenameDuringAWritableOpen) { DuringAWritableOpen(true); }
TEST_F(NoRefusalTest, UnlinkDuringAWritableRelease) {
  DuringAWritableRelease(false);
}
TEST_F(NoRefusalTest, RenameDuringAWritableRelease) {
  DuringAWritableRelease(true);
}
TEST_F(NoRefusalTest, UnlinkDuringAChmodOfTheFile) {
  DuringAChmodOfTheFile(false);
}
TEST_F(NoRefusalTest, RenameDuringAChmodOfTheFile) {
  DuringAChmodOfTheFile(true);
}
TEST_F(NoRefusalTest, UnlinkDuringAMutationElsewhere) {
  DuringAMutationElsewhere(false);
}
TEST_F(NoRefusalTest, RenameDuringAMutationElsewhere) {
  DuringAMutationElsewhere(true);
}
TEST_F(NoRefusalTest, UnlinkDuringARenameOfTheDirectoryInItsParent) {
  DuringARenameOfTheDirectoryInItsParent(false);
}
TEST_F(NoRefusalTest, RenameDuringARenameOfTheDirectoryInItsParent) {
  DuringARenameOfTheDirectoryInItsParent(true);
}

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
  EXPECT_THAT(point.Step(ctx_), IsOkAndHolds(true));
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
  const FillSnapshot snapshot = BeginFill(ctx_);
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
  EXPECT_THAT(point.Step(ctx_), IsOkAndHolds(true));
  observers_->Remove(&hook);
  ASSERT_TRUE(mkdir.has_value()) << "the hook did not run";
  ASSERT_EQ(mkdir->first.error, 0);
  EXPECT_THAT(point.Step(ctx_), IsOkAndHolds(false));
  EXPECT_EQ(point.cleared(), 0);
  EXPECT_THAT(Dirty(),
              UnorderedElementsAre(kRootInode, first_id, mkdir->second));

  // The next sync point began after the mkdirat: now both may go.
  EXPECT_THAT(SyncWhole(ctx_), IsOk());
  EXPECT_THAT(Dirty(), ::testing::IsEmpty());
}

// --- Trace validation's own scenarios ------------------------------------
//
// Requests whose traces (StartTrace) reach model actions the scenarios above
// do not: the EAGAIN of a readdir whose listing cannot be recorded, through
// real requests (a mutation of the directory inside its population); and
// the common requests one after another.

// A readdir of an incomplete directory populates it once, and a mkdir in it
// runs during that population (after its fill snapshot), so the listing
// cannot be recorded: EAGAIN, without populating it again.
TEST_F(DirCacheFSTest, ReaddirGivesUpWhenItsListingCannotBeRecorded) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/a"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_THAT(PopulateDirectory(ctx_, d), IsOk());
  ASSERT_THAT(MarkDirComplete(ctx_, d, false), IsOk());

  StartTrace();
  int mkdirs = 0;
  MutateDuringFills(1, [&](int i) {
    EXPECT_EQ(Mkdir(d, absl::StrCat("m", i)).first.error, 0);
    ++mkdirs;
  });
  RetryCounter counter;
  observers_->Add(&counter);
  EXPECT_EQ(ErrnoOf(List(d, false).status()), EAGAIN);
  observers_->Remove(&counter);
  EXPECT_EQ(mkdirs, 1);
  EXPECT_EQ(counter.populations, 1);
  // Nothing in flight any more: now it is listed.
  EXPECT_THAT(List(d, true),
              IsOkAndHolds(UnorderedElementsAre(".", "..", "a", "m1")));
}

// A listing with a record that does not fit what getdents64 answered fails
// (EIO) and records nothing: a listing taken for the whole directory without
// the names after that record would make them absent. A lookup reads no
// listing.
TEST_F(DirCacheFSTest, AListingWhoseWalkFailsIsEioAndNotRecorded) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/a"));
  WriteFile(Path("d/b"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));

  for (size_t bytes : kShortBy) {
    ShortGetdents() = bytes;
    for (bool plus : {false, true}) {
      EXPECT_EQ(ErrnoOf(List(d, plus).status()), EIO);
    }
    EXPECT_THAT(IsDirComplete(ctx_, d), IsOkAndHolds(false));
  }

  EXPECT_EQ(Lookup(d, "a").first.error, 0);

  ShortGetdents() = 0;
  EXPECT_THAT(List(d, false),
              IsOkAndHolds(UnorderedElementsAre(".", "..", "a", "b")));
}

// With nothing else running, one population of an incomplete directory is
// recorded and serves the readdir: between the population's snapshot and
// its commit only another request could move the directory's guard or its
// epoch. A child's guard event in it does not count: recording the row of
// a file that is open touches the file's guard, not the directory's.
TEST_F(DirCacheFSTest, ReaddirOfAnIncompleteDirectoryPopulatesItOnce) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/a"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_OK_AND_ASSIGN(InodeId a, Id("a", d));
  auto [opened, fh] = Open(a, O_RDONLY);
  ASSERT_EQ(opened.error, 0);

  for (bool plus : {false, true}) {
    SCOPED_TRACE(plus);
    ASSERT_THAT(MarkDirComplete(ctx_, d, false), IsOk());
    RetryCounter counter;
    observers_->Add(&counter);
    EXPECT_THAT(List(d, plus),
                IsOkAndHolds(UnorderedElementsAre(".", "..", "a")));
    observers_->Remove(&counter);
    EXPECT_EQ(counter.populations, 1);
  }
  EXPECT_EQ(Release(a, fh).error, 0);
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
  ASSERT_THAT(PopulateDirectory(ctx_, d), IsOk());

  StartTrace();
  EXPECT_EQ(Rename2(d, "a", d, "b", RENAME_NOREPLACE).error, -EEXIST);
  EXPECT_EQ(Rename2(d, "a", d, "e", RENAME_NOREPLACE).error, 0);
  EXPECT_EQ(Rename2(d, "e", d, "b", RENAME_EXCHANGE).error, 0);
  EXPECT_EQ(Rename2(d, "b", d, "x", RENAME_EXCHANGE).error, -ENOENT);
  EXPECT_EQ(Rename2(d, "c", d, "b", 0, 1000, 1000).error, -EACCES);
  EXPECT_THAT(List(d, true),
              IsOkAndHolds(UnorderedElementsAre(".", "..", "b", "c", "e")));
}

// Every errno dcfs itself returns from a rename (the model's
// RenameErrorAtomic: a refusal before the backing syscall) leaves the
// cache's entries for both names equal to the backing's, and the check
// reads nothing from the backing through the cache (backing_calls stays
// 0). A flag combination the kernel refuses (RENAME_EXCHANGE with another,
// an unknown bit) is refused before any resolve (DirCacheFS::Rename's flags
// check).
TEST_F(DirCacheFSTest,
       ARefusedRenameBeforeResolveLeavesBothNamesAsTheBackingHoldsThem) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/a"));
  WriteFile(Path("d/b"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_THAT(PopulateDirectory(ctx_, d), IsOk());
  ASSERT_THAT(Id("b", d), IsOk());

  StartTrace();
  EXPECT_EQ(Rename2(d, "a", d, "b", RENAME_WHITEOUT | RENAME_EXCHANGE).error,
            -EINVAL);
  EXPECT_EQ(Rename2(d, "a", d, "b", RENAME_NOREPLACE | RENAME_EXCHANGE).error,
            -EINVAL);
  EXPECT_EQ(Rename2(d, "a", d, "b", 1U << 8).error, -EINVAL);  // Unknown bit.
  counter_.Reset();
  EXPECT_THAT(Id("a", d), IsOk());
  EXPECT_THAT(Id("b", d), IsOk());
  EXPECT_EQ(Cached(d, "a"),
            std::make_pair(LookupResult::Kind::kFound, InoOf(Path("d/a"))));
  EXPECT_EQ(Cached(d, "b"),
            std::make_pair(LookupResult::Kind::kFound, InoOf(Path("d/b"))));
  EXPECT_EQ(counter_.counts().backing_calls, 0);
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

// A rename out of or into a stub, or across one, is EXDEV
// (DirCacheFS::Rename's RefuseStub calls; the model has no rename that meets
// a stub): the parent or the new parent is a stub, or the source or the
// destination is one. Each leaves the directory's cacheable names equal to
// the backing's (the stub-side names are not cacheable), and the check reads
// nothing from the backing through the cache. Not traced: the recorder cuts
// a trace whose resolve meets a stub (the `boundary` cut), and this test
// allows no cut.
TEST_F(DirCacheFSTest, ARenameAcrossAStubIsRefused) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d/mp"), 0755), IsOk());
  WriteFile(Path("d/a"));
  WriteFile(Path("d/f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  FakeSubvolume("d/mp");  // After d's row, before its listing.
  auto [lookup, entry] = Lookup(d, "mp");
  ASSERT_EQ(lookup.error, 0);
  InodeId stub = static_cast<InodeId>(entry.nodeid);
  ASSERT_THAT(PopulateDirectory(ctx_, d), IsOk());
  ASSERT_THAT(Id("f", d), IsOk());

  EXPECT_EQ(Rename(stub, "inside", d, "f").error, -EXDEV);
  EXPECT_EQ(Rename(d, "a", stub, "a").error, -EXDEV);
  EXPECT_EQ(Rename(d, "mp", d, "mp2").error, -EXDEV);
  EXPECT_EQ(Rename(d, "f", d, "mp").error, -EXDEV);
  counter_.Reset();
  EXPECT_THAT(Id("a", d), IsOk());
  EXPECT_THAT(Id("f", d), IsOk());
  EXPECT_EQ(Cached(d, "a"),
            std::make_pair(LookupResult::Kind::kFound, InoOf(Path("d/a"))));
  EXPECT_EQ(Cached(d, "f"),
            std::make_pair(LookupResult::Kind::kFound, InoOf(Path("d/f"))));
  EXPECT_EQ(Cached(d, "mp").first, LookupResult::Kind::kRefused);
  EXPECT_EQ(counter_.counts().backing_calls, 0);
}

// A rename whose phase 1 cannot be recorded does not reach the backing.
TEST_F(DirCacheFSTest, ARenameThatCannotBeRecordedIsNotMade) {
  WriteFile(Path("a"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId a, Id("a"));
  ASSERT_THAT(ctx_.db.Exec("CREATE TRIGGER full BEFORE UPDATE ON inodes "
                           "BEGIN SELECT RAISE(FAIL, 'full'); END"),
              IsOk());
  EXPECT_NE(Rename(kRootInode, "a", kRootInode, "b").error, 0);
  ASSERT_THAT(ctx_.db.Exec("DROP TRIGGER full"), IsOk());
  EXPECT_THAT(BackingFstatat(DirFd::Cwd(), Path("a")), IsOk());
  EXPECT_EQ(StatusToErrno(BackingFstatat(DirFd::Cwd(), Path("b")).status()),
            ENOENT);
  EXPECT_THAT(Id("a"), IsOkAndHolds(a));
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
  ASSERT_THAT(PopulateDirectory(ctx_, d), IsOk());

  StartTrace();
  EXPECT_EQ(Rename(d, "missing", d, "b").error, -ENOENT);
  counter_.Reset();
  EXPECT_THAT(LookupOrPopulate(ctx_, d, "missing"), IsOk());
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
  ASSERT_THAT(PopulateDirectory(ctx_, d), IsOk());

  StartTrace();
  EXPECT_EQ(Rename2(d, "a", d, "missing", RENAME_EXCHANGE).error, -ENOENT);
  counter_.Reset();
  EXPECT_THAT(Id("a", d), IsOk());
  EXPECT_THAT(LookupOrPopulate(ctx_, d, "missing"), IsOk());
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
  ASSERT_THAT(PopulateDirectory(ctx_, d), IsOk());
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
// file are not asked for again, nor a removal's, which are proved
// (tools/parser_proof/proof_only/harness_remove_child.cc).
class FailedBackingCallTest : public DirCacheFSTest {
 protected:
  // The directory "d" (0755), holding the file "f" (0644), the empty
  // directory "e", the directory "full" with a file in it and the directory
  // "sub" with a directory in it, as the cache knows them.
  void SetUp() override {
    DirCacheFSTest::SetUp();
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), kDirectoryMode),
                IsOk());
    WriteFile(Path("d/f"));
    for (std::string_view name : {"d/e", "d/full", "d/sub", "d/sub/in"}) {
      ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path(name), kDirectoryMode),
                  IsOk());
    }
    WriteFile(Path("d/full/x"));
    Start();
    ASSERT_OK_AND_ASSIGN(d_, Id("d"));
    for (std::string_view name : {"f", "e", "full", "sub"}) {
      ASSERT_THAT(Id(name, d_), IsOk());
    }
  }

  // The request of a caller who is not the owner and may not write d.
  static constexpr uid_t kStranger = 1000;
  static constexpr mode_t kFileMode = 0644;
  static constexpr mode_t kDirectoryMode = 0755;

  Reply SendTo(uint32_t opcode, InodeId id, std::string_view body,
               uid_t uid = 0, gid_t gid = 0) {
    return Send(opcode, static_cast<uint64_t>(id), body, uid, gid);
  }

  InodeId d_ = 0;
};

TEST_F(FailedBackingCallTest, ACreationTheBackingRefusesRepliesItsErrno) {
  struct fuse_create_in create = {};
  create.flags = O_RDWR;
  create.mode = S_IFREG | kFileMode;
  std::string create_body;
  AppendBytes(create_body, create);
  EXPECT_EQ(
      SendTo(FUSE_CREATE, d_, create_body + NameBody("n"), kStranger, kStranger)
          .error,
      -EACCES);
  struct fuse_mkdir_in mkdir = {};
  mkdir.mode = kDirectoryMode;
  std::string mkdir_body;
  AppendBytes(mkdir_body, mkdir);
  EXPECT_EQ(
      SendTo(FUSE_MKDIR, d_, mkdir_body + NameBody("n"), kStranger, kStranger)
          .error,
      -EACCES);
  EXPECT_EQ(SendTo(FUSE_SYMLINK, d_, NameBody("n") + NameBody("t"), kStranger,
                   kStranger)
                .error,
            -EACCES);
  // (A link by that caller succeeds here: dcfs makes it with its own
  // rights, the kernel's own check having refused it before the request.)
  // A name that is there, and a directory that cannot be linked.
  EXPECT_EQ(SendTo(FUSE_SYMLINK, d_, NameBody("f") + NameBody("t")).error,
            -EEXIST);
  ASSERT_OK_AND_ASSIGN(InodeId sub, Id("sub", d_));
  EXPECT_EQ(Link(sub, d_, "n").error, -EPERM);
  EXPECT_THAT(BackingFstatat(DirFd::Cwd(), Path("d/n"), AT_SYMLINK_NOFOLLOW),
              StatusIs(absl::StatusCode::kNotFound));
}

TEST_F(FailedBackingCallTest, ARenameTheBackingRefusesRepliesItsErrno) {
  EXPECT_EQ(Rename(d_, "e", d_, "full").error, -ENOTEMPTY);
  EXPECT_EQ(Rename(d_, "f", d_, "e").error, -EISDIR);
  EXPECT_EQ(Rename(d_, "e", d_, "f").error, -ENOTDIR);
  ASSERT_OK_AND_ASSIGN(InodeId sub, Id("sub", d_));
  ASSERT_OK_AND_ASSIGN(InodeId in, Id("in", sub));
  EXPECT_EQ(Rename(d_, "sub", in, "x").error, -EINVAL);
  for (std::string_view name : {"e", "f", "full/x", "sub/in"}) {
    EXPECT_THAT(BackingFstatat(DirFd::Cwd(), Path(absl::StrCat("d/", name)),
                               AT_SYMLINK_NOFOLLOW),
                IsOk())
        << name;
  }
}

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
  ASSERT_THAT(PopulateDirectory(ctx_, d2), IsOk());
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
  ASSERT_THAT(PopulateDirectory(ctx_, kRootInode), IsOk());

  StartTrace();
  Unlink(kRootInode, "a");
}

// A rename of a cached name over another in the root.
TEST_F(DirCacheFSTest, TraceScenarioRename) {
  WriteFile(Path("a"));
  WriteFile(Path("b"));
  Start();
  ASSERT_THAT(PopulateDirectory(ctx_, kRootInode), IsOk());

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

// A mkdir in d during a readdir's population of d (at its first probe,
// after its fill snapshot): the recorder holds d's lines meanwhile.
TEST_F(DirCacheFSTest, TraceScenarioMkdirDuringListing) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/a"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  // The fault test names its trace by d's nodeid.
  ASSERT_EQ(d, kDerivedNodeidBase + 14);
  ASSERT_THAT(PopulateDirectory(ctx_, d), IsOk());
  ASSERT_THAT(MarkDirComplete(ctx_, d, false), IsOk());

  StartTrace();
  NameToHandleHook() = [&] { Mkdir(d, "m"); };
  List(d, false).IgnoreError();
}

// A mkdir in a directory whose listing is complete. Phase 1 marks the new
// name unknown, and the trace shows it. Trace validation's fault-injection
// test (//dcfs:trace_fault_skip_mark_unknown_test) runs this test alone in a
// build whose phase 1 skips that write (testonly/skip_mark_unknown.cc), and
// requires validation to reject its trace at that phase 1.
TEST_F(DirCacheFSTest, CreateMarksItsNameUnknown) {
  WriteFile(Path("a"));
  Start();
  ASSERT_THAT(PopulateDirectory(ctx_, kRootInode), IsOk());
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
  project.fsx_projid = 7;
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
  ASSERT_THAT(PopulateDirectory(ctx_, d), IsOk());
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
  ASSERT_THAT(StartRun(ctx_, "boot", kMountId), IsOk());
  EXPECT_THAT(GetAttr(ctx_, tmp.id).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(GetAttr(ctx_, named), IsOk());
  EXPECT_THAT(GetAttr(ctx_, kRootInode), IsOk());
}

// A create whose backing syscall succeeded but whose new row cannot be
// recorded (here a trigger; in the field a full or failing cache disk:
// enospc_cache_test) cannot name the object in its reply. It replies EEXIST,
// which is true now and makes the kernel drop the negative entry its
// LOOKUP before the create left (fuse_invalidate_entry, Linux 6.6): any
// other error left that entry answering ENOENT for a file that exists, for
// as long as the kernel kept it, which is forever (step 11.4). The name
// stays unknown, and once the cache can record again a lookup finds the
// file.
TEST_F(DirCacheFSTest, CreateThatCannotBeRecordedRepliesEexist) {
  Start();
  // A negative entry (nodeid 0), which the kernel would cache.
  ASSERT_EQ(Lookup(kRootInode, "new").second.nodeid, 0u);
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER no_insert BEFORE INSERT ON inodes "
                       "BEGIN SELECT RAISE(ABORT, 'cache full'); END"),
              IsOk());
  EXPECT_EQ(Create(kRootInode, "new", O_RDWR).reply.error, -EEXIST);
  EXPECT_EQ(Mkdir(kRootInode, "newdir").first.error, -EEXIST);
  EXPECT_EQ(Send(FUSE_MKNOD, kRootInode, MknodBody("fifo")).error, -EEXIST);
  EXPECT_EQ(
      Send(FUSE_SYMLINK, kRootInode, NameBody("link") + NameBody("t")).error,
      -EEXIST);
  ASSERT_THAT(db_.Exec("DROP TRIGGER no_insert"), IsOk());
  for (const char *name : {"new", "newdir", "fifo", "link"}) {
    EXPECT_THAT(BackingFstatat(DirFd::Cwd(), Path(name), AT_SYMLINK_NOFOLLOW),
                IsOk())
        << name;
    EXPECT_THAT(CachedLookup(ctx_, kRootInode, name),
                IsOkAndHolds(IsLookup(LookupResult::Kind::kUnknown)))
        << name;
    EXPECT_NE(Lookup(kRootInode, name).second.nodeid, 0u) << name;
  }
}

// The trace of a create that cannot be recorded (its EEXIST after a
// syscall that succeeded, above) ends with a "failed" cut, a step the model
// does not have, not with a reply line T_Reply would reject (the model's
// create replies success there; step 12.7b). The recorder writes to a file
// of the test's own, not the harness's traces: the trace shards allow no
// cut.
TEST_F(DirCacheFSTest, CreateThatCannotBeRecordedEndsItsTraceFailed) {
  Start();
  const std::string path =
      absl::StrCat(std::getenv("TEST_TMPDIR"), "/create_not_recorded.trace");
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

// A create whose probe saw the object (its statx succeeded) but could not
// finish probing it (here the handle) cannot record it: the object exists,
// so EEXIST, which makes the kernel drop its negative entry.
TEST_F(DirCacheFSTest, CreateWhoseObjectWasSeenRepliesEexist) {
  Start();
  NameToHandleFailure() = EIO;
  EXPECT_EQ(Send(FUSE_MKNOD, kRootInode, MknodBody("fifo")).error, -EEXIST);
  EXPECT_THAT(BackingFstatat(DirFd::Cwd(), Path("fifo"), AT_SYMLINK_NOFOLLOW),
              IsOk());
  EXPECT_NE(Lookup(kRootInode, "fifo").second.nodeid, 0u);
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

// A mutation of `dir` that begins and ends once its population has taken
// its snapshot, so that the listing cannot be recorded (the guard moved).
class MutateWhilePopulating : public ProtocolEvents {
 public:
  explicit MutateWhilePopulating(bool every_time = false)
      : every_time_(every_time) {}
  void PopulateStarted(Context &ctx, Ino dir) override {
    if (!every_time_ && std::exchange(done_, true)) return;
    absl::StatusOr<Mutation> mutation = BeginAttrChange(ctx, dir);
    ASSERT_THAT(mutation, IsOk());
    mutation->End();
  }

 private:
  bool every_time_;
  bool done_ = false;
};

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

// A change of the directory that begins and ends between the probe of a name
// and its record.
class MutateAfterTheProbe : public ProtocolEvents {
 public:
  void ResolveProbed(Context &ctx, Ino parent, std::string_view /*name*/,
                     const NameProbe & /*probe*/) override {
    absl::StatusOr<Mutation> mutation = BeginAttrChange(ctx, parent);
    ASSERT_THAT(mutation, IsOk());
    mutation->End();
  }
};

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

// Takes away the row of the object at `path` once a create's phase 3 has
// recorded it, so that the reply's read of the row (EntryAfterPhase2)
// fails: ESTALE, as a row that is gone reads (RequireAttr).
class DropNewRowAfterPhase3 : public ProtocolEvents {
 public:
  DropNewRowAfterPhase3(sqlite3::Connection &db, std::string path)
      : db_(db), path_(std::move(path)) {}
  // After phase 3 committed (Mutation::End).
  void MutationEnded(Context &, IdsFn) override {
    absl::StatusOr<struct stat> st =
        BackingFstatat(DirFd::Cwd(), path_, AT_SYMLINK_NOFOLLOW);
    if (!st.ok()) {
      dropped = st.status();
      return;
    }
    std::string row =
        absl::StrCat("SELECT id FROM inodes WHERE backing_ino = ", st->st_ino);
    dropped = db_.ExecScript(
        absl::StrCat("DELETE FROM dentries WHERE inode IN (", row,
                     "); DELETE FROM inodes WHERE id IN (", row, ");"));
  }
  absl::Status dropped = absl::UnknownError("no mutation ended");

 private:
  sqlite3::Connection &db_;
  std::string path_;
};

// A mknod, mkdir or symlink whose object the backing made and phase 3
// recorded, but whose reply cannot read the row, replies EEXIST
// (CreatedButNotCompleted), as a create does: any other error leaves the
// kernel's negative entry of the name, which never expires, so the name
// the backing has would be served absent.
TEST_F(DirCacheFSTest, AMknodMkdirOrSymlinkWhoseRowCannotBeReadRepliesEexist) {
  Start();
  struct fuse_mkdir_in mkdir_in = {};
  mkdir_in.mode = S_IRWXU;
  std::string mkdir_body;
  AppendBytes(mkdir_body, mkdir_in);
  mkdir_body += NameBody("dir");
  std::tuple<std::string, std::string, uint32_t> requests[] = {
      {"fifo", MknodBody("fifo"), FUSE_MKNOD},
      {"dir", mkdir_body, FUSE_MKDIR},
      {"link", NameBody("link") + NameBody("t"), FUSE_SYMLINK}};
  for (const auto &[name, body, opcode] : requests) {
    SCOPED_TRACE(name);
    DropNewRowAfterPhase3 dropper(db_, Path(name));
    observers_->Add(&dropper);
    int error = Send(opcode, kRootInode, body).error;
    observers_->Remove(&dropper);
    ASSERT_THAT(dropper.dropped, IsOk());
    EXPECT_EQ(error, -EEXIST);
  }
}

// A writable create whose phase 1 for the writes (BeginWriting) cannot be
// recorded: the file exists and is recorded, so EEXIST.
TEST_F(DirCacheFSTest, CreateWhoseWritesCannotBeginRepliesEexist) {
  Start();
  // BeginWriting is the only writer of an unknown xattr row here.
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER no_unknown BEFORE INSERT ON "
                       "xattrs WHEN NEW.state = 'unknown' "
                       "BEGIN SELECT RAISE(ABORT, 'cache full'); END"),
              IsOk());
  EXPECT_EQ(Create(kRootInode, "w", O_RDWR).reply.error, -EEXIST);
  ASSERT_THAT(db_.Exec("DROP TRIGGER no_unknown"), IsOk());
  EXPECT_THAT(BackingFstatat(DirFd::Cwd(), Path("w")), IsOk());
  EXPECT_NE(Lookup(kRootInode, "w").second.nodeid, 0u);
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

// An ESTALE of the generation's ioctl is one of the handle's as well.
TEST_F(DirCacheFSTest, EstaleOfTheGenerationKeepsTheRow) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_THAT(MarkAttrsUnknown(ctx_, f), IsOk());
  FsIoctl() = {.enabled = true, .cmd = FS_IOC_GETVERSION, .err = ESTALE};
  EXPECT_EQ(Getattr(f).first.error, -EIO);
  EXPECT_GE(FsIoctl().calls, 1);
  FsIoctl() = {};
  ExpectKeptUnknown(ctx_, f, kRootInode, "f");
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
  EXPECT_THAT(StartRun(ctx_, "boot", kMountId), IsOk());
  ASSERT_THAT(db_.Exec("DROP TRIGGER no_delete"), IsOk());
  EXPECT_THAT(GetAttr(ctx_, tmp.id), IsOk());  // Left for next time.
}

// A tmpfile whose create fails after its row was recorded, at its phase 1
// (the cache refuses its written hold) or at its first attribute read, takes
// the row back with it (review L5), and its open, its hold and its writes.
TEST_F(DirCacheFSTest, TmpfileUndoForgetsItsRow) {
  Start();
  struct Case {
    std::string name;
    bool refuse_hold;
  };
  for (const Case &c : {Case{.name = "phase 1", .refuse_hold = true},
                        Case{.name = "attribute read", .refuse_hold = false}}) {
    SCOPED_TRACE(c.name);
    if (c.refuse_hold) {
      ASSERT_THAT(
          db_.Exec("CREATE TEMP TRIGGER refuse_held BEFORE INSERT ON "
                   "held_inodes BEGIN SELECT RAISE(FAIL, 'refused'); END"),
          IsOk());
    } else {
      // RecordTmpfile's probe calls name_to_handle_at after its own statx; the
      // next statx is the reply's attribute refresh, which fails.
      NameToHandleHook() = [] { StatxFailure() = EIO; };
    }
    Created tmp = Tmpfile(kRootInode, O_RDWR);
    EXPECT_NE(tmp.reply.error, 0);
    if (!c.refuse_hold) EXPECT_EQ(tmp.reply.error, -EIO);
    ASSERT_THAT(db_.Exec("DROP TRIGGER IF EXISTS refuse_held"), IsOk());
    EXPECT_THAT(InodeRows(db_), IsOkAndHolds(1));  // The root only.
    EXPECT_TRUE(ctx_.open_for_write->empty());
    EXPECT_TRUE(ctx_.open_files->empty());
    EXPECT_EQ(ctx_.written->entries(), 0u);
    Book()->ForEachSharedFile([](Ino id, const Bookkeeping::SharedFile &) {
      ADD_FAILURE() << "inode " << id << " is still open";
    });
  }
}

// The same undo gives back the passthrough id the tmpfile was granted: no
// open is left to use it.
TEST_F(DirCacheFSTest, TmpfileUndoGivesBackItsPassthroughId) {
  Start();
  Passthrough().enabled = true;
  NameToHandleHook() = [] { StatxFailure() = EIO; };
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  EXPECT_EQ(tmp.reply.error, -EIO);
  EXPECT_EQ(Passthrough().asked, 1);
  EXPECT_THAT(Passthrough().closed, ElementsAre(Passthrough().next_id - 1));
}

// A tmpfile in a directory whose backing open fails, and in a stub, and one
// whose handle cannot be read.
TEST_F(DirCacheFSTest, TmpfileFailuresAreReplied) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("mp"), 0755), IsOk());
  Start();
  FakeSubvolume("mp");
  auto [lookup, entry] = Lookup(kRootInode, "mp");
  ASSERT_EQ(lookup.error, 0);
  EXPECT_EQ(Tmpfile(static_cast<InodeId>(entry.nodeid), O_RDWR).reply.error,
            -ENOTSUP);
  EXPECT_EQ(Tmpfile(12345, O_RDWR).reply.error, -ESTALE);
  NameToHandleFailure() = EIO;
  EXPECT_EQ(Tmpfile(kRootInode, O_RDWR).reply.error, -EIO);
}

TEST_F(DirCacheFSTest, AMkdirInADirectoryWithNoRowIsStale) {
  Start();
  constexpr InodeId kNoSuchRow = 12345;
  EXPECT_EQ(Mkdir(kNoSuchRow, "d").first.error, -ESTALE);
}

// A server's handles may be longer than the client can hand on (NFS: 12 bytes
// of its own, then the server's): the start says so, not a bare errno.
TEST_F(DirCacheFSTest, ASourceWhoseHandlesAreTooLongIsRefusedSayingSo) {
  Start();
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor proc,
      BackingOpenat(DirFd::Cwd(), "/proc", O_RDONLY | O_DIRECTORY));
  EXPECT_THAT(ProbeRoot(ctx_, proc), StatusIs(absl::StatusCode::kUnimplemented))
      << "no UUID";
  ASSERT_OK_AND_ASSIGN(FileDescriptor source, OpenSource());
  NameToHandleFailure() = EOVERFLOW;
  EXPECT_THAT(ProbeRoot(ctx_, source),
              StatusIs(testing::_, HasSubstr("handles are longer than Linux "
                                             "takes (128 bytes")));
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
  EXPECT_THAT(LookAtObject(ctx_, source, as_it_is),
              IsOkAndHolds(ObjectNow::kUnchanged));
  CachedObject object = as_it_is;
  object.ino += 1;
  EXPECT_THAT(LookAtObject(ctx_, source, object),
              IsOkAndHolds(ObjectNow::kChanged));
  object = as_it_is;
  object.ctime += absl::Nanoseconds(1);
  EXPECT_THAT(LookAtObject(ctx_, source, object),
              IsOkAndHolds(ObjectNow::kChanged));
  // No change time, or one that the filesystem made up.
  NotATime().ctime = true;
  EXPECT_THAT(LookAtObject(ctx_, source, as_it_is),
              IsOkAndHolds(ObjectNow::kNoAnswer));
  NotATime() = {.ctime_in_second_0 = true};
  EXPECT_THAT(LookAtObject(ctx_, source, as_it_is),
              IsOkAndHolds(ObjectNow::kNoAnswer));
  ASSERT_OK_AND_ASSIGN(RootIdentity root, ProbeRoot(ctx_, source));
  EXPECT_EQ(root.ctime, std::nullopt);
  NotATime() = {};
  // The client's inode opens, and the server does not know it.
  StatxFailure() = ESTALE;
  EXPECT_THAT(LookAtObject(ctx_, source, as_it_is),
              IsOkAndHolds(ObjectNow::kNoAnswer));
  StatxFailure() = EIO;
  EXPECT_EQ(StatusToErrno(LookAtObject(ctx_, source, as_it_is).status()), EIO);
  EXPECT_EQ(
      StatusToErrno(LookAtObject(ctx_, FileDescriptor(), as_it_is).status()),
      EBADF);
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("f"), 0), IsOk());
  // The kernel's last inode of it goes with the lookup.
  Forget(static_cast<InodeId>(entry.nodeid), 1);
  EXPECT_THAT(LookAtObject(ctx_, source, as_it_is),
              IsOkAndHolds(ObjectNow::kNoAnswer));
}

// What the start or a STATFS cannot read of the source is its error: the
// root's handle, which xattrs it has, and the mount fd nothing has set.
TEST_F(DirCacheFSTest, ASourceThatCannotBeReadIsAnError) {
  Start();
  ASSERT_OK_AND_ASSIGN(FileDescriptor source, OpenSource());
  NameToHandleFailure() = EIO;
  EXPECT_EQ(StatusToErrno(InitRoot(ctx_, std::move(source))), EIO);
  ASSERT_OK_AND_ASSIGN(source, OpenSource());
  GetxattrFailures() = {{"user.", EIO}};
  EXPECT_EQ(StatusToErrno(InitRoot(ctx_, std::move(source))), EIO);
  ctx_.mounts = MountFds();
  EXPECT_EQ(Send(FUSE_STATFS, kRootInode, "").error, -ENOENT);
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
  EXPECT_EQ(FileSize(Path("dst")).value_or(-1), 10);
  EXPECT_EQ(Release(dst, ro_fh).error, 0);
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
  EXPECT_THAT(FinishRun(ctx_), IsOk());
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
  int LookupError(std::string_view name) {
    return Lookup(kRootInode, name).first.error;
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
  ASSERT_EQ(AskAndMake(fifo), -ESTALE);
  EXPECT_EQ(LookupError("d"), 0);
  EXPECT_EQ(Getattr(d).first.error, 0);
  EXPECT_EQ(Getxattr(d, "system.posix_acl_access", 0).error, -ENODATA);
  EXPECT_EQ(LookupError("to_root"), 0);
  EXPECT_EQ(Send(FUSE_READLINK, static_cast<uint64_t>(to_root), "").error, 0);
  EXPECT_EQ(LookupError("fifo"), -EACCES);
  ExpectFound("fifo");
}

// Nothing else that the thread does meets the error later.
TEST_F(FailedMakeTest, AnotherChangeOfTheThreadEndsTheWait) {
  Start();
  ASSERT_EQ(AskAndMake(Mknod("fifo", S_IFIFO)), -ESTALE);
  EXPECT_EQ(Ask(Mknod("other", S_IFIFO), /*uid=*/0), 0);
  ExpectFound("fifo");

  // Of the same name too.
  ASSERT_EQ(AskAndMake(Mknod("again", S_IFIFO)), -ESTALE);
  EXPECT_EQ(Send(FUSE_UNLINK, kRootInode, NameBody("again")).error, 0);
  EXPECT_EQ(LookupError("again"), 0);
}

// Another thread finds the name at once, and leaves the error where it is; a
// later make's error takes its place.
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
  ExpectFound("first");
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

// A LOOKUP answered ENOENT would have the repeated O_CREAT make the name.
TEST_F(FailedMakeTest, ENOENTIsNotAskedAgain) {
  Start();
  EXPECT_EQ(AskAndMake(Symlink("link", ""), /*uid=*/0), -ENOENT);
  ExpectFound("link");
}

// A make that failed with nothing made has nothing to ask again.
TEST_F(FailedMakeTest, AnAbsentNameIsNotAskedAgain) {
  Start();
  EXPECT_EQ(Ask(Creat("file")), -EACCES);
  EXPECT_EQ(LookupError("file"), 0);
  EXPECT_EQ(Lookup(kRootInode, "file").second.nodeid, 0u);
}

// Whether the name was made is not known: it is asked for again.
TEST_F(FailedMakeTest, ANameThatCannotBeReadIsAskedAgain) {
  Start();
  MakeAfterFailedSyscall maker(Path("fifo"));
  observers_->Add(&maker);
  StatxFailure() = EIO;
  EXPECT_EQ(Ask(Mknod("fifo", S_IFIFO)), -ESTALE);
  observers_->Remove(&maker);
  EXPECT_EQ(LookupError("fifo"), -EACCES);
  ExpectFound("fifo");
}

// Nor can the cache always say, which may fail at any statement: once the name
// is made, the kernel is told to ask again.
TEST_F(FailedMakeTest, ANameThatTheCacheCannotReadIsAskedAgain) {
  Start();
  Make fifo = Mknod("fifo", S_IFIFO);
  auto make = [&] {
    MakeAfterFailedSyscall maker(Path("fifo"));
    observers_->Add(&maker);
    int error = Ask(fifo);
    observers_->Remove(&maker);
    if (maker.syscalls == 1) EXPECT_EQ(error, -ESTALE);
  };
  auto find = [&] {
    if (!BackingFstatat(DirFd::kCwd, Path("fifo"), AT_SYMLINK_NOFOLLOW).ok()) {
      return;
    }
    EXPECT_EQ(LookupError("fifo"), -EACCES);
    ExpectFound("fifo");
    ASSERT_EQ(Send(FUSE_UNLINK, kRootInode, NameBody("fifo")).error, 0);
  };
  FailEachStatement(make, [] {}, find);
}

// Whether directory `dir`'s listing is complete in the cache at the end of
// a start's probe (RecoveryDone), before the start's re-read.
class ListedAtTheProbesEnd final : public ProtocolEvents {
 public:
  explicit ListedAtTheProbesEnd(InodeId dir) : dir_(dir) {}
  void RecoveryDone(Context &ctx) override {
    listed = ChildrenComplete(ctx, dir_).value_or(true);
  }
  std::optional<bool> listed;

 private:
  InodeId dir_;
};

// A listing that is never recorded for the mutations that overlap it fails
// as a listing that keeps being invalidated does, naming the directory.
TEST_F(DirCacheFSTest, AListingThatIsNeverRecordedNamesItsDirectory) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  MutateWhilePopulating mutate(/*every_time=*/true);
  observers_->Add(&mutate);
  AllLogCapture log;
  absl::StatusOr<std::vector<std::string>> listed = List(d, false);
  observers_->Remove(&mutate);
  EXPECT_EQ(ErrnoOf(listed.status()), EAGAIN);
  EXPECT_EQ(
      log.Count(absl::LogSeverity::kError,
                absl::StrCat("Directory ", d, " changed while being listed")),
      1)
      << log.Dump();
}

// Today's numbers (steps per entry, and per listing), measured with
// RecordProperty below; lowering them after a reduction is welcome.
// (In tenths: steps * 10 <= per_entry * n + fixed.)
constexpr int64_t kReaddirStepsPerEntry = 13;      // measured 1.12 to 1.28
constexpr int64_t kReaddirplusStepsPerEntry = 13;  // measured 1.22 to 1.31
constexpr int64_t kReaddirStepsFixed = 100;

// --- readdir work counting (step N4) ----------------------------------------
//
// A listing of N cached entries costs SQLite steps linear in N: counting
// them replaces the wall-clock budget that failed under load. The bounds
// are today's numbers (steps <= a * N + b); a listing that re-checks
// completeness or re-reads attributes per entry, or one that rescans the
// directory from the start on every reply, exceeds them (and the 1000-entry
// case exceeds ten times the 100-entry one).

class ReaddirWorkTest : public DirCacheFSTest {
 protected:
  // Steps of one warm full listing of a directory of `n` entries.
  void WarmListingSteps(int n, bool plus, int64_t *steps) {
    EXPECT_THAT(BackingMkdirat(DirFd::Cwd(), Path("many"), 0755), IsOk());
    for (int i = 0; i < n; ++i) {
      WriteFile(Path(absl::StrFormat("many/file-%05d", i)));
    }
    Start();
    ASSERT_OK_AND_ASSIGN(InodeId many, Id("many"));
    // Cold: the first listing populates the cache.
    EXPECT_EQ(ListAll(many, plus).size(), static_cast<size_t>(n));
    counter_.Reset();
    EXPECT_EQ(ListAll(many, plus).size(), static_cast<size_t>(n));
    *steps = counter_.counts().steps;
    absl::FPrintF(stderr, "READDIR-STEPS %s n=%d steps=%d\n",
                  plus ? "plus" : "plain", n, *steps);
  }
};

TEST_F(ReaddirWorkTest, WarmReaddirStepsAreLinearInTheEntries) {
  int64_t steps = 0;
  WarmListingSteps(100, /*plus=*/false, &steps);
  RecordProperty("steps_100", steps);
  EXPECT_LE(steps * 10, kReaddirStepsPerEntry * 100 + kReaddirStepsFixed);
}

TEST_F(ReaddirWorkTest, WarmReaddirplusStepsAreLinearInTheEntries) {
  int64_t steps = 0;
  WarmListingSteps(100, /*plus=*/true, &steps);
  RecordProperty("steps_100", steps);
  EXPECT_LE(steps * 10, kReaddirplusStepsPerEntry * 100 + kReaddirStepsFixed);
}

TEST_F(ReaddirWorkTest, ThousandEntriesAreLinearToo) {
  int64_t steps = 0;
  WarmListingSteps(1000, /*plus=*/false, &steps);
  RecordProperty("steps_1000", steps);
  EXPECT_LE(steps * 10, kReaddirStepsPerEntry * 1000 + kReaddirStepsFixed);
}

TEST_F(ReaddirWorkTest, ThousandEntriesPlusAreLinearToo) {
  int64_t steps = 0;
  WarmListingSteps(1000, /*plus=*/true, &steps);
  RecordProperty("steps_1000", steps);
  EXPECT_LE(steps * 10, kReaddirplusStepsPerEntry * 1000 + kReaddirStepsFixed);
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
  EXPECT_EQ(Send(FUSE_POLL, static_cast<uint64_t>(kRootInode), "").error,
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

// The daemon boundary: a GETATTR's reply carries the cached times as
// timespecs, exactly, and nothing but the fields decides them.
TEST_F(DirCacheFSTest, TheAttrReplyCarriesTheCachedTimes) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  auto [reply, st] = Getattr(f);
  ASSERT_EQ(reply.error, 0);
  auto reply_time = [](uint64_t sec, uint32_t nsec) {
    return absl::FromUnixSeconds(static_cast<int64_t>(sec)) +
           absl::Nanoseconds(nsec);
  };
  EXPECT_THAT(attr.times, Optional(StatxTimeSet{
                              .atime = reply_time(st.atime, st.atimensec),
                              .mtime = reply_time(st.mtime, st.mtimensec),
                              .ctime = reply_time(st.ctime, st.ctimensec)}));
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

// A warning for a time that is no time is logged once per lookup lifetime of
// the inode, not on every stat of it.
TEST_F(DirCacheFSTest, ANotATimeIsWarnedAboutOncePerLookupLifetime) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  NotATime().mtime = true;
  AllLogCapture log;
  constexpr int kStats = 3;
  for (int i = 0; i < kStats; ++i) {
    ASSERT_THAT(MarkAttrsUnknown(ctx_, f), IsOk());
    EXPECT_EQ(Getattr(f).first.error, 0);
  }
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, "no time"), 1) << log.Dump();
}

// The retired file's link whose relink statx fails replies the row's last
// attributes with no attribute timeout, as the kernel is to ask again.
TEST_F(DirCacheFSTest, ALinkWhoseRelinkStatxFailsRepliesWithNoTimeout) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);
  StatxFailure() = EIO;
  AllLogCapture log;
  auto [reply, entry] = LinkEntry(tmp.id, kRootInode, "t");
  ASSERT_EQ(reply.error, 0) << "the link happened on the backing";
  EXPECT_EQ(entry.attr_valid, 0u);
  EXPECT_EQ(entry.attr_valid_nsec, 0u);
  EXPECT_EQ(log.Count(absl::LogSeverity::kError,
                      "Link: the backing change happened, but recording it"),
            1)
      << log.Dump();
}

// Row F1632: that link leaves the file no row and its new name unknown,
// while the kernel holds the file's nodeid (through the tmpfile's
// descriptor) after it dropped the name's dentry. A LOOKUP of the name
// finds the object a removed record holds and gives the nodeid its row
// back, with its generation: one backing file, one nodeid, never a second.
TEST_F(DirCacheFSTest, ALookupAfterAnUnrecordedRelinkKeepsTheNodeid) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);  // Closed, no name: retired.
  StatxFailure() = EIO;
  auto [link, linked] = LinkEntry(tmp.id, kRootInode, "t");
  ASSERT_EQ(link.error, 0) << "the link happened on the backing";
  ASSERT_EQ(linked.nodeid, static_cast<uint64_t>(tmp.id));
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id)) << "its record failed";
  auto [lookup, entry] = Lookup(kRootInode, "t");
  ASSERT_EQ(lookup.error, 0);
  EXPECT_EQ(entry.nodeid, static_cast<uint64_t>(tmp.id)) << "its own nodeid";
  EXPECT_EQ(entry.generation, linked.generation);
  EXPECT_FALSE(fs_->bookkeeping().IsRemoved(tmp.id))
      << "the row answers for it again";
  EXPECT_FALSE(fs_->IsUnnamedTmpfile(tmp.id));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, tmp.id));
  EXPECT_EQ(attr.backing_ino, InoOf(Path("t")));
  EXPECT_EQ(attr.fuse_gen, linked.generation);
  // A relinked object is a written file (formal/kcache.tla's
  // RelinkWritten): its row unknown until its last FORGET, so a store
  // through a mapping that outlived its writer (here a write behind dcfs
  // stands in for it) is what a stat serves.
  EXPECT_FALSE(attr.valid);
  EXPECT_EQ(fs_->bookkeeping().WrittenEntries(), 1u);
  AppendToFile(Path("t"), "stored");
  auto [getattr, served] = Getattr(tmp.id);
  ASSERT_EQ(getattr.error, 0);
  EXPECT_EQ(served.size, 6u);
}

// The other roads by which a request resolves the name a failed record
// left unknown (phase 1 left it so: LookupOrPopulate goes to the backing)
// and so gives the object its row back (UpsertInode's reinstatement): a
// RENAME of the name, here while a writer reopened
// through the record's descriptor is open. The row comes back unknown and
// dirty for a mutation, the object a written file once settled, and a stat
// after more writes serves the current size.
class UnrecordedRelinkRoadTest : public DirCacheFSTest {
 protected:
  // A removed O_TMPFILE file, reopened for writing, linked as "t" with the
  // record failing; returns its id and the writer's handle.
  // The checker's findings are recorded, not fatal (main's code has one:
  // the writer of a reinstated object not in written_), and each test
  // expects none.
  std::pair<InodeId, uint64_t> RelinkUnrecorded() {
    checker_->RecordViolations(true);
    Created tmp = Tmpfile(kRootInode, O_RDWR);
    EXPECT_EQ(tmp.reply.error, 0);
    EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);  // Retired: removed.
    auto [rw, rw_fh] = Open(tmp.id, O_RDWR);
    EXPECT_EQ(rw.error, 0);
    StatxFailure() = EIO;
    EXPECT_EQ(LinkEntry(tmp.id, kRootInode, "t").first.error, 0);
    EXPECT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id)) << "its record failed";
    return {tmp.id, rw_fh};
  }
};

TEST_F(UnrecordedRelinkRoadTest, ARenameOfTheNameGivesTheRowBackWritten) {
  Start();
  auto [id, rw_fh] = RelinkUnrecorded();
  ASSERT_THAT(SyncWhole(ctx_), IsOk());  // The link's marks cleared.
  ASSERT_EQ(Rename(kRootInode, "t", kRootInode, "u").error, 0);
  EXPECT_FALSE(fs_->bookkeeping().IsRemoved(id)) << "settled";
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, id));
  EXPECT_FALSE(attr.valid);
  EXPECT_THAT(Dirty(), Contains(id));
  EXPECT_TRUE(fs_->bookkeeping().IsWritten(id));
  AppendToFile(Path("u"), "written");
  auto [getattr, served] = Getattr(id);
  ASSERT_EQ(getattr.error, 0);
  EXPECT_EQ(served.size, 7u);
  EXPECT_EQ(Release(id, rw_fh).error, 0);
  EXPECT_THAT(checker_->violations(), IsEmpty());
}

// The same LOOKUP after a sync point has cleared the link's mark of the
// parent: the row it gives back is dirty for a mutation all the same (a
// relinked object's row is a created one's: ReinstateInode), since a power
// loss may keep the row and lose the link; the start then checks it.
TEST_F(DirCacheFSTest, ALookupAfterAnUnrecordedRelinkMarksTheRowDirty) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);
  StatxFailure() = EIO;
  ASSERT_EQ(LinkEntry(tmp.id, kRootInode, "t").first.error, 0);
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id)) << "its record failed";
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  ASSERT_THAT(Dirty(), IsEmpty());
  auto [lookup, entry] = Lookup(kRootInode, "t");
  ASSERT_EQ(lookup.error, 0);
  ASSERT_EQ(entry.nodeid, static_cast<uint64_t>(tmp.id));
  EXPECT_THAT(Dirty(), Contains(tmp.id));
}

// The same LOOKUP when the transaction that gave the row back is rolled
// back (here at the name's dentry, after the row's insert): the removed
// record still answers for the nodeid, and the next LOOKUP gives the row
// back.
TEST_F(DirCacheFSTest, ARolledBackRowOfAnUnrecordedRelinkKeepsItsRecord) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);
  StatxFailure() = EIO;
  ASSERT_EQ(LinkEntry(tmp.id, kRootInode, "t").first.error, 0);
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id));
  for (std::string_view op : {"INSERT", "UPDATE"}) {
    ASSERT_THAT(db_.Exec(absl::StrCat(
                    "CREATE TEMP TRIGGER no_present_", op, " BEFORE ", op,
                    " ON dentries WHEN NEW.state = "
                    "'present' BEGIN SELECT RAISE(ABORT, 'cache "
                    "full'); END")),
                IsOk());
  }
  EXPECT_NE(Lookup(kRootInode, "t").first.error, 0) << "nothing recorded";
  for (std::string_view op : {"INSERT", "UPDATE"}) {
    ASSERT_THAT(db_.Exec(absl::StrCat("DROP TRIGGER no_present_", op)), IsOk());
  }
  EXPECT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id))
      << "the record answers for it";
  EXPECT_THAT(GetAttr(ctx_, tmp.id).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
  EXPECT_EQ(Lookup(kRootInode, "t").second.nodeid,
            static_cast<uint64_t>(tmp.id));
  EXPECT_FALSE(fs_->bookkeeping().IsRemoved(tmp.id));
}

// The same name put back by a READDIR, which replies no entry: the record
// goes at the request's end (SettleReinstated), so that the last FORGET
// finds no record to give a row and logs nothing.
TEST_F(DirCacheFSTest, AReaddirAfterAnUnrecordedRelinkLetsTheRecordGo) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);
  StatxFailure() = EIO;
  auto [link, linked] = LinkEntry(tmp.id, kRootInode, "t");
  ASSERT_EQ(link.error, 0);
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id));
  EXPECT_THAT(List(kRootInode, /*plus=*/false), IsOkAndHolds(Contains("t")));
  EXPECT_FALSE(fs_->bookkeeping().IsRemoved(tmp.id));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, tmp.id));
  EXPECT_EQ(attr.fuse_gen, linked.generation);
  uint64_t held = LookupsHeld(fs_->bookkeeping(), tmp.id);
  ASSERT_GT(held, 0u);
  AllLogCapture log;
  Forget(tmp.id, held);
  EXPECT_EQ(log.Count(absl::LogSeverity::kError, "inode"), 0) << log.Dump();
}

// The lifetime steps of a nodeid, each with whether a removed record
// answered for it after the step.
class RecordedLifetimes : public ProtocolEvents {
 public:
  void LifetimeChanged(Context &, Ino id, LifetimeStep step, uint64_t,
                       LifetimeFn after) override {
    steps.emplace_back(id, step, after().removed);
  }
  std::vector<std::tuple<Ino, LifetimeStep, bool>> steps;
};

// The same name put back by a READDIRPLUS, whose entry hands the nodeid
// out: its lookup step already has no removed record (the reply's
// lifetime line says the row answers).
TEST_F(DirCacheFSTest, AReaddirplusAfterAnUnrecordedRelinkHandsOutTheRow) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);
  StatxFailure() = EIO;
  ASSERT_EQ(LinkEntry(tmp.id, kRootInode, "t").first.error, 0);
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id));
  RecordedLifetimes recorded;
  observers_->Add(&recorded);
  EXPECT_THAT(List(kRootInode, /*plus=*/true), IsOkAndHolds(Contains("t")));
  observers_->Remove(&recorded);
  EXPECT_THAT(recorded.steps,
              Contains(std::make_tuple(Ino{tmp.id}, LifetimeStep::kLookup,
                                       /*removed=*/false)));
  EXPECT_THAT(recorded.steps,
              Not(Contains(std::make_tuple(Ino{tmp.id}, LifetimeStep::kLookup,
                                           /*removed=*/true))));
  EXPECT_FALSE(fs_->bookkeeping().IsRemoved(tmp.id));
  // A written file (formal/kcache.tla's RelinkWritten): unknown, and in
  // written_, though the listing's entry read it.
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, tmp.id));
  EXPECT_FALSE(attr.valid);
  EXPECT_EQ(fs_->bookkeeping().WrittenEntries(), 1u);
}

// The request-end read of the put-back row failing (a fault after the
// READDIR replied: SQLite's progress handler interrupts the next
// statement, which is that read): the error is logged and the record
// stays, as nothing is known. The last FORGET then finds the row there
// and needs none: no ERROR that the handles will get ESTALE.
TEST_F(DirCacheFSTest,
       AFailedSettleReadLeavesTheRecordAndTheForgetFindsTheRow) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);
  StatxFailure() = EIO;
  auto [link, linked] = LinkEntry(tmp.id, kRootInode, "t");
  ASSERT_EQ(link.error, 0);
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id));
  static bool interrupted = false;
  interrupted = false;
  after_reply_ = [] {
    sqlite3_progress_handler(
        HarnessDb(), 1,
        [](void *) -> int { return std::exchange(interrupted, true) ? 0 : 1; },
        nullptr);
  };
  AllLogCapture log;
  EXPECT_THAT(List(kRootInode, /*plus=*/false), IsOkAndHolds(Contains("t")));
  sqlite3_progress_handler(HarnessDb(), 0, nullptr, nullptr);
  EXPECT_EQ(log.Count(absl::LogSeverity::kError, "could not read whether"), 1)
      << log.Dump();
  EXPECT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id)) << "nothing known";
  uint64_t held = LookupsHeld(fs_->bookkeeping(), tmp.id);
  ASSERT_GT(held, 0u);
  Forget(tmp.id, held);
  EXPECT_EQ(log.Count(absl::LogSeverity::kError, "ESTALE"), 0) << log.Dump();
  EXPECT_FALSE(fs_->bookkeeping().IsRemoved(tmp.id));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, tmp.id));
  EXPECT_EQ(attr.fuse_gen, linked.generation);
}

// Row F1632's other half: when no LOOKUP of the name came first, the last
// FORGET of the nodeid gives it its row back, dirty, from the record's
// descriptor, so that an NFS handle of it (nodeid and generation) still
// reaches the file, which has a name; a LOOKUP of the name then finds the
// row.
TEST_F(DirCacheFSTest, TheLastForgetOfAnUnrecordedRelinkGivesItsRowBack) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);
  StatxFailure() = EIO;
  auto [link, linked] = LinkEntry(tmp.id, kRootInode, "t");
  ASSERT_EQ(link.error, 0);
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id));
  uint64_t held = LookupsHeld(fs_->bookkeeping(), tmp.id);
  ASSERT_GT(held, 0u);
  Forget(tmp.id, held);
  EXPECT_FALSE(fs_->bookkeeping().IsRemoved(tmp.id));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, tmp.id));
  EXPECT_EQ(attr.backing_ino, InoOf(Path("t")));
  EXPECT_EQ(attr.fuse_gen, linked.generation);
  EXPECT_THAT(Dirty(), Contains(tmp.id)) << "as RecordRelinked's row";
  // No written hold, unlike a relink's: the kernel sends no FORGET while a
  // mapping of the file stands (kernel_facts_mapping_test), so nothing can
  // store to it unseen any more.
  EXPECT_THAT(HeldRow(tmp.id), IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_EQ(Lookup(kRootInode, "t").second.nodeid,
            static_cast<uint64_t>(tmp.id));
}

// ... and so does DESTROY, at which the kernel lets go of every nodeid
// with no FORGET: the row is there for the next run's NFS handles.
TEST_F(DirCacheFSTest, DestroyAfterAnUnrecordedRelinkGivesItsRowBack) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);
  StatxFailure() = EIO;
  auto [link, linked] = LinkEntry(tmp.id, kRootInode, "t");
  ASSERT_EQ(link.error, 0);
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id));
  EXPECT_EQ(Send(FUSE_DESTROY, 0, "").error, 0);
  EXPECT_FALSE(fs_->bookkeeping().IsRemoved(tmp.id));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, tmp.id));
  EXPECT_EQ(attr.backing_ino, InoOf(Path("t")));
  EXPECT_EQ(attr.fuse_gen, linked.generation);
  // Unknown: a written file (formal/kcache.tla's RelinkKeepsUnknown), and
  // a mapping may outlive the dead mount.
  EXPECT_FALSE(attr.valid);
}

// ... with its written hold (row F3014): a mapping the kernel still holds
// may store to it through the dead mount, so the next start's late close
// decides it, as for any written file the stop keeps (formal/
// dcfs_atime.tla, DestroyReinstates' RelinkHeldMark).
TEST_F(DirCacheFSTest, DestroyAfterAnUnrecordedRelinkKeepsItsWrittenHold) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);
  StatxFailure() = EIO;
  ASSERT_EQ(LinkEntry(tmp.id, kRootInode, "t").first.error, 0);
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id));
  EXPECT_EQ(Send(FUSE_DESTROY, 0, "").error, 0);
  EXPECT_THAT(HeldWritten(tmp.id), IsOkAndHolds(Optional(true)));
}

// The same DESTROY with the object's probe failing: no row (its NFS handles
// get ESTALE), said at ERROR.
TEST_F(DirCacheFSTest, DestroyThatCannotProbeAnUnrecordedRelinkSaysSo) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);
  StatxFailure() = EIO;
  ASSERT_EQ(LinkEntry(tmp.id, kRootInode, "t").first.error, 0);
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id));
  AllLogCapture log;
  NameToHandleFailure() = EIO;
  EXPECT_EQ(Send(FUSE_DESTROY, 0, "").error, 0);
  EXPECT_EQ(NameToHandleFailure(), 0) << "no probe";
  EXPECT_THAT(GetAttr(ctx_, tmp.id).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
  EXPECT_EQ(
      log.Count(absl::LogSeverity::kError, "could not record, and no row"), 1)
      << log.Dump();
}

// A removed object (an O_TMPFILE file whose last open went) opened for
// writing again through a descriptor that pinned it, and linked while that
// writer is open: a write after the link is what a stat by the new name
// serves (formal/known_bugs/kcache_relink_writer_untracked). The checker's
// writable-open finding on main's code is recorded, not fatal, so that the
// size is the assertion that fails there.
TEST_F(DirCacheFSTest, ARelinkWithAWriterOpenServesTheWritesAfterIt) {
  Start();
  checker_->RecordViolations(true);
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_EQ(Release(tmp.id, tmp.fh).error, 0);
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id));
  auto [rw, rw_fh] = Open(tmp.id, O_RDWR);
  ASSERT_EQ(rw.error, 0);
  auto [link, linked] = LinkEntry(tmp.id, kRootInode, "named");
  ASSERT_EQ(link.error, 0);
  AppendToFile(Path("named"), "written after the link");
  ASSERT_OK_AND_ASSIGN(struct stat st,
                       BackingFstatat(DirFd::Cwd(), Path("named")));
  ASSERT_EQ(st.st_size, 22);
  auto [lookup, entry] = Lookup(kRootInode, "named");
  ASSERT_EQ(lookup.error, 0);
  EXPECT_EQ(entry.attr.size, 22u);
  EXPECT_EQ(Release(tmp.id, rw_fh).error, 0);
  EXPECT_THAT(checker_->violations(), IsEmpty());
}

// The relink, traced (lifetimes too): an O_TMPFILE file, its retirement at
// its last release, a reopen of the removed object through the descriptor
// that pinned it, and a link naming it again (formal/lifetime.tla's Relink
// step validates it).
TEST_F(DirCacheFSTest, ARelinkOfAReopenedRemovedObjectIsTraced) {
  Start();
  StartTrace();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_EQ(Release(tmp.id, tmp.fh).error, 0);
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id));
  auto [ro, ro_fh] = Open(tmp.id, O_RDONLY);
  ASSERT_EQ(ro.error, 0);
  ASSERT_EQ(LinkEntry(tmp.id, kRootInode, "named").first.error, 0);
  EXPECT_EQ(Release(tmp.id, ro_fh).error, 0);
}

// The same link with no writer open: a store through a mapping that
// outlived the writer (a write behind dcfs stands in for it) is what a
// stat serves (formal/known_bugs/kcache_relink_mapping_untracked).
TEST_F(DirCacheFSTest, ARelinkWithNoWriterServesAStoreThroughAMapping) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_EQ(Release(tmp.id, tmp.fh).error, 0);
  ASSERT_EQ(LinkEntry(tmp.id, kRootInode, "named").first.error, 0);
  AppendToFile(Path("named"), "stored");
  auto [getattr, served] = Getattr(tmp.id);
  ASSERT_EQ(getattr.error, 0);
  EXPECT_EQ(served.size, 6u);
}

// The relinked object's last FORGET reconciles it (it is a written file):
// the row records what the backing has then, through the descriptor the
// removed record held.
TEST_F(DirCacheFSTest, ARelinkedObjectsLastForgetRecordsIt) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_EQ(Release(tmp.id, tmp.fh).error, 0);
  ASSERT_EQ(LinkEntry(tmp.id, kRootInode, "named").first.error, 0);
  AppendToFile(Path("named"), "stored");
  ForgetHeld(tmp.id);
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, tmp.id));
  EXPECT_TRUE(attr.valid);
  EXPECT_EQ(attr.st.st_size, 6);
}

// The relinked object holds no descriptor until its FORGET when the written
// files hold as many as they may, or when the reopen of the record's
// descriptor fails (logged at WARNING): a stat serves a store all the same
// (the row is unknown), and the last FORGET leaves the row unknown, as for
// any written file it cannot reconcile, with nothing logged at ERROR.
class RelinkHoldsNoDescriptorTest : public DirCacheFSTest {
 protected:
  // `no_room`: Options::max_held_fds is 0, so no reopen is tried; else
  // the reopen is tried and fails. Either way the next O_PATH reopen is
  // armed to fail, which tells the two apart.
  void ServesAndForgetsUnknown(bool no_room) {
    Start();
    Created tmp = Tmpfile(kRootInode, O_RDWR);
    ASSERT_EQ(tmp.reply.error, 0);
    ASSERT_EQ(Release(tmp.id, tmp.fh).error, 0);
    AllLogCapture log;
    PathReopenFailure() = EIO;
    ASSERT_EQ(LinkEntry(tmp.id, kRootInode, "named").first.error, 0);
    EXPECT_EQ(PathReopenFailure(), no_room ? EIO : 0)
        << (no_room ? "a reopen was tried" : "no reopen was tried");
    PathReopenFailure() = 0;
    EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, "could not hold relinked"),
              no_room ? 0 : 1)
        << log.Dump();
    AppendToFile(Path("named"), "stored");
    auto [getattr, served] = Getattr(tmp.id);
    ASSERT_EQ(getattr.error, 0);
    EXPECT_EQ(served.size, 6u);
    ForgetHeld(tmp.id);
    ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, tmp.id));
    EXPECT_FALSE(attr.valid);
    EXPECT_EQ(log.Count(absl::LogSeverity::kError), 0) << log.Dump();
  }
};

TEST_F(RelinkHoldsNoDescriptorTest, WithNoRoomForOne) {
  options_.max_held_fds = 0;
  ServesAndForgetsUnknown(/*no_room=*/true);
}

TEST_F(RelinkHoldsNoDescriptorTest, WhenItsReopenFails) {
  ServesAndForgetsUnknown(/*no_room=*/false);
}

// The same FORGET when the record's statx fails: the row cannot come back,
// which is logged at ERROR, and the record goes (the kernel holds the
// nodeid no more); a LOOKUP of the name then makes the file a new row.
TEST_F(DirCacheFSTest, AnUnrecordedRelinkWhoseForgetCannotRecordIsLogged) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);
  StatxFailure() = EIO;
  ASSERT_EQ(LinkEntry(tmp.id, kRootInode, "t").first.error, 0);
  uint64_t held = LookupsHeld(fs_->bookkeeping(), tmp.id);
  ASSERT_GT(held, 0u);
  AllLogCapture log;
  StatxFailure() = EIO;
  Forget(tmp.id, held);
  EXPECT_EQ(log.Count(absl::LogSeverity::kError, "could not record"), 1)
      << log.Dump();
  EXPECT_FALSE(fs_->bookkeeping().IsRemoved(tmp.id));
  EXPECT_THAT(GetAttr(ctx_, tmp.id).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
  EXPECT_NE(Lookup(kRootInode, "t").second.nodeid, 0u);
}

// The same link when the retired file's row holds no times (inserted from a
// statx whose time was no time, not filled since): there are no times to
// reply, so the link is replied as not completed (EEXIST, which drops the
// kernel's negative entry of the name), never with a stand-in time, after a
// drop of the file's and the parent's attributes, which the link changed.
// Interim: row F1358 replies the raw times, uncached.
TEST_F(DirCacheFSTest, ALinkOfARetiredFileWithNoTimesRepliesEexist) {
  Start();
  NotATime().mtime = true;
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);
  NotATime().mtime = false;
  WatchDrops();
  StatxFailure() = EIO;
  auto [reply, entry] = LinkEntry(tmp.id, kRootInode, "t");
  ASSERT_THAT(BackingFstatat(DirFd::Cwd(), Path("t")), IsOk())
      << "the link reached the backing";
  EXPECT_EQ(reply.error, -EEXIST)
      << "replied mtime " << entry.attr.mtime << "." << entry.attr.mtimensec;
  EXPECT_THAT(TakeDropsBeforeReply(), UnorderedElementsAre(kRootInode, tmp.id));
}

// Whether the backing has an entry at `path`, by fstatat, not statx.
bool BackingHas(const std::string &path) {
  return BackingFstatat(DirFd::Cwd(), path, AT_SYMLINK_NOFOLLOW).ok();
}

// After that EEXIST the kernel's inode is still linkable (vfs_link clears
// I_LINKABLE only on success), so a program may LINK it again. To another
// name: the backing makes a second name (the first stays, as the EEXIST
// said), and the record, now with times to reply, gives the row back with
// both names counted, unknown, a written file.
TEST_F(DirCacheFSTest, ALinkRetriedToAnotherNameAfterEexistMakesASecondName) {
  Start();
  NotATime().mtime = true;
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);
  NotATime().mtime = false;
  StatxFailure() = EIO;
  ASSERT_EQ(LinkEntry(tmp.id, kRootInode, "t").first.error, -EEXIST);
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id));
  auto [retry, entry] = LinkEntry(tmp.id, kRootInode, "t2");
  ASSERT_EQ(retry.error, 0);
  EXPECT_TRUE(BackingHas(Path("t")));
  EXPECT_TRUE(BackingHas(Path("t2")));
  EXPECT_EQ(entry.nodeid, static_cast<uint64_t>(tmp.id));
  EXPECT_EQ(entry.attr.nlink, 2u);
  EXPECT_FALSE(fs_->bookkeeping().IsRemoved(tmp.id));
  EXPECT_TRUE(fs_->bookkeeping().IsWritten(tmp.id));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, tmp.id));
  EXPECT_FALSE(attr.valid);
  EXPECT_EQ(attr.st.st_nlink, 2u);
  // An unlink of one of the two names leaves it a written file (the
  // model's known_bugs/kcache_relink_unlink_drops_written forgets it): a
  // store after it is what a stat serves.
  ASSERT_EQ(Unlink(kRootInode, "t").error, 0);
  EXPECT_TRUE(fs_->bookkeeping().IsWritten(tmp.id));
  AppendToFile(Path("t2"), "stored");
  auto [getattr, served] = Getattr(tmp.id);
  ASSERT_EQ(getattr.error, 0);
  EXPECT_EQ(served.size, 6u);
}

// The same retry to the same name: the backing refuses it (EEXIST, the
// reply), and the name's resolution after the failure gives the object its
// row back under its nodeid, unknown and dirty, a written file.
TEST_F(DirCacheFSTest, ALinkRetriedToTheSameNameAfterEexistGivesTheRowBack) {
  Start();
  NotATime().mtime = true;
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);
  NotATime().mtime = false;
  StatxFailure() = EIO;
  ASSERT_EQ(LinkEntry(tmp.id, kRootInode, "t").first.error, -EEXIST);
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  EXPECT_EQ(LinkEntry(tmp.id, kRootInode, "t").first.error, -EEXIST);
  EXPECT_FALSE(fs_->bookkeeping().IsRemoved(tmp.id));
  EXPECT_TRUE(fs_->bookkeeping().IsWritten(tmp.id));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, tmp.id));
  EXPECT_FALSE(attr.valid);
  EXPECT_EQ(attr.st.st_nlink, 1u);
  EXPECT_THAT(Dirty(), Contains(tmp.id));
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

// The FORGET reconciliation's warning names the inode, the field and the raw
// values, as every reply path's does.
TEST_F(DirCacheFSTest, AForgetReconciliationWarnsOfANotATime) {
  WriteFile(Path("g"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "g");
  ASSERT_EQ(lookup.error, 0);
  InodeId g = static_cast<InodeId>(entry.nodeid);
  auto [rewrite, wfh] = Open(g, O_RDWR);
  ASSERT_EQ(rewrite.error, 0);
  ASSERT_EQ(Release(g, wfh).error, 0);
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  NotATime().mtime = true;
  AllLogCapture log;
  Forget(g, 1);
  EXPECT_GT(log.Count(absl::LogSeverity::kWarning,
                      absl::StrCat("inode ", g, ": the backing reports")),
            0)
      << log.Dump();
  EXPECT_GT(log.Count(absl::LogSeverity::kWarning, "mtime "), 0) << log.Dump();
  EXPECT_GT(log.Count(absl::LogSeverity::kWarning,
                      absl::StrCat(".", kNanosPerSecond)),
            0)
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
  FakeInodeNumbers()[stx.stx_ino] = uint64_t{1} << 62;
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
  ScopedVerbosity v(3);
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

// Recovery says what it probed: the INFO summary counts the rows probed (the
// root's and the three files'), the ones gone (f, which something else has
// open), those whose handle says ESTALE and the ones that could not be probed.
TEST_F(DirCacheFSTest, RecoveryLogsItsProbeSummary) {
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

// A LOOKUP that failed because a directory's attributes cannot be read would
// have the kernel detach what is mounted on the name (row F3103;
// test/qemu/guest/fault_lookup_test.cc): it gets the entry, with attributes for
// that reply alone. Whoever asks for the attributes gets the error.
TEST_F(DirCacheFSTest, ALookupOfAKnownDirectoryAnswersWithoutItsAttributes) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0750), IsOk());
  Start();
  auto [first, known] = Lookup(kRootInode, "d");
  ASSERT_EQ(first.error, 0);
  auto d = static_cast<InodeId>(known.nodeid);
  ASSERT_THAT(MarkAttrsUnknown(ctx_, d), IsOk());

  for (int err : {EIO, ENOSPC, EACCES}) {
    SCOPED_TRACE(err);
    OpenByHandleFailures() = {err};
    auto [again, entry] = Lookup(kRootInode, "d");
    EXPECT_THAT(OpenByHandleFailures(), IsEmpty());
    EXPECT_EQ(again.error, 0);
    EXPECT_EQ(entry.nodeid, known.nodeid);
    EXPECT_EQ(entry.generation, known.generation);
    EXPECT_EQ(entry.attr.mode, known.attr.mode);
    EXPECT_EQ(entry.attr_valid, 0u);
    EXPECT_EQ(entry.attr_valid_nsec, 0u);
    EXPECT_EQ(entry.entry_valid, known.entry_valid);
    OpenByHandleFailures() = {err};
    EXPECT_EQ(Getattr(d).first.error, -err);
  }
  // Read again, they are cached as ever.
  auto [healed, entry] = Lookup(kRootInode, "d");
  EXPECT_EQ(healed.error, 0);
  EXPECT_EQ(entry.attr_valid, known.attr_valid);
}

// What the entry would be wrong or no use for fails as it did: an object that
// is gone, a request interrupted or short of memory (the kernel keeps the name
// for these two), and a file, whose old size the kernel would append at.
TEST_F(DirCacheFSTest, ALookupWithoutAttributesFailsForWhatIsNoKnownDirectory) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0750), IsOk());
  WriteFile(Path("f"), "data");
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_THAT(MarkAttrsUnknown(ctx_, d), IsOk());
  ASSERT_THAT(MarkAttrsUnknown(ctx_, f), IsOk());
  for (int err : {EINTR, ENOMEM}) {
    OpenByHandleFailures() = {err};
    EXPECT_EQ(Lookup(kRootInode, "d").first.error, -err);
  }
  OpenByHandleFailures() = {EIO};
  EXPECT_EQ(Lookup(kRootInode, "f").first.error, -EIO);
  EXPECT_THAT(OpenByHandleFailures(), IsEmpty());
  // A directory that never had times that are times has none to answer.
  ASSERT_THAT(db_.Exec(absl::StrCat(
                  "UPDATE inodes SET atime_s = NULL, atime_ns = NULL, "
                  "mtime_s = NULL, mtime_ns = NULL, ctime_s = NULL, "
                  "ctime_ns = NULL WHERE id = ",
                  d)),
              IsOk());
  OpenByHandleFailures() = {EIO};
  EXPECT_EQ(Lookup(kRootInode, "d").first.error, -EIO);
  EXPECT_THAT(OpenByHandleFailures(), IsEmpty());
  // Gone: the row goes too.
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("d"), AT_REMOVEDIR), IsOk());
  EXPECT_EQ(Lookup(kRootInode, "d").first.error, -ESTALE);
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

// A row invalidated while a mutation's phase 3 refreshes it (NotFound: it is
// gone, nothing to record) is not "a backing change that could not be
// recorded".
TEST_F(DirCacheFSTest, ARowGoneDuringPhase3IsNotLoggedAsAFailure) {
  WriteFile(Path("a"));
  Start();
  ASSERT_THAT(PopulateDirectory(ctx_, kRootInode), IsOk());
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
  struct fuse_fallocate_in falloc = {};
  falloc.fh = fh;
  falloc.length = 4096;
  std::string falloc_body;
  AppendBytes(falloc_body, falloc);
  EXPECT_EQ(Send(FUSE_FALLOCATE, static_cast<uint64_t>(f), falloc_body).error,
            0);
  ASSERT_OK_AND_ASSIGN(struct stat grown, BackingFstat(held_fd));
  EXPECT_EQ(grown.st_size, 4096);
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
// for a directory's parent, not one that is unknown.
TEST_F(DirCacheFSTest, AGenerationThatCannotBeReadIsAnError) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d/e"), 0755), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_OK_AND_ASSIGN(InodeId e, Id("e", d));
  ASSERT_OK_AND_ASSIGN(FileDescriptor source, OpenSource());
  ReadReopenFailure() = EIO;
  EXPECT_EQ(StatusToErrno(ProbeRoot(ctx_, source).status()), EIO);
  std::string name = "e";
  ASSERT_THAT(MarkUnknown(ctx_, d, {&name, 1}), IsOk());
  AtBackingCall fail("FileHandle::FromFd, ReadGeneration",
                     [](int /*n*/) { ReadReopenFailure() = EIO; });
  observers_->Add(&fail);
  EXPECT_EQ(StatusToErrno(ParentOf(ctx_, e, std::nullopt).status()), EIO);
  observers_->Remove(&fail);
  EXPECT_THAT(ParentOf(ctx_, e, std::nullopt), IsOkAndHolds(d));
  name = "d";
  ReadReopenFailure() = EIO;
  EXPECT_EQ(StatusToErrno(
                CheckMountpointsOnBacking(ctx_.filesystem, source, {&name, 1})
                    .status()),
            EIO);
}

// A directory whose names take more than one getdents64: each batch is probed
// before the next is read only where the attributes come with the names
// (BackingFilesystem::attributes_come_with_names), and a mkdir between two
// batches, neither of them empty, leaves the listing unrecorded there too.
TEST_F(DirCacheFSTest, AListingInTurnProbesEachBatchBeforeTheNext) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  // More than 64 bytes of dirent each, so more than the 64 KiB of one
  // getdents64 and less than those of two.
  constexpr int kNames = 1200;
  constexpr size_t kPadding = 40;
  std::string prefix = absl::StrCat("d/", std::string(kPadding, 'n'));
  for (int i = 0; i < kNames; ++i) {
    WriteFile(Path(absl::StrCat(prefix, i)));
  }
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  auto reads_before_a_probe = [&]() -> absl::StatusOr<int64_t> {
    BackingCalls calls;
    observers_->Add(&calls);
    absl::Status listed = List(d, false).status();
    observers_->Remove(&calls);
    RETURN_IF_ERROR(listed);
    RETURN_IF_ERROR(MarkDirComplete(ctx_, d, false));
    return std::count(calls.calls.begin(),
                      absl::c_find(calls.calls, "ProbeChild"), "getdents64");
  };
  EXPECT_THAT(reads_before_a_probe(), IsOkAndHolds(3));
  ctx_.filesystem.attributes_come_with_names = true;
  EXPECT_THAT(reads_before_a_probe(), IsOkAndHolds(1));

  AtBackingCall second_read("getdents64", [&](int n) {
    if (n == 2) EXPECT_EQ(Mkdir(d, "new").first.error, 0);
  });
  observers_->Add(&second_read);
  EXPECT_EQ(ErrnoOf(List(d, false).status()), EAGAIN);
  observers_->Remove(&second_read);
  EXPECT_EQ(second_read.count(), 3);
  EXPECT_THAT(ChildrenComplete(ctx_, d), IsOkAndHolds(false));
  EXPECT_THAT(PopulateDirectory(ctx_, d).status(), IsOk());
  EXPECT_THAT(Id("new", d), IsOk());
}

// A listing probes its children in the order of their inode numbers, not in
// that of the directory's hash.
TEST_F(DirCacheFSTest, AListingProbesInTheOrderOfTheInodes) {
  constexpr size_t kFiles = 100;
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  for (size_t i = 0; i < kFiles; ++i) WriteFile(Path(absl::StrCat("d/f", i)));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> names,
                       InDirectoryOrder(Path("d")));
  std::vector<ino_t> inos;
  inos.reserve(names.size());
  for (const std::string &name : names) {
    inos.push_back(InoOf(Path(absl::StrCat("d/", name))));
  }
  ASSERT_FALSE(std::ranges::is_sorted(inos)) << "the directory's own order";
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  CloseRecorder closed;
  ASSERT_THAT(PopulateDirectory(ctx_, d).status(), IsOk());
  // Each probe closes what it opened of its child.
  std::vector<ino_t> probed = closed.Among(inos);
  EXPECT_GE(probed.size(), kFiles);
  EXPECT_TRUE(std::ranges::is_sorted(probed));
}

// A directory of more names than one getdents64 holds is listed in the order of
// its inodes' numbers, in which their rows are too, cold and from the cache:
// not in that of the directory's hash.
TEST_F(DirCacheFSTest, AListingIsInTheOrderOfTheInodes) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  // As AListingInTurnProbesEachBatchBeforeTheNext.
  constexpr int kNames = 1200;
  constexpr size_t kPadding = 40;
  std::string prefix = absl::StrCat("d/", std::string(kPadding, 'n'));
  for (int i = 0; i < kNames; ++i) {
    WriteFile(Path(absl::StrCat(prefix, i)));
  }
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> by_number,
                       InDirectoryOrder(Path("d")));
  ASSERT_EQ(by_number.size(), size_t{kNames});
  auto number = [this](const std::string &name) {
    return InoOf(Path(absl::StrCat("d/", name)));
  };
  ASSERT_FALSE(std::ranges::is_sorted(by_number, {}, number))
      << "the directory's own order";
  std::ranges::sort(by_number, {}, number);
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  // Each READDIR reply is a page of this.
  auto listing = [&]() -> absl::StatusOr<std::vector<std::string>> {
    std::vector<std::string> names;
    RETURN_IF_ERROR(ListDir(ctx_, d, 0,
                            [&names](std::string_view name, InodeId,
                                     int64_t) -> absl::StatusOr<bool> {
                              names.emplace_back(name);
                              return true;
                            }));
    return names;
  };
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> cold, List(d, false));
  ASSERT_GT(cold.size(), 2u);
  EXPECT_TRUE(std::equal(cold.begin() + 2, cold.end(), by_number.begin()))
      << "after . and ..";
  EXPECT_THAT(listing(), IsOkAndHolds(testing::ContainerEq(by_number)));
  EXPECT_THAT(List(d, false), IsOkAndHolds(testing::ContainerEq(cold)));
}

// The names that a listing refuses (subvolume boundaries), as it tells its
// observers.
class RefusedNames final : public ProtocolEvents {
 public:
  void PopulateRead(Context & /*ctx*/, Ino /*dir*/,
                    ListingFn listing) override {
    listing([this](std::string_view name, const NameProbe &probe) {
      if (probe.kind == NameProbe::Kind::kRefused) names.emplace_back(name);
    });
  }
  std::vector<std::string> names;
};

// The boundaries of a listing are in the order of their inodes too.
TEST_F(DirCacheFSTest, AListingHasItsBoundariesInTheOrderOfTheInodes) {
  constexpr int kBoundaries = 30;
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  for (int i = 0; i < kBoundaries; ++i) {
    std::string rel = absl::StrCat("d/v", i);
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path(rel), 0755), IsOk());
  }
  Start();
  for (int i = 0; i < kBoundaries; ++i) FakeSubvolume(absl::StrCat("d/v", i));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> by_number,
                       InDirectoryOrder(Path("d")));
  std::ranges::sort(by_number, {}, [this](const std::string &name) {
    return InoOf(Path(absl::StrCat("d/", name)));
  });
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  RefusedNames refused;
  observers_->Add(&refused);
  ASSERT_THAT(PopulateDirectory(ctx_, d).status(), IsOk());
  observers_->Remove(&refused);
  EXPECT_THAT(refused.names, testing::ContainerEq(by_number));
}

// A listing of a directory that changed meanwhile records no refusal, as it
// records no name; the next one does. One whose refusal cannot be recorded
// fails.
TEST_F(DirCacheFSTest, ARefusalIsRecordedOnlyWithItsListing) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d/v"), 0755), IsOk());
  WriteFile(Path("d/a"));
  Start();
  FakeSubvolume("d/v");
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));

  ASSERT_THAT(
      db_.Exec("CREATE TEMP TRIGGER no_refusal BEFORE INSERT ON dentries "
               "WHEN NEW.state = 'refused' "
               "BEGIN SELECT RAISE(ABORT, 'cache full'); END"),
      IsOk());
  EXPECT_THAT(PopulateDirectory(ctx_, d).status(), Not(IsOk()));
  ASSERT_THAT(db_.Exec("DROP TRIGGER no_refusal"), IsOk());

  MutateDuringFills(
      1, [&](int) { EXPECT_THAT(MarkDirComplete(ctx_, d, false), IsOk()); });
  ASSERT_THAT(PopulateDirectory(ctx_, d).status(), IsOk());
  EXPECT_EQ(Cached(d, "v").first, LookupResult::Kind::kUnknown);
  ASSERT_THAT(PopulateDirectory(ctx_, d).status(), IsOk());
  EXPECT_EQ(Cached(d, "v").first, LookupResult::Kind::kRefused);
}

// A directory that goes while it is listed: the listing is an error, and what
// it had read is not recorded.
TEST_F(DirCacheFSTest, AListingOfADirectoryThatGoesFails) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  // Before PopulateDirectory's statx of the directory it has opened.
  StatxHook() = [&] {
    StatxHook() = [&] {
      EXPECT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("d"), AT_REMOVEDIR),
                  IsOk());
    };
  };
  EXPECT_THAT(PopulateDirectory(ctx_, d).status(), Not(IsOk()));
  EXPECT_THAT(ChildrenComplete(ctx_, d), IsOkAndHolds(false));
}

// Such a name does not take the row number, its offset, of a name that the same
// listing found gone: a reader past that one would miss it. (Rule 3 of
// formal/listing.tla.)
TEST_F(DirCacheFSTest, AReaderMissesNoNameThatCouldNotBeRead) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("gone"), 0755), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(ListingPart read, ListPart(kRootInode, false, 0));
  // Changed behind dcfs: "gone" goes and "mp", a subvolume, comes.
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("gone"), AT_REMOVEDIR),
              IsOk());
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("mp"), 0755), IsOk());
  ASSERT_THAT(MarkDirComplete(ctx_, kRootInode, false), IsOk());
  FakeSubvolume("mp");
  FsIoctl() = {.enabled = true,
               .cmd = static_cast<uint32_t>(BTRFS_IOC_GET_SUBVOL_INFO),
               .err = EIO};
  // Lists the root, and cannot identify "mp".
  ASSERT_EQ(Lookup(kRootInode, "mp").first.error, -EIO);
  ASSERT_EQ(Cached(kRootInode, "mp").first, LookupResult::Kind::kUnknown);
  FsIoctl() = {};
  EXPECT_THAT(List(kRootInode, false, read.next),
              IsOkAndHolds(ElementsAre("mp")));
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
  ASSERT_OK_AND_ASSIGN(RootIdentity root, ProbeRoot(ctx_, source));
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
  ASSERT_OK_AND_ASSIGN(RootIdentity root, ProbeRoot(ctx_, source));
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

// A listing that met an unidentifiable subvolume and could not be recorded
// (a mutation of the directory overlapped it: here its completeness
// cleared during the probes) still names it: a lookup of it is the ioctl's
// error, never ENOENT for a name that exists.
TEST_F(DirCacheFSTest, AnUnidentifiedNameOfAListingNotRecordedIsNotAbsent) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("mp"), 0755), IsOk());
  WriteFile(Path("f"));
  Start();
  FakeSubvolume("mp");
  FsIoctl() = {.enabled = true,
               .cmd = static_cast<uint32_t>(BTRFS_IOC_GET_SUBVOL_INFO),
               .err = EIO};
  StatxHook() = [this] {
    EXPECT_THAT(MarkDirComplete(ctx_, kRootInode, false), IsOk());
  };
  EXPECT_EQ(Lookup(kRootInode, "mp").first.error, -EIO);
}

// So too with a probe beside a change of its directory: each answer is what the
// probe read, and is not recorded.
TEST_F(DirCacheFSTest, AProbeNotRecordedAnswersForItsName) {
  WriteFile(Path("f"));
  Start();
  absl::StatusOr<Mutation> other = BeginCreate(ctx_, kRootInode, "other");
  ASSERT_THAT(other, IsOk());
  EXPECT_THAT(LookupOrPopulate(ctx_, kRootInode, "g"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kNegative)));
  EXPECT_THAT(LookupOrPopulate(ctx_, kRootInode, "f"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kFound)));
  for (std::string_view name : {"f", "g"}) {
    EXPECT_THAT(CachedLookup(ctx_, kRootInode, name),
                IsOkAndHolds(IsLookup(LookupResult::Kind::kUnknown)));
  }
}

// The sync a fresh start owes, failed: the backing went read-only during it
// (SyncfsMadeDurable: its syncfs made nothing durable), so the start fails
// and the debt stays; the next start pays it, once.
TEST_F(DirCacheFSTest, AnOwedSyncThatFailsFailsTheStartAndStaysOwed) {
  Start();
  ASSERT_OK_AND_ASSIGN(FileDescriptor source, OpenSource());
  ASSERT_OK_AND_ASSIGN(RootIdentity root, ProbeRoot(ctx_, source));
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
  ASSERT_OK_AND_ASSIGN(RootIdentity root, ProbeRoot(ctx_, source));

  FsyncFailsFor() = DbInode();
  absl::Status started = Migrate(db_, root);
  FsyncFailsFor() = 0;
  EXPECT_EQ(ErrnoOf(started), EIO) << started;
  EXPECT_THAT(started,
              StatusIs(::testing::_, HasSubstr("the start's checkpoint")));

  EXPECT_THAT(Migrate(db_, root), IsOk());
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
  StartTrace(/*identities_only=*/true);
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
  StartTrace(/*identities_only=*/true);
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
  ASSERT_THAT(List(d, /*plus=*/false), IsOkAndHolds(Contains("f")));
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
  ASSERT_THAT(List(kRootInode, /*plus=*/false), IsOkAndHolds(Contains("f")));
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
  ASSERT_THAT(List(d, /*plus=*/false), IsOkAndHolds(Contains("f")));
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
  ASSERT_THAT(List(kRootInode, /*plus=*/false), IsOkAndHolds(Contains("d")));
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
  ASSERT_THAT(FinishRun(ctx_), IsOk());
  ASSERT_THAT(GetCleanShutdown(db_), IsOkAndHolds(true));
  ASSERT_THAT(StartRun(ctx_, "boot", kMountId), IsOk());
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

// A create whose phase 3 is rolled back whole cannot name the object it
// made: it replies EEXIST, as for a row that cannot be inserted
// (CreateThatCannotBeRecordedRepliesEexist; the model's CRecFailed), the
// name stays unknown and no row is born dirty (Context::dirty.durable has
// none: the checker's dirty-set check); once the cache records again a
// lookup finds the file.
TEST_F(DirCacheFSTest, ACreateWhosePhase3RollsBackRepliesEexist) {
  Start();
  ASSERT_THAT(db_.Exec(RefuseRootAttrs("ROLLBACK")), IsOk());
  EXPECT_EQ(Create(kRootInode, "new", O_WRONLY).reply.error, -EEXIST);
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_root_attrs"), IsOk());
  EXPECT_THAT(BackingFstatat(DirFd::Cwd(), Path("new"), AT_SYMLINK_NOFOLLOW),
              IsOk());
  EXPECT_EQ(Cached(kRootInode, "new").first, LookupResult::Kind::kUnknown);
  EXPECT_NE(Lookup(kRootInode, "new").second.nodeid, 0u);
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
  ASSERT_OK_AND_ASSIGN(RemovedRead read, ReadRemovedAttrs(ctx_, f));
  EXPECT_TRUE(read.stale);
  EXPECT_FALSE(read.stx.has_value());
  StatxFailure() = EIO;
  EXPECT_EQ(StatusToErrno(ReadRemovedAttrs(ctx_, f).status()), EIO);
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
  StartTrace(/*identities_only=*/true);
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
  StartTrace(/*identities_only=*/true);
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

// Step 23.11, the fill rule over a listing: a mkdir leaves d dirty, and a
// file put in d out of band is first recorded by d's listing, which
// inserts its row under a directory with a mutation's mark: born dirty.
// After a sync point (d clean) a row a listing inserts is clean: the rule
// costs a mark only while the directory may hold a create that is not yet
// durable.
TEST_F(DirCacheFSTest, AListedRowIsBornDirtyOnlyUnderAMarkedDirectory) {
  Start();
  auto [mkdir, d] = Mkdir(kRootInode, "d");
  ASSERT_EQ(mkdir.error, 0);
  WriteFile(Path("d/g"));
  // The mkdir recorded d's listing complete (and empty); g is out of band.
  ASSERT_THAT(MarkDirComplete(ctx_, d, false), IsOk());
  ASSERT_THAT(List(d, /*plus=*/true), IsOkAndHolds(Contains("g")));
  ASSERT_OK_AND_ASSIGN(InodeId g, Id("g", d));
  EXPECT_THAT(HasMutationMark(ctx_, g), IsOkAndHolds(true));

  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  ASSERT_THAT(Dirty(), ::testing::IsEmpty());
  WriteFile(Path("d/h"));
  ASSERT_THAT(MarkDirComplete(ctx_, d, false), IsOk());
  ASSERT_THAT(List(d, /*plus=*/true), IsOkAndHolds(Contains("h")));
  ASSERT_OK_AND_ASSIGN(InodeId h, Id("h", d));
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(Not(Contains(h))));
}

// A crash during recovery (steps 12.6, 12.6b): recovery may stop anywhere
// and run again, and what it recovered stays dirty until a sync point. The
// start that follows a crash between an unlink's syscall and its phase 3
// probes the unlinked file's row away (another program has the file open, so
// its handle finds no link); the recovered rows stay in the dirty
// set (the crashed run's backing changes may not be durable yet: only a
// sync point's syncfs makes them so), and the cache answers from the
// backing filesystem meanwhile. Built with DCFS_CRASH_DURING_RECOVERY
// (//dcfs:dir_cache_fs_crash_during_recovery_test, whose traces trace
// validation checks; trace_tests/recover_crash.log keeps the root's), the
// first start dies in RecoverDirty and the second's probe of the file's row
// fails: the row stays dirty, unprobed, and the third start probes it.
TEST_F(DirCacheFSTest, CrashDuringRecoveryRecoversAgain) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("f"));
  WriteFile(Path("g"));
  Start();
  ASSERT_THAT(PopulateDirectory(ctx_, kRootInode), IsOk());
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
  EXPECT_THAT(LookupOrPopulate(ctx_, kRootInode, "f"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kNegative)));
  EXPECT_THAT(LookupOrPopulate(ctx_, kRootInode, "g"),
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
  ASSERT_THAT(FinishRun(ctx_), IsOk());
  ASSERT_THAT(GetCleanShutdown(db_), IsOkAndHolds(true));
  ASSERT_THAT(StartRun(ctx_, "boot", kMountId), IsOk());
  EXPECT_THAT(GetAttr(ctx_, f).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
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
    absl::Status synced = asked ? SyncBacking(ctx_) : SyncDirty(ctx_);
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
    EXPECT_THAT(GetErrnoFromStatus(asked ? SyncBacking(ctx_) : SyncDirty(ctx_)),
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
  EXPECT_THAT(SyncBacking(ctx_), IsOk());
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
    EXPECT_THAT(GetErrnoFromStatus(SyncBacking(ctx_)), IsOkAndHolds(EROFS));
  }
  StatvfsReadOnly() = false;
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
  ASSERT_THAT(StartRun(ctx_, "boot", kMountId), IsOk());
  EXPECT_THAT(GetAttr(ctx_, tmp.id).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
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
  // As TmpfileUndoForgetsItsRow: the statx after RecordTmpfile's probe is the
  // reply's attribute refresh, which fails; just before it the row goes.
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

// The other side: a row that cannot be deleted (here by a trigger) is
// reported at WARNING, once, and the RELEASE still replies 0 (the kernel
// ignores its errors); the row stays for the next start's sweep.
TEST_F(DirCacheFSTest, ReleaseOfAnUnlinkedFileWhoseRowCannotBeDeletedWarns) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Unlink(kRootInode, "f").error, 0);
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER no_delete BEFORE DELETE ON inodes "
                       "BEGIN SELECT RAISE(ABORT, 'no deletes'); END"),
              IsOk());

  WarningCapture capture;
  EXPECT_EQ(Release(f, fh).error, 0);
  ASSERT_THAT(db_.Exec("DROP TRIGGER no_delete"), IsOk());
  EXPECT_THAT(capture.lines,
              ElementsAre(HasSubstr("Release: could not delete the row of "
                                    "unlinked inode")));
  EXPECT_THAT(GetAttr(ctx_, f), IsOk());  // Left for next time.
  // Leave the cache as the checker expects it.
  ASSERT_THAT(DeleteInode(ctx_, f), IsOk());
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

// A switch's restore that cannot put root's credentials back ends the
// process at once ("the calling thread itself is now poison because it's
// running as the wrong user, and must not touch the backing again": russ,
// 2026-12-17), which backing_fault_test checks for its exit status, its log
// line and its static destructors. Here the daemon, serving a MKDIR of a
// caller other than root in a forked child, loses its restore: the child
// exits with kMountExitFailure at once, serving nothing more, and the next
// start, in the test's process, finds the cache as a crash leaves it: the
// clean-shutdown flag unset and the MKDIR's parent dirty, which it recovers.
// Its own target (dir_cache_fs_failed_restore_test).
class FailedRestoreTest : public DirCacheFSTest {
 protected:
  // Without DCFS_FAILED_RESTORE the setfsuid and setfsgid wrappers' counters
  // are optional (kRestoreWrapperScope), so a test that never fires them
  // would pass: these tests run only where they are required.
  void SetUp() override {
#ifndef DCFS_FAILED_RESTORE
    FAIL() << "FailedRestoreTest needs DCFS_FAILED_RESTORE (the local_defines "
              "of //dcfs:dir_cache_fs_failed_restore_test), which makes the "
              "setfsuid and setfsgid counters required; this binary has not "
              "got it";
#else
    DirCacheFSTest::SetUp();
#endif
  }

  // The caller of the request whose restore fails: not root.
  static constexpr uid_t kCallerUid = 1000;
  static constexpr gid_t kCallerGid = 1000;

  // Runs the daemon in a forked child, which serves a MKDIR by kCallerUid and
  // kCallerGid whose restore `fail_restore` arms to fail, and must exit with
  // kMountExitFailure inside it. Then this process plays the next start over
  // the same cache.
  void RunUntilItExitsThenRestart(absl::FunctionRef<void()> fail_restore) {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("pub"), 0777), IsOk());
    ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("pub"), 0777, 0), IsOk());
    ASSERT_OK_AND_ASSIGN(pid_t child, syscalls::fork());
    if (child == 0) {
      Serve(fail_restore);
      // Not reached: the restore's failure ended the process.
      syscalls::_exit(kServedOn);
    }
    int wait_status = -1;
    ASSERT_THAT(syscalls::waitpid(child, &wait_status, 0), IsOkAndHolds(child));
    ASSERT_TRUE(WIFEXITED(wait_status)) << wait_status;
    EXPECT_EQ(WEXITSTATUS(wait_status), kMountExitFailure);
    RestartOverTheDeadCache();
  }

 private:
  // The exit status of a child that went on serving.
  static constexpr int kServedOn = 42;

  // The exit status of a child whose restore failed but whose flush found no
  // log line saying so: not kMountExitFailure, so the parent can tell the
  // exit it expects from any other (an ASan report exits 1).
  static constexpr int kNoRestoreLogLine = 44;

  // Sees the log line that says why the process ends, and ends the process
  // with kNoRestoreLogLine at the flush that follows if it never came.
  class RestoreLogSeen final : public absl::LogSink {
   public:
    RestoreLogSeen() { absl::AddLogSink(this); }
    RestoreLogSeen(const RestoreLogSeen &) = delete;
    RestoreLogSeen &operator=(const RestoreLogSeen &) = delete;
    RestoreLogSeen(RestoreLogSeen &&) = delete;
    RestoreLogSeen &operator=(RestoreLogSeen &&) = delete;
    ~RestoreLogSeen() override { absl::RemoveLogSink(this); }
    void Send(const absl::LogEntry &entry) override {
      if (absl::StrContains(entry.text_message(),
                            "cannot restore root's filesystem credentials")) {
        seen_ = true;
      }
    }
    void Flush() override {
      if (!seen_) syscalls::_exit(kNoRestoreLogLine);
    }

   private:
    bool seen_ = false;
  };

  void Serve(absl::FunctionRef<void()> fail_restore) {
    RestoreLogSeen log_seen;
    Start();
    ASSERT_OK_AND_ASSIGN(InodeId pub, Id("pub"));
    ASSERT_THAT(List(pub, false), IsOk());
    ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
    QueueRequest(FUSE_MKDIR, static_cast<uint64_t>(pub), MkdirBody("d"),
                 kCallerUid, kCallerGid);
    QueueDeviceGone();
    SessionLoop &loop = LoopFor(se_);
    fail_restore();
    loop.Run().IgnoreError();
  }

  // This process as the next start over the cache the child left.
  void RestartOverTheDeadCache() {
    ASSERT_NO_FATAL_FAILURE(OpenCache());
    ASSERT_OK_AND_ASSIGN(LookupResult pub,
                         CachedLookup(ctx_, kRootInode, "pub"));
    ASSERT_EQ(pub.kind, LookupResult::Kind::kFound);
    EXPECT_THAT(GetCleanShutdown(db_), IsOkAndHolds(false));
    EXPECT_THAT(Dirty(), Contains(pub.id));
    EXPECT_THAT(ChildrenComplete(ctx_, pub.id), IsOkAndHolds(true));

    // The next start recovers it: pub's listing is forgotten (at the
    // probe's end), and read again at once, from the backing (Startup's
    // re-read).
    ListedAtTheProbesEnd at_probe(pub.id);
    observers_->Add(&at_probe);
    ASSERT_THAT(Restart("boot"), IsOk());
    observers_->Remove(&at_probe);
    EXPECT_THAT(at_probe.listed, ::testing::Optional(false));
    EXPECT_THAT(ChildrenComplete(ctx_, pub.id), IsOkAndHolds(true));
  }
};

// setgroups ENOMEM: the kernel could not allocate the list. The mkdirat's
// switch is the first setgroups, its restore the second.
TEST_F(FailedRestoreTest, AFailedSetgroupsRestoreEndsTheProcess) {
  RunUntilItExitsThenRestart(
      [] { Setgroups() = {.fail_at = 2, .err = ENOMEM}; });
}

// setfsuid(0) does not take; the thread stays at the caller's fsuid. The
// mkdirat's switch is the first setfsuid, its restore the second.
TEST_F(FailedRestoreTest, AFailedSetfsuidRestoreEndsTheProcess) {
  RunUntilItExitsThenRestart([] { Setfsuid() = {.fail_at = 2, .err = EPERM}; });
}

// setfsgid(0) does not take; the thread stays at the caller's fsgid. The
// mkdirat's switch is the first setfsgid, its restore the second.
TEST_F(FailedRestoreTest, AFailedSetfsgidRestoreEndsTheProcess) {
  RunUntilItExitsThenRestart([] { Setfsgid() = {.fail_at = 2, .err = EPERM}; });
}

// Counts the probes (name_to_handle_at) from now on.
std::shared_ptr<int> CountProbes() {
  auto count = std::make_shared<int>(0);
  auto arm = std::make_shared<absl::AnyInvocable<void()>>();
  *arm = [count, arm] {
    NameToHandleHook() = [count, arm] {
      ++*count;
      (*arm)();
    };
  };
  (*arm)();
  return count;
}

// --- A listing with unknown names (formal/listing.tla) --------------------

// --- Cancellation (Phase 22; docs/design.md, "Cancellation") -------------
//
// An interrupted request leaves out, at an interruption point
// (dcfs/interruption_point.h), the work that it can do without, and replies
// what a local disk would, never EINTR: a listing at least one name. It leaves
// the cache as the tri-state rule wants: nothing recorded it did not finish,
// every guard released, no transaction open (formal/dcfs.tla's Interrupt,
// GuardsBalanced).

// A listed directory d, some of whose names the cache has lost.
class ListingPartsTest : public DirCacheFSTest {
 protected:
  static constexpr size_t kNames = 5;

  void Build() {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
    for (size_t i = 0; i < kNames; ++i) {
      WriteFile(Path(absl::StrCat("d/f", i)));
    }
    StopTheClockLater();  // This listing stamps d, and none of a test's.
    Start();
    ASSERT_OK_AND_ASSIGN(d_, Id("d"));
    ASSERT_OK_AND_ASSIGN(whole_, List(d_, false));
    ASSERT_THAT(whole_, ::testing::SizeIs(kDots + kNames));
    ctx_.interrupts = &interrupts_;
  }
  void TearDown() override {
    ctx_.interrupts = &NoInterrupts();
    DirCacheFSTest::TearDown();
  }

  // Name `i` of the listing, "." and ".." not counted.
  const std::string &Name(size_t i) const { return whole_[kDots + i]; }
  // The listing's first `n` names, "." and ".." counted, or those from `n` on.
  std::vector<std::string> First(size_t n) const {
    return {whole_.begin(), whole_.begin() + static_cast<ptrdiff_t>(n)};
  }
  std::vector<std::string> From(size_t n) const {
    return {whole_.begin() + static_cast<ptrdiff_t>(n), whole_.end()};
  }
  // The buffer that a READDIR needs for `names`.
  static uint32_t RoomFor(const std::vector<std::string> &names) {
    size_t room = 0;
    for (const std::string &name : names) {
      room += FUSE_DIRENT_ALIGN(FUSE_NAME_OFFSET + name.size());
    }
    return static_cast<uint32_t>(room);
  }
  void Lose(const std::vector<std::string> &names) {
    ASSERT_THAT(MarkUnknown(ctx_, d_, names), IsOk());
  }

  // As a directory that was never listed.
  void Unlist() {
    ASSERT_THAT(
        db_.Exec(absl::StrCat("DELETE FROM dentries WHERE parent = ", d_)),
        IsOk());
    ASSERT_THAT(MarkDirComplete(ctx_, d_, false), IsOk());
  }
  // Lists d anew, with its rows in the reverse of the directory's own order.
  void ReverseRows() {
    Unlist();
    ASSERT_THAT(List(d_, false), IsOk());
    ASSERT_THAT(db_.Exec(absl::StrCat(
                    "UPDATE dentries SET rowid = (SELECT 2 * MAX(rowid) FROM "
                    "dentries) - rowid WHERE parent = ",
                    d_)),
                IsOk());
    ASSERT_OK_AND_ASSIGN(whole_, List(d_, false));
  }
  // The part of a listing after `offset`, by an open of its own, from a disk
  // that fails the first probe and, after `read` names, "." and ".." counted,
  // the reading of them.
  absl::StatusOr<ListingPart> PartOfNames(bool plus, size_t read,
                                          off_t offset = 0) {
    // What getdents64 writes for a name of Build's.
    constexpr size_t kRecord = 3 * sizeof(uint64_t);
    NameToHandleFailure() = EIO;
    NamesUnreadable() = UnreadableNames::kAfterTheFirst;
    ShortGetdents() = kRecord * (kDots + kNames - read);
    absl::StatusOr<ListingPart> part = ListPart(d_, plus, offset);
    NameToHandleFailure() = 0;
    NamesUnreadable() = UnreadableNames::kNone;
    ShortGetdents() = 0;
    return part;
  }
  // The names of `part` and of every one after it, each by an open of its own.
  absl::StatusOr<std::vector<std::string>> WithTheRest(bool plus,
                                                       ListingPart part) {
    std::vector<std::string> given = part.names;
    while (!part.names.empty()) {
      ASSIGN_OR_RETURN(part, ListPart(d_, plus, part.next));
      absl::c_copy(part.names, std::back_inserter(given));
    }
    // (The dots are not in question: nfsd has its own.)
    std::erase_if(given, [](const std::string &name) {
      return name == "." || name == "..";
    });
    return given;
  }
  // The rows of d, by their cursors.
  absl::StatusOr<std::vector<std::pair<int64_t, std::string>>> Rows() {
    std::vector<std::pair<int64_t, std::string>> rows;
    RETURN_IF_ERROR(ListDir(ctx_, d_, 0,
                            [&](std::string_view name, InodeId /*child*/,
                                int64_t cursor) -> absl::StatusOr<bool> {
                              rows.emplace_back(cursor, name);
                              return true;
                            }));
    ASSIGN_OR_RETURN(std::vector<UnknownRow> unknown,
                     ListUnknownRows(ctx_, d_, 0, kNames));
    for (const UnknownRow &row : unknown) {
      rows.emplace_back(row.cursor, row.name);
    }
    return rows;
  }
  // The cache cannot write the name's row.
  void Damage(std::string_view name) {
    ASSERT_THAT(db_.Exec(absl::StrCat(
                    "CREATE TEMP TRIGGER damaged_", name,
                    " BEFORE UPDATE ON dentries WHEN NEW.name = CAST('", name,
                    "' AS BLOB) BEGIN SELECT RAISE(FAIL, 'damaged'); END")),
                IsOk());
  }

  void RemoveDirectory() {
    for (const std::string &name : From(kDots)) {
      ASSERT_THAT(
          BackingUnlinkat(DirFd::Cwd(), Path(absl::StrCat("d/", name)), 0),
          IsOk());
    }
    ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("d"), AT_REMOVEDIR), IsOk());
  }

  // The cache cannot record that a name is gone, as on a full disk.
  void RefuseAbsences() {
    ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_absent BEFORE UPDATE ON "
                         "dentries WHEN NEW.state = 'absent' "
                         "BEGIN SELECT RAISE(FAIL, 'refused'); END"),
                IsOk());
  }

  static constexpr size_t kDots = 2;  // "." and ".."
  static constexpr uint32_t kRoom = kRoomyListingBuffer;
  InodeId d_ = 0;
  std::vector<std::string> whole_;  // what d lists, in order
  FakeInterrupts interrupts_;
};

// An unknown name costs a listing one probe, not a new read of the directory,
// and keeps its place.
TEST_F(ListingPartsTest, AnUnknownNameIsProbedAlone) {
  Build();
  CountBackingCalls reads("getdents64");
  observers_->Add(&reads);
  for (bool plus : {false, true}) {
    Lose({Name(1)});
    // (No step of the model loses a name, so the trace begins after the last.)
    if (plus) StartTrace();
    std::shared_ptr<int> probes = CountProbes();
    EXPECT_THAT(List(d_, plus), IsOkAndHolds(ElementsAreArray(whole_)));
    EXPECT_EQ(*probes, 1);
  }
  observers_->Remove(&reads);
  EXPECT_EQ(reads.count, 0);
  EXPECT_THAT(IsDirComplete(ctx_, d_), IsOkAndHolds(true));
}

// Interrupted, a listing ends before its first unknown name: it says nothing
// of that name and gives none behind it, to which the reader would not come
// back. (Rule 1 of formal/listing.tla.)
TEST_F(ListingPartsTest, AnInterruptedListingStopsAtTheFirstUnknownName) {
  Build();
  Lose({Name(1), Name(kNames - 2)});
  StartTrace();
  interrupts_.at = 1;
  std::shared_ptr<int> probes = CountProbes();
  CountBackingCalls opens("open_by_handle_at");
  observers_->Add(&opens);
  ASSERT_OK_AND_ASSIGN(ListingPart part, ListPart(d_, false, 0));
  EXPECT_THAT(part.names, ElementsAreArray(First(kDots + 1)));
  EXPECT_EQ(*probes, 0);
  observers_->Remove(&opens);
  EXPECT_EQ(opens.count, 0);
  // The next one brings the listing on: a name, and those known behind it.
  ASSERT_OK_AND_ASSIGN(part, ListPart(d_, false, part.next));
  EXPECT_THAT(part.names, ElementsAre(Name(1), Name(2)));
  EXPECT_EQ(*probes, 1);
}

// A program with a signal at every request comes to the end of its listing,
// and is told of the end only when every name was given. (Rule 2.)
TEST_F(ListingPartsTest, AListingInterruptedAtEachRequestGivesEveryNameOnce) {
  Build();
  Lose(From(kDots));
  StartTrace();
  interrupts_.at = 1;
  std::shared_ptr<int> probes = CountProbes();
  std::vector<std::string> given;
  ListingPart part = {.names = {}, .next = 0};
  size_t requests = 0;
  do {
    ASSERT_OK_AND_ASSIGN(part, ListPart(d_, false, part.next));
    absl::c_copy(part.names, std::back_inserter(given));
    ++requests;
  } while (!part.names.empty());
  EXPECT_THAT(given, ElementsAreArray(whole_));
  EXPECT_EQ(*probes, static_cast<int>(kNames));
  // One for each name, the dots with the first, and one that finds the end.
  EXPECT_EQ(requests, kNames + 1);
}

// A reply with room for the names before the first unknown one is full there,
// and asks for no name it cannot give.
TEST_F(ListingPartsTest, AReplyFullAtTheUnknownNameProbesNothing) {
  Build();
  Lose({Name(1)});
  StartTrace();
  std::shared_ptr<int> probes = CountProbes();
  ASSERT_OK_AND_ASSIGN(ListingPart part,
                       ListPart(d_, false, 0, RoomFor(First(kDots + 1))));
  EXPECT_THAT(part.names, ElementsAreArray(First(kDots + 1)));
  EXPECT_EQ(*probes, 0);
  EXPECT_THAT(List(d_, false, part.next),
              IsOkAndHolds(ElementsAreArray(From(kDots + 1))));
  EXPECT_EQ(*probes, 1);
}

// Unknown names that are gone (removals that were not recorded) are left out,
// also by a listing that has nothing else yet: no reply, not even an
// interrupted one's, is empty before the end.
TEST_F(ListingPartsTest, AnUnknownNameThatIsGoneIsNotListed) {
  Build();
  Lose({Name(0), Name(1), Name(kNames - 1)});
  for (size_t gone : {size_t{0}, size_t{1}, kNames - 1}) {
    ASSERT_THAT(
        BackingUnlinkat(DirFd::Cwd(), Path(absl::StrCat("d/", Name(gone))), 0),
        IsOk());
  }
  ASSERT_OK_AND_ASSIGN(ListingPart dots,
                       ListPart(d_, false, 0, RoomFor(First(kDots))));
  ASSERT_THAT(dots.names, ElementsAre(".", ".."));
  interrupts_.at = 1;
  EXPECT_THAT(List(d_, false, dots.next),
              IsOkAndHolds(ElementsAre(Name(2), Name(kNames - 2))));
  EXPECT_EQ(Cached(d_, Name(0)).first, LookupResult::Kind::kNegative);
}

// Nor is one whose absence the cache cannot record (its disk is full): the
// probe said it, once, so the listing goes past it and comes to its end.
TEST_F(ListingPartsTest, AnUnrecordedAbsenceIsLeftOutToo) {
  Build();
  RefuseAbsences();
  // (Its removal is recorded no more than the probe.)
  ASSERT_EQ(Unlink(d_, Name(1)).error, 0);
  ASSERT_EQ(Cached(d_, Name(1)).first, LookupResult::Kind::kUnknown);
  CountBackingCalls asked("ProbeChild");
  observers_->Add(&asked);
  std::vector<std::string> left = whole_;
  std::erase(left, Name(1));
  EXPECT_THAT(List(d_, false), IsOkAndHolds(ElementsAreArray(left)));
  observers_->Remove(&asked);
  EXPECT_EQ(asked.count, 1);
  EXPECT_EQ(Cached(d_, Name(1)).first, LookupResult::Kind::kUnknown);
}

// But not if the directory changed since: the name may be there now.
TEST_F(ListingPartsTest, AnAbsenceBeforeAChangeIsEagain) {
  Build();
  RefuseAbsences();
  ASSERT_EQ(Unlink(d_, Name(0)).error, 0);
  MutateAfterTheProbe mutate;
  observers_->Add(&mutate);
  EXPECT_EQ(ErrnoOf(List(d_, false, kDots).status()), EAGAIN);
  observers_->Remove(&mutate);
}

// With the cache's disk full and the directory changed, the listing cannot be
// recorded anew: it gives the names before the unknown one, and then fails
// rather than end.
TEST_F(ListingPartsTest, AChangedDirectoryThatCannotBeRecordedHasNoEnd) {
  Build();
  Lose({Name(1)});
  ASSERT_THAT(
      BackingUnlinkat(DirFd::Cwd(), Path(absl::StrCat("d/", Name(1))), 0),
      IsOk());
  WriteFile(Path("d/new"));
  RefuseAbsences();
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_new BEFORE INSERT ON "
                       "dentries BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  ASSERT_OK_AND_ASSIGN(ListingPart part, ListPart(d_, false, 0));
  EXPECT_THAT(part.names, ElementsAreArray(First(kDots + 1)));
  EXPECT_THAT(List(d_, false, part.next), Not(IsOk()));
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_new"), IsOk());
  std::vector<std::string> now = From(kDots + 2);
  now.emplace_back("new");
  EXPECT_THAT(List(d_, false, part.next),
              IsOkAndHolds(::testing::UnorderedElementsAreArray(now)));
}

// A listing's parts are what the buffer holds: a round resolves no more unknown
// names than fit, and one that is full before it comes to any resolves none.
TEST_F(ListingPartsTest, AReplyResolvesOnlyWhatItHolds) {
  Build();
  Lose({Name(1), Name(2)});
  std::shared_ptr<int> probes = CountProbes();
  ASSERT_OK_AND_ASSIGN(ListingPart part,
                       ListPart(d_, false, 0, RoomFor(First(kDots))));
  EXPECT_THAT(part.names, ElementsAreArray(First(kDots)));
  EXPECT_EQ(*probes, 0);
  ASSERT_OK_AND_ASSIGN(
      part, ListPart(d_, false, part.next, RoomFor({Name(0), Name(1)})));
  EXPECT_THAT(part.names, ElementsAre(Name(0), Name(1)));
  EXPECT_EQ(*probes, 1);
}

// The names a reply resolves are recorded together: each transaction writes
// some ten pages to the log, whatever it records.
TEST_F(ListingPartsTest, TheNamesOfAReplyAreRecordedInOneTransaction) {
  Build();
  Lose(From(kDots));
  StartTrace();
  int commits = 0;
  sqlite3_commit_hook(
      HarnessDb(),
      [](void *absl_nonnull count) {
        ++*static_cast<int *>(count);
        return 0;
      },
      &commits);
  // (What follows the reply is not the listing's.)
  after_reply_ = [] { sqlite3_commit_hook(HarnessDb(), nullptr, nullptr); };
  ASSERT_OK_AND_ASSIGN(ListingPart part, ListPart(d_, false, kDots));
  EXPECT_THAT(part.names, ElementsAreArray(From(kDots)));
  EXPECT_EQ(commits, 1);
}

// The second probe of a name fails after its statx.
class FailTheSecondProbe : public ProtocolEvents {
 public:
  void ResolveProbed(Context & /*ctx*/, Ino /*parent*/,
                     std::string_view /*name*/,
                     const NameProbe & /*probe*/) override {
    if (++probes_ == 2) NameToHandleFailure() = EIO;
  }

 private:
  int probes_ = 0;
};

// A name that cannot be read loses nothing of those probed before it: they are
// recorded, and only it is asked for again.
TEST_F(ListingPartsTest, WhatWasProbedBeforeABadNameIsRecorded) {
  Build();
  Lose({Name(1), Name(2), Name(kNames - 2)});
  CountBackingCalls asked("ProbeChild");
  observers_->Add(&asked);
  FailTheSecondProbe fail;
  observers_->Add(&fail);
  ASSERT_OK_AND_ASSIGN(ListingPart part, ListPart(d_, false, 0));
  observers_->Remove(&fail);
  EXPECT_THAT(part.names, ElementsAreArray(whole_));
  EXPECT_EQ(asked.count, 2);
  EXPECT_EQ(Cached(d_, Name(1)).first, LookupResult::Kind::kFound);
  EXPECT_THAT(List(d_, false), IsOkAndHolds(ElementsAreArray(whole_)));
  observers_->Remove(&asked);
  EXPECT_EQ(asked.count, 2 + 2);
}

// If the names cannot be recorded, one that is gone is left out, and the
// listing ends before the first that is there.
TEST_F(ListingPartsTest, OfUnrecordedNamesTheGoneAreLeftOut) {
  Build();
  Lose({Name(1), Name(2)});
  ASSERT_THAT(
      BackingUnlinkat(DirFd::Cwd(), Path(absl::StrCat("d/", Name(1))), 0),
      IsOk());
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_present BEFORE UPDATE ON "
                       "dentries WHEN NEW.state = 'present' "
                       "BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  ASSERT_OK_AND_ASSIGN(ListingPart part, ListPart(d_, false, 0));
  EXPECT_THAT(part.names, ElementsAreArray(First(kDots + 1)));
  EXPECT_THAT(List(d_, false, part.next), Not(IsOk()));
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_present"), IsOk());
  EXPECT_THAT(List(d_, false, part.next),
              IsOkAndHolds(ElementsAreArray(From(kDots + 2))));
}

// Makes the `at`-th statx from Arm on fail.
struct FailNthStatx {
  int at = 0;
  int seen = 0;
  void Arm() {
    StatxHook() = [this] {
      if (++seen == at) StatxFailure() = EIO;
      Arm();
    };
  }
};

// Every statement of a listing fails in turn (a read error of the cache's
// disk), and with it the request: never an end of the listing that is none. Of
// a directory with an unknown name, and of one not listed.
TEST_F(ListingPartsTest, AFailedStatementIsNoEnd) {
  Build();
  struct Fault {
    int at = 0;
    int seen = 0;
  };
  for (bool listed : {true, false}) {
    SCOPED_TRACE(listed);
    Fault fault;
    int failed = 0;
    do {
      SCOPED_TRACE(++fault.at);
      Lose({Name(1)});
      ASSERT_THAT(MarkDirComplete(ctx_, d_, listed), IsOk());
      fault.seen = 0;
      ASSERT_EQ(sqlite3_trace_v2(
                    db_.Get(), SQLITE_TRACE_STMT,
                    [](unsigned /*event*/, void *absl_nonnull armed,
                       void *absl_nullable /*statement*/,
                       void *absl_nullable /*sql*/) {
                      Fault &round = *static_cast<Fault *>(armed);
                      if (++round.seen == round.at) {
                        sqlite3_interrupt(HarnessDb());
                      }
                      return 0;
                    },
                    &fault),
                SQLITE_OK);
      // (What follows the reply is not the listing's.)
      after_reply_ = [] {
        EXPECT_EQ(sqlite3_trace_v2(HarnessDb(), 0, nullptr, nullptr),
                  SQLITE_OK);
      };
      absl::StatusOr<ListingPart> part = ListPart(d_, false, kDots);
      if (part.ok()) {
        EXPECT_THAT(part->names, Not(IsEmpty()));
      } else {
        ++failed;
      }
    } while (fault.seen >= fault.at);
    EXPECT_GT(failed, 0);
    EXPECT_THAT(List(d_, false),
                IsOkAndHolds(::testing::UnorderedElementsAreArray(whole_)));
  }
}

// Nor is a statx that fails, whichever of a listing's: the directory's before
// the probes, or a name's.
TEST_F(ListingPartsTest, AFailedStatxIsNoEnd) {
  Build();
  FailNthStatx statx;
  do {
    SCOPED_TRACE(++statx.at);
    Lose({Name(0), Name(1)});
    statx.seen = 0;
    statx.Arm();
    absl::StatusOr<ListingPart> part = ListPart(d_, false, kDots);
    StatxHook() = {};
    ASSERT_THAT(part, IsOk());
    EXPECT_THAT(part->names, ElementsAreArray(From(kDots)));
  } while (statx.seen >= statx.at);
  EXPECT_GT(statx.at, 2);
  EXPECT_THAT(List(d_, false), IsOkAndHolds(ElementsAreArray(whole_)));
}

// One name that cannot be recorded, for a reason of its own (a damaged row),
// keeps back none before it: they are listed, and known from then on. One that
// is gone is left out, and the listing goes on.
TEST_F(ListingPartsTest, ANameThatCannotBeRecordedKeepsNoneBeforeItBack) {
  Build();
  ASSERT_THAT(
      BackingUnlinkat(DirFd::Cwd(), Path(absl::StrCat("d/", Name(1))), 0),
      IsOk());
  ASSERT_THAT(RefreshAttrs(ctx_, d_), IsOk());
  ASSERT_THAT(MarkDirComplete(ctx_, d_, true), IsOk());
  Lose({Name(0), Name(1), Name(2), Name(kNames - 2), Name(kNames - 1)});
  Damage(Name(1));
  Damage(Name(kNames - 2));
  ASSERT_OK_AND_ASSIGN(ListingPart part, ListPart(d_, false, kDots));
  EXPECT_THAT(part.names, ElementsAre(Name(0), Name(2)));
  EXPECT_THAT(List(d_, false, part.next), Not(IsOk()));
  EXPECT_EQ(Cached(d_, Name(2)).first, LookupResult::Kind::kFound);
}

// What was undone of them together is no step: each is one of its own.
TEST_F(ListingPartsTest, NamesBeforeOneThatCannotBeRecordedAreTraced) {
  Build();
  auto [made, s] = Mkdir(d_, "s");
  ASSERT_EQ(made.error, 0);
  ASSERT_THAT(List(d_, false),
              IsOkAndHolds(::testing::SizeIs(kDots + kNames + 1)));
  Lose({Name(0), Name(1), "s"});
  ASSERT_THAT(MarkAttrsUnknown(ctx_, s), IsOk());
  Damage("s");
  StartTrace();
  ASSERT_OK_AND_ASSIGN(ListingPart part, ListPart(d_, false, 0));
  EXPECT_THAT(part.names, ElementsAreArray(whole_));
}

// A directory that is gone when its unknown name is to be probed has no rows
// left: that is no end of the listing. (ENOENT is what getdents64 says of a
// removed directory, fs/readdir.c:iterate_dir, Linux v7.3.)
TEST_F(ListingPartsTest, ADirectoryThatIsGoneIsNoEndOfItsListing) {
  Build();
  Lose({Name(1)});
  ASSERT_OK_AND_ASSIGN(ListingPart part,
                       ListPart(d_, false, 0, RoomFor(First(kDots + 1))));
  ASSERT_THAT(part.names, ElementsAreArray(First(kDots + 1)));
  RemoveDirectory();
  EXPECT_EQ(ErrnoOf(ListPart(d_, false, part.next).status()), ENOENT);
}

// Nor are the names given that the cache still knows, also if an interrupt
// comes while the directory is opened.
TEST_F(ListingPartsTest, ADirectoryThatIsGoneGivesNoCachedName) {
  Build();
  Lose({Name(1)});
  RemoveDirectory();
  EXPECT_EQ(ErrnoOf(ListPart(d_, false, 0).status()), ENOENT);
}

TEST_F(ListingPartsTest, AnInterruptedOpenOfAGoneDirectoryGivesNoCachedName) {
  Build();
  Lose({Name(1)});
  RemoveDirectory();
  OpenByHandleHook() = [&] { interrupts_.at = interrupts_.checkpoints + 1; };
  EXPECT_EQ(ErrnoOf(ListPart(d_, false, 0).status()), ENOENT);
}

// A directory whose times moved is found changed when its unknown name is to be
// probed: the listing is of what it holds now, not the end of what the cache
// had.
TEST_F(ListingPartsTest, ADirectoryFoundChangedIsReadAgain) {
  Build();
  Lose({Name(1)});
  WriteFile(Path("d/new"));
  std::vector<std::string> now = whole_;
  now.emplace_back("new");
  EXPECT_THAT(List(d_, false),
              IsOkAndHolds(::testing::UnorderedElementsAreArray(now)));
}

// A name that cannot be read is listed all the same, as natively: the backing's
// getdents64 reads no inode. (F3126.)
TEST_F(ListingPartsTest, ANameThatCannotBeReadIsListed) {
  Build();
  for (bool plus : {false, true}) {
    SCOPED_TRACE(plus);
    Lose({Name(1)});
    NameToHandleFailure() = EIO;
    ASSERT_OK_AND_ASSIGN(ListingPart part, ListPart(d_, plus, 0));
    EXPECT_EQ(NameToHandleFailure(), 0) << "not probed";
    EXPECT_THAT(part.names, ElementsAreArray(whole_));
    ASSERT_OK_AND_ASSIGN(
        struct stat native,
        BackingFstatat(DirFd::Cwd(), Path(absl::StrCat("d/", Name(1))), 0));
    EXPECT_EQ(part.inos[kDots + 1], native.st_ino);
    EXPECT_EQ(Cached(d_, Name(1)).first, LookupResult::Kind::kUnknown);
  }
}

// So is one of a directory that was not listed before, and those after it. The
// others can be used: each is looked up alone.
TEST_F(ListingPartsTest, AFirstListingHasTheNamesThatCannotBeRead) {
  Build();
  for (bool plus : {false, true}) {
    SCOPED_TRACE(plus);
    Unlist();
    NameToHandleFailure() = EIO;
    EXPECT_THAT(List(d_, plus),
                IsOkAndHolds(::testing::UnorderedElementsAreArray(whole_)));
    EXPECT_EQ(NameToHandleFailure(), 0) << "not probed";
    for (std::string_view name : From(kDots)) {
      EXPECT_EQ(Lookup(d_, name).first.error, 0) << name;
    }
  }
}

// A lookup fails for its own name alone, and in a directory that no program has
// listed it reads that name and no listing.
TEST_F(ListingPartsTest, ALookupReadsItsOwnNameAlone) {
  Build();
  Unlist();
  CountBackingCalls reads("getdents64");
  CountBackingCalls probes("ProbeChild");
  observers_->Add(&reads);
  observers_->Add(&probes);
  NameToHandleFailure() = EIO;
  EXPECT_EQ(Lookup(d_, Name(1)).first.error, -EIO);
  EXPECT_EQ(Lookup(d_, Name(kNames - 1)).first.error, 0);
  observers_->Remove(&probes);
  observers_->Remove(&reads);
  EXPECT_EQ(reads.count, 0);
  EXPECT_EQ(probes.count, 2);
}

// The names that the listings of a population give its observers.
class NamesListed : public ProtocolEvents {
 public:
  void PopulateRead(Context & /*ctx*/, Ino /*dir*/,
                    ListingFn listing) override {
    listing([this](std::string_view name, const NameProbe & /*probe*/) {
      names.emplace_back(name);
    });
  }
  std::vector<std::string> names;
};

// The names that lookups have read are not read again when the directory is
// first listed, but one that leads to another object by now is.
TEST_F(DirCacheFSTest, AFirstListingProbesTheNamesNotLookedUp) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  for (std::string_view name : {"d/a", "d/b", "d/c", "d/e", "other"}) {
    WriteFile(Path(name));
  }
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_OK_AND_ASSIGN(InodeId a, Id("a", d));
  ASSERT_OK_AND_ASSIGN(InodeId b, Id("b", d));
  ASSERT_THAT(BackingRenameat2(DirFd::Cwd(), Path("other"), DirFd::Cwd(),
                               Path("d/b"), 0),
              IsOk());
  // So that the change is not seen by the directory's times.
  ASSERT_THAT(MarkAttrsUnknown(ctx_, d), IsOk());
  std::shared_ptr<int> probes = CountProbes();
  NamesListed listed;
  observers_->Add(&listed);
  EXPECT_THAT(List(d, false), IsOkAndHolds(UnorderedElementsAre(
                                  ".", "..", "a", "b", "c", "e")));
  observers_->Remove(&listed);
  EXPECT_EQ(*probes, 3) << "b, c and e";
  EXPECT_THAT(listed.names, UnorderedElementsAre("a", "b", "c", "e"));
  EXPECT_THAT(IsDirComplete(ctx_, d), IsOkAndHolds(true));
  EXPECT_THAT(Id("a", d), IsOkAndHolds(a));
  EXPECT_THAT(Id("b", d), IsOkAndHolds(Not(b)));
}

// Nor does it end the suspicion of a client's name that a lookup has read.
TEST_F(DirCacheFSTest, AListingThatKnowsTheClientsNameEndsNoSuspicion) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/.nfs01"));
  Start();
  HideRemovedFiles();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_THAT(Id(".nfs01", d), IsOk());
  hidden_->Suspect(d, {});
  std::shared_ptr<int> probes = CountProbes();
  ASSERT_THAT(PopulateDirectory(ctx_, d).status(), IsOk());
  EXPECT_EQ(*probes, 0);
  EXPECT_TRUE(hidden_->IsSuspect(d));
}

// A disk that fails may take seconds for each failure: after the first one an
// open directory's listing asks for no other inode, from the start again
// neither, and another open's asks once more.
TEST_F(ListingPartsTest, AnOpenDirectoryMeetsOneFailure) {
  Build();
  CountBackingCalls asked("ProbeChild");
  observers_->Add(&asked);
  absl::Cleanup remove = [&] { observers_->Remove(&asked); };
  for (int opens : {1, 2}) {
    SCOPED_TRACE(opens);
    Lose(From(kDots));
    uint64_t fh = OpenDirectoryOf(d_);
    for (int from_the_start : {1, 2}) {
      SCOPED_TRACE(from_the_start);
      NameToHandleFailure() = from_the_start == 1 ? EIO : 0;
      std::vector<std::string> given;
      ListingPart part = {.names = {}, .next = 0};
      do {
        ASSERT_OK_AND_ASSIGN(
            part, ListPart(d_, false, part.next, RoomFor(First(kDots)), fh));
        absl::c_copy(part.names, std::back_inserter(given));
      } while (!part.names.empty());
      EXPECT_THAT(given, ElementsAreArray(whole_));
    }
    EXPECT_EQ(asked.count, opens);
  }
}

// Nor does the access time of its replies, whose rule needs the directory's own
// attributes: one failure of theirs, and none after another read's.
TEST_F(ListingPartsTest, TheAccessTimeOfAListingMeetsOneFailure) {
  Build();
  for (bool failed_before : {false, true}) {
    SCOPED_TRACE(failed_before);
    uint64_t fh = OpenDirectoryOf(d_);
    ListingPart part = {.names = {}, .next = 0};
    if (failed_before) {
      Lose({Name(0)});
      NameToHandleFailure() = EIO;
      ASSERT_OK_AND_ASSIGN(
          part, ListPart(d_, false, 0, RoomFor(First(kDots + 1)), fh));
      ASSERT_EQ(NameToHandleFailure(), 0) << "not probed";
      ASSERT_THAT(part.names, ElementsAreArray(First(kDots + 1)));
    }
    ASSERT_THAT(MarkAttrsUnknown(ctx_, d_), IsOk());
    std::vector<int> failures(2 * whole_.size(), EIO);
    OpenByHandleFailures() = {failures.begin(), failures.end()};
    std::vector<std::string> given = part.names;
    do {
      ASSERT_OK_AND_ASSIGN(
          part, ListPart(d_, false, part.next, RoomFor(First(kDots)), fh));
      absl::c_copy(part.names, std::back_inserter(given));
    } while (!part.names.empty());
    size_t asked = failures.size() - OpenByHandleFailures().size();
    OpenByHandleFailures().clear();
    EXPECT_THAT(given, ElementsAreArray(whole_));
    EXPECT_EQ(asked, failed_before ? 0u : 1u);
  }
}

// READDIRPLUS too, and of names it knows whose attributes it does not.
TEST_F(ListingPartsTest, AReaddirplusMeetsOneFailure) {
  Build();
  for (size_t i : {size_t{0}, size_t{2}}) {
    ASSERT_OK_AND_ASSIGN(LookupResult found, CachedLookup(ctx_, d_, Name(i)));
    ASSERT_THAT(MarkAttrsUnknown(ctx_, found.id), IsOk());
  }
  OpenByHandleFailures() = {EIO, EIO};
  ASSERT_OK_AND_ASSIGN(auto entries, PlusEntries(d_));
  EXPECT_THAT(OpenByHandleFailures(), ElementsAre(EIO)) << "asked again";
  OpenByHandleFailures().clear();
  EXPECT_THAT(entries, ::testing::SizeIs(kDots + kNames));
  for (size_t i = 0; i < kNames; ++i) {
    EXPECT_EQ(entries[Name(i)].nodeid == 0, i == 0 || i == 2) << i;
    EXPECT_NE(entries[Name(i)].attr.ino, 0u);
    EXPECT_TRUE(S_ISREG(entries[Name(i)].attr.mode));
  }
}

// A name whose object is found gone is asked for again; if the disk fails then,
// the name is listed as the backing lists it.
TEST_F(ListingPartsTest, ANameWhoseObjectIsLostIsListedOnAFailingDisk) {
  Build();
  ASSERT_OK_AND_ASSIGN(LookupResult found, CachedLookup(ctx_, d_, Name(1)));
  ASSERT_THAT(MarkAttrsUnknown(ctx_, found.id), IsOk());
  std::string path = Path(absl::StrCat("d/", Name(1)));
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), path, 0), IsOk());
  WriteFile(path);
  ASSERT_OK_AND_ASSIGN(struct stat native,
                       BackingFstatat(DirFd::Cwd(), path, 0));
  OpenByHandleFailures() = {ESTALE};
  NameToHandleFailure() = EIO;
  ASSERT_OK_AND_ASSIGN(auto entries, PlusEntries(d_));
  EXPECT_EQ(NameToHandleFailure(), 0) << "not asked for again";
  EXPECT_THAT(entries, SizeIs(kDots + kNames));
  EXPECT_EQ(entries[Name(1)].nodeid, 0u);
  EXPECT_EQ(entries[Name(1)].attr.ino, native.st_ino);
}

// The kernel gets nothing to link for a name that is not known, and asks for it
// when it is used.
TEST_F(ListingPartsTest, ANameThatCannotBeReadHasNoNodeid) {
  Build();
  Lose({Name(1)});
  NameToHandleFailure() = EIO;
  ASSERT_OK_AND_ASSIGN(auto entries, PlusEntries(d_));
  EXPECT_EQ(entries[Name(1)].nodeid, 0u);
  EXPECT_TRUE(S_ISREG(entries[Name(1)].attr.mode));
  EXPECT_NE(entries[Name(2)].nodeid, 0u);
}

// If a later part of the directory cannot be read, the listing gives the names
// before that and then the error, as natively; also of one not listed before.
TEST_F(ListingPartsTest, TheNamesBeforeAnErrorAreGivenAndThenTheError) {
  Build();
  for (bool plus : {false, true}) {
    for (bool listed : {false, true}) {
      SCOPED_TRACE(absl::StrCat("plus ", plus, ", listed ", listed));
      if (listed) {
        Lose({Name(1)});
        NameToHandleFailure() = EIO;
      } else {
        Unlist();
      }
      NamesUnreadable() = UnreadableNames::kAfterTheFirst;
      uint64_t fh = OpenDirectoryOf(d_);
      ASSERT_OK_AND_ASSIGN(ListingPart part, ListPart(d_, plus, 0, kRoom, fh));
      EXPECT_THAT(part.names, ::testing::UnorderedElementsAreArray(whole_));
      EXPECT_EQ(ErrnoOf(ListPart(d_, plus, part.next, kRoom, fh).status()),
                EIO);
      NamesUnreadable() = UnreadableNames::kNone;
      NameToHandleFailure() = 0;
      EXPECT_THAT(List(d_, plus),
                  IsOkAndHolds(::testing::UnorderedElementsAreArray(whole_)));
    }
  }
}

// nfsd opens the directory again for each part of a client's listing. If a part
// was read from a disk that failed amid the names, and the disk works again
// before the next part, the client still gets every name, or an error.
TEST_F(ListingPartsTest, APartOnAFailingDiskHidesNoNameFromTheNextOpen) {
  Build();
  for (bool plus : {false, true}) {
    // How many names the disk still gave: each number of them.
    for (size_t read = 1; read < kDots + kNames; ++read) {
      for (bool known : {false, true}) {
        SCOPED_TRACE(
            absl::StrCat("plus ", plus, ", read ", read, ", known ", known));
        ReverseRows();
        Lose(known ? std::vector<std::string>{Name(0)} : From(kDots));
        ASSERT_OK_AND_ASSIGN(ListingPart part, PartOfNames(plus, read));
        ASSERT_OK_AND_ASSIGN(std::vector<std::string> given,
                             WithTheRest(plus, std::move(part)));
        EXPECT_THAT(given, ::testing::UnorderedElementsAreArray(From(kDots)));
      }
    }
  }
}

// Nor is a name given twice, if it is a later part that the disk fails.
TEST_F(ListingPartsTest, ALaterPartOnAFailingDiskGivesEachNameOnce) {
  Build();
  for (bool plus : {false, true}) {
    for (size_t read = 1; read < kDots + kNames; ++read) {
      SCOPED_TRACE(absl::StrCat("plus ", plus, ", read ", read));
      ReverseRows();
      Lose({Name(2)});
      interrupts_.at = 1;  // The first part ends before the lost name.
      ASSERT_OK_AND_ASSIGN(ListingPart first, ListPart(d_, plus, 0));
      interrupts_.at = 0;
      ASSERT_THAT(first.names, ElementsAreArray(First(kDots + 2)));
      absl::StatusOr<ListingPart> cut = PartOfNames(plus, read, first.next);
      // With no name of it after the offset, the client gets the error, and
      // asks again from there.
      if (cut.ok()) {
        absl::c_copy(cut->names, std::back_inserter(first.names));
        first.next = cut->next;
      } else {
        EXPECT_EQ(ErrnoOf(cut.status()), EIO);
      }
      ASSERT_OK_AND_ASSIGN(
          std::vector<std::string> rest,
          WithTheRest(plus, {.names = {"."}, .next = first.next}));
      absl::c_copy(rest, std::back_inserter(first.names));
      EXPECT_THAT(first.names, ::testing::UnorderedElementsAreArray(whole_));
    }
  }
}

// A row is written only if a name that was read is behind it: on a disk that
// goes on failing, each listing would else write the whole directory's.
TEST_F(ListingPartsTest, AFailingDiskMovesNoRowThatIsNotPassedOver) {
  Build();
  ReverseRows();
  Lose({Name(0)});
  ASSERT_OK_AND_ASSIGN(auto rows, Rows());
  NameToHandleFailure() = EIO;
  NamesUnreadable() = UnreadableNames::kAll;
  EXPECT_EQ(ErrnoOf(List(d_, false).status()), EIO);
  NamesUnreadable() = UnreadableNames::kNone;
  EXPECT_THAT(Rows(), IsOkAndHolds(rows)) << "no name was read";
  // One name at least, and all but two at most.
  constexpr size_t kRead = kDots + 1;
  ASSERT_THAT(PartOfNames(false, kRead), IsOk());
  ASSERT_OK_AND_ASSIGN(auto moved, Rows());
  EXPECT_NE(moved, rows);
  ASSERT_THAT(PartOfNames(false, kRead), IsOk());
  EXPECT_THAT(Rows(), IsOkAndHolds(moved)) << "the same names were read";
}

// If the cache cannot write that, the client is told: no name was given.
TEST_F(ListingPartsTest, APartWhoseRowsCannotMoveFails) {
  Build();
  ReverseRows();
  Lose({Name(0)});
  Damage(Name(1));
  EXPECT_THAT(PartOfNames(false, kDots + 1), Not(IsOk()));
  ASSERT_THAT(db_.Exec(absl::StrCat("DROP TRIGGER damaged_", Name(1))), IsOk());
  EXPECT_THAT(List(d_, false), IsOkAndHolds(ElementsAreArray(whole_)));
}

// Nor if it cannot read which rows those are.
TEST_F(ListingPartsTest, APartWhoseUnknownRowsCannotBeReadFails) {
  Build();
  ReverseRows();
  int runs = 0;
  for (bool failed = true; failed; ++runs) {
    Lose({Name(0)});
    FailsAStatement failure(db_, runs + 1, {kSqlUnknownRows});
    absl::Status part = PartOfNames(false, kDots + 1).status();
    failed = failure.failed();
    EXPECT_EQ(part.ok(), !failed) << runs;
  }
  EXPECT_GT(runs, 2);  // Before the reading, and after it.
}

// btrfs gives "." and ".." of a directory that it cannot read, and then the
// error.
TEST_F(ListingPartsTest, TheDotsComeBeforeTheError) {
  Build();
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("empty"), 0755), IsOk());
  ASSERT_THAT(MarkDirComplete(ctx_, kRootInode, false), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId empty, Id("empty"));
  NamesUnreadable() = UnreadableNames::kAfterTheFirst;
  for (bool plus : {false, true}) {
    SCOPED_TRACE(plus);
    uint64_t fh = OpenDirectoryOf(empty);
    ASSERT_OK_AND_ASSIGN(ListingPart part, ListPart(empty, plus, 0, kRoom, fh));
    EXPECT_THAT(part.names, ElementsAre(".", ".."));
    EXPECT_EQ(ErrnoOf(ListPart(empty, plus, part.next, kRoom, fh).status()),
              EIO);
  }
  // ext4 gives the error alone.
  NamesUnreadable() = UnreadableNames::kAll;
  EXPECT_EQ(ErrnoOf(List(empty, false).status()), EIO);
  EXPECT_EQ(ErrnoOf(List(empty, true).status()), EIO);
}

// The ".." of a directory whose parent the cache does not know has its inode
// number from the listing, if the backing cannot say more.
TEST_F(ListingPartsTest, TheParentOfALostDirectoryIsListed) {
  Build();
  ASSERT_OK_AND_ASSIGN(struct stat native,
                       BackingFstatat(DirFd::Cwd(), Path("d/.."), 0));
  for (bool plus : {false, true}) {
    SCOPED_TRACE(plus);
    ASSERT_THAT(MarkUnknown(ctx_, kRootInode, std::vector<std::string>{"d"}),
                IsOk());
    OpenByHandleFailures() = {EIO};
    ASSERT_OK_AND_ASSIGN(ListingPart part, ListPart(d_, plus, 0));
    EXPECT_THAT(OpenByHandleFailures(), IsEmpty());
    EXPECT_THAT(part.names, ElementsAreArray(whole_));
    EXPECT_EQ(part.inos[1], native.st_ino);
  }
}

// A name that is gone is not in the backing's listing, so it is not given
// either: an unknown one, or one that the cache still knows, as after a power
// loss with a start that could not read the directory.
TEST_F(ListingPartsTest, AGoneNameIsNotListedAfterAFailure) {
  constexpr size_t kGone = 3;
  constexpr size_t kKnownGone = 4;
  Build();
  std::vector<std::string> left = whole_;
  for (size_t gone : {kGone, kKnownGone}) {
    ASSERT_THAT(
        BackingUnlinkat(DirFd::Cwd(), Path(absl::StrCat("d/", Name(gone))), 0),
        IsOk());
    std::erase(left, Name(gone));
  }
  Lose({Name(0), Name(1), Name(kGone)});
  // (dcfs knows the directory as it is now, but not that the names are gone.)
  ASSERT_THAT(RefreshAttrs(ctx_, d_), IsOk());
  ASSERT_THAT(MarkDirComplete(ctx_, d_, true), IsOk());
  ASSERT_EQ(Cached(d_, Name(kKnownGone)).first, LookupResult::Kind::kFound);
  NameToHandleFailure() = EIO;
  EXPECT_THAT(List(d_, false), IsOkAndHolds(ElementsAreArray(left)));
}

// Nor is the name that dcfs gave a removed file.
TEST_F(ListingPartsTest, AHiddenNameIsNotListedOnAFailingDisk) {
  Build();
  HideRemovedFiles();
  ASSERT_EQ(Lookup(d_, Name(1)).first.error, 0);
  ASSERT_EQ(Unlink(d_, Name(1)).error, 0);
  ASSERT_THAT(HiddenIn(Path("d")), IsOkAndHolds(SizeIs(1)));
  std::vector<std::string> left = whole_;
  std::erase(left, Name(1));
  Unlist();
  NameToHandleFailure() = EIO;
  EXPECT_THAT(List(d_, false),
              IsOkAndHolds(testing::UnorderedElementsAreArray(left)));
}

// But if the directory itself cannot be read any more, the listing gives
// nothing, as the backing's, and says so: it is not that name alone. (A failed
// write ends btrfs so: fault_write_test.)
TEST_F(ListingPartsTest, ADirectoryThatCannotBeReadGivesNoNames) {
  Build();
  Lose({Name(1)});
  NameToHandleFailure() = EIO;
  NamesUnreadable() = UnreadableNames::kAll;
  EXPECT_EQ(ErrnoOf(List(d_, false).status()), EIO);
  EXPECT_EQ(NameToHandleFailure(), 0) << "not probed";
  NamesUnreadable() = UnreadableNames::kNone;
  EXPECT_THAT(List(d_, false), IsOkAndHolds(ElementsAreArray(whole_)));
}

// Nor one that cannot be opened.
TEST_F(ListingPartsTest, ADirectoryThatCannotBeOpenedGivesNoNames) {
  Build();
  for (bool plus : {false, true}) {
    SCOPED_TRACE(plus);
    Unlist();
    OpenByHandleFailures() = {EIO, EIO};
    EXPECT_EQ(ErrnoOf(List(d_, plus).status()), EIO);
    EXPECT_THAT(OpenByHandleFailures(), IsEmpty());
    OpenByHandleFailures().clear();
    EXPECT_THAT(List(d_, plus),
                IsOkAndHolds(::testing::UnorderedElementsAreArray(whole_)));
  }
}

// Where the names are read alone, for one cannot be probed, a listing whose
// every request is interrupted comes to its end, with each name once.
TEST_F(ListingPartsTest, AnInterruptedReadingOfTheNamesGivesEachOnce) {
  Build();
  Lose({Name(1)});
  uint64_t fh = OpenDirectoryOf(d_);
  NameToHandleFailure() = EIO;
  interrupts_.at = 1;
  std::vector<std::string> names;
  ListingPart part;
  do {
    ASSERT_OK_AND_ASSIGN(part, ListPart(d_, false, part.next, kRoom, fh));
    absl::c_copy(part.names, std::back_inserter(names));
  } while (!part.names.empty());
  EXPECT_THAT(names, ElementsAreArray(whole_));
}

// An interrupt that the backing's own getdents64 reports ends the reading: the
// request says so.
TEST_F(ListingPartsTest, AnInterruptedGetdentsIsNoAnswer) {
  Build();
  Lose({Name(1)});
  uint64_t fh = OpenDirectoryOf(d_);
  NameToHandleFailure() = EIO;
  NamesUnreadable() = UnreadableNames::kInterrupted;
  EXPECT_EQ(ErrnoOf(ListPart(d_, false, 0, kRoom, fh).status()), EINTR);
  EXPECT_EQ(NameToHandleFailure(), 0) << "not probed";
  NamesUnreadable() = UnreadableNames::kNone;
  ASSERT_OK_AND_ASSIGN(ListingPart part, ListPart(d_, false, 0, kRoom, fh));
  EXPECT_THAT(part.names, ElementsAreArray(whole_));
}

// Bytes that no kernel writes end the reading as an error does: the names
// before them are listed, and then it.
TEST_F(ListingPartsTest, AMalformedReadingEndsWithAnError) {
  Build();
  Lose({Name(1)});
  uint64_t fh = OpenDirectoryOf(d_);
  NameToHandleFailure() = EIO;
  ShortGetdents() = 1;
  ASSERT_OK_AND_ASSIGN(ListingPart part, ListPart(d_, false, 0, kRoom, fh));
  ShortGetdents() = 0;
  EXPECT_THAT(part.names, ::testing::SizeIs(whole_.size() - 1));
  EXPECT_EQ(ErrnoOf(ListPart(d_, false, part.next, kRoom, fh).status()), EIO);
}

// The cache's own errors are no failure of the backing's: they end the listing
// that goes by its names too.
TEST_F(ListingPartsTest, ACacheThatCannotBeReadEndsAListingOfTheNames) {
  Build();
  for (std::string_view table : {"dentries", "inodes"}) {
    SCOPED_TRACE(table);
    Lose({Name(0)});
    uint64_t fh = OpenDirectoryOf(d_);
    NameToHandleFailure() = EIO;
    ASSERT_OK_AND_ASSIGN(ListingPart part,
                         ListPart(d_, false, 0, RoomFor(First(kDots + 1)), fh));
    ASSERT_EQ(NameToHandleFailure(), 0) << "not probed";
    ASSERT_THAT(
        db_.Exec(absl::StrCat("ALTER TABLE ", table, " RENAME TO moved")),
        IsOk());
    EXPECT_THAT(ListPart(d_, false, part.next, kRoom, fh), Not(IsOk()));
    ASSERT_THAT(db_.Exec(absl::StrCat("ALTER TABLE moved RENAME TO ", table)),
                IsOk());
    ASSERT_OK_AND_ASSIGN(part, ListPart(d_, false, part.next, kRoom, fh));
    EXPECT_THAT(part.names, ElementsAreArray(From(kDots + 1)));
  }
}

// Nor is a damaged row, of an entry or of what "." and ".." are.
TEST_F(ListingPartsTest, ADamagedRowEndsAListingOfTheNames) {
  Build();
  ASSERT_OK_AND_ASSIGN(LookupResult found, CachedLookup(ctx_, d_, Name(2)));
  uint64_t fh = OpenDirectoryOf(d_);
  Lose({Name(0)});
  NameToHandleFailure() = EIO;
  ASSERT_THAT(ListPart(d_, false, 0, RoomFor(First(kDots + 1)), fh), IsOk());
  ASSERT_EQ(NameToHandleFailure(), 0) << "not probed";
  checker_->RecordViolations(true);  // The damaged row is its finding.
  for (InodeId id : {found.id, d_, kRootInode}) {
    SCOPED_TRACE(id);
    ASSERT_THAT(db_.Exec(absl::StrCat(
                    "UPDATE inodes SET atime_ns = 2000000000 WHERE id = ", id)),
                IsOk());
    EXPECT_THAT(ListPart(d_, true, 0, kRoom, fh), Not(IsOk()));
    RepairRows();
    EXPECT_THAT(ListPart(d_, true, 0, kRoom, fh), IsOk());
  }
}

// A name whose record the cache cannot make (its disk is full) says nothing of
// the backing's directory, which is not read for it.
TEST_F(ListingPartsTest, ANameThatCannotBeRecordedReadsNoDirectory) {
  Build();
  Lose({Name(1)});
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_present BEFORE UPDATE ON "
                       "dentries WHEN NEW.state = 'present' "
                       "BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  CountBackingCalls reads("getdents64");
  observers_->Add(&reads);
  ASSERT_OK_AND_ASSIGN(ListingPart part, ListPart(d_, false, 0));
  observers_->Remove(&reads);
  EXPECT_THAT(part.names, ElementsAreArray(First(kDots + 1)));
  EXPECT_THAT(List(d_, false, part.next), Not(IsOk()));
  EXPECT_EQ(reads.count, 0);
}

// A name that cannot be read in a directory that is found changed is asked for
// again once that is read anew: the listing is of all that is there now.
TEST_F(ListingPartsTest, AChangedDirectoryIsReadAgainAfterAFailedProbe) {
  Build();
  Lose({Name(1)});
  WriteFile(Path("d/new"));
  NameToHandleFailure() = EIO;
  std::vector<std::string> now = whole_;
  now.emplace_back("new");
  EXPECT_THAT(List(d_, false),
              IsOkAndHolds(::testing::UnorderedElementsAreArray(now)));
  EXPECT_EQ(NameToHandleFailure(), 0) << "not probed";
}

// If it cannot be read anew, its names are read alone, to the error.
TEST_F(ListingPartsTest, AChangedDirectoryThatCannotBeReadEndsWithTheError) {
  Build();
  Lose({Name(1)});
  uint64_t fh = OpenDirectoryOf(d_);
  // The change is found as the name is probed.
  NameToHandleHook() = [&] {
    NameToHandleHook() = {};
    EXPECT_THAT(MarkDirComplete(ctx_, d_, false), IsOk());
    NamesUnreadable() = UnreadableNames::kAfterTheFirst;
  };
  ASSERT_OK_AND_ASSIGN(ListingPart part, ListPart(d_, false, 0, kRoom, fh));
  EXPECT_THAT(part.names, ElementsAreArray(whole_));
  EXPECT_EQ(ErrnoOf(ListPart(d_, false, part.next, kRoom, fh).status()), EIO);
}

// A name that is there needs its row, whose number is its offset: one that a
// change of the directory kept from being recorded is EAGAIN, not asked again.
TEST_F(ListingPartsTest, AnUnrecordedNameIsEagain) {
  Build();
  Lose({Name(0)});
  MutateAfterTheProbe mutate;
  observers_->Add(&mutate);
  CountBackingCalls asked("ProbeChild");
  observers_->Add(&asked);
  EXPECT_EQ(ErrnoOf(List(d_, false).status()), EAGAIN);
  observers_->Remove(&asked);
  observers_->Remove(&mutate);
  EXPECT_EQ(asked.count, 1);
  EXPECT_THAT(List(d_, false), IsOkAndHolds(ElementsAreArray(whole_)));
}

// So are those before one that cannot be recorded: each may be the old one.
TEST_F(ListingPartsTest, AChangeCountsForTheNamesBeforeABadOne) {
  Build();
  ASSERT_OK_AND_ASSIGN(LookupResult bad, CachedLookup(ctx_, d_, Name(1)));
  Lose({Name(0), Name(1)});
  ASSERT_THAT(db_.Exec(absl::StrCat(
                  "CREATE TEMP TRIGGER damaged BEFORE UPDATE ON inodes WHEN "
                  "NEW.id = ",
                  bad.id, " BEGIN SELECT RAISE(FAIL, 'damaged'); END")),
              IsOk());
  MutateAfterTheProbe mutate;
  observers_->Add(&mutate);
  EXPECT_EQ(ErrnoOf(ListPart(d_, false, kDots).status()), EAGAIN);
  observers_->Remove(&mutate);
}

// A lookup in a directory that is not listed is answered though it is
// interrupted from its arrival, with one probe: the other names stay unknown.
TEST_F(DirCacheFSTest, AnInterruptedLookupIsAnswered) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/f"));
  WriteFile(Path("d/g"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  FakeInterrupts interrupts;
  ctx_.interrupts = &interrupts;
  StartTrace();
  interrupts.at = 1;
  std::shared_ptr<int> probes = CountProbes();
  EXPECT_EQ(Lookup(d, "f").first.error, 0);
  EXPECT_EQ(*probes, 1);
  EXPECT_EQ(Cached(d, "g").first, LookupResult::Kind::kUnknown);
  EXPECT_THAT(ChildrenComplete(ctx_, d), IsOkAndHolds(false));
  EXPECT_FALSE(ctx_.db.InTransaction());
  EXPECT_EQ(Lookup(d, "none").second.nodeid, 0U);
  ctx_.interrupts = &NoInterrupts();
}

// A directory of more names than two batches of probes, whose population is
// interrupted.
class InterruptedPopulationTest : public DirCacheFSTest {
 protected:
  static constexpr size_t kNames = 40;
  // Of its interruption points: one after its first getdents64, one before each
  // batch.
  static constexpr int kBeforeSecondBatch = 3;

  void Build() {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
    for (size_t i = 0; i < kNames; ++i) {
      WriteFile(Path(absl::StrCat("d/f", i)));
    }
    Start();
    ASSERT_OK_AND_ASSIGN(d_, Id("d"));
    ctx_.interrupts = &interrupts_;
    observers_->Add(&probes_);
  }
  void TearDown() override {
    observers_->Remove(&probes_);
    ctx_.interrupts = &NoInterrupts();
    DirCacheFSTest::TearDown();
  }

  // Lists d with an interrupt that the population sees before its second batch.
  void ListInterrupted() {
    interrupts_.checkpoints = 0;
    interrupts_.at = kBeforeSecondBatch;
    EXPECT_THAT(List(d_, false), IsOkAndHolds(Not(IsEmpty())));
    interrupts_.at = 0;
    EXPECT_TRUE(ctx_.fills.inflight.empty());
    EXPECT_FALSE(ctx_.db.InTransaction());
  }
  absl::StatusOr<std::vector<std::string>> Unknown() {
    ASSIGN_OR_RETURN(std::vector<UnknownRow> rows,
                     ListUnknownRows(ctx_, d_, 0, kNames));
    std::vector<std::string> names;
    names.reserve(rows.size());
    for (UnknownRow &row : rows) names.push_back(std::move(row.name));
    return names;
  }

  InodeId d_ = 0;
  CountBackingCalls probes_ = CountBackingCalls("ProbeChild");
  FakeInterrupts interrupts_;
};

// A population interrupted between its probe batches keeps what it probed: the
// names are all known to be there, those not probed unknown, in the order of
// their inode numbers, and nothing is read or probed twice.
TEST_F(InterruptedPopulationTest, KeepsWhatItProbed) {
  Build();
  ListInterrupted();
  // The interruption point of the second batch is seen after the first
  // batch's probes, which are kProbesPerInterruptionPoint (not the one
  // before it, nor a probe later).
  EXPECT_EQ(probes_.count, static_cast<int>(kProbesPerInterruptionPoint));
  EXPECT_THAT(ChildrenComplete(ctx_, d_), IsOkAndHolds(true));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> unknown, Unknown());
  EXPECT_THAT(unknown, SizeIs(kNames - kProbesPerInterruptionPoint));
  std::vector<uint64_t> numbers;
  numbers.reserve(unknown.size());
  for (const std::string &name : unknown) {
    numbers.push_back(InoOf(Path(absl::StrCat("d/", name))));
  }
  EXPECT_TRUE(absl::c_is_sorted(numbers));
  // No name is absent for not being probed, and one that is not there costs no
  // read.
  EXPECT_EQ(Cached(d_, unknown.front()).first, LookupResult::Kind::kUnknown);
  EXPECT_EQ(Lookup(d_, unknown.front()).first.error, 0);
  EXPECT_EQ(probes_.count, static_cast<int>(kProbesPerInterruptionPoint) + 1);
  EXPECT_EQ(Cached(d_, "none").first, LookupResult::Kind::kNegative);

  CountBackingCalls reads("getdents64");
  observers_->Add(&reads);
  EXPECT_THAT(List(d_, false), IsOkAndHolds(SizeIs(kNames + 2)));
  observers_->Remove(&reads);
  EXPECT_EQ(reads.count, 0);
  EXPECT_EQ(probes_.count, static_cast<int>(kNames));
}

// A name that the cache knows already stays known, probed or not.
TEST_F(InterruptedPopulationTest, KeepsWhatWasKnown) {
  Build();
  ASSERT_THAT(List(d_, false), IsOkAndHolds(SizeIs(kNames + 2)));
  ASSERT_THAT(MarkDirComplete(ctx_, d_, false), IsOk());
  ListInterrupted();
  EXPECT_THAT(IsDirComplete(ctx_, d_), IsOkAndHolds(true));
}

// One that a change of the directory overlapped records nothing of it, as one
// that comes to its end: its names may be the old ones.
TEST_F(InterruptedPopulationTest, IsDroppedIfTheDirectoryChanged) {
  Build();
  NameToHandleHook() = [&] {
    ASSERT_THAT(MarkDirComplete(ctx_, d_, false), IsOk());
  };
  interrupts_.at = kBeforeSecondBatch;
  EXPECT_EQ(ErrnoOf(List(d_, false).status()), EAGAIN);
  interrupts_.at = 0;
  EXPECT_THAT(ChildrenComplete(ctx_, d_), IsOkAndHolds(false));
  EXPECT_THAT(Unknown(), IsOkAndHolds(IsEmpty()));
  EXPECT_EQ(Cached(d_, "f0").first, LookupResult::Kind::kUnknown);
}

// One interrupted before its first probe, traced (three names, less than a
// batch): each name is unknown, and the listing after it resolves them.
TEST_F(DirCacheFSTest, InterruptedPopulationIsTraced) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  for (const char *name : {"a", "b", "c"}) {
    WriteFile(Path(absl::StrCat("d/", name)));
  }
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  FakeInterrupts interrupts;
  ctx_.interrupts = &interrupts;
  StartTrace();
  // After the one between its two getdents64 calls.
  constexpr int kBeforeFirstBatch = 2;
  interrupts.at = kBeforeFirstBatch;
  EXPECT_THAT(List(d, false), IsOkAndHolds(Not(IsEmpty())));
  EXPECT_THAT(ChildrenComplete(ctx_, d), IsOkAndHolds(true));
  EXPECT_THAT(IsDirComplete(ctx_, d), IsOkAndHolds(false));
  interrupts.at = 0;
  EXPECT_THAT(List(d, false), IsOkAndHolds(::testing::SizeIs(5)));
  ctx_.interrupts = &NoInterrupts();
}

// One interrupted amid the reading of its names records those, and the next
// goes on with it though names changed, traced.
TEST_F(DirCacheFSTest, APopulationInterruptedAmidTheNamesIsTraced) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/a"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  FakeInterrupts interrupts;
  ctx_.interrupts = &interrupts;
  StartTrace();
  interrupts.at = 1;  // before the second read
  EXPECT_THAT(List(d, false), IsOkAndHolds(Not(IsEmpty())));
  EXPECT_THAT(ChildrenComplete(ctx_, d), IsOkAndHolds(false));
  interrupts.at = 0;
  EXPECT_EQ(Mkdir(d, "b").first.error, 0);
  EXPECT_EQ(Unlink(d, "a").error, 0);
  EXPECT_THAT(List(d, false), IsOkAndHolds(ElementsAre(".", "..", "b")));
  ctx_.interrupts = &NoInterrupts();
}

// A name long enough (about 45 bytes) that 1,200 of them take more than
// one getdents64 buffer of 64 KiB.
std::string LongName(int i) { return absl::StrCat(std::string(40, 'n'), i); }

// A SETATTR of a removed object reads the object's ids from its kept
// descriptor first (for the caller's namespaced CAP_FSETID): StatFd, before
// SetAttrFd, which has its own read. The one failed read is the SETATTR's
// error, and nothing is changed.
TEST_F(DirCacheFSTest,
       SetattrOfARemovedFileFailsWhenItsDescriptorCannotBeRead) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_OK_AND_ASSIGN(FileDescriptor held_fd,
                       BackingOpenat(DirFd::Cwd(), Path("f"), O_PATH));
  ASSERT_EQ(Unlink(kRootInode, "f").error, 0);
  ASSERT_OK_AND_ASSIGN(struct stat before, BackingFstat(held_fd));

  CountBackingCalls stat_fd("StatFd");
  CountBackingCalls set_attr_fd("SetAttrFd");
  observers_->Add(&stat_fd);
  observers_->Add(&set_attr_fd);
  StatxFailure() = EIO;
  EXPECT_EQ(Chmod(f, S_IFREG | 0600).error, -EIO);
  observers_->Remove(&set_attr_fd);
  observers_->Remove(&stat_fd);
  EXPECT_EQ(stat_fd.count, 1);
  EXPECT_EQ(set_attr_fd.count, 0) << "the failure came before SetAttrFd";
  ASSERT_OK_AND_ASSIGN(struct stat after, BackingFstat(held_fd));
  EXPECT_EQ(after.st_mode, before.st_mode);
}

// Interrupted from its arrival, a readdir of an uncached empty directory gives
// what a whole one does: its reading has no second part to leave out.
TEST_F(DirCacheFSTest, AnInterruptedReaddirOfAnEmptyDirectoryIsWhole) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  FakeInterrupts interrupts;
  ctx_.interrupts = &interrupts;
  StartTrace();
  interrupts.at = 1;
  EXPECT_THAT(List(d, false), IsOkAndHolds(ElementsAre(".", "..")));
  EXPECT_THAT(List(d, false, /*offset=*/2), IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(IsDirComplete(ctx_, d), IsOkAndHolds(true));
  ctx_.interrupts = &NoInterrupts();
}

// The request is interrupted once `at` of `calls` are made (0: never).
class InterruptedAtCall final : public Interrupts {
 public:
  explicit InterruptedAtCall(const CountBackingCalls &calls) : calls_(calls) {}
  bool Interrupted() override { return at != 0 && calls_.count >= at; }
  int at = 0;

 private:
  const CountBackingCalls &calls_;
};

// A directory of more names than two getdents64 buffers, whose reading is
// interrupted at each request (row F3120; formal/listing.tla, rule 4).
// Counts how often a name is given an unknown row, or found to have a row.
class CountRowsAskedFor {
 public:
  explicit CountRowsAskedFor(sqlite3::Connection &db) : db_(db) {
    EXPECT_EQ(
        sqlite3_trace_v2(
            db_.Get(), SQLITE_TRACE_STMT,
            [](unsigned /*event*/, void *absl_nonnull self,
               void *absl_nullable /*statement*/, void *absl_nullable sql) {
              if (static_cast<const char *>(sql) == kSqlEnsureDentry) {
                ++static_cast<CountRowsAskedFor *>(self)->count_;
              }
              return 0;
            },
            this),
        SQLITE_OK);
  }
  CountRowsAskedFor(const CountRowsAskedFor &) = delete;
  CountRowsAskedFor(CountRowsAskedFor &&) = delete;
  CountRowsAskedFor &operator=(const CountRowsAskedFor &) = delete;
  CountRowsAskedFor &operator=(CountRowsAskedFor &&) = delete;
  ~CountRowsAskedFor() {
    EXPECT_EQ(sqlite3_trace_v2(db_.Get(), 0, nullptr, nullptr), SQLITE_OK);
  }
  int64_t count() const { return count_; }

 private:
  sqlite3::Connection &db_;
  int64_t count_ = 0;
};

class InterruptedReadingTest : public DirCacheFSTest {
 protected:
  static constexpr int kNames = 2900;
  // The getdents64 calls of a whole reading: three with names, and the end.
  static constexpr int kReads = 4;

  void Build() {
    MakeLargeDirectory("d");
    StartCounting();
  }
  void StartCounting() {
    Start();
    ASSERT_OK_AND_ASSIGN(d_, Id("d"));
    observers_->Add(&reads_);
    observers_->Add(&probes_);
    ctx_.interrupts = &interrupts_;
  }
  void MakeLargeDirectory(std::string_view dir) {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path(dir), 0755), IsOk());
    for (int i = 0; i < kNames; ++i) {
      WriteFile(Path(absl::StrCat(dir, "/", LongName(i))));
    }
  }
  void TearDown() override {
    observers_->Remove(&probes_);
    observers_->Remove(&reads_);
    ctx_.interrupts = &NoInterrupts();
    DirCacheFSTest::TearDown();
  }

  // One request that lists `dir`, interrupted amid the names.
  void Interrupt(InodeId dir) {
    interrupts_.at = reads_.count + 1;
    EXPECT_THAT(List(dir, false), IsOkAndHolds(Not(IsEmpty())));
    EXPECT_THAT(ChildrenComplete(ctx_, dir), IsOkAndHolds(false));
    interrupts_.at = 0;
  }
  // One that lists d while d changes, so that nothing read is recorded.
  absl::StatusOr<std::vector<std::string>> ListAmidAChange() {
    AtBackingCall change("getdents64", [&](int /*read*/) {
      ASSERT_OK_AND_ASSIGN(Mutation mutation, BeginAttrChange(ctx_, d_, {}));
      mutation.End();
    });
    observers_->Add(&change);
    absl::StatusOr<std::vector<std::string>> listed = List(d_, false);
    observers_->Remove(&change);
    return listed;
  }
  void InterruptAmidAChange() {
    interrupts_.at = reads_.count + 1;
    EXPECT_EQ(ErrnoOf(ListAmidAChange().status()), EAGAIN);
    EXPECT_TRUE(ctx_.interrupted_readings.Holds(d_));
    interrupts_.at = 0;
  }
  // Lists d from its start to its end, with no more interrupts.
  absl::StatusOr<std::vector<std::string>> ListWhole() {
    std::vector<std::string> names;
    ListingPart part;
    do {
      ASSIGN_OR_RETURN(part, ListPart(d_, false, part.next));
      absl::c_copy(part.names, std::back_inserter(names));
    } while (!part.names.empty());
    return names;
  }
  // What d holds on the backing filesystem, as ListWhole gives it.
  std::vector<std::string> Held() {
    std::vector<std::string> names = {".", ".."};
    absl::StatusOr<FileDescriptor> fd =
        BackingOpenat(DirFd::Cwd(), Path("d"), O_RDONLY | O_DIRECTORY);
    EXPECT_THAT(fd, IsOk());
    std::vector<char> buf(kRoomyListingBuffer);
    while (fd.ok()) {
      absl::StatusOr<ssize_t> got =
          BackingGetdents64(*fd, buf.data(), buf.size());
      EXPECT_THAT(got, IsOk());
      if (!got.ok() || *got == 0) break;
      EXPECT_THAT(ForEachDirentName(
                      std::span(buf).first(static_cast<size_t>(*got)),
                      [&](std::string_view name) { names.emplace_back(name); }),
                  IsOk());
    }
    return names;
  }

  // As a lookup of `name` alone, before, left it.
  void KnowAbsent(std::string_view name) {
    ASSERT_THAT(SetNegative(ctx_, d_, name), IsOk());
  }

  InodeId d_ = 0;
  CountBackingCalls reads_ = CountBackingCalls("getdents64");
  CountBackingCalls probes_ = CountBackingCalls("ProbeChild");
  InterruptedAtCall interrupts_ = InterruptedAtCall(reads_);
};

// A reading that takes two requests shows as well as one that the NFS client
// has no name of its own there.
TEST_F(InterruptedReadingTest, AReadingOfTwoRequestsEndsTheSuspicion) {
  ASSERT_NO_FATAL_FAILURE(Build());
  HideRemovedFiles();
  hidden_->Suspect(d_, {});
  Interrupt(d_);
  EXPECT_THAT(PopulateDirectory(ctx_, d_), IsOk());
  EXPECT_THAT(ChildrenComplete(ctx_, d_), IsOkAndHolds(true));
  EXPECT_EQ(reads_.count, kReads);
  EXPECT_FALSE(hidden_->IsSuspect(d_));
}

// Each request reads on from where the last was interrupted, so the directory
// is read once. And a request gives rows to the names that it read, not to
// those of every part before: with a signal amid each request, a listing would
// take time that grows with the square of the directory's size.
TEST_F(InterruptedReadingTest, EachRequestGoesOnWithIt) {
  Build();
  CountRowsAskedFor rows(db_);
  for (int read = 1; read < kReads; ++read) {
    Interrupt(d_);
    EXPECT_EQ(reads_.count, read);
  }
  EXPECT_EQ(rows.count(), kNames);
  EXPECT_THAT(ListWhole(),
              IsOkAndHolds(::testing::UnorderedElementsAreArray(Held())));
  EXPECT_EQ(reads_.count, kReads);
  EXPECT_EQ(probes_.count, kNames);
}

// A lookup leaves it as it is, and answers for its own name, there or not. The
// next listing goes on with it, and has each name once.
TEST_F(InterruptedReadingTest, ALookupLeavesIt) {
  Build();
  Interrupt(d_);
  ASSERT_EQ(reads_.count, 1);
  auto [none, no_entry] = Lookup(d_, "none");
  EXPECT_EQ(none.error, 0);
  EXPECT_EQ(no_entry.nodeid, 0U);
  std::vector<std::string> held = Held();
  auto [last, entry] = Lookup(d_, held.back());
  EXPECT_EQ(last.error, 0);
  EXPECT_NE(entry.nodeid, 0U);
  EXPECT_EQ(reads_.count, 1);
  EXPECT_THAT(ChildrenComplete(ctx_, d_), IsOkAndHolds(false));
  EXPECT_THAT(ListWhole(),
              IsOkAndHolds(::testing::UnorderedElementsAreArray(held)));
  EXPECT_EQ(reads_.count, kReads);
}

// So a program that has a signal pending at each of its requests comes to the
// end of the listing, with each name once, as on a local disk: a request gives
// a name or more, and reads one part to do so.
TEST_F(InterruptedReadingTest, AListingInterruptedAtEachRequestComesToItsEnd) {
  // Longer names than Build's, so that as many parts take fewer requests.
  constexpr int kLongNames = 600;
  constexpr size_t kLength = 240;  // of each, before its number
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  for (int i = 0; i < kLongNames; ++i) {
    WriteFile(Path(absl::StrCat("d/", std::string(kLength, 'n'), i)));
  }
  StartCounting();
  FakeInterrupts interrupts;
  interrupts.at = 1;
  ctx_.interrupts = &interrupts;
  std::vector<std::string> names;
  ListingPart part;
  do {
    int before = reads_.count;
    ASSERT_OK_AND_ASSIGN(part, ListPart(d_, false, part.next));
    EXPECT_LE(reads_.count, before + 1);
    absl::c_copy(part.names, std::back_inserter(names));
  } while (!part.names.empty());
  EXPECT_THAT(names, ::testing::UnorderedElementsAreArray(Held()));
  EXPECT_EQ(reads_.count, kReads);
  EXPECT_EQ(probes_.count, kLongNames);
}

// Where every name that was read is gone by the time it is looked at, an empty
// reply would be the end: the request reads the next part for a name.
TEST_F(InterruptedReadingTest, APartWhoseNamesAreGoneIsNotTheEnd) {
  Build();
  Interrupt(d_);
  ASSERT_OK_AND_ASSIGN(std::vector<UnknownRow> rows,
                       ListUnknownRows(ctx_, d_, 0, kNames));
  std::vector<std::string> gone;
  gone.reserve(kNames);
  for (const UnknownRow &row : rows) gone.push_back(row.name);
  for (int i = 0; i < kNames; ++i) {
    if (Cached(d_, LongName(i)).first == LookupResult::Kind::kFound) {
      gone.push_back(LongName(i));
    }
  }
  ASSERT_LT(gone.size(), static_cast<size_t>(kNames));
  for (const std::string &name : gone) {
    EXPECT_EQ(Unlink(d_, name).error, 0);
  }
  FakeInterrupts interrupts;
  interrupts.at = 1;
  ctx_.interrupts = &interrupts;
  EXPECT_THAT(List(d_, false, /*offset=*/2), IsOkAndHolds(Not(IsEmpty())));
  ctx_.interrupts = &interrupts_;
  EXPECT_THAT(ListWhole(),
              IsOkAndHolds(::testing::UnorderedElementsAreArray(Held())));
}

// Interrupts every request, and calls `at_first` at the first look for one.
class InterruptedAsNamesGo final : public Interrupts {
 public:
  explicit InterruptedAsNamesGo(absl::AnyInvocable<void()> at_first)
      : at_first_(std::move(at_first)) {}
  bool Interrupted() override {
    if (absl::AnyInvocable<void()> go = std::exchange(at_first_, nullptr)) go();
    return true;
  }

 private:
  absl::AnyInvocable<void()> at_first_;
};

// Nor where they go behind dcfs's back, between the read and the look.
TEST_F(InterruptedReadingTest, APartWhoseNamesGoOutOfBandIsNotTheEnd) {
  Build();
  std::vector<std::string> names = Held();
  std::string last = names.back();
  names.pop_back();
  InterruptedAsNamesGo interrupts([&] {
    EXPECT_EQ(reads_.count, 1);
    for (const std::string &name : names) {
      if (name == "." || name == "..") continue;
      EXPECT_THAT(
          BackingUnlinkat(DirFd::Cwd(), Path(absl::StrCat("d/", name)), 0),
          IsOk());
    }
  });
  ctx_.interrupts = &interrupts;
  EXPECT_THAT(List(d_, false, /*offset=*/2), IsOkAndHolds(ElementsAre(last)));
}

// Nor where each name that was read came before in the listing: the request
// reads on, here to the one that is new.
TEST_F(InterruptedReadingTest, APartOfNamesGivenBeforeIsNotTheEnd) {
  Build();
  std::string last = Held().back();
  std::string path = Path(absl::StrCat("d/", last));
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), path, 0), IsOk());
  ListingPart part;
  off_t end = 0;
  do {
    end = part.next;
    ASSERT_OK_AND_ASSIGN(part, ListPart(d_, false, part.next));
  } while (!part.names.empty());
  WriteFile(path);
  ASSERT_EQ(Held().back(), last);
  ASSERT_THAT(MarkDirComplete(ctx_, d_, false), IsOk());
  FakeInterrupts interrupts;
  interrupts.at = 1;
  ctx_.interrupts = &interrupts;
  EXPECT_THAT(List(d_, false, end), IsOkAndHolds(ElementsAre(last)));
}

// A reply with no room for its first name is empty, as after a whole reading:
// it reads no further for one than any request does.
TEST_F(InterruptedReadingTest, ATinyBufferReadsNoFurther) {
  Build();
  Interrupt(d_);
  FakeInterrupts interrupts;
  interrupts.at = 1;
  ctx_.interrupts = &interrupts;
  constexpr uint32_t kTiny = 16;
  ASSERT_OK_AND_ASSIGN(ListingPart part,
                       ListPart(d_, false, /*offset=*/2, kTiny));
  EXPECT_THAT(part.names, IsEmpty());
  EXPECT_EQ(reads_.count, 2);
}

// Another request's change in flight keeps what was read from being recorded;
// a lookup is answered all the same.
TEST_F(InterruptedReadingTest, ALookupThatCannotRecordItIsAnswered) {
  Build();
  std::string name = LongName(0);
  ASSERT_OK_AND_ASSIGN(Mutation other, BeginCreate(ctx_, d_, "other"));
  interrupts_.at = 1;
  auto [reply, entry] = Lookup(d_, name);
  EXPECT_EQ(reply.error, 0);
  EXPECT_NE(entry.nodeid, 0U);
  other.End();
}

// The cache's disk may be full when the names read so far are recorded: the
// error is told, and the listing whole once there is room.
TEST_F(InterruptedReadingTest, AFullCacheDiskIsTold) {
  Build();
  ASSERT_THAT(db_.Exec("CREATE TABLE filler (b BLOB)"), IsOk());
  ASSERT_THAT(db_.Exec("PRAGMA max_page_count = 1"), IsOk());
  absl::Status filled = absl::OkStatus();
  while (filled.ok()) {
    filled = db_.Exec("INSERT INTO filler VALUES (zeroblob(3000))");
  }
  ASSERT_EQ(StatusToErrno(filled), ENOSPC) << filled;
  interrupts_.at = 1;
  EXPECT_EQ(ErrnoOf(List(d_, false).status()), ENOSPC);
  interrupts_.at = 0;
  ASSERT_THAT(db_.Exec("PRAGMA max_page_count = 100000"), IsOk());
  EXPECT_THAT(ListWhole(),
              IsOkAndHolds(::testing::UnorderedElementsAreArray(Held())));
}

// Only a directory that is not whole is read.
TEST_F(InterruptedReadingTest, AWholeListingIsNotReadAgain) {
  Build();
  EXPECT_THAT(ListUntilComplete(ctx_, d_), IsOkAndHolds(true));
  EXPECT_EQ(reads_.count, kReads);
  EXPECT_THAT(ListUntilComplete(ctx_, d_), IsOkAndHolds(true));
  EXPECT_EQ(reads_.count, kReads);
}

// What the observers (the trace's recorder) are told that a request has read is
// every name that the reading has come to.
TEST_F(InterruptedReadingTest, EachReadTellsOfTheNamesBeforeToo) {
  class NamesTold final : public ProtocolEvents {
   public:
    void PopulateRead(Context & /*ctx*/, Ino /*dir*/,
                      ListingFn listing) override {
      names.clear();
      listing([&](std::string_view name, const NameProbe & /*probe*/) {
        names.insert(std::string(name));
      });
    }
    absl::btree_set<std::string> names;
  };
  Build();
  NamesTold told;
  observers_->Add(&told);
  absl::btree_set<std::string> before;
  for (int read = 1; read < kReads; ++read) {
    Interrupt(d_);
    EXPECT_GT(told.names.size(), before.size());
    EXPECT_TRUE(absl::c_includes(told.names, before));
    before = told.names;
  }
  EXPECT_THAT(told.names, ::testing::SizeIs(kNames));
  observers_->Remove(&told);
}

// A part that could not be recorded (a change of the directory overlapped it)
// has its rows with the next one that is.
TEST_F(InterruptedReadingTest, APartNotRecordedIsRecordedLater) {
  Build();
  CountRowsAskedFor rows(db_);
  InterruptAmidAChange();
  EXPECT_EQ(rows.count(), 0);
  Interrupt(d_);
  EXPECT_EQ(reads_.count, 2);
  int64_t of_two_parts = rows.count();
  Interrupt(d_);
  EXPECT_LT(of_two_parts, kNames);
  EXPECT_EQ(rows.count(), kNames);
  EXPECT_THAT(ListWhole(),
              IsOkAndHolds(::testing::UnorderedElementsAreArray(Held())));
  EXPECT_EQ(reads_.count, kReads);
}

// Names made, removed and renamed through dcfs between its requests leave it
// where it is, and the listing gives what is there then.
TEST_F(InterruptedReadingTest, AChangeOfNamesLeavesIt) {
  Build();
  // The names are known, or the lookup before a change would end the reading.
  ASSERT_THAT(ListWhole(), IsOk());
  ASSERT_THAT(MarkDirComplete(ctx_, d_, false), IsOk());
  for (int read = 1; read < kReads; ++read) {
    KnowAbsent(absl::StrCat("made", read));
    KnowAbsent(absl::StrCat("renamed", read));
  }
  KnowAbsent("brief");
  reads_.count = 0;
  for (int read = 1; read < kReads; ++read) {
    Interrupt(d_);
    EXPECT_EQ(reads_.count, read);
    EXPECT_EQ(Mkdir(d_, absl::StrCat("made", read)).first.error, 0);
    EXPECT_EQ(Unlink(d_, LongName(read)).error, 0);
    EXPECT_EQ(
        Rename(d_, LongName(kNames - read), d_, absl::StrCat("renamed", read))
            .error,
        0);
    // Made and removed again, and removed and made again.
    EXPECT_EQ(Mkdir(d_, "brief").first.error, 0);
    EXPECT_EQ(Rmdir(d_, "brief").error, 0);
    EXPECT_EQ(Unlink(d_, LongName(kNames / 2)).error, 0);
    EXPECT_EQ(Mkdir(d_, LongName(kNames / 2)).first.error, 0);
    EXPECT_EQ(Rmdir(d_, LongName(kNames / 2)).error, 0);
    EXPECT_EQ(
        Create(d_, LongName(kNames / 2), O_RDWR | O_CREAT | O_EXCL).reply.error,
        0);
  }
  EXPECT_THAT(ListWhole(),
              IsOkAndHolds(::testing::UnorderedElementsAreArray(Held())));
  EXPECT_EQ(reads_.count, kReads);
  EXPECT_EQ(Cached(d_, "brief").first, LookupResult::Kind::kNegative);
  EXPECT_EQ(Cached(d_, LongName(1)).first, LookupResult::Kind::kNegative);
}

// One changed behind dcfs is read again from its start.
TEST_F(InterruptedReadingTest, AChangeBehindDcfsEndsIt) {
  Build();
  Interrupt(d_);
  Interrupt(d_);
  WriteFile(Path("d/new"));
  ASSERT_THAT(
      BackingUnlinkat(DirFd::Cwd(), Path(absl::StrCat("d/", LongName(0))), 0),
      IsOk());
  reads_.count = 0;
  EXPECT_THAT(ListWhole(),
              IsOkAndHolds(::testing::UnorderedElementsAreArray(Held())));
  EXPECT_EQ(reads_.count, kReads);
}

// It goes with the directory's last close, with the kernel's last lookup, and
// with the directory.
TEST_F(InterruptedReadingTest, EndsWithItsDirectory) {
  Build();
  uint64_t first = OpenDirectoryOf(d_);
  uint64_t last = OpenDirectoryOf(d_);
  Interrupt(d_);
  EXPECT_EQ(Releasedir(d_, first).error, 0);
  EXPECT_FALSE(ctx_.interrupted_readings.empty());
  EXPECT_EQ(Releasedir(d_, last).error, 0);
  EXPECT_TRUE(ctx_.interrupted_readings.empty());

  ASSERT_EQ(Lookup(kRootInode, "d").first.error, 0);
  Interrupt(d_);
  EXPECT_FALSE(ctx_.interrupted_readings.empty());
  Forget(d_, 1);
  EXPECT_TRUE(ctx_.interrupted_readings.empty());

  auto [made, small] = Mkdir(kRootInode, "small");
  ASSERT_EQ(made.error, 0);
  EXPECT_EQ(Mkdir(small, "below").first.error, 0);
  ASSERT_THAT(MarkDirComplete(ctx_, small, false), IsOk());
  Interrupt(small);
  EXPECT_FALSE(ctx_.interrupted_readings.empty());
  EXPECT_EQ(Rmdir(small, "below").error, 0);
  EXPECT_EQ(Rmdir(kRootInode, "small").error, 0);
  EXPECT_TRUE(ctx_.interrupted_readings.empty());
}

// The same where the attributes come with the names: each part is probed in its
// turn, by a request that is interrupted amid that.
class InterruptedInTurnTest : public InterruptedReadingTest {
 protected:
  static constexpr int kProbes = 512;  // less than a part has names

  void BuildInTurn() {
    InterruptedReadingTest::Build();
    ctx_.filesystem.attributes_come_with_names = true;
    ctx_.interrupts = &at_probe_;
  }
  void InterruptAtProbe(int probe) {
    at_probe_.at = probe;
    Interrupt(d_);
    EXPECT_EQ(probes_.count, probe);
  }
  // Lists d with no more interrupts.
  absl::StatusOr<std::vector<std::string>> ListTheRest() {
    ctx_.interrupts = &NoInterrupts();
    return InterruptedReadingTest::ListWhole();
  }
  // The names of d that the cache knows to be there.
  std::vector<std::string> Known() {
    std::vector<std::string> known;
    for (int i = 0; i < kNames; ++i) {
      if (Cached(d_, LongName(i)).first == LookupResult::Kind::kFound) {
        known.push_back(LongName(i));
      }
    }
    return known;
  }

  InterruptedAtCall at_probe_ = InterruptedAtCall(probes_);
};

// What was probed is recorded as each request leaves, so nothing is probed
// twice; but no name is absent before the last part is read.
TEST_F(InterruptedInTurnTest, EachRequestRecordsWhatItProbed) {
  BuildInTurn();
  for (int read = 1; read < kReads; ++read) {
    InterruptAtProbe(read * kProbes);
    EXPECT_EQ(reads_.count, read);
    EXPECT_THAT(Known(), ::testing::SizeIs(read * kProbes));
    EXPECT_EQ(Cached(d_, "none").first, LookupResult::Kind::kUnknown);
  }
  EXPECT_THAT(ListTheRest(),
              IsOkAndHolds(::testing::UnorderedElementsAreArray(Held())));
  EXPECT_EQ(reads_.count, kReads);
  EXPECT_EQ(probes_.count, kNames);
  EXPECT_EQ(Cached(d_, "none").first, LookupResult::Kind::kNegative);
}

// Nor is an unknown row asked for twice.
TEST_F(InterruptedInTurnTest, ARequestDoesNoWorkForTheNamesBefore) {
  BuildInTurn();
  CountRowsAskedFor rows(db_);
  for (int read = 1; read < kReads; ++read) InterruptAtProbe(read * kProbes);
  EXPECT_EQ(rows.count(), kNames - ((kReads - 1) * kProbes));
}

// A part that could not be recorded has its rows with the next one that is,
// though what was probed of it is let go of.
TEST_F(InterruptedInTurnTest, APartNotRecordedIsRecordedLater) {
  BuildInTurn();
  CountRowsAskedFor rows(db_);
  at_probe_.at = kProbes;
  InterruptAmidAChange();
  EXPECT_EQ(rows.count(), 0);
  EXPECT_THAT(Known(), IsEmpty());
  InterruptAtProbe(2 * kProbes);
  EXPECT_EQ(reads_.count, 2);
  EXPECT_THAT(Known(), ::testing::SizeIs(kProbes));
  EXPECT_GT(rows.count(), kProbes);
  EXPECT_THAT(ListTheRest(),
              IsOkAndHolds(::testing::UnorderedElementsAreArray(Held())));
  EXPECT_EQ(reads_.count, kReads);
}

// So too where one request reads all the parts, none of which it may record.
TEST_F(InterruptedInTurnTest, AWholeReadingNotRecordedIsReadAgain) {
  BuildInTurn();
  ctx_.interrupts = &NoInterrupts();
  EXPECT_EQ(ErrnoOf(ListAmidAChange().status()), EAGAIN);
  EXPECT_EQ(reads_.count, kReads);
  EXPECT_THAT(Known(), IsEmpty());
  EXPECT_THAT(ListTheRest(),
              IsOkAndHolds(::testing::UnorderedElementsAreArray(Held())));
}

// A name of an early part that cannot be probed does not end the reading.
TEST_F(InterruptedInTurnTest, AFailedProbeLeavesTheRestRead) {
  BuildInTurn();
  ctx_.interrupts = &NoInterrupts();
  NameToHandleFailure() = EIO;
  EXPECT_THAT(List(d_, false), IsOk());
  EXPECT_EQ(NameToHandleFailure(), 0);
  EXPECT_THAT(ListTheRest(),
              IsOkAndHolds(::testing::UnorderedElementsAreArray(Held())));
}

// A name that was recorded with an early part and is removed or renamed through
// dcfs before the end does not come back with it.
TEST_F(InterruptedInTurnTest, ARecordedNameThatGoesStaysGone) {
  BuildInTurn();
  InterruptAtProbe(kProbes);
  std::vector<std::string> known = Known();
  ASSERT_THAT(known, ::testing::SizeIs(kProbes));
  ctx_.interrupts = &NoInterrupts();
  KnowAbsent("renamed");
  EXPECT_EQ(Unlink(d_, known[0]).error, 0);
  EXPECT_EQ(Rename(d_, known[1], d_, "renamed").error, 0);
  EXPECT_EQ(reads_.count, 1);
  EXPECT_THAT(ListTheRest(),
              IsOkAndHolds(::testing::UnorderedElementsAreArray(Held())));
  EXPECT_EQ(reads_.count, kReads);
  EXPECT_EQ(Cached(d_, known[0]).first, LookupResult::Kind::kNegative);
  EXPECT_EQ(Cached(d_, known[1]).first, LookupResult::Kind::kNegative);
}

// A removal for which the NFS client keeps the file by a name of its own ends
// the reading, as that name may be where it has been: the next request reads
// from the start and finds it.
TEST_F(InterruptedInTurnTest, ARemovalThatLeavesTheClientsNameEndsIt) {
  BuildInTurn();
  ASSERT_NO_FATAL_FAILURE(HideRemovedFiles());
  InterruptAtProbe(kProbes);
  std::vector<std::string> known = Known();
  ASSERT_THAT(known, ::testing::SizeIs(kProbes));
  ctx_.interrupts = &NoInterrupts();
  // As the client's rename and its removal of the file.
  ASSERT_THAT(BackingLinkat(DirFd::Cwd(), Path(absl::StrCat("d/", known[0])),
                            DirFd::Cwd(), Path("d/.nfs01"), 0),
              IsOk());
  ClientMade(1);
  ASSERT_EQ(Unlink(d_, known[0]).error, 0);
  EXPECT_TRUE(ctx_.interrupted_readings.empty());
  ASSERT_OK_AND_ASSIGN(Populated read, PopulateDirectory(ctx_, d_));
  EXPECT_EQ(reads_.count, 1 + kReads);
  EXPECT_TRUE(read.entries.contains(".nfs01"));
  EXPECT_TRUE(hidden_->IsSuspect(d_));
}

// Nor does one that is removed behind dcfs, or whose reading was dropped: the
// directory is read again, and what that does not find is absent.
TEST_F(InterruptedInTurnTest, ARecordedNameThatGoesBehindDcfsIsFoundGone) {
  BuildInTurn();
  InterruptAtProbe(kProbes);
  std::vector<std::string> known = Known();
  ASSERT_THAT(known, ::testing::SizeIs(kProbes));
  ASSERT_THAT(
      BackingUnlinkat(DirFd::Cwd(), Path(absl::StrCat("d/", known[0])), 0),
      IsOk());
  EXPECT_THAT(ListTheRest(),
              IsOkAndHolds(::testing::UnorderedElementsAreArray(Held())));
  EXPECT_EQ(reads_.count, 1 + kReads);
  EXPECT_EQ(Cached(d_, known[0]).first, LookupResult::Kind::kNegative);
}

// A stop loses the place and keeps the rows: the listing after it is whole.
TEST_F(InterruptedInTurnTest, ALostPlaceLeavesNamesThatAreTrue) {
  BuildInTurn();
  InterruptAtProbe(kProbes);
  ctx_.interrupted_readings.Drop(d_);
  EXPECT_THAT(ListTheRest(),
              IsOkAndHolds(::testing::UnorderedElementsAreArray(Held())));
  EXPECT_EQ(reads_.count, 1 + kReads);
}

// Of a directory that is found changed amid the probes nothing is recorded.
TEST_F(InterruptedInTurnTest, APartOfAChangedDirectoryIsNotRecorded) {
  BuildInTurn();
  NameToHandleHook() = [&] {
    ASSERT_THAT(MarkDirComplete(ctx_, d_, false), IsOk());
  };
  at_probe_.at = kProbes;
  EXPECT_EQ(ErrnoOf(List(d_, false).status()), EAGAIN);
  EXPECT_THAT(Known(), IsEmpty());
  EXPECT_THAT(ListTheRest(),
              IsOkAndHolds(::testing::UnorderedElementsAreArray(Held())));
}

// A READDIR stopped by an interruption point after it built some entries
// replies those, a short listing; here ParentOf's, before it asks the backing
// filesystem for "..", after ".". (docs/style.md 1.12)
TEST_F(DirCacheFSTest, ReaddirInterruptedAtItsParentRepliesTheEntriesBefore) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_THAT(List(d, false), IsOk());
  FakeInterrupts interrupts;
  ctx_.interrupts = &interrupts;
  interrupts.at = 1;
  // d's own dentry unknown, so ParentOf must read the backing filesystem.
  ASSERT_THAT(MarkUnknown(ctx_, kRootInode, {{"d"}}), IsOk());
  StartTrace();
  EXPECT_THAT(List(d, false), IsOkAndHolds(::testing::ElementsAre(".")));
  interrupts.at = 0;
  EXPECT_THAT(List(d, false),
              IsOkAndHolds(::testing::ElementsAre(".", "..", "f")));
  ctx_.interrupts = &NoInterrupts();
}

// A READDIRPLUS refreshes its first entry whatever comes (the kernel's
// getdents checks for a signal only once it has an entry: fs/readdir.c:366,
// filldir64), and has an interruption point before each later entry's
// refresh: interrupted there, it replies the entries before, a short
// listing.
TEST_F(DirCacheFSTest, ReaddirplusRefreshesItsFirstEntryAndStopsAtALaterOne) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_THAT(List(d, false), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f", d));
  FakeInterrupts interrupts;
  ctx_.interrupts = &interrupts;
  interrupts.at = 1;
  ASSERT_THAT(MarkAttrsUnknown(ctx_, d), IsOk());
  ASSERT_THAT(MarkAttrsUnknown(ctx_, f), IsOk());
  StartTrace();
  EXPECT_THAT(List(d, true), IsOkAndHolds(::testing::ElementsAre(".", "..")));
  ASSERT_OK_AND_ASSIGN(CachedAttr d_attr, GetAttr(ctx_, d));
  EXPECT_TRUE(d_attr.valid);
  ASSERT_OK_AND_ASSIGN(CachedAttr f_attr, GetAttr(ctx_, f));
  EXPECT_FALSE(f_attr.valid);
  interrupts.at = 0;
  EXPECT_THAT(List(d, true),
              IsOkAndHolds(::testing::ElementsAre(".", "..", "f")));
  ctx_.interrupts = &NoInterrupts();
}

// A listing resumed at "..", interrupted from the start: ".." first,
// though ParentOf must ask the backing filesystem for it; then a READDIR
// has nothing more to read, and a READDIRPLUS stops before f's refresh.
TEST_F(DirCacheFSTest, ListingFromDotDotBuildsItsFirstEntry) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_THAT(List(d, false), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f", d));
  FakeInterrupts interrupts;
  ctx_.interrupts = &interrupts;
  interrupts.at = 1;
  // d's own dentry and f's attributes unknown.
  ASSERT_THAT(MarkUnknown(ctx_, kRootInode, {{"d"}}), IsOk());
  ASSERT_THAT(MarkAttrsUnknown(ctx_, f), IsOk());
  EXPECT_THAT(List(d, false, /*offset=*/1),
              IsOkAndHolds(::testing::ElementsAre("..", "f")));
  interrupts.checkpoints = 0;
  EXPECT_THAT(List(d, true, /*offset=*/1),
              IsOkAndHolds(::testing::ElementsAre("..")));
  ctx_.interrupts = &NoInterrupts();
}

// A listing's first entry whose refresh fails with EINTR of its own (a
// backing syscall's, not an interruption point's) replies the error, not
// an empty listing, which would end the directory.
TEST_F(DirCacheFSTest, ReaddirplusWhoseFirstRefreshFailsRepliesTheError) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_THAT(List(d, false), IsOk());
  ASSERT_THAT(MarkAttrsUnknown(ctx_, d), IsOk());
  OpenByHandleFailures() = {EINTR};
  EXPECT_EQ(ErrnoOf(List(d, true).status()), EINTR);
}

// A READDIRPLUS whose entries' attributes cannot be read lists them as a
// READDIR does, from their rows, with nothing for the kernel to link (nodeid
// 0): the backing's getdents64 reads no inode of what it names. "." is one of
// them. The next listing, with the backing's answers again, has them whole.
TEST_F(DirCacheFSTest, AReaddirplusListsANameWhoseAttributesCannotBeRead) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/f"));
  WriteFile(Path("d/g"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_THAT(List(d, false), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f", d));
  for (InodeId id : {d, f}) {
    ASSERT_THAT(MarkAttrsUnknown(ctx_, id), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(struct stat d_stat,
                       BackingFstatat(DirFd::Cwd(), Path("d"), 0));
  ASSERT_OK_AND_ASSIGN(struct stat f_stat,
                       BackingFstatat(DirFd::Cwd(), Path("d/f"), 0));
  OpenByHandleFailures() = {EIO, EIO};
  ASSERT_OK_AND_ASSIGN(auto entries, PlusEntries(d));
  EXPECT_THAT(OpenByHandleFailures(), IsEmpty());
  EXPECT_THAT(entries, ElementsAre(Key("."), Key(".."), Key("f"), Key("g")));
  EXPECT_EQ(entries["."].nodeid, 0u);
  EXPECT_EQ(entries["."].attr.ino, d_stat.st_ino);
  EXPECT_TRUE(S_ISDIR(entries["."].attr.mode));
  EXPECT_EQ(entries["f"].nodeid, 0u) << "nothing for the kernel to link";
  EXPECT_EQ(entries["f"].attr.ino, f_stat.st_ino);
  EXPECT_TRUE(S_ISREG(entries["f"].attr.mode));
  EXPECT_NE(entries["g"].nodeid, 0u);

  ASSERT_OK_AND_ASSIGN(entries, PlusEntries(d));
  EXPECT_EQ(entries["f"].nodeid, static_cast<uint64_t>(f));
}

// ... and one whose row goes with that read, its object being gone from the
// backing: the listing says what the name leads to now. Nothing fails, and no
// other name is missed or given twice, whether the name comes amid a reply or
// first in it.
class ListingOfAGoneRowTest : public DirCacheFSTest {
 protected:
  // The size of a READDIRPLUS reply that holds one name and no more.
  static constexpr uint32_t kOneName =
      FUSE_DIRENT_ALIGN(FUSE_NAME_OFFSET_DIRENTPLUS + 2);

  void SetUp() override {
    DirCacheFSTest::SetUp();
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
    for (std::string_view name : {"d/a", "d/b", "d/c"}) WriteFile(Path(name));
    Start();
    ASSERT_OK_AND_ASSIGN(d_, Id("d"));
    ASSERT_THAT(List(d_, false), IsOk());
    ASSERT_OK_AND_ASSIGN(b_, Id("b", d_));
    ASSERT_THAT(MarkAttrsUnknown(ctx_, b_), IsOk());
  }

  // Every name of d, by as many READDIRPLUS of `size` bytes as it takes.
  absl::StatusOr<std::vector<std::string>> ListWhole(uint32_t size) {
    std::vector<std::string> names;
    off_t next = 0;
    while (true) {
      ASSIGN_OR_RETURN(ListingPart part, ListPart(d_, true, next, size));
      if (part.names.empty()) return names;
      absl::c_move(part.names, std::back_inserter(names));
      next = part.next;
    }
  }

  InodeId d_ = 0;
  InodeId b_ = 0;
};

// Its handle leads to another object than the row's, whose generation is made
// another.
TEST_F(ListingOfAGoneRowTest, TheNewObjectOfTheNameIsListed) {
  for (uint32_t size : {kRoomyListingBuffer, kOneName}) {
    SCOPED_TRACE(size);
    ASSERT_OK_AND_ASSIGN(InodeId b, Id("b", d_));
    ASSERT_OK_AND_ASSIGN(CachedAttr before, GetAttr(ctx_, b));
    ASSERT_THAT(MarkAttrsUnknown(ctx_, b), IsOk());
    ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE inodes SET backing_gen = "
                                      "backing_gen + 1 WHERE id = ",
                                      b)),
                IsOk());
    EXPECT_THAT(ListWhole(size),
                IsOkAndHolds(UnorderedElementsAre(".", "..", "a", "b", "c")));
    ASSERT_OK_AND_ASSIGN(CachedAttr after, GetAttr(ctx_, b));
    EXPECT_EQ(after.backing_gen, before.backing_gen) << "a new row";
    EXPECT_THAT(Id("b", d_), IsOkAndHolds(b));
  }
}

TEST_F(ListingOfAGoneRowTest, ANameThatIsGoneIsNotListed) {
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("d/b"), 0), IsOk());
  EXPECT_THAT(ListWhole(kRoomyListingBuffer),
              IsOkAndHolds(UnorderedElementsAre(".", "..", "a", "c")));
}

TEST_F(ListingOfAGoneRowTest, AFirstNameThatIsGoneIsNotTheEnd) {
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("d/b"), 0), IsOk());
  EXPECT_THAT(ListWhole(kOneName),
              IsOkAndHolds(UnorderedElementsAre(".", "..", "a", "c")));
}

// No name leads to a directory's own entry, so there the error stays.
TEST_F(ListingOfAGoneRowTest, ADirectoryThatIsGoneIsNoListing) {
  ASSERT_THAT(MarkAttrsUnknown(ctx_, d_), IsOk());
  ASSERT_THAT(syscalls::rename(Path("d"), Path("elsewhere")), IsOk());
  ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE inodes SET backing_gen = "
                                    "backing_gen + 1 WHERE id = ",
                                    d_)),
              IsOk());
  EXPECT_EQ(ErrnoOf(ListWhole(kRoomyListingBuffer).status()), ESTALE);
}

// The handle answers ESTALE, as that of a gone object, and the disk fails the
// read of the name that would say so: the row stays, and the name is listed
// from it.
TEST_F(ListingOfAGoneRowTest, ANameThatCannotBeAskedAboutIsListed) {
  OpenByHandleFailures() = {ESTALE};
  NameToHandleFailure() = EIO;
  ASSERT_OK_AND_ASSIGN(auto entries, PlusEntries(d_));
  EXPECT_THAT(OpenByHandleFailures(), IsEmpty());
  EXPECT_THAT(entries,
              ElementsAre(Key("."), Key(".."), Key("a"), Key("b"), Key("c")));
  EXPECT_EQ(entries["b"].nodeid, 0u);
  ASSERT_OK_AND_ASSIGN(struct stat stat,
                       BackingFstatat(DirFd::Cwd(), Path("d/b"), 0));
  EXPECT_EQ(entries["b"].attr.ino, stat.st_ino);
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

// A readdir of an uncached directory interrupted at its population's first
// interruption point, traced (as InterruptedPopulationIsTraced, without its
// expectations: a fault test runs it with a caller that ignores the
// interruption point's EINTR, //dcfs:trace_fault_interruption_point_ignored_
// population_test).
TEST_F(DirCacheFSTest, TraceScenarioInterruptedListing) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/a"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  FakeInterrupts interrupts;
  ctx_.interrupts = &interrupts;
  StartTrace();
  interrupts.at = 1;
  List(d, false).status().IgnoreError();
  ctx_.interrupts = &NoInterrupts();
}

// End to end: the kernel's FUSE_INTERRUPT for the request being served,
// read from the device by SessionLoop at an interruption point (as the
// daemon's loop does), stops a population.
TEST_F(DirCacheFSTest, ForgedFuseInterruptStopsAPopulation) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  for (int i = 0; i < 200; ++i) WriteFile(Path(absl::StrCat("d/f", i)));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  SessionLoop &loop = LoopFor(se_);
  ctx_.interrupts = &loop;
  // (Not traced: the trace spec's initial states range over every subset of
  // the names, 2^200 here.)
  // The readdir about to be sent is next_unique_; its caller is
  // interrupted during the first probe.
  const uint64_t readdir = NextUnique();
  NameToHandleHook() = [&] { QueueInterrupt(readdir); };
  EXPECT_THAT(List(d, false), IsOkAndHolds(Not(IsEmpty())));
  EXPECT_THAT(ChildrenComplete(ctx_, d), IsOkAndHolds(true));
  EXPECT_THAT(IsDirComplete(ctx_, d), IsOkAndHolds(false));
  EXPECT_TRUE(KernelReadsEmpty());
  // Not interrupted: served.
  EXPECT_THAT(List(d, false), IsOk());
  ctx_.interrupts = &NoInterrupts();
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
  DirCacheFS other(ctx, options, absl::InfinitePast());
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
  DirCacheFS other(ctx, DirCacheFS::Options{}, absl::InfinitePast());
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
  DirCacheFS other(ctx, options_, absl::InfinitePast());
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
  DirCacheFS other(ctx, options_, absl::InfinitePast());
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
  DirCacheFS other(ctx, options_, absl::InfinitePast());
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
    DirCacheFS other(ctx, options_, absl::InfinitePast());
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
      DirCacheFS other(ctx, options, absl::InfinitePast());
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
    auto node = static_cast<InodeId>(request.header.nodeid);
    if (std::holds_alternative<GetattrRequest>(request.body)) {
      Live().first = fr.ReplyErrno(ENOENT);
      Live().second = fr.ReplyErrno(0);
    } else if (std::holds_alternative<StatfsRequest>(request.body)) {
      Live().first = fr.ReplyFailure(absl::OkStatus());
      Live().second = fr.ReplyErrno(EPERM);
    } else if (const auto *forget = std::get_if<ForgetRequest>(&request.body)) {
      fr.ReplyNone();
      Live().fs->Forget(fr, node, forget->nlookup);
    } else if (const auto *batch =
                   std::get_if<BatchForgetRequest>(&request.body)) {
      fr.ReplyNone();
      Live().fs->ForgetMulti(fr, batch->forgets);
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
  for (int i = 0; i < 40; ++i) WriteFile(Path(absl::StrCat("d/f", i)));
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
  // The readdir is the outer request, served under its unique (SessionLoop
  // publishes it), which the serve's end takes back.
  EXPECT_THAT(List(d, false), IsOkAndHolds(Not(IsEmpty())));
  EXPECT_THAT(recorder.begun, ::testing::Contains(readdir));
  EXPECT_EQ(ctx_.request_unique, 0);
  // The interrupt and the first GETATTR were read; the second was not.
  EXPECT_EQ(KernelReadsLeft(), 1u);
  EXPECT_EQ(TakeReply(first).error, -EIO);  // not served yet
  QueueDeviceGone();
  // The loop serves the queued GETATTR, then reads the next one, then the
  // device's end.
  EXPECT_THAT(loop.Run(), IsOk());
  EXPECT_EQ(TakeReply(first).error, 0);
  EXPECT_EQ(TakeReply(second).error, 0);
  // Each queued request began under its own unique, and none is left over.
  EXPECT_THAT(recorder.begun, ::testing::IsSupersetOf({first, second}));
  EXPECT_EQ(ctx_.request_unique, 0);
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
      EXPECT_EQ(st.st_size, 1 << 20);
    } else if (change == "copy_file_range") {
      EXPECT_EQ(ReadWholeFile(f), "helloworld");
    }
  }
  static constexpr mode_t kNewMode = 0600;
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
           in.length = 1 << 20;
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
           in.len = 5;
           in.off_out = 5;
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
  AppendToFile(Path("f"), "hello");
  WriteFile(Path("g"));
  AppendToFile(Path("g"), "world");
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

// --- The interrupt sweep -----------------------------------------------------
//
// The code's form of formal/dcfs.tla's InterruptBound, swept: each
// scenario's request, on a fresh tree and cache, is interrupted from each
// of its backing calls on (the interrupt made pending at its k-th
// ProtocolEvents::BackingCall hook, or before the first), and must reply
// its usual answer (a listing perhaps short, but never empty: docs/style.md
// 1.12) after at most its run of backing calls. The call the interrupt arrives
// at is not counted (a model step is atomic: an arrival comes before or after
// it). The rest are, by class: getdents64 calls (one, of a request that has
// made none yet: a listing gives at least one name, and each request brings
// the reading on), probes (at most a batch of 16, backing.cc's ProbeNames),
// and every other call (at most the case's `run`).

// The sweep's interruption source: pending once the counter says so.
class SweepInterrupts final : public Interrupts {
 public:
  bool Interrupted() override { return pending; }
  bool pending = false;
};

// Records a request's backing call hooks; makes the interrupt pending at the
// `at`-th (0-based) and keeps the hooks after it.
class BackingCallSweep final : public ProtocolEvents {
 public:
  void BackingCall(Context & /*ctx*/, std::string_view what,
                   absl::SourceLocation /*site*/) override {
    if (!armed) return;
    every.emplace_back(what);
    if (calls == at) {
      interrupts.pending = true;
    } else if (interrupts.pending) {
      after.emplace_back(what);
    }
    ++calls;
  }
  bool armed = false;
  int at = -1;
  int calls = 0;
  std::vector<std::string> every;
  std::vector<std::string> after;
  SweepInterrupts interrupts;
};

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

// One fresh fixture per run of a scenario.
class InterruptRun : public DirCacheFSTest {
 public:
  void Begin(std::string_view scenario) {
    SetUp();
    MakeTree(scenario);
    Start();
    Prepare(scenario);
    ctx_.interrupts = &sweep_.interrupts;
    observers_->Add(&sweep_);
  }

  void End() {
    observers_->Remove(&sweep_);
    ctx_.interrupts = &NoInterrupts();
    TearDown();
  }

  // After the whiteout rename of "f" to "g": the old name is unknown, as
  // phase 3 left it, and "g" is the object "f" was.
  void ExpectOldNameUnknownAndNewNameTheSource() {
    EXPECT_EQ(Cached(kRootInode, "f").first, LookupResult::Kind::kUnknown);
    EXPECT_THAT(Id("g"), IsOkAndHolds(f_));
  }

  static bool IsListing(std::string_view scenario) {
    return scenario.starts_with("readdir");
  }

  // What a request did: its backing calls, those after the interrupt, and
  // the errno it replied (0: success).
  struct Outcome {
    std::vector<std::string> every;
    std::vector<std::string> after;
    int error = 0;
    size_t names = 0;  // that a listing replied
  };

  // Runs the scenario's request with the interrupt pending from its `at`-th
  // backing call on (-1: from the start, as for one interrupted before its
  // dispatch; nullopt: never).
  Outcome Run(std::string_view scenario, std::optional<int> at) {
    // No interrupt ever: no backing call is numbered below -1.
    constexpr int kNever = -2;
    sweep_.at = at.has_value() ? *at : kNever;
    sweep_.interrupts.pending = at == -1;
    sweep_.armed = true;
    int error = Request(scenario);
    sweep_.armed = false;
    return {.every = sweep_.every,
            .after = sweep_.after,
            .error = error,
            .names = names_};
  }

 private:
  static constexpr int kLargeNames = 1200;
  static constexpr int kTwoBatches = 20;  // of probes

  void MakeTwoBatches(std::string_view prefix) {
    for (int i = 0; i < kTwoBatches; ++i) {
      WriteFile(Path(absl::StrCat(prefix, i)));
    }
  }
  void MakeTree(std::string_view scenario) {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
    if (scenario == "readdir_empty") return;
    if (scenario == "readdir_large") {
      for (int i = 0; i < kLargeNames; ++i) {
        WriteFile(Path(absl::StrCat("d/", LongName(i))));
      }
      return;
    }
    if (scenario.starts_with("rename_unlisted")) {
      ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("e"), 0755), IsOk());
      MakeTwoBatches("e/f");
    }
    MakeTwoBatches("d/f");
    WriteFile(Path("f"));
  }

  void Prepare(std::string_view scenario) {
    ASSERT_THAT(List(kRootInode, false), IsOk());
    ASSERT_OK_AND_ASSIGN(d_, Id("d"));
    if (scenario.starts_with("rename_unlisted")) {
      ASSERT_OK_AND_ASSIGN(e_, Id("e"));
    }
    if (scenario == "lookup_handle") {
      // A number that the cache has no row of, as after its loss.
      d_ = static_cast<InodeId>(kDerivedNodeidBase + InoOf(Path("d/f0")));
      looked_up_ = ".";
      return;
    }
    if (scenario == "lookup" || scenario.starts_with("readdir_") ||
        absl::StrContains(scenario, "_unlisted")) {
      return;  // d itself uncached
    }
    ASSERT_OK_AND_ASSIGN(f_, Id("f"));
    if (scenario == "lookup_refresh" || scenario.starts_with("readdirplus")) {
      ASSERT_THAT(List(d_, false), IsOk());
      ASSERT_OK_AND_ASSIGN(InodeId f0, Id("f0", d_));
      // An entry's attributes unknown, and for a readdirplus "."'s too:
      // refreshed by the request.
      ASSERT_THAT(MarkAttrsUnknown(ctx_, f0), IsOk());
      if (scenario != "lookup_refresh") {
        ASSERT_THAT(MarkAttrsUnknown(ctx_, d_), IsOk());
      }
    }
    if (scenario == "readdirplus_parent") {
      // d's own dentry unknown: ".." is asked of the backing filesystem.
      ASSERT_THAT(MarkUnknown(ctx_, kRootInode, {{"d"}}), IsOk());
    }
    if (scenario == "getattr") {
      ASSERT_THAT(MarkAttrsUnknown(ctx_, f_), IsOk());
    }
    if (scenario == "opendir") {
      ASSERT_THAT(MarkAttrsUnknown(ctx_, d_), IsOk());
    }
    if (scenario == "write" || scenario == "release" ||
        scenario == "getattr_held") {
      auto [open, fh] = Open(f_, scenario == "write" ? O_RDWR : O_RDONLY);
      ASSERT_EQ(open.error, 0);
      fh_ = fh;
    }
  }

  // The request of a scenario whose directory d (and e) is not listed yet.
  int RequestInUnlisted(std::string_view scenario) {
    if (scenario == "create_unlisted") return -Mkdir(d_, "new").first.error;
    if (scenario == "create_unlisted_exists") {
      return -Mkdir(d_, "f0").first.error;
    }
    if (scenario == "create_file_unlisted") {
      return -Create(d_, "new", O_CREAT | O_RDWR).reply.error;
    }
    if (scenario == "unlink_unlisted") return -Unlink(d_, "f0").error;
    return -Rename(d_, "f0", e_, scenario == "rename_unlisted" ? "new" : "f0")
                .error;
  }

  // The scenario's request; the errno it replied (0: success).
  int Request(std::string_view scenario) {
    if (scenario.starts_with("lookup")) {
      return -Lookup(d_, looked_up_).first.error;
    }
    if (IsListing(scenario)) {
      absl::StatusOr<std::vector<std::string>> listed =
          List(d_, scenario.starts_with("readdirplus"));
      if (listed.ok()) names_ = listed->size();
      return ErrnoOf(listed.status());
    }
    if (scenario.starts_with("getattr")) return -Getattr(f_).first.error;
    if (scenario == "opendir") return -Opendir(d_).error;
    if (absl::StrContains(scenario, "_unlisted")) {
      return RequestInUnlisted(scenario);
    }
    if (scenario == "create") return -Mkdir(kRootInode, "new").first.error;
    if (scenario == "create_file") {
      return -Create(kRootInode, "new", O_CREAT | O_RDWR).reply.error;
    }
    if (scenario == "write") return -Write(f_, fh_, "x", 0).error;
    if (scenario == "release") return -Release(f_, fh_).error;
    if (scenario == "unlink") return -Unlink(kRootInode, "f").error;
    if (scenario == "rename") {
      return -Rename(kRootInode, "f", kRootInode, "g").error;
    }
    if (scenario == "rename_whiteout") {
      return -Rename2(kRootInode, "f", kRootInode, "g", RENAME_WHITEOUT).error;
    }
    if (scenario == "setattr") return -Chmod(f_, S_IFREG | 0600).error;
    return -Fsyncdir(kRootInode).error;  // "fsyncdir"
  }

  void TestBody() override {}

  BackingCallSweep sweep_;
  std::string_view looked_up_ = "f0";
  InodeId d_ = 0;
  InodeId e_ = 0;
  InodeId f_ = 0;
  uint64_t fh_ = 0;
  size_t names_ = 0;
};

struct InterruptCase {
  std::string scenario;
  // Its backing call hooks after an interrupt, besides a listing's
  // getdents64 calls and probes: the longest stretch of them with no
  // interruption point before one, less the one the interrupt arrives at.
  int run = 0;
  // A listing's getdents64 calls at the most, if it is interrupted before the
  // first. Every other request makes none.
  int reads = 1;
  // Sweep only the first this many backing calls (-1: all).
  int max_at = -1;
  // What it replies, interrupted or not.
  int error = 0;
};

// The runs, in hooks (an OpenNode is three: open_by_handle_at, its identity
// statx and ReadGeneration; a refresh is an OpenNode and a statx): the code's
// form of the model's Run(kind). A lookup resolves its one name (an OpenNode
// and a statx). A population's are its OpenNode and statx, and the volume's
// mark; then the listing resolves one name if it has none to answer with, and
// asks for its maximum name length. A readdirplus refreshes its first entry.
// Every other request makes each call that it makes uninterrupted.
const InterruptCase kInterruptCases[] = {
    {.scenario = "lookup", .run = 4},
    {.scenario = "lookup_refresh", .run = 4},
    // Of an object that an NFS client's handle names and the cache has lost.
    {.scenario = "lookup_handle", .run = 5},
    {.scenario = "readdir_uncached", .run = 10},
    // Its names' end, too: there is no name to give before it.
    {.scenario = "readdir_empty", .run = 6, .reads = 2},
    // Its listing's first calls only: the probes after are as above.
    {.scenario = "readdir_large", .run = 10, .max_at = 8},
    {.scenario = "readdirplus", .run = 4},
    {.scenario = "readdirplus_parent", .run = 4},
    {.scenario = "getattr", .run = 4},
    {.scenario = "getattr_held", .run = 1},
    {.scenario = "opendir", .run = 4},
    {.scenario = "create", .run = 5},
    {.scenario = "create_file", .run = 10},
    {.scenario = "unlink", .run = 5},
    {.scenario = "rename", .run = 9},
    {.scenario = "rename_whiteout", .run = 9},
    {.scenario = "setattr", .run = 12},
    {.scenario = "write", .run = 1},
    {.scenario = "release", .run = 1},
    {.scenario = "fsyncdir", .run = 2},
    // Of names in a directory that is not listed yet. A request that needs a
    // name resolves it alone; a rename does so for each of its two. A create
    // needs none unless it fails, and then after its syscall.
    {.scenario = "readdirplus_unlisted", .run = 10},
    {.scenario = "create_unlisted", .run = 7},
    {.scenario = "create_unlisted_exists", .run = 12, .error = EEXIST},
    {.scenario = "create_file_unlisted", .run = 12},
    {.scenario = "unlink_unlisted", .run = 13},
    {.scenario = "rename_unlisted", .run = 27},
    {.scenario = "rename_unlisted_over", .run = 28},
};

// What `c`'s request did after an interrupt that arrived at its `at`-th
// backing call (-1: before the first), and whether that is within its run.
struct SweepRun {
  std::string what;
  size_t after = 0;
  int64_t other = 0;
  bool within = true;
};
SweepRun RunInterrupted(const InterruptCase &c, int at, int total) {
  InterruptRun run;
  run.Begin(c.scenario);
  InterruptRun::Outcome outcome = run.Run(c.scenario, at);
  run.End();
  const std::vector<std::string> &after = outcome.after;
  int64_t getdents = absl::c_count(after, "getdents64");
  int64_t probes = absl::c_count(after, "ProbeChild");
  int64_t other = static_cast<int64_t>(after.size()) - getdents - probes;
  // Those that the interrupt left it.
  int64_t may_read = 0;
  if (InterruptRun::IsListing(c.scenario)) {
    int64_t read = absl::c_count(outcome.every, "getdents64") - getdents;
    may_read = std::max<int64_t>(0, c.reads - read);
  }
  return {
      .what = absl::StrCat(
          c.scenario, " interrupted ",
          at == -1 ? "before its first backing call"
                   : absl::StrCat("at backing call ", at),
          " of ", total, ", replied ",
          outcome.error == 0 ? "OK" : ErrnoToErrorName(outcome.error),
          ", then: ", absl::StrJoin(after, "; ")),
      .after = after.size(),
      .other = other,
      .within = getdents <= may_read &&
                std::cmp_less_equal(probes, kProbesPerInterruptionPoint) &&
                other <= c.run && outcome.error == c.error &&
                (!InterruptRun::IsListing(c.scenario) || outcome.names > 0),
  };
}

TEST(InterruptSweepTest, BackingCallsAfterAnInterruptStayWithinTheRun) {
  std::vector<std::string> findings;
  for (const InterruptCase &c : kInterruptCases) {
    std::vector<std::string> every;
    {
      InterruptRun run;
      run.Begin(c.scenario);
      every = run.Run(c.scenario, std::nullopt).every;
      run.End();
    }
    int total = static_cast<int>(every.size());
    int n = c.max_at < 0 ? total : std::min(total, c.max_at);
    SweepRun worst;
    int64_t most_other = 0;
    for (int at = -1; at < n; ++at) {
      SweepRun r = RunInterrupted(c, at, total);
      most_other = std::max(most_other, r.other);
      if (!r.within) findings.push_back(r.what);
      if (r.after >= worst.after) worst = std::move(r);
    }
    // For the log: the request's calls, and its longest run after an
    // interrupt.
    absl::PrintF(
        "INTERRUPT-SWEEP %s: %d backing calls (%s%s); the longest run after an "
        "interrupt: %s\n",
        c.scenario, total,
        absl::StrJoin(absl::MakeConstSpan(every).first(
                          std::min<size_t>(every.size(), 12)),
                      "; "),
        total > 12 ? "; ..." : "", worst.what);
    EXPECT_EQ(most_other, c.run) << c.scenario;
  }
  EXPECT_THAT(findings, ::testing::IsEmpty());
}

// A whiteout rename interrupted at its syscall (the interrupt pending from
// the renameat2 call on): the rename happened, so it replies 0 (never EINTR);
// the old name is unknown and the new name is the source.
TEST(InterruptSweepTest, AWhiteoutRenameInterruptedAtItsSyscallStillReplies0) {
  constexpr std::string_view kScenario = "rename_whiteout";
  std::vector<std::string> every;
  {
    InterruptRun run;
    run.Begin(kScenario);
    every = run.Run(kScenario, std::nullopt).every;
    run.End();
  }
  auto syscall = absl::c_find(every, "renameat2");
  ASSERT_NE(syscall, every.end());

  InterruptRun run;
  run.Begin(kScenario);
  InterruptRun::Outcome outcome =
      run.Run(kScenario, static_cast<int>(syscall - every.begin()));
  EXPECT_EQ(outcome.error, 0);
  run.ExpectOldNameUnknownAndNewNameTheSource();
  run.End();
}

// --- The fault sweep (step 26.6) ---------------------------------------------
//
// Short workloads, one per operation type, each run once recording the
// backing call sites it reaches (a site: a ProtocolEvents::BackingCall
// hook's location and the k-th wrapped libc call after it, see FaultSweep);
// then, for each site, the workload again on a fresh tree and cache with
// that site's first call failed: with EIO, and with every errno the code
// branches on for that call (ErrnosFor). After each run: the invariant
// checks over everything (CheckAll, the status API), then a recovery (an
// unclean Startup on the same database, as after a crash right then) and
// the checks again. Bounded by call site, never "every N-th call of a long
// workload". A violation is a finding: the test fails, naming it.

// One fresh fixture per sweep run: its own source tree, cache database,
// DirCacheFS and checker (in record mode: a violation is collected, not
// fatal).
class FaultIteration : public DirCacheFSTest {
 public:
  static constexpr std::string_view kMissedRemovals = "missed-removals-on-nfs";

  void TestBody() override {}

  void Begin(std::string_view workload) {
    SetUp();
    MakeTree();
    if (workload == kMissedRemovals) {
      ASSERT_THAT(BackingLinkat(DirFd::Cwd(), Path("f3"), DirFd::Cwd(),
                                Path("e1/.nfs01"), 0),
                  IsOk());
    }
    Start();
    if (OnNfs(workload)) {
      ASSERT_THAT(SetBootId(db_, "boot"), IsOk());
      HideRemovedFiles();
      if (workload == kMissedRemovals) {
        ASSERT_THAT(hidden_->BeginRun(/*cache_boot_id=*/std::nullopt), IsOk());
      }
      Sweep().by_path = true;
    }
    checker_->RecordViolations(true);
    checker_->ObserveBackingCalls(SweepAtHook);
  }

  void End() {
    checker_->ObserveBackingCalls({});
    TearDown();
  }

  // Whether `workload` is of a source whose removed files dcfs hides.
  static bool OnNfs(std::string_view workload) {
    return absl::EndsWith(workload, "-on-nfs");
  }

  void RunAny(std::string_view workload) {
    OnNfs(workload) ? RunOnNfs(workload) : Run(workload);
  }

  // For the self-check: the in-memory flag says the dirty set is empty.
  void BreakDirtyAny() { ctx_.dirty.any = false; }

  // What every workload starts from.
  void MakeTree() {
    for (const char *f : {"f1", "f2", "f3"}) {
      WriteFile(Path(f));
      AppendToFile(Path(f), "contents");
    }
    for (const char *d : {"d", "e1", "e2"}) {
      ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path(d), 0755), IsOk());
    }
    WriteFile(Path("d/g1"));
    WriteFile(Path("d/g2"));
    const std::string value = "v";
    ASSERT_THAT(BackingSetxattr(Path("f1"), "user.k", BlobOf(value), 0),
                IsOk());
    ASSERT_THAT(BackingSymlinkat("f1", DirFd::Cwd(), Path("s")), IsOk());
    for (std::string_view name : {"d/g1", "d", "s"}) {
      unread_.push_back(
          static_cast<InodeId>(kDerivedNodeidBase + InoOf(Path(name))));
    }
  }

  InodeId L(InodeId parent, std::string_view name) {
    auto [reply, entry] = Lookup(parent, name);
    if (reply.error != 0) return 0;
    // A name that is not there is no error to the kernel, but a miss here.
    if (entry.nodeid == 0) failed_requests_.emplace_back(FUSE_LOOKUP, ENOENT);
    return static_cast<InodeId>(entry.nodeid);
  }

  Reply Simple(uint32_t opcode, InodeId id, std::string_view name) {
    std::string body(name);
    body.push_back('\0');
    return Send(opcode, static_cast<uint64_t>(id), body);
  }

  Reply Setattr(InodeId id, uint32_t valid, uint64_t size) {
    struct fuse_setattr_in in = {};
    in.valid = valid;
    in.size = size;
    in.atime = 1000;
    in.mtime = 2000;
    std::string body;
    AppendBytes(body, in);
    return Send(FUSE_SETATTR, static_cast<uint64_t>(id), body);
  }

  void OpenRelease(InodeId id, int flags) {
    if (id == 0) return;
    auto [open, fh] = Open(id, flags);
    if (open.error == 0) Release(id, fh);
  }

  void OpensAndReleases() {
    InodeId f = L(kRootInode, "f1");
    OpenRelease(f, O_RDONLY);
    OpenRelease(f, O_RDWR);
    if (f != 0) {
      // O_TRUNC, as the kernel sends it.
      auto [open, fh] = Open(f, O_WRONLY);
      Setattr(f, FATTR_SIZE, 0);
      if (open.error == 0) Release(f, fh);
    }
    OpenRelease(L(kRootInode, "f2"), O_RDWR | O_APPEND);
    if (InodeId d = L(kRootInode, "d"); d != 0) {
      Opendir(d);
      Releasedir(d);
    }
  }

  void Mkdirs() {
    Mkdir(kRootInode, "m1");
    Mkdir(kRootInode, "m2");
    Mkdir(kRootInode, "d");  // EEXIST
    if (InodeId d = L(kRootInode, "d"); d != 0) Mkdir(d, "m3");
    if (InodeId m = L(kRootInode, "m1"); m != 0) Mkdir(m, "m4");
  }

  void LooksUpHandles() {
    for (InodeId id : unread_) Lookup(id, ".");
  }

  // The workloads: about ten requests each, ignoring their replies (a
  // failed request is the point; what it leaves behind is what is checked).
  void Run(std::string_view workload) {
    if (workload == "lookup") {
      for (const char *n : {"f1", "f2", "f3", "d", "s", "missing"}) {
        L(kRootInode, n);
      }
      if (InodeId d = L(kRootInode, "d"); d != 0) {
        L(d, "g1");
        L(d, "missing");
      }
      if (InodeId f = L(kRootInode, "f1"); f != 0) Getattr(f);
    } else if (workload == "create") {
      for (const char *n : {"c1", "c2", "c3"}) {
        Created c = Create(kRootInode, n, O_RDWR);
        if (c.reply.error == 0) Release(c.id, c.fh);
      }
      if (InodeId d = L(kRootInode, "d"); d != 0) {
        Created c = Create(d, "c4", O_WRONLY);
        if (c.reply.error == 0) Release(c.id, c.fh);
      }
      Create(kRootInode, "f1", O_RDWR | O_EXCL);  // EEXIST
    } else if (workload == "write") {
      if (InodeId f = L(kRootInode, "f1"); f != 0) {
        auto [open, fh] = Open(f, O_RDWR);
        if (open.error == 0) {
          Write(f, fh, "abc", 0);
          Write(f, fh, "defgh", 3);
          Fsync(f, fh);
          Release(f, fh);
        }
        OpenRelease(f, O_RDONLY);
        Getattr(f);
      }
    } else if (workload == "unlink") {
      L(kRootInode, "f1");
      L(kRootInode, "f2");
      Unlink(kRootInode, "f1");
      Unlink(kRootInode, "f2");
      Unlink(kRootInode, "missing");
      if (InodeId d = L(kRootInode, "d"); d != 0) {
        L(d, "g1");
        Unlink(d, "g1");
        Unlink(d, "g2");
      }
    } else if (workload == "rename") {
      InodeId d = L(kRootInode, "d");
      L(kRootInode, "f1");
      Rename(kRootInode, "f1", kRootInode, "r1");
      Rename(kRootInode, "f2", kRootInode, "f3");  // over an existing file
      if (d != 0) {
        Rename(kRootInode, "f3", d, "g1");
        Rename(d, "g2", kRootInode, "r2");
      }
      Rename(kRootInode, "missing", kRootInode, "r3");
    } else if (workload == "mkdir") {
      Mkdirs();
    } else if (workload == "rmdir") {
      L(kRootInode, "e1");
      Simple(FUSE_RMDIR, kRootInode, "e1");
      Simple(FUSE_RMDIR, kRootInode, "e2");
      Simple(FUSE_RMDIR, kRootInode, "d");  // ENOTEMPTY
      Simple(FUSE_RMDIR, kRootInode, "missing");
      Simple(FUSE_RMDIR, kRootInode, "f1");  // ENOTDIR
    } else if (workload == "setattr") {
      if (InodeId f = L(kRootInode, "f1"); f != 0) {
        Chmod(f, 0600);
        Setattr(f, FATTR_SIZE, 2);
        Setattr(f, FATTR_ATIME | FATTR_MTIME, 0);
        Getattr(f);
      }
      if (InodeId d = L(kRootInode, "d"); d != 0) Chmod(d, 0700);
      if (InodeId s = L(kRootInode, "s"); s != 0) {
        Setattr(s, FATTR_ATIME | FATTR_MTIME, 0);
      }
    } else if (workload == "xattr") {
      if (InodeId f = L(kRootInode, "f1"); f != 0) {
        Setxattr(f, "user.a", "1");
        Getxattr(f, "user.a");
        Getxattr(f, "user.k");
        Getxattr(f, "user.missing");
        Listxattr(f);
        Simple(FUSE_REMOVEXATTR, f, "user.a");
        Simple(FUSE_REMOVEXATTR, f, "user.missing");
      }
      if (InodeId d = L(kRootInode, "d"); d != 0) {
        Setxattr(d, "user.b", "2");
        Listxattr(d);
      }
    } else if (workload == "readdir") {
      Opendir(kRootInode);
      (void)List(kRootInode, true);
      (void)List(kRootInode, false);
      Releasedir(kRootInode);
      if (InodeId d = L(kRootInode, "d"); d != 0) {
        Opendir(d);
        (void)List(d, true);
        Releasedir(d);
      }
    } else if (workload == "open-release") {
      OpensAndReleases();
    } else if (workload == "handle") {
      // Of objects whose names the cache has not read.
      LooksUpHandles();
    } else if (workload == "forget") {
      InodeId f1 = L(kRootInode, "f1");
      L(kRootInode, "f1");
      InodeId f2 = L(kRootInode, "f2");
      InodeId d = L(kRootInode, "d");
      InodeId f3 = L(kRootInode, "f3");
      OpenRelease(f3, O_RDWR);  // written: its last FORGET reconciles it
      if (f1 != 0) Forget(f1, 2);
      std::vector<std::pair<InodeId, uint64_t>> batch;
      for (InodeId id : {f2, d}) {
        if (id != 0) batch.emplace_back(id, 1);
      }
      if (!batch.empty()) BatchForget(batch);
      if (f3 != 0) Forget(f3, 1);
    }
  }

  // Not inlined, as frames_below counts from here.
  [[gnu::noinline]] void RunOnNfs(std::string_view workload) {
    std::array<void *, kMaxFrames> frames = {};
    Sweep().frames_below =
        absl::GetStackTrace(frames.data(), kMaxFrames, /*skip_count=*/1);
    if (workload == "removals-on-nfs") {
      RemovalsOnNfs();
    } else if (workload == "refused-replacements-on-nfs") {
      using enum NameChange;
      std::deque<NameChange> changes[] = {{kDone, kRefused},
                                          {kDone, kRefused, kRefused}};
      ReplaceOnNfs(changes);
    } else if (workload == "unanswered-replacements-on-nfs") {
      using enum NameChange;
      std::deque<NameChange> changes[] = {{kDone, kDoneButFailed},
                                          {kDoneButFailed}};
      ReplaceOnNfs(changes);
    } else if (workload == "refused-hidden-names-on-nfs") {
      using enum NameChange;
      std::deque<NameChange> changes[] = {{kRefused, kDone, kRefused},
                                          {kRefused, kDone, kRefused, kRefused},
                                          {kRefused, kRefused}};
      ReplaceOnNfs(changes);
    } else if (workload == "directories-on-nfs") {
      DirectoriesOnNfs();
    } else if (workload == "start-on-nfs") {
      StartOnNfs();
    } else if (workload == "doubts-on-nfs") {
      DoubtsOnNfs();
    } else if (workload == kMissedRemovals) {
      MissedRemovalsOnNfs();
    }
  }

  // Opens `name`, a file with a name that a program then removes: it keeps the
  // file.
  InodeId Hold(InodeId dir, std::string_view name) {
    InodeId id = dir == 0 ? 0 : L(dir, name);
    if (id == 0) return 0;
    if (auto [open, fh] = Open(id, O_RDONLY); open.error == 0) {
      auto [reply, attr] = Getattr(id);
      std::optional<uint64_t> size;
      if (reply.error == 0) size = attr.size;
      held_[id] = {.fh = fh, .size = size};
    }
    return id;
  }
  void LetGo(InodeId id) {
    auto held = held_.extract(id);
    if (held.empty()) return;
    Release(id, held.mapped().fh);
    Forget(id, LookupsHeld(fs_->bookkeeping(), id));
  }

  // A listing that may be the call that fails.
  void TryList(InodeId dir) {
    bedrock::LogIfFailed(List(dir, true), "the workload goes on without it");
  }

  void RemovalsOnNfs() {
    InodeId d = L(kRootInode, "d");
    InodeId f1 = Hold(kRootInode, "f1");
    Unlink(kRootInode, "f1");
    TryList(kRootInode);
    if (f1 != 0) Getattr(f1);
    // One with another name.
    InodeId f2 = Hold(kRootInode, "f2");
    if (f2 != 0 && d != 0) Link(f2, d, "f2");
    Unlink(kRootInode, "f2");
    if (d != 0) L(d, "f2");
    // One that another replaces.
    InodeId g1 = Hold(d, "g1");
    if (d != 0) Rename(kRootInode, "f3", d, "g1");
    // A program's own use of a hidden name.
    absl::StatusOr<std::vector<std::string>> hidden = HiddenIn(source_);
    if (hidden.ok() && !hidden->empty()) Mkdir(kRootInode, hidden->front());
    // A removal of which the NFS client makes a name too.
    ClientMade(1);
    if (d != 0) {
      Unlink(d, "g2");
      TryList(d);
    }
    for (InodeId id : {f1, f2, g1}) LetGo(id);
    // The next change takes those that waited for one.
    Mkdir(kRootInode, "made");
    if (d != 0) Mkdir(d, "made");
    Hold(d, "g1");
    if (d != 0) Unlink(d, "g1");
  }

  // Replacements that the server refuses, or does though it says no: of each
  // of dcfs's own calls and of the program's.
  void ReplaceOnNfs(std::span<const std::deque<NameChange>> all_changes) {
    InodeId d = L(kRootInode, "d");
    if (d == 0) return;
    for (const std::deque<NameChange> &changes : all_changes) {
      InodeId replaced = Hold(d, "g1");
      Created made = Create(kRootInode, "new", O_RDWR);
      if (made.reply.error == 0) Release(made.id, made.fh);
      NameChanges() = changes;
      Rename(kRootInode, "new", d, "g1");
      NameChanges().clear();
      Mkdir(d, "made");
      if (replaced != 0) Getattr(replaced);
    }
  }

  // A hidden name that the server may not have, as a call left it that it did
  // not answer; and one that it does not let give way.
  void DoubtsOnNfs() {
    InodeId f1 = Hold(kRootInode, "f1");
    Unlink(kRootInode, "f1");
    std::vector<HiddenFiles::HiddenName> names = hidden_->Names();
    if (f1 == 0 || names.empty()) return;
    const HiddenFiles::HiddenName &hidden = names.front();
    hidden_->Doubt(hidden.ino, hidden.name);
    Getattr(f1);
    NameChanges() = {NameChange::kRefused};
    Mkdir(kRootInode, hidden.name.name);
    NameChanges().clear();
    Getattr(f1);
  }

  // A cache that was made after a run of this boot: a file with a name of the
  // NFS client's, which goes while a program writes to the file.
  void MissedRemovalsOnNfs() {
    if (InodeId d = L(kRootInode, "d"); d != 0) Getattr(d);
    InodeId e1 = L(kRootInode, "e1");
    InodeId f3 = L(kRootInode, "f3");
    if (e1 == 0 || f3 == 0) return;
    L(e1, ".nfs01");
    auto [open, fh] = Open(f3, O_RDWR);
    TryList(e1);
    std::string at = std::exchange(Sweep().at, "");  // The client's own.
    ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("e1/.nfs01"), 0), IsOk());
    // Its coarse clock may be behind the last listing's: so each run finds an
    // access time due at the next.
    ASSERT_OK_AND_ASSIGN(struct timespec now,
                         syscalls::clock_gettime(CLOCK_REALTIME));
    struct timespec times[] = {{.tv_sec = 0, .tv_nsec = UTIME_OMIT},
                               {.tv_sec = now.tv_sec + 1, .tv_nsec = 0}};
    ASSERT_THAT(BackingUtimensat(DirFd::Cwd(), Path("e1"), times, 0), IsOk());
    // And that it is another than the last listing's.
    ASSERT_THAT(WaitOutEveryStamp(), IsOk());
    Sweep().at = std::move(at);
    TryList(e1);
    if (open.error == 0) Release(f3, fh);
    Getattr(e1);
  }

  void DirectoriesOnNfs() {
    for (std::string_view name : {"e1", "e2"}) {
      InodeId dir = L(kRootInode, name);
      if (dir == 0) continue;
      Created made = Create(dir, "open", O_RDWR);
      if (made.reply.error != 0) continue;
      held_[made.id] = {.fh = made.fh, .size = 0};
      Unlink(dir, "open");
    }
    Simple(FUSE_RMDIR, kRootInode, "e1");
    Mkdir(kRootInode, "new");
    Rename(kRootInode, "new", kRootInode, "e2");
    TryList(kRootInode);
    std::vector<InodeId> held;
    for (const auto &[id, file] : held_) held.push_back(id);
    if (!held.empty()) LetGo(held.front());
  }

  // A daemon that dies with two files hidden, and with a name taken from a
  // third that it was to replace; and the one after it.
  void StartOnNfs() {
    InodeId d = L(kRootInode, "d");
    Hold(kRootInode, "f1");
    InodeId f2 = Hold(kRootInode, "f2");
    if (f2 != 0 && d != 0) Link(f2, d, "f2");
    Unlink(kRootInode, "f1");
    Unlink(kRootInode, "f2");
    held_.clear();  // The kernel's, which goes with the daemon.
    // As a replacement leaves it between its two renames. The calls are the
    // test's own.
    Sweep().at.clear();
    WriteFile(Path("e1/taken"), "text");
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor fd,
        BackingOpenat(DirFd::Cwd(), Path("e1"), O_RDONLY | O_DIRECTORY));
    ASSERT_OK_AND_ASSIGN(FileHandle e1, FileHandle::FromFd(fd));
    bedrock::LogIfFailed(
        hidden_->Take(
            {.name = {.directory = 0, .name = "file"}, .hidden_name = "taken"},
            e1),
        "the next start finds no name that was taken");
    if (!StopAndStart("boot").ok()) {
      started_ = false;
      return;
    }
    Start(/*after_startup=*/true);
    FileDescriptor fusectl;
    fs_->KeepForDeadConnections({}, fusectl);
    Mkdir(kRootInode, "made");
    if (d = L(kRootInode, "d"); d != 0) L(d, "f2");
  }

  // Whatever failed, a program keeps the file that it has open: those that are
  // lost.
  std::vector<std::string> LostFiles() {
    std::vector<std::string> lost;
    for (const auto &[id, file] : held_) {
      auto [reply, attr] = Getattr(id);
      if (reply.error != 0 || attr.size != file.size.value_or(attr.size)) {
        lost.push_back(absl::StrCat("the open file ", id, " is lost: error ",
                                    reply.error, ", size ", attr.size));
      }
    }
    return lost;
  }

  // The invariants now, then after an unclean start on the same database
  // (Startup in a new Context: the process died right here). Every
  // violation, as found.
  std::vector<std::string> CheckAndRecover() {
    std::vector<std::string> found = LostFiles();
    if (sqlite3_get_autocommit(db_.Get()) == 0) {
      found.emplace_back("a transaction is left open");
    }
    // One whose start failed served nobody.
    if (absl::Status s =
            started_ ? checker_->CheckAll(ctx_, Book()) : absl::OkStatus();
        !s.ok()) {
      found.push_back(absl::StrCat("after the workload: ", s));
    }
    MountFds mounts;
    // Its own connection: one whose commit failed says so for good.
    absl::StatusOr<sqlite3::Connection> db =
        sqlite3::ConnectionFactory{.path = DbPath()}.Open();
    if (!db.ok()) return {db.status().ToString()};
    sqlite3::Connection &recovered = recovered_.emplace(*std::move(db));
    Context ctx{.db = recovered, .mounts = mounts, .rng = bitgen_};
    ctx.events = observers_.get();
    if (ctx_.hidden_files.has_value()) HideRemovedFilesIn(ctx, "boot");
    if (absl::Status set = SetNoAtime(mounts); !set.ok()) {
      return {set.ToString()};
    }
    absl::StatusOr<FileDescriptor> source = OpenSource();
    absl::Status started = source.status();
    if (started.ok()) started = SetCleanShutdown(recovered, false);
    if (started.ok()) {
      started = Startup(ctx, *std::move(source), "boot", kMountId);
    }
    if (!started.ok()) {
      found.push_back(absl::StrCat("recovery failed: ", started.ToString()));
    } else if (absl::Status s = checker_->CheckAll(ctx, nullptr); !s.ok()) {
      found.push_back(absl::StrCat("after recovery: ", s));
    }
    for (const std::string &v : checker_->violations()) {
      found.push_back(absl::StrCat("hook: ", v));
    }
    // From here on ctx_ is the dead process's memory (see Restart).
    observers_->Remove(checker_.get());
    return found;
  }

 private:
  struct HeldFile {
    uint64_t fh = 0;
    std::optional<uint64_t> size;  // none if the program was not told
  };
  // The files that a program has open.
  absl::btree_map<InodeId, HeldFile> held_;
  // Whether the daemon that the workload started runs.
  bool started_ = true;
  // The recovery's, which the checker has a hook on.
  std::optional<sqlite3::Connection> recovered_;
  std::vector<InodeId> unread_;  // What the "handle" workload looks up.
};

// `err`'s name, for a finding.
std::string ErrnoName(int err) { return ErrnoToErrorName(err); }

// The errnos to fail `call` with: EIO, and those the code branches on for
// it (backing.cc, dir_cache_fs.cc, device_id.cc): ENOENT (a probe's
// openat: the name vanished), EACCES (a server that refuses the requester),
// EPERM (ReopenToWrite: the flag that refuses it), ESTALE and EPERM
// (OpenNode's open_by_handle_at), ENODATA,
// EOPNOTSUPP and ERANGE (the xattr reads and their retry). EEXIST, ENOSPC
// and ENAMETOOLONG have no branch: EIO stands for them.
std::vector<int> ErrnosFor(std::string_view call) {
  if (call == "openat") return {EIO, ENOENT, EACCES, EPERM};
  if (call == "open_by_handle_at") return {EIO, ESTALE, EPERM};
  if (call == "getxattr" || call == "listxattr" || call == "fgetxattr" ||
      call == "flistxattr") {
    return {EIO, ENODATA, EOPNOTSUPP, ERANGE};
  }
  return {EIO};
}

constexpr std::string_view kWorkloads[] = {
    "lookup",  "create", "write",   "unlink",       "rename", "mkdir", "rmdir",
    "setattr", "xattr",  "readdir", "open-release", "forget", "handle"};

// Which of the calls by one name after a hook `site` is.
std::string PlaceOf(const FaultSweep::Site &site) {
  std::string place = absl::StrCat(" #", site.j);
  if (site.path != 0) absl::StrAppend(&place, " path ", site.path);
  return place;
}

struct SweepResult {
  int hooks = 0;  // hook locations reached
  int calls = 0;  // new sites failed
  int iterations = 0;
  std::vector<std::string> silent;  // hooks with no wrapped call after them
  std::vector<std::string> findings;
};

// Records `workload`'s sites, then fails each in turn that is not in
// `done` (a site an earlier workload already failed: bounded by call
// site, each is failed once), adding it. `breaker` (the self-check) runs
// after each faulted workload; at most `max_iterations` if not -1.
SweepResult SweepWorkload(
    std::string_view workload, absl::flat_hash_set<std::string> &done,
    absl::AnyInvocable<void(FaultIteration &)> breaker = {},
    int max_iterations = -1) {
  SweepResult result;
  FaultSweep &f = Sweep();
  f = FaultSweep();
  {
    FaultIteration it;
    it.Begin(workload);
    f.recording = true;
    it.RunAny(workload);
    f.recording = false;
    f.by_path = false;
    f.at.clear();
    for (const std::string &v : it.CheckAndRecover()) {
      result.findings.push_back(absl::StrCat(workload, " (no fault): ", v));
    }
    it.End();
  }
  const std::vector<FaultSweep::Site> sites = f.sites;
  result.hooks = static_cast<int>(f.hooks.size());
  for (const std::string &hook : f.hooks) {
    bool calls = false;
    for (const FaultSweep::Site &site : sites) {
      calls = calls || site.hook == hook;
    }
    if (!calls && done.insert(hook).second) result.silent.push_back(hook);
  }
  for (const FaultSweep::Site &site : sites) {
    if (result.iterations == max_iterations) break;
    const std::string key =
        absl::StrCat(site.hook, " ", site.call, PlaceOf(site));
    if (!done.insert(key).second) continue;
    ++result.calls;
    for (int err : ErrnosFor(site.call)) {
      f = FaultSweep();
      FaultIteration it;
      it.Begin(
          workload);  // (Start's own backing calls are not the workload's.)
      f.target = site;
      f.err = err;
      it.RunAny(workload);
      const std::string fired = f.fired;
      f = FaultSweep();  // Nothing fails during the checks and recovery.
      if (breaker) breaker(it);
      const std::string what =
          absl::StrCat(workload, ": ", key, " failed with ", ErrnoName(err));
      if (fired.empty()) {
        result.findings.push_back(absl::StrCat(what, ": never reached"));
      }
      for (const std::string &v : it.CheckAndRecover()) {
        result.findings.push_back(absl::StrCat(what, ": ", v));
      }
      it.End();
      ++result.iterations;
    }
  }
  return result;
}

// The clock, for the sweep's report of its own timing. Read through the
// wrapper: the raw-syscall rule refuses absl::Now in tests.
absl::Time ClockNow() {
  const absl::StatusOr<struct timespec> now =
      syscalls::clock_gettime(CLOCK_MONOTONIC);
  CHECK_OK(now) << "clock_gettime(CLOCK_MONOTONIC)";
  return absl::TimeFromTimespec(*now);
}

// Every site of `workloads` failed once, with no finding.
void SweepWorkloads(std::span<const std::string_view> workloads) {
  absl::Time start = ClockNow();
  SweepResult all;
  absl::flat_hash_set<std::string> done;
  for (std::string_view workload : workloads) {
    absl::Time began = ClockNow();
    SweepResult r = SweepWorkload(workload, done);
    absl::PrintF(
        "FAULT-SWEEP %s: %d hooks reached, %d new sites, %d iterations, %d "
        "ms\n",
        workload, r.hooks, r.calls, r.iterations,
        absl::ToInt64Milliseconds(ClockNow() - began));
    all.hooks += r.hooks;
    all.calls += r.calls;
    all.iterations += r.iterations;
    all.silent.insert(all.silent.end(), r.silent.begin(), r.silent.end());
    all.findings.insert(all.findings.end(), r.findings.begin(),
                        r.findings.end());
  }
  absl::PrintF(
      "FAULT-SWEEP total: %d sites, %d iterations, %d ms; hooks with no "
      "wrapped call after them (not failed): %s\n",
      all.calls, all.iterations, absl::ToInt64Milliseconds(ClockNow() - start),
      absl::StrJoin(all.silent, " "));
  // The matcher below prints the first 32 of them alone.
  absl::PrintF("FAULT-SWEEP findings: %d\n", all.findings.size());
  EXPECT_GT(all.calls, 0);
  EXPECT_THAT(all.findings, ::testing::IsEmpty());
}

TEST(FaultSitesTest, EveryBackingCallSiteFailedOnce) {
  SweepWorkloads(kWorkloads);
}

// On NFS, where dcfs keeps a removed file by a hidden name: every backing call
// and every step of a statement, of the cache's database and of the notes', by
// the backing call before it.
TEST(NfsFaultSitesTest, EveryCallOfARemovalOnNfsFailedOnce) {
  SweepWorkloads({{"removals-on-nfs"}});
}
TEST(NfsFaultSitesTest, EveryCallOfARefusedReplacementOnNfsFailedOnce) {
  SweepWorkloads({{"refused-replacements-on-nfs"}});
}
TEST(NfsFaultSitesTest, EveryCallOfAnUnansweredReplacementOnNfsFailedOnce) {
  SweepWorkloads({{"unanswered-replacements-on-nfs"}});
}
TEST(NfsFaultSitesTest, EveryCallOfARefusedHiddenNameOnNfsFailedOnce) {
  SweepWorkloads({{"refused-hidden-names-on-nfs"}});
}
TEST(NfsFaultSitesTest, EveryCallOfADirectorysRemovalOnNfsFailedOnce) {
  SweepWorkloads({{"directories-on-nfs"}});
}
TEST(NfsFaultSitesTest, EveryCallOfAStartOnNfsFailedOnce) {
  SweepWorkloads({{"start-on-nfs"}});
}
TEST(NfsFaultSitesTest, EveryCallAboutWhatIsNotSureOnNfsFailedOnce) {
  SweepWorkloads({{"doubts-on-nfs", "missed-removals-on-nfs"}});
}

// The sweep's self-check: an iteration that breaks an invariant is
// reported, naming the site it failed.
TEST(FaultSitesTest, SweepReportsABrokenInvariant) {
  absl::flat_hash_set<std::string> done;
  SweepResult r = SweepWorkload(
      "mkdir", done,
      [](FaultIteration &it) {
        // A phase 1 left its dirty row; the in-memory flag says none.
        it.BreakDirtyAny();
      },
      /*max_iterations=*/3);
  ASSERT_GT(r.iterations, 0);
  EXPECT_THAT(
      r.findings,
      Contains(::testing::HasSubstr("dirty-set: Context::dirty.any is false")));
}

// --- The crash sweep ------------------------------------------------------
//
// A daemon crash loses the process's memory and nothing else: the cache
// keeps every committed transaction (the next opener rolls back one left
// open) and the backing filesystem every syscall made. The sweep crashes
// right before each transaction begins (ProtocolEvents::SqliteTransaction)
// and each BackingCall site, and once after the workload. A site may make
// several durable syscalls after its one BackingCall (SetAttrFd: ftruncate,
// fchownat, chmod, utimensat; WriteFile of a writeback: a loop of pwritev2); a
// crash between those is not covered (row F185).

// The sweep's state: the points a recording run reached, in order; in a
// crashed child, the point to die at. A workload is deterministic (the same
// tree, requests and code), so the n-th point recorded is the crashed run's.
struct CrashSweep {
  bool recording = false;
  std::vector<std::string> points = {};
  // Recording: the SQL of each write stepped outside any transaction.
  std::vector<std::string> autocommit_writes = {};
  int target = -1;
  // The recording run's labels: each point up to `target` must be its.
  std::span<const std::string> expected = {};
  int seen = 0;
  // The crashed child's end of the channel it names a wrong point on.
  const FileDescriptor *report = nullptr;
};

CrashSweep &Crashes() {
  static auto *sweep = new CrashSweep();
  return *sweep;
}

// The exit statuses of a crashed run's child: none is ASan's (1), a
// failed gtest's or a signal's (128 and up).
constexpr int kCrashedAtPoint = 70;
constexpr int kWorkloadEnded = 71;
constexpr int kChildSetupFailed = 72;
constexpr int kWrongPoint = 73;       // its label is not the recorded one
constexpr int kChildTestFailed = 74;  // a gtest assertion failed before it

// The crashed child's end, at its point or after its workload: a failed
// assertion first, as its own status (the parent cannot see the child's
// gtest results).
[[noreturn]] void EndCrashedChild(int status) {
  syscalls::_exit(::testing::Test::HasFailure() ? kChildTestFailed : status);
}

// What a point past the recording run's last stands for in a report.
constexpr std::string_view kNoRecordedPoint =
    "(none: past the recorded points)";

// A crash point: recorded, or, in a crashed child, the process's end if it
// is the one: _exit, as SIGKILL ends a daemon (no destructor runs, nothing
// more is written). Every point up to it is compared with the recorded
// run's: one whose label differs is a run that took another path, which
// the child names (index and label) to the parent and ends with its own
// status, so that no crash is checked at the wrong boundary.
void CrashPoint(std::string_view label) {
  CrashSweep &c = Crashes();
  if (c.recording) {
    c.points.emplace_back(label);
    return;
  }
  int index = c.seen++;
  // Past the recorded points a run has taken another path too.
  std::string_view want = std::cmp_less(index, c.expected.size())
                              ? c.expected[static_cast<size_t>(index)]
                              : std::string_view(kNoRecordedPoint);
  if (label != want) {
    if (c.report != nullptr) {
      std::string named = absl::StrCat(index, "\t", label);
      BackingWrite(*c.report, named.data(), named.size()).IgnoreError();
    }
    syscalls::_exit(kWrongPoint);
  }
  if (index == c.target) EndCrashedChild(kCrashedAtPoint);
}

// Recording: whether `sql`, about to be stepped on the harness's database,
// writes while no transaction is open. Such a write commits by itself,
// with no crash point before its commit (SqliteTransaction is the BEGIN's).
// Not counted: a BEGIN, which opens the transaction (SQLite calls BEGIN
// IMMEDIATE a write: sqlite3_stmt_readonly), and the invariant checker's
// own statements (marked "/*invariant-checker*/"), which are not dcfs's.
void CheckAutocommitWrite(std::string_view sql) {
  ::sqlite3 *db = HarnessDb();
  if (db == nullptr || sqlite3_get_autocommit(db) == 0) return;
  if (absl::StartsWith(sql, "BEGIN") ||
      absl::StartsWith(sql, "/*invariant-checker*/")) {
    return;
  }
  for (sqlite3_stmt *stmt = sqlite3_next_stmt(db, nullptr); stmt != nullptr;
       stmt = sqlite3_next_stmt(db, stmt)) {
    if (sql == sqlite3_sql(stmt) && sqlite3_stmt_readonly(stmt) == 0) {
      Crashes().autocommit_writes.emplace_back(sql);
      return;
    }
  }
}

class CrashPoints final : public ProtocolEvents {
 public:
  void BackingCall(Context &, std::string_view what,
                   absl::SourceLocation site) override {
    CrashPoint(absl::StrCat("before ", what, " (", site.file_name(), ":",
                            site.line(), ")"));
  }
  void SqliteTransaction(bool durable) override {
    CrashPoint(durable ? "before a durable transaction"
                       : "before a transaction");
  }
  void SqliteStep(std::string_view sql) override {
    if (Crashes().recording) CheckAutocommitWrite(sql);
  }
};

// Every run of the sweep starts with this boot id: its crashes are the
// daemon's, not the machine's (StartRun: "the daemon died; same boot").
constexpr std::string_view kCrashBoot = "boot";

// The workload whose crash points are a recovering start's own (after a
// daemon that mutated and died): the start is crashed at each of them.
constexpr std::string_view kCrashedStart = "crashed-start";

// What a crashed child's unexpected exit status `code` says, the recording
// run's labels `expected`; `channel` holds the index and label of the
// point where it left them, if it named one.
std::string ChildEnd(int code, std::span<const std::string> expected,
                     const FileDescriptor &channel) {
  switch (code) {
    case kWorkloadEnded:
      return "the crash point was never reached";
    case kChildTestFailed:
      return "a test assertion failed in the child (its log says which)";
    case kChildSetupFailed:
      return "the child could not start";
    case kWrongPoint: {
      std::string reached;
      // chosen: a label's length many times over; the loop reads to EOF.
      constexpr size_t kLabelBytes = 512;
      std::array<char, kLabelBytes> buf{};
      while (true) {
        absl::StatusOr<size_t> n = BackingRead(channel, buf.data(), buf.size());
        if (!n.ok() || *n == 0) break;
        reached.append(buf.data(), *n);
      }
      // "index<TAB>label", as CrashPoint names it.
      std::pair<std::string_view, std::string_view> named =
          absl::StrSplit(reached, absl::MaxSplits('\t', 1));
      size_t index = 0;
      std::string_view recorded = kNoRecordedPoint;
      if (absl::SimpleAtoi(named.first, &index) && index < expected.size()) {
        recorded = expected[index];
      }
      return absl::StrCat("the run took another path at point #", named.first,
                          ": recorded \"", recorded, "\", reached \"",
                          named.second, "\"");
    }
    default:
      return absl::StrCat("the child exited ", code);
  }
}

// The interior fields of a SETATTR: size, owner, group, mode and both
// times, which SetAttrFd makes in turn after its one BackingCall.
constexpr uint32_t kSetattrAll =
    FATTR_SIZE | FATTR_UID | FATTR_GID | FATTR_MODE | FATTR_ATIME | FATTR_MTIME;
// The owner and group a chown workload gives a file.
constexpr uint32_t kOtherOwner = 1000;

// One run of the sweep: the recording run in this process, or a crashed
// child and the start after it here. The fork comes before the child's
// Start, while this process has one thread.
class CrashIteration : public FaultIteration {
 public:
  // This process's part before the fork: the fixture and the tree.
  void Prepare() {
    SetUp();
    MakeTree();
  }

  void Finish() { TearDown(); }

  // The setattr workload's requests, each of which must succeed (the
  // attributes self-check's fault must leave phase 1 able to begin).
  void ExpectSetattrRepliesSucceed() {
    Prepare();
    Start();
    InodeId f = L(kRootInode, "f1");
    ASSERT_NE(f, 0);
    EXPECT_EQ(Chmod(f, kOwnerOnly).error, 0);
    EXPECT_EQ(Setattr(f, FATTR_SIZE, 2).error, 0);
    EXPECT_EQ(Setattr(f, FATTR_ATIME | FATTR_MTIME, 0).error, 0);
    InodeId d = L(kRootInode, "d");
    ASSERT_NE(d, 0);
    EXPECT_EQ(Chmod(d, kOwnerOnly).error, 0);
    Finish();
  }

  // The points `workload` reaches, in order, from a run in this process,
  // and the writes it steps outside any transaction.
  struct Recorded {
    std::vector<std::string> points;
    std::vector<std::string> autocommit_writes;
    std::vector<std::pair<uint32_t, int>> failed_requests;
  };
  Recorded Record(std::string_view workload) {
    Crashes() = CrashSweep{.recording = true};
    Prepare();
    if (StartWatched(workload, /*traced=*/false)) RunCrashWorkload(workload);
    // Before TearDown's own DESTROY, which is no workload's.
    if (observers_ != nullptr) observers_->Remove(&points_);
    Recorded recorded{
        .points = std::move(Crashes().points),
        .autocommit_writes = std::move(Crashes().autocommit_writes),
        .failed_requests = std::exchange(failed_requests_, {})};
    Crashes() = CrashSweep();
    TearDown();
    return recorded;
  }

  // The child: serves `workload` and dies at point `target`, whose
  // recorded label is `expected`, or ends after the workload if it has
  // fewer points; a wrong point's label goes to `report`.
  [[noreturn]] void CrashChild(std::string_view workload, int target,
                               std::span<const std::string> expected,
                               bool traced, const FileDescriptor &report) {
    Crashes() =
        CrashSweep{.target = target, .expected = expected, .report = &report};
    if (!StartWatched(workload, traced)) syscalls::_exit(kChildSetupFailed);
    RunCrashWorkload(workload);
    EndCrashedChild(kWorkloadEnded);
  }

  // The start after the child died, as main.cc's after a crash (Startup,
  // the same boot), over the cache it left (`breaker`, if given, changes
  // that cache first: the self-check); then what is wrong: the invariant
  // checker over everything, and every current record against the backing.
  std::vector<std::string> RecoverAndCheck(
      bool traced, absl::AnyInvocable<void(sqlite3::Connection &)> &breaker) {
    OpenCache();
    if (HasFatalFailure()) return {"the cache did not open"};
    checker_->RecordViolations(true);
    if (breaker) breaker(db_);
    // A new process knows nothing of the last one's traces: its run lines
    // go to every directory (TraceRecorder::RunStarting).
    if (traced && !Trace(/*begin=*/false)) return {"fflush(stdout) failed"};
    std::vector<std::string> found;
    MountFds mounts;
    Context ctx{.db = db_, .mounts = mounts, .rng = bitgen_};
    ctx.events = observers_.get();
    if (absl::Status set = SetNoAtime(mounts); !set.ok()) {
      return {set.ToString()};
    }
    absl::StatusOr<FileDescriptor> source = OpenSource();
    absl::Status started =
        source.ok() ? Startup(ctx, *std::move(source), kCrashBoot, kMountId)
                    : source.status();
    if (!started.ok()) {
      found.push_back(absl::StrCat("recovery failed: ", started.ToString()));
    } else {
      Check(ctx, found);
    }
    for (const std::string &v : checker_->violations()) {
      found.push_back(absl::StrCat("hook: ", v));
    }
    return found;
  }

 private:
  // Starts as main.cc does (StartRun leaves the clean flag 0 and records
  // the boot), then watches the crash points; with `traced`, records the
  // directories' traces as the daemon's recorder does (main_recorder.cc).
  // The crashed-start workload watches the start itself instead.
  bool StartWatched(std::string_view workload, bool traced) {
    if (workload == kCrashedStart) return StartAfterACrashWatched();
    Start();
    if (HasFatalFailure() || !StartRun(ctx_, kCrashBoot, kMountId).ok()) {
      return false;
    }
    if (traced && !Trace(/*begin=*/true)) return false;
    observers_->Add(&points_);
    return true;
  }

  // Installs the recorder of the test's trace, as StartTrace names it;
  // `begin` begins every directory's trace. False if stdout's buffer could
  // not be written first.
  bool Trace(bool begin) {
    if (std::fflush(stdout) != 0) return false;
    const ::testing::TestInfo *info =
        ::testing::UnitTest::GetInstance()->current_test_info();
    recorder_ = std::make_unique<TraceRecorder>(
        stdout_fd_.get(),
        absl::StrCat(info->test_suite_name(), ".", info->name()));
    observers_->Add(recorder_.get());
    if (begin) recorder_->BeginAll(ctx_);
    return true;
  }

  void Check(Context &ctx, std::vector<std::string> &found) {
    if (absl::Status s = checker_->CheckAll(ctx, nullptr); !s.ok()) {
      found.push_back(absl::StrCat("after recovery: ", s.ToString()));
    }
    absl::StatusOr<std::vector<std::string>> wrong = CacheDisagreements(ctx);
    if (!wrong.ok()) {
      found.push_back(absl::StrCat("comparing with the backing failed: ",
                                   wrong.status().ToString()));
      return;
    }
    for (const std::string &w : *wrong) {
      found.push_back(absl::StrCat("the cache is wrong: ", w));
    }
  }

  // FaultIteration's workloads, and a mutation of each kind the harness
  // can drive that they leave out, and the traced crashes' one-mutation
  // workloads. That a mutation marks an object shows only if both its unknown
  // record and its dirty row are missing, the object was cached and valid
  // before, and nothing in the workload marked it earlier. The root's
  // attributes never show, because a start reads them anew; its names do.
  void RunCrashWorkload(std::string_view workload) {
    using Method = void (CrashIteration::*)();
    static const auto *const kMethods =
        new absl::flat_hash_map<std::string_view, Method>{
            {"mknod-symlink", &CrashIteration::MknodSymlink},
            {"link", &CrashIteration::Links},
            {"exchange", &CrashIteration::Exchange},
            {"ioctl-flags", &CrashIteration::IoctlFlags},
            {"tmpfile", &CrashIteration::Tmpfiles},
            {"written-forget", &CrashIteration::WrittenForget},
            {"relink", &CrashIteration::Relink},
            {"link-closed-tmpfile", &CrashIteration::LinkClosedTmpfile},
            {"removexattr", &CrashIteration::RemoveAnXattr},
            {"sync", &CrashIteration::SyncWithAMkdir},
            {"shutdown", &CrashIteration::Shutdown},
            {"one-create", &CrashIteration::OneCreate},
            {"one-mkdir", &CrashIteration::OneMkdir},
            {"one-unlink", &CrashIteration::OneUnlink},
            {"one-rename", &CrashIteration::OneRename},
            {"one-chmod", &CrashIteration::OneChmod},
            {"one-setxattr", &CrashIteration::OneSetxattr},
            {kCrashedStart, &CrashIteration::Nothing},
            {"fallocate", &CrashIteration::FallocateFile},
            {"copy-file-range", &CrashIteration::CopyRange},
            {"chown", &CrashIteration::Chown},
            {"setattr-all", &CrashIteration::SetattrAll},
            {"rename-dirs", &CrashIteration::RenameDirs},
            {"readlink", &CrashIteration::ReadLink},
            {"unlinked-open", &CrashIteration::UnlinkedOpen},
            {"write-no-release", &CrashIteration::WriteNoRelease},
            {"fails-in-child", &CrashIteration::FailsInTheChild},
            {"autocommit-write", &CrashIteration::AutocommitWrite},
    };
    if (auto it = kMethods->find(workload); it != kMethods->end()) {
      (this->*it->second)();
    } else {
      Run(workload);
    }
  }

  void MknodSymlink() {
    Send(FUSE_MKNOD, kRootInode, MknodBody("n1"));
    Send(FUSE_SYMLINK, kRootInode, NameBody("l1") + NameBody("f1"));
    if (InodeId d = L(kRootInode, "d"); d != 0) {
      Send(FUSE_SYMLINK, static_cast<uint64_t>(d),
           NameBody("l2") + NameBody("../f2"));
    }
  }

  void Links() {
    InodeId f = L(kRootInode, "f1");
    if (f == 0) return;
    Link(f, kRootInode, "h1");
    if (InodeId d = L(kRootInode, "d"); d != 0) Link(f, d, "h2");
    Link(f, kRootInode, "f2");  // EEXIST
  }

  // RENAME_EXCHANGE in one directory and across two, RENAME_NOREPLACE onto
  // no name and onto one (EEXIST).
  void Exchange() {
    L(kRootInode, "f1");
    L(kRootInode, "f2");
    Rename2(kRootInode, "f1", kRootInode, "f2", RENAME_EXCHANGE);
    if (InodeId d = L(kRootInode, "d"); d != 0) {
      L(d, "g1");
      Rename2(kRootInode, "f3", d, "g1", RENAME_EXCHANGE);
      Rename2(d, "g2", kRootInode, "x1", RENAME_NOREPLACE);
    }
    Rename2(kRootInode, "f1", kRootInode, "f2", RENAME_NOREPLACE);
  }

  // FS_IOC_SETFLAGS sets a file's noatime flag and takes it off again.
  void IoctlFlags() {
    InodeId f = L(kRootInode, "f1");
    if (f == 0) return;
    auto [open, fh] = Open(f, O_RDONLY);
    if (open.error != 0) return;
    Reply get = Ioctl(f, FS_IOC_GETFLAGS, "", sizeof(int));
    int flags = 0;
    if (get.error == 0 &&
        get.payload.size() >= sizeof(fuse_ioctl_out) + sizeof(flags)) {
      ReadBytes(get.payload, flags, sizeof(fuse_ioctl_out));
      for (int set : {flags | FS_NOATIME_FL, flags}) {
        Ioctl(f, FS_IOC_SETFLAGS,
              std::string(reinterpret_cast<const char *>(&set), sizeof(set)),
              0);
      }
    }
    Release(f, fh);
  }

  // A tmpfile written and linked into a name, and one released unnamed.
  void Tmpfiles() {
    Created linked = Tmpfile(kRootInode, O_RDWR);
    if (linked.reply.error == 0) {
      Write(linked.id, linked.fh, "tmp", 0);
      Link(linked.id, kRootInode, "t1");
      Release(linked.id, linked.fh);
    }
    Created unnamed = Tmpfile(kRootInode, O_RDWR);
    if (unnamed.reply.error == 0) Release(unnamed.id, unnamed.fh);
  }

  // A write, its FLUSH and RELEASE, then the FORGETs, the last of which
  // reconciles the written file's attributes.
  void WrittenForget() {
    InodeId f = L(kRootInode, "f1");
    if (f == 0) return;
    L(kRootInode, "f1");
    auto [open, fh] = Open(f, O_RDWR);
    if (open.error == 0) {
      Write(f, fh, "written", 0);
      Flush(f, fh);
      Release(f, fh);
    }
    Forget(f, 1);
    Getattr(f);
    Forget(f, 1);
  }

  // The relink of a removed object whose record fails (row F1632), and the
  // LOOKUP that gives its nodeid its row back.
  void Relink() {
    Created tmp = Tmpfile(kRootInode, O_RDWR);
    if (tmp.reply.error != 0) return;
    Release(tmp.id, tmp.fh);  // closed with no name: retired
    StatxFailure() = EIO;     // the link's record fails
    Link(tmp.id, kRootInode, "t");
    // The lookup gives the row back: a written file's, unknown
    // (formal/kcache.tla's RelinkKeepsUnknown).
    if (L(kRootInode, "t") == tmp.id) {
      absl::StatusOr<CachedAttr> attr = GetAttr(ctx_, tmp.id);
      EXPECT_TRUE(attr.ok() && !attr->valid) << "a relinked object's row";
    }
  }

  // A closed tmpfile linked into a directory nothing changed before.
  void LinkClosedTmpfile() {
    InodeId d = L(kRootInode, "d");
    if (d == 0) return;
    Created tmp = Tmpfile(d, O_RDWR);
    if (tmp.reply.error != 0) return;
    Release(tmp.id, tmp.fh);
    Link(tmp.id, d, "t");
  }

  // The first change of a file: MakeTree gave it the xattr.
  void RemoveAnXattr() {
    if (InodeId f = L(kRootInode, "f1"); f != 0) Removexattr(f, "user.k");
  }

  // A sync point with a mkdir between its snapshot and its clear (the
  // dirty table's seq clock), and the next sync point.
  void SyncWithAMkdir() {
    Mkdir(kRootInode, "m1");
    SyncfsHook() = [this] {
      SyncfsHook() = {};
      Mkdir(kRootInode, "m2");
    };
    EXPECT_THAT(SyncWhole(ctx_), IsOk());
    EXPECT_THAT(SyncWhole(ctx_), IsOk());
  }

  // Mutations, then DESTROY and FinishRun's steps.
  void Shutdown() {
    Mkdir(kRootInode, "m1");
    L(kRootInode, "f2");
    Unlink(kRootInode, "f2");
    Send(FUSE_DESTROY, 0, "");
    EXPECT_THAT(FinishRun(ctx_), IsOk());
  }

  void OneCreate() {
    Created c = Create(kRootInode, "c1", O_RDWR);
    if (c.reply.error == 0) Release(c.id, c.fh);
  }
  void OneMkdir() { Mkdir(kRootInode, "m1"); }
  void OneUnlink() {
    L(kRootInode, "f1");
    Unlink(kRootInode, "f1");
  }
  void OneRename() {
    L(kRootInode, "f1");
    Rename(kRootInode, "f1", kRootInode, "r1");
  }
  void OneChmod() {
    if (InodeId d = L(kRootInode, "d"); d != 0) Chmod(d, kOwnerOnly);
  }
  void OneSetxattr() {
    if (InodeId d = L(kRootInode, "d"); d != 0) Setxattr(d, "user.b", "2");
  }

  // The crashed start's points are its start's (StartAfterACrashWatched).
  void Nothing() {}

  // FALLOCATE that grows a file and one that keeps its size.
  void FallocateFile() {
    InodeId f = L(kRootInode, "f1");
    if (f == 0) return;
    auto [open, fh] = Open(f, O_RDWR);
    if (open.error != 0) return;
    Fallocate(f, fh, 0, 0, kBlock);
    Fallocate(f, fh, FALLOC_FL_KEEP_SIZE, kBlock, kBlock);
    Release(f, fh);
  }

  // COPY_FILE_RANGE from f1 into f2.
  void CopyRange() {
    InodeId in = L(kRootInode, "f1");
    InodeId out = L(kRootInode, "f2");
    if (in == 0 || out == 0) return;
    auto [opened_in, fh_in] = Open(in, O_RDONLY);
    auto [opened_out, fh_out] = Open(out, O_WRONLY);
    if (opened_in.error == 0 && opened_out.error == 0) {
      CopyFileRange(in, fh_in, out, fh_out, kCopyBytes);
    }
    if (opened_in.error == 0) Release(in, fh_in);
    if (opened_out.error == 0) Release(out, fh_out);
  }

  Reply SetattrWith(InodeId id, const struct fuse_setattr_in &in) {
    std::string body;
    AppendBytes(body, in);
    return Send(FUSE_SETATTR, static_cast<uint64_t>(id), body);
  }

  // A file's and a directory's owner and group changed.
  void Chown() {
    struct fuse_setattr_in in = {};
    in.valid = FATTR_UID | FATTR_GID;
    in.uid = kOtherOwner;
    in.gid = kOtherOwner;
    if (InodeId f = L(kRootInode, "f1"); f != 0) SetattrWith(f, in);
    if (InodeId d = L(kRootInode, "d"); d != 0) SetattrWith(d, in);
  }

  // One SETATTR of every field SetAttrFd sets: its syscalls come after one
  // crash point (the comment at the top of the sweep).
  void SetattrAll() {
    InodeId f = L(kRootInode, "f1");
    if (f == 0) return;
    struct fuse_setattr_in in = {};
    in.valid = kSetattrAll;
    in.size = 2;
    in.uid = kOtherOwner;
    in.gid = kOtherOwner;
    in.mode = S_IFREG | kOwnerOnly;
    in.atime = kSomeTime;
    in.mtime = kSomeTime;
    SetattrWith(f, in);
    Getattr(f);
  }

  // A directory moved to another parent (its ".." and both parents' link
  // counts change), then another moved over it, empty, from the root.
  void RenameDirs() {
    InodeId d = L(kRootInode, "d");
    InodeId e1 = L(kRootInode, "e1");
    L(kRootInode, "e2");
    if (d == 0 || e1 == 0) return;
    Getattr(d);
    Rename(kRootInode, "e1", d, "moved");
    L(e1, "..");
    Getattr(kRootInode);
    Getattr(d);
    Rename(kRootInode, "e2", d, "moved");  // over the empty directory
  }

  // READLINK fills the symlink's target.
  void ReadLink() {
    InodeId link = L(kRootInode, "s");
    if (link == 0) return;
    Send(FUSE_READLINK, static_cast<uint64_t>(link), "");
    Send(FUSE_READLINK, static_cast<uint64_t>(link), "");
  }

  // An open file's name unlinked, then GETATTR and a write through its
  // nodeid (the removed record's path).
  void UnlinkedOpen() {
    InodeId f = L(kRootInode, "f1");
    if (f == 0) return;
    auto [open, fh] = Open(f, O_RDWR);
    if (open.error != 0) return;
    Unlink(kRootInode, "f1");
    Getattr(f);
    Write(f, fh, "x", 0);
    Getattr(f);
    Release(f, fh);
  }

  // For the plumbing's tests: an assertion that fails in a crashed child
  // (never in the recording run), then lookups.
  void FailsInTheChild() {
    if (!Crashes().recording) ADD_FAILURE() << "a failure the parent reports";
    Run("lookup");
  }

  // For the plumbing's tests: an UPDATE stepped with no transaction open.
  void AutocommitWrite() {
    absl::StatusOr<sqlite3::Statement *> stmt = db_.Prepared(
        "UPDATE inodes SET attrs_valid = attrs_valid WHERE id = 1");
    ASSERT_THAT(stmt, IsOk());
    EXPECT_THAT((*stmt)->ExecuteOnce(), IsOk());
  }

  // A write with no RELEASE: the crash after the workload comes before it.
  void WriteNoRelease() {
    InodeId f = L(kRootInode, "f1");
    if (f == 0) return;
    auto [open, fh] = Open(f, O_RDWR);
    if (open.error == 0) Write(f, fh, "abc", 0);
  }

  // The crashed-start workload's start: a daemon that mutated and died (a
  // forked grandchild: its crash after its workload), then the start over
  // its cache, watched, so that the crash points are the start's own.
  bool StartAfterACrashWatched() {
    if (std::fflush(nullptr) != 0) return false;
    absl::StatusOr<pid_t> crashed = syscalls::fork();
    if (!crashed.ok()) {
      LOG(ERROR) << "forking the daemon that crashes: " << crashed.status();
      return false;
    }
    if (*crashed == 0) {
      Start();
      if (HasFatalFailure() || !StartRun(ctx_, kCrashBoot, kMountId).ok()) {
        syscalls::_exit(kChildSetupFailed);
      }
      // "unlink" last: it takes the files that the others change.
      for (std::string_view workload :
           {"mkdir", "setattr", "xattr", "forget", "unlink"}) {
        Run(workload);
      }
      // This process's list, which the recording run cannot see: a wrong one
      // ends it with kChildTestFailed, and the start is not watched.
      EXPECT_THAT(failed_requests_,
                  ElementsAre(::testing::Pair(FUSE_MKDIR, EEXIST),
                              ::testing::Pair(FUSE_GETXATTR, ENODATA),
                              ::testing::Pair(FUSE_REMOVEXATTR, ENODATA),
                              ::testing::Pair(FUSE_UNLINK, ENOENT)));
      EndCrashedChild(kWorkloadEnded);
    }
    int status = -1;
    absl::StatusOr<pid_t> waited = syscalls::waitpid(*crashed, &status, 0);
    if (!waited.ok()) {
      LOG(ERROR) << "the crashed daemon's waitpid: " << waited.status();
      return false;
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != kWorkloadEnded) {
      return false;
    }
    OpenCache();
    if (HasFatalFailure()) return false;
    observers_->Add(&points_);
    MountFds mounts;
    Context ctx{.db = db_, .mounts = mounts, .rng = bitgen_};
    ctx.events = observers_.get();
    if (!SetNoAtime(mounts).ok()) return false;
    absl::StatusOr<FileDescriptor> source = OpenSource();
    return source.ok() &&
           Startup(ctx, *std::move(source), kCrashBoot, kMountId).ok();
  }

  // A block of a file, the bytes a copy moves, a time to set.
  static constexpr off_t kBlock = 4096;
  static constexpr uint64_t kCopyBytes = 4;
  static constexpr uint64_t kSomeTime = 1000;

  CrashPoints points_;
};

// One crash: `workload` in a child that dies at point `target` of the
// recording run's `expected` (or ends, if `target` is past them), then the
// start after it.
std::vector<std::string> CrashOnce(
    std::string_view workload, std::span<const std::string> expected,
    int target, bool traced,
    absl::AnyInvocable<void(sqlite3::Connection &)> breaker = {}) {
  bool at_end = std::cmp_equal(target, expected.size());
  CrashIteration it;
  it.Prepare();
  // The child names a wrong point's label on this channel.
  absl::StatusOr<std::pair<FileDescriptor, FileDescriptor>> channel =
      syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0);
  if (!channel.ok()) {
    return {absl::StrCat("socketpair: ", channel.status().ToString())};
  }
  // So that the child writes none of this process's buffered output.
  if (std::fflush(nullptr) != 0) return {"fflush failed"};
  absl::StatusOr<pid_t> child = syscalls::fork();
  if (!child.ok()) return {absl::StrCat("fork: ", child.status().ToString())};
  if (*child == 0) {
    it.CrashChild(workload, target, expected, traced, channel->second);
  }
  channel->second = FileDescriptor();  // so that the read below ends
  std::vector<std::string> found;
  int status = -1;
  absl::StatusOr<pid_t> waited = syscalls::waitpid(*child, &status, 0);
  if (!waited.ok()) {
    found.push_back(absl::StrCat("waitpid: ", waited.status().ToString()));
  } else if (!WIFEXITED(status)) {
    found.push_back(absl::StrCat("the child died by signal ", WTERMSIG(status),
                                 " before its crash point"));
  } else if (int code = WEXITSTATUS(status);
             code != (at_end ? kWorkloadEnded : kCrashedAtPoint)) {
    found.push_back(ChildEnd(code, expected, channel->first));
  }
  std::vector<std::string> recovered = it.RecoverAndCheck(traced, breaker);
  found.insert(found.end(), recovered.begin(), recovered.end());
  it.Finish();
  return found;
}

struct CrashResult {
  int points = 0;
  std::vector<std::string> findings = {};
  // Of the recording run, which has no fault.
  std::vector<std::pair<uint32_t, int>> failed_requests = {};
};

// A crash at each point `workload` reaches, and one after it. `breaker`
// (the self-check) changes the cache each crash left, before the start. A
// write the recording run stepped outside any transaction is a finding too.
CrashResult SweepCrashes(
    std::string_view workload,
    absl::FunctionRef<void(sqlite3::Connection &)> breaker =
        [](sqlite3::Connection &) {}) {
  CrashIteration::Recorded recorded = CrashIteration().Record(workload);
  const std::vector<std::string> &points = recorded.points;
  CrashResult result{.points = static_cast<int>(points.size()),
                     .failed_requests = recorded.failed_requests};
  for (const std::string &sql : recorded.autocommit_writes) {
    result.findings.push_back(
        absl::StrCat(workload, ": a write outside any transaction: ", sql));
  }
  for (int target = 0; target <= result.points; ++target) {
    std::string where = target == result.points
                            ? std::string("after the workload")
                            : absl::StrCat("#", target, " ",
                                           points[static_cast<size_t>(target)]);
    for (const std::string &f :
         CrashOnce(workload, points, target, /*traced=*/false,
                   [&](sqlite3::Connection &db) { breaker(db); })) {
      result.findings.push_back(
          absl::StrCat(workload, ": crash ", where, ": ", f));
    }
  }
  return result;
}

// The sweep of one workload: no finding. With no fault its requests succeed,
// but for `failures` (opcode and errno, in order): one that failed unnoticed
// would leave a mutation unswept.
void ExpectCrashesRecover(
    std::string_view workload,
    const std::vector<std::pair<uint32_t, int>> &failures = {}) {
  CrashResult r = SweepCrashes(workload);
  absl::PrintF("CRASH-SWEEP %s: %d points, %d crashes\n", workload, r.points,
               r.points + 1);
  EXPECT_GT(r.points, 0);
  EXPECT_THAT(r.findings, ::testing::IsEmpty());
  EXPECT_EQ(r.failed_requests, failures);
}

// One test per workload: the target's shards divide them.
TEST(CrashSitesTest, Lookup) {
  ExpectCrashesRecover("lookup",
                       {{FUSE_LOOKUP, ENOENT}, {FUSE_LOOKUP, ENOENT}});
}
TEST(CrashSitesTest, Create) {
  ExpectCrashesRecover("create", {{FUSE_CREATE, EEXIST}});
}
TEST(CrashSitesTest, Write) { ExpectCrashesRecover("write"); }
TEST(CrashSitesTest, Unlink) {
  ExpectCrashesRecover("unlink", {{FUSE_UNLINK, ENOENT}});
}
TEST(CrashSitesTest, Rename) {
  ExpectCrashesRecover("rename", {{FUSE_RENAME, ENOENT}});
}
TEST(CrashSitesTest, Mkdir) {
  ExpectCrashesRecover("mkdir", {{FUSE_MKDIR, EEXIST}});
}
TEST(CrashSitesTest, Rmdir) {
  ExpectCrashesRecover(
      "rmdir",
      {{FUSE_RMDIR, ENOTEMPTY}, {FUSE_RMDIR, ENOENT}, {FUSE_RMDIR, ENOTDIR}});
}
TEST(CrashSitesTest, Setattr) { ExpectCrashesRecover("setattr"); }
TEST(CrashSitesTest, Xattr) {
  ExpectCrashesRecover("xattr",
                       {{FUSE_GETXATTR, ENODATA}, {FUSE_REMOVEXATTR, ENODATA}});
}
TEST(CrashSitesTest, Readdir) { ExpectCrashesRecover("readdir"); }
TEST(CrashSitesTest, OpenRelease) { ExpectCrashesRecover("open-release"); }
TEST(CrashSitesTest, Forget) { ExpectCrashesRecover("forget"); }
TEST(CrashSitesTest, MknodSymlink) { ExpectCrashesRecover("mknod-symlink"); }
TEST(CrashSitesTest, Link) {
  ExpectCrashesRecover("link", {{FUSE_LINK, EEXIST}});
}
TEST(CrashSitesTest, Exchange) {
  ExpectCrashesRecover("exchange", {{FUSE_RENAME2, EEXIST}});
}
TEST(CrashSitesTest, IoctlFlags) { ExpectCrashesRecover("ioctl-flags"); }
TEST(CrashSitesTest, Tmpfile) { ExpectCrashesRecover("tmpfile"); }
TEST(CrashSitesTest, WrittenForget) { ExpectCrashesRecover("written-forget"); }
TEST(CrashSitesTest, Relink) { ExpectCrashesRecover("relink"); }
TEST(CrashSitesTest, LinkClosedTmpfile) {
  ExpectCrashesRecover("link-closed-tmpfile");
}
TEST(CrashSitesTest, RemoveXattr) { ExpectCrashesRecover("removexattr"); }
TEST(CrashSitesTest, Sync) { ExpectCrashesRecover("sync"); }
TEST(CrashSitesTest, Shutdown) { ExpectCrashesRecover("shutdown"); }
TEST(CrashSitesTest, CrashedStart) { ExpectCrashesRecover(kCrashedStart); }
TEST(CrashSitesTest, Fallocate) { ExpectCrashesRecover("fallocate"); }
TEST(CrashSitesTest, CopyFileRange) { ExpectCrashesRecover("copy-file-range"); }
TEST(CrashSitesTest, Chown) { ExpectCrashesRecover("chown"); }
TEST(CrashSitesTest, SetattrAll) { ExpectCrashesRecover("setattr-all"); }
TEST(CrashSitesTest, RenameDirs) { ExpectCrashesRecover("rename-dirs"); }
TEST(CrashSitesTest, Readlink) { ExpectCrashesRecover("readlink"); }
TEST(CrashSitesTest, UnlinkedOpen) { ExpectCrashesRecover("unlinked-open"); }
TEST(CrashSitesTest, WriteNoRelease) {
  ExpectCrashesRecover("write-no-release");
}

// The self-checks, each in a build whose phase 1 leaves out a mark
// (skip_mark_unknown.cc: names; skip_mark_attrs_unknown.cc: attributes).
// A phase 1 that marks is all a daemon crash needs, so a recovery that
// forgets nothing passes the plain build (a test below shows it).
// Without the mark only RecoverDirty forgets what the crash left wrong (the
// row is dirty since phase 1): the sweep must pass while recovery works and
// report the crash once the start's dirty table is emptied, which equals a
// recovery that forgets nothing (every kSqlRecover* selects from it).
void ExpectARecoveryThatForgetsNothingReported(std::string_view workload,
                                               std::string_view wrong) {
  CrashResult recovered = SweepCrashes(workload);
  ASSERT_GT(recovered.points, 0);
  EXPECT_THAT(recovered.findings, ::testing::IsEmpty())
      << "the recovery forgets what phase 1 did not mark";

  CrashResult forgetting = SweepCrashes(workload, [](sqlite3::Connection &db) {
    EXPECT_THAT(db.Exec("DELETE FROM dirty"), IsOk());
  });
  EXPECT_THAT(forgetting.findings,
              Contains(AllOf(HasSubstr("crash #"), HasSubstr(wrong))));
}

// //dcfs:dir_cache_fs_crash_sites_fault_test: an unlink's name.
TEST(CrashSitesTest, SweepReportsARecoveryThatForgetsNothing) {
  ExpectARecoveryThatForgetsNothingReported(
      "unlink", "the cache is wrong: dentry 1/\"f1\": present");
}

// //dcfs:dir_cache_fs_crash_sites_attrs_fault_test: a SETATTR's attributes.
TEST(CrashSitesTest, SweepReportsARecoveryThatForgetsNothingOfAnAttribute) {
  // The fault skips the mark, not the request: the SETATTRs still happen.
  CrashIteration().ExpectSetattrRepliesSucceed();
  ExpectARecoveryThatForgetsNothingReported(
      "setattr", "valid attributes the object does not have");
}

// Why the self-checks need fault builds: in the plain build, a phase 1's
// marks alone keep a daemon crash from leaving anything wrong, so a
// recovery that forgets nothing (the start's dirty table emptied) still
// leaves the unlink sweep without a finding.
TEST(CrashSitesTest, ARecoveryThatForgetsNothingIsNotWrongAfterADaemonCrash) {
  CrashResult forgetting = SweepCrashes("unlink", [](sqlite3::Connection &db) {
    EXPECT_THAT(db.Exec("DELETE FROM dirty"), IsOk());
  });
  ASSERT_GT(forgetting.points, 0);
  EXPECT_THAT(forgetting.findings, ::testing::IsEmpty());
}

// The sweep's plumbing: a child given a label its run does not reach at
// an index reports the index and both labels.
TEST(CrashSitesTest, ARunThatTakesAnotherPathIsReportedWithBothLabels) {
  std::vector<std::string> points = CrashIteration().Record("lookup").points;
  ASSERT_GT(points.size(), 3u);
  std::vector<std::string> wrong = points;
  wrong[1] = "a label no run reaches";
  EXPECT_THAT(
      CrashOnce("lookup", wrong, 3, /*traced=*/false),
      Contains(AllOf(HasSubstr("another path at point #1"),
                     HasSubstr("recorded \"a label no run reaches\""),
                     HasSubstr(absl::StrCat("reached \"", points[1], "\"")))));
}

// The sweep's plumbing: a gtest assertion that fails in the child before
// its crash point is reported, though only the child's gtest saw it.
TEST(CrashSitesTest, AChildsFailedAssertionIsReported) {
  std::vector<std::string> points =
      CrashIteration().Record("fails-in-child").points;
  ASSERT_GT(points.size(), 1u);
  EXPECT_THAT(CrashOnce("fails-in-child", points, 1, /*traced=*/false),
              Contains(HasSubstr("a test assertion failed in the child")));
}

// The sweep's plumbing: a write stepped with no transaction open is
// reported by the recording run.
TEST(CrashSitesTest, AWriteOutsideATransactionIsReported) {
  EXPECT_THAT(
      CrashIteration().Record("autocommit-write").autocommit_writes,
      Contains(HasSubstr("UPDATE inodes SET attrs_valid = attrs_valid")));
}

// One crash per mutation kind formal/Trace.tla follows (a create, an
// unlink, a rename in one directory, an attribute change), right after its
// syscall and before its phase 3 commits (the first transaction point
// after the syscall's), recorded as the daemon's recorder records:
// //dcfs:dir_cache_fs_trace_c_test validates the trace through the crash
// and the recovery against the model. The recovery is checked here too.
void ExpectTracedCrashRecovers(std::string_view workload,
                               std::string_view syscall) {
  std::vector<std::string> points = CrashIteration().Record(workload).points;
  std::string before = absl::StrCat("before ", syscall, " ");
  auto call = absl::c_find_if(points, [&](const std::string &p) {
    return absl::StartsWith(p, before);
  });
  auto phase3 = std::find_if(call, points.end(), [](const std::string &p) {
    return absl::StrContains(p, "transaction");
  });
  ASSERT_NE(phase3, points.end()) << "no transaction after " << syscall
                                  << " in " << absl::StrJoin(points, "; ");
  EXPECT_THAT(
      CrashOnce(workload, points, static_cast<int>(phase3 - points.begin()),
                /*traced=*/true),
      ::testing::IsEmpty());
}

TEST(CrashTraceTest, CreateCrashedBeforeItsPhase3) {
  ExpectTracedCrashRecovers("one-create", "openat");
}
TEST(CrashTraceTest, MkdirCrashedBeforeItsPhase3) {
  ExpectTracedCrashRecovers("one-mkdir", "mkdirat");
}
TEST(CrashTraceTest, UnlinkCrashedBeforeItsPhase3) {
  ExpectTracedCrashRecovers("one-unlink", "unlinkat");
}
TEST(CrashTraceTest, RenameCrashedBeforeItsPhase3) {
  ExpectTracedCrashRecovers("one-rename", "renameat2");
}
TEST(CrashTraceTest, ChmodCrashedBeforeItsPhase3) {
  ExpectTracedCrashRecovers("one-chmod", "SetAttrFd");
}
TEST(CrashTraceTest, SetxattrCrashedBeforeItsPhase3) {
  ExpectTracedCrashRecovers("one-setxattr", "ApplyXattrOpOn");
}

// --- Slopes (step 26.4b)
// -------------------------------------------------------
//
// Every operation class, N times in one directory at N = 100 and 1000: the
// SQLite steps, transactions, durable transactions (each a WAL fsync:
// Durability::kSync) and backing syscalls (the wrapped libc calls) of the N
// operations are bounded by a * N + b, a and b today's numbers; a cost that
// grows with the directory, or per operation, exceeds them at N = 1000.

struct Slope {
  int64_t steps = 0;
  int64_t transactions = 0;
  int64_t durable = 0;  // WAL fsyncs
  int64_t backing = 0;  // backing syscalls
};

class SlopeRun : public DirCacheFSTest {
 public:
  void TestBody() override {}

  // The kernel looks the new name of a rename up first; a listing of `parent`
  // answers that.
  void ListForRename(std::string_view op, InodeId parent) {
    if (op != "rename") return;
    EXPECT_THAT(PopulateDirectory(ctx_, parent), IsOk());
  }

  // `extra`, if given, runs after each operation (the self-check's added
  // cost). `op` with the suffix "-sub" is that operation in a subdirectory
  // of the root rather than in the root itself: the root is reached
  // through its mount descriptor, every other directory by its handle.
  Slope Measure(std::string_view op, int n,
                absl::AnyInvocable<void(SlopeRun &)> extra = {}) {
    SetUp();
    constexpr std::string_view kSub = "-sub";
    bool in_sub = op.ends_with(kSub);
    if (in_sub) op.remove_suffix(kSub.size());
    std::string prefix = in_sub ? "sub/" : "";
    if (in_sub) {
      EXPECT_THAT(BackingMkdirat(DirFd::Cwd(), Path("sub"), 0755), IsOk());
    }
    const bool existing = op != "create" && op != "mkdir" && op != "release" &&
                          op != "tmpfile" && op != "close-tmpfile";
    if (existing) {
      for (int i = 0; i < n; ++i) {
        WriteFile(Path(absl::StrCat(prefix, "f", i)));
      }
    }
    Start();
    absl::StatusOr<InodeId> sub =
        in_sub ? Id("sub") : absl::StatusOr<InodeId>(kRootInode);
    EXPECT_THAT(sub, IsOk());
    InodeId parent = sub.value_or(kRootInode);
    std::vector<InodeId> ids;
    std::vector<uint64_t> handles;
    // A release's files are all open first, each with a shared and a write
    // descriptor (no passthrough here); the daemon raises its limit too
    // (dcfs/main.cc:RaiseFileLimit).
    constexpr rlim_t kFiles = 4096;
    OpenFileLimit limit(kFiles);
    ListForRename(op, parent);
    if (existing && op != "cold-lookup") {
      for (int i = 0; i < n; ++i) {
        auto [lookup, entry] = Lookup(parent, absl::StrCat("f", i));
        ids.push_back(static_cast<InodeId>(entry.nodeid));
      }
    }
    if (op == "release" || op == "close-tmpfile") {
      for (int i = 0; i < n; ++i) {
        Created c = op == "release"
                        ? Create(parent, absl::StrCat("f", i), O_WRONLY)
                        : Tmpfile(parent, O_RDWR);
        EXPECT_EQ(c.reply.error, 0) << i;
        ids.push_back(c.id);
        handles.push_back(c.fh);
      }
    }
    counter_.Reset();
    WrappedCalls() = 0;
    for (int i = 0; i < n; ++i) {
      const std::string name = absl::StrCat("f", i);
      auto at = static_cast<size_t>(i);  // in `ids` and `handles`
      if (op == "create") {
        Created c = Create(parent, name, O_WRONLY);
        EXPECT_EQ(c.reply.error, 0) << name;
        Release(c.id, c.fh);
      } else if (op == "mkdir") {
        EXPECT_EQ(Mkdir(parent, name).first.error, 0) << name;
      } else if (op == "unlink") {
        EXPECT_EQ(Unlink(parent, name).error, 0) << name;
      } else if (op == "rename") {
        EXPECT_EQ(Rename(parent, name, parent, absl::StrCat("r", i)).error, 0)
            << name;
      } else if (op == "cold-lookup" || op == "warm-lookup") {
        EXPECT_EQ(Lookup(parent, name).first.error, 0) << name;
      } else if (op == "getattr") {
        EXPECT_EQ(Getattr(ids[at]).first.error, 0) << name;
      } else if (op == "release") {
        EXPECT_EQ(Release(ids[at], handles[at]).error, 0) << name;
      } else if (op == "tmpfile") {
        EXPECT_EQ(Tmpfile(parent, O_RDWR).reply.error, 0) << name;
      } else if (op == "close-tmpfile") {
        // The last release of an unlinked file, then the kernel's FORGET of
        // it: the end of what t_open_tmpfiles holds (generic/530, 531).
        EXPECT_EQ(Release(ids[at], handles[at]).error, 0) << name;
        Forget(ids[at], 1);
      } else if (op == "setattr") {
        auto [lookup, entry] = Lookup(parent, name);
        EXPECT_EQ(Chmod(static_cast<InodeId>(entry.nodeid), 0600).error, 0)
            << name;
      }
      if (extra) extra(*this);
    }
    const CostCounter::Counts &c = counter_.counts();
    const Slope slope{.steps = c.steps,
                      .transactions = c.transactions,
                      .durable = c.durable_transactions,
                      .backing = WrappedCalls()};
    TearDown();
    absl::PrintF(
        "SLOPE %s%s n=%d steps=%d transactions=%d durable=%d backing=%d\n", op,
        in_sub ? "-sub" : "", n, slope.steps, slope.transactions, slope.durable,
        slope.backing);
    return slope;
  }

  // Two more statement steps: a row and the end (the self-check's
  // regression).
  void ExtraStep() { ASSERT_THAT(db_.Exec("SELECT 1"), IsOk()); }
};

// The sizes a class runs at: up to kSlopeSizes, the unused ones 0.
constexpr size_t kSlopeSizes = 3;
constexpr int kSlopeSmall = 100;
constexpr int kSlopeLarge = 1000;
constexpr std::array<int, kSlopeSizes> kTmpfileSizes = {
    kSlopeSmall, 2 * kSlopeSmall, 2 * 2 * kSlopeSmall};

// The bounds: a per operation and b per run, for steps, transactions, WAL
// fsyncs and backing syscalls; today's numbers exactly (the counts are
// deterministic). Raising one is a deliberate edit whose commit says why.
// The transactions per operation are not given here but read from
// dcfs/transaction_counts.txt (transaction_cases), which TransactionCountTest
// pins per request: one number, in one place.
//
// The fsyncs: an unlink, a rename and a setattr each cost one WAL fsync,
// every time, in one directory: the phase 1 of an inode that is not yet
// durably dirty is durable, and each of those names a new one (an unlink or
// a rename, the object it removes or moves; a setattr, its inode). Only the
// directory's own dirty row is durable once per sync interval (mkdir: one
// fsync for N). Since step 23.11 a create (O_WRONLY, as creat(2) and every
// shell redirection open) is one too: its new row is born dirty (its
// phase 3 inserts the row and its mark in one transaction), so its
// writable open's phase 1 (BeginWriting) needs no fsync; before, each
// create cost one (100 creates: 101 WAL fsyncs, now 1). That phase 1 also
// skips its insert into the dirty table and the synced commit's two
// PRAGMA synchronous statements: 3 steps fewer per create (82 before).
// And the create's reply entry, a read of a file open for writing, records
// nothing (formal/dcfs_atime.tla, "Writable opens"): one transaction and
// 10 steps fewer per create (74 and 4 before).
//
// The "-sub" rows are the same operations in a subdirectory of the root,
// whose row is reached by its handle (the root through its mount
// descriptor): most of a real tree's operations. "release", "warm-lookup"
// and "getattr" pin the requests the cache answers, or settles, with the
// fewest statements: one statement for a getattr, two for a cached lookup.
// A request reads a row once and passes it on: its attributes and handle in
// one statement (GetAttrAndHandle). No row or handle says which filesystem
// it is of (one per database), so nothing reads that back.
//
// The steps of a cold lookup's listing: one more per listing since step
// 23.11 (b 16 to 17), the read of the directory's mutation mark that
// decides whether the rows it inserts are born dirty (once per transaction,
// at its first insert); under a clean directory (as here) nothing else.
// And one fewer again (b 16) since the root's source device is read once
// at startup, not by each open of the root.
//
// Row F1513, a mutation's phase 3 in one transaction: its records one
// transaction's statements, their BEGIN and COMMIT once, and each record a
// savepoint of its own only where its cache function already was one:
// create 76 to 74, mkdir 46 to 44, rename 55 to 51, setattr 32 to 30 (and
// the same in a subdirectory); unlink stays 35.
//
// Row F1630 (unknown on read): a writable open's phase 1 (BeginWrites)
// forgets the copy a read-only hold keeps in the file's held_inodes row,
// one UPDATE more (formal/dcfs_atime.tla, FOpenW): create 57 to 58, and
// 58 to 59 in a subdirectory. The last writer's release ends its hold
// (FileHolds::Reconcile), reading whether it has a held_inodes row:
// one SELECT more per release, so release 7 to 8, create 58 to 59 and 59
// to 60.
//
// Row F3014 (a written file's written hold): nothing records a written
// file's security.capability while a mapping may punch a hole in it
// (MayBePunched), so the last writer's release no longer reads it back
// (a getxattr) and records it (a transaction of six steps): release 8 to
// 2 steps and 2 to 1 backing syscall, create 59 to 53 and 14 to 13, and
// 60 to 54 and 16 to 15 in a subdirectory. Then (russ, 2026-12-22: "we
// should be optimizing on minimizing spinups") the last release of a
// written file reads its whole xattr set (one listxattr for the harness's
// file, which has none) and records it (FillXattrs: BEGIN, SAVEPOINT,
// RequireInode's SELECT, the DELETE of its xattrs, the UPDATE that marks
// the set complete, RELEASE, COMMIT: seven steps), so that no xattr
// request after it reads the backing: release 2 to 9 steps and 1 to 2
// backing syscalls, create 53 to 60 and 13 to 14, and 54 to 61 and 15 to
// 16 in a subdirectory (main's six-step record of the capability alone
// was 8 and 2, 59 and 14, 60 and 16). The read is made once (review F1):
// each last release first asks whether the set is recorded whole
// (XattrsRecordedWhole, one SELECT); the harness's writer's is not (its
// writable open forgot the capability), so it reads: release 9 to 10,
// create 60 to 61 and 61 to 62.
//
// Row F1628 (a row does not say which filesystem it is of): an insert no
// longer asks whether its filesystem is known, nor a listing which one its
// directory is on, one SELECT each: create 61 to 60, mkdir 44 to 43, a
// listing 20 n + 16 to 19 n + 15 (and the same in a subdirectory).
//
// Row F3082 (a rename's phase 1 marks what its plan changes, each once): a
// rename in one directory marks that directory once, a savepoint, an UPDATE and
// its release fewer: rename 50 to 47, and 53 to 50 in a subdirectory.
//
// Row F3078 (a phase 1 marks its objects with no savepoint of each one's own,
// two steps): create 60 to 58, mkdir 43 to 41, unlink 35 to 31, rename 47 to
// 43 (and the same in a subdirectory).
//
// Row F3120 (a lookup reads its one name, and lists nothing): the first
// look-ups of n names are n probes with a transaction each, not one listing: 19
// n + 15 steps to 22 n, one transaction to n, 5 n + 2 backing syscalls to 7 n.
struct SlopeBound {
  const char *op;
  int64_t steps_a, steps_b;
  // The transactions per operation are the counts file's, summed over these
  // cases ('+' between them; none: 0): what one operation of this class
  // sends (TransactionCountTest pins each).
  std::string_view transaction_cases;
  int64_t transactions_b;
  int64_t durable_a, durable_b;
  int64_t backing_a, backing_b;
  // The N the class runs at (kSlopeSizes of them, the unused ones 0).
  std::array<int, kSlopeSizes> sizes = {kSlopeSmall, kSlopeLarge, 0};
};
constexpr SlopeBound kSlopeBounds[] = {
    {.op = "create",
     .steps_a = 58,
     .steps_b = 3,
     .transaction_cases = "create+release-after-writing",
     .transactions_b = 0,
     .durable_a = 0,
     .durable_b = 1,
     .backing_a = 15,
     .backing_b = 64},
    {.op = "mkdir",
     .steps_a = 41,
     .steps_b = 3,
     .transaction_cases = "mkdir",
     .transactions_b = 0,
     .durable_a = 0,
     .durable_b = 1,
     .backing_a = 8,
     .backing_b = 0},
    {.op = "unlink",
     .steps_a = 31,
     .steps_b = 0,
     .transaction_cases = "unlink",
     .transactions_b = 0,
     .durable_a = 1,
     .durable_b = 0,
     .backing_a = 8,
     .backing_b = 0},
    {.op = "rename",
     .steps_a = 43,
     .steps_b = 0,
     .transaction_cases = "rename",
     .transactions_b = 0,
     .durable_a = 1,
     .durable_b = 0,
     .backing_a = 9,
     .backing_b = 0},
    {.op = "cold-lookup",
     .steps_a = 22,
     .steps_b = 0,
     .transaction_cases = "lookup-cold",
     .transactions_b = 0,
     .durable_a = 0,
     .durable_b = 0,
     .backing_a = 7,
     .backing_b = 0},
    {.op = "setattr",
     .steps_a = 30,
     .steps_b = 0,
     .transaction_cases = "lookup-warm+setattr-mode",
     .transactions_b = 0,
     .durable_a = 1,
     .durable_b = 0,
     .backing_a = 13,
     .backing_b = 0},
    {.op = "create-sub",
     .steps_a = 59,
     .steps_b = 3,
     .transaction_cases = "create+release-after-writing",
     .transactions_b = 0,
     .durable_a = 0,
     .durable_b = 1,
     .backing_a = 18,
     .backing_b = 64},
    {.op = "mkdir-sub",
     .steps_a = 42,
     .steps_b = 3,
     .transaction_cases = "mkdir",
     .transactions_b = 0,
     .durable_a = 0,
     .durable_b = 1,
     .backing_a = 11,
     .backing_b = 0},
    {.op = "unlink-sub",
     .steps_a = 33,
     .steps_b = 0,
     .transaction_cases = "unlink",
     .transactions_b = 0,
     .durable_a = 1,
     .durable_b = 0,
     .backing_a = 13,
     .backing_b = 0},
    {.op = "rename-sub",
     .steps_a = 46,
     .steps_b = 0,
     .transaction_cases = "rename",
     .transactions_b = 0,
     .durable_a = 1,
     .durable_b = 0,
     .backing_a = 17,
     .backing_b = 0},
    {.op = "setattr-sub",
     .steps_a = 30,
     .steps_b = 0,
     .transaction_cases = "lookup-warm+setattr-mode",
     .transactions_b = 0,
     .durable_a = 1,
     .durable_b = 0,
     .backing_a = 13,
     .backing_b = 0},
    {.op = "release",
     .steps_a = 10,
     .steps_b = 0,
     .transaction_cases = "release-after-writing",
     .transactions_b = 0,
     .durable_a = 0,
     .durable_b = 0,
     .backing_a = 2,
     .backing_b = 64},
    {.op = "release-sub",
     .steps_a = 10,
     .steps_b = 0,
     .transaction_cases = "release-after-writing",
     .transactions_b = 0,
     .durable_a = 0,
     .durable_b = 0,
     .backing_a = 2,
     .backing_b = 64},
    // Row F3070: what generic/530 and 531 hold, 100, 200 and 400 unlinked
    // files: a cost per file that grows with the files held would show.
    {.op = "tmpfile",
     .steps_a = 35,
     .steps_b = 0,
     .transaction_cases = "tmpfile",
     .transactions_b = 0,
     .durable_a = 1,
     .durable_b = 0,
     .backing_a = 8,
     .backing_b = 0,
     .sizes = kTmpfileSizes},
    {.op = "close-tmpfile",
     .steps_a = 7,
     .steps_b = 0,
     .transaction_cases = "release-of-an-unlinked-file+forget",
     .transactions_b = 0,
     .durable_a = 0,
     .durable_b = 0,
     .backing_a = 1,
     .backing_b = 0,
     .sizes = kTmpfileSizes},
    {.op = "warm-lookup",
     .steps_a = 2,
     .steps_b = 0,
     .transaction_cases = "lookup-warm",
     .transactions_b = 0,
     .durable_a = 0,
     .durable_b = 0,
     .backing_a = 0,
     .backing_b = 0},
    {.op = "getattr",
     .steps_a = 1,
     .steps_b = 0,
     .transaction_cases = "getattr",
     .transactions_b = 0,
     .durable_a = 0,
     .durable_b = 0,
     .backing_a = 0,
     .backing_b = 0},
};

absl::StatusOr<
    absl::btree_map<std::string, std::pair<int64_t, int64_t>, std::less<>>>
ReadTransactionCounts();

// The transactions one operation of `bound`'s class begins: the counts
// file's, summed over bound.transaction_cases (an unknown case is a
// failure).
int64_t TransactionsPerOperation(const SlopeBound &bound) {
  absl::StatusOr<
      absl::btree_map<std::string, std::pair<int64_t, int64_t>, std::less<>>>
      counts = ReadTransactionCounts();
  if (!counts.ok()) {
    ADD_FAILURE() << "transaction_counts.txt: " << counts.status();
    return 0;
  }
  int64_t sum = 0;
  for (std::string_view name :
       absl::StrSplit(bound.transaction_cases, '+', absl::SkipEmpty())) {
    auto it = counts->find(name);
    if (it == counts->end()) {
      ADD_FAILURE() << bound.op << ": no case " << name
                    << " in transaction_counts.txt";
      continue;
    }
    sum += it->second.first;
  }
  return sum;
}

// Whether `s`, `bound.op` at N = `n`, is within its bounds (each count
// failing is reported).
bool WithinBounds(const SlopeBound &bound, int64_t n, const Slope &s) {
  bool within = true;
  auto check = [&](const char *what, int64_t count, int64_t a, int64_t b) {
    if (count <= a * n + b) return;
    within = false;
    ADD_FAILURE() << bound.op << " n=" << n << ": " << what << " " << count
                  << " > " << a << " * n + " << b;
  };
  check("steps", s.steps, bound.steps_a, bound.steps_b);
  check("transactions", s.transactions, TransactionsPerOperation(bound),
        bound.transactions_b);
  check("WAL fsyncs", s.durable, bound.durable_a, bound.durable_b);
  check("backing syscalls", s.backing, bound.backing_a, bound.backing_b);
  return within;
}

// One case per operation class, so that the target's shards run the
// classes side by side: each class costs tens of seconds in an emulated
// guest, and all fifteen in one case took ten minutes.
class SlopeClassTest : public testing::TestWithParam<SlopeBound> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(SlopeClassTest, IsBoundedByANPlusB) {
  const SlopeBound &bound = GetParam();
  for (int n : bound.sizes) {
    if (n == 0) continue;
    SlopeRun run;
    WithinBounds(bound, n, run.Measure(bound.op, n));
  }
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(Classes, SlopeClassTest,
                         testing::ValuesIn(kSlopeBounds),
                         [](const testing::TestParamInfo<SlopeBound> &bound) {
                           std::string name(bound.param.op);
                           absl::c_replace(name, '-', '_');
                           return name;
                         });

// The bounds' self-check: two more statement steps per create (a
// regression's cost) is caught.
TEST(SlopeTest, AnExtraCostPerOperationIsCaught) {
  SlopeRun run;
  const Slope s =
      run.Measure("create", 100, [](SlopeRun &r) { r.ExtraStep(); });
  bool within = true;
  EXPECT_NONFATAL_FAILURE(within = WithinBounds(kSlopeBounds[0], 100, s),
                          "create n=100: steps 6003 > 58 * n + 3");
  EXPECT_FALSE(within);
}

// --- Transactions per request -------------------------------------------
//
// The ratchet russ asked for (2026-12-13: "make sure there's a ratchet that
// prevents more transactions being added"): every request dcfs serves (a
// type of fuse_wire's RequestBody), in each case that takes a path of its
// own, begins exactly the transactions and makes exactly the
// commits dcfs/transaction_counts.txt gives the case. Its transactions are
// the outermost sqlite3::Connection::Transaction calls (CostCounter's
// count), each a BEGIN IMMEDIATE and a COMMIT or ROLLBACK. Its commits are
// those of every write transaction, counted through sqlite3_commit_hook,
// which SQLite calls at each (sqlite3.c:vdbeCommit, SQLite 3.53.4): a BEGIN
// IMMEDIATE's, and a write statement's run outside any transaction, which
// commits on its own and which the first count does not see. The numbers
// live in that file, not here, so that the weakens check can take a
// commit that raises one or drops a case for a weakened test
// (tools/weakens_lists.cc:CountFindings); lowering one is free. Each case runs
// in a fresh fixture, and only its last request is counted.

// What one case measured.
struct MeasuredCount {
  int64_t transactions = 0;
  int64_t commits = 0;
  int measured = 0;  // how many times the case called Measured: once
};

class TransactionRun;

// A case: its line in dcfs/transaction_counts.txt, the request it measures
// (its type's index in RequestBody), and what it does.
struct TransactionCase {
  std::string_view name;
  size_t request;
  void (*run)(TransactionRun &r);
};

class TransactionRun : public DirCacheFSTest {
 public:
  // `c` in a fresh fixture: its setup, then its measured request.
  MeasuredCount Count(const TransactionCase &c) {
    SetUp();
    StopTheClockLater();
    count_ = {};
    c.run(*this);
    TearDown();
    return count_;
  }

  // Every case, in the order of the groups below.
  static std::span<const TransactionCase> Cases();

 private:
  static std::span<const TransactionCase> AttributeAndLifetimeCases();
  static std::span<const TransactionCase> NameCases();
  static std::span<const TransactionCase> OpenFileCases();
  static std::span<const TransactionCase> XattrIoctlAndCreateCases();

  void TestBody() override {}

  // Runs `request` with the counters zeroed, keeps what it cost, and
  // returns what it returns.
  template <typename Request>
  auto Measured(Request request) {
    counter_.Reset();
    commits_ = 0;
    sqlite3_commit_hook(
        HarnessDb(),
        [](void *commits) {
          ++*static_cast<int64_t *>(commits);
          return 0;  // the commit goes ahead
        },
        &commits_);
    absl::Cleanup measured = [this] {
      sqlite3_commit_hook(HarnessDb(), nullptr, nullptr);
      count_.transactions = counter_.counts().transactions;
      count_.commits = commits_;
      ++count_.measured;
    };
    return request();
  }

  // The nodeid a LOOKUP of `name` in `parent` gives, as the kernel takes it
  // before any request on the object.
  InodeId Looked(InodeId parent, std::string_view name) {
    auto [reply, entry] = Lookup(parent, name);
    EXPECT_EQ(reply.error, 0) << name;
    return static_cast<InodeId>(entry.nodeid);
  }

  // The same of a name that is not there, as before a rename to it.
  void LookedForInVain(InodeId parent, std::string_view name) {
    EXPECT_EQ(Lookup(parent, name).second.nodeid, 0u) << name;
  }

  // `f` written through a writable open and released, then changed behind
  // dcfs's back (the stores of a shared mapping after the close): its last
  // FORGET reconciles it (DirCacheFS::ReconcileWritten); a DESTROY keeps
  // its written hold and reads nothing (DirCacheFS::Destroy).
  void WrittenThenStored(InodeId f, const std::string &rel) {
    auto [open, fh] = Open(f, O_RDWR);
    EXPECT_EQ(open.error, 0);
    EXPECT_EQ(Release(f, fh).error, 0);
    AppendToFile(Path(rel), "stored");
  }

  // A SETATTR of `f`'s size to 0, as truncate(2) sends it.
  Reply Truncate(InodeId f) {
    struct fuse_setattr_in in = {};
    in.valid = FATTR_SIZE;
    std::string body;
    AppendBytes(body, in);
    return Send(FUSE_SETATTR, static_cast<uint64_t>(f), body);
  }

  // A SETXATTR of `name` with XATTR_CREATE, which the backing refuses for a
  // name `f` has: phase 1 has made the name unknown, and it stays so.
  void FailedCreateOfXattr(InodeId f, std::string_view name) {
    struct fuse_setxattr_in in = {};
    in.size = 1;
    in.flags = XATTR_CREATE;
    std::string body(reinterpret_cast<const char *>(&in),
                     FUSE_COMPAT_SETXATTR_IN_SIZE);
    body.append(name);
    body.push_back('\0');
    body.append("1");
    EXPECT_EQ(Send(FUSE_SETXATTR, static_cast<uint64_t>(f), body).error,
              -EEXIST);
  }

  // A READ of the open `fh` of `f`.
  Reply ReadOf(InodeId f, uint64_t fh) {
    // chosen: more than any case's file holds.
    constexpr uint32_t kReadSize = 4096;
    struct fuse_read_in in = {};
    in.fh = fh;
    in.size = kReadSize;
    std::string body;
    AppendBytes(body, in);
    return Send(FUSE_READ, static_cast<uint64_t>(f), body);
  }

  // Gives the backing file at `rel` the xattr user.a, behind dcfs's back.
  void XattrOnBacking(const std::string &rel) {
    uint8_t value[] = {'1'};
    ASSERT_THAT(BackingSetxattr(Path(rel), "user.a", value, 0), IsOk());
  }

  // A RELEASEDIR of a handle OPENDIR gave (dcfs keeps none: 0).
  Reply Releasedir(InodeId d) {
    struct fuse_release_in in = {};
    std::string body;
    AppendBytes(body, in);
    return Send(FUSE_RELEASEDIR, static_cast<uint64_t>(d), body);
  }

  // The ioctl `get`'s answer about `f`, as the bytes `set` takes back.
  std::string Got(InodeId f, unsigned int get, size_t size) {
    Reply reply = Ioctl(f, get, "", static_cast<uint32_t>(size));
    EXPECT_EQ(reply.error, 0);
    return reply.payload.size() < sizeof(struct fuse_ioctl_out)
               ? std::string(size, '\0')
               : reply.payload.substr(sizeof(struct fuse_ioctl_out));
  }

  MeasuredCount count_;
  int64_t commits_ = 0;  // what the commit hook counts
};

// The requests that change no name: the start and end of a session, lookups,
// forgets, getattr, setattr and readlink.
std::span<const TransactionCase> TransactionRun::AttributeAndLifetimeCases() {
  static const TransactionCase kCases[] = {
      {.name = "init",
       .request = RequestIndex<InitRequest>(),
       .run =
           [](TransactionRun &r) {
             r.Start();
             // A second session's, served by a DirCacheFS of its own over the
             // same cache: Start's INIT comes with the start's transactions.
             MountFds mounts;
             Context ctx{.db = r.db_, .mounts = mounts, .rng = r.bitgen_};
             DirCacheFS other(ctx, r.options_, absl::InfinitePast());
             TestSession *se = r.NewSession(&other);
             ASSERT_NE(se, nullptr);
             struct fuse_init_in in = {};
             in.major = FUSE_KERNEL_VERSION;
             in.minor = FUSE_KERNEL_MINOR_VERSION;
             // What DirCacheFS::Init requires.
             in.flags =
                 FUSE_POSIX_ACL | FUSE_DONT_MASK | FUSE_HANDLE_KILLPRIV_V2;
             std::string body;
             AppendBytes(body, in);
             r.Measured(
                 [&] { EXPECT_EQ(r.SendOn(se, FUSE_INIT, 0, body).error, 0); });
             EndSession(se);
           }},
      {.name = "destroy",
       .request = RequestIndex<DestroyRequest>(),
       .run =
           [](TransactionRun &r) {
             r.Start();
             r.Measured(
                 [&] { EXPECT_EQ(r.Send(FUSE_DESTROY, 0, "").error, 0); });
           }},
      {.name = "destroy-reconciles-written",
       .request = RequestIndex<DestroyRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             r.WrittenThenStored(r.Looked(kRootInode, "f"), "f");
             r.Measured(
                 [&] { EXPECT_EQ(r.Send(FUSE_DESTROY, 0, "").error, 0); });
           }},
      {.name = "lookup-cold",
       .request = RequestIndex<LookupRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             r.Measured([&] { r.Looked(kRootInode, "f"); });
           }},
      {.name = "lookup-warm",
       .request = RequestIndex<LookupRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             r.Looked(kRootInode, "f");
             r.Measured([&] { r.Looked(kRootInode, "f"); });
           }},
      {.name = "forget",
       .request = RequestIndex<ForgetRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             r.Measured([&] { r.Forget(f, 1); });
           }},
      {.name = "forget-reconciles-written",
       .request = RequestIndex<ForgetRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             r.WrittenThenStored(f, "f");
             r.Measured([&] { r.Forget(f, 1); });
           }},
      {.name = "batch-forget",
       .request = RequestIndex<BatchForgetRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             r.Measured([&] { r.BatchForget({{f, 1}}); });
           }},
      {.name = "batch-forget-reconciles-written",
       .request = RequestIndex<BatchForgetRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             r.WrittenThenStored(f, "f");
             r.Measured([&] { r.BatchForget({{f, 1}}); });
           }},
      {.name = "getattr",
       .request = RequestIndex<GetattrRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             r.Measured([&] { EXPECT_EQ(r.Getattr(f).first.error, 0); });
           }},
      {.name = "getattr-open-for-writing",
       .request = RequestIndex<GetattrRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Open(f, O_RDWR);
             EXPECT_EQ(open.error, 0);
             r.Measured([&] { EXPECT_EQ(r.Getattr(f).first.error, 0); });
             EXPECT_EQ(r.Release(f, fh).error, 0);
           }},
      {.name = "setattr-mode",
       .request = RequestIndex<SetattrRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             r.Measured([&] { EXPECT_EQ(r.Chmod(f, 0600).error, 0); });
           }},
      {.name = "setattr-size",
       .request = RequestIndex<SetattrRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"), "data");
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             r.Measured([&] { EXPECT_EQ(r.Truncate(f).error, 0); });
           }},
      {.name = "setattr-atime",
       .request = RequestIndex<SetattrRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             r.Measured([&] {
               EXPECT_EQ(r.SetAtime(f, absl::FromUnixSeconds(1000000)).error,
                         0);
             });
           }},
      {.name = "readlink-cold",
       .request = RequestIndex<ReadlinkRequest>(),
       .run =
           [](TransactionRun &r) {
             ASSERT_THAT(BackingSymlinkat("target", DirFd::Cwd(), r.Path("s")),
                         IsOk());
             r.Start();
             InodeId s = r.Looked(kRootInode, "s");
             r.Measured([&] {
               EXPECT_EQ(
                   r.Send(FUSE_READLINK, static_cast<uint64_t>(s), "").error,
                   0);
             });
           }},
      {.name = "readlink-cached",
       .request = RequestIndex<ReadlinkRequest>(),
       .run =
           [](TransactionRun &r) {
             ASSERT_THAT(BackingSymlinkat("target", DirFd::Cwd(), r.Path("s")),
                         IsOk());
             r.Start();
             InodeId s = r.Looked(kRootInode, "s");
             EXPECT_EQ(
                 r.Send(FUSE_READLINK, static_cast<uint64_t>(s), "").error, 0);
             r.Measured([&] {
               EXPECT_EQ(
                   r.Send(FUSE_READLINK, static_cast<uint64_t>(s), "").error,
                   0);
             });
           }},
  };
  return kCases;
}

// The requests that change a name.
std::span<const TransactionCase> TransactionRun::NameCases() {
  static const TransactionCase kCases[] = {
      {.name = "mknod",
       .request = RequestIndex<MknodRequest>(),
       .run =
           [](TransactionRun &r) {
             r.Start();
             r.Measured([&] {
               EXPECT_EQ(r.Send(FUSE_MKNOD, kRootInode, MknodBody("p")).error,
                         0);
             });
           }},
      {.name = "mkdir",
       .request = RequestIndex<MkdirRequest>(),
       .run =
           [](TransactionRun &r) {
             r.Start();
             r.Measured(
                 [&] { EXPECT_EQ(r.Mkdir(kRootInode, "d").first.error, 0); });
           }},
      {.name = "unlink",
       .request = RequestIndex<UnlinkRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             r.Looked(kRootInode, "f");
             r.Measured([&] { EXPECT_EQ(r.Unlink(kRootInode, "f").error, 0); });
           }},
      {.name = "unlink-open",
       .request = RequestIndex<UnlinkRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Open(f, O_RDONLY);
             EXPECT_EQ(open.error, 0);
             r.Measured([&] { EXPECT_EQ(r.Unlink(kRootInode, "f").error, 0); });
             EXPECT_EQ(r.Release(f, fh).error, 0);
           }},
      {.name = "unlink-with-another-link",
       .request = RequestIndex<UnlinkRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             ASSERT_THAT(BackingLinkat(DirFd::Cwd(), r.Path("f"), DirFd::Cwd(),
                                       r.Path("g"), 0),
                         IsOk());
             r.Start();
             r.Looked(kRootInode, "f");
             r.Measured([&] { EXPECT_EQ(r.Unlink(kRootInode, "f").error, 0); });
           }},
      {.name = "rmdir",
       .request = RequestIndex<RmdirRequest>(),
       .run =
           [](TransactionRun &r) {
             ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), r.Path("d"), 0755),
                         IsOk());
             r.Start();
             r.Looked(kRootInode, "d");
             r.Measured([&] {
               EXPECT_EQ(r.Send(FUSE_RMDIR, kRootInode, NameBody("d")).error,
                         0);
             });
           }},
      {.name = "symlink",
       .request = RequestIndex<SymlinkRequest>(),
       .run =
           [](TransactionRun &r) {
             r.Start();
             r.Measured([&] {
               EXPECT_EQ(r.Send(FUSE_SYMLINK, kRootInode,
                                NameBody("s") + NameBody("target"))
                             .error,
                         0);
             });
           }},
      {.name = "rename",
       .request = RequestIndex<RenameRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             r.Looked(kRootInode, "f");
             r.LookedForInVain(kRootInode, "g");
             r.Measured([&] {
               EXPECT_EQ(r.Rename(kRootInode, "f", kRootInode, "g").error, 0);
             });
           }},
      {.name = "rename-over-a-file",
       .request = RequestIndex<RenameRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             WriteFile(r.Path("g"));
             r.Start();
             r.Looked(kRootInode, "f");
             r.Looked(kRootInode, "g");
             r.Measured([&] {
               EXPECT_EQ(r.Rename(kRootInode, "f", kRootInode, "g").error, 0);
             });
           }},
      {.name = "rename-into-another-directory",
       .request = RequestIndex<RenameRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), r.Path("d"), 0755),
                         IsOk());
             r.Start();
             r.Looked(kRootInode, "f");
             InodeId d = r.Looked(kRootInode, "d");
             r.Measured([&] {
               EXPECT_EQ(r.Rename(kRootInode, "f", d, "f").error, 0);
             });
           }},
      {.name = "rename-exchange",
       .request = RequestIndex<RenameRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             WriteFile(r.Path("g"));
             r.Start();
             r.Looked(kRootInode, "f");
             r.Looked(kRootInode, "g");
             r.Measured([&] {
               EXPECT_EQ(
                   r.Rename2(kRootInode, "f", kRootInode, "g", RENAME_EXCHANGE)
                       .error,
                   0);
             });
           }},
      {.name = "rename-whiteout",
       .request = RequestIndex<RenameRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             r.Looked(kRootInode, "f");
             r.LookedForInVain(kRootInode, "g");
             r.Measured([&] {
               EXPECT_EQ(
                   r.Rename2(kRootInode, "f", kRootInode, "g", RENAME_WHITEOUT)
                       .error,
                   0);
             });
           }},
      {.name = "link",
       .request = RequestIndex<LinkRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             r.Measured(
                 [&] { EXPECT_EQ(r.Link(f, kRootInode, "g").error, 0); });
           }},
      {.name = "link-of-an-unnamed-tmpfile",
       .request = RequestIndex<LinkRequest>(),
       .run =
           [](TransactionRun &r) {
             r.Start();
             Created tmp = r.Tmpfile(kRootInode, O_RDWR);
             EXPECT_EQ(tmp.reply.error, 0);
             r.Measured(
                 [&] { EXPECT_EQ(r.Link(tmp.id, kRootInode, "g").error, 0); });
             EXPECT_EQ(r.Release(tmp.id, tmp.fh).error, 0);
           }},
  };
  return kCases;
}

// The requests on open files and directories.
std::span<const TransactionCase> TransactionRun::OpenFileCases() {
  static const TransactionCase kCases[] = {
      {.name = "open-for-reading",
       .request = RequestIndex<OpenRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Measured([&] { return r.Open(f, O_RDONLY); });
             EXPECT_EQ(open.error, 0);
             EXPECT_EQ(r.Release(f, fh).error, 0);
           }},
      {.name = "open-for-writing",
       .request = RequestIndex<OpenRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Measured([&] { return r.Open(f, O_WRONLY); });
             EXPECT_EQ(open.error, 0);
             EXPECT_EQ(r.Release(f, fh).error, 0);
           }},
      {.name = "read",
       .request = RequestIndex<ReadRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"), "data");
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Open(f, O_RDONLY);
             EXPECT_EQ(open.error, 0);
             r.Measured([&] { EXPECT_EQ(r.ReadOf(f, fh).error, 0); });
             EXPECT_EQ(r.Release(f, fh).error, 0);
           }},
      {.name = "write",
       .request = RequestIndex<WriteRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Open(f, O_RDWR);
             EXPECT_EQ(open.error, 0);
             r.Measured([&] { EXPECT_EQ(r.Write(f, fh, "data", 0).error, 0); });
             EXPECT_EQ(r.Release(f, fh).error, 0);
           }},
      {.name = "flush-after-reading",
       .request = RequestIndex<FlushRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"), "data");
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Open(f, O_RDONLY);
             EXPECT_EQ(open.error, 0);
             EXPECT_EQ(r.ReadOf(f, fh).error, 0);
             r.Measured([&] { EXPECT_EQ(r.Flush(f, fh).error, 0); });
             EXPECT_EQ(r.Release(f, fh).error, 0);
           }},
      {.name = "flush-after-writing",
       .request = RequestIndex<FlushRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Open(f, O_RDWR);
             EXPECT_EQ(open.error, 0);
             EXPECT_EQ(r.Write(f, fh, "data", 0).error, 0);
             r.Measured([&] { EXPECT_EQ(r.Flush(f, fh).error, 0); });
             EXPECT_EQ(r.Release(f, fh).error, 0);
           }},
      {.name = "release-after-reading",
       .request = RequestIndex<ReleaseRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"), "data");
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Open(f, O_RDONLY);
             EXPECT_EQ(open.error, 0);
             EXPECT_EQ(r.ReadOf(f, fh).error, 0);
             r.Measured([&] { EXPECT_EQ(r.Release(f, fh).error, 0); });
           }},
      {.name = "release-after-writing",
       .request = RequestIndex<ReleaseRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Open(f, O_RDWR);
             EXPECT_EQ(open.error, 0);
             EXPECT_EQ(r.Write(f, fh, "data", 0).error, 0);
             r.Measured([&] { EXPECT_EQ(r.Release(f, fh).error, 0); });
           }},
      {.name = "release-of-an-unlinked-file",
       .request = RequestIndex<ReleaseRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Open(f, O_RDWR);
             EXPECT_EQ(open.error, 0);
             EXPECT_EQ(r.Unlink(kRootInode, "f").error, 0);
             r.Measured([&] { EXPECT_EQ(r.Release(f, fh).error, 0); });
           }},
      {.name = "fsync",
       .request = RequestIndex<FsyncRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Open(f, O_RDWR);
             EXPECT_EQ(open.error, 0);
             EXPECT_EQ(r.Write(f, fh, "data", 0).error, 0);
             r.Measured([&] { EXPECT_EQ(r.Fsync(f, fh).error, 0); });
             EXPECT_EQ(r.Release(f, fh).error, 0);
           }},
      {.name = "opendir",
       .request = RequestIndex<OpendirRequest>(),
       .run =
           [](TransactionRun &r) {
             ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), r.Path("d"), 0755),
                         IsOk());
             r.Start();
             InodeId d = r.Looked(kRootInode, "d");
             r.Measured([&] { EXPECT_EQ(r.Opendir(d).error, 0); });
           }},
      {.name = "readdir-cold",
       .request = RequestIndex<ReaddirRequest>(),
       .run =
           [](TransactionRun &r) {
             ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), r.Path("d"), 0755),
                         IsOk());
             WriteFile(r.Path("d/f"));
             r.Start();
             InodeId d = r.Looked(kRootInode, "d");
             r.Measured(
                 [&] { EXPECT_THAT(r.List(d, /*plus=*/false), IsOk()); });
           }},
      {.name = "readdir-warm",
       .request = RequestIndex<ReaddirRequest>(),
       .run =
           [](TransactionRun &r) {
             ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), r.Path("d"), 0755),
                         IsOk());
             WriteFile(r.Path("d/f"));
             r.Start();
             InodeId d = r.Looked(kRootInode, "d");
             EXPECT_THAT(r.List(d, /*plus=*/false), IsOk());
             r.Measured(
                 [&] { EXPECT_THAT(r.List(d, /*plus=*/false), IsOk()); });
           }},
      {.name = "readdirplus-cold",
       .request = RequestIndex<ReaddirplusRequest>(),
       .run =
           [](TransactionRun &r) {
             ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), r.Path("d"), 0755),
                         IsOk());
             WriteFile(r.Path("d/f"));
             r.Start();
             InodeId d = r.Looked(kRootInode, "d");
             r.Measured([&] { EXPECT_THAT(r.List(d, /*plus=*/true), IsOk()); });
           }},
      {.name = "readdirplus-warm",
       .request = RequestIndex<ReaddirplusRequest>(),
       .run =
           [](TransactionRun &r) {
             ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), r.Path("d"), 0755),
                         IsOk());
             WriteFile(r.Path("d/f"));
             r.Start();
             InodeId d = r.Looked(kRootInode, "d");
             EXPECT_THAT(r.List(d, /*plus=*/true), IsOk());
             r.Measured([&] { EXPECT_THAT(r.List(d, /*plus=*/true), IsOk()); });
           }},
      {.name = "releasedir",
       .request = RequestIndex<ReleasedirRequest>(),
       .run =
           [](TransactionRun &r) {
             ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), r.Path("d"), 0755),
                         IsOk());
             r.Start();
             InodeId d = r.Looked(kRootInode, "d");
             EXPECT_EQ(r.Opendir(d).error, 0);
             r.Measured([&] { EXPECT_EQ(r.Releasedir(d).error, 0); });
           }},
      {.name = "fsyncdir",
       .request = RequestIndex<FsyncdirRequest>(),
       .run =
           [](TransactionRun &r) {
             r.Start();
             EXPECT_EQ(r.Mkdir(kRootInode, "d").first.error, 0);
             r.Measured([&] { EXPECT_EQ(r.Fsyncdir(kRootInode).error, 0); });
           }},
      {.name = "statfs",
       .request = RequestIndex<StatfsRequest>(),
       .run =
           [](TransactionRun &r) {
             r.Start();
             r.Measured([&] {
               EXPECT_EQ(r.Send(FUSE_STATFS, kRootInode, "").error, 0);
             });
           }},
  };
  return kCases;
}

// Xattrs, ioctls, access, and the creates that open.
std::span<const TransactionCase> TransactionRun::XattrIoctlAndCreateCases() {
  static const TransactionCase kCases[] = {
      {.name = "setxattr",
       .request = RequestIndex<SetxattrRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             r.Measured(
                 [&] { EXPECT_EQ(r.Setxattr(f, "user.a", "1").error, 0); });
           }},
      {.name = "getxattr",
       .request = RequestIndex<GetxattrRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.XattrOnBacking("f");
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             r.Measured([&] { EXPECT_EQ(r.Getxattr(f, "user.a").error, 0); });
           }},
      {.name = "getxattr-unknown",
       .request = RequestIndex<GetxattrRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.XattrOnBacking("f");
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             r.FailedCreateOfXattr(f, "user.a");
             r.Measured([&] { EXPECT_EQ(r.Getxattr(f, "user.a").error, 0); });
           }},
      {.name = "listxattr",
       .request = RequestIndex<ListxattrRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.XattrOnBacking("f");
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             r.Measured([&] { EXPECT_EQ(r.Listxattr(f).error, 0); });
           }},
      {.name = "listxattr-unknown",
       .request = RequestIndex<ListxattrRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.XattrOnBacking("f");
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             r.FailedCreateOfXattr(f, "user.a");
             r.Measured([&] { EXPECT_EQ(r.Listxattr(f).error, 0); });
           }},
      {.name = "removexattr",
       .request = RequestIndex<RemovexattrRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.XattrOnBacking("f");
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             r.Measured(
                 [&] { EXPECT_EQ(r.Removexattr(f, "user.a").error, 0); });
           }},
      {.name = "access",
       .request = RequestIndex<AccessRequest>(),
       .run =
           [](TransactionRun &r) {
             r.Start();
             struct fuse_access_in in = {};
             in.mask = R_OK;
             std::string body;
             AppendBytes(body, in);
             r.Measured([&] {
               EXPECT_EQ(r.Send(FUSE_ACCESS, kRootInode, body).error, -EACCES);
             });
           }},
      {.name = "create",
       .request = RequestIndex<CreateRequest>(),
       .run =
           [](TransactionRun &r) {
             r.Start();
             Created c = r.Measured(
                 [&] { return r.Create(kRootInode, "f", O_WRONLY); });
             EXPECT_EQ(c.reply.error, 0);
             EXPECT_EQ(r.Release(c.id, c.fh).error, 0);
           }},
      {.name = "fallocate",
       .request = RequestIndex<FallocateRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Open(f, O_RDWR);
             EXPECT_EQ(open.error, 0);
             r.Measured(
                 [&] { EXPECT_EQ(r.Fallocate(f, fh, 0, 0, 4096).error, 0); });
             EXPECT_EQ(r.Release(f, fh).error, 0);
           }},
      {.name = "copy-file-range",
       .request = RequestIndex<CopyFileRangeRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"), "data");
             WriteFile(r.Path("g"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             InodeId g = r.Looked(kRootInode, "g");
             auto [in, in_fh] = r.Open(f, O_RDONLY);
             auto [out, out_fh] = r.Open(g, O_RDWR);
             EXPECT_EQ(in.error, 0);
             EXPECT_EQ(out.error, 0);
             r.Measured([&] {
               EXPECT_EQ(r.CopyFileRange(f, in_fh, g, out_fh, 4), 4);
             });
             EXPECT_EQ(r.Release(f, in_fh).error, 0);
             EXPECT_EQ(r.Release(g, out_fh).error, 0);
           }},
      // A file open for writing whose security.capability the kernel read
      // (its GETXATTR before a write), which records nothing while the
      // file is written (MayBePunched, row F3014), so the same path as the
      // case above: a change that can only remove it does not read it back,
      // and
      // the attributes phase 3 would store stay unknown while the file is
      // open for writing, so phase 3 records nothing (DirCacheFS::
      // AttrChangePhase3; formal/dcfs_atime.tla, "The capability xattr").
      {.name = "fallocate-capability-absent",
       .request = RequestIndex<FallocateRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Open(f, O_RDWR);
             EXPECT_EQ(open.error, 0);
             EXPECT_EQ(r.Getxattr(f, "security.capability").error, -ENODATA);
             r.Measured(
                 [&] { EXPECT_EQ(r.Fallocate(f, fh, 0, 0, 4096).error, 0); });
             EXPECT_EQ(r.Release(f, fh).error, 0);
           }},
      {.name = "copy-file-range-capability-absent",
       .request = RequestIndex<CopyFileRangeRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"), "data");
             WriteFile(r.Path("g"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             InodeId g = r.Looked(kRootInode, "g");
             auto [in, in_fh] = r.Open(f, O_RDONLY);
             auto [out, out_fh] = r.Open(g, O_RDWR);
             EXPECT_EQ(in.error, 0);
             EXPECT_EQ(out.error, 0);
             EXPECT_EQ(r.Getxattr(g, "security.capability").error, -ENODATA);
             r.Measured([&] {
               EXPECT_EQ(r.CopyFileRange(f, in_fh, g, out_fh, 4), 4);
             });
             EXPECT_EQ(r.Release(f, in_fh).error, 0);
             EXPECT_EQ(r.Release(g, out_fh).error, 0);
           }},
      {.name = "setattr-size-open-for-writing",
       .request = RequestIndex<SetattrRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"), "data");
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Open(f, O_RDWR);
             EXPECT_EQ(open.error, 0);
             EXPECT_EQ(r.Getxattr(f, "security.capability").error, -ENODATA);
             r.Measured([&] { EXPECT_EQ(r.Truncate(f).error, 0); });
             EXPECT_EQ(r.Release(f, fh).error, 0);
           }},
      // A change of times alone has no side-effect xattr.
      {.name = "setattr-atime-open-for-writing",
       .request = RequestIndex<SetattrRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Open(f, O_RDWR);
             EXPECT_EQ(open.error, 0);
             r.Measured([&] {
               EXPECT_EQ(r.SetAtime(f, absl::FromUnixSeconds(1000000)).error,
                         0);
             });
             EXPECT_EQ(r.Release(f, fh).error, 0);
           }},
      // A chmod rewrites the access ACL (a change of any value, not only a
      // removal), which phase 3 reads back and records.
      {.name = "setattr-mode-open-for-writing",
       .request = RequestIndex<SetattrRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Open(f, O_RDWR);
             EXPECT_EQ(open.error, 0);
             r.Measured([&] { EXPECT_EQ(r.Chmod(f, 0600).error, 0); });
             EXPECT_EQ(r.Release(f, fh).error, 0);
           }},
      {.name = "lseek",
       .request = RequestIndex<LseekRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"), "data");
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Open(f, O_RDONLY);
             EXPECT_EQ(open.error, 0);
             r.Measured([&] { EXPECT_EQ(r.Lseek(f, fh, 0, SEEK_DATA), 0); });
             EXPECT_EQ(r.Release(f, fh).error, 0);
           }},
      {.name = "ioctl-reading-the-object",
       .request = RequestIndex<FuseIoctlRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             r.Measured([&] { r.Got(f, FS_IOC_GETFLAGS, sizeof(int)); });
           }},
      {.name = "ioctl-setflags",
       .request = RequestIndex<FuseIoctlRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             std::string flags = r.Got(f, FS_IOC_GETFLAGS, sizeof(int));
             r.Measured([&] {
               EXPECT_EQ(r.Ioctl(f, FS_IOC_SETFLAGS, flags, 0).error, 0);
             });
           }},
      {.name = "ioctl-fssetxattr",
       .request = RequestIndex<FuseIoctlRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             std::string fsx =
                 r.Got(f, FS_IOC_FSGETXATTR, sizeof(struct fsxattr));
             r.Measured([&] {
               EXPECT_EQ(r.Ioctl(f, FS_IOC_FSSETXATTR, fsx, 0).error, 0);
             });
           }},
      {.name = "ioctl-addressing-the-filesystem",
       .request = RequestIndex<FuseIoctlRequest>(),
       .run =
           [](TransactionRun &r) {
             r.Start();
             r.Measured(
                 [&] { r.Got(kRootInode, FS_IOC_GETFSLABEL, FSLABEL_MAX); });
           }},
      {.name = "tmpfile",
       .request = RequestIndex<TmpfileRequest>(),
       .run =
           [](TransactionRun &r) {
             r.Start();
             Created tmp =
                 r.Measured([&] { return r.Tmpfile(kRootInode, O_RDWR); });
             EXPECT_EQ(tmp.reply.error, 0);
             EXPECT_EQ(r.Release(tmp.id, tmp.fh).error, 0);
           }},
  };
  return kCases;
}

std::span<const TransactionCase> TransactionRun::Cases() {
  static absl::NoDestructor<std::vector<TransactionCase>> all([] {
    std::vector<TransactionCase> cases;
    for (auto group : {AttributeAndLifetimeCases(), NameCases(),
                       OpenFileCases(), XattrIoctlAndCreateCases()}) {
      cases.insert(cases.end(), group.begin(), group.end());
    }
    return cases;
  }());
  return *all;
}

// dcfs/transaction_counts.txt (a data file of the test, in the guest's
// /test/data/), as case -> {transactions, commits}; '#' starts a comment
// line. An error names the line that is not `case transactions commits`
// or names a case twice (the weakens check reads the same form:
// tools/weakens_lists.cc:TransactionEntry).
absl::StatusOr<
    absl::btree_map<std::string, std::pair<int64_t, int64_t>, std::less<>>>
ReadTransactionCounts() {
  ASSIGN_OR_RETURN(std::string text,
                   ReadFileToString("/test/data/transaction_counts.txt"));
  constexpr size_t kWords = 3;  // the case and its two counts
  absl::btree_map<std::string, std::pair<int64_t, int64_t>, std::less<>> counts;
  for (std::string_view line : absl::StrSplit(text, '\n', absl::SkipEmpty())) {
    if (line.starts_with('#')) continue;
    std::vector<std::string_view> words = absl::StrSplit(line, ' ');
    std::pair<int64_t, int64_t> count;
    if (words.size() != kWords || !absl::SimpleAtoi(words[1], &count.first) ||
        !absl::SimpleAtoi(words[2], &count.second) ||
        !counts.emplace(words[0], count).second) {
      return InvalidArgumentErrorBuilder()
             << "transaction_counts.txt: `" << line
             << "` is not `case transactions commits`, or a case named twice";
    }
  }
  return counts;
}

TEST(TransactionCountTest, EachRequestBeginsTheTransactionsItsCaseCounts) {
  ASSERT_OK_AND_ASSIGN(auto counts, ReadTransactionCounts());
  absl::btree_set<std::string_view> names;
  for (const TransactionCase &c : TransactionRun::Cases()) {
    EXPECT_TRUE(names.insert(c.name).second) << c.name << " twice";
    TransactionRun run;
    MeasuredCount count = run.Count(c);
    EXPECT_EQ(count.measured, 1) << c.name;
    auto pinned = counts.find(c.name);
    if (pinned == counts.end()) {
      ADD_FAILURE() << c.name << " " << count.transactions << " "
                    << count.commits
                    << ": a case without counts in transaction_counts.txt";
      continue;
    }
    EXPECT_EQ(count.transactions, pinned->second.first)
        << c.name << " transactions";
    EXPECT_EQ(count.commits, pinned->second.second) << c.name << " commits";
  }
  for (const auto &[name, count] : counts) {
    EXPECT_TRUE(names.contains(name))
        << name << ": counted in transaction_counts.txt, but no case";
  }
}

// Every request dcfs serves has a case, so that a request type added to
// fuse_wire's RequestBody without a count fails here: every type but
// INTERRUPT, which reaches no operation (SessionLoop's interruption points
// read it), and the opcodes dcfs answers ENOSYS (UnsupportedRequest).
TEST(TransactionCountTest, EveryRequestDcfsServesHasACase) {
  absl::btree_set<size_t> cased;
  for (const TransactionCase &c : TransactionRun::Cases()) {
    cased.insert(c.request);
  }
  for (size_t index = 0; index < std::variant_size_v<RequestBody>; ++index) {
    if (index == RequestIndex<InterruptRequest>() ||
        index == RequestIndex<UnsupportedRequest>()) {
      EXPECT_FALSE(cased.contains(index)) << "request type " << index;
      continue;
    }
    EXPECT_TRUE(cased.contains(index))
        << "request type " << index << " of RequestBody has no case in "
        << "TransactionRun::Cases";
  }
}

#ifdef DCFS_INSTRUCTION_COUNTS

// --- The pinned instruction counts of dcfs's operations (row F1640) ----------
//
// InstructionCountsTest runs this binary again under callgrind, once for each
// operation (InstructionCountsChildTest), which drives 100 of the operation
// and dumps its counters, and holds each operation's instructions to
// dcfs/instruction_counts.txt (dcfs/testonly/instruction_pins.h). What is
// counted is what the request loop ran for the requests (dcfs, SQLite, Abseil
// and libc), not the test's own code that builds them. The guest's clock, its
// disk, the child's environment and the source directory's name are fixed, so
// the counts of one binary are the same in every run.

// The operations, in the order of the pins file.
constexpr std::array<std::string_view, 10> kCountedOperations = {
    "lookup",     "getattr", "create", "write4k", "fsync",
    "readdir100", "rename",  "unlink", "release", "readlink"};

constexpr std::string_view kPinsPath = "/test/data/instruction_counts.txt";

// The pins file's header: the ratchet's marker for //tools:grows_tool (a pin
// that rises needs a `Grows:` trailer; one that falls does not) and the rows.
constexpr std::string_view kPinsHeader =
    "# The instructions dcfs runs for 100 of each operation: the calls of the\n"
    "# request loop with their callees, less the test's own hooks, under\n"
    "# callgrind in a UML guest (dcfs/testonly/instruction_pins.h; the\n"
    "# `-c opt` build). The test fails when one is more than\n"
    "# kInstructionPolicyPercent above or below its pin. The `fn/` rows are\n"
    "# the 20 functions with the most instructions of their own, to say\n"
    "# what moved; a name longer than kPinnedNameBytes is cut (\"...\").\n"
    "# Rewrite with the command the failure prints.\n"
    "# shrink-only: count prefix=op/\n"
    "# op/NAME COUNT, fn/NAME<TAB>COUNT<TAB>FUNCTION\n";

// The test's own code, by the prefixes of its demangled names: what may run
// inside the request loop is the hooks the production code calls (the reply
// capture, the backstop and the counter of the wrapped calls) and the
// trampolines of the wrapped calls (-Wl,--wrap). Anything else of the test's
// that the loop reaches fails the test by name.
constexpr std::array<std::string_view, 9> kTestOnly = {
    "__wrap_",
    "testing::",
    "dcfs::DirCacheFSTest",
    "dcfs::(anonymous namespace)::InstructionCounts",
    "dcfs::(anonymous namespace)::NoTransactionAt",
    "dcfs::InvariantChecker",
    "bedrock::WrapperCalls",
    "dcfs::CostCounter",
    "dcfs::TraceRecorder"};
constexpr std::array<std::string_view, 1> kTrampolines = {"__wrap_"};
constexpr std::array<std::string_view, 4> kHooks = {
    "dcfs::DirCacheFSTest::CaptureSink::Write(",
    "dcfs::DirCacheFSTest::Capture(",
    "dcfs::(anonymous namespace)::NoTransactionAt(",
    "bedrock::WrapperCalls::Fired("};

// The CPU valgrind gives the program (it answers cpuid itself, the same on
// every host that has AVX2), which glibc picks its string functions by: the
// pins were measured on it.
constexpr std::string_view kSyntheticCpu =
    "Intel(R) Core(TM) i7-4910MQ CPU @ 2.90GHz leaf1=306c3,7ffafbff,bfebfbff "
    "leaf7=427aa,0,0";

// The dump of the operation the child asks for: callgrind names the dump at the
// end of the program `cg.1` and this one `cg.1.1`.
constexpr std::string_view kDumpName = "/cg.1.1";
constexpr std::string_view kLoopEntry = "dcfs::SessionLoop::ServeMessage(";

CountedCode CountedTestCode() {
  return CountedCode{.loop_entry = kLoopEntry,
                     .test_only = kTestOnly,
                     .trampolines = kTrampolines,
                     .hooks = kHooks};
}

// What an operation needs done, uncounted, before its 100 are counted: the
// operations that make the state it works on, in order.
std::vector<std::string_view> Prerequisites(std::string_view operation) {
  if (operation == "getattr" || operation == "readlink") return {"lookup"};
  if (operation == "write4k") return {"create"};
  if (operation == "fsync") return {"create", "write4k"};
  if (operation == "unlink") return {"rename"};
  if (operation == "release") return {"create", "write4k", "fsync"};
  return {};
}

// Each operation is counted in a process of its own that has done only what
// it needs (Prerequisites): the free lists of malloc have the shape the
// operations before it left, so the count of one operation depended on which
// others had run (c7842bcce moved `rename`, which followed `readdir100`, by
// 0.87% with a change to how a listing allocates).
class InstructionCountsChildTest
    : public DirCacheFSTest,
      public ::testing::WithParamInterface<std::string_view> {
 protected:
  void SetUp() override {
    DirCacheFSTest::SetUp();
    // A fixed name: the fixture's own is random, and a name is in rows.
    std::string_view random_source = source_;
    source_ = absl::StrCat(random_source.substr(0, random_source.rfind('/')),
                           "/dcfs_counted");
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), source_, 0700), IsOk());
  }

  // What follows Begin, up to End, is one operation's dump, named for it.
  static void Begin() { CALLGRIND_ZERO_STATS; }
  static void End(std::string_view operation) {
    std::string name(operation);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-cstyle-cast): the macro's own.
    CALLGRIND_DUMP_STATS_AT(name.c_str());
  }

  static constexpr size_t kN = 100;

  // The 100 of `operation`: what the counted run and its prerequisites do.
  void Do(std::string_view operation) {
    if (operation == "lookup") {
      for (size_t i = 0; i < kN; ++i) {
        auto [reply, entry] = Lookup(kRootInode, absl::StrFormat("src%03d", i));
        ASSERT_EQ(reply.error, 0);
        ids_[i] = static_cast<InodeId>(entry.nodeid);
      }
    } else if (operation == "getattr") {
      for (size_t i = 0; i < kN; ++i)
        ASSERT_EQ(Getattr(ids_[i]).first.error, 0);
    } else if (operation == "create") {
      for (size_t i = 0; i < kN; ++i) {
        created_[i] = Create(kRootInode, absl::StrFormat("new%03d", i), O_RDWR);
        ASSERT_EQ(created_[i].reply.error, 0);
      }
    } else if (operation == "write4k") {
      std::string data(kFourKiB, 'x');
      for (size_t i = 0; i < kN; ++i) {
        ASSERT_EQ(Write(created_[i].id, created_[i].fh, data, 0).error, 0);
      }
    } else if (operation == "fsync") {
      for (size_t i = 0; i < kN; ++i) {
        ASSERT_EQ(Fsync(created_[i].id, created_[i].fh).error, 0);
      }
    } else if (operation == "readdir100") {
      for (size_t i = 0; i < kN; ++i) ASSERT_GT(List(many_, false)->size(), 0u);
    } else if (operation == "rename") {
      for (size_t i = 0; i < kN; ++i) {
        ASSERT_EQ(Rename(kRootInode, absl::StrFormat("src%03d", i), kRootInode,
                         absl::StrFormat("ren%03d", i))
                      .error,
                  0);
      }
    } else if (operation == "unlink") {
      for (size_t i = 0; i < kN; ++i) {
        ASSERT_EQ(Unlink(kRootInode, absl::StrFormat("ren%03d", i)).error, 0);
      }
    } else if (operation == "release") {
      for (size_t i = 0; i < kN; ++i) {
        ASSERT_EQ(Release(created_[i].id, created_[i].fh).error, 0);
      }
    } else if (operation == "readlink") {
      for (size_t i = 0; i < kN; ++i) {
        ASSERT_EQ(Send(FUSE_READLINK, static_cast<uint64_t>(ids_[i]), "").error,
                  0);
      }
    } else {
      ADD_FAILURE() << "no operation " << operation;
    }
  }

  void Workload(std::string_view operation) {
    ASSERT_EQ(SyntheticCpu(), kSyntheticCpu)
        << "valgrind gave this program another CPU than the one the pins were "
           "measured on (a host without AVX2?): glibc picks other string "
           "functions, and every count moves";
    const std::vector<std::string_view> before = Prerequisites(operation);
    auto needs = [&](std::string_view other) {
      return operation == other ||
             std::find(before.begin(), before.end(), other) != before.end();
    };
    if (operation == "readdir100") {
      ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("many"), 0755), IsOk());
    }
    for (size_t i = 0; i < kN; ++i) {
      if (operation == "readdir100") {
        WriteFile(Path(absl::StrFormat("many/m%03d", i)));
      }
      if (operation == "readlink") {
        ASSERT_THAT(BackingSymlinkat("target", DirFd::Cwd(),
                                     Path(absl::StrFormat("src%03d", i))),
                    IsOk());
      } else if (needs("lookup") || needs("rename")) {
        WriteFile(Path(absl::StrFormat("src%03d", i)));
      }
    }
    Start();
    // No invariant checker, as in the daemon: its hooks would cost more than
    // dcfs does. (What the test still runs inside the loop is not counted:
    // kHooks.)
    Observe(ctx_, &NoProtocolEvents());
    observers_->Remove(checker_.get());
    checker_.reset();
    HarnessDb() = nullptr;
    // The root is warm, as the daemon has it once anything has looked in it.
    ASSERT_THAT(List(kRootInode, false), IsOk());
    if (operation == "readdir100") {
      ASSERT_OK_AND_ASSIGN(many_, Id("many"));
      ASSERT_GT(List(many_, false)->size(), 0u);  // the directory is warm
    }
    ids_.resize(kN);
    created_.resize(kN);
    for (std::string_view step : before) {
      Do(step);
      ASSERT_FALSE(HasFatalFailure()) << step;
    }
    // The first read of each symlink moves its access time; by relatime no
    // later one does, and those are what is counted.
    if (operation == "readlink") Do(operation);
    ASSERT_FALSE(HasFatalFailure());
    Begin();
    Do(operation);
    End(operation);
  }

  // The size of a write of the workload: a page.
  static constexpr size_t kFourKiB = 4096;

  InodeId many_ = kRootInode;
  std::vector<InodeId> ids_;
  std::vector<Created> created_;
};

// The child: one operation, run under callgrind by InstructionCountsTest.
TEST_P(InstructionCountsChildTest, Workload) { Workload(GetParam()); }

INSTANTIATE_TEST_SUITE_P(
    Operations, InstructionCountsChildTest,
    ::testing::ValuesIn(kCountedOperations),
    [](const ::testing::TestParamInfo<std::string_view> &operation) {
      return std::string(operation.param);
    });

class InstructionCountsTest : public DirCacheFSTest {
 protected:
  // The dump callgrind wrote in `directory`: the child's one operation.
  static absl::StatusOr<OperationProfile> ReadDump(
      const std::string &directory) {
    ASSIGN_OR_RETURN(
        FileDescriptor fd,
        BackingOpenat(DirFd::Cwd(), absl::StrCat(directory, kDumpName),
                      O_RDONLY));
    ASSIGN_OR_RETURN(std::string dump, ReadAllFromBacking(fd));
    return ParseCallgrindDump(dump, CountedTestCode());
  }
};

TEST_F(InstructionCountsTest, EveryOperationIsWithinOnePercentOfItsPin) {
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor pins_fd,
      BackingOpenat(DirFd::Cwd(), std::string(kPinsPath), O_RDONLY));
  ASSERT_OK_AND_ASSIGN(std::string pins_text, ReadAllFromBacking(pins_fd));
  ASSERT_OK_AND_ASSIGN(auto pins, ParsePins(pins_text));

  // This binary, as it was started, under callgrind, once for each operation:
  // the same binary, with no randomized addresses and an environment of its
  // own, whose temporary directory is below the fixture's. A process of its
  // own gives each operation a heap no other counted operation has touched.
  ASSERT_OK_AND_ASSIGN(std::string program,
                       syscalls::readlink("/proc/self/exe"));
  ASSERT_OK_AND_ASSIGN(uint64_t persona, Personality(kPersonalityQuery));
  ASSERT_THAT(Personality(persona | ADDR_NO_RANDOMIZE), IsOk());
  absl::btree_map<std::string, OperationProfile> measured;
  for (std::string_view operation : kCountedOperations) {
    std::string child_tmp = Path(absl::StrCat("child_", operation));
    std::string dumps = Path(absl::StrCat("callgrind_", operation));
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), child_tmp, 0700), IsOk());
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), dumps, 0700), IsOk());
    std::vector<std::string> argv = {
        "/test/data/valgrind.bin",
        "--tool=callgrind",
        absl::StrCat("--callgrind-out-file=", dumps, "/cg.%n"),
        "--compress-strings=no",
        "--compress-pos=no",
        program,
        absl::StrCat("--gtest_filter=*InstructionCountsChildTest.Workload/",
                     operation),
        "--dcfs_wrappers=off"};
    std::vector<std::pair<std::string, std::string>> environment = {
        {"VALGRIND_LIB", "/test/data"},
        {"TEST_TMPDIR", child_tmp},
        {"PATH", "/bin:/usr/bin"}};
    absl::StatusOr<ProgramRun> run =
        RunProgram(argv[0], argv, Capture::kOutput,
                   ProgramSetting{.environment = environment,
                                  .replace_environment = true});
    if (!run.ok()) {
      ASSERT_THAT(Personality(persona), IsOk());
      FAIL() << operation << ": " << run.status();
    }
    ProgramRun child = *std::move(run);
    ASSERT_TRUE(WIFEXITED(child.wait_status) &&
                WEXITSTATUS(child.wait_status) == 0)
        << operation << ": the counted run failed:\n"
        << child.output;
    absl::StatusOr<OperationProfile> profile = ReadDump(dumps);
    ASSERT_TRUE(profile.ok())
        << operation << ": " << profile.status() << "\nthe counted run said:\n"
        << child.output;
    ASSERT_EQ(profile->name, operation);
    absl::FPrintF(stderr,
                  "INSTRUCTIONS %s %d (the test's own code in the loop: %d)\n",
                  operation, profile->served, profile->test_code);
    EXPECT_THAT(profile->unexpected, IsEmpty())
        << operation << ": test code runs inside the request loop and is "
        << "neither a known hook nor a trampoline (kHooks), so its "
        << "instructions would be counted as dcfs's";
    measured[profile->name] = *std::move(profile);
  }
  ASSERT_THAT(Personality(persona), IsOk());
  std::vector<std::string> failures = ComparePins(pins, measured);
  if (failures.empty()) return;
  std::string report = absl::StrCat("instruction counts moved more than ",
                                    kInstructionPolicyPercent,
                                    "% from dcfs/instruction_counts.txt:\n");
  for (const std::string &failure : failures) {
    absl::StrAppend(&report, failure, "\n");
  }
  absl::StrAppend(
      &report,
      "To rewrite the pins once the change is explained, in the lane's root:\n"
      "  python3 -I tools/agents/bazel_gate.py bazel test --config=remote "
      "--test_output=all //dcfs:instruction_counts_test_uml 2>&1 | tr -d "
      "'\\r' | sed -n '/^PINS-BEGIN$/,/^PINS-END$/{//!p}' > "
      "/tmp/instruction_counts.txt.$$ && test -s "
      "/tmp/instruction_counts.txt.$$ && mv "
      "/tmp/instruction_counts.txt.$$ dcfs/instruction_counts.txt\n"
      "A pin that rises needs a `Grows: dcfs/instruction_counts.txt REASON` "
      "line in the commit message (//tools:grows_tool).\n"
      "PINS-BEGIN\n",
      RenderPins(kPinsHeader, kCountedOperations, measured), "PINS-END\n");
  ADD_FAILURE() << report;
}

#endif  // DCFS_INSTRUCTION_COUNTS

}  // namespace
}  // namespace dcfs
