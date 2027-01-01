// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The instructions that DirCacheFS runs for each hot operation. A file of its
// own as it is x86-64 only, which its valgrind and cpuid are.

#include <endian.h>
#include <fcntl.h>
#include <linux/fuse.h>

// include-cleaner looks for WIFEXITED in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <stdlib.h>
#include <sys/personality.h>
#include <sys/types.h>

#include <array>
#include <cerrno>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <memory>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/log/check.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/string_view.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/syscalls_extra.h"
#include "callgrind.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/protocol_events.h"
#include "dcfs/testonly/dir_cache_fs_test_fixture.h"
#include "dcfs/testonly/fs_faults.h"
#include "dcfs/testonly/instruction_pins.h"
#include "dcfs/testonly/list_and_probe.h"
#include "dcfs/testonly/observers.h"
#include "dcfs/testonly/synthetic_cpu.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::IsEmpty;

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
    "# A `pass/` row has the instructions that a future LLVM pass would take\n"
    "# away (FuturePass says what may be one). They are beside the pin, not "
    "in\n"
    "# it: the rest is held to its 1%. The row goes when its pass comes.\n"
    "# shrink-only: count prefix=op/ prefix=pass/\n"
    "# op/NAME COUNT, pass/NAME/PASS COUNT | general: PLACE,\n"
    "# fn/NAME<TAB>COUNT<TAB>FUNCTION\n";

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
    for (size_t i = 0; i < kN; ++i) {
      DoOne(operation, i);
      if (HasFatalFailure()) return;
    }
  }

  // The `i`-th of the 100 of `operation`.
  void DoOne(std::string_view operation, size_t i) {
    if (operation == "lookup") {
      auto [reply, entry] = Lookup(kRootInode, absl::StrFormat("src%03d", i));
      ASSERT_EQ(reply.error, 0);
      ids_[i] = static_cast<InodeId>(entry.nodeid);
    } else if (operation == "getattr") {
      ASSERT_EQ(Getattr(ids_[i]).first.error, 0);
    } else if (operation == "create") {
      created_[i] = Create(kRootInode, absl::StrFormat("new%03d", i), O_RDWR);
      ASSERT_EQ(created_[i].reply.error, 0);
    } else if (operation == "write4k") {
      ASSERT_EQ(Write(created_[i].id, created_[i].fh, page_, 0).error, 0);
    } else if (operation == "fsync") {
      ASSERT_EQ(Fsync(created_[i].id, created_[i].fh).error, 0);
    } else if (operation == "readdir100") {
      ASSERT_GT(List(many_, false)->size(), 0u);
    } else if (operation == "rename") {
      ASSERT_EQ(Rename(kRootInode, absl::StrFormat("src%03d", i), kRootInode,
                       absl::StrFormat("ren%03d", i))
                    .error,
                0);
    } else if (operation == "unlink") {
      ASSERT_EQ(Unlink(kRootInode, absl::StrFormat("ren%03d", i)).error, 0);
    } else if (operation == "release") {
      ASSERT_EQ(Release(created_[i].id, created_[i].fh).error, 0);
    } else if (operation == "readlink") {
      ASSERT_EQ(Send(FUSE_READLINK, static_cast<uint64_t>(ids_[i]), "").error,
                0);
    } else {
      FAIL() << "no operation " << operation;
    }
  }

  void Workload(std::string_view operation) {
    ASSERT_EQ(SyntheticCpu(), kSyntheticCpu)
        << "valgrind gave this program another CPU than the one the pins were "
           "measured on (a host without AVX2?): glibc picks other string "
           "functions, and every count moves";
    std::vector<std::string_view> before = Prerequisites(operation);
    auto needs = [&](std::string_view other) {
      return operation == other || absl::c_linear_search(before, other);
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
    // The root is warm, as the daemon has it once anything has listed it.
    ASSERT_THAT(ListAndProbe(ctx_, kRootInode), IsOk());
    ASSERT_THAT(List(kRootInode, false), IsOk());
    if (operation == "readdir100") {
      ASSERT_OK_AND_ASSIGN(many_, Id("many"));
      ASSERT_THAT(ListAndProbe(ctx_, many_), IsOk());  // so is the directory
      ASSERT_GT(List(many_, false)->size(), 0u);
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
  const std::string page_ = std::string(kFourKiB, 'x');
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
  ASSERT_OK_AND_ASSIGN(FileDescriptor pins_fd,
                       BackingOpenat(DirFd::Cwd(), kPinsPath, O_RDONLY));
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
    measured[std::string(operation)] = *std::move(profile);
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
      RenderPins(kPinsHeader, kCountedOperations, pins, measured),
      "PINS-END\n");
  ADD_FAILURE() << report;
}

}  // namespace
}  // namespace dcfs
