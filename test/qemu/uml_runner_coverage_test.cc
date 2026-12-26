// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// uml_runner under `bazel coverage` (rows F1598, F1540): a UML guest
// contributes its coverage as a QEMU guest does. The runner gives the guest an
// extra disk (dcfs_cov=), reads the tar of profiles the guest left on it and
// has cov_collect turn them into the run's lcov file in COVERAGE_DIR. The
// kernel is the fake qemu (fake_qemu.cc), which writes a canned tar to that
// disk and prints a canned console; the script is a stand-in for cov-lcov.sh
// that lists the profiles it was given. Environment, from BUILD.bazel:
// UML_RUNNER, FAKE_QEMU, COV_COLLECT.
#include <sys/wait.h>

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/spawn.h"
#include "test/qemu/test_environment_value.h"
#include "test/qemu/uml_boot_marker.h"

namespace dcfs {
namespace {

using ::testing::ContainsRegex;

constexpr std::size_t kBlock = 512;
// The tar header fields TarOf sets (POSIX ustar): the size in octal and the
// type of the entry.
constexpr std::size_t kSizeOffset = 124;
constexpr std::size_t kSizeDigits = 11;
constexpr std::size_t kTypeOffset = 156;

// A tar of the one regular file `name` holding `bytes` (under 512), ended by
// two zero blocks.
std::string TarOf(std::string_view name, std::string_view bytes) {
  std::string header(kBlock, '\0');
  header.replace(0, name.size(), name);
  header.replace(kSizeOffset, kSizeDigits, "00000000003");
  header[kTypeOffset] = '0';
  std::string data(bytes);
  data.resize(kBlock, '\0');
  return header + data + std::string(2 * kBlock, '\0');
}

constexpr std::string_view kMem =
    "MEM total=268435456 min_avail=200000000 peak_used=50000000 "
    "peak_shmem=1000000\n";

class UmlRunnerCoverageTest : public testing::Test {
 protected:
  void SetUp() override {
    absl::StatusOr<std::string> work =
        MakeTempDirectory(TestEnvironmentValue("TEST_TMPDIR"), "covrun.");
    ASSERT_TRUE(work.ok()) << work.status();
    work_ = *work;
    for (std::string_view file : {"initramfs", "init", "wrapper", "needs",
                                  "provides", "mke2fs.conf", "object"}) {
      ASSERT_TRUE(WriteStringToFile(Path(file), "").ok()) << file;
    }
    ASSERT_TRUE(MakeDirectory(Path("coverage")).ok());
    ASSERT_TRUE(WriteStringToFile(Path("tar"), TarOf("x.profraw", "abc")).ok());
    // The declared host tools: a directory whose `sh` is the stand-in.
    ASSERT_TRUE(MakeDirectory(Path("tools")).ok());
    ASSERT_TRUE(WriteStringToFile(Path("tools/marker"), "").ok());
    ASSERT_TRUE(
        syscalls::symlink(Absolute(TestEnvironmentValue("FAKE_COV_SCRIPT")),
                          Path("tools/sh"))
            .ok());
    SetConsole("");
  }

  void TearDown() override { RemoveAll(work_); }

  // The console of a guest that passed, around `extra` lines.
  void SetConsole(std::string_view extra) {
    ASSERT_TRUE(
        WriteStringToFile(Path("serial"),
                          absl::StrCat(kUmlBootMarker, "\nTEST first PASS\n",
                                       extra, kMem, "DCFS-TEST-EXIT=0\n"))
            .ok());
  }

  struct Outcome {
    int exit_code = -1;
    std::string output;
  };

  static std::string Absolute(const std::string &path) {
    if (path.starts_with('/')) return path;
    absl::StatusOr<std::string> here = syscalls::getcwd();
    EXPECT_TRUE(here.ok()) << here.status();
    return absl::StrCat(here.ok() ? *here : ".", "/", path);
  }

  // Runs uml_runner on a unit guest with the coverage flags (the test's disks
  // `disks`, and the llvm-profdata argument `profdata` of the stand-in
  // script) when `coverage`, else without them. `options` come before the
  // kernel.
  Outcome Run(bool coverage, std::vector<std::string> disks = {},
              std::string_view profdata = "profdata",
              std::vector<std::string> options = {}) {
    std::string fake = Absolute(TestEnvironmentValue("FAKE_QEMU"));
    std::string runner = Absolute(TestEnvironmentValue("UML_RUNNER"));
    std::vector<std::string> argv = {runner,
                                     "--mke2fs",
                                     fake,
                                     "--mke2fs-conf",
                                     Path("mke2fs.conf"),
                                     "--mkfs-xfs",
                                     fake,
                                     "--mkfs-btrfs",
                                     fake,
                                     "--guest-init",
                                     Path("init"),
                                     "--guest-wrapper",
                                     Path("wrapper"),
                                     "--label",
                                     "//x:y",
                                     "--needs",
                                     Path("needs"),
                                     "--provides",
                                     Path("provides")};
    // What only an ext guest provides: the one needs file serves both here.
    if (provides_ext_) {
      argv.insert(argv.end(), {"--provides-ext", Path("provides")});
    }
    if (coverage) {
      argv.insert(
          argv.end(),
          {"--cov-collect", Absolute(TestEnvironmentValue("COV_COLLECT")),
           "--cov-script", "cov-lcov.sh", "--cov-llvm-profdata",
           std::string(profdata), "--cov-llvm-cov", "llvm-cov", "--cov-object",
           Path("object")});
    }
    argv.insert(argv.end(), options.begin(), options.end());
    argv.insert(argv.end(), {fake, Path("initramfs")});
    argv.insert(argv.end(), disks.begin(), disks.end());
    std::vector<std::pair<std::string, std::string>> environment = {
        {"TEST_TMPDIR", work_},
        {"TEST_TARGET", "//t:a b_uml"},
        {"FAKE_QEMU_SERIAL", Path("serial")},
        {"FAKE_QEMU_COV_TAR", Path("tar")},
        {"DCFS_HOST_TOOLS", Path("tools/marker")},
        {"FAKE_UML_HOST_ARGS", Path("host_args")},
        {"FAKE_QEMU_ARGS", Path("qemu_args")}};
    if (coverage) environment.emplace_back("COVERAGE_DIR", Path("coverage"));
    absl::StatusOr<SpawnResult> result =
        Spawn(runner, argv, {.environment = environment});
    if (!result.ok()) {
      ADD_FAILURE() << result.status();
      return {};
    }
    return {.exit_code = WIFEXITED(result->wait_status)
                             ? WEXITSTATUS(result->wait_status)
                             : -1,
            .output = result->output};
  }

  // Whether Run passes --provides-ext.
  bool provides_ext_ = true;

  std::string Path(std::string_view name) const {
    return absl::StrCat(work_, "/", name);
  }

  std::string KernelArguments() const {
    absl::StatusOr<std::string> arguments = ReadFileToString(Path("qemu_args"));
    return arguments.ok() ? *arguments : "";
  }

  std::string work_;
};

// The failing-first test of F1598: a UML guest's profiles reach an lcov file
// in COVERAGE_DIR, which the combined report is made of.
TEST_F(UmlRunnerCoverageTest, TheGuestsProfilesBecomeTheRunsLcov) {
  Outcome outcome = Run(true);
  EXPECT_EQ(outcome.exit_code, 0) << outcome.output;
  EXPECT_TRUE(absl::StrContains(KernelArguments(), "\ndcfs_cov=/dev/vda\n"))
      << KernelArguments();
  EXPECT_TRUE(absl::StrContains(KernelArguments(), "\nubd0="))
      << KernelArguments();
  absl::StatusOr<std::string> lcov =
      ReadFileToString(Path("coverage/uml-__t_a_b_uml.dat"));
  ASSERT_TRUE(lcov.ok()) << lcov.status() << outcome.output;
  // The script ran as the declared tools' sh, with their directory as PATH.
  EXPECT_EQ(*lcov,
            absl::StrCat("cov-lcov.sh profdata llvm-cov ", Path("object"),
                         "\nPATH=", Path("tools"), "\nx.profraw\n"));
}

// The runner holds a guest to its target's expected_skips as run-qemu.sh does
// (UmlSkipsProblem has the cases): a skip no one listed fails the run.
TEST_F(UmlRunnerCoverageTest, AnUnlistedSkipFailsTheRun) {
  SetConsole("TEST nfs_btrfs SKIP (not btrfs)\n");
  Outcome outcome = Run(false);
  EXPECT_EQ(outcome.exit_code, 1) << outcome.output;
  EXPECT_TRUE(absl::StrContains(
      outcome.output,
      "== RESULT: FAIL (skipped checks differ from expected_skips: skipped "
      "but not in expected_skips: nfs_btrfs (not btrfs)) =="))
      << outcome.output;
}

TEST_F(UmlRunnerCoverageTest, AListedSkipPassesAndAListedOneThatRanFails) {
  SetConsole("TEST nfs_btrfs SKIP (not btrfs)\n");
  Outcome listed = Run(false, {}, "profdata", {"--expected-skips=nfs_btrfs"});
  EXPECT_EQ(listed.exit_code, 0) << listed.output;
  Outcome unlisted =
      Run(false, {}, "profdata", {"--expected-skips=nfs_btrfs,other"});
  EXPECT_EQ(unlisted.exit_code, 1) << unlisted.output;
  EXPECT_TRUE(absl::StrContains(unlisted.output,
                                "in expected_skips but not skipped: other"))
      << unlisted.output;
}

// run-qemu.sh fails a run whose COST line names no disk counts (reads=?); so
// does the runner, as for any boot of the run (UmlVerdictCostTest has the
// cases).
TEST_F(UmlRunnerCoverageTest, ACostLineWithoutDiskCountsFailsTheRun) {
  SetConsole("COST cpu_us=7 reads=? writes=? sectors_read=? flushes=?\n");
  Outcome outcome = Run(false);
  EXPECT_EQ(outcome.exit_code, 1) << outcome.output;
  EXPECT_TRUE(absl::StrContains(
      outcome.output,
      "== RESULT: FAIL (the COST line has no disk counts (reads=?) for a "
      "test that names a disk: the counters found none "
      "(test/qemu/cost_report.cc)) =="))
      << outcome.output;
}

// The coverage disk comes after the rootfs image too.
TEST_F(UmlRunnerCoverageTest, TheCoverageDiskFollowsTheRootfs) {
  ASSERT_TRUE(WriteStringToFile(Path("rootfs"), "").ok());
  Run(true, {"vda:raw:1M"}, "profdata",
      {"--e2e", "x.sh", "--rootfs", Path("rootfs")});
  EXPECT_TRUE(absl::StrContains(KernelArguments(), "\ndcfs_rootfs=/dev/vdb\n"))
      << KernelArguments();
  EXPECT_TRUE(absl::StrContains(KernelArguments(), "\ndcfs_cov=/dev/vdc\n"))
      << KernelArguments();
  EXPECT_TRUE(absl::StrContains(KernelArguments(), "\nubd2="))
      << KernelArguments();
}

// Each boot of a run with several has its own lcov file.
TEST_F(UmlRunnerCoverageTest, EachOfSeveralBootsHasItsOwnLcov) {
  // (The fake guest logs no TT-LOG lines, which fails a run of two boots; the
  // boots' lcov files are what is checked.)
  Outcome outcome = Run(true, {}, "profdata", {"--boots", "2"});
  EXPECT_TRUE(FileSize(Path("coverage/uml-__t_a_b_uml-boot1.dat")).ok())
      << outcome.output;
  EXPECT_TRUE(FileSize(Path("coverage/uml-__t_a_b_uml-boot2.dat")).ok())
      << outcome.output;
}

// The limit is shared by every boot and counts from the runner's start, so a
// boot killed at it after a few seconds of its own wall is explained by the
// line each boot says of how far into the limit it starts.
TEST_F(UmlRunnerCoverageTest,
       EachOfSeveralBootsSaysHowFarIntoTheLimitItStarts) {
  Outcome outcome = Run(true, {}, "profdata", {"--boots", "2"});
  EXPECT_THAT(outcome.output,
              ContainsRegex("uml_runner: boot 1 of 2 starts [0-9.]+ s into "
                            "the guest limit of [0-9]+ s \\(shared by all "
                            "the boots\\)"))
      << outcome.output;
  EXPECT_THAT(outcome.output, ContainsRegex("uml_runner: boot 2 of 2 starts "))
      << outcome.output;
}

// Under time-travel=ext the coverage disk is one more of the host program's
// disks, after the raw vda a test with no disk gets: a socket of its own, and
// the next letter. (The guest here is the fake kernel, which never connects:
// the run's verdict is not the test's, the lcov file is.)
TEST_F(UmlRunnerCoverageTest, UnderExtTheCoverageDiskIsOneMoreHostDisk) {
  Outcome outcome =
      Run(true, {}, "profdata",
          {"--time-travel=ext", "--time-travel-host",
           Absolute(TestEnvironmentValue("UML_TIME_TRAVEL_HOST"))});
  EXPECT_TRUE(
      absl::StrContains(KernelArguments(), "virtio_uml.device=vu0.sock"))
      << KernelArguments() << outcome.output;
  EXPECT_TRUE(
      absl::StrContains(KernelArguments(), "virtio_uml.device=vu1.sock"))
      << KernelArguments() << outcome.output;
  EXPECT_FALSE(absl::StrContains(KernelArguments(), "vu2.sock"))
      << KernelArguments();
  EXPECT_TRUE(absl::StrContains(KernelArguments(), "\ndcfs_cov=/dev/vdb\n"))
      << KernelArguments();
  EXPECT_TRUE(FileSize(Path("coverage/uml-__t_a_b_uml.dat")).ok())
      << outcome.output;
}

TEST_F(UmlRunnerCoverageTest, UnderExtTheCoverageDiskFollowsTheTestsDisks) {
  Outcome outcome =
      Run(true, {"vda:raw:1M", "vdb:raw:1M"}, "profdata",
          {"--time-travel=ext", "--time-travel-host",
           Absolute(TestEnvironmentValue("UML_TIME_TRAVEL_HOST"))});
  EXPECT_TRUE(
      absl::StrContains(KernelArguments(), "virtio_uml.device=vu2.sock"))
      << KernelArguments() << outcome.output;
  EXPECT_FALSE(absl::StrContains(KernelArguments(), "vu3.sock"))
      << KernelArguments();
  EXPECT_TRUE(absl::StrContains(KernelArguments(), "\ndcfs_cov=/dev/vdc\n"))
      << KernelArguments();
  EXPECT_TRUE(FileSize(Path("coverage/uml-__t_a_b_uml.dat")).ok())
      << outcome.output;
}

// The host is told the coverage disk is outside its schedule and log, so that
// `cut at N` and the request lines do not depend on coverage: the flag is on
// its command line under coverage and not without. (A fake host records its
// arguments; the real one is tested with the flag in
// uml_time_travel_host_test.)
TEST_F(UmlRunnerCoverageTest, TheHostIsToldTheCoverageDiskIsUnscheduled) {
  std::vector<std::string> ext = {
      "--time-travel=ext", "--time-travel-host",
      Absolute(TestEnvironmentValue("FAKE_UML_HOST"))};
  Run(true, {"vda:raw:1M"}, "profdata", ext);
  absl::StatusOr<std::string> covered = ReadFileToString(Path("host_args"));
  ASSERT_TRUE(covered.ok()) << covered.status();
  EXPECT_TRUE(absl::StrContains(*covered, "\n--unscheduled_disks=1\n"))
      << *covered;
  EXPECT_TRUE(absl::StrContains(*covered, "--vu=vu0.sock,vu1.sock"))
      << *covered;
  ASSERT_TRUE(WriteStringToFile(Path("host_args"), "").ok());
  Run(false, {"vda:raw:1M"}, "profdata", ext);
  absl::StatusOr<std::string> plain = ReadFileToString(Path("host_args"));
  ASSERT_TRUE(plain.ok()) << plain.status();
  EXPECT_TRUE(absl::StrContains(*plain, "--vu=vu0.sock")) << *plain;
  EXPECT_FALSE(absl::StrContains(*plain, "unscheduled")) << *plain;
}

// uml_ext_provides.txt is what a time-travel=ext guest provides beyond the
// rest: a runner given no such file cannot tell what the guest provides.
TEST_F(UmlRunnerCoverageTest, UnderExtTheExtProvidesFileIsRequired) {
  provides_ext_ = false;
  Outcome outcome =
      Run(false, {}, "profdata",
          {"--time-travel=ext", "--time-travel-host",
           Absolute(TestEnvironmentValue("UML_TIME_TRAVEL_HOST"))});
  EXPECT_NE(outcome.exit_code, 0);
  EXPECT_TRUE(absl::StrContains(outcome.output,
                                "--time-travel=ext needs --provides-ext"))
      << outcome.output;
}

// Without coverage the ext guest has no extra disk.
TEST_F(UmlRunnerCoverageTest, UnderExtNoCoverageRunHasNoExtraDisk) {
  Run(false, {}, "profdata",
      {"--time-travel=ext", "--time-travel-host",
       Absolute(TestEnvironmentValue("UML_TIME_TRAVEL_HOST"))});
  EXPECT_FALSE(absl::StrContains(KernelArguments(), "vu1.sock"))
      << KernelArguments();
}

// The coverage disk is the next letter after the test's disks, as under QEMU.
TEST_F(UmlRunnerCoverageTest, TheCoverageDiskFollowsTheTestsDisks) {
  Outcome outcome = Run(true, {"vda:raw:1M", "vdb:raw:1M"});
  EXPECT_EQ(outcome.exit_code, 0) << outcome.output;
  EXPECT_TRUE(absl::StrContains(KernelArguments(), "\ndcfs_cov=/dev/vdc\n"))
      << KernelArguments();
  EXPECT_TRUE(absl::StrContains(KernelArguments(), "\nubd2="))
      << KernelArguments();
}

TEST_F(UmlRunnerCoverageTest, NoCoverageRunHasNoCoverageDisk) {
  Outcome outcome = Run(false);
  EXPECT_EQ(outcome.exit_code, 0) << outcome.output;
  EXPECT_FALSE(absl::StrContains(KernelArguments(), "dcfs_cov"))
      << KernelArguments();
  EXPECT_FALSE(absl::StrContains(KernelArguments(), "ubd"))
      << KernelArguments();
  EXPECT_FALSE(FileSize(Path("coverage/uml-__t_a_b_uml.dat")).ok());
}

// Less coverage than ran must not pass (run-qemu.sh's rule, CI run
// 48782633172).
TEST_F(UmlRunnerCoverageTest, ALostProfileFailsTheRun) {
  SetConsole(
      "LLVM Profile Error: Failed to write file \"/cov/1_0.profraw\": No "
      "space left on device\n");
  Outcome outcome = Run(true);
  EXPECT_EQ(outcome.exit_code, 1) << outcome.output;
  EXPECT_TRUE(absl::StrContains(outcome.output, "lost a coverage profile"))
      << outcome.output;
}

TEST_F(UmlRunnerCoverageTest, ProfilesThatCannotBecomeLcovFailTheRun) {
  Outcome outcome = Run(true, {}, "fail");
  EXPECT_EQ(outcome.exit_code, 1) << outcome.output;
  EXPECT_TRUE(
      absl::StrContains(outcome.output, "could not be turned into lcov"))
      << outcome.output;
}

}  // namespace
}  // namespace dcfs
