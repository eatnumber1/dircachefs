// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The counters file of the testonly daemon (cost_counter.h): what a guest
// script reads while the daemon keeps writing.
#include "dcfs/testonly/cost_counter.h"

#include <fcntl.h>
#include <sys/inotify.h>
#include <sys/stat.h>

#include <cerrno>
#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/random/random.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/strip.h"
#include "absl/types/source_location.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/sqlite.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "dcfs/context.h"
#include "dcfs/mount_fds.h"
#include "dcfs/protocol_events.h"
#include "dcfs/testonly/fake_bookkeeping.h"
#include "dcfs/testonly/invariant_checker.h"
#include "dcfs/testonly/seeded_bitgen.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::ElementsAre;
using ::testing::ElementsAreArray;
using ::testing::Not;

class CostCounterTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(db_,
                         sqlite3::ConnectionFactory{.path = ":memory:"}.Open());
    ASSERT_OK_AND_ASSIGN(
        dir_path_,
        syscalls::mkdtemp(absl::StrCat(
            absl::StripSuffix(::testing::TempDir(), "/"), "/counters.XXXXXX")));
    ASSERT_OK_AND_ASSIGN(
        dir_, BackingOpenat(DirFd::kCwd, dir_path_, O_RDONLY | O_DIRECTORY));
  }

  std::string CountersPath() const { return absl::StrCat(dir_path_, "/c"); }

  // One FUSE request of `op`, as the daemon sees it, with `after_reply`
  // called between its reply and its end (the work a request does after it
  // replied).
  void Request(
      CostCounter &counter, Op op,
      absl::FunctionRef<void()> after_reply = [] {}) {
    FakeBookkeeping fs;
    ProtocolRequest request{.op = op};
    counter.CheckRequestBegin(ctx_, fs, request);
    counter.Replied(ctx_, 0);
    after_reply();
    counter.CheckRequestEnd(ctx_, fs, request);
  }

  sqlite3::Connection db_;
  MountFds mounts_;
  absl::BitGen bitgen_ = SeededBitGen();
  Context ctx_{.db = db_, .mounts = mounts_, .rng = bitgen_};
  std::string dir_path_;
  FileDescriptor dir_;
};

TEST_F(CostCounterTest, TheFileReadsBackAsTextAfterEveryWrite) {
  CostCounter counter(dir_, "c");
  counter.CheckRunStarted(ctx_);
  EXPECT_THAT(ReadFileToString(CountersPath()),
              ::absl_testing::IsOkAndHolds(counter.Text()));
  // A new request key shifts the lines after it.
  Request(counter, Op::kLookup);
  EXPECT_THAT(ReadFileToString(CountersPath()),
              ::absl_testing::IsOkAndHolds(counter.Text()));
  Request(counter, Op::kGetattr);
  counter.CacheMadeDurable(ctx_);
  EXPECT_THAT(ReadFileToString(CountersPath()),
              ::absl_testing::IsOkAndHolds(counter.Text()));
}

// A read() of a file that a writer changes in place can return the new
// bytes of its prefix and the old ones of its tail. A reader that has the
// file open must see one complete earlier text, however many writes follow.
TEST_F(CostCounterTest, AnOpenReaderKeepsOneCompleteEarlierText) {
  CostCounter counter(dir_, "c");
  Request(counter, Op::kLookup);
  std::string before = counter.Text();
  ASSERT_OK_AND_ASSIGN(FileDescriptor reader,
                       BackingOpenat(DirFd::kCwd, CountersPath(), O_RDONLY));
  Request(counter, Op::kGetattr);
  Request(counter, Op::kLookup);
  ASSERT_NE(before, counter.Text());
  EXPECT_THAT(ReadAllFromBacking(reader), ::absl_testing::IsOkAndHolds(before));
}

TEST_F(CostCounterTest, NoTemporaryFileIsLeftBehind) {
  CostCounter counter(dir_, "c");
  counter.CheckRunStarted(ctx_);
  Request(counter, Op::kLookup);
  Request(counter, Op::kGetattr);
  // The counters file is the directory's only entry.
  EXPECT_THAT(ListDirectory(dir_path_),
              ::absl_testing::IsOkAndHolds(::testing::ElementsAre("c")));
}

TEST_F(CostCounterTest, ConstructingAndPublishingReplacesAStaleFile) {
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor stale,
                         BackingOpenat(DirFd::kCwd, CountersPath(),
                                       O_WRONLY | O_CREAT | O_TRUNC, 0644));
    std::string other = "request.LOOKUP 99\nsteps 12345\n";
    ASSERT_THAT(BackingPwrite(stale, other.data(), other.size(), 0), IsOk());
  }
  CostCounter counter(dir_, "c");
  ASSERT_THAT(counter.Publish(), IsOk());
  EXPECT_THAT(ReadFileToString(CountersPath()),
              ::absl_testing::IsOkAndHolds(counter.Text()));
  EXPECT_THAT(ReadFileToString(CountersPath()),
              ::absl_testing::IsOkAndHolds(CostCounter().Text()));
}

// The file's name is a directory: the rename of the new file over it fails,
// and the new file must not be left behind.
TEST_F(CostCounterTest, ARenameThatFailsLeavesNoTemporaryFile) {
  ASSERT_THAT(BackingMkdirat(DirFd::kCwd, CountersPath(), 0700), IsOk());
  CostCounter counter(dir_, "c");
  EXPECT_THAT(counter.Publish(), Not(IsOk()));
  Request(counter, Op::kLookup);
  EXPECT_THAT(ListDirectory(dir_path_),
              ::absl_testing::IsOkAndHolds(ElementsAre("c")));
  ASSERT_OK_AND_ASSIGN(struct stat st,
                       BackingFstatat(DirFd::kCwd, CountersPath()));
  EXPECT_TRUE(S_ISDIR(st.st_mode));
}

// The temporary name is a directory: it cannot be opened for writing, and
// nothing is published.
TEST_F(CostCounterTest, ATemporaryNameThatCannotBeOpenedPublishesNothing) {
  ASSERT_THAT(BackingMkdirat(DirFd::kCwd, CountersPath() + ".tmp", 0700),
              IsOk());
  CostCounter counter(dir_, "c");
  EXPECT_THAT(counter.Publish(), Not(IsOk()));
  Request(counter, Op::kLookup);
  EXPECT_THAT(ListDirectory(dir_path_),
              ::absl_testing::IsOkAndHolds(ElementsAre("c.tmp")));
}

// Replacing the file by rename is what a watcher of the directory sees as
// IN_MOVED_TO; an unlink and a create would give it none, and readers a
// moment with no file. The kernel queues the events inside the calls, so a
// read after the write returns finds them. IN_CREATE is watched too: it
// comes between two renames, which keeps them from merging (inotify folds
// identical events queued back to back), so a doubled publish shows as four
// events. A request is written at its reply, and at its end only if something
// changed since: one with no work after its reply is one such pair.
absl::StatusOr<std::vector<std::string>> DirectoryEvents(
    const FileDescriptor &inotify) {
  // chosen: room for more events than the ones expected, so that extra ones
  // show up in the read instead of staying queued.
  constexpr size_t kEventBufferBytes = 4096;
  alignas(inotify_event) char buf[kEventBufferBytes];
  ASSIGN_OR_RETURN(size_t n, BackingRead(inotify, buf, sizeof(buf)));
  std::vector<std::string> events;
  for (std::span<const char> rest = std::span(buf).first(n); !rest.empty();) {
    if (rest.size() < sizeof(inotify_event)) {
      return absl::DataLossError("inotify: half an event");
    }
    auto event = Load<inotify_event>(rest);
    rest = rest.subspan(sizeof(inotify_event));
    if (event.len > rest.size()) {
      return absl::DataLossError("inotify: a name that does not fit");
    }
    // The name of an entry of the watched directory, NUL-terminated.
    std::string_view name(rest.data(), event.len);
    size_t end = name.find('\0');
    if (end == std::string_view::npos) {
      return absl::DataLossError("inotify: a name without its NUL");
    }
    events.push_back(absl::StrCat(event.mask, " ", name.substr(0, end)));
    rest = rest.subspan(event.len);
  }
  return events;
}

// The events of `times` writes of the counters file.
std::vector<std::string> Writes(int times) {
  std::vector<std::string> events;
  for (int i = 0; i < times; ++i) {
    events.push_back(absl::StrCat(IN_CREATE, " c.tmp"));
    events.push_back(absl::StrCat(IN_MOVED_TO, " c"));
  }
  return events;
}

// The reply writes the request's counts; its end writes again, whatever else
// changed, because the request is then ended (ended.<OP>). The begin of the
// first writes that work is left, which the second finds said.
TEST_F(CostCounterTest, ARequestIsWrittenAtItsReplyAndItsEnd) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor inotify,
                       syscalls::inotify_init1(IN_NONBLOCK));
  ASSERT_THAT(
      syscalls::inotify_add_watch(inotify, dir_path_, IN_CREATE | IN_MOVED_TO),
      IsOk());
  CostCounter counter(dir_, "c");
  // Read after each request, so that one request's events are not mixed with
  // the next's.
  for (int request = 0; request < 2; ++request) {
    Request(counter, Op::kLookup);
    EXPECT_THAT(DirectoryEvents(inotify),
                ::absl_testing::IsOkAndHolds(
                    ElementsAreArray(Writes(request == 0 ? 3 : 2))))
        << "request " << request;
  }
}

TEST_F(CostCounterTest, AStepAfterTheReplyIsWrittenAtTheRequestsEnd) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor inotify,
                       syscalls::inotify_init1(IN_NONBLOCK));
  ASSERT_THAT(
      syscalls::inotify_add_watch(inotify, dir_path_, IN_CREATE | IN_MOVED_TO),
      IsOk());
  CostCounter counter(dir_, "c");
  Request(counter, Op::kLookup, [&counter] { counter.SqliteStep("SELECT 1"); });
  EXPECT_THAT(DirectoryEvents(inotify),
              ::absl_testing::IsOkAndHolds(ElementsAreArray(Writes(3))));
  EXPECT_THAT(ReadFileToString(CountersPath()),
              ::absl_testing::IsOkAndHolds(counter.Text()));
  EXPECT_THAT(counter.Text(), ::testing::HasSubstr("steps 1\n"));
}

// Every kind of change after the reply is what the end writes: a transaction,
// and a backing call, as a step.
TEST_F(CostCounterTest, ATransactionAfterTheReplyIsWrittenAtTheRequestsEnd) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor inotify,
                       syscalls::inotify_init1(IN_NONBLOCK));
  ASSERT_THAT(
      syscalls::inotify_add_watch(inotify, dir_path_, IN_CREATE | IN_MOVED_TO),
      IsOk());
  CostCounter counter(dir_, "c");
  Request(counter, Op::kLookup,
          [&counter] { counter.SqliteTransaction(/*durable=*/false); });
  EXPECT_THAT(DirectoryEvents(inotify),
              ::absl_testing::IsOkAndHolds(ElementsAreArray(Writes(3))));
  EXPECT_THAT(ReadFileToString(CountersPath()),
              ::absl_testing::IsOkAndHolds(counter.Text()));
  EXPECT_THAT(counter.Text(), ::testing::HasSubstr("transactions 1\n"));
}

TEST_F(CostCounterTest, ABackingCallAfterTheReplyIsWrittenAtTheRequestsEnd) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor inotify,
                       syscalls::inotify_init1(IN_NONBLOCK));
  ASSERT_THAT(
      syscalls::inotify_add_watch(inotify, dir_path_, IN_CREATE | IN_MOVED_TO),
      IsOk());
  CostCounter counter(dir_, "c");
  Request(counter, Op::kLookup, [this, &counter] {
    counter.BackingCall(ctx_, "StatFd", absl::SourceLocation::current());
  });
  EXPECT_THAT(DirectoryEvents(inotify),
              ::absl_testing::IsOkAndHolds(ElementsAreArray(Writes(3))));
  EXPECT_THAT(ReadFileToString(CountersPath()),
              ::absl_testing::IsOkAndHolds(counter.Text()));
  EXPECT_THAT(counter.Text(), ::testing::HasSubstr("backing_calls 1\n"));
}

// A call on a pinned subvolume root reads no disk: it is no backing call.
TEST_F(CostCounterTest, APinnedRootsCallIsNoBackingCall) {
  CostCounter counter;
  counter.BackingCall(ctx_, kPinnedRootCall, absl::SourceLocation::current());
  EXPECT_EQ(counter.counts().backing_calls, 0);
  counter.BackingCall(ctx_, "StatFd", absl::SourceLocation::current());
  EXPECT_EQ(counter.counts().backing_calls, 1);
}

// A request that never replies through the checked path (fuse_dispatch.cc's
// Forget: FUSE has no reply for it) is begun and ended, and its begin and its
// end are the writes it gets.
TEST_F(CostCounterTest, ARequestWithNoReplyIsWrittenAtItsBeginAndItsEnd) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor inotify,
                       syscalls::inotify_init1(IN_NONBLOCK));
  ASSERT_THAT(
      syscalls::inotify_add_watch(inotify, dir_path_, IN_CREATE | IN_MOVED_TO),
      IsOk());
  CostCounter counter(dir_, "c");
  FakeBookkeeping fs;
  ProtocolRequest request{.op = Op::kForget};
  counter.CheckRequestBegin(ctx_, fs, request);
  counter.CheckRequestEnd(ctx_, fs, request);
  EXPECT_THAT(DirectoryEvents(inotify),
              ::absl_testing::IsOkAndHolds(ElementsAreArray(Writes(2))));
  EXPECT_THAT(ReadFileToString(CountersPath()),
              ::absl_testing::IsOkAndHolds(counter.Text()));
  EXPECT_THAT(counter.Text(), ::testing::HasSubstr("request.FORGET 1\n"));
}

// Every opcode has its ended line from the start, as its request line, and
// a value is a plain decimal.
TEST_F(CostCounterTest, EveryOpcodeHasItsEndedLineFromTheStart) {
  std::string text = CostCounter().Text();
  EXPECT_THAT(text, ::testing::HasSubstr("lookup_nodes 0\n"));
  for (int op = 0; op < static_cast<int>(Op::kCount); ++op) {
    EXPECT_THAT(text, ::testing::HasSubstr(absl::StrCat(
                          "ended.", OpName(static_cast<Op>(op)), " 0\n")));
    EXPECT_THAT(text, ::testing::HasSubstr(absl::StrCat(
                          "ok.", OpName(static_cast<Op>(op)), " 0\n")));
  }
}

// ok.<OP> counts the requests whose reply carried no error; request.<OP>
// counts them all. A request that never replies is no ok.
TEST_F(CostCounterTest, OkCountsTheRepliesWithNoError) {
  CostCounter counter(dir_, "c");
  FakeBookkeeping fs;
  ProtocolRequest open{.op = Op::kOpen};
  counter.CheckRequestBegin(ctx_, fs, open);
  counter.Replied(ctx_, 0);
  counter.CheckRequestEnd(ctx_, fs, open);
  EXPECT_THAT(counter.Text(), ::testing::HasSubstr("ok.OPEN 1\n"));
  counter.CheckRequestBegin(ctx_, fs, open);
  counter.Replied(ctx_, ENOENT);
  counter.CheckRequestEnd(ctx_, fs, open);
  counter.CheckRequestBegin(ctx_, fs, open);
  counter.Replied(ctx_, kNotReplied);
  counter.CheckRequestEnd(ctx_, fs, open);
  EXPECT_THAT(counter.Text(), ::testing::HasSubstr("request.OPEN 3\n"));
  EXPECT_THAT(counter.Text(), ::testing::HasSubstr("ok.OPEN 1\n"));
  EXPECT_THAT(counter.Text(), ::testing::HasSubstr("ok.RELEASE 0\n"));
  ProtocolRequest forget{.op = Op::kForget};
  counter.CheckRequestBegin(ctx_, fs, forget);
  counter.CheckRequestEnd(ctx_, fs, forget);
  EXPECT_THAT(counter.Text(), ::testing::HasSubstr("ok.FORGET 0\n"));
}

// ended.<OP> changes at the request's end, after its work: at its begin and
// its reply, request.<OP> counts it and ended.<OP> does not yet.
TEST_F(CostCounterTest, ARequestIsEndedAtItsEndNotItsBegin) {
  CostCounter counter(dir_, "c");
  FakeBookkeeping fs;
  ProtocolRequest request{.op = Op::kRelease};
  counter.CheckRequestBegin(ctx_, fs, request);
  EXPECT_THAT(counter.Text(), ::testing::HasSubstr("request.RELEASE 1\n"));
  EXPECT_THAT(counter.Text(), ::testing::HasSubstr("ended.RELEASE 0\n"));
  counter.Replied(ctx_, 0);
  EXPECT_THAT(
      ReadFileToString(CountersPath()),
      ::absl_testing::IsOkAndHolds(::testing::HasSubstr("ended.RELEASE 0\n")));
  counter.CheckRequestEnd(ctx_, fs, request);
  EXPECT_THAT(
      ReadFileToString(CountersPath()),
      ::absl_testing::IsOkAndHolds(::testing::HasSubstr("ended.RELEASE 1\n")));
  EXPECT_THAT(ReadFileToString(CountersPath()),
              ::absl_testing::IsOkAndHolds(counter.Text()));
}

// The file says that work is left before the program has its reply: one that
// waits for a RELEASE of each OPEN must not find the counts of before the OPEN.
TEST_F(CostCounterTest, WorkIsLeftBeforeTheReply) {
  CostCounter counter(dir_, "c");
  ASSERT_THAT(counter.Publish(), IsOk());
  FakeBookkeeping fs;
  counter.CheckRequestBegin(ctx_, fs, {.op = Op::kOpen});
  EXPECT_THAT(
      ReadFileToString(CountersPath()),
      ::absl_testing::IsOkAndHolds(::testing::HasSubstr("\nwork_left 1\n")));
}

// testutil's barrier waits for its 0, which says something only if the file
// says 1 before that.
TEST_F(CostCounterTest, WorkIsLeftFromARequestsBeginUntilTheDaemonSaysNone) {
  CostCounter counter(dir_, "c");
  ASSERT_THAT(counter.Publish(), IsOk());
  auto file_says = [&](std::string_view line) {
    EXPECT_THAT(ReadFileToString(CountersPath()),
                ::absl_testing::IsOkAndHolds(::testing::HasSubstr(line)));
  };
  file_says("\nwork_left 0\n");
  Request(counter, Op::kGetattr, [&] { file_says("\nwork_left 1\n"); });
  file_says("\nwork_left 1\n");
  // A sync point goes on between requests.
  counter.DaemonWorked(ctx_, /*work_left=*/true);
  file_says("\nwork_left 1\n");
  counter.DaemonWorked(ctx_, /*work_left=*/false);
  file_says("\nwork_left 0\n");
}

// The counts of the ended requests are by opcode, and Reset starts them
// over with the rest.
TEST_F(CostCounterTest, EndedCountsAreByOpcode) {
  CostCounter counter(dir_, "c");
  Request(counter, Op::kOpendir);
  Request(counter, Op::kOpen);
  Request(counter, Op::kOpen);
  EXPECT_THAT(counter.Text(), ::testing::HasSubstr("ended.OPEN 2\n"));
  EXPECT_THAT(counter.Text(), ::testing::HasSubstr("ended.OPENDIR 1\n"));
  EXPECT_THAT(counter.Text(), ::testing::HasSubstr("ended.RELEASE 0\n"));
  counter.Reset();
  EXPECT_THAT(counter.Text(), ::testing::HasSubstr("ended.OPEN 0\n"));
}

// lookup_nodes is what the bookkeeping holds at the moment of each write: a
// lookup the request made is in the reply's write, a FORGET's drop in its
// end's, and a write outside a request (a durable point) has the last end's.
TEST_F(CostCounterTest, LookupNodesIsTheBookkeepingsCountAtEachWrite) {
  CostCounter counter(dir_, "c");
  FakeBookkeeping fs;
  constexpr Ino kFirst = 2;
  constexpr Ino kSecond = 3;
  fs.lookups[kFirst] = 1;
  ProtocolRequest lookup{.op = Op::kLookup};
  counter.CheckRequestBegin(ctx_, fs, lookup);
  fs.lookups[kSecond] = 1;
  counter.Replied(ctx_, 0);
  EXPECT_THAT(
      ReadFileToString(CountersPath()),
      ::absl_testing::IsOkAndHolds(::testing::HasSubstr("lookup_nodes 2\n")));
  counter.CheckRequestEnd(ctx_, fs, lookup);
  EXPECT_THAT(
      ReadFileToString(CountersPath()),
      ::absl_testing::IsOkAndHolds(::testing::HasSubstr("lookup_nodes 2\n")));
  ProtocolRequest forget{.op = Op::kForget};
  counter.CheckRequestBegin(ctx_, fs, forget);
  fs.lookups.erase(kFirst);
  counter.CheckRequestEnd(ctx_, fs, forget);
  EXPECT_THAT(
      ReadFileToString(CountersPath()),
      ::absl_testing::IsOkAndHolds(::testing::HasSubstr("lookup_nodes 1\n")));
  counter.CacheMadeDurable(ctx_);
  EXPECT_THAT(counter.Text(), ::testing::HasSubstr("lookup_nodes 1\n"));
  // DirCacheFS::Destroy clears its lookups; the write at its end has none.
  fs.lookups.clear();
  counter.CheckDestroyed(ctx_, fs);
  EXPECT_THAT(
      ReadFileToString(CountersPath()),
      ::absl_testing::IsOkAndHolds(::testing::HasSubstr("lookup_nodes 0\n")));
}

// root_lookups is the mount root's (nodeid 1) lookup count in the
// bookkeeping at the moment of each write, 0 when it has none.
TEST_F(CostCounterTest, RootLookupsIsTheRootsCountAtEachWrite) {
  CostCounter counter(dir_, "c");
  FakeBookkeeping fs;
  constexpr Ino kRoot = 1;
  constexpr Ino kOther = 2;
  fs.lookups[kOther] = 1;
  EXPECT_THAT(counter.Text(), ::testing::HasSubstr("root_lookups 0\n"));
  ProtocolRequest lookup{.op = Op::kLookup};
  counter.CheckRequestBegin(ctx_, fs, lookup);
  fs.lookups[kRoot] = 1;
  counter.Replied(ctx_, 0);
  EXPECT_THAT(
      ReadFileToString(CountersPath()),
      ::absl_testing::IsOkAndHolds(::testing::HasSubstr("root_lookups 1\n")));
  counter.CheckRequestEnd(ctx_, fs, lookup);
  EXPECT_THAT(counter.Text(), ::testing::HasSubstr("root_lookups 1\n"));
  fs.lookups.clear();
  counter.CheckDestroyed(ctx_, fs);
  EXPECT_THAT(
      ReadFileToString(CountersPath()),
      ::absl_testing::IsOkAndHolds(::testing::HasSubstr("root_lookups 0\n")));
}

// A publish that fails leaves no file; the next end's write puts the step in
// it.
TEST_F(CostCounterTest, AFailedPublishLeavesNoFileAndTheNextEndWritesTheStep) {
  ASSERT_THAT(BackingMkdirat(DirFd::kCwd, CountersPath() + ".tmp", 0700),
              IsOk());
  CostCounter counter(dir_, "c");
  FakeBookkeeping fs;
  ProtocolRequest request{.op = Op::kLookup};
  counter.CheckRequestBegin(ctx_, fs, request);
  counter.Replied(ctx_, 0);
  counter.SqliteStep("SELECT 1");
  counter.CheckRequestEnd(ctx_, fs, request);
  EXPECT_THAT(ReadFileToString(CountersPath()), Not(::absl_testing::IsOk()));
  ASSERT_THAT(
      BackingUnlinkat(DirFd::kCwd, CountersPath() + ".tmp", AT_REMOVEDIR),
      IsOk());
  counter.CheckRequestEnd(ctx_, fs, request);
  EXPECT_THAT(ReadFileToString(CountersPath()),
              ::absl_testing::IsOkAndHolds(counter.Text()));
  EXPECT_THAT(counter.Text(), ::testing::HasSubstr("steps 1\n"));
}

// A report file (the daemon's own file in $DCFS_COUNTERS_DIR) is written at
// the durable points only, never per request: a request, with work after its
// reply, makes no CREATE or MOVED_TO; the next durable point makes one pair,
// and the file then has the request and its work.
TEST_F(CostCounterTest, ADurablePointsCounterWritesNothingForARequest) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor inotify,
                       syscalls::inotify_init1(IN_NONBLOCK));
  CostCounter counter(dir_, "c", CostCounter::Publishing::kDurablePoints);
  ASSERT_THAT(counter.Publish(), IsOk());
  ASSERT_THAT(
      syscalls::inotify_add_watch(inotify, dir_path_, IN_CREATE | IN_MOVED_TO),
      IsOk());
  Request(counter, Op::kLookup, [&counter] { counter.SqliteStep("SELECT 1"); });
  // Nothing is queued: the non-blocking read fails with EAGAIN.
  EXPECT_THAT(DirectoryEvents(inotify), Not(IsOk()));
  counter.CacheMadeDurable(ctx_);
  EXPECT_THAT(DirectoryEvents(inotify),
              ::absl_testing::IsOkAndHolds(ElementsAreArray(Writes(1))));
  EXPECT_THAT(ReadFileToString(CountersPath()),
              ::absl_testing::IsOkAndHolds(counter.Text()));
  EXPECT_THAT(counter.Text(), ::testing::HasSubstr("request.LOOKUP 1\n"));
  EXPECT_THAT(counter.Text(), ::testing::HasSubstr("steps 1\n"));
}

TEST_F(CostCounterTest, ADaemonsDestroyIsWrittenInEveryMode) {
  CostCounter counter(dir_, "c", CostCounter::Publishing::kDurablePoints);
  Request(counter, Op::kLookup);
  FakeBookkeeping fs;
  counter.CheckDestroyed(ctx_, fs);
  EXPECT_THAT(ReadFileToString(CountersPath()),
              ::absl_testing::IsOkAndHolds(counter.Text()));
}

// MakeCostCounter picks the mode: a file a test named is read while the daemon
// runs (every request), the daemon's own report file is not.
TEST_F(CostCounterTest, AnUnnamedFileIsAReportWrittenAtDurablePoints) {
  std::unique_ptr<CostCounter> counter =
      MakeCostCounter(CountersPath(), /*named=*/false);
  ASSERT_OK_AND_ASSIGN(FileDescriptor inotify,
                       syscalls::inotify_init1(IN_NONBLOCK));
  ASSERT_THAT(
      syscalls::inotify_add_watch(inotify, dir_path_, IN_CREATE | IN_MOVED_TO),
      IsOk());
  Request(*counter, Op::kLookup);
  // Nothing is queued: the non-blocking read fails with EAGAIN.
  EXPECT_THAT(DirectoryEvents(inotify), Not(IsOk()));
  counter->CacheMadeDurable(ctx_);
  EXPECT_THAT(ReadFileToString(CountersPath()),
              ::absl_testing::IsOkAndHolds(counter->Text()));
}

// A daemon that cannot publish its first counts (here the temporary name is
// a directory; a full /tmp does the same) runs without counters, and the
// directory it opened is closed again: nothing is written, nothing is held.
TEST_F(CostCounterTest, AnUnnamedFileThatCannotBePublishedRunsWithoutCounters) {
  ASSERT_THAT(BackingMkdirat(DirFd::kCwd, CountersPath() + ".tmp", 0700),
              IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> before,
                       ListDirectory("/proc/self/fd"));
  std::unique_ptr<CostCounter> counter =
      MakeCostCounter(CountersPath(), /*named=*/false);
  ASSERT_NE(counter, nullptr);
  EXPECT_THAT(ListDirectory("/proc/self/fd"),
              ::absl_testing::IsOkAndHolds(before));
  Request(*counter, Op::kLookup);
  EXPECT_EQ(counter->counts().requests.at("LOOKUP"), 1);
  EXPECT_THAT(ListDirectory(dir_path_),
              ::absl_testing::IsOkAndHolds(ElementsAre("c.tmp")));
}

TEST_F(CostCounterTest, AnUnnamedFileInNoDirectoryRunsWithoutCounters) {
  std::unique_ptr<CostCounter> counter =
      MakeCostCounter(dir_path_ + "/none/c", /*named=*/false);
  ASSERT_NE(counter, nullptr);
  Request(*counter, Op::kLookup);
  EXPECT_EQ(counter->counts().requests.at("LOOKUP"), 1);
}

TEST_F(CostCounterTest, ACounterThatCanPublishWritesItsFileFromTheStart) {
  std::unique_ptr<CostCounter> counter =
      MakeCostCounter(CountersPath(), /*named=*/true);
  EXPECT_THAT(ReadFileToString(CountersPath()),
              ::absl_testing::IsOkAndHolds(CostCounter().Text()));
  Request(*counter, Op::kLookup);
  EXPECT_THAT(ReadFileToString(CountersPath()),
              ::absl_testing::IsOkAndHolds(counter->Text()));
}

// An xfstests guest remounts a tmpfs on the /tmp its chroot has, which hides
// the directory guest/init bound there: it is then missing in the daemon's own
// root and present under init's (/proc/1/root, `init_root` here).
class CountersDirectoryTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(
        root_, syscalls::mkdtemp(
                   absl::StrCat(absl::StripSuffix(::testing::TempDir(), "/"),
                                "/init_root.XXXXXX")));
  }

  std::string root_;
};

TEST_F(CountersDirectoryTest, ADirectoryOnlyInInitsRootIsTheOneUnderIt) {
  std::string absent = "/dcfs-counters-test-absent";
  ASSERT_THAT(MakeDirectory(absl::StrCat(root_, absent)), IsOk());
  EXPECT_EQ(CountersDirectory(absent, root_), absl::StrCat(root_, absent));
}

// The root is in both (as init's root path of "/" is): the daemon's own wins.
TEST_F(CountersDirectoryTest, ADirectoryThatIsThereIsTheDirectory) {
  EXPECT_EQ(CountersDirectory("/", root_), "/");
}

TEST_F(CountersDirectoryTest, ADirectoryThatIsNowhereIsLeftAsItIs) {
  EXPECT_EQ(CountersDirectory("/dcfs-counters-test-nowhere", root_),
            "/dcfs-counters-test-nowhere");
  EXPECT_EQ(CountersDirectory("", root_), "");
}

}  // namespace
}  // namespace dcfs
