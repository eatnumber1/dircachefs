// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/run_qemu_calls.h"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/time/time.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/environment.h"
#include "test/qemu/environment_of_this_process.h"
#include "test/qemu/spawn.h"
#include "test/qemu/test_environment_value.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

// A /proc/pressure/cpu whose tasks have waited for `waited` in all.
std::string Pressure(absl::Duration waited) {
  return absl::StrCat("some avg10=0.00 avg60=0.00 avg300=0.00 total=",
                      absl::ToInt64Microseconds(waited),
                      "\nfull avg10=0.00 avg60=0.00 avg300=0.00 total=0\n");
}

// The path the environment variable `name` holds, from the root: run-qemu.sh
// changes its directory.
std::string PathInEnvironment(std::string_view name) {
  std::string path = TestEnvironmentValue(name);
  if (path.starts_with('/')) return path;
  absl::StatusOr<std::string> here = syscalls::getcwd();
  EXPECT_THAT(here.status(), IsOk());
  return here.ok() ? absl::StrCat(*here, "/", path) : "";
}

}  // namespace

void RunQemuCalls::SetUp() {
  directory_ = absl::StrCat(testing::TempDir(), "run-qemu");
  RemoveAll(directory_);
  ASSERT_THAT(MakeDirectory(directory_), IsOk());
  ASSERT_THAT(MakeDirectory(Path("bin")), IsOk());
  std::string fake = PathInEnvironment("FAKE_RUN_QEMU_TOOL");
  for (std::string_view name :
       {"qemu", "qemu-img", "mke2fs", "mkfs-xfs", "mkfs-btrfs"}) {
    ASSERT_THAT(syscalls::symlink(fake, Path(absl::StrCat("bin/", name))),
                IsOk());
  }
  ASSERT_THAT(
      syscalls::symlink(PathInEnvironment("FAKE_TASKSET"), Path("bin/taskset")),
      IsOk());
  for (std::string_view name : {"kernel", "qboot.rom", "mke2fs.conf"}) {
    Write(name, "");
  }
  Write("initrd", "BASE");
  kernel_ = Path("kernel");
  tools_ = {"--mke2fs",      Path("bin/mke2fs"),
            "--mke2fs-conf", Path("mke2fs.conf"),
            "--mkfs-xfs",    Path("bin/mkfs-xfs"),
            "--mkfs-btrfs",  Path("bin/mkfs-btrfs"),
            "--cmdline",     "dcfs_xfs_mkfs=-i,exchange=1"};
  ASSERT_OK_AND_ASSIGN(Environment ambient, EnvironmentOfThisProcess());
  environment_ = ambient.Without("DCFS_NOISY")
                     .Without("DCFS_SEED")
                     .Without("DCFS_FORCE_CPUS")
                     .Without("DCFS_FORCE_TCG")
                     .Without("DCFS_PIN_NON_SMT")
                     .With("FAKE_RUN_QEMU_DIRECTORY", directory_)
                     .With("TEST_TMPDIR", Path("tmp"))
                     .With("TEST_UNDECLARED_OUTPUTS_DIR", Path("out"));
}

void RunQemuCalls::TearDown() { RemoveAll(directory_); }

RunQemuCalls::Outcome RunQemuCalls::Run(const Invocation &invocation) {
  for (std::string_view name : {"tmp", "out", "initrd.seen"}) {
    RemoveAll(Path(name));
  }
  EXPECT_THAT(MakeDirectory(Path("tmp")), IsOk());
  EXPECT_THAT(MakeDirectory(Path("out")), IsOk());
  Write("calls", "");
  std::string_view verdict =
      invocation.unit ? "DCFS-TEST-EXIT=0\n" : "ALL-TESTS-PASSED\n";
  Write("console", invocation.console.has_value()
                       ? *invocation.console
                       : absl::StrCat(kMemLine, verdict));
  std::string launcher = PathInEnvironment("HOST_SH_LAUNCHER");
  std::vector<std::string> argv = {launcher, PathInEnvironment("RUN_QEMU")};
  if (invocation.unit) argv.emplace_back("--unit");
  argv.insert(argv.end(),
              {"--qemu", Path("bin/qemu"), "--qboot", Path("qboot.rom")});
  argv.insert(argv.end(), tools_.begin(), tools_.end());
  argv.insert(argv.end(), invocation.options.begin(), invocation.options.end());
  argv.insert(argv.end(), {kernel_, Path("initrd")});
  if (!invocation.unit) argv.emplace_back("test.sh");
  argv.insert(argv.end(), invocation.disks.begin(), invocation.disks.end());
  std::vector<std::pair<std::string, std::string>> variables =
      environment_.Entries();
  absl::StatusOr<SpawnResult> result = Spawn(
      launcher, argv, {.environment = variables, .replace_environment = true});
  EXPECT_THAT(result.status(), IsOk());
  if (!result.ok()) return {.output = result.status().ToString()};
  return {.passed = result->wait_status == 0, .output = result->output};
}

void RunQemuCalls::ExpectRefused(const Invocation &invocation,
                                 std::string_view why) {
  Outcome outcome = Run(invocation);
  EXPECT_FALSE(outcome.passed) << outcome.output;
  EXPECT_THAT(outcome.output, HasSubstr(why));
  for (std::string_view name :
       {"qemu", "qemu-img", "mke2fs", "mkfs-xfs", "mkfs-btrfs"}) {
    EXPECT_THAT(CallsOf(name), IsEmpty()) << name << " ran";
  }
}

void RunQemuCalls::ExpectRefusedToBoot(const Invocation &invocation,
                                       std::string_view why) {
  Outcome outcome = Run(invocation);
  EXPECT_FALSE(outcome.passed) << outcome.output;
  EXPECT_THAT(outcome.output, HasSubstr(why));
  EXPECT_THAT(Boots(), IsEmpty());
}

std::vector<std::vector<std::string>> RunQemuCalls::ArgumentsOf(
    std::string_view name) const {
  std::vector<std::vector<std::string>> calls;
  std::string text = Contents("calls");
  for (std::string_view line : absl::StrSplit(text, '\n', absl::SkipEmpty())) {
    std::vector<std::string> words = absl::StrSplit(line, '\t');
    if (words[0] != name) continue;
    words.erase(words.begin());
    calls.push_back(std::move(words));
  }
  return calls;
}

std::vector<std::string> RunQemuCalls::CallsOf(std::string_view name) const {
  std::vector<std::string> calls;
  for (const std::vector<std::string> &arguments : ArgumentsOf(name)) {
    calls.push_back(absl::StrJoin(arguments, " "));
  }
  return calls;
}

std::vector<std::vector<std::string>> RunQemuCalls::Boots() const {
  std::vector<std::vector<std::string>> boots = ArgumentsOf("qemu");
  std::erase(boots, std::vector<std::string>{"--version"});
  return boots;
}

std::vector<std::string> RunQemuCalls::GuestArguments() const {
  std::vector<std::vector<std::string>> boots = Boots();
  EXPECT_EQ(boots.size(), 1u) << "guests booted";
  return boots.empty() ? std::vector<std::string>{} : boots.front();
}

void RunQemuCalls::LoadHost(absl::Duration waited) {
  Write("clock", "1000\n1010\n");
  constexpr absl::Duration kBefore = absl::Seconds(5);
  Write("pressure", Pressure(kBefore));
  Write("pressure.after", Pressure(kBefore + waited));
  environment_ =
      environment_.With("DCFS_PRESSURE_FILE", Path("pressure"))
          .With("DCFS_PRESSURE_PROBE", PathInEnvironment("FAKE_CLOCK"))
          .With("FAKE_CLOCK_PROBE", PathInEnvironment("DCFS_PRESSURE_PROBE"))
          .With("FAKE_CLOCK_FILE", Path("clock"));
}

std::string RunQemuCalls::Path(std::string_view name) const {
  return absl::StrCat(directory_, "/", name);
}

std::string RunQemuCalls::Contents(std::string_view name) const {
  absl::StatusOr<std::string> text = ReadFileToString(Path(name));
  EXPECT_THAT(text.status(), IsOk());
  return text.ok() ? *text : "";
}

std::vector<std::string> RunQemuCalls::FilesOf(std::string_view name) const {
  absl::StatusOr<std::vector<std::string>> files = ListDirectory(Path(name));
  EXPECT_THAT(files.status(), IsOk());
  return files.ok() ? *files : std::vector<std::string>{};
}

void RunQemuCalls::Write(std::string_view name,
                         std::string_view contents) const {
  EXPECT_THAT(WriteStringToFile(Path(name), contents), IsOk());
}

}  // namespace dcfs
