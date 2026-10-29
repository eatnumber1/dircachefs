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
// lane tar's sha256, the launcher, the pinned bubblewrap, this binary): 64 hex
// digits that change when a name, a hash or the set changes.
std::string InputDigest(
    std::span<const std::pair<std::string, std::string>> inputs);

struct Record {
  std::string commit;  // 40 or 64 lower-case hex digits
  std::string digest;  // InputDigest
  std::string date;    // UTC, 2026-10-28T12:00:00Z
  bool passed = false;
  // Each check's name and value (the outcome, or for a recorded answer the
  // answer: opened, EACCES, ENOENT).
  std::vector<std::pair<std::string, std::string>> checks;
};

// One line, without the line end: `lane_acceptance/1 commit=... digest=...
// date=... result=PASS|FAIL checks=name:value,...`. Refuses a field that the
// parser would not read back.
absl::StatusOr<std::string> FormatRecord(const Record &record);
absl::StatusOr<Record> ParseRecord(std::string_view line);
// The last line of a record file that parses, if any.
std::optional<Record> LastRecord(std::string_view contents);
// Whether the check should run again: no record, or one made on other inputs.
bool IsStale(const std::optional<Record> &last, std::string_view digest);

// --- Running commands in the sandbox -----------------------------------------

struct Request {
  std::string name;  // the check asking
  std::vector<std::string> command;
  bool kvm = false;            // /dev/kvm is bound (--devices)
  bool status_stream = false;  // --json_status_fd=kStatusFd; read back
};

struct Response {
  int exit_status = -1;  // the command's, or 128+N for signal N (the launcher)
  std::string output;    // standard output and error, interleaved
  std::string status_stream;
};

// What the kill path saw: SIGKILL of the launcher, and the processes below it
// as /proc showed them before.
struct KillReport {
  size_t watched = 0;
  size_t survivors = 0;
  bool launcher_killed = false;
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
  std::string rootfs;
  std::string bazel_cache;
};
std::vector<std::string> LauncherArgv(const LauncherSpec &spec,
                                      const Request &request);

// The process ids below `root` (not itself) in a table of {pid, parent}.
std::vector<pid_t> Descendants(
    std::span<const std::pair<pid_t, pid_t>> processes, pid_t root);

// --- The checks
// ---------------------------------------------------------------

// What the checks compare the sandbox with: the host's files and the image,
// read once before the first command runs.
struct Facts {
  uid_t uid = 0;
  gid_t gid = 0;
  std::string rootfs;
  std::string lane;                   // the throwaway lane, host path
  std::string host_marker;            // a file only the fake host /usr holds
  std::vector<std::string> usr;       // names in rootfs/usr, sorted
  std::vector<std::string> etc;       // names in rootfs/etc the host does not
                                      // supply, sorted
  std::string host_only_program;      // a /usr/bin name the image lacks, or ""
  std::optional<std::string> resolv;  // the host's /etc/resolv.conf
  bool host_has_cgroup = false;
  bool host_has_kvm = false;
};

// Where GatherFacts looks on the host; the defaults are the real host's.
struct HostPaths {
  std::string usr_bin = "/usr/bin";
  std::string resolv = "/etc/resolv.conf";
  std::string cgroup = "/sys/fs/cgroup/cgroup.controllers";
  std::string kvm = "/dev/kvm";
};
absl::StatusOr<Facts> GatherFacts(std::string_view rootfs,
                                  std::string_view lane,
                                  std::string_view host_marker, uid_t uid,
                                  gid_t gid, const HostPaths &host = {});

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

// The names of the checks, in order (the opt-in "kvm" last).
inline constexpr std::string_view kCheckNames[] = {
    "shell",    "git", "python", "tar",  "loader", "usr",  "host-hidden",
    "identity", "etc", "cgroup", "exit", "status", "kill", "kvm",
};

}  // namespace dcfs::lane_acceptance

#endif  // TOOLS_AGENTS_LANE_ACCEPTANCE_H_
