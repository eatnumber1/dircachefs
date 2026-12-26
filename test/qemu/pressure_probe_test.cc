// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Guest test of pressure_probe, the program run-qemu.sh asks for a run's
// pressure notes (--begin, --end, --verdict), and of how it reads the "some"
// total of a PSI file through them.
// include-cleaner looks for mkdtemp and the W* macros in <stdlib.h>, not
// <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros' header
#include <stdlib.h>
#include <sys/types.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/environment.h"
#include "test/qemu/environment_of_this_process.h"

namespace dcfs {
namespace {

namespace fs = std::filesystem;

// The files of the dumper's notes (symlinks) and of the tests, through the
// syscall wrappers.
constexpr mode_t kDirectoryMode = 0700;

void RemovePath(const std::string &path) {
  syscalls::unlink(path).IgnoreError();
}

bool IsLink(const std::string &path) { return syscalls::readlink(path).ok(); }

void Link(std::string_view target, const std::string &path) {
  EXPECT_THAT(syscalls::symlink(target, path), absl_testing::IsOk()) << path;
}

void MakeDirectory(const std::string &path) {
  EXPECT_THAT(syscalls::mkdir(path, kDirectoryMode), absl_testing::IsOk())
      << path;
}

// How the probe's streams are made, besides its standard error: `to_log`
// appends its standard output to $LOG, as the console goes to the log in
// run-qemu.sh (the Outcome has none then); `stdin_closed` has no standard
// input at all.
struct Streams {
  bool to_log = false;
  bool stdin_closed = false;
};

class PressureProbeTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(env_, EnvironmentOfThisProcess());
    std::optional<std::string> srcdir = env_.Get("TEST_SRCDIR");
    if (!srcdir.has_value() || srcdir->empty()) FAIL() << "TEST_SRCDIR";
    probe_ = fs::path(*srcdir) / "pressure_probe";
    std::optional<std::string> tmpdir = env_.Get("TEST_TMPDIR");
    if (!tmpdir.has_value() || tmpdir->empty()) FAIL() << "TEST_TMPDIR";
    std::string pattern = absl::StrCat(*tmpdir, "/probe.XXXXXX");
    ASSERT_NE(mkdtemp(pattern.data()), nullptr);
    work_ = pattern;
  }

  void TearDown() override { fs::remove_all(work_); }

  std::string Write(std::string_view content, std::string_view name = "psi") {
    fs::path path = work_ / name;
    std::ofstream(path) << content;
    return path;
  }

  struct Outcome {
    int exit_code = -1;
    std::string out;
    std::string err;
  };

  // Runs the probe with `args`; its standard error goes to a file because
  // RunProgram captures the standard output alone or both interleaved.
  Outcome Probe(const std::vector<std::string> &args,
                const std::string &standard_input = "/dev/null",
                Streams streams = {}) {
    std::string err_path = work_ / "err";
    std::string redirects = absl::StrCat(
        R"(2>"$ERR")", streams.stdin_closed ? " <&-" : R"( <"$IN")",
        streams.to_log ? R"( >>"$LOG")" : "");
    std::vector<std::string> argv = {
        "sh", "-c", absl::StrCat(R"(exec "$0" "$@" )", redirects), probe_};
    argv.insert(argv.end(), args.begin(), args.end());
    std::vector<std::pair<std::string, std::string>> variables =
        env_.With("ERR", err_path).With("IN", standard_input).Entries();
    absl::StatusOr<ProgramRun> run =
        RunProgram("/bin/sh", argv, Capture::kStdout,
                   {.environment = variables, .replace_environment = true});
    EXPECT_THAT(run, absl_testing::IsOk());
    if (!run.ok()) {
      return {};
    }
    std::ifstream err(err_path);
    std::string err_text((std::istreambuf_iterator<char>(err)),
                         std::istreambuf_iterator<char>());
    return {.exit_code = WIFEXITED(run->wait_status)
                             ? WEXITSTATUS(run->wait_status)
                             : -1,
            .out = run->output,
            .err = err_text};
  }

  // The words every boot line gets after the caller's (F4064): what a
  // one-byte line comes back with.
  std::string TimerWords() { return Probe({"--boot-line", "a"}).out.substr(1); }

  fs::path work_;
  std::string probe_;
  // What the probe runs with: this process's own, less what a test changes.
  Environment env_;
};

std::string Psi(std::string_view total) {
  return absl::StrCat("some avg10=0.00 avg60=0.00 avg300=0.00 total=", total,
                      "\nfull avg10=0.00 avg60=0.00 avg300=0.00 total=9\n");
}

// --begin STATE, --end STATE START END LOG and --verdict STATE TEXT are what
// run-qemu.sh calls: the CPU file is $DCFS_PRESSURE_FILE and the IO file
// $DCFS_IO_PRESSURE_FILE. A 10 s run in which the CPU pressure moved 4 s and
// the IO pressure 2 s.
class PressureRunTest : public PressureProbeTest {
 protected:
  void SetUp() override {
    PressureProbeTest::SetUp();
    env_ = env_.With("DCFS_PRESSURE_FILE", Write(Psi("100"), "cpu"));
    env_ = env_.With("DCFS_IO_PRESSURE_FILE", Write(Psi("50"), "io"));
    state_ = work_ / "state";
  }

  Outcome End(std::string_view cpu_after, std::string_view io_after) {
    Write(Psi(cpu_after), "cpu");
    Write(Psi(io_after), "io");
    return Probe({"--end", state_, "1000", "1010", work_ / "log"});
  }

  std::string state_;
};

// The total at --begin is the "some" one, not the "full" one after it.
TEST_F(PressureRunTest, ReadsTheSomeTotalNotTheFullOne) {
  Write(
      "some avg10=0.00 avg60=0.10 avg300=0.20 total=100\n"
      "full avg10=0.00 avg60=0.00 avg300=0.00 total=789\n",
      "cpu");
  EXPECT_EQ(Probe({"--begin", state_}).exit_code, 0);
  EXPECT_THAT(End("1000100", "2000050").out,
              testing::HasSubstr("host CPU pressure 1.0 s (10% of the wall)"));
}

// A file that gives no total at --begin gives no note at --end.
TEST_F(PressureRunTest, AFileWithNoUsableTotalIsNotAvailable) {
  std::string cpu = Write("", "cpu");
  // A total past int64: SimpleAtoi refuses it.
  constexpr std::string_view kTotalTooBig =
      "some avg10=0.00 avg60=0.00 avg300=0.00 "
      "total=99999999999999999999\n";
  for (std::string_view bad : std::vector<std::string_view>{
           "full avg10=0.00 avg60=0.00 avg300=0.00 total=789\n",
           "some avg10=0.00 avg60=0.00 avg300=0.00\n",
           "some avg10=0.00 avg60=0.00 avg300=0.00 total=12x\n",
           "some avg10=0.00 avg60=0.00 avg300=0.00 total=\n", kTotalTooBig}) {
    Write(bad, "cpu");
    EXPECT_EQ(Probe({"--begin", state_}).exit_code, 0);
    Outcome outcome = End("1000100", "2000050");
    EXPECT_THAT(outcome.out,
                testing::HasSubstr(absl::StrCat(
                    "host CPU pressure not available (", cpu, ")")))
        << bad;
  }
}

// What run-qemu.sh no longer calls: a bare file is not a mode.
TEST_F(PressureRunTest, ABareFileIsNotAMode) {
  Outcome outcome = Probe({Write(Psi("5"))});
  EXPECT_EQ(outcome.exit_code, 2);
  EXPECT_EQ(outcome.out, "");
  EXPECT_THAT(outcome.err, testing::Not(testing::IsEmpty()));
}

// 1e9 s after the epoch is September 2001: a wall clock is past it.
constexpr double kAfter2001 = 1e9;

// --now is the wall clock as seconds since the epoch with nine decimals, the
// form `date +%s.%N` had; --epoch is the whole seconds of the same clock.
TEST_F(PressureRunTest, NowIsSecondsWithNineDecimals) {
  Outcome now = Probe({"--now"});
  EXPECT_EQ(now.exit_code, 0) << now.err;
  EXPECT_THAT(now.out, testing::MatchesRegex("[0-9]+\\.[0-9]{9}\n"));
  double seconds = 0;
  ASSERT_TRUE(absl::SimpleAtod(now.out, &seconds)) << now.out;
  EXPECT_GT(seconds, kAfter2001);
}

// No reading is compared with another: the wall clock may be set back.
TEST_F(PressureRunTest, EpochIsWholeSeconds) {
  Outcome epoch = Probe({"--epoch"});
  EXPECT_EQ(epoch.exit_code, 0) << epoch.err;
  EXPECT_THAT(epoch.out, testing::MatchesRegex("[0-9]+\n"));
  double whole = 0;
  ASSERT_TRUE(absl::SimpleAtod(epoch.out, &whole)) << epoch.out;
  EXPECT_GT(whole, kAfter2001);
}

// --mkfs FSTYPE IMAGE WORD... is what run-qemu.sh gives a mkfs tool for a
// scratch disk (row F4017): the file system's UUID (and ext4's directory hash
// seed) is a function of the seed "dcf5" and the device named by the image
// (UmlSeededUuid, the derivation the UML images use), never random, so a
// listing's order and its inode numbers are the same in every run. The whole
// device name is the distinguisher: vdb and sdb of one guest must not share a
// UUID. A -E among ext4's words shares its value with the hash seed, as mke2fs
// takes the last -E alone.
constexpr std::string_view kVdbUuid = "bac05359-95fb-43dc-bc18-49f30a8d9233";
constexpr std::string_view kVdbHashSeed =
    "c1f308f9-3936-40cd-8d76-8890557bdd84";

TEST_F(PressureRunTest, Ext4WordsPinTheUuidAndTheHashSeedOfTheDisk) {
  Outcome bare = Probe({"--mkfs", "ext4", "/t/vdb.img"});
  EXPECT_EQ(bare.exit_code, 0) << bare.err;
  EXPECT_EQ(bare.out, absl::StrCat("-q -F -t ext4 -U ", kVdbUuid,
                                   " -E hash_seed=", kVdbHashSeed, "\n"));
  EXPECT_EQ(bare.out, Probe({"--mkfs", "ext4", "/t/vdb.img"}).out);
}

TEST_F(PressureRunTest, TwoDevicesOfOneLetterGetDifferentUuids) {
  Outcome virtio = Probe({"--mkfs", "ext4", "/t/vdb.img"});
  Outcome scsi = Probe({"--mkfs", "ext4", "/t/sdb.img"});
  EXPECT_EQ(
      scsi.out,
      absl::StrCat("-q -F -t ext4 -U ", "219a81c4-7f25-4d35-a455-a8adc150dfca",
                   " -E hash_seed=", "a00e0588-3d97-42be-b93a-1a481b434533\n"));
  EXPECT_NE(scsi.out, virtio.out);
  for (std::string fstype : {"xfs", "btrfs"}) {
    EXPECT_NE(Probe({"--mkfs", fstype, "/t/sdb.img"}).out,
              Probe({"--mkfs", fstype, "/t/vdb.img"}).out)
        << fstype;
  }
}

TEST_F(PressureRunTest, Ext4WordsShareTheOneDashE) {
  Outcome outcome = Probe({"--mkfs", "ext4", "/t/vdb.img", "-O", "casefold",
                           "-E", "encoding=utf8"});
  EXPECT_EQ(outcome.exit_code, 0) << outcome.err;
  EXPECT_EQ(outcome.out,
            absl::StrCat("-q -F -t ext4 -U ", kVdbUuid, " -O casefold -E ",
                         "hash_seed=", kVdbHashSeed, ",encoding=utf8\n"));
}

// xfs takes its UUID as -m uuid=, after the options of the dcfs_xfs_mkfs=
// word, which run-qemu.sh hands over as one comma list.
TEST_F(PressureRunTest, XfsWordsPinTheUuidAfterTheCommaList) {
  Outcome outcome = Probe({"--mkfs", "xfs", "/t/vdb.img", "-i,exchange=1"});
  EXPECT_EQ(outcome.exit_code, 0) << outcome.err;
  EXPECT_EQ(outcome.out,
            absl::StrCat("-q -f -i exchange=1 -m uuid=", kVdbUuid, "\n"));
}

TEST_F(PressureRunTest, BtrfsWordsPinTheUuid) {
  Outcome outcome = Probe({"--mkfs", "btrfs", "/t/vdb.img"});
  EXPECT_EQ(outcome.exit_code, 0) << outcome.err;
  EXPECT_EQ(outcome.out, absl::StrCat("-q -f -U ", kVdbUuid, "\n"));
}

TEST_F(PressureRunTest, AnUnknownFstypeIsNotAMode) {
  EXPECT_EQ(Probe({"--mkfs", "zfs", "/t/vdb.img"}).exit_code, 2);
}

// --guest-limit is Bazel's limit less the smaller of 60 s and a quarter of it,
// the class limits of test/qemu/guest_limits.bzl as the guest has them
// (short 45, moderate 240, long 840, eternal 3540 s); a run Bazel did not start
// has the eternal class's.
TEST_F(PressureRunTest, GuestLimitIsBazelsLessItsMargin) {
  for (auto [bazel, guest] :
       {std::pair<std::string_view, std::string_view>{"60", "45\n"},
        {"300", "240\n"},
        {"900", "840\n"},
        {"3600", "3540\n"},
        {"", "3540\n"},
        {"soon", "3540\n"}}) {
    Outcome outcome = Probe({"--guest-limit", std::string(bazel)});
    EXPECT_EQ(outcome.exit_code, 0) << bazel << ": " << outcome.err;
    EXPECT_EQ(outcome.out, guest) << bazel;
  }
}

// An argument after the clock's mode makes it no mode at all.
TEST_F(PressureRunTest, AnExtraArgumentToTheClockIsNotAMode) {
  for (std::string_view mode : {"--now", "--epoch"}) {
    Outcome outcome = Probe({std::string(mode), "extra"});
    EXPECT_EQ(outcome.exit_code, 2) << mode;
    EXPECT_EQ(outcome.out, "") << mode;
    EXPECT_THAT(outcome.err, testing::Not(testing::IsEmpty())) << mode;
  }
}

// A new run does not inherit the notes of the one before it in the same STATE.
TEST_F(PressureRunTest, BeginForgetsTheNotesOfAnEarlierRun) {
  EXPECT_EQ(Probe({"--begin", state_}).exit_code, 0);
  EXPECT_EQ(End("4000100", "2000050").exit_code, 0);
  EXPECT_EQ(Probe({"--begin", state_}).exit_code, 0);
  EXPECT_EQ(Probe({"--verdict", state_, "FAIL (x)"}).out, "FAIL (x)\n");
}

TEST_F(PressureRunTest, EndAssignsTheNotesForTheShell) {
  EXPECT_EQ(Probe({"--begin", state_}).exit_code, 0);
  Outcome outcome = End("1000100", "2000050");
  EXPECT_EQ(outcome.exit_code, 0) << outcome.err;
  EXPECT_EQ(outcome.out,
            "LOAD_NOTE='host CPU pressure 1.0 s (10% of the wall)'\n"
            "LOAD_TAG=''\n");
}

TEST_F(PressureRunTest, ALoadStarvedRunIsTaggedAndLogged) {
  EXPECT_EQ(Probe({"--begin", state_}).exit_code, 0);
  Outcome outcome = End("4000100", "2000050");
  EXPECT_EQ(outcome.exit_code, 0) << outcome.err;
  EXPECT_EQ(outcome.out,
            "LOAD_NOTE='host CPU pressure 4.0 s (40% of the wall)'\n"
            "LOAD_TAG=' [load-starved]'\n");
  EXPECT_THAT(outcome.err,
              testing::HasSubstr("load-starved: the host had a "
                                 "task waiting for a CPU for 20%"));
  std::ifstream log(work_ / "log");
  std::string text((std::istreambuf_iterator<char>(log)),
                   std::istreambuf_iterator<char>());
  EXPECT_THAT(text, testing::HasSubstr("load-starved: the host had a task"));
}

TEST_F(PressureRunTest, AFailedVerdictCarriesBothNotes) {
  EXPECT_EQ(Probe({"--begin", state_}).exit_code, 0);
  EXPECT_EQ(End("4000100", "2000050").exit_code, 0);
  Outcome outcome = Probe({"--verdict", state_, "FAIL (timeout; see /log)"});
  EXPECT_EQ(outcome.exit_code, 0) << outcome.err;
  EXPECT_EQ(outcome.out,
            "FAIL (timeout; see /log; host CPU pressure 4.0 s (40% of the "
            "wall), IO pressure 2.0 s (20% of the wall)) [load-starved]\n");
  EXPECT_EQ(Probe({"--verdict", state_, "PASS (3s)"}).out,
            "PASS (3s) [load-starved]\n");
}

TEST_F(PressureRunTest, AHangSuspectedVerdictCarriesBothNotes) {
  EXPECT_EQ(Probe({"--begin", state_}).exit_code, 0);
  EXPECT_EQ(End("4000100", "2000050").exit_code, 0);
  EXPECT_EQ(
      Probe({"--verdict", state_, "HANG-SUSPECTED (guest limit 2 s)"}).out,
      "HANG-SUSPECTED (guest limit 2 s; host CPU pressure 4.0 s (40% of "
      "the wall), IO pressure 2.0 s (20% of the wall)) [load-starved]\n");
}

// The guest's sampler prints an ACTIVITY line a minute (guest/mem_sampler.h):
// the last one says whether a guest its limit killed was working or stopped.
TEST_F(PressureRunTest, ARunThatDidNotPassCarriesTheLastGuestActivity) {
  EXPECT_EQ(Probe({"--begin", state_}).exit_code, 0);
  Write(
      "boot\nACTIVITY up=60.01 switches=+900 forks=+7 disk_requests=+40\n"
      "\x1b[0mACTIVITY up=120.02 switches=+5 forks=+0 disk_requests=+0\r\n"
      "not ACTIVITY up=180\n",
      "log");
  EXPECT_EQ(End("100", "50").exit_code, 0);
  EXPECT_EQ(
      Probe({"--verdict", state_, "HANG-SUSPECTED (guest limit 2 s)"}).out,
      "HANG-SUSPECTED (guest limit 2 s; host CPU pressure 0.0 s (0% of the "
      "wall), IO pressure 0.0 s (0% of the wall); last guest activity "
      "up=120.02 switches=+5 forks=+0 disk_requests=+0)\n");
  EXPECT_EQ(Probe({"--verdict", state_, "PASS (3s)"}).out, "PASS (3s)\n");
}

// A kernel line can cut a guest's line short with a NUL (run_qemu_nul_test).
TEST_F(PressureRunTest, AnActivityLineIsCutAtANul) {
  EXPECT_EQ(Probe({"--begin", state_}).exit_code, 0);
  // The NUL is inside the line; the newline and the terminator are not.
  constexpr char kCutLine[] = "ACTIVITY up=60.01 swi\0tches=+9\n";
  Write(std::string_view(kCutLine, sizeof(kCutLine) - 2), "log");
  EXPECT_EQ(End("100", "50").exit_code, 0);
  EXPECT_EQ(Probe({"--verdict", state_, "FAIL (x)"}).out,
            "FAIL (x; host CPU pressure 0.0 s (0% of the wall), IO pressure "
            "0.0 s (0% of the wall); last guest activity up=60.01 swi)\n");
}

// A later run in the same state does not report an earlier run's activity.
TEST_F(PressureRunTest, ARunWithoutAnActivityLineReportsNone) {
  EXPECT_EQ(Probe({"--begin", state_}).exit_code, 0);
  Write("ACTIVITY up=60.01 switches=+900 forks=+7 disk_requests=+40\n", "log");
  EXPECT_EQ(End("100", "50").exit_code, 0);
  EXPECT_EQ(Probe({"--begin", state_}).exit_code, 0);
  Write("boot\n", "log");
  EXPECT_EQ(End("100", "50").exit_code, 0);
  EXPECT_EQ(Probe({"--verdict", state_, "FAIL (x)"}).out,
            "FAIL (x; host CPU pressure 0.0 s (0% of the wall), IO pressure "
            "0.0 s (0% of the wall))\n");
}

// run-qemu.sh's plain FAIL for a log with the guest's deadlock verdict says
// what the deadlock is (deadlock_verdict.h); any other FAIL keeps its words.
TEST_F(PressureRunTest, AFailThatIsADeadlockSaysSoWithTheTasks) {
  std::string log = Write(
      "DCFS-DEADLOCK: every task of the test waits with no timeout and "
      "nothing is in flight\n"
      "DCFS-DEADLOCK-TASK pid=72 name=sh waits=rt_sigsuspend\n"
      "DCFS-DEADLOCK-TASK pid=88 name=mount.dcfs waits=poll with timeout "
      "-1\nTEST-FAILED\n",
      "log");
  env_ = env_.With("LOG", log);
  EXPECT_EQ(Probe({"--begin", state_}).exit_code, 0);
  EXPECT_EQ(
      Probe({"--verdict", state_, absl::StrCat("FAIL (see ", log, ")")}).out,
      absl::StrCat(
          "FAIL (deadlock: every task of the test waits with no timeout and "
          "nothing is in flight (no disk request, no FUSE request, no "
          "timer), so nothing can wake one: sh (pid 72, rt_sigsuspend), "
          "mount.dcfs (pid 88, poll with timeout -1); a test that has to "
          "wait for ever on purpose ends by an event of its own, not by "
          "being left waiting; see ",
          log, ")\n"));
  EXPECT_EQ(Probe({"--verdict", state_, "FAIL (the COST line)"}).out,
            "FAIL (the COST line)\n");
}

TEST_F(PressureRunTest, AFailOfALogWithoutADeadlockKeepsItsWords) {
  std::string log = Write("TEST-FAILED\n", "log");
  env_ = env_.With("LOG", log);
  EXPECT_EQ(Probe({"--begin", state_}).exit_code, 0);
  EXPECT_EQ(
      Probe({"--verdict", state_, absl::StrCat("FAIL (see ", log, ")")}).out,
      absl::StrCat("FAIL (see ", log, ")\n"));
}

TEST_F(PressureRunTest, WithoutAnEndAVerdictIsTheTextAlone) {
  EXPECT_EQ(Probe({"--begin", state_}).exit_code, 0);
  EXPECT_EQ(Probe({"--verdict", state_, "FAIL (x)"}).out, "FAIL (x)\n");
}

TEST_F(PressureRunTest, AHostWithoutPressureFilesSaysNotAvailable) {
  env_ = env_.With("DCFS_PRESSURE_FILE", (work_ / "none").string());
  EXPECT_EQ(Probe({"--begin", state_}).exit_code, 0);
  Outcome outcome = Probe({"--end", state_, "1000", "1010", work_ / "log"});
  EXPECT_EQ(outcome.exit_code, 0) << outcome.err;
  EXPECT_EQ(outcome.out,
            absl::StrCat("LOAD_NOTE='host CPU pressure not available (",
                         work_.string(), "/none)'\nLOAD_TAG=''\n"));
}

// --boot-line LINE: the kernel keeps x86's COMMAND_LINE_SIZE (2048, with the
// NUL) bytes of the line (Linux v6.18 arch/x86/include/asm/setup.h) and cuts
// the rest without a word, so a line of 2048 bytes or more is refused.
constexpr size_t kCommandLineSize = 2048;

TEST_F(PressureProbeTest, ABootLineGetsTheWordsThatSilenceTheKernelsTimers) {
  Outcome outcome = Probe({"--boot-line", "console=ttyS0"});
  EXPECT_EQ(outcome.exit_code, 0) << outcome.err;
  EXPECT_THAT(outcome.out, testing::StartsWith("console=ttyS0 "));
  for (std::string_view word :
       {"tsc=reliable", "rcupdate.rcu_cpu_stall_suppress=1",
        "rcupdate.rcu_task_stall_timeout=0"}) {
    EXPECT_THAT(absl::StrSplit(outcome.out, ' '), testing::Contains(word));
  }
}

TEST_F(PressureProbeTest, ABootLineThatFitsIsKept) {
  std::string line = "console=ttyS0 a=b ";
  line.resize(kCommandLineSize - 1 - TimerWords().size(), 'x');
  Outcome outcome = Probe({"--boot-line", line});
  EXPECT_EQ(outcome.exit_code, 0) << outcome.err;
  EXPECT_EQ(outcome.out, line + TimerWords());
  EXPECT_EQ(outcome.out.size(), kCommandLineSize - 1);
}

TEST_F(PressureProbeTest, ABootLineOfTheWholeSizeIsRefusedAndNamesTheSource) {
  Outcome outcome = Probe({"--boot-line", std::string(kCommandLineSize, 'x')});
  EXPECT_EQ(outcome.exit_code, 1);
  EXPECT_EQ(outcome.out, "");
  EXPECT_THAT(outcome.err, testing::HasSubstr("COMMAND_LINE_SIZE"));
  EXPECT_THAT(outcome.err, testing::HasSubstr("arch/x86/include/asm/setup.h"));
}

TEST_F(PressureProbeTest, ALineTheWordsPushPastTheSizeIsRefused) {
  std::string line(kCommandLineSize - TimerWords().size(), 'x');
  Outcome outcome = Probe({"--boot-line", line});
  EXPECT_EQ(outcome.exit_code, 1);
  EXPECT_THAT(outcome.err, testing::HasSubstr("COMMAND_LINE_SIZE"));
}

// --taskset SYSFS LOG is what run-qemu.sh asks for the CPU pinning of QEMU
// (it used to be shell). It prints the `taskset -c LIST` prefix, or nothing,
// and appends the affinity line of the serial log to LOG. Pinning is off
// unless DCFS_PIN_NON_SMT=1, needs a taskset on PATH and a sysfs directory,
// and takes the first CPU of each thread_siblings_list, sorted numerically,
// each once.
// What the fixture's cpuinfo makes the log's first line, and the next line
// of an unpinned run.
constexpr char kHostCpu[] =
    "run-qemu.sh: host CPU: Fake 9000 64-Core (2 listed)\n";
constexpr char kUnpinned[] = "run-qemu.sh: CPU affinity: unpinned\n";

class TasksetTest : public PressureProbeTest {
 protected:
  void SetUp() override {
    PressureProbeTest::SetUp();
    fs::create_directories(work_ / "bin");
    std::ofstream(work_ / "bin" / "taskset") << "taskset";
    fs::permissions(work_ / "bin" / "taskset", fs::perms::owner_all);
    env_ = env_.With("PATH", (work_ / "bin").string());
    sysfs_ = work_ / "cpu";
    log_ = work_ / "log";
    env_ = env_.With("DCFS_PIN_NON_SMT", "1");
    std::ofstream(work_ / "cpuinfo")
        << "processor\t: 0\nmodel name\t: Fake 9000 64-Core\n\n"
        << "processor\t: 1\nmodel name\t: Fake 9000 64-Core\n";
    env_ = env_.With("DCFS_CPUINFO", (work_ / "cpuinfo").string());
  }

  void Cpu(std::string_view name, std::string_view siblings) {
    fs::create_directories(sysfs_ / name / "topology");
    std::ofstream(sysfs_ / name / "topology" / "thread_siblings_list")
        << siblings << "\n";
  }

  std::string Log() {
    std::ifstream in(log_);
    return {std::istreambuf_iterator<char>(in),
            std::istreambuf_iterator<char>()};
  }

  Outcome Taskset() { return Probe({"--taskset", sysfs_, log_}); }

  fs::path sysfs_;
  fs::path log_;
};

TEST_F(TasksetTest, PinsToTheFirstCpuOfEachSiblingGroup) {
  Cpu("cpu0", "0-1");
  Cpu("cpu1", "0-1");
  Cpu("cpu2", "2-3");
  Cpu("cpu3", "2-3");
  Outcome outcome = Taskset();
  EXPECT_EQ(outcome.exit_code, 0) << outcome.err;
  EXPECT_EQ(outcome.out, "taskset -c 0,2\n");
  EXPECT_EQ(Log(),
            absl::StrCat(
                kHostCpu,
                "run-qemu.sh: CPU affinity: pinned to non-SMT cores (0,2)\n"));
}

TEST_F(TasksetTest, SortsNumericallyAndUniquely) {
  Cpu("cpu0", "0,4");
  Cpu("cpu4", "0,4");
  Cpu("cpu2", "2-3");
  Cpu("cpu10", "10-11");
  EXPECT_EQ(Taskset().out, "taskset -c 0,2,10\n");
}

TEST_F(TasksetTest, IsOffUnlessAskedFor) {
  Cpu("cpu0", "0-1");
  for (std::string_view value : {"0", "", "yes"}) {
    env_ = env_.With("DCFS_PIN_NON_SMT", value);
    fs::remove(log_);
    EXPECT_EQ(Taskset().out, "") << value;
    EXPECT_EQ(Log(), absl::StrCat(kHostCpu, kUnpinned)) << value;
  }
  env_ = env_.Without("DCFS_PIN_NON_SMT");
  fs::remove(log_);
  EXPECT_EQ(Taskset().out, "");
  EXPECT_EQ(Log(), absl::StrCat(kHostCpu, kUnpinned));
}

TEST_F(TasksetTest, ACpuinfoThatCannotBeReadIsAnUnknownHostCpu) {
  env_ = env_.With("DCFS_CPUINFO", (work_ / "absent").string());
  env_ = env_.Without("DCFS_PIN_NON_SMT");
  EXPECT_EQ(Taskset().exit_code, 0);
  EXPECT_EQ(Log(), absl::StrCat("run-qemu.sh: host CPU: unknown (0 listed)\n",
                                kUnpinned));
}

TEST_F(TasksetTest, IsUnpinnedWithoutATasksetOrASysfsOrAnyCpu) {
  Cpu("cpu0", "0-1");
  fs::remove(work_ / "bin" / "taskset");
  EXPECT_EQ(Taskset().out, "");
  EXPECT_EQ(Log(), absl::StrCat(kHostCpu, kUnpinned));
  std::ofstream(work_ / "bin" / "taskset") << "taskset";
  fs::permissions(work_ / "bin" / "taskset", fs::perms::owner_all);
  fs::remove(log_);
  EXPECT_EQ(Probe({"--taskset", work_ / "nowhere", log_}).out, "");
  EXPECT_EQ(Log(), absl::StrCat(kHostCpu, kUnpinned));
  fs::remove_all(sysfs_);
  fs::create_directories(sysfs_);
  fs::remove(log_);
  EXPECT_EQ(Taskset().out, "");
  EXPECT_EQ(Log(), absl::StrCat(kHostCpu, kUnpinned));
}

TEST_F(TasksetTest, AppendsToTheLog) {
  std::ofstream(log_) << "earlier line\n";
  Cpu("cpu0", "0-1");
  Taskset();
  EXPECT_EQ(
      Log(),
      absl::StrCat("earlier line\n", kHostCpu,
                   "run-qemu.sh: CPU affinity: pinned to non-SMT cores (0)\n"));
}

TEST_F(TasksetTest, SkipsWhatIsNotACpuOrNotANumber) {
  Cpu("cpu0", "0-1");
  fs::create_directories(sysfs_ / "cpufreq" / "topology");
  std::ofstream(sysfs_ / "cpufreq" / "topology" / "thread_siblings_list")
      << "7\n";
  fs::create_directories(sysfs_ / "cpuidle");
  Cpu("cpu9", "x-1");
  fs::create_directories(sysfs_ / "cpu5");
  EXPECT_EQ(Taskset().out, "taskset -c 0\n");
}

TEST_F(TasksetTest, ANonExecutableTasksetIsNoTaskset) {
  Cpu("cpu0", "0-1");
  fs::permissions(work_ / "bin" / "taskset", fs::perms::owner_read);
  EXPECT_EQ(Taskset().out, "");
  EXPECT_EQ(Log(), absl::StrCat(kHostCpu, kUnpinned));
}

// run-qemu.sh's PATH is the directory of the declared busybox's applets, with
// no taskset: a person who pins names the file in DCFS_TASKSET.
TEST_F(TasksetTest, ANamedTasksetNeedsNoPath) {
  Cpu("cpu0", "0-1");
  fs::remove(work_ / "bin" / "taskset");
  fs::path named = work_ / "named-taskset";
  std::ofstream(named) << "taskset";
  fs::permissions(named, fs::perms::owner_all);
  env_ = env_.With("DCFS_TASKSET", named.string());
  EXPECT_EQ(Taskset().out, absl::StrCat(named.string(), " -c 0\n"));
}

TEST_F(TasksetTest, ANamedTasksetThatCannotRunIsNoTaskset) {
  Cpu("cpu0", "0-1");
  env_ = env_.With("DCFS_TASKSET", (work_ / "absent").string());
  EXPECT_EQ(Taskset().out, "");
  EXPECT_EQ(Log(), absl::StrCat(kHostCpu, kUnpinned));
}

TEST_F(TasksetTest, AnEmptyPathElementIsTheCurrentDirectory) {
  Cpu("cpu0", "0-1");
  fs::remove(work_ / "bin" / "taskset");
  env_ = env_.With("PATH", ":/nonexistent");
  EXPECT_EQ(Taskset().out, "");
  EXPECT_EQ(Log(), absl::StrCat(kHostCpu, kUnpinned));
}

// --sysrq-at LIMIT COMMAND...: the command, as this process; at the limit the
// file $WORKDIR/timed-out, with timed-out.at noting the size of $LOG, and the
// host's keys to the guest's console on its standard input, each after the
// guest's answer to the one before in the log (sysrq_dump.h).
class SysrqAtTest : public PressureProbeTest {
 protected:
  // The probe's arguments for `command` with the limit `limit`, with the
  // directory and a log of 4 bytes the dumper takes from the environment.
  std::vector<std::string> SysrqAt(std::string limit,
                                   std::vector<std::string> command) {
    env_ =
        env_.With("WORKDIR", work_.string()).With("LOG", Write("abc\n", "log"));
    std::vector<std::string> args = {"--sysrq-at", std::move(limit)};
    args.insert(args.end(), command.begin(), command.end());
    return args;
  }

  // The limit's note, the size of the log it was made at, or nothing if the
  // limit did not pass.
  std::optional<std::string> Noted() {
    absl::StatusOr<std::string> target =
        syscalls::readlink((work_ / "timed-out.at").string());
    if (!target.ok() || !syscalls::stat((work_ / "timed-out").string()).ok()) {
      return std::nullopt;
    }
    return *target;
  }
};

TEST_F(SysrqAtTest, AProgramThatIsNotThereIsStatus127) {
  EXPECT_EQ(Probe(SysrqAt("5", {"/nonexistent/program"})).exit_code, 127);
  EXPECT_EQ(Probe(SysrqAt("5", {"nonexistent-program"})).exit_code, 127);
}

TEST_F(SysrqAtTest, ABareNameIsLookedForOnPathAndKeepsItsStatus) {
  EXPECT_EQ(Probe(SysrqAt("5", {"true"})).exit_code, 0);
  EXPECT_EQ(Probe(SysrqAt("5", {"false"})).exit_code, 1);
}

// execvp goes on past a directory whose program cannot be executed.
TEST_F(SysrqAtTest, ADirectoryWhoseProgramCannotRunIsPassedOver) {
  MakeDirectory((work_ / "first").string());
  Write("", "first/false");  // not executable: EACCES, not the real false
  env_ = env_.With("PATH",
                   absl::StrCat((work_ / "first").string(), ":",
                                env_.Get("PATH").value_or("/bin:/usr/bin")));
  EXPECT_EQ(Probe(SysrqAt("5", {"false"})).exit_code, 1);
}

// The probe is the command: a signal that kills it is its end (-1 here: no
// exit status; a shell would say 128 plus the signal, 137).
TEST_F(SysrqAtTest, ACommandKilledBySigkillIsKilledBySigkill) {
  EXPECT_EQ(Probe(SysrqAt("5", {"sh", "-c", "kill -9 $$"})).exit_code, -1);
}

// A fake kernel for the keys: it reads each key (3 bytes, as the console's
// mux reads it: Ctrl-A b, the key), prints the kernel's lines in the log, the
// loglevel key's last line, then the sentinel (1 byte) and its echo "^_",
// then the dump and the end line of its tasks. Before the first it notes
// whether the limit's file and note were there; it waits two seconds for the
// sentinel before the answer and for the next key before the echo: neither
// may come (the keys wait for the answers and echoes: no gap decides it).
constexpr std::string_view kFakeKernel = R"(
head -c 3 >>"$KEYS"
echo "sysrq: Changing Loglevel" >>"$LOG"
if [ -h "$WORKDIR/timed-out.at" ] && [ -e "$WORKDIR/timed-out" ]; then
  echo made-first >"$ORDER"
fi
timeout 2 head -c 1 | wc -c >>"$EARLY"
echo "sysrq: Loglevel set to 9" >>"$LOG"
head -c 1 >>"$KEYS"
timeout 2 head -c 3 | wc -c >>"$EARLY"
printf '^_' >>"$LOG"
head -c 3 >>"$KEYS"
echo "sysrq: Show State" >>"$LOG"
echo "task:first state:S" >>"$LOG"
echo "Showing busy workqueues and worker pools:" >>"$LOG"
exec cat >/dev/null
)";

// A limit of 21.5 s (a decimal is a limit too, as timeout(1) takes it) sends
// the keys after 11.5, each to the command's standard input after the answer
// to the one before, with the file made first and noting the log's size (abc
// and a newline: 4). The fake kernel stays up after its last answer, as a hung
// guest does, so that the kill after the dump ends it (SIGTERM: no status).
TEST_F(SysrqAtTest,
       TheKeysComeAtTheCommandsInputEachAfterTheAnswerAndEchoOfTheLast) {
  std::vector<std::string> args =
      SysrqAt("21.5", {"sh", "-c", std::string(kFakeKernel)});
  env_ = env_.With("KEYS", (work_ / "keys").string())
             .With("ORDER", (work_ / "order").string())
             .With("EARLY", (work_ / "early").string());
  Outcome outcome = Probe(args);
  EXPECT_EQ(outcome.exit_code, -1) << outcome.err;
  EXPECT_EQ(ReadFileToString((work_ / "keys").string()).value_or("?"),
            "\001b9\037\001bt");
  EXPECT_EQ(ReadFileToString((work_ / "order").string()).value_or("?"),
            "made-first\n");
  EXPECT_EQ(absl::StripAsciiWhitespace(
                ReadFileToString((work_ / "early").string()).value_or("?")),
            "0\n0");
  EXPECT_EQ(Noted(), "4");
  EXPECT_TRUE(IsLink((work_ / "timed-out.killed").string()));
}

// The kill after the dump waits for the dump: a fake kernel that prints its
// tasks after the header for `t` and then the end line of the tasks (as the
// real one does, show_all_workqueues after show_state: printk's output is in
// order, so the end line is out after the tasks), and with it the busy pools
// (in one write: how long the host reads on is a clock's, which no verdict
// may rest on), and stays up. At the kill the log must hold all of it. A
// command that is not killed (a kill that never comes) is noted so after a
// bound that only the failing run reaches. The kill at a fixed time, as
// `timeout` was, came with the log as far as it had got.
constexpr std::string_view kSlowDumpKernel = R"sh(
trap 'cp "$LOG" "$AT_KILL"; exit 0' TERM
head -c 3 >>"$KEYS"
echo "sysrq: Loglevel set to 9" >>"$LOG"
head -c 1 >>"$KEYS"
printf '^_' >>"$LOG"
head -c 3 >>"$KEYS"
echo "sysrq: Show State" >>"$LOG"
echo "task:first" >>"$LOG"
echo "task:last" >>"$LOG"
printf 'Showing busy workqueues and worker pools:\npool 1\npool 2\n' >>"$LOG"
exec 3<&0
cat <&3 >/dev/null 2>&1 & wait $!
echo not-killed >"$AT_KILL"
)sh";

TEST_F(SysrqAtTest, TheKillComesAfterTheEndLineAndSoAfterTheDump) {
  std::vector<std::string> args =
      SysrqAt("21", {"sh", "-c", std::string(kSlowDumpKernel)});
  env_ = env_.With("KEYS", (work_ / "keys").string())
             .With("AT_KILL", (work_ / "at-kill").string());
  Outcome outcome = Probe(args);
  EXPECT_EQ(outcome.exit_code, 0) << outcome.err;
  std::string log =
      ReadFileToString((work_ / "at-kill").string()).value_or("?");
  EXPECT_THAT(log, testing::EndsWith(
                       "task:last\nShowing busy workqueues and worker pools:\n"
                       "pool 1\npool 2\n"));
}

// A guest that answers with its dump and then goes on is not hung: it has until
// its limit to end by itself, and one that does is not killed, nor noted so.
// The fake is quiet for two seconds after the dump (longer than the dump is
// waited on to be quiet), then ends with a status of its own.
constexpr std::string_view kFinishesAfterTheDump = R"sh(
head -c 3 >>"$KEYS"
echo "sysrq: Loglevel set to 9" >>"$LOG"
head -c 1 >>"$KEYS"
printf '^_' >>"$LOG"
head -c 3 >>"$KEYS"
printf 'sysrq: Show State\ntask:first\n' >>"$LOG"
echo "Showing busy workqueues and worker pools:" >>"$LOG"
timeout 2 cat >/dev/null
exit 7
)sh";

TEST_F(SysrqAtTest, AGuestThatEndsAfterItsDumpIsNotKilled) {
  std::vector<std::string> args =
      SysrqAt("30", {"sh", "-c", std::string(kFinishesAfterTheDump)});
  env_ = env_.With("KEYS", (work_ / "keys").string());
  Outcome outcome = Probe(args);
  EXPECT_EQ(outcome.exit_code, 7) << outcome.err;
  EXPECT_EQ(Noted(), "4");
  EXPECT_FALSE(IsLink((work_ / "timed-out.killed").string()));
}

// A guest that never answers a key (a lockup with interrupts off, a panic
// that stopped the CPUs, a key lost on the console) is killed at the limit
// plus the time the dump is allowed (DumpReadSeconds of TEST_TIMEOUT: 1 s
// here), and the limit's note and the log are as they were at the limit: the
// cut and the state of QEMU are what a hang's diagnosis has. The probe says
// which key had no answer. The fake takes the first key, prints its header
// and goes quiet.
TEST_F(SysrqAtTest, AGuestThatNeverAnswersIsKilledAtTheLimitPlusTheDumpTime) {
  std::vector<std::string> args = SysrqAt(
      "21", {"sh", "-c",
             R"(head -c 3 >>"$KEYS"; echo "sysrq: Changing Loglevel" >>"$LOG"
exec cat >/dev/null)"});
  env_ = env_.With("KEYS", (work_ / "keys").string()).With("TEST_TIMEOUT", "1");
  Outcome outcome = Probe(args);
  EXPECT_EQ(outcome.exit_code, -1) << outcome.err;
  EXPECT_EQ(ReadFileToString((work_ / "keys").string()).value_or("?"),
            "\001b9");
  EXPECT_THAT(outcome.err, testing::HasSubstr("no answer to the key '9'"));
  EXPECT_EQ(Noted(), "4");
  EXPECT_EQ(ReadFileToString((work_ / "log").string()).value_or("?"),
            "abc\nsysrq: Changing Loglevel\n");
}

// A dump of the tasks with no end line (the key was read, the dump printed up
// to a lock) is killed at the limit plus the allowance with the dump in the
// log, and the probe says the key of the tasks had no answer. There is no
// further key to send, and none is.
TEST_F(SysrqAtTest, ATaskDumpWithNoEndLineIsKilledAtTheLimitPlusTheAllowance) {
  std::vector<std::string> args = SysrqAt(
      "21", {"sh", "-c",
             R"(head -c 3 >>"$KEYS"; echo "sysrq: Loglevel set to 9" >>"$LOG"
head -c 1 >>"$KEYS"; printf '^_' >>"$LOG"
head -c 3 >>"$KEYS"; echo "sysrq: Show State" >>"$LOG"
echo "task:blocked" >>"$LOG"
exec cat >>"$KEYS")"});
  env_ = env_.With("KEYS", (work_ / "keys").string()).With("TEST_TIMEOUT", "1");
  Outcome outcome = Probe(args);
  EXPECT_EQ(outcome.exit_code, -1) << outcome.err;
  EXPECT_EQ(ReadFileToString((work_ / "keys").string()).value_or("?"),
            "\001b9\037\001bt");
  EXPECT_THAT(outcome.err, testing::HasSubstr("no answer to the key 't'"));
  EXPECT_THAT(ReadFileToString((work_ / "log").string()).value_or("?"),
              testing::EndsWith("sysrq: Show State\ntask:blocked\n"));
}

// The line a key is answered by can be in the log before the key is sent (a
// guest's own command line that sets the loglevel by sysrq): a key waits for
// one more than there were before it was sent, not for the first.
TEST_F(SysrqAtTest, AnAnswerThatWasThereBeforeTheKeyDoesNotEndTheWait) {
  std::vector<std::string> args =
      SysrqAt("21", {"sh", "-c",
                     R"(echo "Loglevel set to 9" >>"$LOG"
head -c 3 >>"$KEYS"
timeout 2 head -c 1 | wc -c >"$EARLY"
exec cat >/dev/null)"});
  env_ = env_.With("KEYS", (work_ / "keys").string())
             .With("EARLY", (work_ / "early").string())
             .With("TEST_TIMEOUT", "1");
  Outcome outcome = Probe(args);
  EXPECT_EQ(outcome.exit_code, -1) << outcome.err;
  EXPECT_EQ(absl::StripAsciiWhitespace(
                ReadFileToString((work_ / "early").string()).value_or("?")),
            "0");
}

// The answer is out, the interrupt is not over (no echo of the sentinel yet):
// the next key is not sent, and the run ends at the limit plus the allowance
// saying which key had no echo (the sentinel, a plain character, comes only
// after the answer, and its echo is the end of the key's interrupt).
TEST_F(SysrqAtTest, AnAnswerWithNoEchoDoesNotReleaseTheNextKey) {
  std::vector<std::string> args = SysrqAt(
      "21", {"sh", "-c",
             R"(head -c 3 >>"$KEYS"; echo "sysrq: Loglevel set to 9" >>"$LOG"
head -c 1 >>"$KEYS"
timeout 2 head -c 3 | wc -c >"$EARLY"
exec cat >/dev/null)"});
  env_ = env_.With("KEYS", (work_ / "keys").string())
             .With("EARLY", (work_ / "early").string())
             .With("TEST_TIMEOUT", "1");
  Outcome outcome = Probe(args);
  EXPECT_EQ(outcome.exit_code, -1) << outcome.err;
  EXPECT_EQ(ReadFileToString((work_ / "keys").string()).value_or("?"),
            "\001b9\037");
  EXPECT_EQ(absl::StripAsciiWhitespace(
                ReadFileToString((work_ / "early").string()).value_or("?")),
            "0");
  EXPECT_THAT(outcome.err,
              testing::HasSubstr("no echo of the sentinel after the key '9'"));
}

// An echo that is in the log before the sentinel is sent is not the sentinel's
// (a guest's own text, or the echo of an earlier boot's): the count is of what
// comes after it was sent.
TEST_F(SysrqAtTest, AnEchoInTheLogBeforeTheSentinelDoesNotCount) {
  std::vector<std::string> args = SysrqAt("21", {"sh", "-c",
                                                 R"(printf '^_' >>"$LOG"
head -c 3 >>"$KEYS"; echo "sysrq: Loglevel set to 9" >>"$LOG"
head -c 1 >>"$KEYS"
timeout 2 head -c 3 | wc -c >"$EARLY"
exec cat >/dev/null)"});
  env_ = env_.With("KEYS", (work_ / "keys").string())
             .With("EARLY", (work_ / "early").string())
             .With("TEST_TIMEOUT", "1");
  Outcome outcome = Probe(args);
  EXPECT_EQ(outcome.exit_code, -1) << outcome.err;
  EXPECT_EQ(absl::StripAsciiWhitespace(
                ReadFileToString((work_ / "early").string()).value_or("?")),
            "0");
  EXPECT_THAT(outcome.err, testing::HasSubstr("no echo of the sentinel"));
}

// A limit of 20 s or less has no keys and no kill of its own: `timeout` is
// run-qemu.sh's for it. A longer one is killed by --sysrq-at after the dump,
// with no `timeout` to cut the dump at a time.
TEST_F(PressureRunTest, OnlyALimitWithNoDumpIsWrappedInTimeout) {
  for (auto [limit, wrapper] :
       {std::pair<std::string_view, std::string_view>{"20", "timeout 20\n"},
        {"1", "timeout 1\n"},
        {"0", "timeout 0\n"},
        {"21", ""},
        {"45", ""},
        {"3540", ""}}) {
    Outcome outcome = Probe({"--limit-wrapper", std::string(limit)});
    EXPECT_EQ(outcome.exit_code, 0) << limit << ": " << outcome.err;
    EXPECT_EQ(outcome.out, wrapper) << limit;
  }
}

// A fake QEMU monitor on the command's descriptor 3 (qemu_monitor.h): the
// banner, then for each of the three commands asked of a guest with no
// virtio-blk device the echo, a canned reply and the prompt.
constexpr std::string_view kFakeMonitor = R"sh(
printf "QEMU 10.0.13 monitor\r\n(qemu) " >&3
for reply in "No VirtIO devices" "d0 (#block190)" "d0: wr_operations=7"; do
  read -r cmd <&3
  printf "%s\r\n%s\r\n(qemu) " "$cmd" "$reply" >&3
done
)sh";

// At the limit QEMU's state is asked of the monitor on descriptor 3 (the
// monitor run-qemu.sh gives QEMU) and printed, each line marked QEMU-STATE,
// whatever the keys wait for.
TEST_F(SysrqAtTest, QemusStateFromTheMonitorIsPrintedAtTheLimit) {
  Outcome outcome =
      Probe(SysrqAt("21", {"sh", "-c", std::string(kFakeMonitor)}));
  EXPECT_EQ(outcome.exit_code, 0) << outcome.err;
  EXPECT_THAT(outcome.out,
              testing::HasSubstr("QEMU-STATE monitor: QEMU 10.0.13 monitor\n"
                                 "QEMU-STATE no virtio-blk device\n"
                                 "QEMU-STATE info block: d0 (#block190)\n"
                                 "QEMU-STATE info blockstats: d0: "
                                 "wr_operations=7\n"));
}

// A fake QEMU whose one thread is named as a vCPU's is. It takes the two
// keys, each answered with a stamped line of the guest's kernel that is its
// answer (the first also echoes the sentinel), and stays up (reading, as a
// builtin) for the kill that follows the dump.
constexpr std::string_view kFakeVcpu = R"sh(
printf 'CPU 0/TCG' >/proc/$$/comm
head -c 3 >>"$KEYS"
printf '[   40.250000] sysrq: Loglevel set to 9\n' >>"$LOG"
head -c 1 >>"$KEYS"
printf '^_' >>"$LOG"
head -c 3 >>"$KEYS"
printf '[   40.250000] sysrq: Showing busy workqueues and worker pools:\n' \
  >>"$LOG"
read -r unused
)sh";

// At the limit the host's view of QEMU's threads is printed twice (F4012):
// before the keys and after the guest's last answer, each with the host's wall
// time since the command started and the guest's last kernel stamp (the
// first has none: the log had no stamped line yet). The vCPU thread is marked.
TEST_F(SysrqAtTest, QemusThreadsAreRecordedBeforeTheKeysAndAfterTheDump) {
  std::vector<std::string> args =
      SysrqAt("21", {"sh", "-c", std::string(kFakeVcpu)});
  env_ = env_.With("KEYS", (work_ / "keys").string());
  Outcome outcome = Probe(args);
  EXPECT_THAT(outcome.out,
              testing::ContainsRegex(
                  "QEMU-THREADS sample=1 host_wall_s=1[12]\\.[0-9]{2} "
                  "guest_stamp_s=\\?\n"));
  EXPECT_THAT(outcome.out,
              testing::ContainsRegex(
                  "QEMU-THREADS sample=2 host_wall_s=1[12]\\.[0-9]{2} "
                  "guest_stamp_s=40\\.25\n"));
  for (std::string_view sample : {"sample=1", "sample=2"}) {
    EXPECT_THAT(
        outcome.out,
        testing::ContainsRegex(absl::StrCat(
            "QEMU-THREADS ", sample,
            " tid=[0-9]+ comm=\"CPU 0/TCG\" vcpu=yes state=[A-Z] utime=")))
        << sample;
  }
  EXPECT_THAT(outcome.out, testing::ContainsRegex("sample=2 tid=[0-9]+ .* "
                                                  "d_cpu_ticks=[0-9]+"));
}

// QEMU's state is printed after the guest's last answer, not before: the
// console and the printer share the log's stream, and QEMU's state may hold
// text an answer is looked for by (here the monitor's `info blockstats` says
// "Loglevel set to 9"). A fake kernel that takes the first key and never
// answers it: were the state printed at once, the watcher would find that
// text in the log and send the second key, which the kernel sees within its
// two seconds (the file's way to show a key does not come: kFakeKernel);
// printed after the answers, no key follows.
constexpr std::string_view kSilentKernelAndMonitor = R"sh(
(
  printf "QEMU 10.0.13 monitor\r\n(qemu) " >&3
  for reply in "No VirtIO devices" "d0 (#block190)" \
      "sysrq: Loglevel set to 9"; do
    read -r cmd <&3
    printf "%s\r\n%s\r\n(qemu) " "$cmd" "$reply" >&3
  done
) &
monitor=$!
head -c 3 >>"$KEYS"
wait "$monitor"
timeout 2 head -c 1 | wc -c >"$EARLY"
)sh";

TEST_F(SysrqAtTest, QemusStateIsNotPrintedWhereTheKeysLookForAnswers) {
  std::vector<std::string> args =
      SysrqAt("21", {"sh", "-c", std::string(kSilentKernelAndMonitor)});
  env_ = env_.With("KEYS", (work_ / "keys").string())
             .With("EARLY", (work_ / "early").string());
  Outcome outcome = Probe(args, "/dev/null", {.to_log = true});
  EXPECT_EQ(outcome.exit_code, 0) << outcome.err;
  EXPECT_EQ(ReadFileToString((work_ / "keys").string()).value_or("?"),
            "\001b9");
  EXPECT_EQ(absl::StripAsciiWhitespace(
                ReadFileToString((work_ / "early").string()).value_or("?")),
            "0");
}

// The kill at the limit goes to the whole process group of the command, as GNU
// `timeout` signals the group and not the command alone. The process that
// prints QEMU's state after the guest has ended must therefore be in a group
// of its own, or the kill takes it before it writes (a real hang's dump, whose
// last reply came after the kill, had no QEMU-STATE). The fake reads the
// first key (the printer is forked before the keys are sent) and lists the
// processes' /proc/PID/stat files.
constexpr std::string_view kListsProcesses = R"sh(
head -c 3 >>"$KEYS"
echo $$ >"$ME"
for f in /proc/[0-9]*/stat; do cat "$f"; echo; done >"$STATS" 2>/dev/null
)sh";

TEST_F(SysrqAtTest, TheStatePrinterIsInAProcessGroupOfItsOwn) {
  std::vector<std::string> args =
      SysrqAt("21", {"sh", "-c", std::string(kListsProcesses)});
  env_ = env_.With("KEYS", (work_ / "keys").string())
             .With("ME", (work_ / "me").string())
             .With("STATS", (work_ / "stats").string());
  EXPECT_EQ(Probe(args).exit_code, 0);
  // Each line of a stat file: PID (COMM) STATE PPID PGRP ...; COMM may hold
  // spaces and brackets, so the fields are those after its last bracket.
  struct Process {
    int parent = 0;
    int group = 0;
    std::string name;
  };
  absl::btree_map<int, Process> processes;
  for (std::string_view line : absl::StrSplit(
           ReadFileToString((work_ / "stats").string()).value_or(""), '\n')) {
    size_t open = line.find('(');
    size_t close = line.rfind(')');
    if (open == std::string_view::npos || close == std::string_view::npos) {
      continue;
    }
    std::vector<std::string_view> rest =
        absl::StrSplit(absl::StripAsciiWhitespace(line.substr(close + 1)), ' ');
    // After the bracket: STATE, PPID, PGRP.
    constexpr size_t kParentField = 1;
    constexpr size_t kGroupField = 2;
    int pid = 0;
    Process process;
    if (rest.size() <= kGroupField ||
        !absl::SimpleAtoi(line.substr(0, open - 1), &pid) ||
        !absl::SimpleAtoi(rest[kParentField], &process.parent) ||
        !absl::SimpleAtoi(rest[kGroupField], &process.group)) {
      continue;
    }
    process.name = line.substr(open + 1, close - open - 1);
    processes[pid] = process;
  }
  int command = 0;
  ASSERT_TRUE(absl::SimpleAtoi(
      absl::StripAsciiWhitespace(
          ReadFileToString((work_ / "me").string()).value_or("")),
      &command));
  // The watcher is the command's child that is the probe's program; the
  // printer is the watcher's. The printer is made before the first key is
  // sent, and so before this reads its group.
  auto child_of = [&](int parent) {
    for (const auto &[pid, process] : processes) {
      if (process.parent == parent && process.name == "pressure_probe") {
        return pid;
      }
    }
    return 0;
  };
  int watcher = child_of(command);
  ASSERT_NE(watcher, 0);
  int printer = child_of(watcher);
  ASSERT_NE(printer, 0);
  // The watcher is in the command's group (forked from it); the printer is
  // not in the watcher's.
  EXPECT_NE(processes[printer].group, processes[watcher].group);
}

// With no standard input the probe's pidfd is the descriptor 0, and the
// socket the command is to read the keys on must still be its descriptor 0
// once the pidfd is closed.
TEST_F(SysrqAtTest, WithNoStandardInputTheCommandStillGetsTheKeys) {
  std::vector<std::string> args =
      SysrqAt("21", {"sh", "-c", R"(head -c 3 >"$KEYS"; exit 0)"});
  env_ = env_.With("KEYS", (work_ / "keys").string());
  Outcome outcome = Probe(args, "/dev/null", {.stdin_closed = true});
  EXPECT_EQ(outcome.exit_code, 0) << outcome.err;
  EXPECT_EQ(ReadFileToString((work_ / "keys").string()).value_or("?"),
            "\001b9");
}

// Without the directory and the log (a manual run of the script) no file is
// made and no key sent: the command outlives the 11 s the limit allows.
TEST_F(SysrqAtTest, WithoutWorkdirAndLogNothingIsMade) {
  std::vector<std::string> args = SysrqAt("21", {"sh", "-c", "sleep 13"});
  env_ = env_.Without("WORKDIR").Without("LOG");
  Outcome outcome = Probe(args);
  EXPECT_EQ(outcome.exit_code, 0) << outcome.err;
  EXPECT_EQ(Noted(), std::nullopt);
  EXPECT_THAT(outcome.err, testing::Not(testing::HasSubstr("sysrq:")));
}

// A log that cannot be measured has no note (its size is unknown, not 0, which
// would cut all of it), and so no keys; the command is still killed, as the
// limit's kill was (no dump to wait for).
TEST_F(SysrqAtTest, ALogThatCannotBeMeasuredHasNoNoteAndNoKeys) {
  std::vector<std::string> args = SysrqAt("21", {"sh", "-c", "sleep 13"});
  env_ = env_.With("LOG", (work_ / "no-such-log").string());
  Outcome outcome = Probe(args);
  EXPECT_EQ(outcome.exit_code, -1) << outcome.err;
  EXPECT_EQ(Noted(), std::nullopt);
}

// A limit of 20 s or less has no keys and no note, however long the command
// goes on (the old rule of half the limit would have had them at 3 s).
TEST_F(SysrqAtTest, AShortLimitHasNoKeysAndNoNote) {
  Outcome outcome = Probe(SysrqAt("6", {"sh", "-c", "sleep 5"}));
  EXPECT_EQ(outcome.exit_code, 0) << outcome.err;
  EXPECT_EQ(Noted(), std::nullopt);
}

// A note that cannot be removed fails --begin: it would cut this boot's log.
TEST_F(SysrqAtTest, BeginFailsWhenAnEarlierNoteCannotBeForgotten) {
  MakeDirectory((work_ / "timed-out.at").string());
  MakeDirectory((work_ / "timed-out.at" / "inner").string());
  Outcome outcome = Probe({"--begin", (work_ / "pressure").string()});
  EXPECT_NE(outcome.exit_code, 0);
  EXPECT_EQ(outcome.exit_code, 2) << outcome.err;
}

// --begin forgets an earlier boot's limit, dump and hang beside STATE: boots
// share the directory.
TEST_F(SysrqAtTest, BeginForgetsAnEarlierBootsNotes) {
  for (std::string_view name : {"timed-out.at", "timed-out.dump",
                                "timed-out.hung", "timed-out.killed"}) {
    Link("1", (work_ / name).string());
  }
  EXPECT_EQ(Probe({"--begin", (work_ / "pressure").string()}).exit_code, 0);
  for (std::string_view name : {"timed-out.at", "timed-out.dump",
                                "timed-out.hung", "timed-out.killed"}) {
    EXPECT_FALSE(IsLink((work_ / name).string())) << name;
  }
}

TEST_F(SysrqAtTest, ACommandThatEndsFirstGetsNoKeysAndMakesNoFile) {
  Outcome outcome = Probe(SysrqAt("40", {"true"}));
  EXPECT_EQ(outcome.exit_code, 0);
  EXPECT_EQ(outcome.out, "");
  EXPECT_EQ(Noted(), std::nullopt);
}

// A limit of 0 (a TIMEOUT of 0) has no keys, and no file even from a command
// that goes on a while.
TEST_F(SysrqAtTest, ALimitOfZeroSendsNoKeys) {
  Outcome outcome = Probe(SysrqAt("0", {"sh", "-c", "sleep 3"}));
  EXPECT_EQ(outcome.exit_code, 0);
  EXPECT_EQ(Noted(), std::nullopt);
}

// --end cuts the log of a run that timed out where the limit was, at a line,
// before it reads it for anything else, notes whether the dump came after it
// (timed-out.dump), and puts back at the end what run-qemu.sh must still see
// of what it cut (a lost coverage profile).
class CutLogTest : public PressureProbeTest {
 protected:
  // The bytes of "a\n" and of "a\nb\n", and a limit past any log here.
  static constexpr int kOneLine = 2;
  static constexpr int kTwoLines = 4;
  static constexpr int kFarPast = 100;

  // Runs --end over `log`, a limit of `at` bytes (none if nullopt) noted
  // beside the file `timed-out`; returns what the log is after.
  // `killed`: the runner ended the guest, which did not end by itself.
  std::string Cut(std::string_view log, std::optional<int> at,
                  bool killed = true) {
    std::string log_path = Write(log, "log");
    std::string timed_out = (work_ / "timed-out").string();
    for (std::string_view suffix : {"", ".at", ".dump", ".killed"}) {
      RemovePath(absl::StrCat(timed_out, suffix));
    }
    if (at.has_value()) {
      Write("", "timed-out");
      Link(absl::StrCat(*at), timed_out + ".at");
      if (killed) Link("1", timed_out + ".killed");
    }
    Outcome end =
        Probe({"--end", (work_ / "pressure").string(), "100", "101", log_path});
    EXPECT_EQ(end.exit_code, 0) << end.err;
    EXPECT_EQ(end.out.find("truncate"), std::string::npos) << end.out;
    return ReadFileToString(log_path).value_or("(unreadable)");
  }

  bool Dumped() { return IsLink((work_ / "timed-out.dump").string()); }

  void SetUp() override {
    PressureProbeTest::SetUp();
    EXPECT_EQ(Probe({"--begin", (work_ / "pressure").string()}).exit_code, 0);
  }
};

TEST_F(CutLogTest, TheLogIsCutAfterItsLastWholeLineWithinTheLimit) {
  constexpr std::string_view kLog = "a\nb\nsysrq: Show State\ntask:x state:S\n";
  EXPECT_EQ(Cut(kLog, kTwoLines), "a\nb\n");
  EXPECT_TRUE(Dumped());
}

TEST_F(CutLogTest, ALineTheLimitFallsInCameAfterIt) {
  EXPECT_EQ(Cut("a\nbcd\nefg\n", kTwoLines), "a\n");
}

TEST_F(CutLogTest, TheDumpIsNotedWhenTheKernelsLinesCameAfterTheLimit) {
  constexpr std::string_view kLog = "a\nsysrq: Show State\ntask:x state:S\n";
  EXPECT_EQ(Cut(kLog, kOneLine), "a\n");
  EXPECT_TRUE(Dumped());
}

// The guest runs with printk.time=1: each line of its dump has a stamp.
TEST_F(CutLogTest, TheDumpIsNotedThroughTheKernelsStamps) {
  constexpr std::string_view kLog =
      "a\n^_[   48.735600] sysrq: Show State\n"
      "[   48.743762] task:x state:S\n";
  EXPECT_EQ(Cut(kLog, kOneLine), "a\n");
  EXPECT_TRUE(Dumped());
}

TEST_F(CutLogTest, NoDumpNoNote) {
  EXPECT_EQ(Cut("a\nb\nc\n", kOneLine), "a\n");
  EXPECT_FALSE(Dumped());
}

// A guest that ended by itself after its limit was noted is judged by all of
// its log but the traces of the dump it was asked for, and its limit is not
// passed.
TEST_F(CutLogTest, AGuestThatEndedByItselfKeepsAllButTheDumpsTraces) {
  EXPECT_EQ(Cut("a\nb\nsysrq: Show State\ntask:x state:S\nCall Trace:\n"
                " <TASK>\ntask:y state:S\nCall Trace:\n"
                "Showing busy workqueues and worker pools:\nc\n",
                kTwoLines, /*killed=*/false),
            "a\nb\nsysrq: Show State\ntask:x state:S\n"
            " <TASK>\ntask:y state:S\n"
            "Showing busy workqueues and worker pools:\nc\n");
  EXPECT_FALSE(syscalls::stat((work_ / "timed-out").string()).ok());
}

// A log that cannot be written anew stays whole: nothing that came after the
// dump is lost, and the dump's traces then fail the run.
TEST_F(CutLogTest, ALogThatCannotBeWrittenAnewStaysWhole) {
  MakeDirectory((work_ / "log.judged").string());
  constexpr std::string_view kLog =
      "a\nsysrq: Show State\ntask:x state:S\nCall Trace:\n"
      "Showing busy workqueues and worker pools:\nOops: 0000 [#1] SMP\n";
  EXPECT_EQ(Cut(kLog, kOneLine, /*killed=*/false), kLog);
}

TEST_F(CutLogTest, AGuestThatEndedByItselfWithNoDumpKeepsItsLog) {
  constexpr std::string_view kLog =
      "a\nb\nsysrq: Show State\ntask:x state:S\nCall Trace:\n";
  EXPECT_EQ(Cut(kLog, kTwoLines, /*killed=*/false), kLog);
}

// The watchdog of kill mode makes the file and no note: nothing is cut.
TEST_F(CutLogTest, ARunWithoutTheDumpersNoteIsNotCut) {
  EXPECT_EQ(Cut("a\nb\nc\n", std::nullopt), "a\nb\nc\n");
}

TEST_F(CutLogTest, ALogShorterThanTheLimitIsNotCut) {
  EXPECT_EQ(Cut("a\n", kFarPast), "a\n");
}

// The guest that found its own deadlock (guest/deadlock.h) prints its verdict
// lines, TEST-FAILED and then the kernel's dump of the tasks: the dump is cut
// from the log as a hung guest's is, without any note of a limit.
constexpr std::string_view kDeadlockLog =
    "boot\n"
    "DCFS-DEADLOCK: every task of the test waits with no timeout and nothing "
    "is in flight\n"
    "DCFS-DEADLOCK-TASK pid=72 name=sh waits=rt_sigsuspend\n"
    "DCFS-DEADLOCK-TASK pid=88 name=mount.dcfs waits=poll with timeout -1\n"
    "TEST-FAILED\n"
    "sysrq: Show State\n"
    "task:sh state:S\n";

TEST_F(CutLogTest, ADeadlockVerdictKeepsItsLinesAndCutsTheDump) {
  EXPECT_EQ(Cut(kDeadlockLog, std::nullopt),
            "boot\n"
            "DCFS-DEADLOCK: every task of the test waits with no timeout and "
            "nothing is in flight\n"
            "DCFS-DEADLOCK-TASK pid=72 name=sh waits=rt_sigsuspend\n"
            "DCFS-DEADLOCK-TASK pid=88 name=mount.dcfs waits=poll with "
            "timeout -1\n"
            "TEST-FAILED\n");
  EXPECT_TRUE(Dumped());
}

// A header with no TEST-FAILED line after its tasks is not the guest's verdict
// (the guest died between the two): nothing is cut.
TEST_F(CutLogTest, ADeadlockHeaderWithoutItsEndIsNotCut) {
  constexpr std::string_view kLog =
      "DCFS-DEADLOCK: every task of the test waits with no timeout and "
      "nothing is in flight\n"
      "DCFS-DEADLOCK-TASK pid=72 name=sh waits=pause\nsysrq: x\n";
  EXPECT_EQ(Cut(kLog, std::nullopt), kLog);
}

// A profile the guest could not write after the limit still fails a run that
// passed: its line is put back where the shell looks for it.
TEST_F(CutLogTest, ALostCoverageProfileAfterTheLimitIsKept) {
  EXPECT_EQ(Cut("a\nb\nLLVM Profile Error: x\nc\n", kTwoLines),
            "a\nb\nLLVM Profile Error: x\n");
}

// --failed-status STATE: the exit status of a run that did not pass, from the
// log (as cut at the limit) on standard input.
class FailedStatusTest : public PressureProbeTest {
 protected:
  static constexpr std::string_view kRan =
      "[ RUN      ] SysrqHangGuest.Waits\n";

  // The script's KERNEL_FAIL_RE, character for character (run-qemu.sh exports
  // it; kernel_failure_patterns_test fails if the two differ): an ERE, with a
  // "]" first in a bracket expression, which RE2 takes as it is.
  static constexpr std::string_view kKernelFailRe =
      "^KERNEL-OOPS:|(^|[] ])(BUG:|Oops[: ]|kernel[[:space:]]BUG[[:space:]]at|"
      "WARNING:[[:space:]](CPU:|([^[:space:]]+:[0-9]+[[:space:]])?at"
      "[[:space:]][^,]+,[[:space:]]CPU#[0-9]+:[[:space:]])|Call[[:space:]]"
      "Trace:|Kernel[[:space:]]panic)";

  // The status for `log`, with the dumper's note of the limit (`passed`), the
  // note of the dump (`dump`) and the verdict's note of the hang (`hung`).
  std::string Status(std::string_view log, bool passed, bool dump, bool hung,
                     bool expect_hang = true) {
    std::string timed_out = (work_ / "timed-out").string();
    for (std::string_view suffix : {".at", ".dump", ".hung"}) {
      RemovePath(absl::StrCat(timed_out, suffix));
    }
    if (passed) Link("5", timed_out + ".at");
    if (dump) Link("1", timed_out + ".dump");
    if (hung) Link("1", timed_out + ".hung");
    env_ = env_.With("KERNEL_FAIL_RE", std::string(kKernelFailRe));
    if (expect_hang) env_ = env_.With("DCFS_EXPECT_HANG", "1");
    return Probe({"--failed-status", (work_ / "pressure").string()},
                 Write(log, "log"))
        .out;
  }
};

TEST_F(FailedStatusTest, ARunThatHungAfterItsTestStartedPassesIfMeantToHang) {
  EXPECT_EQ(Status(kRan, true, true, true), "0\n");
}

TEST_F(FailedStatusTest, ARunNotMeantToHangExitsOne) {
  EXPECT_EQ(Status(kRan, true, true, true, false), "1\n");
}

// A panic or QEMU dying on its own ends before the limit: no note of it.
TEST_F(FailedStatusTest, ARunWhoseLimitDidNotPassFails) {
  EXPECT_EQ(Status(kRan, false, true, true), "1\n");
}

TEST_F(FailedStatusTest, ARunWithoutTheKernelsDumpOrAHangVerdictFails) {
  EXPECT_EQ(Status(kRan, true, false, true), "1\n");
  EXPECT_EQ(Status(kRan, true, true, false), "1\n");
}

// A hang that is not as meant: no gtest line (the guest never ran its test),
// or a kernel failure or a dcfs invariant before the limit (the checks of the
// script that come after the boot check never see a hung run).
TEST_F(FailedStatusTest, AHangThatIsNotTheTestsFails) {
  EXPECT_EQ(Status("TEST first PASS\n", true, true, true), "1\n");
  for (std::string_view line :
       {"BUG: kernel NULL pointer dereference", "Oops: 0000 [#1] SMP",
        "[   12.5] WARNING: CPU: 0 PID: 1 at x",
        "[   12.6] WARNING: fs/x.c:1 at f+0x1/0x2, CPU#0: run/1",
        "[   12.7] WARNING: at f+0x1/0x2, CPU#0: run/1",
        "KERNEL-OOPS: Call Trace:", "Kernel panic - not syncing: x",
        "DCFS-INVARIANT-VIOLATION x"}) {
    EXPECT_EQ(Status(absl::StrCat(kRan, line, "\n"), true, true, true), "1\n")
        << line;
  }
}

// A word of a kernel failure inside another is no kernel failure.
TEST_F(FailedStatusTest, AWordInsideAnotherIsNoKernelFailure) {
  EXPECT_EQ(Status(absl::StrCat(kRan, "NOBUG: x\n"), true, true, true), "0\n");
}

// A test that deadlocks on purpose (DCFS_EXPECT_DEADLOCK) passes when the
// guest said it found the deadlock, and only then.
TEST_F(FailedStatusTest, ADeadlockTheTestMeantPasses) {
  env_ = env_.With("DCFS_EXPECT_DEADLOCK", "1");
  std::string state = (work_ / "pressure").string();
  EXPECT_EQ(Probe({"--failed-status", state}, Write(kDeadlockLog, "log")).out,
            "0\n");
  EXPECT_EQ(
      Probe({"--failed-status", state}, Write("TEST-FAILED\n", "log")).out,
      "1\n");
}

TEST_F(FailedStatusTest, ADeadlockNotMeantFails) {
  EXPECT_EQ(Probe({"--failed-status", (work_ / "pressure").string()},
                  Write(kDeadlockLog, "log"))
                .out,
            "1\n");
}

}  // namespace
}  // namespace dcfs
