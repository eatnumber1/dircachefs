// SPDX-License-Identifier: MIT
// lane_rootfs_extract's locks, sweep, trace and crash points, through the
// program (the testonly build, lane_rootfs_extract_static, whose recorder
// reads DCFS_ROOTFS_TRACE and DCFS_LANE_ROOTFS_CRASH_AT). The protocol is
// formal/README-lane-rootfs-sweep-lock.md; the events are the table of
// docs/plan/notes/lane-rootfs-trace-2026-10-30.md. The guest runs the test as
// root; one test runs the program as another user.
#include <fcntl.h>
#include <sys/file.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdlib>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_flock.h"
#include "dcfs/syscalls_process.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "third_party/debian/sha256.h"
#include "third_party/debian/testonly/pause_gate.h"
#include "third_party/debian/testonly/tar_builder.h"

namespace dcfs::lane_rootfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::dcfs::tar_tree::TarBuilder;
using ::testing::ElementsAre;
using ::testing::ElementsAreArray;
using ::testing::IsEmpty;
using ::testing::UnorderedElementsAre;

constexpr char kMain[] = "/test/data/lane_rootfs_extract_static";
// The overflow user (user_namespaces(7)), which owns nothing in the guest.
constexpr uid_t kNobody = 65534;
// docs/plan/notes/lane-rootfs-trace-2026-10-30.md, "Events": one write each,
// under 500 bytes.
constexpr size_t kMaxLine = 500;

absl::Status WriteFile(const std::string &path, std::string_view text) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   syscalls::open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644));
  return syscalls::write(fd, text.data(), text.size()).status();
}

// One event line, its JSON object read as the flat map of names to values it
// is (every value a string but `got`, docs/plan/notes/lane-rootfs-trace-
// 2026-10-30.md, "Events"; no value holds a quote or a backslash).
std::map<std::string, std::string> Fields(std::string_view json) {
  std::map<std::string, std::string> fields;
  if (!json.starts_with('{') || !json.ends_with('}')) return fields;
  json = json.substr(1, json.size() - 2);
  for (std::string_view pair : absl::StrSplit(json, ',')) {
    const size_t colon = pair.find(':');
    if (colon == pair.npos) return {};
    std::string_view name = pair.substr(0, colon);
    std::string_view value = pair.substr(colon + 1);
    if (name.size() < 2 || !name.starts_with('"') || !name.ends_with('"')) {
      return {};
    }
    name = name.substr(1, name.size() - 2);
    if (value.size() >= 2 && value.starts_with('"') && value.ends_with('"')) {
      value = value.substr(1, value.size() - 2);
    }
    fields.emplace(name, value);
  }
  return fields;
}

class SweepTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const char *tmp = std::getenv("TEST_TMPDIR");
    ASSERT_NE(tmp, nullptr);
    dir_ = absl::StrCat(tmp, "/sweep.", syscalls::getpid());
    testonly::RemoveAll(dir_);
    ASSERT_THAT(syscalls::mkdir(dir_, 0755), IsOk());
    cache_ = dir_ + "/cache";
    hash_a_ = Tar("a", TarBuilder()
                           .Mode(0755)
                           .Dir("d")
                           .Dir("d/e")
                           .File("d/e/f", "a")
                           .File("g", "a"));
    hash_b_ = Tar("b", TarBuilder().Mode(0755).Dir("d").File("d/f", "b"));
  }

  void TearDown() override { testonly::RemoveAll(dir_); }

  // Writes <name>.tar and its .sha256 into the test's directory.
  std::string Tar(const std::string &name, const TarBuilder &builder) {
    const std::string tar = builder.Finish();
    const std::string hash = sha256::Hex(tar);
    EXPECT_THAT(WriteFile(Path(name + ".tar"), tar), IsOk());
    EXPECT_THAT(WriteFile(Path(name + ".tar.sha256"), hash + "  x.tar\n"),
                IsOk());
    return hash;
  }

  std::string Path(std::string_view name) const {
    return absl::StrCat(dir_, "/", name);
  }
  std::string Key(const std::string &hash) const {
    return absl::StrCat(cache_, "/", hash, "-v1");
  }
  // The key as the trace names it: its first 8 hex digits and the version.
  static std::string Short(const std::string &hash) {
    return absl::StrCat(hash.substr(0, 8), "-v1");
  }

  std::vector<std::string> Argv(const std::string &name, bool sweep) const {
    std::vector<std::string> argv = {
        "lane_rootfs_extract", "--tar=" + Path(name + ".tar"),
        "--sha256=" + Path(name + ".tar.sha256"), "--cache_root=" + cache_};
    if (sweep) argv.emplace_back("--sweep");
    return argv;
  }

  // What a run of the program did: its wait status and standard output.
  struct Ran {
    int wait_status = 0;
    std::string output;
  };

  // Starts the program on tar `name` (with --sweep if `sweep`) in an
  // environment that has `env` added, as `uid` if it is not root's, its
  // standard output into the file `out`.
  absl::StatusOr<pid_t> Start(
      const std::string &name, bool sweep,
      const std::vector<std::pair<std::string, std::string>> &env, uid_t uid,
      const std::string &out) {
    ASSIGN_OR_RETURN(pid_t pid, syscalls::fork());
    if (pid != 0) return pid;
    absl::StatusOr<FileDescriptor> fd =
        syscalls::open(out, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
    if (!fd.ok() || !syscalls::dup2(*fd, STDOUT_FILENO).ok()) {
      syscalls::_exit(125);
    }
    for (const auto &[var, value] : env) {
      if (::setenv(var.c_str(), value.c_str(), 1) != 0) syscalls::_exit(125);
    }
    if (uid != 0 && (!syscalls::setresgid(uid, uid, uid).ok() ||
                     !syscalls::setresuid(uid, uid, uid).ok())) {
      syscalls::_exit(125);
    }
    if (leftover_tmp_) {
      // The tmp name the program will use: its key's, with this pid.
      const std::string tmp = absl::StrCat(Key(name == "a" ? hash_a_ : hash_b_),
                                           ".tmp.", syscalls::getpid());
      if (!syscalls::mkdir(tmp, 0700).ok() ||
          !WriteFile(tmp + "/left", "x").ok()) {
        syscalls::_exit(125);
      }
    }
    (void)syscalls::execv(kMain, Argv(name, sweep));
    syscalls::_exit(127);
  }

  // Runs it to its end.
  absl::StatusOr<Ran> Run(
      const std::string &name, bool sweep,
      const std::vector<std::pair<std::string, std::string>> &env = {},
      uid_t uid = 0) {
    const std::string out = Path("stdout");
    ASSIGN_OR_RETURN(pid_t pid, Start(name, sweep, env, uid, out));
    Ran ran;
    RETURN_IF_ERROR(syscalls::waitpid(pid, &ran.wait_status, 0).status());
    ASSIGN_OR_RETURN(ran.output, testonly::ReadFileToString(out));
    return ran;
  }

  // Runs it and expects exit 0 and the key's directory on standard output.
  void Extract(
      const std::string &name, bool sweep,
      const std::vector<std::pair<std::string, std::string>> &env = {}) {
    absl::StatusOr<Ran> run = Run(name, sweep, env);
    ASSERT_THAT(run, IsOk());
    ASSERT_TRUE(WIFEXITED(run->wait_status)) << run->wait_status;
    ASSERT_EQ(WEXITSTATUS(run->wait_status), 0) << name;
    EXPECT_EQ(run->output, Key(name == "a" ? hash_a_ : hash_b_) + "\n");
  }

  std::vector<std::string> CacheNames() const {
    return testonly::ListDirectory(cache_).value_or(std::vector<std::string>());
  }

  static bool Exists(const std::string &path) {
    return syscalls::fstatat(DirFd::Cwd(), path, AT_SYMLINK_NOFOLLOW).ok();
  }

  // The lines of the trace file, each checked for its prefix and length, as
  // the maps of their fields.
  std::vector<std::map<std::string, std::string>> TraceLines(
      const std::string &path, std::string_view trace) const {
    absl::StatusOr<std::string> text = testonly::ReadFileToString(path);
    EXPECT_THAT(text, IsOk());
    std::vector<std::map<std::string, std::string>> lines;
    if (!text.ok()) return lines;
    const std::string prefix = absl::StrCat("DCFS-ROOTFS ", trace, " ");
    for (std::string_view line :
         absl::StrSplit(*text, '\n', absl::SkipEmpty())) {
      EXPECT_LT(line.size() + 1, kMaxLine) << line;
      EXPECT_TRUE(line.starts_with(prefix)) << line;
      if (!line.starts_with(prefix)) continue;
      lines.push_back(Fields(line.substr(prefix.size())));
      EXPECT_FALSE(lines.back().empty()) << line;
    }
    return lines;
  }

  static std::vector<std::string> Events(
      const std::vector<std::map<std::string, std::string>> &lines) {
    std::vector<std::string> events;
    for (const auto &line : lines) {
      events.push_back(line.contains("ev") ? line.at("ev") : "");
    }
    return events;
  }

  std::string dir_;
  std::string cache_;
  std::string hash_a_;
  std::string hash_b_;
  // Whether Start leaves a tmp of the run's own pid, as a crashed run with
  // that pid would.
  bool leftover_tmp_ = false;
};

TEST_F(SweepTest, AnUnheldKeyIsRetiredAndTheCurrentOneKept) {
  Extract("b", false);
  Extract("a", true);
  EXPECT_TRUE(Exists(Key(hash_a_)));
  EXPECT_FALSE(Exists(Key(hash_b_)));
  // The lock files stay (never unlinked); no trash is left.
  EXPECT_THAT(CacheNames(),
              UnorderedElementsAre(hash_a_ + "-v1", hash_a_ + "-v1.lock",
                                   hash_b_ + "-v1.lock", ".sweep.lock"));
  EXPECT_THAT(testonly::ReadFileToString(Key(hash_a_) + "/g"),
              IsOkAndHolds("a"));
}

TEST_F(SweepTest, AKeyAnotherHoldsIsNotRetired) {
  Extract("b", false);
  absl::StatusOr<FileDescriptor> held =
      syscalls::open(Key(hash_b_) + ".lock", O_RDONLY);
  ASSERT_THAT(held, IsOk());
  ASSERT_THAT(syscalls::flock(*held, LOCK_SH), IsOk());
  Extract("a", true);
  EXPECT_TRUE(Exists(Key(hash_b_)));
  EXPECT_THAT(testonly::ReadFileToString(Key(hash_b_) + "/d/f"),
              IsOkAndHolds("b"));
  for (const std::string &name : CacheNames()) {
    EXPECT_FALSE(name.starts_with("trash.")) << name;
  }
}

TEST_F(SweepTest, ABusySweepLockSkipsTheWholeSweep) {
  Extract("b", false);
  ASSERT_THAT(syscalls::mkdir(cache_ + "/trash.old000", 0700), IsOk());
  absl::StatusOr<FileDescriptor> global = syscalls::open(
      cache_ + "/.sweep.lock", O_RDONLY | O_CREAT | O_CLOEXEC, 0644);
  ASSERT_THAT(global, IsOk());
  ASSERT_THAT(syscalls::flock(*global, LOCK_EX), IsOk());
  Extract("a", true);
  EXPECT_TRUE(Exists(Key(hash_b_)));
  EXPECT_TRUE(Exists(cache_ + "/trash.old000"));
}

TEST_F(SweepTest, OldTrashAndCrashedTemporariesAreCollected) {
  ASSERT_THAT(syscalls::mkdir(cache_, 0755), IsOk());
  // A crashed sweep's trash, with a read-only tree in it; a crashed
  // extraction of b, whose key has its lock file; one of a, the key held.
  const std::string trash = cache_ + "/trash.old000";
  ASSERT_THAT(syscalls::mkdir(trash, 0700), IsOk());
  ASSERT_THAT(syscalls::mkdir(trash + "/t", 0700), IsOk());
  ASSERT_THAT(WriteFile(trash + "/t/f", "x"), IsOk());
  ASSERT_THAT(syscalls::chmod(trash + "/t", 0555), IsOk());
  const std::string tmp_b = Key(hash_b_) + ".tmp.99999";
  ASSERT_THAT(syscalls::mkdir(tmp_b, 0700), IsOk());
  ASSERT_THAT(WriteFile(tmp_b + "/f", "x"), IsOk());
  ASSERT_THAT(WriteFile(Key(hash_b_) + ".lock", ""), IsOk());
  const std::string tmp_a = Key(hash_a_) + ".tmp.99999";
  ASSERT_THAT(syscalls::mkdir(tmp_a, 0700), IsOk());
  Extract("a", true);
  EXPECT_THAT(CacheNames(),
              UnorderedElementsAre(hash_a_ + "-v1", hash_a_ + "-v1.lock",
                                   hash_a_ + "-v1.tmp.99999",
                                   hash_b_ + "-v1.lock", ".sweep.lock"));
}

// A user without root's override of permissions: a published tree's
// directory has no write bit, and rename(2) needs one to move a directory to
// another parent (EACCES: "oldpath is a directory and does not allow write
// permission (needed to update the .. entry)").
TEST_F(SweepTest, ASweepAsAUserRetiresAReadOnlyTree) {
  ASSERT_THAT(syscalls::fchownat(DirFd::Cwd(), dir_, kNobody, kNobody, 0),
              IsOk());
  const auto run_as_nobody = [&](const std::string &name, bool sweep) {
    absl::StatusOr<Ran> run = Run(name, sweep, {}, kNobody);
    ASSERT_THAT(run, IsOk());
    ASSERT_TRUE(WIFEXITED(run->wait_status)) << run->wait_status;
    EXPECT_EQ(WEXITSTATUS(run->wait_status), 0) << name;
  };
  run_as_nobody("b", false);
  ASSERT_TRUE(Exists(Key(hash_b_)));
  run_as_nobody("a", true);
  EXPECT_FALSE(Exists(Key(hash_b_)));
  EXPECT_TRUE(Exists(Key(hash_a_)));
}

TEST_F(SweepTest, ATracedColdEnsureWritesItsEvents) {
  const std::string trace = Path("trace");
  Extract("a", false,
          {{"DCFS_ROOTFS_TRACE", trace}, {"DCFS_ROOTFS_TRACE_NAME", "cold"}});
  const auto lines = TraceLines(trace, "cold");
  EXPECT_THAT(Events(lines),
              ElementsAre("lock_sh_attempt", "lock_sh", "ensure_probe",
                          "extract_mkdir", "extract", "extract", "extract",
                          "rename_publish", "use", "release_sh"));
  ASSERT_EQ(lines.size(), 10u);
  const std::string actor = lines[0].at("a");
  for (const auto &line : lines) EXPECT_EQ(line.at("a"), actor);
  EXPECT_EQ(lines[0].at("k"), Short(hash_a_));
  EXPECT_EQ(lines[1].at("k"), Short(hash_a_));
  EXPECT_EQ(lines[2].at("tree"), "0");
  const std::string tree = lines[3].at("tree");
  EXPECT_NE(tree, "0");
  EXPECT_EQ(lines[4].at("value"), "partial");
  EXPECT_EQ(lines[5].at("value"), "whole");
  EXPECT_EQ(lines[6].at("value"), "frozen");
  EXPECT_EQ(lines[7].at("res"), "success");
  for (size_t i : {4, 5, 6, 7, 8}) EXPECT_EQ(lines[i].at("tree"), tree) << i;
  // The lock is the lock file's own inode number.
  absl::StatusOr<struct stat> lock = syscalls::stat(Key(hash_a_) + ".lock");
  ASSERT_THAT(lock, IsOk());
  EXPECT_EQ(lines[1].at("lock"), absl::StrCat(lock->st_ino));
}

TEST_F(SweepTest, ATracedSweepWritesItsEvents) {
  Extract("b", false);
  Extract("a", false);
  const std::string trace = Path("trace");
  Extract("a", true,
          {{"DCFS_ROOTFS_TRACE", trace}, {"DCFS_ROOTFS_TRACE_NAME", "sweep"}});
  const auto lines = TraceLines(trace, "sweep");
  // The keys are tried in the order of their names (ListDirectory sorts
  // them, and a key's lock file is its name and a suffix): a's own try is
  // busy, b's gets, and b is retired (its tree, frozen, removed in three
  // phases).
  std::vector<std::string> want = {
      "lock_sh_attempt", "lock_sh",        "ensure_probe", "use",
      "lock_ex_try",     "old_trash_done", "mkdtemp"};
  const std::vector<std::string> b = {"lock_ex_try", "retire", "retire_done",
                                      "release_ex"};
  if (hash_b_ < hash_a_) want.insert(want.end(), b.begin(), b.end());
  want.emplace_back("lock_ex_try");
  if (hash_a_ < hash_b_) want.insert(want.end(), b.begin(), b.end());
  want.insert(want.end(),
              {"pass_done", "remove_trash_open", "remove_trash_child",
               "remove_trash_child", "remove_trash_child", "remove_trash_rmdir",
               "own_trash_done", "release_ex", "release_sh"});
  EXPECT_THAT(Events(lines), ElementsAreArray(want));
  std::vector<std::string> values;
  for (const auto &line : lines) {
    if (line.contains("ev") && line.at("ev") == "remove_trash_child") {
      values.push_back(line.at("value"));
      EXPECT_EQ(line.at("e"), Short(hash_b_));
    }
    if (line.contains("ev") && line.at("ev") == "retire") {
      EXPECT_EQ(line.at("e"), Short(hash_b_));
      EXPECT_EQ(line.at("res"), "success");
    }
  }
  EXPECT_THAT(values, ElementsAre("partial", "empty", "gone"));
  EXPECT_FALSE(Exists(Key(hash_b_)));
}

TEST_F(SweepTest, ACrashPointEndsTheRunAndFreesItsLock) {
  const std::string trace = Path("trace");
  absl::StatusOr<Ran> run =
      Run("a", false,
          {{"DCFS_ROOTFS_TRACE", trace},
           {"DCFS_ROOTFS_TRACE_NAME", "crash"},
           {"DCFS_LANE_ROOTFS_CRASH_AT", "extract_partial"}});
  ASSERT_THAT(run, IsOk());
  ASSERT_TRUE(WIFEXITED(run->wait_status)) << run->wait_status;
  EXPECT_NE(WEXITSTATUS(run->wait_status), 0);
  EXPECT_THAT(run->output, IsEmpty());
  const auto lines = TraceLines(trace, "crash");
  EXPECT_THAT(Events(lines),
              ElementsAre("lock_sh_attempt", "lock_sh", "ensure_probe",
                          "extract_mkdir", "extract", "crash"));
  // The partial tree stays, under the dead extractor's tmp name; its lock
  // went with it.
  ASSERT_FALSE(lines.empty());
  EXPECT_TRUE(Exists(Key(hash_a_) + ".tmp." + lines[0].at("a")));
  EXPECT_FALSE(Exists(Key(hash_a_)));
  absl::StatusOr<FileDescriptor> lock =
      syscalls::open(Key(hash_a_) + ".lock", O_RDONLY);
  ASSERT_THAT(lock, IsOk());
  EXPECT_THAT(syscalls::flock(*lock, LOCK_EX | LOCK_NB), IsOk());
  ASSERT_THAT(lock->Close(), IsOk());

  // A later sweep of another key's lane collects it, and a second crash
  // point, after a sweep's mkdtemp, leaves a trash directory a third sweep
  // collects as old trash.
  Extract("b", true);
  EXPECT_THAT(
      CacheNames(),
      UnorderedElementsAre(hash_a_ + "-v1.lock", hash_b_ + "-v1",
                           hash_b_ + "-v1.lock", ".sweep.lock", ".trace.lock"));
  run = Run("b", true,
            {{"DCFS_ROOTFS_TRACE", trace},
             {"DCFS_ROOTFS_TRACE_NAME", "crash"},
             {"DCFS_LANE_ROOTFS_CRASH_AT", "mkdtemp"}});
  ASSERT_THAT(run, IsOk());
  EXPECT_NE(WEXITSTATUS(run->wait_status), 0);
  std::vector<std::string> trash;
  for (const std::string &name : CacheNames()) {
    if (name.starts_with("trash.")) trash.push_back(name);
  }
  EXPECT_EQ(trash.size(), 1u);
  Extract("b", true);
  for (const std::string &name : CacheNames()) {
    EXPECT_FALSE(name.starts_with("trash.")) << name;
  }
}

// A tmp left with the run's own pid, as a crashed run with that pid leaves
// it: the run removes it before its mkdir. The model has no step for that
// (lane_rootfs_sweep_lock.tla, Crash: "Restart/own-PID stale-tmp cleanup is
// not modeled"), so the trace says it with an event of its own, which the
// checker cannot take: such a trace is rejected rather than passed.
TEST_F(SweepTest, ALeftoverTmpOfTheRunsOwnPidIsTraced) {
  ASSERT_THAT(syscalls::mkdir(cache_, 0755), IsOk());
  leftover_tmp_ = true;
  const std::string trace = Path("trace");
  Extract("a", false,
          {{"DCFS_ROOTFS_TRACE", trace}, {"DCFS_ROOTFS_TRACE_NAME", "left"}});
  const auto lines = TraceLines(trace, "left");
  ASSERT_THAT(Events(lines),
              ElementsAre("lock_sh_attempt", "lock_sh", "ensure_probe",
                          "stale_tmp", "extract_mkdir", "extract", "extract",
                          "extract", "rename_publish", "use", "release_sh"));
  EXPECT_EQ(lines[3].at("e"), Short(hash_a_) + ".tmp." + lines[0].at("a"));
  EXPECT_NE(lines[3].at("tree"), "0");
  EXPECT_FALSE(Exists(Key(hash_a_) + "/left"));
  EXPECT_THAT(testonly::ReadFileToString(Key(hash_a_) + "/g"),
              IsOkAndHolds("a"));
}

// A partial tree keeps its mark until every entry of it is gone, so a removal
// cut short (here by a mount point, whose rmdir(2) is EBUSY) leaves it
// partial, as the model's tree still is, and not whole.
TEST_F(SweepTest, ARemovalCutShortLeavesAPartialTreeMarkedPartial) {
  const std::string trace = Path("trace");
  absl::StatusOr<Ran> run =
      Run("a", false,
          {{"DCFS_ROOTFS_TRACE", trace},
           {"DCFS_ROOTFS_TRACE_NAME", "crash"},
           {"DCFS_LANE_ROOTFS_CRASH_AT", "extract_partial"}});
  ASSERT_THAT(run, IsOk());
  const auto lines = TraceLines(trace, "crash");
  ASSERT_FALSE(lines.empty());
  const std::string tmp_name =
      absl::StrCat(hash_a_, "-v1.tmp.", lines[0].at("a"));
  const std::string tmp = cache_ + "/" + tmp_name;
  ASSERT_THAT(syscalls::mkdir(tmp + "/m", 0700), IsOk());
  ASSERT_THAT(syscalls::mount("none", tmp + "/m", "tmpfs", 0, nullptr), IsOk());
  // A sweep of b's lane retires the tmp into its trash and stops there.
  run = Run("b", true);
  ASSERT_THAT(run, IsOk());
  EXPECT_NE(WEXITSTATUS(run->wait_status), 0);
  std::string left;
  for (const std::string &name : CacheNames()) {
    if (name.starts_with("trash.")) left = cache_ + "/" + name + "/" + tmp_name;
  }
  ASSERT_FALSE(left.empty());
  absl::StatusOr<struct stat> st = syscalls::stat(left);
  EXPECT_THAT(syscalls::umount2(left + "/m", 0), IsOk());
  ASSERT_THAT(st, IsOk());
  EXPECT_EQ(st->st_mode & 07777, S_ISVTX | 0710);
}

// A pause point (the race test's phase 3) holds the run there, its locks
// held, until the test lets it go (testonly/pause_gate.h).
TEST_F(SweepTest, APausePointHoldsTheRunUntilItsGateIsReleased) {
  absl::StatusOr<PauseGate> gate = PauseGate::Make(Path("pause"));
  ASSERT_THAT(gate, IsOk());
  const std::string trace = Path("trace");
  absl::StatusOr<pid_t> pid =
      Start("a", false,
            {{"DCFS_ROOTFS_TRACE", trace},
             {"DCFS_ROOTFS_TRACE_NAME", "pause"},
             {"DCFS_LANE_ROOTFS_PAUSE_AT", "use:" + gate->path()}},
            0, Path("stdout"));
  ASSERT_THAT(pid, IsOk());
  ASSERT_THAT(gate->Wait(*pid), IsOk());
  EXPECT_THAT(
      Events(TraceLines(trace, "pause")),
      ElementsAre("lock_sh_attempt", "lock_sh", "ensure_probe", "extract_mkdir",
                  "extract", "extract", "extract", "rename_publish", "use"));
  absl::StatusOr<FileDescriptor> lock =
      syscalls::open(Key(hash_a_) + ".lock", O_RDONLY);
  ASSERT_THAT(lock, IsOk());
  EXPECT_THAT(syscalls::flock(*lock, LOCK_EX | LOCK_NB),
              StatusIs(absl::StatusCode::kUnavailable));
  ASSERT_THAT(gate->Release(), IsOk());
  int status = 0;
  ASSERT_THAT(syscalls::waitpid(*pid, &status, 0), IsOkAndHolds(*pid));
  EXPECT_TRUE(WIFEXITED(status) && WEXITSTATUS(status) == 0) << status;
  EXPECT_EQ(Events(TraceLines(trace, "pause")).back(), "release_sh");
}

// A run that ends before its pause point (one at `global`, which a run
// without --sweep never reaches) ends the test's wait at once.
TEST_F(SweepTest, ARunThatEndsBeforeItsPausePointEndsTheWait) {
  absl::StatusOr<PauseGate> gate = PauseGate::Make(Path("pause"));
  ASSERT_THAT(gate, IsOk());
  absl::StatusOr<pid_t> pid =
      Start("a", false,
            {{"DCFS_ROOTFS_TRACE", Path("trace")},
             {"DCFS_LANE_ROOTFS_PAUSE_AT", "global:" + gate->path()}},
            0, Path("stdout"));
  ASSERT_THAT(pid, IsOk());
  EXPECT_THAT(gate->Wait(*pid),
              StatusIs(absl::StatusCode::kFailedPrecondition));
  int status = 0;
  ASSERT_THAT(syscalls::waitpid(*pid, &status, 0), IsOkAndHolds(*pid));
  EXPECT_TRUE(WIFEXITED(status) && WEXITSTATUS(status) == 0) << status;
}

TEST_F(SweepTest, WithoutATraceACrashPointIsNotTaken) {
  absl::StatusOr<Ran> run =
      Run("a", false, {{"DCFS_LANE_ROOTFS_CRASH_AT", "extract_partial"}});
  ASSERT_THAT(run, IsOk());
  EXPECT_EQ(WEXITSTATUS(run->wait_status), 0);
  EXPECT_TRUE(Exists(Key(hash_a_)));
}

}  // namespace
}  // namespace dcfs::lane_rootfs
