// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The memory sampler's samples over a made-up /proc: the extremes it keeps
// and the MEM line it writes, which guest/init's awk program wrote before. Run
// in the guest, where /bin/mem_sampler is the program the announce test starts.
#include "test/qemu/guest/mem_sampler.h"

#include <fcntl.h>
#include <stdlib.h>  // NOLINT(modernize-deprecated-headers): include-cleaner finds WIFEXITED here
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include <csignal>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/subprocess.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_process.h"
#include "dcfs/testonly/files.h"
#include "gtest/gtest.h"

namespace dcfs::testonly {
namespace {

// The program a qemu_cc_test guest runs from /bin (its data pair,
// qemu_cc_test.bzl).
constexpr char kProgram[] = "/bin/mem_sampler";
// chosen: 0755 and 0644, the modes a test's directories and files are made
// with (guest.h's Mkdir and WriteFile use the same).
constexpr mode_t kDirMode = 0755;
constexpr mode_t kFileMode = 0644;
// The sample count after two samples (the sampler counts from one).
constexpr int64_t kTwoSamples = 2;
// The exit status of a wrong command line (guest/mem_sampler_main.cc).
constexpr int kUsageStatus = 2;
// The status a child exits with when its program cannot be run (execv fails).
constexpr int kExecFailed = 127;
// The first line the announce prints: "first\n".
constexpr size_t kFirstLineBytes = 6;

// Creates the directory `path` unless it is there.
void MakeDirectory(const std::string &path) {
  if (!backing::Fstatat(DirFd::Cwd(), path).ok()) {
    ASSERT_TRUE(backing::Mkdirat(DirFd::Cwd(), path, kDirMode).ok()) << path;
  }
}

// Writes `content` to `path`, creating its directories.
void WriteText(const std::string &path, const std::string &content) {
  MakeDirectory(path.substr(0, path.rfind('/')));
  absl::StatusOr<FileDescriptor> fd = backing::Openat(
      DirFd::Cwd(), path, O_WRONLY | O_CREAT | O_TRUNC, kFileMode);
  ASSERT_TRUE(fd.ok()) << path << ": " << fd.status();
  ASSERT_TRUE(backing::Write(*fd, content.data(), content.size()).ok());
}

// The whole of the file at `path`.
std::string ReadText(const std::string &path) {
  absl::StatusOr<std::string> text = ReadFileToString(path);
  EXPECT_TRUE(text.ok()) << path << ": " << text.status();
  return text.ok() ? *text : "";
}

// The figures of one /proc/meminfo, in KiB (MemTotal, MemAvailable, Cached,
// AnonPages, Shmem, Slab). The values are the tests' made-up machine.
struct MemoryFigures {
  int64_t total;
  int64_t avail;
  int64_t cached;
  int64_t anon;
  int64_t shmem;
  int64_t slab;
};
constexpr int64_t kTotalKib = 1000;
constexpr MemoryFigures kFirstFigures{.total = kTotalKib,
                                      .avail = 700,
                                      .cached = 100,
                                      .anon = 50,
                                      .shmem = 40,
                                      .slab = 30};
constexpr MemoryFigures kSecondFigures{.total = kTotalKib,
                                       .avail = 600,
                                       .cached = 90,
                                       .anon = 60,
                                       .shmem = 30,
                                       .slab = 35};
constexpr MemoryFigures kThirdFigures{.total = kTotalKib,
                                      .avail = 800,
                                      .cached = 80,
                                      .anon = 55,
                                      .shmem = 35,
                                      .slab = 20};
constexpr MemoryFigures kIdleFigures{.total = kTotalKib,
                                     .avail = kTotalKib - 100,
                                     .cached = 0,
                                     .anon = 0,
                                     .shmem = 0,
                                     .slab = 0};

class MemSamplerTest : public testing::Test {
 protected:
  void SetUp() override {
    proc_ = std::string(::testing::TempDir()) + "proc";
    RemoveAll(proc_);
    MakeDirectory(proc_);
  }

  void Write(const std::string &name, const std::string &content) {
    WriteText(proc_ + "/" + name, content);
  }

  void Meminfo(const MemoryFigures &figures) {
    Write("meminfo",
          "MemTotal:       " + std::to_string(figures.total) +
              " kB\nMemAvailable:   " + std::to_string(figures.avail) +
              " kB\nCached:  " + std::to_string(figures.cached) +
              " kB\nAnonPages: " + std::to_string(figures.anon) +
              " kB\nShmem: " + std::to_string(figures.shmem) +
              " kB\nSlab: " + std::to_string(figures.slab) + " kB\n");
  }

  std::string proc_;
};

TEST_F(MemSamplerTest, KeepsEachExtremeOnItsOwn) {
  constexpr int64_t kFirstRamdisks = 10;
  constexpr int64_t kSecondRamdisks = 25;
  constexpr int64_t kThirdRamdisks = 15;  // less tmpfs of its own than at first
  MemPeaks peaks;
  Write("uptime", "10.00 9.00\n");
  Meminfo(kFirstFigures);
  Sample(proc_, kFirstRamdisks, &peaks);
  Write("uptime", "10.10 9.05\n");
  Meminfo(kSecondFigures);
  Sample(proc_, kSecondRamdisks, &peaks);
  Write("uptime", "10.20 9.10\n");
  Meminfo(kThirdFigures);
  Sample(proc_, kThirdRamdisks, &peaks);
  EXPECT_EQ(MemLine(peaks),
            "MEM total=1000 min_avail=600 peak_used=400 peak_cached=100 "
            "peak_anon=60 peak_shmem=40 peak_ramdisks=25 peak_shmem_other=30 "
            "peak_slab=35 dcfs_hwm=0 top=:0 samples=3 up=10.20\n");
}

TEST_F(MemSamplerTest, ReadsTheProcessesHighWaterMarks) {
  constexpr int64_t kBusyboxKib = 900;
  constexpr int64_t kDcfsKib = 800;
  constexpr int64_t kNoRamdisks = 0;
  MemPeaks peaks;
  Write("uptime", "1.00 1.00\n");
  Meminfo(kIdleFigures);
  Write("7/status", "Name:\tbusybox\nPid:\t7\nVmHWM:\t   900 kB\n");
  Write("8/status", "Name:\tdcfs\nPid:\t8\nVmHWM:\t   500 kB\n");
  Write("9/status", "Name:\tmount.dcfs\nPid:\t9\nVmHWM:\t   700 kB\n");
  Write("10/status", "Name:\tkworker/0:1\nPid:\t10\n");  // a kernel thread
  Write("11/status", "Name:\tdcfsnot\nPid:\t11\nVmHWM:\t   800 kB\n");
  Write("self/status", "Name:\tignored\nPid:\t99\nVmHWM:\t 9999 kB\n");
  Sample(proc_, 0, &peaks);
  EXPECT_EQ(peaks.dcfs_hwm, kDcfsKib);  // any name that begins dcfs, as before
  EXPECT_EQ(peaks.top_hwm, kBusyboxKib);
  EXPECT_EQ(peaks.top_name, "busybox:7");
  // A process that is gone at the next sample keeps its mark.
  Write("7/status", "");
  Sample(proc_, kNoRamdisks, &peaks);
  EXPECT_EQ(peaks.top_name, "busybox:7");
  EXPECT_EQ(peaks.samples, kTwoSamples);
}

TEST_F(MemSamplerTest, AKernelThreadIsReadAgainOnlyEveryTenthSample) {
  constexpr int kFullScanEvery = 10;
  constexpr int kSamplesBeforeFullScan = kFullScanEvery - 1;
  constexpr int64_t kBusyboxKib = 200;
  constexpr int64_t kBigKib = 900;
  MemPeaks peaks;
  Write("uptime", "1.00 1.00\n");
  Meminfo(kIdleFigures);
  Write("5/status", "Name:\tkthreadd\nPid:\t5\n");
  Write("7/status", "Name:\tbusybox\nPid:\t7\nVmHWM:\t   100 kB\n");
  Sample(proc_, 0, &peaks);
  // Pid 5 goes to a process; a process's own growth is seen at once.
  Write("5/status", "Name:\tbig\nPid:\t5\nVmHWM:\t   900 kB\n");
  Write("7/status", "Name:\tbusybox\nPid:\t7\nVmHWM:\t   200 kB\n");
  for (int i = 0; i < kSamplesBeforeFullScan; ++i) Sample(proc_, 0, &peaks);
  EXPECT_EQ(peaks.top_name, "busybox:7");
  EXPECT_EQ(peaks.top_hwm, kBusyboxKib);
  Sample(proc_, 0, &peaks);  // the eleventh: a full scan
  EXPECT_EQ(peaks.top_name, "big:5");
  EXPECT_EQ(peaks.top_hwm, kBigKib);
  EXPECT_EQ(peaks.samples, kFullScanEvery + 1);
}

TEST_F(MemSamplerTest, AZombieIsNotTakenForAKernelThread) {
  MemPeaks peaks;
  Write("uptime", "1.00 1.00\n");
  Meminfo(kIdleFigures);
  Write("5/status", "Name:\tgone\nState:\tZ (zombie)\nPid:\t5\n");
  Sample(proc_, 0, &peaks);
  // The pid goes to a process, which the very next sample reads.
  Write("5/status", "Name:\tbig\nState:\tR (running)\nVmHWM:\t 900 kB\n");
  Sample(proc_, 0, &peaks);
  EXPECT_EQ(peaks.top_name, "big:5");
}

TEST_F(MemSamplerTest, RamDisksCountOnlyAsAMountOfTheirOwn) {
  constexpr size_t kFileBytes = 8192;
  EXPECT_EQ(RamdisksKib(proc_, proc_ + "/absent"), 0);
  MakeDirectory(proc_ + "/plain");
  Write("file", std::string(kFileBytes, 'x'));  // so the file system has use
  EXPECT_EQ(RamdisksKib(proc_, proc_ + "/plain"), 0);  // on root's file system
  // A mount of its own: this directory's, seen from another file system.
  EXPECT_GT(RamdisksKib("/proc", proc_), 0);
}

// The program itself: it announces its first line once the line is there.
TEST_F(MemSamplerTest, TheProgramAnnouncesAfterItsFirstLine) {
  std::string out = proc_ + "/memstat";
  absl::StatusOr<std::pair<FileDescriptor, FileDescriptor>> pair =
      syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0);
  ASSERT_TRUE(pair.ok()) << pair.status();
  absl::StatusOr<pid_t> child = syscalls::fork();
  ASSERT_TRUE(child.ok()) << child.status();
  if (*child == 0) {
    syscalls::dup2(pair->second, STDOUT_FILENO).IgnoreError();
    std::vector<std::string> argv = {"mem_sampler", "--announce", out, "0"};
    syscalls::execv(kProgram, argv).IgnoreError();
    syscalls::_exit(kExecFailed);
  }
  // Else a child that never announces leaves the read below without an end.
  pair->second.Close().IgnoreError();
  char first[kFirstLineBytes] = {};
  absl::StatusOr<size_t> n = backing::Read(pair->first, first, sizeof(first));
  ASSERT_TRUE(n.ok()) << n.status();
  EXPECT_EQ(std::string(first, *n), "first\n");
  std::string text = ReadText(out);
  EXPECT_EQ(text.rfind("MEM total=", 0), 0u) << text;
  EXPECT_NE(text.find(" samples="), std::string::npos) << text;
  ASSERT_TRUE(syscalls::kill(*child, SIGTERM).ok());
  absl::StatusOr<pid_t> reaped = syscalls::waitpid(*child, nullptr, 0);
  ASSERT_TRUE(reaped.ok()) << reaped.status();
}

TEST_F(MemSamplerTest, AWrongCommandLineIsRefused) {
  // The second has --announce and no RAMDISKS: not a plain command line
  // whose OUT is "--announce". --once comes after --announce and each flag
  // once: any other order or repeat, or an unknown flag, leaves the count of
  // words wrong.
  std::string out = proc_ + "/o";
  for (const std::vector<std::string> &argv :
       {std::vector<std::string>{"mem_sampler"},
        std::vector<std::string>{"mem_sampler", "--announce", out},
        std::vector<std::string>{"mem_sampler", "--once", out},
        std::vector<std::string>{"mem_sampler", "--announce", "--once", out},
        std::vector<std::string>{"mem_sampler", "--once", "--announce", out,
                                 "0"},
        std::vector<std::string>{"mem_sampler", "--once", "--once", out, "0"},
        std::vector<std::string>{"mem_sampler", "--announce", "--announce", out,
                                 "0"},
        std::vector<std::string>{"mem_sampler", "--twice", out, "0"}}) {
    absl::StatusOr<ProgramRun> run =
        RunProgram(kProgram, argv, Capture::kOutput);
    ASSERT_TRUE(run.ok()) << run.status();
    EXPECT_TRUE(WIFEXITED(run->wait_status));
    EXPECT_EQ(WEXITSTATUS(run->wait_status), kUsageStatus);
    EXPECT_EQ(run->output,
              "usage: mem_sampler [--announce] [--once] OUT RAMDISKS\n");
  }
}

// --once: one sample, one line, and the program ends by itself with status 0.
TEST_F(MemSamplerTest, OnceTakesOneSampleAndReturns) {
  std::string out = proc_ + "/memstat";
  absl::StatusOr<ProgramRun> run = RunProgram(
      kProgram, std::vector<std::string>{"mem_sampler", "--once", out, "0"},
      Capture::kOutput);
  ASSERT_TRUE(run.ok()) << run.status();
  EXPECT_TRUE(WIFEXITED(run->wait_status));
  EXPECT_EQ(WEXITSTATUS(run->wait_status), 0);
  EXPECT_EQ(run->output, "");
  std::string text = ReadText(out);
  EXPECT_EQ(text.rfind("MEM total=", 0), 0u) << text;
  EXPECT_NE(text.find(" samples=1 "), std::string::npos) << text;
}

TEST_F(MemSamplerTest, OnceAfterAnnounceAnnouncesAndReturns) {
  std::string out = proc_ + "/memstat";
  absl::StatusOr<ProgramRun> run = RunProgram(
      kProgram,
      std::vector<std::string>{"mem_sampler", "--announce", "--once", out, "0"},
      Capture::kOutput);
  ASSERT_TRUE(run.ok()) << run.status();
  EXPECT_TRUE(WIFEXITED(run->wait_status));
  EXPECT_EQ(WEXITSTATUS(run->wait_status), 0);
  EXPECT_EQ(run->output, "first\n");
  EXPECT_NE(ReadText(out).find(" samples=1 "), std::string::npos);
}

// T1: each of the two names counts by itself.
TEST_F(MemSamplerTest, TheMountHelperCountsAsDcfs) {
  constexpr int64_t kHelperKib = 700;
  MemPeaks peaks;
  Write("9/status", "Name:\tmount.dcfs\nPid:\t9\nVmHWM:\t   700 kB\n");
  Write("7/status", "Name:\tbusybox\nPid:\t7\nVmHWM:\t   900 kB\n");
  Sample(proc_, 0, &peaks);
  EXPECT_EQ(peaks.dcfs_hwm, kHelperKib);
}

TEST_F(MemSamplerTest, EachLineIsANewWholeFile) {
  std::string out = proc_ + "/memstat";
  Publish(out, "first\n");
  absl::StatusOr<FileDescriptor> held =
      backing::Openat(DirFd::Cwd(), out, O_RDONLY);
  ASSERT_TRUE(held.ok()) << held.status();  // a reader that opened the first
  Publish(out, "second\n");
  absl::StatusOr<std::string> line = testonly::ReadAll(*held);
  ASSERT_TRUE(line.ok()) << line.status();
  EXPECT_EQ(*line, "first\n");  // not truncated under the reader
  EXPECT_EQ(ReadText(out), "second\n");
  EXPECT_FALSE(backing::Fstatat(DirFd::Cwd(), out + ".new").ok());
}

TEST_F(MemSamplerTest, AProcWithNothingToReadStillCounts) {
  MemPeaks peaks;
  Sample(proc_, 0, &peaks);
  EXPECT_EQ(MemLine(peaks),
            "MEM total=0 min_avail=0 peak_used=0 peak_cached=0 peak_anon=0 "
            "peak_shmem=0 peak_ramdisks=0 peak_shmem_other=0 peak_slab=0 "
            "dcfs_hwm=0 top=:0 samples=1 up=\n");
}

}  // namespace
}  // namespace dcfs::testonly
