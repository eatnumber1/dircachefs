// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The syscalls that dcfs makes on the backing filesystem for one operation, in
// their order, as strace on the running daemon shows them, and how many it
// makes of each kind (syscall_budgets.txt). docs/design.md explains each
// golden ("Population policy", "The write-through protocol", "Writable opens
// and file contents"), and one changes only together with a sentence of it
// (test/qemu/README.md, "Syscall traces").
#include <bits/time.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <csignal>
#include <cstdint>
#include <ctime>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/attached_strace.h"
#include "test/qemu/guest/daemon_calls.h"
#include "test/qemu/guest/daemon_costs.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/reclaim.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::ElementsAreArray;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

constexpr std::string_view kMnt = "/mnt";
constexpr std::string_view kCache = "/cache";

// The calls with a path or a descriptor, and those that strace has in neither
// class.
constexpr std::string_view kTraced =
    "trace=%file,%desc,%fstat,%fstatfs,ioctl,getdents64,copy_file_range,"
    "fallocate,fsync,fdatasync,syncfs";

#if __has_feature(undefined_behavior_sanitizer)
constexpr bool kUbsan = true;
#else
constexpr bool kUbsan = false;
#endif

std::string Mnt(std::string_view name) { return absl::StrCat(kMnt, "/", name); }

// The lines of a file of the test's data.
absl::StatusOr<std::vector<std::string>> Golden(std::string_view name) {
  ASSIGN_OR_RETURN(
      std::string text,
      ReadFileToString(absl::StrCat("/test/data/guest/", name, ".golden")));
  return std::vector<std::string>(
      absl::StrSplit(text, '\n', absl::SkipEmpty()));
}

struct Operation {
  std::vector<std::string> golden;  // GoldenLines()
  CallCounts counts;
  std::string said;  // everything, for a failure
};

class SyscallTracesTest : public ::testing::Test {
 protected:
  // The source's root has `files`. ext4 lists a directory in the order of its
  // hash, whose seed is the filesystem's own, so that the calls of a listing
  // have an order of their own only with one file.
  void Start(const std::vector<std::string> &files) {
    // No sync point of its own accord in a trace, in a noisy guest too.
    ASSERT_OK_AND_ASSIGN(QuietWriteback quiet, QuietWriteback::Pin());
    quiet_.emplace(std::move(quiet));
    ASSERT_THAT(Mkdir(source_), IsOk());
    for (const std::string &file : files) {
      ASSERT_THAT(WriteFile(absl::StrCat(source_, "/", file), "x\n"), IsOk());
    }
    ASSERT_THAT(CountInto(daemon_.counters), IsOk());
    ASSERT_OK_AND_ASSIGN(
        mount_,
        StartDcfsMount({.source = source_,
                        .mountpoint = std::string(kMnt),
                        .cache_db = absl::StrCat(kCache, "/", name_, ".db")}));
    ASSERT_OK_AND_ASSIGN(daemon_.pid, mount_->Running());
    // What the start left to do is done, or it would be in the first trace.
    ASSERT_THAT(Barrier(daemon_), IsOk());
  }

  // The same with a source that the cache already knows.
  void StartWarm(const std::vector<std::string> &files) {
    ASSERT_NO_FATAL_FAILURE(Start(files));
    ASSERT_THAT(ListDirectory(kMnt), IsOk());
    ASSERT_THAT(LetGo(), IsOk());
  }

  void TearDown() override {
    EXPECT_THAT(NothingReclaimed(), IsOk());
    if (mount_ != nullptr) EXPECT_THAT(mount_->Unmount(), IsOk());
  }

  // The kernel has nothing of the mount in its caches, and the daemon knows.
  absl::Status LetGo() const {
    RETURN_IF_ERROR(DropCachesQuiesced(source_));
    return WaitForForgets(daemon_);
  }

  // What the daemon does from the start of `run` to the end of its requests,
  // the RELEASEs of what it opened too. `run` waits for its own FORGETs.
  absl::StatusOr<Operation> Trace(absl::FunctionRef<absl::Status()> run) const {
    std::string log = absl::StrCat("/tmp/", name_, ".strace");
    RETURN_IF_ERROR(WaitForReleases(daemon_));
    ASSIGN_OR_RETURN(std::string before, ReadFileToString(daemon_.counters));
    {
      ASSIGN_OR_RETURN(
          AttachedStrace strace,
          AttachedStrace::Start(
              daemon_.pid, {"-f", "-y", "-e", std::string(kTraced), "-o", log},
              SIGTERM));
      RETURN_IF_ERROR(run());
      RETURN_IF_ERROR(WaitForReleases(daemon_));
    }
    ASSIGN_OR_RETURN(std::string after, ReadFileToString(daemon_.counters));
    ASSIGN_OR_RETURN(std::string raw, ReadFileToString(log));
    std::vector<DaemonCall> calls = DaemonCallsIn(
        raw, {.source = source_, .cache = std::string(kCache)}, kUbsan);
    Operation operation = {
        .golden = GoldenLines(calls), .counts = CountCalls(calls), .said = {}};
    for (const auto &[counted, counter] :
         std::vector<std::pair<std::string, std::string_view>>{
             {"sql_stmts", "steps"}, {"sql_txns", "transactions"}}) {
      ASSIGN_OR_RETURN(int64_t was, CounterIn(before, counter));
      ASSIGN_OR_RETURN(int64_t is, CounterIn(after, counter));
      operation.counts[counted] = is - was;
    }
    for (const auto &[counted, count] : operation.counts) {
      absl::StrAppend(&operation.said, counted, " ", count, "\n");
    }
    ASSIGN_OR_RETURN(Costs costs_before, CostsIn(before));
    ASSIGN_OR_RETURN(Costs costs_after, CostsIn(after));
    ASSIGN_OR_RETURN(Costs requests, Delta(costs_before, costs_after));
    for (const auto &[request, count] : requests) {
      absl::StrAppend(&operation.said, request, " ", count, "\n");
    }
    for (const DaemonCall &call : calls) {
      absl::StrAppend(&operation.said, call.Line(), "\n");
    }
    absl::StrAppend(&operation.said, raw);
    return operation;
  }

  // `run` makes no more calls than the budgets of `name`.
  absl::StatusOr<Operation> TraceWithin(
      std::string_view name, absl::FunctionRef<absl::Status()> run) const {
    ASSIGN_OR_RETURN(Operation operation, Trace(run));
    ASSIGN_OR_RETURN(bool judged, CountsAreJudged());
    ASSIGN_OR_RETURN(std::string budgets,
                     ReadFileToString("/test/data/guest/syscall_budgets.txt"));
    if (judged) {
      EXPECT_THAT(BudgetProblems(budgets, name, operation.counts), IsEmpty())
          << operation.said;
    }
    return operation;
  }

  // The same, and its calls on the backing filesystem are `golden`.
  void ExpectTrace(std::string_view name,
                   const std::vector<std::string> &golden,
                   absl::FunctionRef<absl::Status()> run) const {
    ASSERT_OK_AND_ASSIGN(Operation operation, TraceWithin(name, run));
    EXPECT_THAT(operation.golden, ElementsAreArray(golden)) << operation.said;
  }

  // The same for a program and its arguments.
  void ExpectTrace(std::string_view name,
                   const std::vector<std::string> &golden,
                   const std::vector<std::string> &command) const {
    ExpectTrace(name, golden, [&] { return RunCommand(command); });
  }

  std::string name_ =
      ::testing::UnitTest::GetInstance()->current_test_info()->name();
  std::string source_ = absl::StrCat(TestTmp(), "/", name_);
  // In the cache's directory, so that the daemon's writes of it are kCache.
  DaemonCounters daemon_ = {
      .counters = absl::StrCat(kCache, "/", name_, ".counters"),
      .mount = std::string(kMnt)};
  std::optional<QuietWriteback> quiet_;
  std::unique_ptr<DaemonMount> absl_nullable mount_;
};

std::vector<std::string> Dd(std::string_view file, int blocks,
                            std::string_view conversions) {
  return {"/bin/dd",
          "if=/dev/zero",
          absl::StrCat("of=", Mnt(file)),
          "bs=4096",
          absl::StrCat("count=", blocks),
          absl::StrCat("conv=", conversions)};
}

absl::Status Fsync(const std::string &path) {
  ASSIGN_OR_RETURN(FileDescriptor file,
                   BackingOpenat(DirFd::kCwd, path, O_RDONLY));
  return BackingFsync(file);
}

// The first lookup in a directory lists it: one spin-up for all of it. It asks
// first for the directory's flags (WhyNamesCannotBeKept). Of each child it
// reads the attributes, the handle, the generation, by a descriptor that is no
// O_PATH one, and the xattrs; and at the end the directory's flags again.
TEST_F(SyscallTracesTest, AColdLookupPopulatesTheDirectory) {
  ASSERT_NO_FATAL_FAILURE(Start({"known"}));
  ASSERT_OK_AND_ASSIGN(auto golden, Golden("syscall_traces_lookup"));
  ExpectTrace("cold-lookup", golden, {"/bin/stat", Mnt("known")});
}

// The kernel's own caches are empty, so the requests do reach the daemon.
TEST_F(SyscallTracesTest, TheCacheAnswersALookupAndAListing) {
  ASSERT_NO_FATAL_FAILURE(StartWarm({"known", "other"}));
  ExpectTrace("warm-lookup", {}, {"/bin/stat", Mnt("known")});
  // The kernel answers a second one, for the hour that the first is good for.
  ExpectTrace("cached-stat", {}, {"/bin/stat", Mnt("known")});
  ASSERT_THAT(LetGo(), IsOk());
  ExpectTrace("warm-readdir", {}, {"/bin/ls", std::string(kMnt)});
}

// The parent is opened for the create; the child is read as in a listing, and
// the parent's attributes again. The create is a writable open too: the file is
// opened by its handle and checked, and its last release reads its attributes
// and its xattrs and keeps an O_PATH descriptor for the FORGET.
TEST_F(SyscallTracesTest, CreateAndItsLastForget) {
  ASSERT_NO_FATAL_FAILURE(StartWarm({"known"}));
  ASSERT_OK_AND_ASSIGN(auto golden, Golden("syscall_traces_create"));
  ExpectTrace("create", golden, [] {
    return BackingOpenat(DirFd::kCwd, Mnt("new"), O_WRONLY | O_CREAT | O_TRUNC,
                         DEFFILEMODE)
        .status();
  });
  // A mapping may have written the file after its last close, so its attributes
  // are read again, by the descriptor that was kept.
  ExpectTrace("forget-written", {"statx(backing)", "close(backing)"},
              [&]() -> absl::Status {
                RETURN_IF_ERROR(DropCaches(source_));
                return WaitForForgets(daemon_);
              });
}

// The child is opened by its handle and checked, and the parent for the unlink
// and again for its new attributes; the child's say that no name is left.
TEST_F(SyscallTracesTest, Unlink) {
  ASSERT_NO_FATAL_FAILURE(StartWarm({"known", "victim"}));
  ExpectTrace(
      "unlink",
      {"open_by_handle_at(backing)", "statx(backing)", "openat(procfd)",
       "ioctl(backing)", "close(backing)", "openat(backing)",
       "unlinkat(backing)", "close(backing)", "openat(backing)",
       "statx(backing)", "close(backing)", "statx(backing)", "close(backing)"},
      [&]() -> absl::Status {
        RETURN_IF_ERROR(RunCommand({"/bin/rm", Mnt("victim")}));
        return WaitForForgets(daemon_);
      });
}

// A create without the open. No sync: the change before it has made the
// directory's dirty mark durable.
TEST_F(SyscallTracesTest, Mkdir) {
  ASSERT_NO_FATAL_FAILURE(StartWarm({"known"}));
  ASSERT_THAT(RunCommand({"/bin/mkdir", Mnt("first")}), IsOk());
  ExpectTrace("mkdir",
              {"openat(backing)", "mkdirat(backing)", "openat(backing)",
               "statx(backing)", "name_to_handle_at(backing)", "openat(procfd)",
               "ioctl(backing)", "close(backing)", "listxattr(procfd)",
               "close(backing)", "statx(backing)", "close(backing)"},
              {"/bin/mkdir", Mnt("newdir")});
}

// Both parents are opened, though they are one; then the parent and the object
// are read again.
TEST_F(SyscallTracesTest, Rename) {
  ASSERT_NO_FATAL_FAILURE(StartWarm({"known", "from"}));
  ExpectTrace("rename",
              {"openat(backing)", "openat(backing)", "renameat(backing)",
               "close(backing)", "close(backing)", "openat(backing)",
               "statx(backing)", "close(backing)", "open_by_handle_at(backing)",
               "statx(backing)", "openat(procfd)", "ioctl(backing)",
               "close(backing)", "statx(backing)", "close(backing)"},
              {"/bin/mv", Mnt("from"), Mnt("to")});
}

TEST_F(SyscallTracesTest, WriteThenFsync) {
  ASSERT_NO_FATAL_FAILURE(StartWarm({"known", "written"}));
  // No read or write: they bypass dcfs. The open asks the backing whether the
  // file may be written with a second open that it closes at once; the write
  // asks for the capability; and the last release reads the attributes and
  // keeps an O_PATH descriptor.
  ASSERT_OK_AND_ASSIGN(auto write, Golden("syscall_traces_write"));
  constexpr int kBlocks = 4;
  ExpectTrace("write", write, Dd("written", kBlocks, "notrunc"));

  // The kernel may not keep the attributes of a file that was written and not
  // forgotten (DirCacheFS::MayStoreUnseen), so the open asks for them twice.
  // The open drops them (DirCacheFS::DropKernelAttrs), and the fresh ones clear
  // S_NOSEC (fs/fuse/inode.c:fuse_change_attributes_common, Linux v7.3-rc7), so
  // that the write asks for the capability again.
  ASSERT_OK_AND_ASSIGN(auto fsync, Golden("syscall_traces_fsync"));
  ExpectTrace("fsync", fsync, Dd("written", 1, "notrunc,fsync"));

  // The first makes durable what that release committed after its FSYNC; the
  // second has only what its own open did.
  ASSERT_THAT(Fsync(Mnt("written")), IsOk());
  EXPECT_THAT(TraceWithin("fsync-clean", [] { return Fsync(Mnt("written")); }),
              IsOk());
}

// The object is opened by its handle and checked; after the change it is read
// again, and with a new mode the ACL that goes with it.
TEST_F(SyscallTracesTest, ChmodAndTouch) {
  ASSERT_NO_FATAL_FAILURE(StartWarm({"known", "changed"}));
  ASSERT_OK_AND_ASSIGN(auto chmod, Golden("syscall_traces_chmod"));
  ExpectTrace("chmod", chmod, {"/bin/chmod", "600", Mnt("changed")});
  ASSERT_OK_AND_ASSIGN(auto touch, Golden("syscall_traces_touch"));
  ASSERT_OK_AND_ASSIGN(Operation touched, Trace([] {
                         return RunCommand({"/bin/touch", Mnt("changed")});
                       }));
  EXPECT_THAT(touched.golden, ElementsAreArray(touch)) << touched.said;
}

// The file is opened by its handle, checked and held. The read bypasses dcfs,
// and the last release reads the attributes, for the access time that it gave.
TEST_F(SyscallTracesTest, Read) {
  ASSERT_NO_FATAL_FAILURE(StartWarm({"known", "other"}));
  ExpectTrace(
      "read",
      {"open_by_handle_at(backing)", "statx(backing)", "openat(procfd)",
       "ioctl(backing)", "close(backing)", "statx(backing)", "close(backing)"},
      {"/bin/cat", Mnt("known")});
}

// The read drops the access time that the kernel had, so the stat asks for it:
// a statx of the held descriptor, and then the release's.
TEST_F(SyscallTracesTest, StatOfAFileThatIsOpen) {
  ASSERT_NO_FATAL_FAILURE(StartWarm({"known", "other"}));
  // The kernel knows the name, so there is no LOOKUP.
  ASSERT_THAT(BackingFstatat(DirFd::kCwd, Mnt("known"), 0), IsOk());
  ExpectTrace("held-stat",
              {"open_by_handle_at(backing)", "statx(backing)", "openat(procfd)",
               "ioctl(backing)", "close(backing)", "statx(backing)",
               "statx(backing)", "close(backing)"},
              []() -> absl::Status {
                ASSIGN_OR_RETURN(
                    FileDescriptor file,
                    BackingOpenat(DirFd::kCwd, Mnt("known"), O_RDONLY));
                char byte = 0;
                RETURN_IF_ERROR(BackingRead(file, &byte, 1).status());
                return BackingFstatat(DirFd::kCwd, Mnt("known"), 0).status();
              });
}

// The first request after the interval, a STATFS here, is answered and then
// followed by a sync point: the data of both written files is written out, and
// one fsync of the root commits all. The file system is asked each time whether
// it is still writable. Last, because it moves the clock.
TEST_F(SyscallTracesTest, ZSyncPoint) {
  ASSERT_NO_FATAL_FAILURE(StartWarm({"one", "two"}));
  ASSERT_THAT(RunCommand(Dd("one", 1, "notrunc")), IsOk());
  ASSERT_THAT(RunCommand(Dd("two", 1, "notrunc")), IsOk());
  // Changes that come after the clock has moved are not yet due.
  ASSERT_THAT(WaitForReleases(daemon_), IsOk());
  // chosen: past the interval, which is a day in a quiet guest.
  constexpr int64_t kPastTheInterval = absl::ToInt64Seconds(absl::Hours(48));
  ASSERT_OK_AND_ASSIGN(struct timespec now,
                       syscalls::clock_gettime(CLOCK_REALTIME));
  ASSERT_THAT(RunCommand({"/bin/date", "-s",
                          absl::StrCat("@", now.tv_sec + kPastTheInterval)}),
              IsOk());
  ASSERT_OK_AND_ASSIGN(auto golden, Golden("sync_point"));
  ExpectTrace("sync-point", golden, [&] { return Barrier(daemon_); });
}

TEST(AttachedStraceTest, SaysWhyItCouldNotAttach) {
  // This process is its own parent's child, not strace's to trace: no process
  // has the pid 0x7fffffff (PID_MAX_LIMIT is 4194304).
  constexpr pid_t kNoProcess = 0x7fffffff;
  EXPECT_THAT(AttachedStrace::Start(kNoProcess, {}, SIGTERM).status(),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("attach")));
}

}  // namespace
}  // namespace dcfs
