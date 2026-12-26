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
#include <cstdio>
#include <ios>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/files.h"
#include "gtest/gtest.h"

namespace dcfs {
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
// The exit status when the announce cannot be written out
// (guest/mem_sampler_main.cc).
constexpr int kAnnounceFailedStatus = 1;
// The first line the announce prints: "first\n".
constexpr size_t kFirstLineBytes = 6;

// Creates the directory `path` unless it is there.
void MakeDirectory(const std::string &path) {
  if (!BackingFstatat(DirFd::kCwd, path).ok()) {
    ASSERT_TRUE(BackingMkdirat(DirFd::kCwd, path, kDirMode).ok()) << path;
  }
}

// Writes `content` to `path`, creating its directories.
void WriteText(const std::string &path, const std::string &content) {
  MakeDirectory(path.substr(0, path.rfind('/')));
  absl::StatusOr<FileDescriptor> fd =
      BackingOpenat(DirFd::kCwd, path, O_WRONLY | O_CREAT | O_TRUNC, kFileMode);
  ASSERT_TRUE(fd.ok()) << path << ": " << fd.status();
  ASSERT_TRUE(BackingWrite(*fd, content.data(), content.size()).ok());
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

  // The files of a process in /proc: its status (name and high-water mark;
  // a kernel thread has no VmHWM, which `kib` 0 says), the stat that holds its
  // start time, and its command line, `argv` (none: an empty one).
  void Process(int pid, const std::string &name, int64_t kib,
               const std::vector<std::string> &argv = {},
               int start_time = kFirstStartTime) {
    std::string dir = absl::StrCat(pid) + "/";
    std::string status = "Name:\t" + name + "\nPid:\t" + absl::StrCat(pid);
    status += kib == 0 ? "\nKthread:\t1\n"
                       : "\nVmHWM:\t" + absl::StrCat(kib) + " kB\n";
    Write(dir + "status", status);
    // Fields 4 to 21 are made up; the 22nd is the start time.
    std::string stat = absl::StrCat(pid) + " (" + name + ") S";
    for (int field = kFirstFieldAfterState; field < kStartTimeField; ++field) {
      stat += " 0";
    }
    Write(dir + "stat", stat + " " + absl::StrCat(start_time) + " 0\n");
    std::string cmdline;
    for (const std::string &arg : argv) cmdline += arg + '\0';
    Write(dir + "cmdline", cmdline);
  }

  // Makes process `pid` hold `target` open, as one more descriptor of its.
  void HoldsFile(int pid, const std::string &target) {
    std::string fds = proc_ + "/" + absl::StrCat(pid) + "/fd";
    MakeDirectory(fds);
    ASSERT_TRUE(BackingSymlinkat(target, DirFd::kCwd,
                                 fds + "/" + absl::StrCat(next_fd_++))
                    .ok());
  }

  void ExpectsAnAnnouncedFirstLine(const std::vector<std::string> &flags);

  void Meminfo(const MemoryFigures &figures) {
    Write("meminfo", "MemTotal:       " + absl::StrCat(figures.total) +
                         " kB\nMemAvailable:   " + absl::StrCat(figures.avail) +
                         " kB\nCached:  " + absl::StrCat(figures.cached) +
                         " kB\nAnonPages: " + absl::StrCat(figures.anon) +
                         " kB\nShmem: " + absl::StrCat(figures.shmem) +
                         " kB\nSlab: " + absl::StrCat(figures.slab) + " kB\n");
  }

  std::string proc_;
  static constexpr int kFirstStartTime = 100;
  static constexpr int kFirstFieldAfterState = 4;
  static constexpr int kStartTimeField = 22;
  int next_fd_ = 3;  // the first after stdin, stdout and stderr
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
  constexpr int64_t kRawServerKib = 895;
  constexpr int64_t kShellKib = 890;
  constexpr int64_t kNamedDcfsKib = 880;
  constexpr int64_t kLoaderKib = 850;
  constexpr int64_t kHelperKib = 700;
  constexpr int kBusyboxPid = 7;
  constexpr int kNamedDcfsPid = 8;
  constexpr int kLoaderPid = 9;
  constexpr int kKernelThreadPid = 10;
  constexpr int kRawServerPid = 11;
  constexpr int kHelperPid = 12;
  constexpr int kShellPid = 13;
  constexpr int64_t kKernelKib = 0;  // a kernel thread has no VmHWM
  constexpr int64_t kNoRamdisks = 0;
  MemPeaks peaks;
  Write("uptime", "1.00 1.00\n");
  Meminfo(kIdleFigures);
  Process(kBusyboxPid, "busybox", kBusyboxKib, {"busybox"});
  // A process named for dcfs that holds no FUSE connection is not the daemon.
  Process(kNamedDcfsPid, "dcfs", kNamedDcfsKib, {"/usr/local/bin/dcfs"});
  // A sanitizer build's daemon runs through the loader, and in a chroot (the
  // xfstests guests') its /dev/fuse is /newroot/dev/fuse: the highest of the
  // daemons here, so that only it can show the chroot's path counts.
  Process(kLoaderPid, "ld-linux-x86-64", kLoaderKib,
          {"/opt/dcfs-libs/ld-linux-x86-64.so.2", "--library-path",
           "/opt/dcfs-libs", "/usr/local/bin/dcfs.real", "/src", "/mnt"});
  HoldsFile(kLoaderPid, "/newroot/dev/fuse");
  // A mount helper's daemon, among other descriptors.
  Process(kHelperPid, "mount.fuse.dcfs", kHelperKib,
          {"/sbin/mount.fuse.dcfs", "/dev/vdb", "/mnt"});
  HoldsFile(kHelperPid, "/tmp/other");
  HoldsFile(kHelperPid, "/dev/fuse");
  // A test that serves FUSE itself (kernel_facts' raw_fuse.h) holds /dev/fuse
  // and is not dcfs, though one of its arguments names it.
  Process(kRawServerPid, "kernel_facts_fu", kRawServerKib,
          {"/bin/kernel_facts_fuse_requests_test", "/usr/local/bin/dcfs"});
  HoldsFile(kRawServerPid, "/dev/fuse");
  // Another file under /dev, and one that only begins like the device's.
  Process(kShellPid, "sh", kShellKib, {"dcfs"});
  HoldsFile(kShellPid, "/dev/null");
  HoldsFile(kShellPid, "/dev/fuse.log");
  // A kernel thread, as the kernel marks one.
  Process(kKernelThreadPid, "kworker/0:1", kKernelKib);
  // This process's own entry.
  Write("self/status", "Name:\tignored\nPid:\t99\nVmHWM:\t 9999 kB\n");
  Sample(proc_, 0, &peaks);
  EXPECT_EQ(peaks.dcfs_hwm, kLoaderKib);
  EXPECT_EQ(peaks.top_hwm, kBusyboxKib);
  EXPECT_EQ(peaks.top_name, "busybox:7");
  // A process that is gone at the next sample keeps its mark.
  Write("7/status", "");
  Sample(proc_, kNoRamdisks, &peaks);
  EXPECT_EQ(peaks.top_name, "busybox:7");
  EXPECT_EQ(peaks.samples, kTwoSamples);
}

// dcfs closes its /dev/fuse descriptor (dup2 of /dev/null, AbortConnection)
// before it shuts down, and the shutdown is where it may grow.
TEST_F(MemSamplerTest, ADaemonIsCountedAfterItClosesItsFuseDescriptor) {
  constexpr int kDaemonPid = 5;
  constexpr int64_t kServingKib = 500;
  constexpr int64_t kShuttingDownKib = 900;
  MemPeaks peaks;
  Write("uptime", "1.00 1.00\n");
  Meminfo(kIdleFigures);
  Process(kDaemonPid, "dcfs", kServingKib, {"dcfs", "/src", "/mnt"});
  HoldsFile(kDaemonPid, "/dev/fuse");
  Sample(proc_, 0, &peaks);
  EXPECT_EQ(peaks.dcfs_hwm, kServingKib);
  RemoveAll(proc_ + "/5/fd");
  Process(kDaemonPid, "dcfs", kShuttingDownKib, {"dcfs", "/src", "/mnt"});
  Sample(proc_, 0, &peaks);
  EXPECT_EQ(peaks.dcfs_hwm, kShuttingDownKib);
}

// The daemon's pid goes to another process once it has exited.
TEST_F(MemSamplerTest, ARecycledPidIsNotTheDaemon) {
  constexpr int kPid = 5;
  constexpr int64_t kDaemonKib = 500;
  constexpr int64_t kOtherKib = 900;
  constexpr int kLaterStartTime = 200;
  MemPeaks peaks;
  Write("uptime", "1.00 1.00\n");
  Meminfo(kIdleFigures);
  Process(kPid, "dcfs", kDaemonKib, {"dcfs"});
  HoldsFile(kPid, "/dev/fuse");
  Sample(proc_, 0, &peaks);
  RemoveAll(proc_ + "/5/fd");
  Process(kPid, "bigger", kOtherKib, {"bigger"}, kLaterStartTime);
  Sample(proc_, 0, &peaks);
  EXPECT_EQ(peaks.dcfs_hwm, kDaemonKib);
  EXPECT_EQ(peaks.top_hwm, kOtherKib);
}

TEST_F(MemSamplerTest, AKernelThreadIsReadAgainOnlyEveryTenthSample) {
  constexpr int kFullScanEvery = 10;
  constexpr int kSamplesBeforeFullScan = kFullScanEvery - 1;
  constexpr int64_t kBusyboxKib = 200;
  constexpr int64_t kBigKib = 900;
  MemPeaks peaks;
  Write("uptime", "1.00 1.00\n");
  Meminfo(kIdleFigures);
  Write("5/status", "Name:\tkthreadd\nPid:\t5\nKthread:\t1\n");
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

// A process on its way out has given up its memory, so its status has no
// VmHWM, and is no zombie yet: only the kernel's own mark, Kthread, tells it
// from a kernel thread. Taken for one, its pid would go unread for nine
// samples after another process got it.
TEST_F(MemSamplerTest, AnExitingProcessIsNotTakenForAKernelThread) {
  MemPeaks peaks;
  Write("uptime", "1.00 1.00\n");
  Meminfo(kIdleFigures);
  Write("5/status", "Name:\tgoing\nState:\tR (running)\nKthread:\t0\n");
  Sample(proc_, 0, &peaks);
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

// The program itself, run with `flags`: it announces its first line once the
// line is there.
void MemSamplerTest::ExpectsAnAnnouncedFirstLine(
    const std::vector<std::string> &flags) {
  std::string out = proc_ + "/memstat";
  absl::StatusOr<std::pair<FileDescriptor, FileDescriptor>> pair =
      syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0);
  ASSERT_TRUE(pair.ok()) << pair.status();
  absl::StatusOr<pid_t> child = syscalls::fork();
  ASSERT_TRUE(child.ok()) << child.status();
  if (*child == 0) {
    syscalls::dup2(pair->second, STDOUT_FILENO).IgnoreError();
    std::vector<std::string> argv = {"mem_sampler"};
    argv.insert(argv.end(), flags.begin(), flags.end());
    argv.emplace_back(out);
    argv.emplace_back("0");
    syscalls::execv(kProgram, argv).IgnoreError();
    syscalls::_exit(kExecFailed);
  }
  // Else a child that never announces leaves the read below without an end.
  pair->second.Close().IgnoreError();
  char first[kFirstLineBytes] = {};
  absl::StatusOr<size_t> n = BackingRead(pair->first, first, sizeof(first));
  ASSERT_TRUE(n.ok()) << n.status();
  EXPECT_EQ(std::string(first, *n), "first\n");
  std::string text = ReadText(out);
  EXPECT_EQ(text.rfind("MEM total=", 0), 0u) << text;
  EXPECT_NE(text.find(" samples="), std::string::npos) << text;
  ASSERT_TRUE(syscalls::kill(*child, SIGTERM).ok());
  absl::StatusOr<pid_t> reaped = syscalls::waitpid(*child, nullptr, 0);
  ASSERT_TRUE(reaped.ok()) << reaped.status();
}

TEST_F(MemSamplerTest, TheProgramAnnouncesAfterItsFirstLine) {
  ExpectsAnAnnouncedFirstLine({"--announce"});
}

TEST_F(MemSamplerTest, AWrongCommandLineIsRefused) {
  // The second has --announce and no RAMDISKS: not a plain command line
  // whose OUT is "--announce". --slow comes after --announce and each flag
  // once: any other order or repeat, or an unknown flag (--once is gone),
  // leaves the count of words wrong.
  std::string out = proc_ + "/o";
  for (const std::vector<std::string> &argv :
       {std::vector<std::string>{"mem_sampler"},
        std::vector<std::string>{"mem_sampler", "--announce", out},
        std::vector<std::string>{"mem_sampler", "--slow", out},
        std::vector<std::string>{"mem_sampler", "--slow", "--announce", out,
                                 "0"},
        std::vector<std::string>{"mem_sampler", "--slow", "--slow", out, "0"},
        std::vector<std::string>{"mem_sampler", "--announce", "--announce", out,
                                 "0"},
        std::vector<std::string>{"mem_sampler", "--once", out, "0"},
        std::vector<std::string>{"mem_sampler", "--announce", "--once", out,
                                 "0"},
        std::vector<std::string>{"mem_sampler", "--twice", out, "0"}}) {
    absl::StatusOr<ProgramRun> run =
        RunProgram(kProgram, argv, Capture::kOutput);
    ASSERT_TRUE(run.ok()) << run.status();
    EXPECT_TRUE(WIFEXITED(run->wait_status));
    EXPECT_EQ(WEXITSTATUS(run->wait_status), kUsageStatus);
    EXPECT_EQ(run->output,
              "usage: mem_sampler [--announce] [--slow] OUT RAMDISKS\n");
  }
}

#if __has_feature(address_sanitizer)
// The sampler's allocator must not keep what the sampler frees (the
// quarantine would grow its RSS by 256 MiB over a few minutes and make the
// guest it samples reclaim memory: guest/mem_sampler_main.cc). ASan prints
// the value of each of its flags when asked for help.
TEST_F(MemSamplerTest, UnderAsanTheSamplerKeepsNoQuarantine) {
  const std::vector<std::pair<std::string, std::string>> environment = {
      {"ASAN_OPTIONS", "help=1"}};
  const std::vector<std::string> argv = {"mem_sampler"};
  absl::StatusOr<ProgramRun> run = RunProgram(kProgram, argv, Capture::kOutput,
                                              {.environment = environment});
  ASSERT_TRUE(run.ok()) << run.status();
  constexpr std::string_view kFlag = "\n\tquarantine_size_mb\n";
  constexpr std::string_view kValue = "(Current Value: ";
  size_t flag = run->output.find(kFlag);
  ASSERT_NE(flag, std::string::npos) << run->output;
  size_t value = run->output.find(kValue, flag);
  ASSERT_NE(value, std::string::npos) << run->output;
  EXPECT_EQ(run->output.compare(value + kValue.size(), 2, "0)"), 0)
      << run->output;
}
#endif

// --slow is for a guest whose clock jumps when it idles (UML with time
// travel): a sample a guest second, not ten, so that it wakes the guest no
// more than its own timer does. It follows --announce. The period the
// program sleeps is the one ParseFlags gives, which main uses.
TEST_F(MemSamplerTest, SlowIsOneSampleASecond) {
  EXPECT_EQ(ParseFlags({"mem_sampler", "OUT", "0"}).period,
            absl::Milliseconds(100));
  EXPECT_EQ(ParseFlags({"mem_sampler", "--slow", "OUT", "0"}).period,
            absl::Seconds(1));
  EXPECT_FALSE(ParseFlags({"mem_sampler", "OUT", "0"}).slow);
  EXPECT_TRUE(ParseFlags({"mem_sampler", "--slow", "OUT", "0"}).slow);
  SamplerFlags both =
      ParseFlags({"mem_sampler", "--announce", "--slow", "OUT", "0"});
  EXPECT_TRUE(both.announce);
  EXPECT_TRUE(both.slow);
  EXPECT_EQ(both.period, absl::Seconds(1));
  EXPECT_EQ(both.count, 2);
  ExpectsAnAnnouncedFirstLine({"--announce", "--slow"});
}

// A guest declares that its sampler never mounts fusectl on its kernel
// command line (qemu_cc_test's no_sampler_fusectl); the default is that it
// does, whatever else the line says.
TEST_F(MemSamplerTest, TheDeclarationOfNoFusectlIsOneWordOfTheCommandLine) {
  EXPECT_TRUE(SamplerMountsFusectl(""));
  EXPECT_TRUE(SamplerMountsFusectl("console=ttyS0 dcfs_test=x\n"));
  EXPECT_FALSE(
      SamplerMountsFusectl("console=ttyS0 dcfs_no_sampler_fusectl=1\n"));
  EXPECT_TRUE(SamplerMountsFusectl("xdcfs_no_sampler_fusectl=1"));
  EXPECT_TRUE(SamplerMountsFusectl("dcfs_no_sampler_fusectl=0"));
}

TEST_F(MemSamplerTest, EachLineIsANewWholeFile) {
  std::string out = proc_ + "/memstat";
  Publish(out, "first\n");
  absl::StatusOr<FileDescriptor> held =
      BackingOpenat(DirFd::kCwd, out, O_RDONLY);
  ASSERT_TRUE(held.ok()) << held.status();  // a reader that opened the first
  Publish(out, "second\n");
  absl::StatusOr<std::string> line = ReadAllFromBacking(*held);
  ASSERT_TRUE(line.ok()) << line.status();
  EXPECT_EQ(*line, "first\n");  // not truncated under the reader
  EXPECT_EQ(ReadText(out), "second\n");
  EXPECT_FALSE(BackingFstatat(DirFd::kCwd, out + ".new").ok());
}

// The tests' made-up counts of a guest at one minute and at the next.
constexpr int64_t kSwitches = 5000;
constexpr int64_t kForks = 40;
constexpr int64_t kVdaRequests = 14;  // 10 reads and 4 writes
constexpr int64_t kVdbRequests = 3;   // 1 read and 2 writes
constexpr int64_t kLaterSwitches = 9000;
constexpr int64_t kLaterForks = 41;
constexpr int64_t kLaterVdaRequests = 314;

TEST_F(MemSamplerTest, ActivityIsTheKernelsCountsOfSwitchesForksAndRequests) {
  Write("stat", "cpu  1 2 3\nctxt 5000\nbtime 7\nprocesses 40\n");
  Write("diskstats",
        " 254 0 vda 10 0 80 5 4 0 32 9 0 1 2\n"
        " 254 16 vdb 1 0 8 1 2 0 16 1 0 0 0\n");
  Activity activity = ReadActivity(proc_);
  EXPECT_EQ(activity.switches, kSwitches);
  EXPECT_EQ(activity.forks, kForks);
  EXPECT_EQ(activity.requests, (absl::btree_map<std::string, int64_t>{
                                   {"vda", kVdaRequests},
                                   {"vdb", kVdbRequests},
                               }));
}

TEST_F(MemSamplerTest, ActivityOfAProcWithNoCountsIsNothing) {
  Activity activity = ReadActivity(proc_ + "/absent");
  EXPECT_EQ(activity.switches, 0);
  EXPECT_EQ(activity.forks, 0);
  EXPECT_TRUE(activity.requests.empty());
}

TEST_F(MemSamplerTest, TheActivityLineSaysWhatWasDoneSinceTheLastOne) {
  Activity before{.switches = kSwitches,
                  .forks = kForks,
                  .requests = {{"vda", kVdaRequests}}};
  Activity working{.switches = kLaterSwitches,
                   .forks = kLaterForks,
                   .requests = {{"vda", kLaterVdaRequests}}};
  EXPECT_EQ(ActivityLine("120.50", before, working),
            "ACTIVITY up=120.50 switches=+4000 forks=+1 "
            "disk_requests=+300\n");
  // A guest that has stopped: the same counts a minute later.
  EXPECT_EQ(ActivityLine("180.50", working, working),
            "ACTIVITY up=180.50 switches=+0 forks=+0 disk_requests=+0\n");
}

// A loop device detached between two lines takes its count away, and one
// attached brings a new count: neither makes the sum negative or hides what
// the other devices did.
TEST_F(MemSamplerTest, ADeviceThatWentOrCameDoesNotSpoilTheRequests) {
  Activity first{
      .requests = {{"loop0", kLaterVdaRequests}, {"vda", kVdaRequests}}};
  Activity second{
      .requests = {{"loop1", kVdbRequests}, {"vda", kLaterVdaRequests}}};
  // vda did 300, loop1 all of its 3; loop0 is gone and counts nothing.
  EXPECT_EQ(ActivityLine("60.00", first, second),
            "ACTIVITY up=60.00 switches=+0 forks=+0 disk_requests=+303\n");
  // A device of an old name that starts again from a lower count.
  Activity third{.requests = {{"vda", kVdbRequests}}};
  EXPECT_EQ(ActivityLine("120.00", second, third),
            "ACTIVITY up=120.00 switches=+0 forks=+0 disk_requests=+3\n");
}

TEST_F(MemSamplerTest, AProcWithNothingToReadStillCounts) {
  MemPeaks peaks;
  Sample(proc_, 0, &peaks);
  EXPECT_EQ(MemLine(peaks),
            "MEM total=0 min_avail=0 peak_used=0 peak_cached=0 peak_anon=0 "
            "peak_shmem=0 peak_ramdisks=0 peak_shmem_other=0 peak_slab=0 "
            "dcfs_hwm=0 top=:0 samples=1 up=\n");
}

// The sums are of the work as first written (2026-12-13): a change of the
// work makes the CALIBRATION lines of before and after incomparable.
TEST_F(MemSamplerTest, TheCalibrationWorkIsFixed) {
  constexpr int64_t kFew = 1000;
  constexpr uint64_t kOneSum = 8748534153485358512ull;
  constexpr uint64_t kFewSum = 11534028166708412193ull;
  EXPECT_EQ(CalibrationWork(0), 0u);
  EXPECT_EQ(CalibrationWork(1), kOneSum);
  EXPECT_EQ(CalibrationWork(kFew), kFewSum);
}

TEST_F(MemSamplerTest, TheCalibrationLineSaysRoundsAndCpuTime) {
  constexpr int64_t kRounds = 40000000;
  constexpr int64_t kMicros = 123456;
  EXPECT_EQ(CalibrationLine(kRounds, kMicros),
            "CALIBRATION iterations=40000000 cpu_us=123456\n");
}

TEST_F(MemSamplerTest, RunningTheCalibrationGivesItsLine) {
  constexpr int64_t kFew = 1000;
  std::string line = RunCalibration(kFew);
  EXPECT_EQ(line.rfind("CALIBRATION iterations=1000 cpu_us=", 0), 0u) << line;
  EXPECT_EQ(line.back(), '\n');
}

TEST_F(MemSamplerTest, TheAnnounceIsWrittenBeforeTheCalibration) {
  std::ostringstream both;
  EXPECT_TRUE(ReportFirstLine(/*announce=*/true,
                              /*iterations=*/3, both, both));
  EXPECT_EQ(both.str().rfind("first\nCALIBRATION iterations=3 cpu_us=", 0), 0u);
}

TEST_F(MemSamplerTest, WithoutAnAnnounceTheCalibrationIsAllThatIsWritten) {
  std::ostringstream both;
  EXPECT_TRUE(ReportFirstLine(/*announce=*/false,
                              /*iterations=*/3, both, both));
  EXPECT_EQ(both.str().rfind("CALIBRATION iterations=3 cpu_us=", 0), 0u);
}

TEST_F(MemSamplerTest, AnAnnounceThatCannotBeWrittenIsReported) {
  std::ostringstream closed;
  closed.setstate(std::ios::badbit);
  std::ostringstream err;
  EXPECT_FALSE(ReportFirstLine(/*announce=*/true,
                               /*iterations=*/3, closed, err));
  EXPECT_EQ(err.str(), "");
}

// /dev/full takes no byte: the announce goes into stdout's buffer and its
// flush fails, as on a pipe whose reader has gone. (That the flush happens at
// all is TheProgramAnnouncesAfterItsFirstLine's.) A program that went on
// sampling would leave the wait below without an end.
TEST_F(MemSamplerTest, AnAnnounceThatCannotBeFlushedEndsTheProgram) {
  std::string out = proc_ + "/memstat";
  absl::StatusOr<FileDescriptor> full =
      BackingOpenat(DirFd::kCwd, "/dev/full", O_WRONLY);
  ASSERT_TRUE(full.ok()) << full.status();
  absl::StatusOr<pid_t> child = syscalls::fork();
  ASSERT_TRUE(child.ok()) << child.status();
  if (*child == 0) {
    syscalls::dup2(*full, STDOUT_FILENO).IgnoreError();
    std::vector<std::string> argv = {"mem_sampler", "--announce", out, "0"};
    syscalls::execv(kProgram, argv).IgnoreError();
    syscalls::_exit(kExecFailed);
  }
  int status = 0;
  absl::StatusOr<pid_t> reaped = syscalls::waitpid(*child, &status, 0);
  ASSERT_TRUE(reaped.ok()) << reaped.status();
  EXPECT_TRUE(WIFEXITED(status));
  EXPECT_EQ(WEXITSTATUS(status), kAnnounceFailedStatus);
}

}  // namespace
}  // namespace dcfs
