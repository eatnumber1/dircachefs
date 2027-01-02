// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Tests of the trace recorder's own decisions (trace_recorder.h): which
// changes of a directory's cached state it explains, cuts or calls
// unexplained, which files' events become lines of a file's trace
// (formal/reval.tla), and which nodeids' lifetime steps become lines of a
// nodeid's trace (formal/lifetime.tla). The events are produced by the
// cache functions themselves (they call Context::events), or called
// directly, on an in-memory database; the lines are read back from a file
// in TEST_TMPDIR.

#include "dcfs/testonly/trace_recorder.h"

#include <fcntl.h>
#include <linux/fs.h>
#include <linux/fuse.h>
#include <linux/stat.h>

#include <cerrno>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/random/random.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "bedrock/syscalls_environment.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/context.h"
#include "dcfs/device_id.h"
#include "dcfs/file_handle.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/migrate.h"
#include "dcfs/mount_fds.h"
#include "dcfs/protocol_events.h"
#include "dcfs/rename_plan.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "dcfs/testonly/seeded_bitgen.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::AllOf;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::SizeIs;

// chosen: any byte; the tests only compare Source() with itself.
constexpr uint8_t kSourceByte = 0xAB;

SourceIdentity Source() {
  SourceIdentity id;
  id.uuid.fill(kSourceByte);
  return id;
}

// chosen: an inode's birth time is kBtimeBaseSec plus its number, and its
// nanoseconds are kBtimeNsec (nonzero, so a dropped field shows).
constexpr int64_t kBtimeBaseSec = 1000;
constexpr uint32_t kBtimeNsec = 7;

// `mode` as statx(2) reports one, in 16 bits.
struct statx Stx(uint64_t ino, uint16_t mode) {
  struct statx stx{};
  stx.stx_mask = STATX_BASIC_STATS | STATX_BTIME;
  stx.stx_ino = ino;
  stx.stx_mode = mode;
  stx.stx_nlink = 1;
  stx.stx_btime = {.tv_sec = kBtimeBaseSec + static_cast<int64_t>(ino),
                   .tv_nsec = kBtimeNsec,
                   .__reserved = 0};
  return stx;
}

class TraceRecorderTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(std::string dir,
                         MakeTempDirectory(::testing::TempDir(), "cache_"));
    ASSERT_OK_AND_ASSIGN(db_,
                         OpenCacheDatabase(absl::StrCat(dir, "/cache.sqlite")));
    ASSERT_THAT(Migrate(db_, RootIdentity{.source = Source(),
                                          .backing_ino = 2,
                                          .btime = std::nullopt}),
                IsOk());
    std::optional<std::string> tmpdir = syscalls::getenv("TEST_TMPDIR");
    if (!tmpdir.has_value()) FAIL() << "TEST_TMPDIR is not set";
    path_ = absl::StrCat(
        *tmpdir, "/trace_",
        ::testing::UnitTest::GetInstance()->current_test_info()->name());
    ASSERT_OK_AND_ASSIGN(
        fd_,
        BackingOpenat(DirFd::kCwd, path_, O_WRONLY | O_CREAT | O_TRUNC, 0600));
  }

  void TearDown() override { ctx_.events = &NoProtocolEvents(); }

  // A row for a backing object, with a handle derived from `ino`.
  absl::StatusOr<InodeId> Make(uint64_t ino, uint16_t mode) {
    std::string bytes = absl::StrCat("h", ino);
    ASSIGN_OR_RETURN(
        UpsertResult row,
        UpsertInode(ctx_, BeginFill(ctx_),
                    FileHandle{.handle_type = 1,
                               .bytes = std::vector<uint8_t>(bytes.begin(),
                                                             bytes.end())},
                    Stx(ino, mode), 0, StatOnDisk::kNotKnownToDiffer));
    return row.id;
  }

  // A directory row linked as (parent, name), listing incomplete.
  absl::StatusOr<InodeId> MakeDir(InodeId parent, std::string_view name,
                                  uint64_t ino) {
    ASSIGN_OR_RETURN(InodeId id, Make(ino, S_IFDIR | 0755));
    RETURN_IF_ERROR(LinkDentry(ctx_, parent, name, id));
    RETURN_IF_ERROR(MarkDirComplete(ctx_, id, false));
    return id;
  }

  // Starts recording; every directory's trace begins now. With `files`,
  // files' traces too; with `lifetimes`, nodeids' traces; with
  // `identities`, nodeids' identity traces.
  void StartTrace(bool files = false, bool lifetimes = false,
                  bool identities = false, bool directories = true) {
    recorder_ = std::make_unique<TraceRecorder>(fd_, "test", files, lifetimes,
                                                identities, directories);
    ctx_.events = recorder_.get();
    recorder_->BeginAll(ctx_);
  }

  // Some callback outside every transaction (an empty request), at which
  // the recorder checks what changed.
  void Tick() {
    // chosen: an inode no test creates, so the request names no row.
    constexpr Ino kNoRowIno = 999;
    RequestScope scope(*ctx_.events, ctx_,
                       {.op = Op::kStatfs, .ino = kNoRowIno});
  }

  // The lines of the trace file that start with `prefix`.
  std::vector<std::string> LinesWithPrefix(const std::string &prefix) {
    std::vector<std::string> lines;
    absl::StatusOr<std::string> contents = ReadFileToString(path_);
    EXPECT_THAT(contents, IsOk());
    for (std::string_view line :
         absl::StrSplit(contents.value_or(""), '\n', absl::SkipEmpty())) {
      if (absl::StartsWith(line, prefix)) lines.emplace_back(line);
    }
    return lines;
  }

  // The lines of directory `dir`'s trace so far.
  std::vector<std::string> Lines(InodeId dir) {
    return LinesWithPrefix(absl::StrCat("DCFS-TRACE test ", dir, " "));
  }

  // The lines of file `id`'s trace so far.
  std::vector<std::string> FileLines(InodeId id) {
    return LinesWithPrefix(absl::StrCat("DCFS-REVAL test ", id, " "));
  }

  // The lines of nodeid `id`'s lifetime trace so far.
  std::vector<std::string> LifeLines(InodeId id) {
    return LinesWithPrefix(absl::StrCat("DCFS-LIFE test ", id, " "));
  }

  // The lines of nodeid `id`'s identity trace so far.
  std::vector<std::string> IdentLines(InodeId id) {
    return LinesWithPrefix(absl::StrCat("DCFS-IDENT test ", id, " "));
  }

  // A FUSE request of file `id` that ends with `status`.
  void FileRequest(ProtocolRequest request, absl::Status status) {
    RequestScope scope(*ctx_.events, ctx_, request);
    scope.Finish(std::move(status)).IgnoreError();
  }

  sqlite3::Connection db_;
  MountFds mounts_;
  absl::BitGen bitgen_ = SeededBitGen();
  Context ctx_{.db = db_, .mounts = mounts_, .rng = bitgen_};
  std::string path_;
  // Declared before recorder_, which writes to it: destroyed after it.
  FileDescriptor fd_;
  std::unique_ptr<TraceRecorder> recorder_;
};

// --- InodeForgotten (review of 2026-10-06, finding 3) ----------------------

// An invalidated inode makes the names pointing at it unknown, which the
// model has no step for: the directories holding them are cut, and nothing
// else is.
TEST_F(TraceRecorderTest, ForgottenInodeCutsTheDirectoriesThatNamedIt) {
  ASSERT_OK_AND_ASSIGN(InodeId d1, MakeDir(kRootInode, "d1", 10));
  ASSERT_OK_AND_ASSIGN(InodeId d2, MakeDir(kRootInode, "d2", 11));
  ASSERT_OK_AND_ASSIGN(InodeId f, Make(20, S_IFREG | 0644));
  ASSERT_THAT(LinkDentry(ctx_, d1, "f", f), IsOk());
  StartTrace();

  ASSERT_THAT(InvalidateInode(ctx_, f), IsOk());
  Tick();
  EXPECT_THAT(Lines(d1), Contains(AllOf(HasSubstr("\"ev\":\"cut\""),
                                        HasSubstr("invalidated: "))));
  EXPECT_THAT(Lines(d2), Not(Contains(HasSubstr("\"ev\":\"cut\""))));
  EXPECT_THAT(Lines(d2), Not(Contains(HasSubstr("unexplained"))));
}

// Inside a transaction (an upsert invalidating a recycled inode number does
// that): the recorder looks at nothing until the transaction committed, and
// then a change beyond the forgotten names is unexplained, in the
// directory that named it and in any other.
TEST_F(TraceRecorderTest, ForgottenInodeInATransactionHidesNothing) {
  ASSERT_OK_AND_ASSIGN(InodeId d1, MakeDir(kRootInode, "d1", 10));
  ASSERT_OK_AND_ASSIGN(InodeId d2, MakeDir(kRootInode, "d2", 11));
  ASSERT_OK_AND_ASSIGN(InodeId f, Make(20, S_IFREG | 0644));
  ASSERT_OK_AND_ASSIGN(InodeId g, Make(21, S_IFREG | 0644));
  ASSERT_THAT(LinkDentry(ctx_, d1, "f", f), IsOk());
  StartTrace();

  ASSERT_THAT(ctx_.db.Transaction([&]() -> absl::Status {
    // Writes no event explains, one in each directory.
    RETURN_IF_ERROR(LinkDentry(ctx_, d2, "x", g));
    RETURN_IF_ERROR(InvalidateInode(ctx_, f));
    return LinkDentry(ctx_, d1, "y", g);
  }),
              IsOk());
  Tick();
  EXPECT_THAT(Lines(d2), Contains(HasSubstr("\"ev\":\"unexplained\"")));
  EXPECT_THAT(Lines(d2), Not(Contains(HasSubstr("\"ev\":\"cut\""))));
  EXPECT_THAT(Lines(d1), Contains(HasSubstr("\"ev\":\"unexplained\"")));
  EXPECT_THAT(Lines(d1), Not(Contains(HasSubstr("\"ev\":\"cut\""))));
}

// --- Fills over valid attributes (review of 2026-10-06, finding 4) -------

// A refresh of valid attributes has no line (the model would serve them),
// but its fill may record only if no mutation of the directory began or
// ended since its snapshot: one that records after a mutation is
// unexplained.
TEST_F(TraceRecorderTest, SilentRefreshThatRecordsOverAMutationIsUnexplained) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(InodeId d, MakeDir(kRootInode, "d", 10));
  StartTrace();

  recorder_->RefreshBegin(ctx_, d);  // Valid attributes: silent.
  {
    // A whole mkdir in d, inside the refresh (at its statx, say).
    RequestScope request(*ctx_.events, ctx_,
                         {.op = Op::kMkdir, .ino = d, .name = "x"});
    ASSERT_OK_AND_ASSIGN(Mutation mutation, BeginCreate(ctx_, d, "x"));
    ctx_.events->MutationSyscallStarting(ctx_);
    ctx_.events->MutationSyscall(ctx_, absl::OkStatus());
    mutation.End();
  }
  recorder_->AttrsStatted(ctx_, d, /*bad=*/false);
  recorder_->AttrsFilled(ctx_, d, /*recorded=*/true);
  recorder_->RefreshEnd(ctx_, absl::OkStatus());
  EXPECT_THAT(Lines(d), Contains(AllOf(HasSubstr("\"ev\":\"unexplained\""),
                                       HasSubstr("\"c\":\"AttrsFilled\""))));
}

// The same refresh, with no mutation meanwhile: nothing to say.
TEST_F(TraceRecorderTest, SilentRefreshWithNothingMeanwhileIsSilent) {
  ASSERT_OK_AND_ASSIGN(InodeId d, MakeDir(kRootInode, "d", 10));
  StartTrace();

  recorder_->RefreshBegin(ctx_, d);
  recorder_->AttrsStatted(ctx_, d, /*bad=*/false);
  recorder_->AttrsFilled(ctx_, d, /*recorded=*/true);
  recorder_->RefreshEnd(ctx_, absl::OkStatus());
  EXPECT_THAT(Lines(d), Not(Contains(HasSubstr("\"ev\":\"unexplained\""))));
  EXPECT_THAT(Lines(d), Not(Contains(HasSubstr("\"ev\":\"cut\""))));
}

// A mutation's syscall whose call site did not announce it
// (MutationSyscallStarting, which checks that phase 1 came first) is
// unexplained: the check is not skippable by leaving the call out.
TEST_F(TraceRecorderTest, ASyscallWithNoStartEventIsUnexplained) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(InodeId d, MakeDir(kRootInode, "d", 10));
  StartTrace();

  RequestScope request(*ctx_.events, ctx_,
                       {.op = Op::kMkdir, .ino = d, .name = "x"});
  ASSERT_OK_AND_ASSIGN(Mutation mutation, BeginCreate(ctx_, d, "x"));
  ctx_.events->MutationSyscall(ctx_, absl::OkStatus());
  EXPECT_THAT(Lines(d), Contains(AllOf(HasSubstr("\"ev\":\"unexplained\""),
                                       HasSubstr("no start event"))));
  mutation.End();
}

// A child row's fill reports the code's own decision; recording it
// although a mutation of the child ran since the fill's snapshot is
// unexplained (not a stutter over valid attributes).
TEST_F(TraceRecorderTest, ChildRowFilledAgainstTheGuardIsUnexplained) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(InodeId d, MakeDir(kRootInode, "d", 10));
  StartTrace();

  const CacheFill snapshot = BeginFill(ctx_);
  recorder_->PopulateStarted(ctx_, kRootInode);  // The snapshot's event.
  {
    RequestScope request(*ctx_.events, ctx_,
                         {.op = Op::kMkdir, .ino = d, .name = "x"});
    ASSERT_OK_AND_ASSIGN(Mutation mutation, BeginCreate(ctx_, d, "x"));
    ctx_.events->MutationSyscallStarting(ctx_);
    ctx_.events->MutationSyscall(ctx_, absl::OkStatus());
    mutation.End();
  }
  // The root's listing records d's row as filled anyway.
  recorder_->ChildRowRecorded(ctx_, kRootInode, d, /*filled=*/true,
                              /*created=*/false);
  recorder_->PopulateCommitted(ctx_, kRootInode, snapshot.seq,
                               /*recorded=*/false);
  EXPECT_THAT(Lines(d),
              Contains(AllOf(HasSubstr("\"ev\":\"unexplained\""),
                             HasSubstr("since the fill's snapshot"))));
}

// The guard check uses the recorder's own record of d's mutations since
// the fill's snapshot event, not CanFill with the snapshot the code
// reports: a snapshot taken too late (after the mutation) would make
// CanFill agree with a fill that the model's whole getattr, snapshotted at
// the event, does not allow.
TEST_F(TraceRecorderTest, ChildRowFilledWithALateSnapshotIsUnexplained) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(InodeId d, MakeDir(kRootInode, "d", 10));
  StartTrace();

  recorder_->PopulateStarted(ctx_, kRootInode);  // The snapshot's event.
  {
    RequestScope request(*ctx_.events, ctx_,
                         {.op = Op::kMkdir, .ino = d, .name = "x"});
    ASSERT_OK_AND_ASSIGN(Mutation mutation, BeginCreate(ctx_, d, "x"));
    ctx_.events->MutationSyscallStarting(ctx_);
    ctx_.events->MutationSyscall(ctx_, absl::OkStatus());
    mutation.End();
  }
  // The code's snapshot, taken only now.
  const CacheFill late = BeginFill(ctx_);
  recorder_->ChildRowRecorded(ctx_, kRootInode, d, /*filled=*/true,
                              /*created=*/false);
  recorder_->PopulateCommitted(ctx_, kRootInode, late.seq,
                               /*recorded=*/false);
  EXPECT_THAT(Lines(d),
              Contains(AllOf(HasSubstr("\"ev\":\"unexplained\""),
                             HasSubstr("since the fill's snapshot"))));
}

// A fill whose snapshot event the recorder never saw has nothing to be
// checked against: recording is unexplained.
TEST_F(TraceRecorderTest, ChildRowFilledWithoutItsSnapshotEventIsUnexplained) {
  ASSERT_OK_AND_ASSIGN(InodeId d, MakeDir(kRootInode, "d", 10));
  StartTrace();

  const CacheFill snapshot = BeginFill(ctx_);
  recorder_->ChildRowRecorded(ctx_, kRootInode, d, /*filled=*/true,
                              /*created=*/false);
  recorder_->PopulateCommitted(ctx_, kRootInode, snapshot.seq,
                               /*recorded=*/false);
  EXPECT_THAT(Lines(d),
              Contains(AllOf(HasSubstr("\"ev\":\"unexplained\""),
                             HasSubstr("snapshot event was not seen"))));
}

// ParentOf's fill of the parent row is checked from its own snapshot
// event (ParentLookupStarted): with no mutation since, a child_fill line;
// with one since, unexplained.
TEST_F(TraceRecorderTest, ParentRowFilledIsCheckedFromParentLookupStarted) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(InodeId d, MakeDir(kRootInode, "d", 10));
  ASSERT_OK_AND_ASSIGN(InodeId e, MakeDir(d, "e", 11));
  StartTrace();

  uint64_t snapshot = BeginFill(ctx_).seq;
  recorder_->ParentLookupStarted(ctx_, e);
  recorder_->ParentRecorded(ctx_, e, d, snapshot, /*filled=*/true);
  EXPECT_THAT(Lines(d), Contains(AllOf(HasSubstr("\"ev\":\"child_fill\""),
                                       HasSubstr("\"filled\":true"))));
  EXPECT_THAT(Lines(d), Not(Contains(HasSubstr("\"ev\":\"unexplained\""))));

  recorder_->ParentLookupStarted(ctx_, e);
  {
    RequestScope request(*ctx_.events, ctx_,
                         {.op = Op::kMkdir, .ino = d, .name = "x"});
    ASSERT_OK_AND_ASSIGN(Mutation mutation, BeginCreate(ctx_, d, "x"));
    ctx_.events->MutationSyscallStarting(ctx_);
    ctx_.events->MutationSyscall(ctx_, absl::OkStatus());
    mutation.End();
  }
  snapshot = BeginFill(ctx_).seq;  // Late, as in the test above.
  recorder_->ParentRecorded(ctx_, e, d, snapshot, /*filled=*/true);
  EXPECT_THAT(Lines(d),
              Contains(AllOf(HasSubstr("\"ev\":\"unexplained\""),
                             HasSubstr("since the fill's snapshot"))));
}

// A mutation of the directory in flight at the fill (its phase 1 before the
// snapshot event, its end after the fill) makes recording unexplained too.
TEST_F(TraceRecorderTest, ParentRowFilledOverAMutationInFlightIsUnexplained) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(InodeId d, MakeDir(kRootInode, "d", 10));
  ASSERT_OK_AND_ASSIGN(InodeId e, MakeDir(d, "e", 11));
  StartTrace();

  RequestScope request(*ctx_.events, ctx_,
                       {.op = Op::kMkdir, .ino = d, .name = "x"});
  ASSERT_OK_AND_ASSIGN(Mutation mutation, BeginCreate(ctx_, d, "x"));
  const uint64_t snapshot = BeginFill(ctx_).seq;
  recorder_->ParentLookupStarted(ctx_, e);
  recorder_->ParentRecorded(ctx_, e, d, snapshot, /*filled=*/true);
  EXPECT_THAT(Lines(d),
              Contains(AllOf(HasSubstr("\"ev\":\"unexplained\""),
                             HasSubstr("since the fill's snapshot"))));
  ctx_.events->MutationSyscallStarting(ctx_);
  ctx_.events->MutationSyscall(ctx_, absl::OkStatus());
  mutation.End();
}

// Step 23.11: the begin line of a row a listing inserts says whether its
// parent had a mutation's mark ("parent_marked"), read from the parent's
// row, which Trace.tla's OriginOK compares with the row's own mark.
TEST_F(TraceRecorderTest, AListedRowsBeginLineSaysWhetherItsParentWasMarked) {
  StartTrace();
  ASSERT_THAT(HasMutationMark(ctx_, kRootInode), IsOkAndHolds(false));
  ASSERT_OK_AND_ASSIGN(InodeId d, MakeDir(kRootInode, "d", 10));
  recorder_->ChildRowRecorded(ctx_, kRootInode, d, /*filled=*/true,
                              /*created=*/true);
  recorder_->PopulateCommitted(ctx_, kRootInode, BeginFill(ctx_).seq,
                               /*recorded=*/false);
  EXPECT_THAT(Lines(d), Contains(AllOf(HasSubstr("\"origin\":\"listing\""),
                                       HasSubstr("\"parent_marked\":false"))));

  const InodeId root[] = {kRootInode};
  ASSERT_THAT(MarkDirty(ctx_, root), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId e, MakeDir(kRootInode, "e", 11));
  recorder_->ChildRowRecorded(ctx_, kRootInode, e, /*filled=*/true,
                              /*created=*/true);
  recorder_->PopulateCommitted(ctx_, kRootInode, BeginFill(ctx_).seq,
                               /*recorded=*/false);
  EXPECT_THAT(Lines(e), Contains(AllOf(HasSubstr("\"origin\":\"listing\""),
                                       HasSubstr("\"parent_marked\":true"))));
}

// --- A directory named as an object (re-review of 2026-10-07, finding 3) --

// A mutation that names directory d as an object (an rmdir's child, a
// rename's source) ends d's trace (dir-itself) only if the request resolved
// one of its names to d; otherwise it is unexplained (a wrong id passed to
// a Begin* function would otherwise just cut d).
TEST_F(TraceRecorderTest, DirectoryNamedByAnUnresolvedRequestIsUnexplained) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(InodeId d, MakeDir(kRootInode, "d", 10));
  StartTrace();
  {
    RequestScope request(*ctx_.events, ctx_,
                         {.op = Op::kRmdir, .ino = kRootInode, .name = "x"});
    ASSERT_OK_AND_ASSIGN(Mutation mutation,
                         BeginRemove(ctx_, kRootInode, "x", d));
    request.Finish(absl::InternalError("stop here")).IgnoreError();
  }
  EXPECT_THAT(Lines(d), Contains(HasSubstr("\"ev\":\"unexplained\"")));
  EXPECT_THAT(Lines(d), Not(Contains(HasSubstr("dir-itself"))));
}

TEST_F(TraceRecorderTest, DirectoryNamedByTheRequestsResolveIsCut) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(InodeId d, MakeDir(kRootInode, "d", 10));
  StartTrace();
  {
    RequestScope request(*ctx_.events, ctx_,
                         {.op = Op::kRmdir, .ino = kRootInode, .name = "d"});
    {
      Scope lookup(*ctx_.events, ctx_, &ProtocolEvents::LookupBegin,
                   &ProtocolEvents::LookupEnd, kRootInode,
                   std::string_view("d"));
      ctx_.events->LookupDecided(ctx_, kRootInode, "d", LookupOutcome::kFound,
                                 d);
    }
    ASSERT_OK_AND_ASSIGN(Mutation mutation,
                         BeginRemove(ctx_, kRootInode, "d", d));
    request.Finish(absl::InternalError("stop here")).IgnoreError();
  }
  EXPECT_THAT(Lines(d), Contains(HasSubstr("dir-itself: ")));
}

// --- A rename's flags and failures (P6-S1) --------------------------------

// The plan of the rename of `src` to a name of the root that holds nothing.
RenamePlan PlanInRoot(InodeId src) {
  std::optional<RenamePlan> plan =
      PlanRename({.parent = kRootInode, .newparent = kRootInode, .src = src},
                 /*flags=*/0);
  EXPECT_TRUE(plan.has_value()) << "the rename is planned";
  return plan.has_value() ? *plan : RenamePlan();
}

// A rename of "a" over "b" in the root with `flags`, whose renameat2
// returns `syscall`: phase 1, the syscall, its End, and the request's end
// with the syscall's status.
void RenameInRoot(Context &ctx, InodeId src, unsigned int flags,
                  const absl::Status &syscall) {
  AssertMayWaitForDisk();
  RequestScope request(*ctx.events, ctx,
                       {.op = Op::kRename,
                        .ino = kRootInode,
                        .name = "a",
                        .newparent = kRootInode,
                        .newname = "b",
                        .flags = flags});
  absl::StatusOr<Mutation> mutation =
      BeginRename(ctx, kRootInode, "a", kRootInode, "b", PlanInRoot(src));
  ASSERT_THAT(mutation, IsOk());
  ctx.events->MutationSyscallStarting(ctx);
  ctx.events->MutationSyscall(ctx, syscall);
  mutation->End();
  request.Finish(syscall).IgnoreError();
}

// RENAME_NOREPLACE and RENAME_EXCHANGE are the model's (RenameFlags): the
// request's first line carries its flag, and a NOREPLACE's EEXIST from its
// syscall is the model's too, replied, not cut.
TEST_F(TraceRecorderTest, RenameWithAFlagTheModelHasIsItsRequest) {
  ASSERT_OK_AND_ASSIGN(InodeId a, Make(20, S_IFREG | 0644));
  ASSERT_THAT(LinkDentry(ctx_, kRootInode, "a", a), IsOk());
  StartTrace();

  RenameInRoot(ctx_, a, RENAME_NOREPLACE,
               ErrnoToStatus(EEXIST, "renameat2 a onto b"));
  RenameInRoot(ctx_, a, RENAME_EXCHANGE, absl::OkStatus());
  std::vector<std::string> lines = Lines(kRootInode);
  EXPECT_THAT(lines,
              Contains(HasSubstr(
                  R"({"k":"rename","n":"a","m":"b","fl":"noreplace"})")));
  EXPECT_THAT(
      lines,
      Contains(HasSubstr(R"({"k":"rename","n":"a","m":"b","fl":"exchange"})")));
  EXPECT_THAT(lines, Contains(AllOf(HasSubstr(R"("ev":"syscall")"),
                                    HasSubstr(R"("errno":17,)"))));
  EXPECT_THAT(lines, Contains(AllOf(HasSubstr(R"("ev":"reply")"),
                                    HasSubstr(R"("errno":17)"))));
  EXPECT_THAT(lines, Not(Contains(HasSubstr("\"ev\":\"cut\""))));
  EXPECT_THAT(lines, Not(Contains(HasSubstr("\"ev\":\"unexplained\""))));
}

// RENAME_WHITEOUT is in the model since F321 but not in Trace.tla's replay: it
// still ends the trace.
TEST_F(TraceRecorderTest, RenameWithWhiteoutIsCut) {
  ASSERT_OK_AND_ASSIGN(InodeId a, Make(20, S_IFREG | 0644));
  ASSERT_THAT(LinkDentry(ctx_, kRootInode, "a", a), IsOk());
  StartTrace();

  RenameInRoot(ctx_, a, RENAME_WHITEOUT, absl::OkStatus());
  EXPECT_THAT(Lines(kRootInode), Contains(AllOf(HasSubstr("\"ev\":\"cut\""),
                                                HasSubstr("rename-flags: "))));
}

// Any other errno of renameat2 (ENOTEMPTY, EXDEV, EACCES, ...) is the
// model's refusal ("EREFUSED", RenameCanRefuse): the syscall's line and
// the reply carry it, for Trace.tla to match. A reply with another errno
// than its syscall's is no longer the model's: a cut.
TEST_F(TraceRecorderTest, RenameRefusedByItsSyscallIsReplied) {
  ASSERT_OK_AND_ASSIGN(InodeId a, Make(20, S_IFREG | 0644));
  ASSERT_THAT(LinkDentry(ctx_, kRootInode, "a", a), IsOk());
  StartTrace();

  RenameInRoot(ctx_, a, 0, ErrnoToStatus(ENOTEMPTY, "renameat2 a onto b"));
  std::vector<std::string> lines = Lines(kRootInode);
  EXPECT_THAT(lines, Contains(AllOf(HasSubstr(R"("ev":"syscall")"),
                                    HasSubstr(R"("errno":39,)"))));
  EXPECT_THAT(lines, Contains(AllOf(HasSubstr(R"("ev":"reply")"),
                                    HasSubstr(R"("errno":39)"))));
  EXPECT_THAT(lines, Not(Contains(HasSubstr("\"ev\":\"cut\""))));
  EXPECT_THAT(lines, Not(Contains(HasSubstr("\"ev\":\"unexplained\""))));
}

TEST_F(TraceRecorderTest, RenameReplyingAnotherErrnoThanItsSyscallIsCut) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(InodeId a, Make(20, S_IFREG | 0644));
  ASSERT_THAT(LinkDentry(ctx_, kRootInode, "a", a), IsOk());
  StartTrace();
  {
    RequestScope request(*ctx_.events, ctx_,
                         {.op = Op::kRename,
                          .ino = kRootInode,
                          .name = "a",
                          .newparent = kRootInode,
                          .newname = "b"});
    ASSERT_OK_AND_ASSIGN(
        Mutation mutation,
        BeginRename(ctx_, kRootInode, "a", kRootInode, "b", PlanInRoot(a)));
    ctx_.events->MutationSyscallStarting(ctx_);
    ctx_.events->MutationSyscall(
        ctx_, ErrnoToStatus(ENOTEMPTY, "renameat2 a onto b"));
    mutation.End();
    // The re-resolve after the failure failed (ReresolveAfterFailure).
    request.Finish(ErrnoToStatus(EIO, "re-resolving a")).IgnoreError();
  }
  EXPECT_THAT(Lines(kRootInode),
              Contains(AllOf(HasSubstr("\"ev\":\"cut\""),
                             HasSubstr("failed: the request failed: "))));
}

// --- IOCTL of a directory (review of Phase 23, tests) --------------------

// A read-only ioctl of D (lsattr's FS_IOC_GETFLAGS) changes nothing: its
// getattr is the model's getattr, not a cut. A set (chattr) is the model's
// attribute change of D (step 12.11): its phase 1, syscall (which names no
// name) and End are lines of an "attrchange" request.
TEST_F(TraceRecorderTest, IoctlOfADirectoryIsAGetattrOrAnAttributeChange) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(InodeId d, MakeDir(kRootInode, "d", 10));
  StartTrace();
  {
    RequestScope request(
        *ctx_.events, ctx_,
        {.op = Op::kIoctl, .ino = d, .flags = FS_IOC_GETFLAGS});
    recorder_->GetattrBegin(ctx_, d, /*valid=*/true);
    recorder_->GetattrEnd(ctx_, absl::OkStatus());
  }
  EXPECT_THAT(Lines(d), Not(Contains(HasSubstr("\"ev\":\"cut\""))));
  {
    RequestScope request(
        *ctx_.events, ctx_,
        {.op = Op::kIoctl, .ino = d, .flags = FS_IOC_SETFLAGS});
    ASSERT_OK_AND_ASSIGN(Mutation mutation, BeginAttrChange(ctx_, d));
    ctx_.events->MutationSyscallStarting(ctx_);
    ctx_.events->MutationSyscall(ctx_, absl::OkStatus());
    mutation.End();
  }
  const std::vector<std::string> lines = Lines(d);
  EXPECT_THAT(lines, Not(Contains(HasSubstr("\"ev\":\"cut\""))));
  EXPECT_THAT(lines, Contains(AllOf(HasSubstr("\"ev\":\"phase1\""),
                                    HasSubstr("\"k\":\"attrchange\""))));
  EXPECT_THAT(lines, Contains(AllOf(HasSubstr("\"ev\":\"syscall\""),
                                    HasSubstr("\"names\":[]"))));
  EXPECT_THAT(lines, Contains(HasSubstr("\"ev\":\"end\"")))
      << "the attribute change's End";
}

// --- Files' traces (formal/reval.tla) ------------------------------------

constexpr InodeId kFile = 50;

SharedFd WithWriteFd(int refs, int writable_refs) {
  return {.held = true,
          .write_fd = SharedFd::WriteFd::kPlain,
          .refs = refs,
          .writable_refs = writable_refs};
}

// A file's trace begins at an open that finds no shared backing fd (the
// model's initial state has none); a file first seen shared is not traced,
// and nothing is unless the recorder was made with `files`.
TEST_F(TraceRecorderTest, FileTraceBeginsAtAnOpenWithoutASharedFd) {
  StartTrace(/*files=*/false);
  recorder_->FileOpened(ctx_, kFile, O_RDWR, /*shared=*/false, absl::OkStatus(),
                        WithWriteFd(1, 1));
  EXPECT_THAT(FileLines(kFile), IsEmpty());

  StartTrace(/*files=*/true);
  recorder_->FileOpened(ctx_, kFile, O_RDONLY, /*shared=*/true,
                        absl::OkStatus(), WithWriteFd(2, 1));
  recorder_->NoteOutOfBand(kFile);
  EXPECT_THAT(FileLines(kFile), IsEmpty());

  constexpr InodeId kOther = 51;
  recorder_->FileOpened(ctx_, kOther, O_WRONLY | O_APPEND, /*shared=*/false,
                        absl::OkStatus(), WithWriteFd(1, 1));
  recorder_->NoteOutOfBand(kOther);
  recorder_->FileReleased(ctx_, kOther, /*writable=*/true, {});
  const std::vector<std::string> lines = FileLines(kOther);
  ASSERT_EQ(lines.size(), 4u);
  EXPECT_THAT(lines[0], HasSubstr("\"ev\":\"begin\""));
  EXPECT_THAT(lines[1], AllOf(HasSubstr("\"ev\":\"open\",\"mode\":\"wa\""),
                              HasSubstr("\"shared\":false,\"errno\":0"),
                              HasSubstr("{\"sfd\":\"ro\",\"wfd\":\"plain\","
                                        "\"refs\":1,\"wrefs\":1}")));
  EXPECT_THAT(lines[2], HasSubstr("\"ev\":\"oob\""));
  EXPECT_THAT(lines[3], AllOf(HasSubstr("\"ev\":\"release\",\"writable\":true"),
                              HasSubstr("\"sfd\":\"none\"")));
}

// An open refused for the backing file's flags (EPERM) is the model's; any
// other failure is not, and ends the file's trace.
TEST_F(TraceRecorderTest, FileOpenFailingOtherwiseThanEpermIsCut) {
  StartTrace(/*files=*/true);
  recorder_->FileOpened(ctx_, kFile, O_RDWR, /*shared=*/false, absl::OkStatus(),
                        WithWriteFd(1, 1));
  recorder_->FileOpened(ctx_, kFile, O_WRONLY, /*shared=*/true,
                        ErrnoToStatus(EPERM, "immutable"), WithWriteFd(1, 1));
  EXPECT_THAT(FileLines(kFile),
              Contains(HasSubstr("\"mode\":\"w\",\"shared\":true,"
                                 "\"errno\":1,")));
  recorder_->FileOpened(ctx_, kFile, O_WRONLY, /*shared=*/true,
                        ErrnoToStatus(ESTALE, "gone"), WithWriteFd(1, 1));
  recorder_->FileReleased(ctx_, kFile, /*writable=*/true, {});
  const std::vector<std::string> lines = FileLines(kFile);
  ASSERT_FALSE(lines.empty());
  EXPECT_THAT(lines.back(), AllOf(HasSubstr("\"ev\":\"cut\""),
                                  HasSubstr("failed: the open failed")));
}

// The requests of a traced file that the model has: flag changes (the
// flags SETFLAGS set; FSSETXATTR's left free), flag reads, a SETATTR of the
// mode or owner (not of the size), and dcfs's own writes (EBADF is the
// model's; another error ends the trace).
TEST_F(TraceRecorderTest, FileRequestsBecomeLinesOfItsTrace) {
  StartTrace(/*files=*/true);
  recorder_->FileOpened(ctx_, kFile, O_RDWR, /*shared=*/false, absl::OkStatus(),
                        WithWriteFd(1, 1));
  FileRequest({.op = Op::kIoctl,
               .ino = kFile,
               .flags = FS_IOC_SETFLAGS,
               .ioctl_arg = FS_IMMUTABLE_FL},
              absl::OkStatus());
  FileRequest({.op = Op::kIoctl, .ino = kFile, .flags = FS_IOC_FSSETXATTR},
              ErrnoToStatus(EPERM, "x"));
  FileRequest({.op = Op::kIoctl, .ino = kFile, .flags = FS_IOC_GETFLAGS},
              absl::OkStatus());
  FileRequest({.op = Op::kIoctl, .ino = kFile, .flags = FS_IOC_GETVERSION},
              absl::OkStatus());
  FileRequest({.op = Op::kSetattr, .ino = kFile, .flags = FATTR_SIZE},
              absl::OkStatus());
  FileRequest({.op = Op::kSetattr, .ino = kFile, .flags = FATTR_UID},
              ErrnoToStatus(EPERM, "x"));
  FileRequest({.op = Op::kFallocate, .ino = kFile}, ErrnoToStatus(EBADF, "x"));
  FileRequest({.op = Op::kWrite, .ino = kFile}, absl::OkStatus());
  FileRequest({.op = Op::kCopyFileRange, .ino = kFile},
              ErrnoToStatus(EIO, "x"));
  FileRequest({.op = Op::kWrite, .ino = kFile}, absl::OkStatus());
  const std::vector<std::string> lines = FileLines(kFile);
  ASSERT_EQ(lines.size(), 9u);
  EXPECT_THAT(lines[2], HasSubstr("\"ev\":\"setflags\",\"errno\":0,"
                                  "\"imm\":true,\"app\":false}"));
  EXPECT_THAT(lines[3], HasSubstr("\"ev\":\"setflags\",\"errno\":1}"));
  EXPECT_THAT(lines[4], HasSubstr("\"ev\":\"getflags\",\"errno\":0}"));
  EXPECT_THAT(lines[5], HasSubstr("\"ev\":\"chmod\",\"errno\":1}"));
  EXPECT_THAT(lines[6], HasSubstr("\"ev\":\"write\",\"errno\":9}"));
  EXPECT_THAT(lines[7], HasSubstr("\"ev\":\"write\",\"errno\":0}"));
  EXPECT_THAT(lines[8], AllOf(HasSubstr("\"ev\":\"cut\""),
                              HasSubstr("failed: a write failed: errno 5")));
}

// --- Interrupts (formal/dcfs.tla's Interrupt) -----------------------------

// What an interruption point of a listing saw is a line after those of the
// names that it had probed by then, though these wait for their record. The
// request may not reply EINTR for it: such an end is unexplained, not a cut,
// which would pass. No proof, and none tried: it compares the text of the
// trace.
TEST_F(TraceRecorderTest, AnInterruptedListingHasProbedTheNamesBefore) {
  ASSERT_OK_AND_ASSIGN(InodeId d, MakeDir(kRootInode, "d", 10));
  StartTrace();
  for (int error : {0, EINTR}) {
    RequestScope request(*ctx_.events, ctx_, {.op = Op::kReaddir, .ino = d});
    for (std::string_view name : {"a", "b"}) {
      ctx_.events->ListResolves(ctx_, d, name);
      ctx_.events->ResolveProbed(ctx_, d, name, {});
    }
    ctx_.events->Interrupted(ctx_);
    for (std::string_view name : {"a", "b"}) {
      ctx_.events->ResolveCommitted(ctx_, d, name, ctx_.fills.seq,
                                    /*recorded=*/true);
    }
    if (error == 0) ctx_.events->ListChecked(ctx_, d, /*complete=*/true);
    absl::Status end =
        error == 0 ? absl::OkStatus() : ErrnoToStatus(error, "interrupted");
    request.Finish(end).IgnoreError();
  }
  constexpr std::string_view kEvent = R"("ev":")";
  std::vector<std::string> events;
  for (const std::string &line : Lines(d)) {
    std::string_view rest = line;
    rest.remove_prefix(rest.find(kEvent) + kEvent.size());
    events.emplace_back(rest.substr(0, rest.find('"')));
  }
  EXPECT_THAT(
      events,
      ElementsAre("begin", "list_resolve", "probe", "resolve_commit",
                  "list_resolve", "probe", "resolve_commit",
                  "interrupt_arrives", "list_check", "reply", "list_resolve",
                  "probe", "resolve_commit", "list_resolve", "probe",
                  "resolve_commit", "interrupt_arrives", "unexplained"));
}

// A mutation has no interruption point in the model, so an interrupt that is
// seen amid it is no line.
TEST_F(TraceRecorderTest, AnInterruptAmidAMutationIsNoLine) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(InodeId d, MakeDir(kRootInode, "d", 10));
  StartTrace();
  {
    RequestScope request(*ctx_.events, ctx_,
                         {.op = Op::kMkdir, .ino = d, .name = "y"});
    ASSERT_OK_AND_ASSIGN(Mutation mutation, BeginCreate(ctx_, d, "y"));
    ctx_.events->Interrupted(ctx_);
    mutation.End();
    request.Finish(ErrnoToStatus(EIO, "x")).IgnoreError();
  }
  EXPECT_THAT(Lines(d), Not(Contains(HasSubstr("\"ev\":\"interrupt"))));
}

// A reply line carries the errno its frame returned, for formal/Trace.tla's
// T_Reply to compare with what the model's request replied (step 12.7b): 0
// for a getattr answered from valid attributes.
TEST_F(TraceRecorderTest, ReplyLineCarriesTheFramesErrno) {
  ASSERT_OK_AND_ASSIGN(InodeId d, MakeDir(kRootInode, "d", 10));
  StartTrace();
  {
    RequestScope request(*ctx_.events, ctx_, {.op = Op::kGetattr, .ino = d});
    Scope getattr(*ctx_.events, ctx_, &ProtocolEvents::GetattrBegin,
                  &ProtocolEvents::GetattrEnd, d, true);
  }
  EXPECT_THAT(Lines(d),
              Contains(HasSubstr("\"ev\":\"reply\",\"p\":\"p1\",\"errno\":0")));
}

// A request's reply line carries the errno the request sent (Replied), not
// only its frame's status: an unlink whose resolve found nothing replies
// ENOENT itself and returns OK (step 12.7b).
TEST_F(TraceRecorderTest, ReplyLineCarriesTheErrnoSent) {
  ASSERT_OK_AND_ASSIGN(InodeId d, MakeDir(kRootInode, "d", 10));
  StartTrace();
  {
    RequestScope request(*ctx_.events, ctx_,
                         {.op = Op::kUnlink, .ino = d, .name = "x"});
    {
      Scope lookup(*ctx_.events, ctx_, &ProtocolEvents::LookupBegin,
                   &ProtocolEvents::LookupEnd, d, std::string_view("x"));
      ctx_.events->LookupDecided(ctx_, d, "x", LookupOutcome::kNegative, 0);
      ctx_.events->LookupAnswered(ctx_, d, "x", LookupAnswer::kNegative, 0);
    }
    ctx_.events->NameResolved(ctx_, d, "x", false);
    ctx_.events->Replied(ctx_, ENOENT);
  }
  EXPECT_THAT(Lines(d),
              Contains(HasSubstr("\"ev\":\"reply\",\"p\":\"p1\",\"errno\":2")));
  // A handler that returns OK without replying (~FuseRequest then sends
  // ECOMM, which no model request replies): unexplained, not a reply.
  {
    RequestScope request(*ctx_.events, ctx_, {.op = Op::kGetattr, .ino = d});
    Scope getattr(*ctx_.events, ctx_, &ProtocolEvents::GetattrBegin,
                  &ProtocolEvents::GetattrEnd, d, true);
    ctx_.events->Replied(ctx_, kNotReplied);
  }
  const std::vector<std::string> lines = Lines(d);
  EXPECT_THAT(lines.back(), AllOf(HasSubstr("\"ev\":\"unexplained\""),
                                  HasSubstr("without replying")))
      << "the getattr that sent no reply";
  EXPECT_THAT(lines, Not(Contains(HasSubstr("\"errno\":-1"))));
}

// A create whose syscall succeeded but whose probe found the new name gone
// replies ENOENT, which the model's guards make unreachable (only an
// out-of-band change can do it): its trace is cut there, not ended with a
// reply line that ReplyObservable would reject (step 12.7b).
TEST_F(TraceRecorderTest, CreateWhoseNewNameVanishedIsCut) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(InodeId d, MakeDir(kRootInode, "d", 10));
  StartTrace();
  {
    RequestScope request(*ctx_.events, ctx_,
                         {.op = Op::kMkdir, .ino = d, .name = "y"});
    ASSERT_OK_AND_ASSIGN(Mutation mutation, BeginCreate(ctx_, d, "y"));
    ctx_.events->MutationSyscallStarting(ctx_);
    ctx_.events->MutationSyscall(ctx_, absl::OkStatus());
    ctx_.events->NewChildProbed(ctx_, d, "y", NameProbe{});
    mutation.End();
    request.Finish(ErrnoToStatus(ENOENT, "vanished")).IgnoreError();
  }
  const std::vector<std::string> lines = Lines(d);
  EXPECT_THAT(lines, Not(Contains(HasSubstr("\"ev\":\"reply\""))));
  EXPECT_THAT(lines, Contains(AllOf(HasSubstr("\"ev\":\"cut\""),
                                    HasSubstr("out-of-band: the new name"))));
}

// A lookup request's reply line carries what LookupOrPopulate answered
// ("ans": "neg", or the object's key), which T_Reply compares with the
// model's reply (step 12.7b).
TEST_F(TraceRecorderTest, LookupReplyLineCarriesItsAnswer) {
  ASSERT_OK_AND_ASSIGN(InodeId d, MakeDir(kRootInode, "d", 10));
  StartTrace();
  {
    RequestScope request(*ctx_.events, ctx_,
                         {.op = Op::kLookup, .ino = d, .name = "x"});
    Scope lookup(*ctx_.events, ctx_, &ProtocolEvents::LookupBegin,
                 &ProtocolEvents::LookupEnd, d, std::string_view("x"));
    ctx_.events->LookupDecided(ctx_, d, "x", LookupOutcome::kNegative, 0);
    ctx_.events->LookupAnswered(ctx_, d, "x", LookupAnswer::kNegative, 0);
  }
  EXPECT_THAT(Lines(d),
              Contains(AllOf(HasSubstr("\"ev\":\"reply\""),
                             HasSubstr("\"errno\":0,\"ans\":\"neg\""))));
}

// Birth-time design note T22 (C8): a lookup's answer key tells a row whose
// birth time is NULL (unknown) from one whose is 0,0 (the epoch, R1): the
// two keys differ. Today KeyOf reads both through BtimeOrZero and spells
// them "k:<ino>.0.0". The row's btime is set through SQL, as the note says;
// the key is reached through the reply line's "ans" (LookupAnswered).
TEST_F(TraceRecorderTest, KeyTellsAnUnknownBirthTimeFromEpochZero) {
  ASSERT_OK_AND_ASSIGN(InodeId d, MakeDir(kRootInode, "d", 10));
  ASSERT_OK_AND_ASSIGN(InodeId f, Make(80, S_IFREG | 0644));
  ASSERT_THAT(LinkDentry(ctx_, d, "f", f), IsOk());
  std::vector<std::string> answers;
  for (std::string_view btime : {"NULL, btime_ns = NULL", "0, btime_ns = 0"}) {
    ASSERT_THAT(db_.ExecScript(absl::StrCat(
                    "UPDATE inodes SET btime_s = ", btime, " WHERE id = ", f)),
                IsOk());
    // A new trace per reading: a row changed under a running trace is
    // an unexplained change and cuts it.
    StartTrace();
    RequestScope request(*ctx_.events, ctx_,
                         {.op = Op::kLookup, .ino = d, .name = "f"});
    Scope lookup(*ctx_.events, ctx_, &ProtocolEvents::LookupBegin,
                 &ProtocolEvents::LookupEnd, d, std::string_view("f"));
    ctx_.events->LookupDecided(ctx_, d, "f", LookupOutcome::kFound, f);
    ctx_.events->LookupAnswered(ctx_, d, "f", LookupAnswer::kFound, f);
  }
  for (const std::string &line : Lines(d)) {
    constexpr std::string_view kAns = R"("ans":")";
    size_t at = line.find(kAns);
    if (at != std::string::npos) {
      size_t start = at + kAns.size();
      answers.push_back(line.substr(start, line.find('"', start) - start));
    }
  }
  ASSERT_THAT(answers, SizeIs(2));
  EXPECT_NE(answers[0], answers[1]);
}

// --- Startup lines ---------------------------------------------------------

// A start in the same process after a clean shutdown (FinishRun, then
// StartRun): the start's lines carry the directory's state, so the clean
// flag StartRun clears is the start_run line's, not an unexplained change.
TEST_F(TraceRecorderTest, StartAfterACleanShutdownExplainsTheClearedFlag) {
  ASSERT_OK_AND_ASSIGN(InodeId d, MakeDir(kRootInode, "d", 70));
  ASSERT_THAT(SetCleanShutdown(db_, true), IsOk());
  StartTrace();
  recorder_->RunStarting(ctx_);
  recorder_->Recovered(ctx_);
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());
  recorder_->RunStarted(ctx_);
  Tick();
  EXPECT_THAT(Lines(d), Contains(HasSubstr("\"ev\":\"start_run\"")));
  EXPECT_THAT(Lines(d), Not(Contains(HasSubstr("\"ev\":\"unexplained\""))));
}

// The last recover line of `lines`, or "" if none.
std::string LastRecoverLine(const std::vector<std::string> &lines) {
  std::string last;
  for (const std::string &line : lines) {
    if (absl::StrContains(line, R"("ev":"recover")")) last = line;
  }
  return last;
}

// A start's late closes, by what they read against the copies their opens
// kept (formal/Trace.tla, TraceLateClose; row F3022): every file as it was is
// "same"; one that changed, or whose hold has no copy, makes it "moved",
// whatever a later one found; a hold ended with nothing read says nothing;
// one that stays is kept for a dead connection ("dead_open": TraceDeadOpen),
// its file's key among those that were dirty.
TEST_F(TraceRecorderTest, ARecoverLineSaysWhatTheLateClosesFound) {
  constexpr uint64_t kDirIno = 75;
  constexpr uint64_t kFIno = 76;
  constexpr uint64_t kGIno = 77;
  constexpr uint16_t kFileMode = S_IFREG | 0644;
  ASSERT_OK_AND_ASSIGN(InodeId d, MakeDir(kRootInode, "d", kDirIno));
  ASSERT_OK_AND_ASSIGN(InodeId f, Make(kFIno, kFileMode));
  ASSERT_OK_AND_ASSIGN(InodeId g, Make(kGIno, kFileMode));
  struct statx f_was = Stx(kFIno, kFileMode);
  struct statx g_was = Stx(kGIno, kFileMode);
  struct statx f_read = f_was;
  f_read.stx_atime.tv_sec = 1;
  // f and g held over the last run's end, f with a copy if `copied`; the
  // start's close of f reads `found`, and g's reads g as it was; with no
  // `found`, f's reads nothing and g stays held.
  struct Case {
    bool copied = false;
    std::optional<struct statx> found;
    // What the line has from its keys to its "db".
    std::string_view fields;
  };
  std::vector<Case> cases = {
      {.copied = true, .found = f_was, .fields = R"([],"late_close":"same")"},
      {.copied = true, .found = f_read, .fields = R"([],"late_close":"moved")"},
      {.copied = false, .found = f_was, .fields = R"([],"late_close":"moved")"},
      {.copied = true,
       .found = std::nullopt,
       .fields = R"(["k:77.1077.7"],"dead_open":true)"},
  };
  for (const Case &c : cases) {
    ASSERT_THAT(EndHold(ctx_, f), IsOk());
    ASSERT_THAT(EndHold(ctx_, g), IsOk());
    ASSERT_THAT(UpdateAttr(ctx_, f, f_was), IsOk());
    ASSERT_THAT(UpdateAttr(ctx_, g, g_was), IsOk());
    if (!c.copied) ASSERT_THAT(MarkAttrsUnknown(ctx_, f), IsOk());
    ASSERT_THAT(HoldInode(ctx_, f), IsOk());
    ASSERT_THAT(HoldInode(ctx_, g), IsOk());
    StartTrace();
    recorder_->RunStarting(ctx_);
    if (c.found.has_value()) {
      ASSERT_THAT(UpdateAttr(ctx_, f, *c.found), IsOk());
      ASSERT_THAT(UpdateAttr(ctx_, g, g_was), IsOk());
      ASSERT_THAT(EndHold(ctx_, g), IsOk());
    }
    ASSERT_THAT(EndHold(ctx_, f), IsOk());
    recorder_->Recovered(ctx_);
    EXPECT_THAT(
        LastRecoverLine(Lines(d)),
        HasSubstr(absl::StrCat(R"("dirty_keys":)", c.fields, R"(,"db":)")));
  }
}

// The end of the start's probe (step 12.6b): a line of every directory
// (dcfs.tla's ProbesDone); the recovered rows stay dirty.
TEST_F(TraceRecorderTest, RecoveryDoneIsALineOfEveryDirectory) {
  ASSERT_OK_AND_ASSIGN(InodeId d, MakeDir(kRootInode, "d", 74));
  const InodeId dirty[] = {d};
  ASSERT_THAT(MarkDirty(ctx_, dirty), IsOk());
  StartTrace();
  recorder_->RunStarting(ctx_);
  recorder_->Recovered(ctx_);
  recorder_->RunStarted(ctx_);
  recorder_->RecoveryDone(ctx_);
  Tick();
  const std::vector<std::string> lines = Lines(d);
  ASSERT_THAT(lines, Not(::testing::IsEmpty()));
  EXPECT_THAT(lines.back(), AllOf(HasSubstr("\"ev\":\"recovery_done\""),
                                  HasSubstr("\"dirty\":true")));
  EXPECT_THAT(lines, Not(Contains(HasSubstr("\"ev\":\"unexplained\""))));
}

// --- Nodeids' lifetime traces (formal/lifetime.tla) ----------------------

// What DirCacheFS reports it keeps for a nodeid after a step.
Lifetime Kept(uint64_t lookups, int refs = 0,
              Lifetime::Written written = Lifetime::Written::kNo,
              bool removed = false) {
  return {
      .lookups = lookups, .removed = removed, .written = written, .refs = refs};
}

void Step(TraceRecorder &recorder, Context &ctx, InodeId id, LifetimeStep step,
          uint64_t arg, const Lifetime &after) {
  recorder.LifetimeChanged(ctx, id, step, arg, [&] { return after; });
}

// A nodeid's trace begins at the lookup dcfs counts first (lookups_ from 0
// to 1), in the state it had before it (the model's initial state: no
// lookup, nothing kept, its row as the database has it); one first seen
// with lookups counted already is not traced, and nothing is unless the
// recorder was made with `lifetimes`.
TEST_F(TraceRecorderTest, LifetimeTraceBeginsAtTheFirstCountedLookup) {
  ASSERT_OK_AND_ASSIGN(InodeId f, Make(60, S_IFREG | 0644));
  ASSERT_OK_AND_ASSIGN(InodeId g, Make(61, S_IFREG | 0644));
  StartTrace(/*files=*/true, /*lifetimes=*/false);
  Step(*recorder_, ctx_, f, LifetimeStep::kLookup, 0, Kept(1));
  EXPECT_THAT(LifeLines(f), IsEmpty());

  StartTrace(/*files=*/false, /*lifetimes=*/true);
  Step(*recorder_, ctx_, f, LifetimeStep::kLookup, 0, Kept(2));
  Step(*recorder_, ctx_, f, LifetimeStep::kForgot, 2, Kept(0));
  EXPECT_THAT(LifeLines(f), IsEmpty());

  Step(*recorder_, ctx_, g, LifetimeStep::kLookup, 0, Kept(1));
  Step(*recorder_, ctx_, g, LifetimeStep::kOpened, 1,
       Kept(1, 1, Lifetime::Written::kNoFd));
  Step(*recorder_, ctx_, g, LifetimeStep::kReleased, 1,
       Kept(1, 0, Lifetime::Written::kHeld));
  Step(*recorder_, ctx_, g, LifetimeStep::kForgot, 1, Kept(0));
  const std::vector<std::string> lines = LifeLines(g);
  ASSERT_EQ(lines.size(), 5u);
  EXPECT_THAT(lines[0], AllOf(HasSubstr("\"ev\":\"begin\""),
                              HasSubstr("\"st\":{\"lk\":0,\"rec\":false,"
                                        "\"wr\":\"no\",\"refs\":0,\"row\":true,"
                                        "\"nl0\":false}")));
  EXPECT_THAT(lines[1], AllOf(HasSubstr("\"ev\":\"lookup\",\"via\":\"lookup\""),
                              HasSubstr("\"st\":{\"lk\":1,\"rec\":false,"
                                        "\"wr\":\"no\",\"refs\":0,\"row\":true,"
                                        "\"nl0\":false}")));
  EXPECT_THAT(lines[2], AllOf(HasSubstr("\"ev\":\"open\",\"w\":true"),
                              HasSubstr("\"wr\":\"nofd\",\"refs\":1")));
  EXPECT_THAT(lines[3], AllOf(HasSubstr("\"ev\":\"release\",\"w\":true"),
                              HasSubstr("\"wr\":\"held\",\"refs\":0")));
  EXPECT_THAT(lines[4], AllOf(HasSubstr("\"ev\":\"forget\",\"n\":1,"
                                        "\"batch\":false"),
                              HasSubstr("\"lk\":0,")));
}

// A CREATE or TMPFILE begins its nodeid's trace before the row it made
// (the model's Create and Tmpfile make it); a stub's nodeid is not traced.
TEST_F(TraceRecorderTest, LifetimeTraceOfACreatedNodeidBeginsWithoutItsRow) {
  ASSERT_OK_AND_ASSIGN(InodeId f, Make(62, S_IFREG | 0644));
  StartTrace(/*files=*/false, /*lifetimes=*/true);
  Step(*recorder_, ctx_, f, LifetimeStep::kCreated, 0, Kept(1, 1));
  const std::vector<std::string> lines = LifeLines(f);
  ASSERT_EQ(lines.size(), 2u);
  EXPECT_THAT(lines[0], AllOf(HasSubstr("\"ev\":\"begin\""),
                              HasSubstr("\"row\":false,\"nl0\":false}")));
  EXPECT_THAT(lines[1], AllOf(HasSubstr("\"ev\":\"create\",\"w\":false"),
                              HasSubstr("\"refs\":1,\"row\":true,")));

  constexpr InodeId kStub = -5;
  Step(*recorder_, ctx_, kStub, LifetimeStep::kLookup, 0, Kept(1));
  EXPECT_THAT(LifeLines(kStub), IsEmpty());
}

// How an entry reply handed the nodeid out, from the request it answered:
// a LINK (the model's Link), a LOOKUP of "." or ".." (no name of the
// object), or by a name.
TEST_F(TraceRecorderTest, LifetimeLookupSaysWhichRequestHandedItOut) {
  // chosen: the third of the three lookups this test steps through.
  constexpr uint64_t kThirdLookup = 3;
  ASSERT_OK_AND_ASSIGN(InodeId f, Make(63, S_IFREG | 0644));
  StartTrace(/*files=*/false, /*lifetimes=*/true);
  {
    RequestScope scope(*ctx_.events, ctx_,
                       {.op = Op::kLookup, .ino = f, .name = "."});
    Step(*recorder_, ctx_, f, LifetimeStep::kLookup, 0, Kept(1));
  }
  {
    RequestScope scope(*ctx_.events, ctx_,
                       {.op = Op::kLinkTmpfile,
                        .ino = f,
                        .newparent = kRootInode,
                        .newname = "n"});
    Step(*recorder_, ctx_, f, LifetimeStep::kLookup, 0, Kept(2));
  }
  {
    RequestScope scope(*ctx_.events, ctx_,
                       {.op = Op::kReaddirplus, .ino = kRootInode});
    Step(*recorder_, ctx_, f, LifetimeStep::kLookup, 0, Kept(kThirdLookup));
  }
  const std::vector<std::string> lines = LifeLines(f);
  ASSERT_EQ(lines.size(), 4u);
  EXPECT_THAT(lines[1], HasSubstr("\"via\":\"dot\""));
  EXPECT_THAT(lines[2], HasSubstr("\"via\":\"link\""));
  EXPECT_THAT(lines[3], HasSubstr("\"via\":\"lookup\""));
}

// A removal's phase 3, a FORGET_MULTI's entry, DESTROY, and a start after a
// crash: each a line of every nodeid trace it concerns (the last two of
// all of them), the run's lines with the row as the database has it.
TEST_F(TraceRecorderTest, LifetimeRemovalBatchDestroyAndRestartLines) {
  ASSERT_OK_AND_ASSIGN(InodeId f, Make(64, S_IFREG | 0644));
  StartTrace(/*files=*/false, /*lifetimes=*/true);
  Step(*recorder_, ctx_, f, LifetimeStep::kLookup, 0, Kept(1));
  Step(*recorder_, ctx_, f, LifetimeStep::kLookup, 0, Kept(2));
  ASSERT_THAT(DeleteInode(ctx_, f), IsOk());
  Step(*recorder_, ctx_, f, LifetimeStep::kRemoved, 1,
       Kept(2, 0, Lifetime::Written::kNo, /*removed=*/true));
  Step(*recorder_, ctx_, f, LifetimeStep::kForgotInBatch, 1,
       Kept(1, 0, Lifetime::Written::kNo, /*removed=*/true));
  recorder_->Destroyed(ctx_);
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());
  recorder_->RunStarting(ctx_);
  recorder_->RunStarted(ctx_);
  Step(*recorder_, ctx_, f, LifetimeStep::kProbed, 1, Kept(0));
  const std::vector<std::string> lines = LifeLines(f);
  ASSERT_EQ(lines.size(), 9u);
  EXPECT_THAT(lines[8], AllOf(HasSubstr("\"ev\":\"probe\",\"gone\":true"),
                              HasSubstr("\"lk\":0,")));
  EXPECT_THAT(lines[3], AllOf(HasSubstr("\"ev\":\"removed\",\"held\":true"),
                              HasSubstr("\"lk\":2,\"rec\":true,"),
                              HasSubstr("\"row\":false,")));
  EXPECT_THAT(lines[4], HasSubstr("\"ev\":\"forget\",\"n\":1,"
                                  "\"batch\":true"));
  EXPECT_THAT(lines[5], AllOf(HasSubstr("\"ev\":\"destroy\""),
                              HasSubstr("\"st\":{\"row\":false,"
                                        "\"nl0\":false}")));
  EXPECT_THAT(lines[6], HasSubstr("\"ev\":\"crash\""));
  EXPECT_THAT(lines[7], AllOf(HasSubstr("\"ev\":\"start\""),
                              HasSubstr("\"st\":{\"row\":false,"
                                        "\"nl0\":false}")));
}

// --- Nodeids' identity traces (formal/ident.tla) ------------------------

// An identity trace begins at the entry reply dcfs counts first, and only
// with `identities`; each reply carries the generation the row has (as a
// string: a uint32), each FORGET the lookups left, and a stub is not
// traced.
TEST_F(TraceRecorderTest, IdentityTraceRecordsRepliesAndForgets) {
  ASSERT_OK_AND_ASSIGN(InodeId f, Make(70, S_IFREG | 0644));
  ASSERT_OK_AND_ASSIGN(uint32_t gen, GetGeneration(ctx_, f));
  StartTrace(/*files=*/false, /*lifetimes=*/true, /*identities=*/false);
  Step(*recorder_, ctx_, f, LifetimeStep::kLookup, 0, Kept(1));
  EXPECT_THAT(IdentLines(f), IsEmpty());

  StartTrace(/*files=*/false, /*lifetimes=*/false, /*identities=*/true);
  Step(*recorder_, ctx_, f, LifetimeStep::kLookup, 0, Kept(1));
  Step(*recorder_, ctx_, f, LifetimeStep::kLookup, 0, Kept(2));
  Step(*recorder_, ctx_, f, LifetimeStep::kOpened, 0, Kept(2, 1));
  Step(*recorder_, ctx_, f, LifetimeStep::kForgot, 2, Kept(0));
  constexpr InodeId kStub = -5;
  Step(*recorder_, ctx_, kStub, LifetimeStep::kLookup, 0, Kept(1));
  EXPECT_THAT(IdentLines(kStub), IsEmpty());
  const std::vector<std::string> lines = IdentLines(f);
  ASSERT_EQ(lines.size(), 4u);
  EXPECT_THAT(lines[0],
              AllOf(HasSubstr("\"ev\":\"begin\""),
                    HasSubstr("\"st\":{\"row\":true,\"bt\":\"known\"}")));
  const std::string reply =
      absl::StrCat(R"("ev":"reply","via":"lookup","fgen":")", gen, "\"");
  EXPECT_THAT(
      lines[1],
      AllOf(HasSubstr(reply),
            HasSubstr("\"st\":{\"row\":true,\"bt\":\"known\",\"lk\":1}")));
  EXPECT_THAT(lines[2],
              HasSubstr("\"st\":{\"row\":true,\"bt\":\"known\",\"lk\":2}"));
  EXPECT_THAT(
      lines[3],
      AllOf(HasSubstr("\"ev\":\"forget\""),
            HasSubstr("\"st\":{\"row\":true,\"bt\":\"known\",\"lk\":0}")));
}

// A reopen by handle is a resolve line: its outcome, and how what it
// reached compares with the row (the inode number, and the generation and
// birth time where both sides know them); a row that goes is a gone line,
// and DESTROY and a start are the run's lines.
TEST_F(TraceRecorderTest, IdentityTraceRecordsResolutionsAndRowsGoing) {
  // chosen: the file's inode and birth time (as Stx gives them), another
  // inode, a nanosecond and generations that differ from the row's. A row's
  // generation is nonzero (docs/design.md, "Generations").
  constexpr uint64_t kFileIno = 71;
  constexpr uint64_t kOtherIno = 72;
  constexpr int64_t kFileBtimeSec =
      kBtimeBaseSec + static_cast<int64_t>(kFileIno);
  constexpr uint64_t kRowGen = 5;
  constexpr uint64_t kOtherGen = 6;
  constexpr int64_t kOtherBtimeNsec = 8;
  ASSERT_OK_AND_ASSIGN(InodeId f, Make(kFileIno, S_IFREG | 0644));
  StartTrace(/*files=*/false, /*lifetimes=*/false, /*identities=*/true);
  Step(*recorder_, ctx_, f, LifetimeStep::kLookup, 0, Kept(1));
  recorder_->IdentityResolved(ctx_, f,
                              {.outcome = IdentityCheck::Outcome::kServed,
                               .row_ino = kFileIno,
                               .row_gen = 0,
                               .row_btime_known = true,
                               .row_btime_sec = kFileBtimeSec,
                               .row_btime_nsec = kBtimeNsec,
                               .found_ino = kFileIno,
                               .found_gen = 0,
                               .found_btime_known = true,
                               .found_btime_sec = kFileBtimeSec,
                               .found_btime_nsec = kBtimeNsec});
  recorder_->IdentityResolved(ctx_, f,
                              {.outcome = IdentityCheck::Outcome::kMismatch,
                               .row_ino = kFileIno,
                               .row_gen = kRowGen,
                               .row_btime_known = true,
                               .row_btime_sec = kFileBtimeSec,
                               .row_btime_nsec = kBtimeNsec,
                               .found_ino = kFileIno,
                               .found_gen = kOtherGen,
                               .found_btime_known = true,
                               .found_btime_sec = kFileBtimeSec,
                               .found_btime_nsec = kOtherBtimeNsec});
  recorder_->IdentityResolved(ctx_, f,
                              {.outcome = IdentityCheck::Outcome::kMismatch,
                               .row_ino = kFileIno,
                               .row_gen = kRowGen,
                               .row_btime_known = true,
                               .row_btime_sec = kFileBtimeSec,
                               .row_btime_nsec = kBtimeNsec,
                               .found_ino = kOtherIno,
                               .found_gen = 0,
                               .found_btime_known = false});
  recorder_->IdentityResolved(
      ctx_, f,
      {.outcome = IdentityCheck::Outcome::kStaleHandle, .row_ino = kFileIno});
  ASSERT_THAT(DeleteInode(ctx_, f), IsOk());
  recorder_->Destroyed(ctx_);
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());
  recorder_->RunStarting(ctx_);
  recorder_->RunStarted(ctx_);
  const std::vector<std::string> lines = IdentLines(f);
  ASSERT_EQ(lines.size(), 10u);
  EXPECT_THAT(lines[2], HasSubstr("\"ev\":\"resolve\",\"outcome\":\"served\","
                                  "\"ino\":\"same\",\"gen\":\"unknown\","
                                  "\"bt\":\"same\",\"st\":{\"row\":true,"
                                  "\"bt\":\"known\"}"));
  EXPECT_THAT(lines[3], HasSubstr("\"outcome\":\"mismatch\",\"ino\":\"same\","
                                  "\"gen\":\"other\",\"bt\":\"other\""));
  EXPECT_THAT(lines[4], HasSubstr("\"outcome\":\"mismatch\",\"ino\":\"other\","
                                  "\"gen\":\"unknown\",\"bt\":\"unknown\""));
  EXPECT_THAT(lines[5], HasSubstr("\"outcome\":\"stale_handle\","));
  EXPECT_THAT(lines[6], AllOf(HasSubstr("\"ev\":\"gone\""),
                              HasSubstr("\"st\":{\"row\":false}")));
  EXPECT_THAT(lines[7], HasSubstr("\"ev\":\"destroy\""));
  EXPECT_THAT(lines[8], HasSubstr("\"ev\":\"crash\""));
  EXPECT_THAT(lines[9], AllOf(HasSubstr("\"ev\":\"start\""),
                              HasSubstr("\"st\":{\"row\":false}")));
}

// A nodeid that is an inode number comes back for another directory once the
// first one's row has gone. That one has a trace of its own, also where the
// first one's had ended in a cut.
TEST_F(TraceRecorderTest, ADirectoryWithAnEarlierOnesNodeidHasItsOwnTrace) {
  // chosen: no row's inode number.
  constexpr uint64_t kIno = 77;
  ASSERT_OK_AND_ASSIGN(InodeId d, MakeDir(kRootInode, "first", kIno));
  StartTrace();
  // A mutation of the directory itself, which the model does not have.
  {
    RequestScope scope(*ctx_.events, ctx_, {.op = Op::kSetattr, .ino = d});
    ctx_.events->MutationBegun(
        ctx_, [d](absl::FunctionRef<void(InodeId)> each) { each(d); },
        /*synced=*/true);
  }
  Tick();
  ASSERT_THAT(DeleteInode(ctx_, d), IsOk());
  Tick();
  ASSERT_THAT(
      db_.Exec(absl::StrCat("INSERT INTO inodes (id, backing_ino, backing_gen, "
                            "fuse_gen, mode) VALUES (",
                            d, ", ", kIno, ", 1, 1, ", S_IFDIR | 0755, ")")),
      IsOk());
  ASSERT_THAT(LinkDentry(ctx_, kRootInode, "second", d), IsOk());
  ASSERT_THAT(MarkDirComplete(ctx_, d, false), IsOk());
  Tick();
  EXPECT_THAT(LinesWithPrefix(absl::StrCat("DCFS-TRACE test ", d, ".2 ")),
              Contains(HasSubstr("\"ev\":\"begin\"")));
}

// --- A daemon process of a guest boot (main_recorder.cc) -----------------

// The "ev" of each line.
std::vector<std::string> Evs(const std::vector<std::string> &lines) {
  constexpr std::string_view kEvKey = R"("ev":")";
  std::vector<std::string> evs;
  for (const std::string &line : lines) {
    size_t at = line.find(kEvKey);
    if (at == std::string::npos) continue;
    size_t start = at + kEvKey.size();
    evs.push_back(line.substr(start, line.find('"', start) - start));
  }
  return evs;
}

class DaemonProcessTest : public TraceRecorderTest {
 protected:
  void SetUp() override {
    TraceRecorderTest::SetUp();
    // A cache database in a file, as the daemon's (its name names the
    // traces): beside the trace file, "<path_>_cache.db".
    ASSERT_OK_AND_ASSIGN(
        db_,
        sqlite3::ConnectionFactory{.path = absl::StrCat(path_, "_cache.db")}
            .Open());
    ASSERT_THAT(Migrate(db_, RootIdentity{.source = Source(),
                                          .backing_ino = 2,
                                          .btime = std::nullopt}),
                IsOk());
  }

  // Starts a daemon process's recorder, as main_recorder.cc makes it, and
  // its run (StartRun's events); `clean`: whether the last run's shutdown
  // was clean.
  void StartProcess(bool clean) {
    ASSERT_THAT(SetCleanShutdown(db_, clean), IsOk());
    recorder_ = std::make_unique<TraceRecorder>(
        fd_, "test", /*files=*/true, /*lifetimes=*/true, /*identities=*/true,
        /*directories=*/true, Daemon());
    ctx_.events = recorder_.get();
    recorder_->RunStarting(ctx_);
    recorder_->Recovered(ctx_);
    recorder_->RunStarted(ctx_);
  }

  // As main_recorder.cc makes it, with the run numbers beside the trace.
  TraceRecorder::DaemonProcess Daemon() const {
    return {.run_dir = absl::StrCat(path_, "_runs")};
  }

  // The lines of kind `tag` (DCFS-LIFE, ...) of `id` in this database's
  // traces.
  std::vector<std::string> Of(std::string_view tag, InodeId id) {
    return LinesWithPrefix(
        absl::StrCat(tag, " ",
                     TraceRecorder::DatabaseTraceName(
                         "test", absl::StrCat(path_, "_cache.db")),
                     " ", id, " "));
  }
};

// A boot's daemon processes all append to one file, and a boot may use
// several cache databases (lifecycle_test does), each with its own root of
// nodeid 1: each database's traces are named by it, the given name and the
// database's path.
TEST_F(DaemonProcessTest, TracesAreNamedByTheCacheDatabase) {
  StartProcess(/*clean=*/true);
  EXPECT_THAT(Of("DCFS-TRACE", kRootInode),
              Contains(HasSubstr("\"ev\":\"begin\"")));
  EXPECT_THAT(LinesWithPrefix("DCFS-TRACE test "), IsEmpty());
}

// The whole path names the traces: two databases of one file name in two
// directories are two traces; a byte a trace name may not have is '_'.
TEST(DatabaseTraceNameTest, IsTheWholePathMadeSafe) {
  EXPECT_EQ(TraceRecorder::DatabaseTraceName("e2e", "/a/x.db"), "e2e:/a/x.db");
  EXPECT_NE(TraceRecorder::DatabaseTraceName("e2e", "/a/x.db"),
            TraceRecorder::DatabaseTraceName("e2e", "/b/x.db"));
  // Injectively: '_' and each byte a trace name may not have are '_' and
  // two hex digits, so "/c d" and "/c_d" are two names.
  EXPECT_EQ(TraceRecorder::DatabaseTraceName("e2e", "/c d/x@y_z.db"),
            "e2e:/c_20d/x_40y_5fz.db");
  EXPECT_NE(TraceRecorder::DatabaseTraceName("e2e", "/c d"),
            TraceRecorder::DatabaseTraceName("e2e", "/c_d"));
}

// The run counter's file, one per database, is named by the whole path
// injectively too ('/' escaped as well): /cache/a/x.db and /cache/a_x.db
// keep two counters.
TEST(DatabaseTraceNameTest, TheRunCounterIsNamedInjectively) {
  EXPECT_NE(TraceRecorder::RunCounterName("/cache/a/x.db"),
            TraceRecorder::RunCounterName("/cache/a_x.db"));
  EXPECT_EQ(TraceRecorder::RunCounterName("/cache/a_x.db"),
            "_2fcache_2fa_5fx.db");
}

// A file with two present names: its path is the first in (parent, name)
// order, whichever row the cache made first.
TEST_F(TraceRecorderTest, APathOfAFileWithTwoNamesIsTheFirstInOrder) {
  ASSERT_OK_AND_ASSIGN(InodeId d1, MakeDir(kRootInode, "d1", 10));
  ASSERT_OK_AND_ASSIGN(InodeId f, Make(20, S_IFREG | 0644));
  ASSERT_THAT(LinkDentry(ctx_, d1, "b", f), IsOk());
  ASSERT_THAT(LinkDentry(ctx_, d1, "a", f), IsOk());
  StartTrace(/*files=*/true);
  recorder_->FileOpened(ctx_, f, O_RDWR, /*shared=*/false, absl::OkStatus(),
                        WithWriteFd(1, 1));
  recorder_->FileOpened(ctx_, f, O_WRONLY, /*shared=*/true,
                        ErrnoToStatus(ESTALE, "gone"), WithWriteFd(1, 1));
  EXPECT_THAT(FileLines(f), Contains(AllOf(HasSubstr("\"ev\":\"cut\""),
                                           HasSubstr("\"path\":\"/d1/a\""))));
}

// Each daemon process of a database stamps its lines with its run number,
// one more than the last process's (the splitter starts a file's trace
// again only where the run changes, tools/trace_validate.cc).
TEST_F(DaemonProcessTest, EachProcessStampsItsLinesWithItsRunNumber) {
  ASSERT_OK_AND_ASSIGN(InodeId f, Make(92, S_IFREG | 0644));
  StartProcess(/*clean=*/true);
  Step(*recorder_, ctx_, f, LifetimeStep::kLookup, 0, Kept(1));
  StartProcess(/*clean=*/false);
  Step(*recorder_, ctx_, f, LifetimeStep::kLookup, 0, Kept(1));
  std::vector<std::string> lines = Of("DCFS-LIFE", f);
  ASSERT_THAT(Evs(lines),
              ::testing::ElementsAre("restart", "start", "begin", "lookup",
                                     "crash", "start", "begin", "lookup"));
  for (size_t i = 0; i < lines.size(); ++i) {
    EXPECT_THAT(lines[i], HasSubstr(i < 4 ? "{\"run\":1," : "{\"run\":2,"))
        << i;
  }
}

// A cut line says where the trace was: the path of its directory, or file,
// where the trace began (CheckCutList keys a cut on it, not on an inode
// number, which the order of a listing decides).
TEST_F(TraceRecorderTest, ACutLineCarriesThePathWhereItsTraceBegan) {
  ASSERT_OK_AND_ASSIGN(InodeId d1, MakeDir(kRootInode, "d1", 10));
  ASSERT_OK_AND_ASSIGN(InodeId f, Make(20, S_IFREG | 0644));
  ASSERT_THAT(LinkDentry(ctx_, d1, "f", f), IsOk());
  StartTrace(/*files=*/true);
  recorder_->FileOpened(ctx_, f, O_RDWR, /*shared=*/false, absl::OkStatus(),
                        WithWriteFd(1, 1));
  recorder_->FileOpened(ctx_, f, O_WRONLY, /*shared=*/true,
                        ErrnoToStatus(ESTALE, "gone"), WithWriteFd(1, 1));
  EXPECT_THAT(FileLines(f), Contains(AllOf(HasSubstr("\"ev\":\"cut\""),
                                           HasSubstr("\"path\":\"/d1/f\""))));
  ASSERT_THAT(InvalidateInode(ctx_, f), IsOk());
  Tick();
  EXPECT_THAT(Lines(d1), Contains(AllOf(HasSubstr("\"ev\":\"cut\""),
                                        HasSubstr("\"path\":\"/d1\""))));
}

// A line before the run's start would be no database's: the recorder stops
// the daemon rather than write it under a name no trace has.
TEST_F(DaemonProcessTest, ALineBeforeTheRunsStartStopsTheDaemon) {
  ASSERT_OK_AND_ASSIGN(InodeId f, Make(91, S_IFREG | 0644));
  TraceRecorder recorder(fd_, "test", /*files=*/false, /*lifetimes=*/true,
                         /*identities=*/false, /*directories=*/true, Daemon());
  // gtest's EXPECT_DEATH expands to an unbraced if.
  // NOLINTNEXTLINE(readability-inconsistent-ifelse-braces)
  EXPECT_DEATH(Step(recorder, ctx_, f, LifetimeStep::kLookup, 0, Kept(1)),
               "a trace line before the run's start");
}

// A later daemon process knows nothing of the traces the killed one began;
// the lines of the run's steps go to every nodeid with a row, and its
// later steps are written whether or not its trace began in this process,
// so that the traces an earlier process began go on (the splitter drops
// the lines of a nodeid no process began, and a begin of one that has).
TEST_F(DaemonProcessTest, ALaterProcessContinuesTheNodeidsTheKilledOneTraced) {
  ASSERT_OK_AND_ASSIGN(InodeId f, Make(90, S_IFREG | 0644));
  StartProcess(/*clean=*/true);
  Step(*recorder_, ctx_, f, LifetimeStep::kLookup, 0, Kept(1));
  StartProcess(/*clean=*/false);  // The first was killed.
  Step(*recorder_, ctx_, f, LifetimeStep::kOpened, 0, Kept(0, 1));
  Step(*recorder_, ctx_, f, LifetimeStep::kLookup, 0, Kept(1, 1));
  EXPECT_THAT(
      Evs(Of("DCFS-LIFE", f)),
      ::testing::ElementsAre("restart", "start", "begin", "lookup", "crash",
                             "start", "open", "begin", "lookup"));
  EXPECT_THAT(Evs(Of("DCFS-IDENT", f)),
              ::testing::ElementsAre("restart", "start", "begin", "reply",
                                     "crash", "start", "begin", "reply"));
}

// Without `directories`, no directory's trace is written (an identity
// scenario's invalidation would cut them), and the other traces are.
TEST_F(TraceRecorderTest, WithoutDirectoriesOnlyTheOtherTracesAreWritten) {
  ASSERT_OK_AND_ASSIGN(InodeId d, MakeDir(kRootInode, "d", 72));
  ASSERT_OK_AND_ASSIGN(InodeId f, Make(73, S_IFREG | 0644));
  ASSERT_THAT(LinkDentry(ctx_, d, "f", f), IsOk());
  StartTrace(/*files=*/false, /*lifetimes=*/true, /*identities=*/true,
             /*directories=*/false);
  Step(*recorder_, ctx_, f, LifetimeStep::kLookup, 0, Kept(1));
  ASSERT_THAT(DeleteInode(ctx_, f), IsOk());
  Tick();
  EXPECT_THAT(LinesWithPrefix("DCFS-TRACE "), IsEmpty());
  EXPECT_THAT(IdentLines(f), SizeIs(3));
  EXPECT_THAT(LifeLines(f), SizeIs(2));
}

}  // namespace
}  // namespace dcfs
