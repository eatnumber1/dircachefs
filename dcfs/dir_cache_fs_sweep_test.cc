// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Whole workloads of DirCacheFS, once for each place where something can go
// wrong: every backing call failed, every point of a crash, and an interrupt
// at every backing call.

#include <asm-generic/errno.h>
#include <bits/time.h>
#include <endian.h>
#include <fcntl.h>
#include <linux/falloc.h>
#include <linux/fs.h>
#include <linux/fuse.h>

// include-cleaner looks for WIFEXITED in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <stdlib.h>
#include <sys/ioctl.h>  // IWYU pragma: keep (FS_IOC_* macros)
#include <sys/socket.h>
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
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/debugging/stacktrace.h"
#include "absl/functional/any_invocable.h"
#include "absl/functional/function_ref.h"
#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/log/log_entry.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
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
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/span_of.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/case_name.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/file_handle.h"
#include "dcfs/handle_identity.h"
#include "dcfs/hidden_files.h"
#include "dcfs/interrupts.h"
#include "dcfs/listing_part.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/migrate.h"
#include "dcfs/mount_fds.h"
#include "dcfs/protocol_events.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "dcfs/testonly/cache_vs_backing.h"
#include "dcfs/testonly/dir_cache_fs_test_fixture.h"
#include "dcfs/testonly/fs_faults.h"
#include "dcfs/testonly/invariant_checker.h"
#include "dcfs/testonly/list_and_probe.h"
#include "dcfs/testonly/observers.h"
#include "dcfs/testonly/own_request.h"
#include "dcfs/testonly/trace_recorder.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "sqlite3.h"
#include "test/qemu/guest/coarse_clock.h"

namespace dcfs {
namespace {

// chmod grants only the owner read and write access to the file.
constexpr mode_t kOwnerReadWrite = 0600;

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::AllOf;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::HasSubstr;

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

  // d is listed, with every name known but in readdirplus_partly.
  void PrepareListed(std::string_view scenario) {
    if (scenario != "readdirplus_partly") {
      ASSERT_THAT(ListAndProbe(ctx_, d_), IsOk());
    }
    ASSERT_THAT(List(d_, false), IsOk());
    ASSERT_OK_AND_ASSIGN(InodeId f0, Id("f0", d_));
    // An entry's attributes unknown, and for a readdirplus "."'s too:
    // refreshed by the request.
    ASSERT_THAT(MarkAttrsUnknown(ctx_, f0), IsOk());
    if (scenario != "lookup_refresh") {
      ASSERT_THAT(MarkAttrsUnknown(ctx_, d_), IsOk());
    }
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
      ASSERT_NO_FATAL_FAILURE(PrepareListed(scenario));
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
    if (scenario == "setattr") {
      return -Chmod(f_, S_IFREG | kOwnerReadWrite).error;
    }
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
  // What it replies, interrupted or not.
  int error = 0;
};

// The runs, in hooks (an OpenNode is two: open_by_handle_at and its identity
// statx; a refresh is an OpenNode): the code's form of the
// model's Run(kind). A lookup resolves its one name (an OpenNode and a statx).
// A population's are its OpenNode and statx, and the volume's mark, and it asks
// for its maximum name length; a readdirplus resolves one name before that if
// it has none to answer with. A readdirplus refreshes its first entry. Every
// other request makes each call that it makes uninterrupted.
const InterruptCase kInterruptCases[] = {
    {.scenario = "lookup", .run = 3},
    {.scenario = "lookup_refresh", .run = 2},
    // Of an object that an NFS client's handle names and the cache has lost.
    {.scenario = "lookup_handle", .run = 3},
    {.scenario = "readdir_uncached", .run = 5, .reads = 2},
    // Its names' end, too: there is no name to give before it.
    {.scenario = "readdir_empty", .run = 5, .reads = 2},
    {.scenario = "readdir_large", .run = 5},
    {.scenario = "readdirplus", .run = 2},
    {.scenario = "readdirplus_parent", .run = 2},
    // The first unknown name's end is at the directory's OpenNode: then "."'s
    // refresh follows it, as the reply has no entry before that.
    {.scenario = "readdirplus_partly", .run = 4},
    {.scenario = "getattr", .run = 2},
    {.scenario = "getattr_held", .run = 1},
    {.scenario = "opendir", .run = 2},
    {.scenario = "create", .run = 5},
    {.scenario = "create_file", .run = 9},
    {.scenario = "unlink", .run = 5},
    {.scenario = "rename", .run = 7},
    {.scenario = "rename_whiteout", .run = 7},
    {.scenario = "setattr", .run = 8},
    {.scenario = "write", .run = 1},
    {.scenario = "release", .run = 1},
    {.scenario = "fsyncdir", .run = 2},
    // Of names in a directory that is not listed yet. A request that needs a
    // name resolves it alone; a rename does so for each of its two. A create
    // needs none unless it fails, and then after its syscall.
    {.scenario = "readdirplus_unlisted", .run = 8, .reads = 2},
    {.scenario = "create_unlisted", .run = 6},
    {.scenario = "create_unlisted_exists", .run = 8, .error = EEXIST},
    {.scenario = "create_file_unlisted", .run = 10},
    {.scenario = "unlink_unlisted", .run = 9},
    {.scenario = "rename_unlisted", .run = 17},
    {.scenario = "rename_unlisted_over", .run = 18},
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
                std::cmp_less_equal(probes, kProbesOfOneRequest) &&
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
    SweepRun worst;
    int64_t most_other = 0;
    for (int at = -1; at < total; ++at) {
      SweepRun r = RunInterrupted(c, at, total);
      most_other = std::max(most_other, r.other);
      if (!r.within) findings.push_back(r.what);
      if (r.after >= worst.after) worst = std::move(r);
    }
    // For the log: the request's calls, and its longest run after an
    // interrupt. At most a dozen of the request's calls are listed.
    constexpr int kMaxLoggedCalls = 12;
    absl::PrintF(
        "INTERRUPT-SWEEP %s: %d backing calls (%s%s); the longest run after an "
        "interrupt: %s\n",
        c.scenario, total,
        absl::StrJoin(absl::MakeConstSpan(every).first(
                          std::min<size_t>(every.size(), kMaxLoggedCalls)),
                      "; "),
        total > kMaxLoggedCalls ? "; ..." : "", worst.what);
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

// --- The fault sweep ---------------------------------------------------------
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
    AssertMayWaitForDisk();
    SetUp();
    MakeTree();
    if (workload == kMissedRemovals) {
      ASSERT_THAT(BackingLinkat(DirFd::Cwd(), Path("f3"), DirFd::Cwd(),
                                Path("e1/.nfs01"), 0),
                  IsOk());
    }
    opens_cache_again_ = true;  // CheckAndRecover.
    Start();
    if (OnNfs(workload)) {
      HideRemovedFiles();
      if (workload == kMissedRemovals) {
        ASSERT_THAT(hidden_->BeginRun(), IsOk());
      }
      ASSERT_THAT(SetBootId(db_, "boot"), IsOk());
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
    // Distinct whole seconds since the epoch for the two SETATTR fields.
    constexpr uint64_t kAccessSeconds = 1000;
    constexpr uint64_t kModificationSeconds = 2000;
    in.atime = kAccessSeconds;
    in.mtime = kModificationSeconds;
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
          // Continue immediately after the three bytes of "abc".
          constexpr int kSecondWriteOffset = 3;
          Write(f, fh, "defgh", kSecondWriteOffset);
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
        Chmod(f, kOwnerReadWrite);
        Setattr(f, FATTR_SIZE, 2);
        Setattr(f, FATTR_ATIME | FATTR_MTIME, 0);
        Getattr(f);
      }
      if (InodeId d = L(kRootInode, "d"); d != 0) Chmod(d, kOwnerOnly);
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
    AssertMayWaitForDisk();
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
    fs_->KeepForDeadConnections(request_, {}, fusectl);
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
    OwnRequest request;
    ctx.events = observers_.get();
    if (ctx_.hidden_files.has_value()) HideRemovedFilesIn(ctx, "boot");
    if (absl::Status set = SetNoAtime(mounts); !set.ok()) {
      return {set.ToString()};
    }
    absl::StatusOr<FileDescriptor> source = OpenSource();
    absl::Status started = source.status();
    if (started.ok()) started = SetCleanShutdown(recovered, false);
    if (started.ok()) {
      started = Startup(ctx, request, *std::move(source), "boot", kMountId);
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
class NfsFaultSitesTest
    : public testing::TestWithParam<
          bedrock::NamedInput<std::vector<std::string_view>>> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(NfsFaultSitesTest, EveryCallFailedOnce) {
  SweepWorkloads(GetParam().input);
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, NfsFaultSitesTest,
    testing::Values(
        bedrock::NamedInput<std::vector<std::string_view>>{"ARemoval",
                                                           {"removals-on-nfs"}},
        bedrock::NamedInput<std::vector<std::string_view>>{
            "ARefusedReplacement", {"refused-replacements-on-nfs"}},
        bedrock::NamedInput<std::vector<std::string_view>>{
            "AnUnansweredReplacement", {"unanswered-replacements-on-nfs"}},
        bedrock::NamedInput<std::vector<std::string_view>>{
            "ARefusedHiddenName", {"refused-hidden-names-on-nfs"}},
        bedrock::NamedInput<std::vector<std::string_view>>{
            "ADirectorysRemoval", {"directories-on-nfs"}},
        bedrock::NamedInput<std::vector<std::string_view>>{"AStart",
                                                           {"start-on-nfs"}},
        bedrock::NamedInput<std::vector<std::string_view>>{
            "WhatIsNotSure", {"doubts-on-nfs", "missed-removals-on-nfs"}}),
    bedrock::CaseName());

// The sweep's self-check: an iteration that breaks an invariant is
// reported, naming the site it failed.
TEST(FaultSitesTest, SweepReportsABrokenInvariant) {
  // A few iterations are enough to see a report. The sweep looks at the
  // limit between sites only, so it can run more.
  constexpr int kSampleIterations = 3;
  absl::flat_hash_set<std::string> done;
  SweepResult r = SweepWorkload(
      "mkdir", done,
      [](FaultIteration &it) {
        // A phase 1 left its dirty row; the in-memory flag says none.
        it.BreakDirtyAny();
      },
      /*max_iterations=*/kSampleIterations);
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

constexpr int kWrongPoint = 73;  // its label is not the recorded one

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
    opens_cache_again_ = true;  // CheckAndRecover.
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
    OwnRequest request;
    ctx.events = observers_.get();
    if (absl::Status set = SetNoAtime(mounts); !set.ok()) {
      return {set.ToString()};
    }
    absl::StatusOr<FileDescriptor> source = OpenSource();
    absl::Status started =
        source.ok()
            ? Startup(ctx, request, *std::move(source), kCrashBoot, kMountId)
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
    if (HasFatalFailure() ||
        !StartRun(ctx_, request_, kCrashBoot, kMountId).ok()) {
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
    ExpectTraceIsRead(info->test_suite_name(), info->file());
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
    EXPECT_THAT(EndRun(), IsOk());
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
      if (HasFatalFailure() ||
          !StartRun(ctx_, request_, kCrashBoot, kMountId).ok()) {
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
    OwnRequest request;
    ctx.events = observers_.get();
    if (!SetNoAtime(mounts).ok()) return false;
    absl::StatusOr<FileDescriptor> source = OpenSource();
    return source.ok() &&
           Startup(ctx, request, *std::move(source), kCrashBoot, kMountId).ok();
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

struct CrashWorkload {
  std::string_view name;
  std::string_view workload;
  // The requests of it that fail with no fault, in order: opcode and errno.
  std::vector<std::pair<uint32_t, int>> failures = {};
};

// One case per workload: the target's shards divide them.
class CrashSweepTest : public testing::TestWithParam<CrashWorkload> {};

// No finding. With no fault the workload's requests succeed, but for its
// `failures`: one that failed unnoticed would leave a mutation unswept.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(CrashSweepTest, EachCrashIsRecoveredFrom) {
  std::string_view workload = GetParam().workload;
  CrashResult r = SweepCrashes(workload);
  absl::PrintF("CRASH-SWEEP %s: %d points, %d crashes\n", workload, r.points,
               r.points + 1);
  EXPECT_GT(r.points, 0);
  EXPECT_THAT(r.findings, ::testing::IsEmpty());
  EXPECT_EQ(r.failed_requests, GetParam().failures);
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, CrashSweepTest,
    testing::Values(
        CrashWorkload{
            "Lookup", "lookup", {{FUSE_LOOKUP, ENOENT}, {FUSE_LOOKUP, ENOENT}}},
        CrashWorkload{"Create", "create", {{FUSE_CREATE, EEXIST}}},
        CrashWorkload{"Write", "write"},
        CrashWorkload{"Unlink", "unlink", {{FUSE_UNLINK, ENOENT}}},
        CrashWorkload{"Rename", "rename", {{FUSE_RENAME, ENOENT}}},
        CrashWorkload{"Mkdir", "mkdir", {{FUSE_MKDIR, EEXIST}}},
        CrashWorkload{"Rmdir",
                      "rmdir",
                      {{FUSE_RMDIR, ENOTEMPTY},
                       {FUSE_RMDIR, ENOENT},
                       {FUSE_RMDIR, ENOTDIR}}},
        CrashWorkload{"Setattr", "setattr"},
        CrashWorkload{"Xattr",
                      "xattr",
                      {{FUSE_GETXATTR, ENODATA}, {FUSE_REMOVEXATTR, ENODATA}}},
        CrashWorkload{"Readdir", "readdir"},
        CrashWorkload{"OpenRelease", "open-release"},
        CrashWorkload{"Forget", "forget"},
        CrashWorkload{"MknodSymlink", "mknod-symlink"},
        CrashWorkload{"Link", "link", {{FUSE_LINK, EEXIST}}},
        CrashWorkload{"Exchange", "exchange", {{FUSE_RENAME2, EEXIST}}},
        CrashWorkload{"IoctlFlags", "ioctl-flags"},
        CrashWorkload{"Tmpfile", "tmpfile"},
        CrashWorkload{"WrittenForget", "written-forget"},
        CrashWorkload{"Relink", "relink"},
        CrashWorkload{"LinkClosedTmpfile", "link-closed-tmpfile"},
        CrashWorkload{"RemoveXattr", "removexattr"},
        CrashWorkload{"Sync", "sync"}, CrashWorkload{"Shutdown", "shutdown"},
        CrashWorkload{"CrashedStart", kCrashedStart},
        CrashWorkload{"Fallocate", "fallocate"},
        CrashWorkload{"CopyFileRange", "copy-file-range"},
        CrashWorkload{"Chown", "chown"},
        CrashWorkload{"SetattrAll", "setattr-all"},
        CrashWorkload{"RenameDirs", "rename-dirs"},
        CrashWorkload{"Readlink", "readlink"},
        CrashWorkload{"UnlinkedOpen", "unlinked-open"},
        CrashWorkload{"WriteNoRelease", "write-no-release"}),
    bedrock::CaseName());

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

struct TracedCrash {
  std::string_view name;
  std::string_view workload;
  std::string_view syscall;
};

class CrashTraceTest : public testing::TestWithParam<TracedCrash> {};

// One crash per mutation kind formal/Trace.tla follows (a create, an
// unlink, a rename in one directory, an attribute change), right after its
// syscall and before its phase 3 commits (the first transaction point
// after the syscall's), recorded as the daemon's recorder records:
// //dcfs:dir_cache_fs_trace_c_test validates the trace through the crash
// and the recovery against the model. The recovery is checked here too.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(CrashTraceTest, ACrashBeforePhase3IsRecoveredFrom) {
  const auto &[name, workload, syscall] = GetParam();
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

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, CrashTraceTest,
    testing::Values(TracedCrash{"Create", "one-create", "openat"},
                    TracedCrash{"Mkdir", "one-mkdir", "mkdirat"},
                    TracedCrash{"Unlink", "one-unlink", "unlinkat"},
                    TracedCrash{"Rename", "one-rename", "renameat2"},
                    TracedCrash{"Chmod", "one-chmod", "SetAttrFd"},
                    TracedCrash{"Setxattr", "one-setxattr", "ApplyXattrOpOn"}),
    bedrock::CaseName());

}  // namespace
}  // namespace dcfs
