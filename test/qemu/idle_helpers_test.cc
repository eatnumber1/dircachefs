// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The helpers that guest/idle.sh and guest/lib.sh give the idle tests for a
// guest whose clock may jump (UML with time travel) and whose disks are not
// named vdX (ubdX), run by the guest's own busybox sh over canned files:
//   disk_kernel_name  a device node that is a link names the kernel's disk;
//   blocked_in_kernel the state D of a /proc/PID/status;
//   io_counts         the counters of a disk in /proc/diskstats, or its
//                     absence, as idle.sh has it.
// The environment names the files: IDLE_HELPERS_BUSYBOX, IDLE_HELPERS_LIB and
// IDLE_HELPERS_IDLE.
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/environment.h"
#include "test/qemu/environment_of_this_process.h"
#include "test/qemu/spawn.h"

namespace {

namespace fs = std::filesystem;

// What the test's own environment holds for `name` (BUILD.bazel's env).
std::string Variable(std::string_view name) {
  absl::StatusOr<dcfs::testonly::Environment> environment =
      dcfs::testonly::EnvironmentOfThisProcess();
  EXPECT_TRUE(environment.ok()) << environment.status();
  if (!environment.ok()) return "";
  std::optional<std::string> value = environment->Get(name);
  EXPECT_TRUE(value.has_value()) << name << " is not in the environment";
  return value.value_or("");
}

std::string ReadFile(const std::string &path) {
  std::ostringstream text;
  text << std::ifstream(path).rdbuf();
  return text.str();
}

// The text of the function `name` of `script`, as the guest runs it.
std::string Function(const std::string &script, const std::string &name) {
  constexpr std::string_view kClose = "\n}\n";
  size_t begin = script.find("\n" + name + "() {");
  EXPECT_NE(begin, std::string::npos) << name;
  if (begin == std::string::npos) return "";
  size_t end = script.find(kClose, begin);
  return script.substr(begin, end + kClose.size() - begin) + "\n";
}

class IdleHelpersTest : public testing::Test {
 protected:
  void SetUp() override {
    work_ = fs::path(Variable("TEST_TMPDIR")) / "guest";
    fs::create_directories(work_);
    for (std::string_view applet :
         {"sh", "grep", "readlink", "mkfifo", "ls", "wc"}) {
      fs::create_symlink(fs::absolute(Variable("IDLE_HELPERS_BUSYBOX")),
                         work_ / applet);
    }
  }

  void TearDown() override { fs::remove_all(work_); }

  void Write(std::string_view name, const std::string &text) {
    std::ofstream(work_ / name) << text;
  }

  // What `commands` print after guest/lib.sh and, when `idle` is set, the
  // text of idle.sh's io_counts, run by the guest's sh with its tools only.
  std::string Run(const std::string &commands) {
    std::ofstream(work_ / "run.sh")
        << ". " << fs::absolute(Variable("IDLE_HELPERS_LIB")).string() << "\n"
        << "echo START\n"
        << commands << "\n";
    // The guest's tools only: the work directory is the whole PATH.
    std::vector<std::string> argv = {"sh", (work_ / "run.sh").string()};
    absl::StatusOr<dcfs::testonly::SpawnResult> result = dcfs::testonly::Spawn(
        (work_ / "sh").string(), argv,
        {.environment =
             std::vector<std::pair<std::string, std::string>>{
                 {"PATH", work_.string()}},
         .replace_environment = true});
    if (!result.ok()) {
      ADD_FAILURE() << "spawn failed: " << result.status();
      return "";
    }
    constexpr std::string_view kStart = "START\n";
    return result->output.substr(result->output.find(kStart) + kStart.size());
  }

  fs::path work_;
};

// The checking daemon rewrites its counters file around every request,
// through COUNTERS.tmp renamed over COUNTERS, and holds that descriptor
// meanwhile: a count taken then must not see it (release_leak's no-fd-leak).
TEST_F(IdleHelpersTest, TheCountersFileIsNoDaemonDescriptor) {
  std::string counters = (work_ / "counters").string();
  EXPECT_EQ(Run(absl::StrCat("DCFS_COUNTERS_FILE=", counters,
                             "; a=$(daemon_fd_count $$); exec 7>", counters,
                             ".tmp 8>", counters,
                             "; b=$(daemon_fd_count $$); echo $((b - a))")),
            "0\n");
}

// UML's /dev/vdb is a link to /dev/ubdb: the kernel's name is the target's.
TEST_F(IdleHelpersTest, ALinkedNodeNamesTheKernelsDisk) {
  Write("ubdb", "");
  Write("vdc", "");
  fs::create_symlink("ubdb", work_ / "vdb");
  std::string dir = work_.string();
  EXPECT_EQ(Run("disk_kernel_name " + dir + "/vdb; echo rc=$?"),
            "ubdb\nrc=0\n");
  EXPECT_EQ(Run("disk_kernel_name " + dir + "/vdc; echo rc=$?"), "vdc\nrc=0\n");
}

// A node that is not there is a failure, not a name.
TEST_F(IdleHelpersTest, AMissingNodeFails) {
  EXPECT_EQ(Run("disk_kernel_name " + work_.string() + "/vdz; echo rc=$?"),
            "rc=1\n");
}

// A daemon in state D has not run: the wait for it does not end by time.
TEST_F(IdleHelpersTest, TheStateDIsBlockedInTheKernel) {
  Write("d", "Name:\tmount.dcfs\nState:\tD (disk sleep)\nTgid:\t5\n");
  Write("s", "Name:\tmount.dcfs\nState:\tS (sleeping)\nTgid:\t5\n");
  Write("r", "Name:\tmount.dcfs\nState:\tR (running)\nTgid:\t5\n");
  std::string dir = work_.string();
  EXPECT_EQ(Run("blocked_in_kernel " + dir + "/d; echo rc=$?"), "rc=0\n");
  EXPECT_EQ(Run("blocked_in_kernel " + dir + "/s; echo rc=$?"), "rc=1\n");
  EXPECT_EQ(Run("blocked_in_kernel " + dir + "/r; echo rc=$?"), "rc=1\n");
}

// quiesce_daemon waits on it.
TEST_F(IdleHelpersTest, QuiesceDaemonWaitsForTheStateD) {
  EXPECT_THAT(
      Function(ReadFile(Variable("IDLE_HELPERS_LIB")), "quiesce_daemon"),
      testing::HasSubstr("blocked_in_kernel \"/proc/$1/status\""));
}

// io_counts of idle.sh over a canned /proc/diskstats: the reads and writes of
// the one disk, matched by its whole name (not ubdb1), once nothing is in
// flight on it; no line for the disk is a failure the checks name.
TEST_F(IdleHelpersTest, TheCountersOfTheDiskOrAFailure) {
  Write("diskstats",
        "   8       0 ubda 10 0 100 5 20 0 200 7 0 3 3\n"
        "   8      17 ubdb1 99 0 1 2 98 0 3 4 0 5 6\n"
        "   8      16 ubdb 47 0 1 2 210 0 3 4 0 5 6\n");
  std::string io_counts =
      Function(ReadFile(Variable("IDLE_HELPERS_IDLE")), "io_counts");
  std::string stats = work_.string() + "/diskstats";
  EXPECT_EQ(Run(io_counts + "DEV=ubdb; io_counts " + stats + "; echo rc=$?"),
            "47 210\nrc=0\n");
  EXPECT_EQ(Run(io_counts + "DEV=ubdz; io_counts " + stats + "; echo rc=$?"),
            "rc=1\n");
}

// A request in flight on the disk at the first read: io_counts reads again, and
// answers with the counters of the read that finds none. The file is a FIFO
// whose writer gives one line at each open (in flight 1, then 0). The writer
// opens the second time only when no process has the FIFO open any more (the
// first reader has seen its end of file), so the lines are never read as one
// stream; it spins on /proc, it does not sleep.
TEST_F(IdleHelpersTest, ARequestInFlightIsWaitedOutNotAFailure) {
  std::string stats = work_.string() + "/stats";
  std::string busy = "8 16 ubdb 47 0 1 2 210 0 3 4 1 5 6";
  std::string quiet = "8 16 ubdb 48 0 1 2 211 0 3 4 0 5 6";
  EXPECT_EQ(Run(Function(ReadFile(Variable("IDLE_HELPERS_IDLE")), "io_counts") +
                "mkfifo " + stats + "\n{ echo '" + busy + "' >" + stats +
                "; while ls -l /proc/[0-9]*/fd 2>/dev/null | grep -q '> " +
                stats + "$'; do :; done; echo '" + quiet + "' >" + stats +
                "; } &\nDEV=ubdb; io_counts " + stats + "; echo rc=$?\nwait"),
            "48 211\nrc=0\n");
}

}  // namespace
