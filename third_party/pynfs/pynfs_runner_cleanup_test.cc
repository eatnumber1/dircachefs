// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Run the unchanged runner entry point with link-time syscall/command fakes
// (docs/rules/style/fakes-not-mocks.md). FakeGuest owns only test state; no
// daemon or mount is created on the host or left behind by a failing case.
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdarg>
#include <cstddef>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/cleanup/cleanup.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/log/check.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/wrapper_calls.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::Contains;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;

struct Child {
  bool signaled = false;
  bool reaped = false;
};

struct FakeGuest {
  absl::btree_map<std::string, int> faults;
  absl::btree_map<std::string, int> calls;
  absl::btree_map<std::string, std::string> mounts;
  absl::btree_map<std::string, bool> exports;
  absl::btree_map<pid_t, Child> children;
  absl::btree_map<int, pid_t> pidfds;
  // The wait status a child ends with (0, a clean exit, when absent), and the
  // children that already ended before anything signalled them.
  absl::btree_map<pid_t, int> wait_statuses;
  absl::btree_set<pid_t> exited_early;
  // The text of a file the runner reads under /tmp/pynfs (empty when absent).
  absl::btree_map<std::string, std::string> files;
  // Every command and testserver.py run, and every fork, in order.
  std::vector<std::string> trace;
  // What the guest's files and testserver.py give. The runner's inputs:
  // baseline.txt, the checked-in test list and the kernel command line.
  std::string baseline = "# no exceptions\n";
  std::string test_list = "LOCK1\n";
  std::string cmdline;
  // The codes each suite ("40", "41") knows.
  absl::btree_map<std::string, std::string> codes = {{"40", "LOCK1\nLOCK2\n"},
                                                     {"41", "LOCK1\nLOCK2\n"}};
  // By results file ("/tmp/pynfs/<phase>-<suite>.pickle"): the results
  // reader's lines, and how testserver.py and the reader ended.
  absl::btree_map<std::string, std::string> results;
  absl::btree_map<std::string, int> testserver_statuses;
  // The command line of every testserver.py run.
  std::vector<std::vector<std::string>> testserver_argvs;
  absl::btree_map<std::string, int> reader_statuses;

  static std::string Pickle(std::string_view phase, std::string_view suite) {
    return absl::StrCat("/tmp/pynfs/", phase, "-", suite, ".pickle");
  }
  // The results both suites' runs give on one export.
  void SetResults(std::string_view phase, std::string_view suite,
                  std::string text) {
    results[Pickle(phase, suite)] = std::move(text);
  }
  int forks = 0;
  int mount_reads = 0;
  bool threads = false;
  bool dcfs_mounts = true;
  bool wrong_backing = false;

  int Call(const std::string &action) {
    ++calls[action];
    auto fault = faults.find(action);
    return fault == faults.end() ? 0 : fault->second;
  }

  absl::Status Status(const std::string &action) {
    int error = Call(action);
    return error == 0 ? absl::OkStatus() : ErrnoToStatus(error, action);
  }
};

FakeGuest *absl_nullable guest = nullptr;

std::string Basename(std::string_view path) {
  return std::string(path.substr(path.rfind('/') + 1));
}

int TextFile(std::string_view text) {
  int fd = ::memfd_create("pynfs-fixture", 0);
  if (fd < 0) return fd;
  if (::write(fd, text.data(), text.size()) !=
          static_cast<ssize_t>(text.size()) ||
      ::lseek(fd, 0, SEEK_SET) < 0) {
    ::close(fd);
    return -1;
  }
  return fd;
}

int FixtureFile(std::string_view path) {
  if (path == "/opt/pynfs/baseline.txt") return TextFile(guest->baseline);
  if (path == "/opt/pynfs/locking_tests.txt") {
    return TextFile(guest->test_list);
  }
  if (path == "/proc/cmdline") return TextFile(guest->cmdline);
  if (path == "/proc/mounts") {
    int error = guest->Call(absl::StrCat("mounts#", ++guest->mount_reads));
    if (error != 0) {
      errno = error;
      return -1;
    }
    std::string text;
    for (const auto &[mount, device] : guest->mounts) {
      absl::StrAppend(
          &text,
          guest->wrong_backing && mount == "/src" ? "/dev/wrong" : device, " ",
          mount, " fake rw 0 0\n");
    }
    return TextFile(text);
  }
  // Daemon output is irrelevant to the resource contract; empty regular
  // files also let the runner dump its logs on an error.
  if (absl::StartsWith(path, "/tmp/pynfs/")) {
    auto file = guest->files.find(std::string(path));
    return TextFile(file == guest->files.end() ? "" : file->second);
  }
  errno = ENOENT;
  return -1;
}

}  // namespace

// External linkage and asm names are required by ld --wrap, as in
// dcfs/testonly/recover_dirty_fails_once.cc:WrapRecoverDirty. The ABI names
// match bedrock/subprocess.h:RunProgram and testonly/process.h:RunCommand.
// NOLINTBEGIN(misc-use-internal-linkage)
absl::StatusOr<ProgramRun>
WrapRunProgram(std::string_view path, std::span<const std::string> argv, Capture capture, const ProgramSetting &setting) asm(
    "__wrap__ZN7bedrock10RunProgramENSt3__117basic_string_viewIcNS0_11ch"
    "ar_traitsIcE"
    "EEENS0_4spanIKNS0_12basic_stringIcS3_N"
    "S0_9allocatorIcEEEELm18446744073709551615"
    "EEENS_7CaptureERKNS_14ProgramSettingE");
absl::Status WrapRunCommand(const std::vector<std::string> &argv) asm(
    "__wrap__ZN7bedrock10RunCommandERKNSt3__16vectorINS0_12bas"
    "ic_stringIcN"
    "S0_11char_traitsIcEENS0_9allocatorIcEEEENS5_IS7_EEEE");
absl::StatusOr<FileDescriptor> WrapPidfdOpen(pid_t pid) asm(
    "__wrap__ZN7bedrock8syscalls10pidfd_openEi");
absl::Status WrapPidfdSignal(const FileDescriptor &fd, int signal) asm(
    "__wrap__ZN7bedrock8syscalls17pidfd_send_signalERKNS_14FileDescriptorEi");
// NOLINTEND(misc-use-internal-linkage)

absl::StatusOr<ProgramRun> WrapRunProgram(std::string_view,
                                          std::span<const std::string> argv,
                                          Capture,
                                          const ProgramSetting &setting) {
  [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "_ZN7bedrock10RunProgramENSt3__117basic_string_viewIcNS0_11ch"
          "ar_traitsIcE"
          "EEENS0_4spanIKNS0_12basic_stringIcS3_N"
          "S0_9allocatorIcEEEELm18446744073709551615"
          "EEENS_7CaptureERKNS_14ProgramSettingE"){WrapperScope::kScenario, ""};
  calls.Fired();
  const std::string &script = argv[2];
  if (absl::StrContains(script, "import xdrgen")) {
    RETURN_IF_ERROR(guest->Status("generate"));
    return ProgramRun{};
  }
  if (absl::StrContains(script, "import runpy")) {
    RETURN_IF_ERROR(guest->Status("vocabulary"));
    // --showflags's flags are not codes: the fake has none.
    if (argv[3] == "--showflags") return ProgramRun{};
    return ProgramRun{
        .output = guest->codes.at(
            absl::EndsWith(setting.directory, "nfs4.0") ? "40" : "41")};
  }
  if (absl::StrContains(script, "import pickle")) {
    RETURN_IF_ERROR(guest->Status("results"));
    const std::string &pickle = argv[4];
    auto status = guest->reader_statuses.find(pickle);
    if (status != guest->reader_statuses.end()) {
      return ProgramRun{.wait_status = status->second, .output = ""};
    }
    auto text = guest->results.find(pickle);
    return ProgramRun{.output = text == guest->results.end()
                                    ? "LOCK1\tPASS\t0\t\n"
                                    : text->second};
  }
  // testserver.py, whose result is read separately: the trace names its
  // output file, which carries the phase and the suite. Like the real one it
  // exits 2 when it is given no test (the request is the last arguments).
  std::string pickle;
  for (const std::string &arg : argv) {
    if (absl::StartsWith(arg, "--outfile=")) pickle = arg.substr(10);
  }
  guest->trace.push_back(absl::StrCat("testserver ", pickle));
  guest->testserver_argvs.emplace_back(argv.begin(), argv.end());
  auto status = guest->testserver_statuses.find(pickle);
  if (status != guest->testserver_statuses.end()) {
    return ProgramRun{.wait_status = status->second, .output = ""};
  }
  if (absl::StartsWith(argv.back(), "--")) {
    return ProgramRun{.wait_status = 2 << 8, .output = ""};
  }
  return ProgramRun{};
}

absl::Status WrapRunCommand(const std::vector<std::string> &argv) {
  [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "_ZN7bedrock10RunCommandERKNSt3__16vectorINS0_12bas"
          "ic_stringIcN"
          "S0_11char_traitsIcEENS0_9allocatorIcEEEENS5_IS7_EEEE"){
          WrapperScope::kScenario, ""};
  calls.Fired();
  const std::string tool = Basename(argv[0]);
  const std::string action =
      absl::StrCat(tool, " ", absl::StrJoin(std::span(argv).subspan(1), " "));
  // Model partial nfsd startup even when its command reports failure.
  if (tool == "rpc.nfsd" && argv[1] != "0") guest->threads = true;
  if (tool == "testutil" && guest->dcfs_mounts) {
    guest->mounts["/mnt"] = "dcfs";
  }
  guest->trace.push_back(action);
  RETURN_IF_ERROR(guest->Status(action));
  if (tool == "mount") {
    guest->mounts[argv.back()] = argv[argv.size() - 2];
  } else if (tool == "umount") {
    guest->mounts.erase(argv.back());
  } else if (tool == "rpc.nfsd") {
    guest->threads = argv[1] != "0";
  } else if (tool == "exportfs") {
    if (argv[1] == "-o") guest->exports[argv.back()] = true;
    if (argv[1] == "-u") guest->exports.erase(argv.back());
    if (argv[1] == "-ua") guest->exports.clear();
  }
  return absl::OkStatus();
}

absl::StatusOr<FileDescriptor> WrapPidfdOpen(pid_t pid) {
  [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "_ZN7bedrock8syscalls10pidfd_openEi"){WrapperScope::kScenario, ""};
  calls.Fired();
  RETURN_IF_ERROR(guest->Status(absl::StrCat("pidfd#", pid)));
  ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::open("/dev/null", O_RDWR));
  guest->pidfds[DescriptorNumber(fd)] = pid;
  return fd;
}

absl::Status WrapPidfdSignal(const FileDescriptor &fd, int) {
  [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "_ZN7bedrock8syscalls17pidfd_send_signalERKNS_14FileDescriptorEi"){
          WrapperScope::kScenario, ""};
  calls.Fired();
  pid_t pid = guest->pidfds.at(DescriptorNumber(fd));
  RETURN_IF_ERROR(guest->Status(absl::StrCat("signal#", pid)));
  guest->children.at(pid).signaled = true;
  // SIGTERM leaves any dcfs mount in place; StopDcfs must force its unmount.
  return absl::OkStatus();
}

}  // namespace dcfs

extern "C" {
int __real_main(int argc, char **argv);
int __real_open64(const char *path, int flags, ...);
int __real_openat64(int dirfd, const char *path, int flags, ...);
int __real_stat64(const char *path, struct stat *st);
int __real_mkdir(const char *path, mode_t mode);
int __real_rmdir(const char *path);
pid_t __real_fork();
pid_t __real_waitpid(pid_t pid, int *status, int options);
int __real_kill(pid_t pid, int signal);
int __wrap_open64(const char *path, int flags, ...);
int __wrap_openat64(int dirfd, const char *path, int flags, ...);
int __wrap_stat64(const char *path, struct stat *st);
int __wrap_mkdir(const char *path, mode_t mode);
int __wrap_rmdir(const char *path);
pid_t __wrap_fork();
pid_t __wrap_waitpid(pid_t pid, int *status, int options);
int __wrap_kill(pid_t pid, int signal);
int __wrap_main(int argc, char **argv);

int __wrap_open64(const char *path, int flags, ...) {
  mode_t mode = 0;
  if ((flags & O_CREAT) != 0) {
    va_list args;
    va_start(args, flags);
    mode = va_arg(args, mode_t);
    va_end(args);
  }
  if (dcfs::guest != nullptr && std::string_view(path) != "/dev/null") {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "open64"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    return dcfs::FixtureFile(path);
  }
  return __real_open64(path, flags, mode);
}

int __wrap_openat64(int dirfd, const char *path, int flags, ...) {
  mode_t mode = 0;
  if ((flags & O_CREAT) != 0) {
    va_list args;
    va_start(args, flags);
    mode = va_arg(args, mode_t);
    va_end(args);
  }
  if (dcfs::guest != nullptr) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "openat64"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    return dcfs::FixtureFile(path);
  }
  return __real_openat64(dirfd, path, flags, mode);
}

int __wrap_stat64(const char *path, struct stat *st) {
  if (dcfs::guest == nullptr) return __real_stat64(path, st);
  [[gnu::section("dcfs_wrappers"),
    gnu::used]] static constinit dcfs::WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "stat64"){dcfs::WrapperScope::kScenario, ""};
  calls.Fired();
  *st = {};
  st->st_mode = S_IFREG | 0755;
  return 0;
}

int __wrap_mkdir(const char *path, mode_t mode) {
  if (dcfs::guest == nullptr) return __real_mkdir(path, mode);
  [[gnu::section("dcfs_wrappers"),
    gnu::used]] static constinit dcfs::WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "mkdir"){dcfs::WrapperScope::kScenario, ""};
  calls.Fired();
  int error = dcfs::guest->Call(absl::StrCat("mkdir ", path));
  if (error == 0) return 0;
  errno = error;
  return -1;
}

int __wrap_rmdir(const char *path) {
  if (dcfs::guest == nullptr) return __real_rmdir(path);
  [[gnu::section("dcfs_wrappers"),
    gnu::used]] static constinit dcfs::WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "rmdir"){dcfs::WrapperScope::kScenario, ""};
  calls.Fired();
  int error = dcfs::guest->Call(absl::StrCat("rmdir ", path));
  if (error == 0) return 0;
  errno = error;
  return -1;
}

pid_t __wrap_fork() {
  if (dcfs::guest == nullptr) return __real_fork();
  [[gnu::section("dcfs_wrappers"),
    gnu::used]] static constinit dcfs::WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "fork"){dcfs::WrapperScope::kScenario, ""};
  calls.Fired();
  auto &g = *dcfs::guest;
  const pid_t pid = ++g.forks;
  int error = g.Call(absl::StrCat("fork#", pid));
  if (error != 0) {
    errno = error;
    return -1;
  }
  g.children[pid] = {};
  g.trace.push_back(absl::StrCat("fork#", pid));
  return pid;
}

pid_t __wrap_waitpid(pid_t pid, int *status, int options) {
  if (dcfs::guest == nullptr) return __real_waitpid(pid, status, options);
  [[gnu::section("dcfs_wrappers"),
    gnu::used]] static constinit dcfs::WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "waitpid"){dcfs::WrapperScope::kScenario, ""};
  calls.Fired();
  auto &g = *dcfs::guest;
  if ((options & WNOHANG) != 0) {
    // The question "has it ended yet?": counted apart from the reap.
    g.Call(absl::StrCat("poll-wait#", pid));
    if (!g.exited_early.contains(pid)) return 0;
  } else {
    g.Call(absl::StrCat("wait#", pid));
  }
  g.children.at(pid).reaped = true;
  auto ended = g.wait_statuses.find(pid);
  *status = ended == g.wait_statuses.end() ? 0 : ended->second;
  return pid;
}

int __wrap_kill(pid_t pid, int signal) {
  if (dcfs::guest == nullptr) return __real_kill(pid, signal);
  [[gnu::section("dcfs_wrappers"),
    gnu::used]] static constinit dcfs::WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "kill"){dcfs::WrapperScope::kScenario, ""};
  calls.Fired();
  dcfs::guest->Call(absl::StrCat("kill#", pid));
  dcfs::guest->children.at(pid).signaled = true;
  return 0;
}

// The production main remains unchanged in its own translation unit.
// ld --wrap=main sends only the guest's entry point to googletest.
int __wrap_main(int argc, char **argv) {
  [[gnu::section("dcfs_wrappers"),
    gnu::used]] static constinit dcfs::WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "main"){dcfs::WrapperScope::kScenario, ""};
  calls.Fired();
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
}

namespace dcfs {
namespace {

struct RunResult {
  int exit;
  std::string error;   // what the runner wrote to standard error
  std::string output;  // and to standard output: its log and TEST lines
};

// Reads everything written to `fd`, a file made by TextFile.
std::string ReadBack(int fd) {
  CHECK_GE(::lseek(fd, 0, SEEK_SET), 0);
  // Read through a dup: the caller owns the original descriptor.
  auto reopened = syscalls::open(absl::StrCat("/proc/self/fd/", fd), O_RDONLY);
  CHECK_OK(reopened.status());
  auto text = dcfs::ReadAll(*reopened);
  CHECK_OK(text.status());
  return *text;
}

RunResult RunRunner(FakeGuest &fake, std::vector<std::string> arguments = {}) {
  int saved_error = ::dup(STDERR_FILENO);
  int saved_output = ::dup(STDOUT_FILENO);
  CHECK_GE(saved_error, 0);
  CHECK_GE(saved_output, 0);
  int error = TextFile("");
  int output = TextFile("");
  CHECK_GE(error, 0);
  CHECK_GE(output, 0);
  CHECK_GE(::dup2(error, STDERR_FILENO), 0);
  CHECK_GE(::dup2(output, STDOUT_FILENO), 0);
  absl::Cleanup restore = [=] {
    guest = nullptr;
    CHECK_GE(::dup2(saved_error, STDERR_FILENO), 0);
    CHECK_GE(::dup2(saved_output, STDOUT_FILENO), 0);
    ::close(saved_error);
    ::close(saved_output);
    ::close(error);
    ::close(output);
  };
  guest = &fake;
  char name[] = "pynfs_runner";
  std::vector<char *> args = {name};
  for (std::string &argument : arguments) args.push_back(argument.data());
  args.push_back(nullptr);
  int exit = __real_main(static_cast<int>(args.size()) - 1, args.data());
  guest = nullptr;
  // The runner's stdio buffers belong to the captured descriptors.
  std::fflush(stdout);
  std::fflush(stderr);
  return {exit, ReadBack(error), ReadBack(output)};
}

void ExpectReleased(const FakeGuest &fake) {
  EXPECT_THAT(fake.mounts, IsEmpty());
  EXPECT_THAT(fake.exports, IsEmpty());
  EXPECT_FALSE(fake.threads);
  for (const auto &[pid, child] : fake.children) {
    EXPECT_TRUE(child.signaled) << pid;
    EXPECT_TRUE(child.reaped) << pid;
  }
}

void ExpectTeardownAttempted(FakeGuest &fake) {
  for (std::string_view action :
       {"exportfs -ua", "rpc.nfsd 0", "signal#4", "signal#3", "signal#2",
        "signal#1", "umount /var/lib/nfs/rpc_pipefs", "umount /proc/fs/nfsd",
        "umount -f /mnt", "umount /src"}) {
    EXPECT_EQ(fake.calls[std::string(action)], 1) << action;
  }
}

class AcquisitionFailure : public ::testing::TestWithParam<std::string> {};

TEST_P(AcquisitionFailure, ReleasesEveryEarlierAcquisition) {
  FakeGuest fake;
  fake.faults[GetParam()] = EIO;
  RunResult result = RunRunner(fake);
  EXPECT_EQ(result.exit, 1);
  EXPECT_THAT(result.error, HasSubstr("Input/output error"));
  EXPECT_EQ(fake.calls[GetParam()], 1);
  ExpectReleased(fake);
}

INSTANTIATE_TEST_SUITE_P(
    Runner, AcquisitionFailure,
    ::testing::Values(
        "mounts#1", "mounts#2", "fork#1", "pidfd#1",
        "mkdir /var/lib/nfs/rpc_pipefs",
        "mount -t rpc_pipefs sunrpc /var/lib/nfs/rpc_pipefs", "fork#2",
        "fork#3",
        "rpc.nfsd --grace-time 90 --lease-time 90 --no-nfs-version 3 "
        "--nfs-version 4",
        "fork#4", "testutil waitmount /mnt present 4", "generate", "vocabulary",
        "exportfs -f", "mkdir /nfs-probe/grace-wait",
        "rmdir /nfs-probe/grace-wait"));

// pynfs's reboot tests call the runner as their serverhelper once the grace
// period after a reboot ought to be over (pynfs_runner.cc).
// It is the loopback mount and the create and remove through it, the wait
// of the start of the run, and nothing else: no daemon is bounced, no
// suite runs, and the probe's mount point is still there from the start.
TEST(WaitGraceEnd, IsTheKernelClientsProbeAndNothingElse) {
  FakeGuest fake;
  RunResult result =
      RunRunner(fake, {"--serverhelper-request", "wait-grace-end"});
  EXPECT_EQ(result.exit, 0) << result.error;
  EXPECT_THAT(fake.trace,
              ::testing::ElementsAre(
                  "mount -t nfs4 -o vers=4.0,nolock 127.0.0.1:/ /nfs-probe",
                  "umount /nfs-probe"));
  EXPECT_EQ(fake.calls["mkdir /nfs-probe/grace-wait"], 1);
  EXPECT_EQ(fake.calls["rmdir /nfs-probe/grace-wait"], 1);
  EXPECT_EQ(fake.calls["mkdir /nfs-probe"], 0);
  EXPECT_THAT(fake.mounts, IsEmpty());
}

TEST(WaitGraceEnd, ReportsTheCreateThatTheServerRefused) {
  FakeGuest fake;
  fake.faults["mkdir /nfs-probe/grace-wait"] = EIO;
  RunResult result =
      RunRunner(fake, {"--serverhelper-request", "wait-grace-end"});
  EXPECT_EQ(result.exit, 1);
  EXPECT_THAT(result.error, HasSubstr("Input/output error"));
  EXPECT_THAT(fake.mounts, IsEmpty());
}

TEST(WaitGraceEnd, FailsWhenTheServerRefusesTheRemove) {
  // The remove is what a server in grace refuses (nfsd4_remove): the helper
  // may not return success without it, and says what it was.
  FakeGuest fake;
  fake.faults["rmdir /nfs-probe/grace-wait"] = EIO;
  RunResult result =
      RunRunner(fake, {"--serverhelper-request", "wait-grace-end"});
  EXPECT_EQ(result.exit, 1);
  EXPECT_THAT(result.error, HasSubstr("the probe remove"));
  EXPECT_THAT(fake.mounts, IsEmpty());
}

class ReleaseFailure : public ::testing::TestWithParam<std::string> {};

TEST_P(ReleaseFailure, DoesNotRepeatAnExplicitFailedRelease) {
  FakeGuest fake;
  fake.faults[GetParam()] = EIO;
  RunResult result = RunRunner(fake);
  EXPECT_EQ(result.exit, 1);
  EXPECT_THAT(result.error, HasSubstr(GetParam()));
  EXPECT_EQ(fake.calls[GetParam()], 1);
}

INSTANTIATE_TEST_SUITE_P(Runner, ReleaseFailure,
                         ::testing::Values("umount /nfs-probe",
                                           "exportfs -u 127.0.0.1:/src",
                                           "exportfs -u 127.0.0.1:/mnt"));

class TeardownFailure : public ::testing::TestWithParam<std::string> {};

TEST_P(TeardownFailure, ReturnsTheErrorAndStillAttemptsEveryLaterRelease) {
  FakeGuest fake;
  fake.faults[GetParam()] = EIO;
  RunResult result = RunRunner(fake);
  EXPECT_EQ(result.exit, 1);
  EXPECT_THAT(result.error, HasSubstr(GetParam()));
  EXPECT_THAT(result.error, HasSubstr("Input/output error"));
  ExpectTeardownAttempted(fake);
}

INSTANTIATE_TEST_SUITE_P(
    Runner, TeardownFailure,
    ::testing::Values("exportfs -ua", "rpc.nfsd 0", "signal#4", "signal#3",
                      "signal#2", "signal#1", "umount /var/lib/nfs/rpc_pipefs",
                      "umount /proc/fs/nfsd", "umount -f /mnt", "umount /src"));

TEST(RunnerCleanup, CompletesTheNormalLifecycle) {
  FakeGuest fake;
  EXPECT_EQ(RunRunner(fake).exit, 0);
  ExpectReleased(fake);
}

// dcfs's verdict: SIGTERM is its normal way out and it exits 0 on it
// (dcfs/mount_dcfs.h, DaemonOutcome: a session stopped by a signal is
// EXIT_SUCCESS), so any other way it ended, or an error line in its log, is a
// failure of the run.
constexpr char kDcfsLog[] = "/tmp/pynfs/dcfs.log";
// The fake's pid for dcfs: forked fourth, after rpcbind, idmapd and mountd
// (dcfs starts only once the plain phase is over).
constexpr pid_t kDcfsPid = 4;

TEST(RunnerDcfsVerdict, FailsOnANonzeroExitAfterTheStop) {
  FakeGuest fake;
  fake.wait_statuses[kDcfsPid] = 3 << 8;
  RunResult result = RunRunner(fake);
  EXPECT_EQ(result.exit, 1);
  EXPECT_THAT(result.error, HasSubstr("exited with status 3"));
  ExpectReleased(fake);
}

TEST(RunnerDcfsVerdict, FailsOnASignalDeathAfterTheStop) {
  FakeGuest fake;
  fake.wait_statuses[kDcfsPid] = SIGSEGV;
  RunResult result = RunRunner(fake);
  EXPECT_EQ(result.exit, 1);
  EXPECT_THAT(result.error, HasSubstr("killed by signal 11"));
  ExpectReleased(fake);
}

TEST(RunnerDcfsVerdict, FailsWhenDcfsHadAlreadyExitedBeforeTheStop) {
  FakeGuest fake;
  fake.exited_early.insert(kDcfsPid);
  RunResult result = RunRunner(fake);
  EXPECT_EQ(result.exit, 1);
  EXPECT_THAT(result.error, HasSubstr("before it was stopped"));
  EXPECT_EQ(fake.calls[absl::StrCat("signal#", kDcfsPid)], 0);
}

TEST(RunnerDcfsVerdict, FailsOnAnErrorSeverityLineInDcfsLog) {
  FakeGuest fake;
  fake.files[kDcfsLog] =
      "I1210 10:00:00.000001 7 a.cc:1] started\n"
      "E1210 10:00:00.000002 7 a.cc:2] boom\n";
  RunResult result = RunRunner(fake);
  EXPECT_EQ(result.exit, 1);
  EXPECT_THAT(result.error, HasSubstr("E1210 10:00:00.000002 7 a.cc:2] boom"));
  ExpectReleased(fake);
}

TEST(RunnerDcfsVerdict, PassesWithAWarningAndAContinuationLineStartingWithE) {
  FakeGuest fake;
  fake.files[kDcfsLog] =
      "W1210 10:00:00.000001 7 a.cc:1] slow\nError: not a log prefix\n";
  EXPECT_EQ(RunRunner(fake).exit, 0);
}

// dcfs is mounted on the backing and assumes it is the only writer
// (docs/design.md, Assumptions: exclusive access), so the plain phase, which
// writes the backing directly, is over and unexported before dcfs starts.
TEST(RunnerOrder, TheDcfsStartsOnlyAfterThePlainPhaseEnded) {
  FakeGuest fake;
  EXPECT_EQ(RunRunner(fake).exit, 0);
  auto position = [&fake](std::string_view entry) {
    return std::find(fake.trace.begin(), fake.trace.end(), entry) -
           fake.trace.begin();
  };
  // The wait for dcfs's mount follows its start.
  auto dcfs_started =
      std::find_if(fake.trace.begin(), fake.trace.end(),
                   [](const std::string &entry) {
                     return absl::StartsWith(entry, "testutil waitmount /mnt");
                   }) -
      fake.trace.begin();
  ASSERT_LT(dcfs_started, static_cast<std::ptrdiff_t>(fake.trace.size()));
  EXPECT_LT(position("testserver /tmp/pynfs/plain-40.pickle"), dcfs_started);
  EXPECT_LT(position("testserver /tmp/pynfs/plain-41.pickle"), dcfs_started);
  EXPECT_LT(position("exportfs -u 127.0.0.1:/src"), dcfs_started);
  EXPECT_GT(position("testserver /tmp/pynfs/dcfs-40.pickle"), dcfs_started);
  EXPECT_GT(position("testserver /tmp/pynfs/dcfs-41.pickle"), dcfs_started);
}

// The verdict: what the runner makes of the two exports' results. The tests
// ask for the runner's exit and its TEST and summary lines. By default the
// request is LOCK1, both suites know LOCK1 and LOCK2, and every run passes
// LOCK1 on both exports (the 2 compared codes: 40-LOCK1 and 41-LOCK1).
constexpr char kPassLock1[] = "LOCK1\tPASS\t0\t\n";
constexpr char kFailLock1[] = "LOCK1\tFAILURE\t0\tboom\n";

std::string Summary(int compared, int passes, int skips, int expected,
                    int failures) {
  return absl::StrCat("pynfs_runner: ", compared, " codes compared: ", passes,
                      " PASS or WARNING, ", skips, " SKIP, ", expected,
                      " expected (baseline.txt), 0 ran on nothing, ", failures,
                      " FAIL\n");
}

TEST(RunnerVerdict, PassesWhenEveryCodeIsTheSameOnBothExports) {
  FakeGuest fake;
  RunResult result = RunRunner(fake);
  EXPECT_EQ(result.exit, 0);
  EXPECT_THAT(result.output, HasSubstr("TEST 40-LOCK1 PASS\n"));
  EXPECT_THAT(result.output, HasSubstr(Summary(2, 2, 0, 0, 0)));
}

// The times are also TT-LOG lines, so that a time-travel guest booted twice
// (uml_boots = 2) fails unless both boots measured the same.
TEST(RunnerVerdict, PrintsEachCodesTimesAsATtLogLine) {
  FakeGuest fake;
  RunResult result = RunRunner(fake);
  EXPECT_EQ(result.exit, 0);
  EXPECT_THAT(result.output,
              HasSubstr("TT-LOG pynfs 40-LOCK1 plain=0ms dcfs=0ms\n"));
}

TEST(RunnerVerdict, FailsACodeThatDiffersBetweenTheExports) {
  FakeGuest fake;
  fake.SetResults("dcfs", "40", kFailLock1);
  RunResult result = RunRunner(fake);
  EXPECT_EQ(result.exit, 1);
  EXPECT_THAT(result.output,
              HasSubstr("TEST 40-LOCK1 FAIL (divergence: plain=PASS "
                        "dcfs=FAILURE; plain: ; dcfs: boom)\n"));
  EXPECT_THAT(result.output, HasSubstr(Summary(2, 1, 0, 0, 1)));
}

TEST(RunnerVerdict, FailsACodeOneExportDidNotRun) {
  FakeGuest fake;
  fake.cmdline = "dcfs_pynfs_codes=LOCK1,LOCK2";
  const std::string both = absl::StrCat(kPassLock1, "LOCK2\tPASS\t0\t\n");
  fake.SetResults("plain", "40", both);
  fake.SetResults("plain", "41", both);
  fake.SetResults("dcfs", "41", both);
  RunResult result = RunRunner(fake);
  EXPECT_EQ(result.exit, 1);
  EXPECT_THAT(result.output,
              HasSubstr("TEST 40-LOCK2 FAIL (no result on the dcfs export)"));
  EXPECT_THAT(result.output, HasSubstr(Summary(4, 3, 0, 0, 1)));
}

TEST(RunnerVerdict, FailsWhenTheResultsReaderFailsOnOneExport) {
  FakeGuest fake;
  fake.reader_statuses[FakeGuest::Pickle("plain", "40")] = 1 << 8;
  RunResult result = RunRunner(fake);
  EXPECT_EQ(result.exit, 1);
  EXPECT_THAT(result.output, HasSubstr("phase plain: "));
  EXPECT_THAT(result.output, HasSubstr("reading /tmp/pynfs/plain-40.pickle"));
  EXPECT_THAT(result.output,
              HasSubstr("TEST 40-LOCK1 FAIL (no result on the plain export)"));
}

TEST(RunnerVerdict, FailsWhenTestserverFailsOnOneExport) {
  FakeGuest fake;
  fake.testserver_statuses[FakeGuest::Pickle("dcfs", "41")] = 1 << 8;
  RunResult result = RunRunner(fake);
  EXPECT_EQ(result.exit, 1);
  EXPECT_THAT(result.output, HasSubstr("phase dcfs: "));
  EXPECT_THAT(result.output,
              HasSubstr("TEST 41-LOCK1 FAIL (no result on the dcfs export)"));
}

TEST(RunnerVerdict, FailsACodeThatFailsTheSameOnBothWithoutABaselineEntry) {
  FakeGuest fake;
  fake.SetResults("plain", "40", kFailLock1);
  fake.SetResults("dcfs", "40", kFailLock1);
  RunResult result = RunRunner(fake);
  EXPECT_EQ(result.exit, 1);
  EXPECT_THAT(result.output, HasSubstr("TEST 40-LOCK1 FAIL (boom)\n"));
  EXPECT_THAT(result.output, HasSubstr(Summary(2, 1, 0, 0, 1)));
}

TEST(RunnerVerdict, AcceptsAnIdenticalFailureTheBaselineRecords) {
  FakeGuest fake;
  fake.baseline = "LOCK1 40 FAILURE FAILURE boom | knfsd's, not dcfs's\n";
  fake.SetResults("plain", "40", kFailLock1);
  fake.SetResults("dcfs", "40", kFailLock1);
  RunResult result = RunRunner(fake);
  EXPECT_EQ(result.exit, 0);
  EXPECT_THAT(result.output,
              HasSubstr("TEST 40-LOCK1 EXPECTED-FAIL (knfsd's, not dcfs's)"));
  EXPECT_THAT(result.output, HasSubstr(Summary(2, 1, 0, 1, 0)));
}

TEST(RunnerVerdict, AcceptsADifferenceTheBaselineRecords) {
  FakeGuest fake;
  fake.baseline = "LOCK1 40 PASS FAILURE boom | accepted because\n";
  fake.SetResults("dcfs", "40", kFailLock1);
  RunResult result = RunRunner(fake);
  EXPECT_EQ(result.exit, 0);
  EXPECT_THAT(
      result.output,
      HasSubstr("TEST 40-LOCK1 EXPECTED-DIVERGENCE (accepted because)"));
  EXPECT_THAT(result.output, HasSubstr(Summary(2, 1, 0, 1, 0)));
}

TEST(RunnerVerdict, FailsADifferenceWhoseMessageTheBaselineDoesNotRecord) {
  FakeGuest fake;
  fake.baseline = "LOCK1 40 PASS FAILURE something else | accepted because\n";
  fake.SetResults("dcfs", "40", kFailLock1);
  RunResult result = RunRunner(fake);
  EXPECT_EQ(result.exit, 1);
  EXPECT_THAT(result.output, HasSubstr("TEST 40-LOCK1 FAIL (divergence"));
}

TEST(RunnerVerdict, FailsWhenNoCodeWasCompared) {
  FakeGuest fake;
  for (std::string_view phase : {"plain", "dcfs"}) {
    for (std::string_view suite : {"40", "41"})
      fake.SetResults(phase, suite, "");
  }
  RunResult result = RunRunner(fake);
  EXPECT_EQ(result.exit, 1);
  EXPECT_THAT(result.output, HasSubstr("0 codes compared"));
  EXPECT_THAT(result.output, HasSubstr("no code was compared"));
}

TEST(RunnerVerdict, FailsARequestedCodeNeitherExportRan) {
  FakeGuest fake;
  fake.cmdline = "dcfs_pynfs_codes=LOCK1,LOCK2";
  // testmod's mark for a test the run filter did not ask for.
  const std::string omitted =
      absl::StrCat(kPassLock1, "LOCK2\tOMIT\t0\tFailed runfilter\n");
  fake.SetResults("plain", "40", omitted);
  fake.SetResults("dcfs", "40", omitted);
  const std::string both = absl::StrCat(kPassLock1, "LOCK2\tPASS\t0\t\n");
  fake.SetResults("plain", "41", both);
  fake.SetResults("dcfs", "41", both);
  RunResult result = RunRunner(fake);
  EXPECT_EQ(result.exit, 1);
  EXPECT_THAT(result.output,
              HasSubstr("TEST 40-LOCK2 FAIL (requested, but neither export "
                        "ran it)"));
  EXPECT_THAT(result.output, HasSubstr(Summary(3, 3, 0, 0, 1)));
}

// A run that stops answering is ended by the guest's limit, and the log then
// has to say which code was started last: testmod prints each test as it
// starts only under --verbose, and python buffers stdout unless it is run
// with -u, so the serial log would lose the lines a kill leaves in its buffer.
TEST(RunnerTestserver, IsRunVerboseAndUnbuffered) {
  FakeGuest fake;
  EXPECT_EQ(RunRunner(fake).exit, 0);
  ASSERT_FALSE(fake.testserver_argvs.empty());
  for (const std::vector<std::string> &argv : fake.testserver_argvs) {
    EXPECT_THAT(argv, Contains("--verbose"));
    ASSERT_GE(argv.size(), 3u);
    EXPECT_EQ(argv[1], "-u");
    EXPECT_EQ(argv[2], "testserver.py");
  }
}

// A request naming codes of one suite only leaves the other suite nothing to
// run, and testserver.py of nfs4.1 exits 2 ("No tests given") on that, so the
// runner does not run it, and does not count it incomplete.
TEST(RunnerRequest, DoesNotRunASuiteTheRequestNamesNothingOf) {
  FakeGuest fake;
  fake.cmdline = "dcfs_pynfs_codes=LOCK3";
  fake.codes["40"] = "LOCK1\nLOCK3\n";
  for (std::string_view phase : {"plain", "dcfs"}) {
    fake.SetResults(phase, "40", "LOCK3\tPASS\t0\t\n");
  }
  RunResult result = RunRunner(fake);
  EXPECT_EQ(result.exit, 0);
  EXPECT_THAT(result.output, HasSubstr(Summary(1, 1, 0, 0, 0)));
  for (const std::string &entry : fake.trace) {
    EXPECT_THAT(entry, Not(HasSubstr("-41.pickle")));
  }
  EXPECT_THAT(result.output, Not(HasSubstr("testserver.py (41)")));
}

// A baseline entry that no code matched is stale: the failure it records is
// gone (or the code is no longer run), and the entry would hide the next one.
constexpr char kLock9Entry[] = "LOCK9 40 FAILURE FAILURE boom | why\n";

TEST(RunnerBaseline, FailsAnEntryNothingMatchedInAFullRun) {
  FakeGuest fake;
  fake.baseline = kLock9Entry;
  RunResult result = RunRunner(fake);
  EXPECT_EQ(result.exit, 1);
  EXPECT_THAT(result.output,
              HasSubstr("BASELINE 40-LOCK9 STALE (matched no code: remove it "
                        "from baseline.txt)\n"));
  EXPECT_THAT(result.output, HasSubstr(Summary(2, 2, 0, 0, 1)));
}

TEST(RunnerBaseline, FailsAnEntryForACodeThatNowPassesInAFullRun) {
  FakeGuest fake;
  fake.baseline = "LOCK1 40 FAILURE FAILURE boom | why\n";
  RunResult result = RunRunner(fake);
  EXPECT_EQ(result.exit, 1);
  EXPECT_THAT(result.output, HasSubstr("BASELINE 40-LOCK1 STALE"));
}

TEST(RunnerBaseline, KeepsAnEntryForACodeTheSubsetLeavesOut) {
  FakeGuest fake;
  fake.baseline = kLock9Entry;
  fake.cmdline = "dcfs_pynfs_codes=LOCK1";
  RunResult result = RunRunner(fake);
  EXPECT_EQ(result.exit, 0);
  EXPECT_THAT(result.output, Not(HasSubstr("STALE")));
}

TEST(RunnerBaseline, FailsAnEntryForARequestedCodeNothingMatched) {
  FakeGuest fake;
  fake.baseline = "LOCK2 40 FAILURE FAILURE boom | why\n";
  fake.cmdline = "dcfs_pynfs_codes=LOCK1,LOCK2";
  const std::string both = absl::StrCat(kPassLock1, "LOCK2\tPASS\t0\t\n");
  for (std::string_view phase : {"plain", "dcfs"}) {
    for (std::string_view suite : {"40", "41"}) {
      fake.SetResults(phase, suite, both);
    }
  }
  RunResult result = RunRunner(fake);
  EXPECT_EQ(result.exit, 1);
  EXPECT_THAT(result.output, HasSubstr("BASELINE 40-LOCK2 STALE"));
}

TEST(RunnerCleanup, RejectsTheWrongBackingAndUnmountsIt) {
  FakeGuest fake;
  fake.wrong_backing = true;
  RunResult result = RunRunner(fake);
  EXPECT_EQ(result.exit, 1);
  EXPECT_THAT(result.error, HasSubstr("/src is not a mount of /dev/vdb"));
  EXPECT_EQ(fake.calls["umount /src"], 1);
  ExpectReleased(fake);
}

TEST(RunnerCleanup, StopsAnUnreadyDaemonThatNeverMounted) {
  FakeGuest fake;
  fake.dcfs_mounts = false;
  fake.faults["testutil waitmount /mnt present 4"] = EIO;
  EXPECT_EQ(RunRunner(fake).exit, 1);
  EXPECT_EQ(fake.calls["signal#4"], 1);
  EXPECT_EQ(fake.calls["wait#4"], 1);
  EXPECT_EQ(fake.calls["umount -f /mnt"], 0);
  ExpectReleased(fake);
}

TEST(RunnerCleanup, KeepsTheDaemonStopErrorButStillAttemptsTheUnmount) {
  FakeGuest fake;
  fake.faults["signal#4"] = EIO;
  fake.faults["mounts#2"] = EACCES;
  fake.faults["umount -f /mnt"] = ENOSPC;
  RunResult result = RunRunner(fake);
  EXPECT_EQ(result.exit, 1);
  EXPECT_THAT(result.error, HasSubstr("signal#4"));
  EXPECT_THAT(result.error, Not(HasSubstr("openat(")));
  EXPECT_THAT(result.error, Not(HasSubstr("umount -f /mnt")));
  EXPECT_EQ(fake.calls["mounts#2"], 1);
  EXPECT_EQ(fake.calls["umount -f /mnt"], 1);
  EXPECT_EQ(fake.calls["umount /src"], 1);
}

TEST(RunnerCleanup, AttemptsEveryReleaseAndKeepsTheFirstFailure) {
  FakeGuest fake;
  fake.faults["exportfs -ua"] = EIO;
  fake.faults["rpc.nfsd 0"] = EACCES;
  fake.faults["umount -f /mnt"] = ENOSPC;
  RunResult result = RunRunner(fake);
  EXPECT_EQ(result.exit, 1);
  EXPECT_THAT(result.error, HasSubstr("exportfs -ua"));
  EXPECT_THAT(result.error, Not(HasSubstr("rpc.nfsd 0")));
  EXPECT_THAT(result.error, Not(HasSubstr("umount -f /mnt")));
  ExpectTeardownAttempted(fake);
}

}  // namespace
}  // namespace dcfs
