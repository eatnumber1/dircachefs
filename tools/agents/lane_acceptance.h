// SPDX-License-Identifier: MIT
// The logic of lane_acceptance, the host-only acceptance check of the lane
// sandbox (docs/plan/notes/lane-acceptance-2026-10-28.md): what each check
// asks of a Runner (a way to run a command in the sandbox), how the answers
// are judged, and the rules the check keeps because a property that exists
// only on the host is checked on the host: as the ordinary user, writing only
// its own scratch, opt-in, triggered by its inputs changing, recording the
// commit and the result. Nothing here starts a process or needs root: the
// production Runner is lane_acceptance_runner.h, so these tests run in a
// guest with a fake one.

#ifndef TOOLS_AGENTS_LANE_ACCEPTANCE_H_
#define TOOLS_AGENTS_LANE_ACCEPTANCE_H_

#include <sys/types.h>

#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs::lane_acceptance {

// The descriptor number the sandbox's status stream is given as. 3 or more
// (lane_sandbox.h, Config::json_status_fd); 9 is the number the guest test
// uses too.
inline constexpr int kStatusFd = 9;

// --- The rules of a host-only check ---------------------------------------

// Refuses root: the check is the ordinary user's, and what it finds (the user
// namespace, the ids, the /dev/kvm access) is only true of one.
absl::Status CheckInvokingUser(uid_t uid);

// Makes the scratch directory, `parent`/dcfs-lane-acceptance.XXXXXX, mode
// 0700, and returns its path. `parent` must be an absolute path to a
// directory that `uid` owns, or a sticky one such as /tmp (where mkdtemp(3)
// makes a directory only its maker can rename or remove), and must not lead
// into any of `forbidden_roots` (the workspace, the shared caches): where it
// leads, as realpath(3) says, not how it is spelled.
absl::StatusOr<std::string> MakeScratch(
    std::string_view parent, uid_t uid,
    std::span<const std::string> forbidden_roots);

// Where everything the check writes goes: all of it below the scratch.
struct Layout {
  std::string lane;         // the throwaway lane
  std::string bazel_cache;  // the launcher's default is the user's own
  std::string gate_slots;   // the launcher's default is the host gates' own
};

// Makes the three directories of the layout in `scratch` (which must exist) and
// returns their paths. A directory that is already there is an error: a second
// layout in a scratch would share the first one's state.
absl::StatusOr<Layout> MakeLayout(std::string_view scratch);

// The names in the directory `dir` except "." and "..", sorted. A missing
// directory is kNotFound.
absl::StatusOr<std::vector<std::string>> ListDirectory(std::string_view dir);

// Removes the tree at `path` if there is one, making each directory writable
// first and not following a link. Best effort: a failure here never hides the
// error that led to it.
void RemoveTree(std::string_view path);

// The names in `dir`, each with its mtime in nanoseconds (not recursive: the
// workspace holds .git and the bazel-* trees, which a walk would pay for).
using DirectorySnapshot = std::map<std::string, int64_t>;
absl::StatusOr<DirectorySnapshot> SnapshotDirectory(std::string_view dir);
// What differs between two snapshots: "added NAME", "removed NAME", "changed
// NAME", in name order.
std::vector<std::string> Changes(const DirectorySnapshot &before,
                                 const DirectorySnapshot &after);

// --- Inputs, staleness and the record ---------------------------------------

// The digest of the inputs, each a name and the hex hash of its contents (the
// launcher, the pinned bubblewrap, this binary): 64 hex digits that change
// when a name, a hash or the set changes.
std::string InputDigest(
    std::span<const std::pair<std::string, std::string>> inputs);

// Whether the tree the commit is read from had changes (`git status
// --porcelain` not empty) when the check ran. kUnknown is only what a
// `lane_acceptance/1` line says: it did not record it.
enum class Tree { kUnknown, kClean, kDirty };

// The result of a record: kFailDirty is "every check that gives a verdict
// passed, on a dirty tree, without --allow_dirty": not a pass, for the commit
// does not say what ran.
enum class Result { kPass, kFail, kFailDirty };

struct Record {
  std::string commit;          // 40 or 64 lower-case hex digits
  Tree tree = Tree::kUnknown;  // FormatRecord refuses it unset
  bool allow_dirty = false;    // --allow_dirty was given
  std::string digest;          // InputDigest
  std::string date;            // UTC, 2026-10-28T12:00:00Z
  Result result = Result::kFail;
  // Each check's name and value (the outcome, or for a recorded answer the
  // answer: opened, EACCES, ENOENT).
  std::vector<std::pair<std::string, std::string>> checks;
};

// One line, without the line end: `lane_acceptance/2 commit=... tree=clean|
// dirty [allow_dirty=1] digest=... date=... result=PASS|FAIL|FAIL-DIRTY
// checks=name:value,...`. Refuses a field that the parser would not read back,
// a record whose tree is kUnknown, and one that says PASS on a dirty tree
// without allow_dirty (or FAIL-DIRTY on any other), and allow_dirty on a clean
// tree (no exception was used).
absl::StatusOr<std::string> FormatRecord(const Record &record);
// Reads `lane_acceptance/2` lines and the older `lane_acceptance/1` ones (no
// tree field: tree is kUnknown, allow_dirty false, result PASS or FAIL).
absl::StatusOr<Record> ParseRecord(std::string_view line);
// The last line of a record file that parses, if any.
std::optional<Record> LastRecord(std::string_view contents);
// Whether the check should run again: no record, one made on other inputs, or
// one that is FAIL-DIRTY (it checked nothing a commit names). A record of
// either format, PASS or FAIL, with the digest is current.
bool IsStale(const std::optional<Record> &last, std::string_view digest);

// --- The workspace the commit is read from
// ------------------------------------

struct WorkspaceState {
  std::string commit;  // HEAD, or what --commit named
  bool clean = false;  // `git status --porcelain` printed nothing
};

// "What commit is this, and is the tree clean". The production implementation
// asks git in the workspace; a test's answers from a table. A failure to run
// git is an error, never "clean".
class Workspace {
 public:
  virtual ~Workspace() = default;
  virtual absl::StatusOr<WorkspaceState> State() = 0;

 protected:
  Workspace() = default;
  Workspace(const Workspace &) = default;
  Workspace &operator=(const Workspace &) = default;
  Workspace(Workspace &&) = default;
  Workspace &operator=(Workspace &&) = default;
};

// --- Running commands in the sandbox -----------------------------------------

struct Request {
  std::string name;  // the check asking
  std::vector<std::string> command;
  bool kvm = false;            // /dev/kvm is bound (--devices)
  bool status_stream = false;  // --json_status_fd=kStatusFd; read back
};

struct Response {
  // The command's status; 128+N if the launcher exited that way for a payload
  // killed by signal N; -N if the launcher itself was killed by signal N.
  int exit_status = -1;
  std::string output;  // standard output and error, interleaved
  std::string status_stream;
};

// What the kill path saw: SIGKILL of the launcher, and the processes below it
// as /proc showed them before.
struct KillReport {
  size_t watched = 0;
  size_t survivors = 0;
  bool launcher_killed = false;
  // Processes below the launcher that were alive but could not be watched
  // (no pidfd): nothing says they died.
  size_t unwatched = 0;
};

// "Run this command in the sandbox". The production implementation starts the
// real launcher; a test's starts nothing.
class Runner {
 public:
  virtual ~Runner() = default;
  virtual absl::StatusOr<Response> Run(const Request &request) = 0;
  virtual absl::StatusOr<KillReport> KillPath() = 0;

 protected:
  // Copied and moved by the implementations only, never through the interface
  // (slicing).
  Runner() = default;
  Runner(const Runner &) = default;
  Runner &operator=(const Runner &) = default;
  Runner(Runner &&) = default;
  Runner &operator=(Runner &&) = default;
};

// The launcher's argv (element 0 its program) for a request: the flags below
// name only paths below the scratch, `home` (hidden by the launcher) and the
// pinned bubblewrap.
struct LauncherSpec {
  std::string launcher;
  std::string bwrap;
  std::string home;
  std::string lane;
  std::string bazel_cache;
  // A directory of the scratch: the launcher refuses a lane without a gate
  // slots directory, and its default is the host's own, which the check does
  // not touch.
  std::string gate_slots;
};
std::vector<std::string> LauncherArgv(const LauncherSpec &spec,
                                      const Request &request);

// The process ids below `root` (not itself) in a table of {pid, parent}.
std::vector<pid_t> Descendants(
    std::span<const std::pair<pid_t, pid_t>> processes, pid_t root);

// --- The checks
// ---------------------------------------------------------------

// What the checks compare the sandbox with: the user's ids and what the host
// has, read once before the first command runs. The sandbox shows the host's
// own root, so the host's files are what the commands run from and there is no
// image to compare it with.
struct Facts {
  uid_t uid = 0;
  gid_t gid = 0;
  std::string lane;  // the throwaway lane, host path
  bool host_has_cgroup = false;
  bool host_has_kvm = false;
  bool host_has_bazel = false;
  // The workspace's Bazel version, as its version file says it (trimmed);
  // empty when there is none to read.
  std::optional<std::string> bazel_version;
};

// Where GatherFacts looks on the host; the defaults are the real host's, and
// /usr/bin/bazel is bazelisk (the lane sees it from the host's root). The
// workspace's version file is not a default: the caller names it.
struct HostPaths {
  std::string cgroup = "/sys/fs/cgroup/cgroup.controllers";
  std::string kvm = "/dev/kvm";
  std::string bazel = "/usr/bin/bazel";
  std::string bazel_version_file;
};
Facts GatherFacts(std::string_view lane, uid_t uid, gid_t gid,
                  const HostPaths &host = {});

enum class Outcome {
  kPass,
  kFail,
  kSkipped,   // the host lacks what the check needs (no cgroup v2)
  kRecorded,  // an answer, not a verdict (--kvm)
};

struct CheckResult {
  std::string name;
  Outcome outcome = Outcome::kFail;
  std::string detail;  // for a person
  std::string answer;  // kRecorded only: what the record holds
};

// The value the record holds for a result.
std::string RecordValue(const CheckResult &result);

// Runs every check through `runner`; `kvm` adds the opt-in one. A runner
// error fails the check that asked. The names are those of kCheckNames.
std::vector<CheckResult> RunChecks(Runner &runner, const Facts &facts,
                                   bool kvm);

// Whether every check that gives a verdict passed: a recorded answer and a
// skipped check do not decide.
bool AllPassed(std::span<const CheckResult> results);

// The result of a run: kPass when every check that gives a verdict passed and
// the tree was clean or `allow_dirty` was given; kFailDirty when they passed
// and the tree was dirty without it; kFail when a check failed.
Result Decide(bool checks_passed, const WorkspaceState &state,
              bool allow_dirty);

// The record of a run: the state, the digest, the date (UTC) and the checks.
Record MakeRecord(const WorkspaceState &state, bool allow_dirty,
                  std::string digest, std::string date,
                  std::span<const CheckResult> results);

// The names of the checks, in order (the opt-in "kvm" last).
inline constexpr std::string_view kCheckNames[] = {
    "shell", "git",    "python", "tar",   "identity", "cgroup",
    "exit",  "status", "kill",   "bazel", "kvm",
};

}  // namespace dcfs::lane_acceptance

#endif  // TOOLS_AGENTS_LANE_ACCEPTANCE_H_
