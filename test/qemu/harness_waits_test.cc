// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the guest harness waits on, with the order of the events the test's to
// choose: the real strace_op (guest/strace_lib.sh), and dump_profraw, finish
// and the wait for the root partition's node cut out of guest/init, run under
// fakes (fake_tools.cc). Each event is released only after the code says it is
// waiting for it, so a wait that gives up after a count of sleeps (sleep is a
// no-op here), or that does not wait, goes on before the event and fails.
#include <fcntl.h>
// include-cleaner attributes kill and SIGKILL to this header, and mkdtemp to
// <stdlib.h>, not <csignal> and <cstdlib> (docs/style.md, "A POSIX macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <signal.h>
// NOLINTNEXTLINE(modernize-deprecated-headers): mkdtemp is declared here.
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/syscalls_process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/environment.h"
#include "test/qemu/environment_of_this_process.h"
#include "test/qemu/test_environment_value.h"

namespace {

using ::dcfs::Environment;
using ::dcfs::EnvironmentOfThisProcess;
using ::dcfs::TestEnvironmentValue;
using ::testing::HasSubstr;
using ::testing::Not;

// The mode of the file a spawned process writes its output to.
constexpr mode_t kOutputMode = 0644;

// The real path of the file `variable` names; empty if there is none.
std::string Absolute(std::string_view variable) {
  std::string name = TestEnvironmentValue(variable);
  EXPECT_FALSE(name.empty()) << variable << " is unset";
  std::error_code error;
  std::filesystem::path real = std::filesystem::canonical(name, error);
  return error ? "" : real.string();
}

std::string Read(const std::string &path) {
  std::ifstream in(path);
  std::stringstream text;
  text << in.rdbuf();
  return text.str();
}

void Write(const std::string &path, const std::string &text) {
  std::ofstream(path) << text;
}

// Runs `argv` (argv[0] is the program's path) with `env` added to the test's
// environment, its output in `output` (or discarded); its pid, or -1.
pid_t Spawn(const std::vector<std::string> &argv,
            const absl::btree_map<std::string, std::string> &env,
            const std::string &output = "/dev/null") {
  absl::StatusOr<Environment> own = EnvironmentOfThisProcess();
  EXPECT_TRUE(own.ok()) << own.status();
  if (!own.ok()) return -1;
  Environment merged = *own;
  for (const auto &[name, value] : env) merged = merged.With(name, value);
  std::vector<std::string> envp;
  for (const auto &[name, value] : merged.Entries()) {
    envp.push_back(absl::StrCat(name, "=", value));
  }
  std::vector<dcfs::syscalls::SpawnAction> actions = {
      dcfs::syscalls::SpawnAction::Open(
          STDOUT_FILENO, output, O_WRONLY | O_CREAT | O_TRUNC, kOutputMode),
      dcfs::syscalls::SpawnAction::Dup2(STDOUT_FILENO, STDERR_FILENO)};
  absl::StatusOr<pid_t> pid =
      dcfs::syscalls::posix_spawn(argv[0], actions, argv, envp);
  EXPECT_TRUE(pid.ok()) << pid.status();
  return pid.ok() ? *pid : -1;
}

int Reap(pid_t pid) {
  if (pid < 0) return -1;
  int status = 0;
  waitpid(pid, &status, 0);
  return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

class Waits : public ::testing::Test {
 protected:
  void SetUp() override {
    char pattern[] = "/tmp/waitsXXXXXX";
    dir_ = mkdtemp(pattern);
    ASSERT_TRUE(mkdir((dir_ + "/bin").c_str(), 0755) == 0);
    // The unit guests' initramfs has no testutil: the cases that run where
    // the e2e guests have it link it themselves.
    for (std::string_view name : {"sleep", "sync", "strace", "flight_recorder",
                                  "reboot", "killall", "pidof", "tar"}) {
      Link(name);
    }
    env_ = {{"PATH", dir_ + "/bin:/usr/bin:/bin"},
            {"WORK", dir_},
            {"TESTUTIL", Absolute("TESTUTIL")},
            {"FLIGHT_RECORDER", Absolute("FLIGHT_RECORDER")},
            {"LIB", Absolute("LIB")},
            {"STRACE_LIB", Absolute("STRACE_LIB")}};
    // An idle daemon's counters, those that strace_op reads.
    Write(dir_ + "/counters",
          "steps 0\ntransactions 0\nok.OPEN 0\nok.CREATE 0\nok.TMPFILE "
          "0\nok.OPENDIR 0\n"
          "ended.RELEASE 0\nended.RELEASEDIR 0\nwork_left 0\n");
  }

  void Link(std::string_view name) {
    ASSERT_EQ(symlink(Absolute("FAKE_TOOLS").c_str(),
                      absl::StrCat(dir_, "/bin/", name).c_str()),
              0);
  }

  void TearDown() override {
    if (process_ > 0) kill(process_, SIGKILL);
    std::error_code error;
    std::filesystem::remove_all(dir_, error);
  }

  // Waits, on the real testutil, until `text` is in waiting.log; false when
  // `pid` exits first.
  bool WaitsFor(const std::string &text, pid_t pid) {
    return Reap(Spawn({Absolute("TESTUTIL"), "waitline", dir_ + "/waiting.log",
                       "waiting " + text, absl::StrCat(pid)},
                      {})) == 0;
  }

  int Fifo(const std::string &name) {
    std::string path = dir_ + "/" + name;
    EXPECT_EQ(mkfifo(path.c_str(), 0600), 0);
    env_[name] = path;
    return open(path.c_str(), O_RDWR);
  }

  // The text of the init function or fragment from `from` to `to` (included
  // when `inclusive`).
  static std::string Init(const std::string &from, const std::string &to,
                          bool inclusive) {
    std::string init = Read(Absolute("INIT"));
    size_t begin = init.find(from);
    EXPECT_NE(begin, std::string::npos) << from;
    size_t end = init.find(to, begin);
    EXPECT_NE(end, std::string::npos) << to;
    return init.substr(begin, end - begin + (inclusive ? to.size() : 0));
  }

  pid_t Bash(const std::string &script,
             const std::string &output = "/dev/null") {
    return Spawn({"/bin/bash", "-c", script}, env_, output);
  }

  std::string dir_;
  pid_t process_ = 0;
  absl::btree_map<std::string, std::string> env_;
};

TEST_F(Waits, StraceOpWaitsForTheAttachLine) {
  Link("testutil");
  int attach = Fifo("ATTACH_FIFO");
  int started = Fifo("STARTED_FIFO");
  Fifo("HOLD_FIFO");
  env_.insert({{"DAEMON_PID", absl::StrCat(getpid())},
               {"SRC", "/src/t"},
               {"DB", "/cache/dcfs.db"},
               {"STRACE_TRACE", "all"},
               {"STRACE_DIR", dir_ + "/ops"},
               {"STRACE_COUNTERS", dir_ + "/counters"}});
  pid_t shell = Bash(
      ". \"$LIB\" >/dev/null 2>&1; . \"$STRACE_LIB\";"
      " op() { grep -q attached \"$STRACE_DIR/late.err\" &&"
      " echo yes >\"$WORK/ran\"; }; strace_op late op",
      dir_ + "/out");
  char c = 0;
  ASSERT_EQ(read(started, &c, 1), 1);  // strace started; it has not attached
  ASSERT_EQ(write(attach, "go\n", 3), 3);
  EXPECT_EQ(Reap(shell), 0) << Read(dir_ + "/out");
  EXPECT_EQ(Read(dir_ + "/ran"), "yes\n")
      << "the command ran before the attach";
}

TEST_F(Waits, StraceOpSaysWhyStraceCouldNotAttach) {
  Link("testutil");
  env_.insert({{"DAEMON_PID", absl::StrCat(getpid())},
               {"SRC", "/src/t"},
               {"DB", "/cache/dcfs.db"},
               {"STRACE_TRACE", "all"},
               {"STRACE_DIR", dir_ + "/ops"},
               {"STRACE_COUNTERS", dir_ + "/counters"},
               {"FAKE_MODE", "refuse"}});
  pid_t shell = Bash(
      ". \"$LIB\" >/dev/null 2>&1; . \"$STRACE_LIB\";"
      " strace_op refused true",
      dir_ + "/out");
  EXPECT_NE(Reap(shell), 0);
  EXPECT_THAT(Read(dir_ + "/out"),
              HasSubstr("strace did not attach: strace: attach: ptrace("));
}

// The daemon's file has every counter from the start: one that is not there
// ends the script, and is no count of 0 that a budget accepts.
TEST_F(Waits, StraceOpEndsTheScriptWhenACounterIsAbsent) {
  Link("testutil");
  Write(dir_ + "/counters",
        "steps 0\nok.OPEN 0\nok.CREATE 0\nok.TMPFILE 0\nok.OPENDIR "
        "0\nended.RELEASE 0\n"
        "ended.RELEASEDIR 0\nwork_left 0\n");
  env_.insert({{"SRC", "/src/t"},
               {"DB", "/cache/dcfs.db"},
               {"STRACE_TRACE", "all"},
               {"STRACE_DIR", dir_ + "/ops"},
               {"STRACE_COUNTERS", dir_ + "/counters"},
               {"FAKE_MODE", "refuse"}});
  pid_t shell = Bash(
      ". \"$LIB\" >/dev/null 2>&1; . \"$STRACE_LIB\";"
      " DAEMON_PID=$$; strace_op lacking true; echo went on",
      dir_ + "/out");
  EXPECT_EQ(Reap(shell), 1);
  std::string out = Read(dir_ + "/out");
  EXPECT_THAT(out, HasSubstr("has no counter transactions"));
  EXPECT_THAT(out, Not(HasSubstr("went on")));
}

// The wait itself fails (waitline's own errors): strace, still attached and
// running, must be stopped, or the wait for it blocks for good.
TEST_F(Waits, StraceOpStopsStraceWhenItsWaitFails) {
  Link("testutil");
  Fifo("ATTACH_FIFO");
  int started = Fifo("STARTED_FIFO");
  Fifo("HOLD_FIFO");
  int fail = Fifo("FAKE_TESTUTIL_FAIL");
  env_.insert({{"DAEMON_PID", absl::StrCat(getpid())},
               {"SRC", "/src/t"},
               {"DB", "/cache/dcfs.db"},
               {"STRACE_TRACE", "all"},
               {"STRACE_DIR", dir_ + "/ops"},
               {"STRACE_COUNTERS", dir_ + "/counters"}});
  pid_t shell = Bash(
      ". \"$LIB\" >/dev/null 2>&1; . \"$STRACE_LIB\";"
      " strace_op broken true",
      dir_ + "/out");
  char c = 0;
  ASSERT_EQ(read(started, &c, 1), 1);    // strace runs, and can be stopped
  ASSERT_EQ(write(fail, "go\n", 3), 3);  // now the wait fails
  EXPECT_NE(Reap(shell), 0);
  EXPECT_EQ(access((dir_ + "/terminated").c_str(), F_OK), 0)
      << "strace was left running";
}

TEST_F(Waits, DumpProfrawWaitsForTheInstrumentedProcessToExit) {
  int stop = Fifo("STOP_FIFO");
  // The instrumented process writes its profile when the test says, and exits.
  pid_t process = process_ = fork();
  if (process == 0) {
    int fd = open(env_["STOP_FIFO"].c_str(), O_RDWR);
    char c = 0;
    if (read(fd, &c, 1) == 1) Write(dir_ + "/profile", "profile\n");
    _exit(0);
  }
  Write(dir_ + "/pid", absl::StrCat(process) + "\n");
  Write(dir_ + "/dump.sh", Init("dump_profraw() {\n", "\n}\n", true));
  pid_t shell = Bash(R"(COV="$WORK/cov.tar"; . "$WORK/dump.sh"; dump_profraw)");
  ASSERT_TRUE(WaitsFor("waitexit", shell))
      << "dump_profraw finished with an instrumented process still running";
  ASSERT_EQ(write(stop, "go\n", 3), 3);
  EXPECT_EQ(Reap(shell), 0);
  EXPECT_EQ(Read(dir_ + "/cov.tar"), "complete\n")
      << "dump_profraw read /cov before the process wrote its profile";
  EXPECT_EQ(Read(dir_ + "/calls.log"), "killall -TERM\n");
  Reap(process);
  process_ = 0;
}

TEST_F(Waits, InitWaitsForTheRootPartitionNode) {
  Link("testutil");
  ASSERT_EQ(mkdir((dir_ + "/dev").c_str(), 0755), 0);
  env_["SYSTEMD_ROOT"] = dir_ + "/dev/vda1";
  Write(dir_ + "/root.sh", Init("  # The kernel finds the disk's partitions",
                                "  if ! mount -t ext4", false));
  pid_t shell = Bash(
      ". \"$WORK/root.sh\"; if [ -e \"$SYSTEMD_ROOT\" ]; then echo present;"
      " else echo absent; fi >\"$WORK/seen\"");
  ASSERT_TRUE(WaitsFor("waitpath", shell))
      << "init went on to mount the root partition before its node existed";
  Write(env_["SYSTEMD_ROOT"], "");
  EXPECT_EQ(Reap(shell), 0);
  EXPECT_EQ(Read(dir_ + "/seen"), "present\n");
}

TEST_F(Waits, FinishDrainsTheConsoleBetweenTheRecorderStopAndTheReboot) {
  Write(dir_ + "/finish.sh", Init("finish() {\n", "\n}\n", true));
  EXPECT_EQ(Reap(Bash(". \"$WORK/finish.sh\"; finish")), 0);
  EXPECT_EQ(Read(dir_ + "/calls.log"),
            "flight_recorder stop\nflight_recorder drain\nreboot -f\n");
}

// guest/init's report of the guest's memory and kernel log, its commands
// replaced by functions of the shell that runs it.
class MemReport : public Waits {
 protected:
  static constexpr std::string_view kMemLine =
      "MEM total=1 min_avail=1 peak_used=1 peak_shmem=1 samples=1";

  // What mem_report prints with `functions` in place of its commands.
  std::string Report(std::string_view functions) {
    Write(dir_ + "/memstat", absl::StrCat(kMemLine, "\n"));
    Write(dir_ + "/mem_report.sh", Init("mem_report() {\n", "\n}\n", true));
    env_["MEMSTAT"] = dir_ + "/memstat";
    env_["RECLAIM_BASE"] = "0 0";
    env_["MEM_SAMPLER_PID"] = "1";
    EXPECT_EQ(Reap(Bash(absl::StrCat(". \"$WORK/mem_report.sh\"; ", functions,
                                     " dmesg() { :; };"
                                     " testutil() { echo reclaim_scans=0; };"
                                     " mem_report"),
                        dir_ + "/out")),
              0);
    return Read(dir_ + "/out");
  }
};

// A sampler killed between truncating its file and writing it leaves it empty
// (CI run 37841442160).
TEST_F(MemReport, ReadsTheLastSampleBeforeItStopsTheSampler) {
  EXPECT_EQ(Report("kill() { : >\"$MEMSTAT\"; }; kernel_oops() { :; };"),
            absl::StrCat(kMemLine, " reclaim_scans=0\n"));
}

// One that failed (127: not in the initramfs) scanned nothing, which must not
// pass for a kernel log with no failure in it.
TEST_F(MemReport, AFailedScanOfTheKernelLogIsAKernelFailure) {
  for (int status : {1, 127}) {
    EXPECT_THAT(Report(absl::StrCat("kill() { :; }; kernel_oops() { return ",
                                    status, "; };")),
                testing::EndsWith(absl::StrCat(
                    "\nKERNEL-OOPS: kernel_oops status ", status, "\n")));
  }
}

// The first boot of a power cut never reaches guest/init's scan: guest/lib.sh
// looks for the out-of-memory killer's lines itself, by the same words.
TEST(OomPattern, TheLibrarysIsInits) {
  constexpr std::string_view kScan =
      "dmesg 2>/dev/null | grep -i -E "
      "'out of memory|oom-kill|killed process' |\n";
  EXPECT_THAT(Read(Absolute("INIT")), HasSubstr(kScan));
  EXPECT_THAT(Read(Absolute("LIB")), HasSubstr(kScan));
}

}  // namespace
