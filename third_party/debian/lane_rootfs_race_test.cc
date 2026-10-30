// SPDX-License-Identifier: MIT
// The real-trace test of the lane-rootfs protocol: extractors, lanes and
// sweepers of the testonly program race as processes on one cache root, each
// round's trace is read for the features below and copied to the console, and
// //third_party/debian:lane_rootfs_race_test checks it with TLC against
// formal/LaneRootfsTrace.tla. The rounds' phases, and why each feature must
// occur, are in docs/plan/notes/lane-rootfs-trace-2026-10-30.md ("The race
// test"); a run that raced nothing is no answer
// (docs/rules/process/fail-no-answer.md). The fault and BusyGlobal cases copy
// one round, which the checker (or the model without the global lock) must
// reject.
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdlib>
#include <iostream>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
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
using ::dcfs::tar_tree::TarBuilder;

constexpr char kMain[] = "/test/data/lane_rootfs_extract_static";
// How much of a round runs and how big its tars are: the size of the
// experiment, which each test picks. Every round runs, all of them (a fixed
// experiment, not a retry). The phases are those of the design note, "The race
// test" (docs/plan/notes/lane-rootfs-trace-2026-10-30.md).
struct Shape {
  enum class Cleanup { kNone, kShort, kFull };

  int rounds;
  // The tars' size, a choice: in the full race enough members that an
  // extraction or a removal spans several scheduler ticks of the guest, so
  // that the processes of phase 1 interleave.
  int dirs;
  int files_per_dir;
  bool old_b;        // phase 0: a lane of b runs (b is an old version), else
                     // the test makes b's lock file as it makes a's
  bool free_race;    // phase 1
  Cleanup cleanup;   // phase 2: the crashes and what a later sweep collects
  bool loser;        // a lane that loses the publish, held so that it does
  bool held_key;     // phase 3: a busy key of another
  bool held_global;  // phase 3: a busy global
};

// The full race: phases 2 and 3 make the crashes, the busy key of another and
// the busy global certain in every round; more rounds race phase 1 more
// often. Two rounds, of 293 and 296 events, are the real-trace test
// //third_party/debian:lane_rootfs_race_test (TLC took 10 min 43 s and 10 min
// 44 s for them, 1300 s the whole test, in the latest run; three rounds took
// 2885 s in an earlier one, too near the 3600 s limit of the longest timeout).
constexpr Shape kFullShape = {.rounds = 2,
                              .dirs = 20,
                              .files_per_dir = 20,
                              .old_b = true,
                              .free_race = true,
                              .cleanup = Shape::Cleanup::kFull,
                              .loser = false,
                              .held_key = true,
                              .held_global = true};
// The small race, for the checker in presubmit: one round of real processes,
// each phase held or run one at a time, so that every feature is certain and
// the trace is 107 events, not the full round's 293 or 296 (TLC 51 s, the test
// 60 s, in the latest run). The test "CorrectSmall" below requires every
// feature of the full race: a winner (phase 0's lane of b), the crash, its
// leftover tmp collected and a retire ENOENT (the short phase 2: a lane of a
// crashes after its first member, and a sweeper of b retires the absent a and
// the tmp), an EEXIST loser (held, where phase 1's free race gives one only
// sometimes), a busy key of another and the busy global (phase 3). What it
// lacks is the free race itself, and so its chance interleavings.
constexpr Shape kSmallShape = {.rounds = 1,
                               .dirs = 2,
                               .files_per_dir = 2,
                               .old_b = true,
                               .free_race = false,
                               .cleanup = Shape::Cleanup::kShort,
                               .loser = true,
                               .held_key = true,
                               .held_global = true};
// The witnesses of a known bug need one violation each, in the least that
// shows it: a sweeper of a held with the sweep lock while a sweeper of b tries
// it (two sweeps overlap, or a busy global try), or a lane of a held after
// its use while a sweeper of b runs (a sweep gets a key a lane holds).
constexpr Shape kGlobalWitnessShape = {.rounds = 1,
                                       .dirs = 2,
                                       .files_per_dir = 2,
                                       .old_b = false,
                                       .free_race = false,
                                       .cleanup = Shape::Cleanup::kNone,
                                       .loser = false,
                                       .held_key = false,
                                       .held_global = true};
constexpr Shape kKeyWitnessShape = {.rounds = 1,
                                    .dirs = 2,
                                    .files_per_dir = 2,
                                    .old_b = false,
                                    .free_race = false,
                                    .cleanup = Shape::Cleanup::kNone,
                                    .loser = false,
                                    .held_key = true,
                                    .held_global = false};
// docs/plan/notes/lane-rootfs-trace-2026-10-30.md, "Events".
constexpr size_t kMaxLine = 500;
constexpr std::string_view kPrefix = "DCFS-ROOTFS ";

using Line = std::map<std::string, std::string>;

absl::Status WriteFile(const std::string &path, std::string_view text) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   syscalls::open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644));
  return syscalls::write(fd, text.data(), text.size()).status();
}

// A line's JSON object as its flat map of names to values (as in
// lane_rootfs_sweep_test.cc; no value holds a quote, a comma or a colon).
Line Fields(std::string_view json) {
  Line fields;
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

std::string Get(const Line &line, const std::string &name) {
  const auto it = line.find(name);
  return it == line.end() ? "" : it->second;
}

// What the trace of the correct build shows, over all rounds.
struct Features {
  int winners = 0;         // rename_publish success
  int losers = 0;          // rename_publish EEXIST
  int busy_key_other = 0;  // a busy key try of a key the sweeper does not hold
  int busy_key_own = 0;    // the sweeper's own key
  int busy_global = 0;     // a busy try of the sweep lock
  int crashes = 0;
  int crash_collected = 0;  // a crashed actor's trash or tmp, taken by another
  int retire_enoent = 0;
  int retire_enotempty = 0;
};

// Adds the features one round's trace `lines` show to `f`.
void Count(const std::vector<Line> &lines, Features &f) {
  std::map<std::string, std::string> own_key;
  std::set<std::string> crashed;
  std::map<std::string, std::string> trash_of;  // trash path -> its creator
  for (const Line &line : lines) {
    const std::string ev = Get(line, "ev");
    const std::string a = Get(line, "a");
    if (ev == "lock_sh") own_key[a] = Get(line, "k");
    if (ev == "rename_publish") {
      f.winners += Get(line, "res") == "success";
      f.losers += Get(line, "res") == "EEXIST";
    }
    if (ev == "lock_ex_try" && Get(line, "got") == "false") {
      if (Get(line, "scope") == "sweep") {
        ++f.busy_global;
      } else if (Get(line, "k") == own_key[a]) {
        ++f.busy_key_own;
      } else {
        ++f.busy_key_other;
      }
    }
    if (ev == "mkdtemp" && Get(line, "res") == "success") {
      trash_of[Get(line, "p")] = a;
    }
    if (ev == "crash") {
      ++f.crashes;
      crashed.insert(a);
    }
    if (ev == "remove_trash_open") {
      const auto it = trash_of.find(Get(line, "p"));
      f.crash_collected += it != trash_of.end() && it->second != a &&
                           crashed.contains(it->second);
    }
    if (ev == "retire") {
      const std::string res = Get(line, "res");
      f.retire_enoent += res == "ENOENT";
      f.retire_enotempty += res == "ENOTEMPTY";
      const std::string e = Get(line, "e");
      const size_t tmp = e.find(".tmp.");
      f.crash_collected += res == "success" && tmp != e.npos &&
                           crashed.contains(e.substr(tmp + 5));
    }
  }
}

// Whether a round's trace shows the fault: a sweep that got the global lock
// while another sweeper held it (no_global); a key try that got the key while
// an actor held it shared, or a lane's shared lock taken while a sweep's try
// got the key (no_key_lock: no flock stops either).
bool ShowsFault(const std::vector<Line> &lines, std::string_view fault) {
  std::set<std::string> sweeping;
  std::map<std::string, std::set<std::string>> holders;
  std::map<std::string, std::string> held;
  std::map<std::string, std::set<std::string>> exclusive;
  for (const Line &line : lines) {
    const std::string ev = Get(line, "ev");
    const std::string a = Get(line, "a");
    if (ev == "lock_sh") {
      held[a] = Get(line, "k");
      if (fault == "no_key_lock" && !exclusive[held[a]].empty()) return true;
      holders[held[a]].insert(a);
    }
    if (ev == "release_ex" && Get(line, "scope") == "key") {
      exclusive[Get(line, "k")].erase(a);
    }
    if (ev == "release_sh" || ev == "crash") holders[held[a]].erase(a);
    if (ev == "crash" ||
        (ev == "release_ex" && Get(line, "scope") == "sweep")) {
      sweeping.erase(a);
    }
    if (ev != "lock_ex_try" || Get(line, "got") != "true") continue;
    if (Get(line, "scope") == "sweep") {
      if (fault == "no_global" && !sweeping.empty()) return true;
      sweeping.insert(a);
    } else if (fault == "no_key_lock" && !holders[Get(line, "k")].empty()) {
      return true;
    } else {
      exclusive[Get(line, "k")].insert(a);
    }
  }
  return false;
}

// One process of a round.
struct Actor {
  std::string tar;  // "a" or "b"
  bool sweep = false;
  std::string crash;  // DCFS_LANE_ROOTFS_CRASH_AT, or ""
  std::string pause;  // the point of DCFS_LANE_ROOTFS_PAUSE_AT, or ""
};

class Race {
 public:
  Race(std::string fault, const Shape &shape)
      : fault_(std::move(fault)), shape_(shape) {}

  absl::Status SetUp() {
    const char *tmp = std::getenv("TEST_TMPDIR");
    if (tmp == nullptr) return absl::FailedPreconditionError("no TEST_TMPDIR");
    dir_ = absl::StrCat(tmp, "/race.", syscalls::getpid());
    testonly::RemoveAll(dir_);
    RETURN_IF_ERROR(syscalls::mkdir(dir_, 0755));
    for (const std::string name : {"a", "b"}) {
      TarBuilder tar;
      tar.Mode(0755);
      for (int d = 0; d < shape_.dirs; ++d) {
        const std::string sub = absl::StrCat("d", d);
        tar.Dir(sub);
        for (int i = 0; i < shape_.files_per_dir; ++i) {
          tar.File(absl::StrCat(sub, "/f", i), absl::StrCat(name, d, ".", i));
        }
      }
      const std::string bytes = tar.Finish();
      hash_[name] = sha256::Hex(bytes);
      RETURN_IF_ERROR(WriteFile(Path(name + ".tar"), bytes));
      RETURN_IF_ERROR(
          WriteFile(Path(name + ".tar.sha256"), hash_[name] + "  x.tar\n"));
    }
    return absl::OkStatus();
  }

  // Runs round `round` and returns its trace's lines (the raw text and the
  // parsed fields), each checked for its prefix and length.
  absl::Status Round(int round, std::vector<std::string> &raw,
                     std::vector<Line> &lines) {
    cache_ = Path(absl::StrCat("cache", round));
    trace_ = Path(absl::StrCat("trace", round));
    name_ = absl::StrCat("r", round);
    RETURN_IF_ERROR(syscalls::mkdir(cache_, 0755));
    // Phase 0: a's lock file, then b's first lane (or its lock file).
    RETURN_IF_ERROR(
        WriteFile(absl::StrCat(cache_, "/", hash_["a"], "-v1.lock"), ""));
    if (shape_.old_b) {
      RETURN_IF_ERROR(RunAll({{.tar = "b"}}, false));
    } else {
      RETURN_IF_ERROR(
          WriteFile(absl::StrCat(cache_, "/", hash_["b"], "-v1.lock"), ""));
    }
    // Phase 1: the race. The crash points cycle with the round.
    const std::vector<std::string> lane_crash = {
        "extract_whole", "extract_frozen", "publish", "loser_partial"};
    const std::vector<std::string> sweep_crash = {"retire", "trash_child",
                                                  "key_try", "global"};
    if (shape_.free_race) {
      RETURN_IF_ERROR(RunAll(
          {
              {.tar = "a", .crash = lane_crash[round % lane_crash.size()]},
              {.tar = "a"},
              {.tar = "a"},
              {.tar = "a"},
              {.tar = "a",
               .sweep = true,
               .crash = sweep_crash[round % sweep_crash.size()]},
              {.tar = "a", .sweep = true},
              {.tar = "b", .sweep = true},
              {.tar = "b", .sweep = true},
              {.tar = "b", .sweep = true},
          },
          true));
    }
    // Phase 2, one at a time.
    if (shape_.cleanup == Shape::Cleanup::kFull) {
      for (const Actor &actor : std::vector<Actor>{
               {.tar = "b", .sweep = true},
               {.tar = "a", .crash = "extract_partial"},
               {.tar = "b", .sweep = true},
               {.tar = "a", .sweep = true, .crash = "mkdtemp"},
               {.tar = "b", .sweep = true},
           }) {
        RETURN_IF_ERROR(RunAll({actor}, false));
      }
    } else if (shape_.cleanup == Shape::Cleanup::kShort) {
      for (const Actor &actor : std::vector<Actor>{
               {.tar = "a", .crash = "extract_partial"},
               {.tar = "b", .sweep = true},
           }) {
        RETURN_IF_ERROR(RunAll({actor}, false));
      }
    }
    // Where no sweeper has published a (it is absent after phase 2): a lane of
    // a held before its rename while another lane of a publishes, so that the
    // held one loses (EEXIST).
    if (shape_.loser) {
      RETURN_IF_ERROR(
          RunHeld({.tar = "a", .pause = "extract_frozen"}, {.tar = "a"}));
    }
    // Phase 3: a lane of a held after its use while a sweeper of b runs
    // (a's key busy for another), then a sweeper of a held with the sweep
    // lock while a sweeper of b tries it (busy global).
    if (shape_.held_key) {
      RETURN_IF_ERROR(
          RunHeld({.tar = "a", .pause = "use"}, {.tar = "b", .sweep = true}));
    }
    if (shape_.held_global) {
      RETURN_IF_ERROR(RunHeld({.tar = "a", .sweep = true, .pause = "global"},
                              {.tar = "b", .sweep = true}));
    }
    ASSIGN_OR_RETURN(std::string text, testonly::ReadFileToString(trace_));
    const std::string prefix = absl::StrCat(kPrefix, name_, " ");
    for (std::string_view line :
         absl::StrSplit(text, '\n', absl::SkipEmpty())) {
      if (line.size() + 1 >= kMaxLine || !line.starts_with(prefix)) {
        return absl::InternalError(absl::StrCat("bad trace line: ", line));
      }
      Line fields = Fields(line.substr(prefix.size()));
      if (fields.empty()) {
        return absl::InternalError(absl::StrCat("unparsed line: ", line));
      }
      raw.emplace_back(line.substr(prefix.size()));
      lines.push_back(std::move(fields));
    }
    return absl::OkStatus();
  }

 private:
  std::string Path(std::string_view name) const {
    return absl::StrCat(dir_, "/", name);
  }

  // Runs `held` until its pause point, then `other` to its end, then lets
  // `held` go on and waits for it.
  absl::Status RunHeld(const Actor &held, const Actor &other) {
    const std::string fifo = Path("pause");
    testonly::RemoveAll(fifo);
    ASSIGN_OR_RETURN(PauseGate gate, PauseGate::Make(fifo));
    ASSIGN_OR_RETURN(pid_t pid, syscalls::fork());
    if (pid == 0) Exec(held, "", false);
    // Returns once `held` is at its pause point, or fails at once if it
    // ended first.
    absl::Status result = gate.Wait(pid);
    if (result.ok()) result = RunAll({other}, false);
    RETURN_IF_ERROR(gate.Release());
    int status = 0;
    RETURN_IF_ERROR(syscalls::waitpid(pid, &status, 0).status());
    if (result.ok() && fault_.empty() &&
        !(WIFEXITED(status) && WEXITSTATUS(status) == 0)) {
      result = absl::InternalError(
          absl::StrCat("held actor ", pid, " ended with status ", status));
    }
    return result;
  }

  // Starts every actor, all held at a lock barrier until all are forked (when
  // `barrier`), and waits for them. An actor without a crash point must exit
  // 0, one with one 0 or by the crash its trace shows (checked by the caller's
  // features); under a fault, exits are not checked.
  absl::Status RunAll(const std::vector<Actor> &actors, bool barrier) {
    const std::string gate = Path("barrier");
    ASSIGN_OR_RETURN(
        FileDescriptor held,
        syscalls::open(gate, O_RDONLY | O_CREAT | O_CLOEXEC, 0644));
    if (barrier) RETURN_IF_ERROR(syscalls::flock(held, LOCK_EX));
    std::vector<std::pair<pid_t, const Actor *>> children;
    for (const Actor &actor : actors) {
      ASSIGN_OR_RETURN(pid_t pid, syscalls::fork());
      if (pid == 0) Exec(actor, gate, barrier);
      children.emplace_back(pid, &actor);
    }
    RETURN_IF_ERROR(syscalls::flock(held, LOCK_UN));
    absl::Status result;
    for (const auto &[pid, actor] : children) {
      int status = 0;
      RETURN_IF_ERROR(syscalls::waitpid(pid, &status, 0).status());
      const bool clean = WIFEXITED(status) && WEXITSTATUS(status) == 0;
      if (!clean && actor->crash.empty() && fault_.empty() && result.ok()) {
        result = absl::InternalError(absl::StrCat(
            "actor ", pid, " (tar ", actor->tar, actor->sweep ? ", sweep" : "",
            ") ended with status ", status));
      }
    }
    return result;
  }

  [[noreturn]] void Exec(const Actor &actor, const std::string &gate,
                         bool barrier) {
    if (barrier) {
      // Its own open: the parent's descriptor would share the parent's lock
      // (flock(2): duplicates "refer to the same lock").
      absl::StatusOr<FileDescriptor> wait =
          syscalls::open(gate, O_RDONLY | O_CLOEXEC);
      if (!wait.ok() || !syscalls::flock(*wait, LOCK_SH).ok()) {
        syscalls::_exit(125);
      }
    }
    absl::StatusOr<FileDescriptor> null =
        syscalls::open("/dev/null", O_WRONLY | O_CLOEXEC);
    if (!null.ok() || !syscalls::dup2(*null, STDOUT_FILENO).ok()) {
      syscalls::_exit(125);
    }
    const std::vector<std::pair<std::string, std::string>> env = {
        {"DCFS_ROOTFS_TRACE", trace_},
        {"DCFS_ROOTFS_TRACE_NAME", name_},
        {"DCFS_LANE_ROOTFS_CRASH_AT", actor.crash},
        {"DCFS_LANE_ROOTFS_PAUSE_AT",
         actor.pause.empty() ? "" : actor.pause + ":" + Path("pause")},
        {"DCFS_LANE_ROOTFS_FAULT", fault_},
    };
    for (const auto &[var, value] : env) {
      if (!value.empty() && ::setenv(var.c_str(), value.c_str(), 1) != 0) {
        syscalls::_exit(125);
      }
    }
    std::vector<std::string> argv = {
        "lane_rootfs_extract", "--tar=" + Path(actor.tar + ".tar"),
        "--sha256=" + Path(actor.tar + ".tar.sha256"),
        "--cache_root=" + cache_};
    if (actor.sweep) argv.emplace_back("--sweep");
    (void)syscalls::execv(kMain, argv);
    syscalls::_exit(127);
  }

  std::string fault_;
  Shape shape_;
  std::string dir_;
  std::map<std::string, std::string> hash_;
  std::string cache_;
  std::string trace_;
  std::string name_;
};

// The console: the guest's serial log, which the checker reads. One write
// per line, as the recorder writes them.
absl::Status ToConsole(const std::string &trace,
                       const std::vector<std::string> &raw) {
  ASSIGN_OR_RETURN(FileDescriptor console,
                   syscalls::open("/dev/console", O_WRONLY | O_NOCTTY));
  for (const std::string &json : raw) {
    const std::string line = absl::StrCat(kPrefix, trace, " ", json, "\n");
    RETURN_IF_ERROR(
        syscalls::write(console, line.data(), line.size()).status());
  }
  return absl::OkStatus();
}

// Runs `shape`'s rounds of the correct build, copies each trace to the
// console, and fails unless together they show every feature.
void RunCorrect(const Shape &shape) {
  Race race("", shape);
  ASSERT_THAT(race.SetUp(), IsOk());
  Features f;
  for (int round = 0; round < shape.rounds; ++round) {
    std::vector<std::string> raw;
    std::vector<Line> lines;
    ASSERT_THAT(race.Round(round, raw, lines), IsOk()) << "round " << round;
    Features here;
    Count(lines, here);
    ASSERT_THAT(ToConsole(absl::StrCat("r", round), raw), IsOk());
    for (auto [total, part] : {std::pair{&f.winners, here.winners},
                               {&f.losers, here.losers},
                               {&f.busy_key_other, here.busy_key_other},
                               {&f.busy_key_own, here.busy_key_own},
                               {&f.busy_global, here.busy_global},
                               {&f.crashes, here.crashes},
                               {&f.crash_collected, here.crash_collected},
                               {&f.retire_enoent, here.retire_enoent},
                               {&f.retire_enotempty, here.retire_enotempty}}) {
      *total += part;
    }
    std::cout << "round " << round << ": " << lines.size() << " lines, "
              << here.winners << " winners, " << here.losers << " losers, "
              << here.busy_key_other << " busy keys of another, "
              << here.busy_key_own << " own busy keys, " << here.busy_global
              << " busy global, " << here.crashes << " crashes, "
              << here.crash_collected << " crash leftovers collected, "
              << here.retire_enoent << " retire ENOENT, "
              << here.retire_enotempty << " retire ENOTEMPTY\n";
  }
  EXPECT_GT(f.winners, 0);
  EXPECT_GT(f.losers, 0);
  EXPECT_GT(f.busy_key_other, 0);
  EXPECT_GT(f.busy_global, 0);
  EXPECT_GT(f.crashes, 0);
  EXPECT_GT(f.crash_collected, 0);
  EXPECT_GT(f.retire_enoent, 0);
  // Correct locks never retire into an occupied destination.
  EXPECT_EQ(f.retire_enotempty, 0);
}

// All rounds of the full race.
TEST(LaneRootfsRace, Correct) { RunCorrect(kFullShape); }

// The small race: the same features, so the same checker, in a fraction of
// the time (kSmallShape).
TEST(LaneRootfsRace, CorrectSmall) { RunCorrect(kSmallShape); }

// The correct build's round with a busy global try, alone, as trace
// "busy_global": //third_party/debian:lane_rootfs_race_model_no_global_test
// checks it against the model without the global lock (BugNoGlobal), whose
// sweep always gets, so that model must reject it at that try.
TEST(LaneRootfsRace, BusyGlobal) {
  Race race("", kGlobalWitnessShape);
  ASSERT_THAT(race.SetUp(), IsOk());
  bool shown = false;
  for (int round = 0; round < kGlobalWitnessShape.rounds; ++round) {
    std::vector<std::string> raw;
    std::vector<Line> lines;
    ASSERT_THAT(race.Round(round, raw, lines), IsOk()) << "round " << round;
    Features here;
    Count(lines, here);
    if (!shown && here.busy_global > 0) {
      ASSERT_THAT(ToConsole("busy_global", raw), IsOk());
      shown = true;
    }
  }
  EXPECT_TRUE(shown) << "no round had a busy global try";
}

void RunFault(const std::string &fault, const Shape &shape) {
  Race race(fault, shape);
  ASSERT_THAT(race.SetUp(), IsOk());
  bool shown = false;
  for (int round = 0; round < shape.rounds; ++round) {
    std::vector<std::string> raw;
    std::vector<Line> lines;
    ASSERT_THAT(race.Round(round, raw, lines), IsOk()) << "round " << round;
    Features here;
    Count(lines, here);
    std::cout << "round " << round << ": " << lines.size() << " lines, "
              << here.busy_global << " busy global, " << here.busy_key_other
              << " busy keys of another\n";
    if (!shown && ShowsFault(lines, fault)) {
      ASSERT_THAT(ToConsole("fault", raw), IsOk());
      std::cout << "round " << round << " shows " << fault << "\n";
      shown = true;
    }
  }
  EXPECT_TRUE(shown) << "no round showed " << fault;
}

// The sweep takes no global lock: two sweeps overlap.
TEST(LaneRootfsRace, FaultNoGlobal) {
  RunFault("no_global", kGlobalWitnessShape);
}

// The sweep takes no key lock: it retires a key a lane holds.
TEST(LaneRootfsRace, FaultNoKeyLock) {
  RunFault("no_key_lock", kKeyWitnessShape);
}

}  // namespace
}  // namespace dcfs::lane_rootfs
