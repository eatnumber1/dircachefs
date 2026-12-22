// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What CI's test driver does, case by case (tools/ci_driver_cases.h), against
// the goldens of tools/testdata/ci_test_driver/: the commands it gives the
// gate, what it writes to standard output and error, and its exit status.
// Those goldens are what the bash script it replaced did
// (the goldens were written by running that script over the same cases).
#include "tools/ci_test_driver.h"

#include <algorithm>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/ci_driver_cases.h"
#include "tools/ci_system_host.h"

namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::Not;

constexpr char kGoldens[] = "/test/data/testdata/ci_test_driver";
constexpr char kFakeQueryFile[] = "/fake/query-file";
constexpr size_t kTooLarge = 1 << 16;  // more than the 4 KiB tmpfs holds
// Where the gate command is in the argv of a call: python3 -I GATE bazel CMD.
constexpr size_t kCommandIndex = 4;

// What goes wrong in a ScriptedHost, which the cases (they all succeed) leave
// out.
struct Faults {
  // The gate command (argv[4]) whose program cannot be started; the call is
  // recorded all the same.
  std::string unstartable_command;
  absl::Status make_directories;
  absl::Status temporary_file;
};

// A CiHost whose programs are the CiGateDouble, whose files are in memory and
// whose output is recorded, both apart and in the order written.
class ScriptedHost : public CiHost {
 public:
  explicit ScriptedHost(CiCanned canned, Faults faults = {})
      : gate_(std::move(canned)), faults_(std::move(faults)) {}

  absl::StatusOr<CiProcessResult> Run(std::span<const std::string> argv,
                                      bool capture_stdout) override {
    CiReply reply = gate_.Handle(
        argv, [this](const std::string &) -> absl::StatusOr<std::string> {
          return query_file_;
        });
    if (argv.size() > kCommandIndex &&
        argv[kCommandIndex] == faults_.unstartable_command) {
      return absl::UnavailableError(
          absl::StrCat(argv[kCommandIndex], " cannot be started"));
    }
    if (capture_stdout) {
      Err(reply.err);
      return CiProcessResult{.exit_code = reply.exit_code, .output = reply.out};
    }
    Out(reply.out);
    Err(reply.err);
    return CiProcessResult{.exit_code = reply.exit_code};
  }
  absl::Status MakeDirectories(std::string_view path) override {
    made_directory_ = std::string(path);
    return faults_.make_directories;
  }
  absl::StatusOr<std::string> WriteTemporaryFile(
      std::string_view contents) override {
    if (!faults_.temporary_file.ok()) return faults_.temporary_file;
    query_file_ = std::string(contents);
    return std::string(kFakeQueryFile);
  }
  void RemoveFile(std::string_view) override {}
  void Out(std::string_view text) override {
    out_ += text;
    output_ += text;
  }
  void Err(std::string_view text) override { output_ += text; }

  CiOutcome Finish(int exit_code) const {
    return {.exit_code = exit_code,
            .out = out_,
            .output = output_,
            .calls = gate_.log(),
            .made_directory = made_directory_};
  }

 private:
  CiGateDouble gate_;
  Faults faults_;
  std::string query_file_;
  std::string out_;
  std::string output_;
  std::string made_directory_;
};

TEST(CiTestDriverTest, EveryCaseDoesWhatItsGoldenSays) {
  std::vector<CiCase> cases = CiCases();
  ASSERT_FALSE(cases.empty());
  for (const CiCase &test_case : cases) {
    ScriptedHost host(test_case.canned);
    int exit_code =
        DriveCiTest(test_case.args,
                    {.kvm = test_case.kvm, .profile = test_case.profile}, host);
    absl::StatusOr<std::string> golden = ReadFileToString(
        absl::StrCat(kGoldens, "/", test_case.name, ".golden"));
    ASSERT_TRUE(golden.ok()) << test_case.name << ": " << golden.status();
    EXPECT_EQ(CiGolden(test_case, host.Finish(exit_code)), *golden)
        << test_case.name;
  }
}

// The three long tests of the table (tools/ci_test_weights.h) sit at positions
// 0, 3 and 6 of the sorted listing: dealt by position they would all be shard
// 0's (966 s of 972), dealt by weight each shard gets one. The run before
// this change dealt presubmit's shards 2253 s, 3590 s and 2606 s (serial test
// time, run 50861432183).
TEST(CiTestDriverShardTest, LongTestsAreSpreadOverTheShardsByTheirSeconds) {
  constexpr int kShards = 3;
  constexpr size_t kTargets = 7;
  CiCanned canned;
  canned.labels_of_size = {
      {"small",
       {"//formal:kcache_expiring_test", "//g:f1", "//g:f2",
        "//test/qemu:trace_removed_test", "//test/qemu:trace_s1",
        "//test/qemu:trace_s2", "//test/qemu:trace_write_test"}}};
  std::vector<std::string> longs = {"//formal:kcache_expiring_test",
                                    "//test/qemu:trace_removed_test",
                                    "//test/qemu:trace_write_test"};
  size_t dealt = 0;
  for (int index = 0; index < kShards; ++index) {
    ScriptedHost host(canned);
    std::vector<std::string> args = {
        absl::StrCat("--shard=", index, "/", kShards), "--sizes=small",
        "--list"};
    int exit_code = DriveCiTest(args, {.kvm = true, .profile = ""}, host);
    ASSERT_EQ(exit_code, 0);
    std::string out = host.Finish(exit_code).out;
    size_t heavy = 0;
    for (const std::string &label : longs) {
      if (absl::StrContains(out, label + "\n")) ++heavy;
    }
    EXPECT_EQ(heavy, 1u) << "shard " << index << ":\n" << out;
    dealt += std::ranges::count(out, '\n');
  }
  EXPECT_EQ(dealt, kTargets) << "every target is dealt to exactly one shard";
}

// The outcome of the driver on `args` over a host with `faults`.
struct Faulty {
  int exit_code = 0;
  CiOutcome outcome;
};

Faulty DriveWithFaults(std::vector<std::string> args, std::string profile,
                       Faults faults) {
  ScriptedHost host(CiCases().front().canned, std::move(faults));
  int exit_code =
      DriveCiTest(args, {.kvm = true, .profile = std::move(profile)}, host);
  return {.exit_code = exit_code, .outcome = host.Finish(exit_code)};
}

TEST(CiTestDriverFaultTest, AQueryThatCannotBeMadeSaysWhyAndFails) {
  Faulty run = DriveWithFaults({"--shard=0/1", "--sizes=small"}, "",
                               {.unstartable_command = "query"});
  EXPECT_EQ(run.exit_code, 1);
  EXPECT_THAT(run.outcome.output,
              HasSubstr("test.sh: UNAVAILABLE: query cannot be started\n"
                        "test.sh: the query for targets that depend on the "
                        "static analyzer failed"));
  EXPECT_THAT(run.outcome.calls, Not(HasSubstr("[test]")));
}

TEST(CiTestDriverFaultTest, ATemporaryFileThatCannotBeMadeFailsTheListing) {
  Faulty run = DriveWithFaults({"--shard=0/1", "--sizes=small"}, "",
                               {.temporary_file = absl::InternalError("full")});
  EXPECT_EQ(run.exit_code, 1);
  EXPECT_THAT(run.outcome.output, HasSubstr("test.sh: INTERNAL: full\n"));
  EXPECT_THAT(run.outcome.calls, Not(HasSubstr("[cquery]")));
}

TEST(CiTestDriverFaultTest, AProfileDirectoryThatCannotBeMadeRunsNoTest) {
  Faulty run = DriveWithFaults({"--config=fast"}, "out/job.json.gz",
                               {.make_directories = absl::InternalError("no")});
  EXPECT_EQ(run.exit_code, 1);
  EXPECT_THAT(run.outcome.output, HasSubstr("test.sh: INTERNAL: no\n"));
  EXPECT_THAT(run.outcome.calls, Not(HasSubstr("[test]")));
  EXPECT_EQ(run.outcome.made_directory, "out");
}

TEST(CiTestDriverFaultTest, ABazelTestThatCannotStartStillKeepsTheLogs) {
  Faulty run =
      DriveWithFaults({"--config=fast"}, "", {.unstartable_command = "test"});
  EXPECT_EQ(run.exit_code, 127);
  EXPECT_THAT(run.outcome.output,
              HasSubstr("test.sh: UNAVAILABLE: test cannot be started\n"));
  EXPECT_THAT(run.outcome.calls,
              HasSubstr("call:\n  [./.github/ci/collect-logs.sh]\n"
                        "  [__config_fast]\n"));
}

TEST(SystemHostTest, RunsAProgramFoundOnPathAndCapturesItsOutput) {
  CiSystemHost host("/bin:/usr/bin", "/tmp");
  std::vector<std::string> echo = {"echo", "hello"};
  EXPECT_THAT(host.Run(echo, true),
              ::absl_testing::IsOkAndHolds(
                  AllOf(Field(&CiProcessResult::exit_code, 0),
                        Field(&CiProcessResult::output, "hello\n"))));
  std::vector<std::string> exit_three = {"sh", "-c", "exit 3"};
  EXPECT_THAT(
      host.Run(exit_three, false),
      ::absl_testing::IsOkAndHolds(Field(&CiProcessResult::exit_code, 3)));
  std::vector<std::string> killed = {"sh", "-c", "kill -9 $$"};
  EXPECT_THAT(host.Run(killed, false),
              ::absl_testing::IsOkAndHolds(
                  Field(&CiProcessResult::exit_code, 128 + 9)));
  std::vector<std::string> missing = {"no-such-program"};
  EXPECT_THAT(host.Run(missing, false),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(host.Run({}, false),
              ::absl_testing::StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(SystemHostTest, MakesNestedDirectoriesAndTemporaryFiles) {
  ASSERT_OK_AND_ASSIGN(std::string root, syscalls::mkdtemp("/tmp/host.XXXXXX"));
  CiSystemHost host("/bin", root);
  std::string nested = absl::StrCat(root, "/a/b/c");
  EXPECT_THAT(host.MakeDirectories(nested), ::absl_testing::IsOk());
  // Once more: a directory that exists is no error, as in mkdir -p.
  EXPECT_THAT(host.MakeDirectories(nested), ::absl_testing::IsOk());
  ASSERT_OK_AND_ASSIGN(std::string path,
                       host.WriteTemporaryFile("set(//a:b)\n"));
  EXPECT_THAT(ReadFileToString(path),
              ::absl_testing::IsOkAndHolds("set(//a:b)\n"));
  host.RemoveFile(path);
  EXPECT_THAT(ReadFileToString(path),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
  std::string file = absl::StrCat(root, "/a/file");
  ASSERT_OK_AND_ASSIGN(std::string made, host.WriteTemporaryFile("x"));
  EXPECT_THAT(syscalls::rename(made, file), ::absl_testing::IsOk());
  EXPECT_THAT(host.MakeDirectories(file),
              ::absl_testing::StatusIs(absl::StatusCode::kFailedPrecondition));
  RemoveAll(root);
}

TEST(SystemHostTest, ADirectoryUnderAFileIsAnError) {
  ASSERT_OK_AND_ASSIGN(std::string root, syscalls::mkdtemp("/tmp/host.XXXXXX"));
  CiSystemHost host("/bin", root);
  ASSERT_OK_AND_ASSIGN(std::string file, host.WriteTemporaryFile("x"));
  // Not EEXIST, which is no error for mkdir -p: the file is in the way, and
  // the error is the mkdir's, not that of the stat that follows it.
  EXPECT_THAT(host.MakeDirectories(absl::StrCat(file, "/below")),
              ::absl_testing::StatusIs(absl::StatusCode::kFailedPrecondition,
                                       HasSubstr("mkdir(")));
  RemoveAll(root);
}

TEST(SystemHostTest, AFileThatCannotBeWrittenIsRemoved) {
  ASSERT_OK_AND_ASSIGN(std::string root, syscalls::mkdtemp("/tmp/host.XXXXXX"));
  // One page of tmpfs, and the contents are larger.
  ASSERT_THAT(BackingMount("tmpfs", root, "tmpfs", 0, "size=4k"),
              ::absl_testing::IsOk());
  CiSystemHost host("/bin", root);
  EXPECT_THAT(host.WriteTemporaryFile(std::string(kTooLarge, 'x')),
              ::absl_testing::StatusIs(absl::StatusCode::kResourceExhausted));
  EXPECT_THAT(ListDirectory(root),
              ::absl_testing::IsOkAndHolds(::testing::IsEmpty()));
  EXPECT_THAT(BackingUmount2(root, 0), ::absl_testing::IsOk());
  RemoveAll(root);
}

TEST(SystemHostTest, TakesItsSettingsFromTheEnvironmentVariables) {
  CiVariables variables = {{"PATH", "/bin"},
                           {"TMPDIR", "/var/tmp"},
                           {"DCFS_CI_KVM", "1"},
                           {"DCFS_CI_PROFILE", "p.json.gz"}};
  CiEnvironment environment = CiEnvironmentFor(variables);
  EXPECT_TRUE(environment.kvm);
  EXPECT_EQ(environment.profile, "p.json.gz");
  CiVariables bare = {{"DCFS_CI_KVM", "0"}};
  EXPECT_FALSE(CiEnvironmentFor(bare).kvm);
  EXPECT_EQ(CiEnvironmentFor(bare).profile, "");
  EXPECT_FALSE(CiEnvironmentFor({}).kvm);
  // The directory of the temporary files: TMPDIR, else /tmp.
  ASSERT_OK_AND_ASSIGN(std::string root, syscalls::mkdtemp("/tmp/host.XXXXXX"));
  CiVariables with_directory = {{"TMPDIR", root}};
  CiSystemHost host = CiHostFor(with_directory);
  ASSERT_OK_AND_ASSIGN(std::string made, host.WriteTemporaryFile("a"));
  EXPECT_THAT(made, ::testing::StartsWith(absl::StrCat(root, "/tmp.")));
  host.RemoveFile(made);
  CiSystemHost default_host = CiHostFor({});
  ASSERT_OK_AND_ASSIGN(std::string in_tmp,
                       default_host.WriteTemporaryFile("b"));
  EXPECT_THAT(in_tmp, ::testing::StartsWith("/tmp/tmp."));
  default_host.RemoveFile(in_tmp);
  RemoveAll(root);
}

TEST(SystemHostTest, GoesToTheWorkspaceItIsGiven) {
  ASSERT_OK_AND_ASSIGN(std::string root, syscalls::mkdtemp("/tmp/host.XXXXXX"));
  EXPECT_THAT(CiEnterWorkspace({}), ::absl_testing::IsOk());
  EXPECT_THAT(CiEnterWorkspace({{"BUILD_WORKSPACE_DIRECTORY", ""}}),
              ::absl_testing::IsOk());
  ASSERT_THAT(CiEnterWorkspace({{"BUILD_WORKSPACE_DIRECTORY", root}}),
              ::absl_testing::IsOk());
  EXPECT_THAT(syscalls::getcwd(), ::absl_testing::IsOkAndHolds(root));
  EXPECT_THAT(CiEnterWorkspace({{"BUILD_WORKSPACE_DIRECTORY", "/no/such"}}),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(syscalls::chdir("/"), ::absl_testing::IsOk());
  RemoveAll(root);
}

}  // namespace
}  // namespace dcfs
