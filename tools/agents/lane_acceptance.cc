// SPDX-License-Identifier: MIT
#include "tools/agents/lane_acceptance.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/subprocess.h"
#include "dcfs/syscalls.h"
#include "third_party/debian/sha256.h"

namespace dcfs::lane_acceptance {
namespace {

// mkdtemp(3) makes the directory 0700; the check holds it to that.
constexpr mode_t kScratchMode = 0700;
constexpr std::string_view kScratchPattern = "dcfs-lane-acceptance.XXXXXX";
// The layout's directories are the user's own, to be read by the launcher and
// the sandbox it starts (as lane_acceptance_main.cc made them before).
constexpr mode_t kLayoutMode = 0755;
// The record's format: /2 added tree= and allow_dirty=; /1 lines are still
// read.
constexpr std::string_view kRecordTag = "lane_acceptance/2";
constexpr std::string_view kRecordTagV1 = "lane_acceptance/1";
constexpr std::string_view kTreeKey = "tree=";
constexpr std::string_view kAllowDirty = "allow_dirty=1";
constexpr std::string_view kClean = "clean";
constexpr std::string_view kDirty = "dirty";
// The keys of a record line after the tag, in order, and their positions.
constexpr std::string_view kKeys[] = {
    "commit=", "digest=", "date=", "result=", "checks="};
enum Key : size_t { kCommit, kDigest, kDate, kResult, kChecks };
constexpr std::string_view kPass = "PASS";
constexpr std::string_view kFail = "FAIL";
constexpr std::string_view kFailDirty = "FAIL-DIRTY";
// The least processes the kill path must have watched: bubblewrap's init, the
// payload and the daemon the payload leaves behind
// (testonly/lane_sandbox_guest.cc,
// ExpectSigkillOfTheLauncherEndsEveryProcessInside).
constexpr size_t kLeastWatched = 3;
// 128 + SIGKILL(9): the launcher's exit status for a payload killed by
// signal 9 (docs/plan/notes/lane-sandbox-2026-10-27.md, section 5).
constexpr int kKilledStatus = 137;
// A git commit id in hex: SHA-1 (40) or SHA-256 (64) object names.
constexpr size_t kSha1Hex = 40;
constexpr size_t kSha256Hex = 64;
// The shape of a date: '0' is a digit, anything else is itself.
constexpr std::string_view kDateShape = "0000-00-00T00:00:00Z";
// The permission bits of a mode, setuid, setgid and sticky included.
constexpr mode_t kPermissionBits = 07777;
// The exit status the exit check's payload gives (any value that is not the
// launcher's own 0, 1, 2 or 125 tells that it is the payload's).
constexpr int kPayloadExit = 7;
constexpr std::string_view kExitCodeKey = "\"exit-code\"";
// Lines of the identity check's output, counting from 0: `id`, the uid, the
// gid, the owner of the file touched in the lane, the owner of bash.
constexpr size_t kOwnedLine = 3;
constexpr size_t kBashLine = 4;
// What `stat -c %u:%g` shows for a file of the host that is root's, which the
// sandbox's user namespace does not map: the overflow ids, 65534
// (user_namespaces(7), "Unmapped user and group IDs"; the first host run).
constexpr std::string_view kUnmappedOwner = "65534:65534";
constexpr size_t kUidMapLine = 5;
// /proc/PID/uid_map: ID-inside, ID-outside, length.
constexpr size_t kUidMapFields = 3;
constexpr int64_t kNanosPerSecond = 1000000000;
// The size of the getdents64 buffer is a performance choice only: the loop
// reads to the end, so any size lists the same names.
constexpr size_t kDirentBytes = 32768;
// The mode a directory is given before it is emptied.
constexpr mode_t kWorkDirMode = 0700;

int ErrnoOf(const absl::Status &status) {
  return GetErrnoFromStatus(status).value_or(0);
}

// A missing path is kNotFound whatever code the syscall wrapper gave it.
absl::Status Classify(const absl::Status &status) {
  if (ErrnoOf(status) == ENOENT) {
    return absl::NotFoundError(absl::StrCat(status));
  }
  return status;
}

bool AllOf(std::string_view text, bool (*pred)(char)) {
  return !text.empty() && absl::c_all_of(text, pred);
}
bool IsLowerHex(char c) {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
}
bool IsNameChar(char c) {
  return absl::ascii_isalnum(c) || c == '_' || c == '-';
}
bool IsValueChar(char c) { return absl::ascii_isalnum(c) || c == '_'; }

bool IsDate(std::string_view date) {
  if (date.size() != kDateShape.size()) return false;
  for (size_t i = 0; i < date.size(); ++i) {
    bool fits = kDateShape[i] == '0' ? absl::ascii_isdigit(date[i])
                                     : date[i] == kDateShape[i];
    if (!fits) return false;
  }
  return true;
}

absl::StatusOr<std::string> ReadWholeFile(std::string_view path) {
  ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::open(path, O_RDONLY));
  return ReadAll(fd);
}

std::string_view LineWith(std::string_view output, size_t index) {
  std::vector<std::string_view> lines = absl::StrSplit(output, '\n');
  return index < lines.size() ? lines[index] : std::string_view();
}

// The names in the open directory `dir` except "." and "..", sorted.
absl::StatusOr<std::vector<std::string>> Entries(const FileDescriptor &dir) {
  std::vector<std::string> entries;
  std::vector<char> buf(kDirentBytes);
  while (true) {
    // getdents(2) ERRORS: EBADF, EFAULT, EINVAL (buffer too small) and ENOTDIR
    // cannot happen (an open directory, a 32 KiB buffer); ENOENT is a
    // directory removed while open, which only another process can do. All
    // are returned as they are.
    ASSIGN_OR_RETURN(ssize_t n,
                     backing::Getdents64(dir, buf.data(), buf.size()));
    if (n == 0) break;
    for (ssize_t pos = 0; pos < n;) {
      const auto *entry =
          reinterpret_cast<const syscalls::linux_dirent64 *>(buf.data() + pos);
      pos += entry->d_reclen;
      std::string_view name(entry->d_name);
      if (name == "." || name == "..") continue;
      entries.emplace_back(name);
    }
  }
  absl::c_sort(entries);
  return entries;
}

// A directory being emptied: its name in its parent (empty for the first), the
// open directory, the entries it had when it was opened and how many of them
// are gone.
struct Frame {
  std::string name;
  FileDescriptor dir;
  std::vector<std::string> entries;
  size_t removed = 0;
};

// The open directory `dir`, called `name` in its parent, to be emptied: made
// writable first, since the sandbox ran as the user and a tree a tool made
// read-only (a git object directory, say) would otherwise stay.
absl::StatusOr<Frame> OpenFrame(std::string name, FileDescriptor dir) {
  RETURN_IF_ERROR(backing::Fchmod(dir, kWorkDirMode));
  ASSIGN_OR_RETURN(std::vector<std::string> entries, Entries(dir));
  return Frame{.name = std::move(name),
               .dir = std::move(dir),
               .entries = std::move(entries)};
}

// Removes what is below `root`, an open directory, without following a link.
// An explicit stack of the directories open, not recursion: a tree is as deep
// as the sandbox made it.
absl::Status RemoveContents(FileDescriptor root) {
  std::vector<Frame> stack;
  ASSIGN_OR_RETURN(Frame first, OpenFrame("", std::move(root)));
  stack.push_back(std::move(first));
  while (!stack.empty()) {
    Frame &top = stack.back();
    if (top.removed == top.entries.size()) {
      std::string name = std::move(top.name);
      stack.pop_back();
      if (!stack.empty()) {
        RETURN_IF_ERROR(
            backing::Unlinkat(stack.back().dir, name, AT_REMOVEDIR));
      }
      continue;
    }
    const std::string &entry = top.entries[top.removed++];
    ASSIGN_OR_RETURN(struct stat st,
                     backing::Fstatat(top.dir, entry, AT_SYMLINK_NOFOLLOW));
    if (!S_ISDIR(st.st_mode)) {
      RETURN_IF_ERROR(backing::Unlinkat(top.dir, entry, 0));
      continue;
    }
    // The fstatat above said directory a moment ago; openat(2) ERRORS: ENOTDIR,
    // ELOOP and ENOENT need another process to have swapped the name since;
    // EMFILE, ENFILE and ENOMEM are resource limits. All are returned as they
    // are.
    ASSIGN_OR_RETURN(
        FileDescriptor child,
        backing::Openat(top.dir, entry, O_RDONLY | O_DIRECTORY | O_NOFOLLOW));
    ASSIGN_OR_RETURN(Frame next, OpenFrame(entry, std::move(child)));
    stack.push_back(std::move(next));
  }
  return absl::OkStatus();
}

std::string Describe(const Response &response) {
  return absl::StrCat("exit ", response.exit_status, ", output: ",
                      absl::StripAsciiWhitespace(response.output));
}

CheckResult Verdict(std::string_view name, bool passed, std::string detail) {
  return CheckResult{.name = std::string(name),
                     .outcome = passed ? Outcome::kPass : Outcome::kFail,
                     .detail = std::move(detail)};
}

// Runs `request`; a runner error is the check's failure.
class Asker {
 public:
  explicit Asker(Runner &runner) : runner_(runner) {}

  // The response, or the failed result to return.
  std::optional<CheckResult> Ask(const Request &request, Response *out) {
    absl::StatusOr<Response> response = runner_.Run(request);
    if (!response.ok()) {
      return Verdict(request.name, false,
                     absl::StrCat("could not run: ", response.status()));
    }
    *out = *std::move(response);
    return std::nullopt;
  }

 private:
  Runner &runner_;
};

Request Bash(std::string_view name, std::string_view script,
             std::vector<std::string> args = {}) {
  Request request{.name = std::string(name),
                  .command = {"bash", "-c", std::string(script)}};
  if (!args.empty()) {
    request.command.emplace_back("_");
    for (std::string &arg : args) request.command.emplace_back(std::move(arg));
  }
  return request;
}

// A program run with its output compared to what it must print.
CheckResult RunsAndSays(Asker &asker, std::string_view name,
                        std::vector<std::string> command,
                        std::string_view prefix) {
  Request request{.name = std::string(name), .command = std::move(command)};
  Response response;
  if (auto failed = asker.Ask(request, &response)) return *failed;
  bool ok =
      response.exit_status == 0 && absl::StartsWith(response.output, prefix);
  return Verdict(name, ok, Describe(response));
}

CheckResult IdentityCheck(Asker &asker, const Facts &facts) {
  std::string owned = absl::StrCat(facts.lane, "/dcfs_acceptance_owned");
  Request request =
      Bash("identity",
           "id; id -u; id -g; touch \"$1\"; stat -c %u:%g \"$1\"; "
           "stat -c %u:%g \"$(command -v bash)\"; cat /proc/self/uid_map",
           {owned});
  Response response;
  if (auto failed = asker.Ask(request, &response)) return *failed;
  std::string ids = absl::StrCat(facts.uid, ":", facts.gid);
  // `id` prints `uid=N(name)`, or `uid=N` where no name resolves.
  std::string_view id_line = LineWith(response.output, 0);
  std::string uid_text = absl::StrCat("uid=", facts.uid);
  bool id_ok =
      absl::StartsWith(id_line, uid_text) &&
      (id_line.size() == uid_text.size() || id_line[uid_text.size()] == '(' ||
       id_line[uid_text.size()] == ' ');
  // The map has one range: the user's id inside, length 1. The outside id is
  // read relative to the reader's namespace (user_namespaces(7)) and is 0 in
  // the real run, so it is shown and not asserted.
  std::vector<std::string_view> map =
      absl::StrSplit(LineWith(response.output, kUidMapLine),
                     absl::ByAnyChar(" \t"), absl::SkipEmpty());
  bool map_ok = map.size() == kUidMapFields &&
                map[0] == absl::StrCat(facts.uid) && map[2] == "1";
  bool ok = response.exit_status == 0 && id_ok && map_ok &&
            LineWith(response.output, 1) == absl::StrCat(facts.uid) &&
            LineWith(response.output, 2) == absl::StrCat(facts.gid) &&
            LineWith(response.output, kOwnedLine) == ids &&
            LineWith(response.output, kBashLine) == kUnmappedOwner;
  // The file the sandbox made is the user's on the host too.
  absl::StatusOr<struct stat> st = syscalls::stat(owned);
  bool host_owner =
      st.ok() && st->st_uid == facts.uid && st->st_gid == facts.gid;
  return Verdict("identity", ok && host_owner,
                 absl::StrCat(Describe(response), "; on the host ", owned,
                              host_owner ? " is the user's" : " is not"));
}

CheckResult CgroupCheck(Asker &asker, const Facts &facts) {
  if (!facts.host_has_cgroup) {
    return CheckResult{.name = "cgroup",
                       .outcome = Outcome::kSkipped,
                       .detail = "the host has no cgroup v2 files"};
  }
  Request request =
      Bash("cgroup",
           "( : > /sys/fs/cgroup/dcfs_acc_probe ) 2>&1; echo \"rc=$?\"; "
           "[ -e /sys/fs/cgroup/cgroup.controllers ] && echo controllers");
  Response response;
  if (auto failed = asker.Ask(request, &response)) return *failed;
  bool refused = absl::StrContains(response.output, "Read-only file system") &&
                 absl::StrContains(response.output, "rc=1");
  return Verdict("cgroup",
                 refused && absl::StrContains(response.output, "controllers"),
                 Describe(response));
}

CheckResult ExitCheck(Asker &asker) {
  Response plain;
  Request exits = Bash("exit", absl::StrCat("exit ", kPayloadExit));
  if (auto failed = asker.Ask(exits, &plain)) {
    return *failed;
  }
  Response killed;
  if (auto failed = asker.Ask(Bash("exit-signal", "kill -KILL $$"), &killed)) {
    return *failed;
  }
  return Verdict(
      "exit",
      plain.exit_status == kPayloadExit && killed.exit_status == kKilledStatus,
      absl::StrCat("exit ", kPayloadExit, " gave ", plain.exit_status,
                   "; SIGKILL gave ", killed.exit_status));
}

CheckResult StatusCheck(Asker &asker) {
  Request request = Bash("status", "exit 0");
  request.status_stream = true;
  Response response;
  if (auto failed = asker.Ask(request, &response)) return *failed;
  const std::string &stream = response.status_stream;
  size_t child = stream.find("\"child-pid\"");
  size_t code = stream.find(kExitCodeKey);
  bool zero = false;
  if (code != std::string::npos) {
    std::string_view after =
        std::string_view(stream).substr(code + kExitCodeKey.size());
    absl::ConsumePrefix(&after, " ");
    if (absl::ConsumePrefix(&after, ":")) {
      zero = absl::StartsWith(absl::StripLeadingAsciiWhitespace(after), "0");
    }
  }
  return Verdict(
      "status",
      response.exit_status == 0 && child != std::string::npos &&
          code != std::string::npos && child < code && zero,
      absl::StrCat("status stream: ", absl::StripAsciiWhitespace(stream)));
}

CheckResult KillCheck(Runner &runner) {
  absl::StatusOr<KillReport> report = runner.KillPath();
  if (!report.ok()) {
    return Verdict("kill", false,
                   absl::StrCat("could not run: ", report.status()));
  }
  return Verdict(
      "kill",
      report->launcher_killed && report->watched >= kLeastWatched &&
          report->survivors == 0 && report->unwatched == 0,
      absl::StrCat("SIGKILL of the launcher; watched ", report->watched,
                   " processes, ", report->survivors, " alive after, ",
                   report->unwatched, " could not be watched"));
}

// `bazel --version`, from the host's /usr/bin (bazelisk), in a lane made a
// workspace (an empty MODULE.bazel) with the workspace's version in its
// .bazelversion and no USE_BAZEL_VERSION: a lane that did not honor the file
// would print the latest release. The host's bazelisk, v1.25.0, reads the file
// only at a workspace root (MODULE.bazel or WORKSPACE): alone it printed 9.3.1
// for 9.2.0 (docs/plan/notes/lane-acceptance-2026-10-28.md, section 6). The
// version is one the host has fetched into its cache, which the lane has
// read-only. The output must be exactly `bazel VERSION`.
CheckResult BazelCheck(Asker &asker, const Facts &facts) {
  if (!facts.host_has_bazel) {
    // Not a failure and not a verdict: no sandbox was asked, so nothing was
    // observed in one (as for the host without /dev/kvm).
    return CheckResult{.name = "bazel",
                       .outcome = Outcome::kRecorded,
                       .detail =
                           "the host has no bazel; the sandbox was not "
                           "started",
                       .answer = "not_present"};
  }
  if (!facts.bazel_version.has_value()) {
    // A check that cannot say what to expect gives no answer
    // (docs/rules/process/fail-no-answer.md).
    return Verdict("bazel", false,
                   "the workspace has no Bazel version file to compare the "
                   "sandbox's bazel with");
  }
  Request request =
      Bash("bazel",
           R"(: > MODULE.bazel && printf '%s\n' "$1" > .bazelversion && )"
           R"(exec bazel --version)",
           {*facts.bazel_version});
  Response response;
  if (auto failed = asker.Ask(request, &response)) return *failed;
  return Verdict(
      "bazel",
      response.exit_status == 0 &&
          response.output == absl::StrCat("bazel ", *facts.bazel_version, "\n"),
      absl::StrCat("expected bazel ", *facts.bazel_version, "; ",
                   Describe(response)));
}

CheckResult KvmCheck(Asker &asker, const Facts &facts) {
  CheckResult result{.name = "kvm", .outcome = Outcome::kRecorded};
  if (!facts.host_has_kvm) {
    // Not ENOENT: no sandbox was asked, so no sandbox gave that answer.
    result.answer = "not_present";
    result.detail = "the host has no /dev/kvm; the sandbox was not started";
    return result;
  }
  Request request = Bash("kvm", "exec 3<>/dev/kvm && echo opened");
  request.kvm = true;
  Response response;
  if (std::optional<CheckResult> failed = asker.Ask(request, &response)) {
    // The sandbox never answered: that is a failure, not an answer.
    return *failed;
  }
  if (response.exit_status == 0 &&
      absl::StrContains(response.output, "opened")) {
    result.answer = "opened";
  } else if (absl::StrContains(response.output, "Permission denied")) {
    result.answer = "EACCES";
  } else if (absl::StrContains(response.output, "No such file")) {
    result.answer = "ENOENT";
  } else {
    result.answer = "other";
  }
  result.detail = Describe(response);
  return result;
}

}  // namespace

absl::Status CheckInvokingUser(uid_t uid) {
  if (uid == 0) {
    return absl::FailedPreconditionError(
        "lane_acceptance refuses to run as root: it checks what the ordinary "
        "user gets (the user namespace, the ids, /dev/kvm)");
  }
  return absl::OkStatus();
}

absl::StatusOr<std::vector<std::string>> ListDirectory(std::string_view dir) {
  absl::StatusOr<FileDescriptor> fd =
      syscalls::open(dir, O_RDONLY | O_DIRECTORY);
  if (!fd.ok()) return Classify(fd.status());
  return Entries(*fd);
}

void RemoveTree(std::string_view path) {
  absl::StatusOr<FileDescriptor> dir =
      syscalls::open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
  if (!dir.ok()) return;
  RemoveContents(*std::move(dir)).IgnoreError();
  syscalls::rmdir(path).IgnoreError();
}

absl::StatusOr<std::string> MakeScratch(
    std::string_view parent, uid_t uid,
    std::span<const std::string> forbidden_roots) {
  if (!parent.starts_with('/')) {
    return absl::InvalidArgumentError(
        absl::StrCat("the scratch parent must be an absolute path: ", parent));
  }
  absl::StatusOr<std::string> resolved = syscalls::realpath(parent);
  if (!resolved.ok()) return Classify(resolved.status());
  ASSIGN_OR_RETURN(struct stat st, syscalls::stat(*resolved));
  if (!S_ISDIR(st.st_mode)) {
    return absl::InvalidArgumentError(
        absl::StrCat("the scratch parent is not a directory: ", parent));
  }
  for (const std::string &root : forbidden_roots) {
    absl::StatusOr<std::string> forbidden = syscalls::realpath(root);
    const std::string &where = forbidden.ok() ? *forbidden : root;
    if (*resolved == where || resolved->starts_with(absl::StrCat(where, "/"))) {
      return absl::PermissionDeniedError(
          absl::StrCat("the scratch parent ", parent, " leads into ", where,
                       ", a forbidden root"));
    }
  }
  // The user's own directory that others cannot write, or a sticky one that
  // everyone can (/tmp), where mkdtemp(3)'s directory can be renamed or
  // removed only by its owner.
  bool sticky = (st.st_mode & S_ISVTX) != 0;
  bool others_write = (st.st_mode & (S_IWGRP | S_IWOTH)) != 0;
  bool ours = st.st_uid == uid && (sticky || !others_write);
  bool shared_sticky = sticky && (st.st_mode & S_IWOTH) != 0;
  if (!ours && !shared_sticky) {
    return absl::PermissionDeniedError(absl::StrCat(
        "the scratch parent ", parent, " is not owned by uid ", uid,
        " (or is writable by others without the sticky bit)"));
  }
  ASSIGN_OR_RETURN(std::string scratch, syscalls::mkdtemp(absl::StrCat(
                                            parent, "/", kScratchPattern)));
  ASSIGN_OR_RETURN(struct stat made, syscalls::stat(scratch));
  if ((made.st_mode & kPermissionBits) != kScratchMode) {
    RemoveTree(scratch);
    return absl::InternalError(
        absl::StrCat(scratch, " is not mode 0700 as mkdtemp(3) promises"));
  }
  return scratch;
}

absl::StatusOr<Layout> MakeLayout(std::string_view scratch) {
  Layout layout{.lane = absl::StrCat(scratch, "/lane"),
                .bazel_cache = absl::StrCat(scratch, "/bazel-cache"),
                .gate_slots = absl::StrCat(scratch, "/gate-slots")};
  for (const std::string &dir :
       {layout.lane, layout.bazel_cache, layout.gate_slots}) {
    RETURN_IF_ERROR(syscalls::mkdir(dir, kLayoutMode));
  }
  return layout;
}

absl::StatusOr<DirectorySnapshot> SnapshotDirectory(std::string_view dir) {
  ASSIGN_OR_RETURN(std::vector<std::string> names, ListDirectory(dir));
  DirectorySnapshot snapshot;
  for (const std::string &name : names) {
    ASSIGN_OR_RETURN(
        struct stat st,
        backing::Fstatat(DirFd::Cwd(), absl::StrCat(dir, "/", name),
                         AT_SYMLINK_NOFOLLOW));
    snapshot[name] =
        (int64_t{st.st_mtim.tv_sec} * kNanosPerSecond) + st.st_mtim.tv_nsec;
  }
  return snapshot;
}

std::vector<std::string> Changes(const DirectorySnapshot &before,
                                 const DirectorySnapshot &after) {
  std::set<std::string> names;
  for (const auto &entry : before) names.insert(entry.first);
  for (const auto &entry : after) names.insert(entry.first);
  std::vector<std::string> changes;
  for (const std::string &name : names) {
    auto was = before.find(name);
    auto now = after.find(name);
    if (was == before.end()) {
      changes.push_back(absl::StrCat("added ", name));
    } else if (now == after.end()) {
      changes.push_back(absl::StrCat("removed ", name));
    } else if (was->second != now->second) {
      changes.push_back(absl::StrCat("changed ", name));
    }
  }
  return changes;
}

std::string InputDigest(
    std::span<const std::pair<std::string, std::string>> inputs) {
  // Length-prefixed, so no two sets of inputs make the same text.
  std::string text;
  for (const auto &[name, hash] : inputs) {
    absl::StrAppend(&text, name.size(), ":", name, "=", hash.size(), ":", hash,
                    "\n");
  }
  return sha256::Hex(text);
}

namespace {

// A dirty tree passes only with the flag and is FAIL-DIRTY only without it;
// the flag on a clean tree excused nothing.
absl::Status ValidateTree(const Record &record) {
  bool dirty_unexcused = record.tree == Tree::kDirty && !record.allow_dirty;
  if (dirty_unexcused && record.result == Result::kPass) {
    return absl::InvalidArgumentError(
        "PASS on a dirty tree without allow_dirty");
  }
  if (record.allow_dirty && record.tree == Tree::kClean) {
    return absl::InvalidArgumentError(
        "allow_dirty on a clean tree: no exception was used");
  }
  if (record.result == Result::kFailDirty && !dirty_unexcused) {
    return absl::InvalidArgumentError(
        "FAIL-DIRTY needs a dirty tree without allow_dirty");
  }
  return absl::OkStatus();
}

// What every record, of either format, must satisfy to be read back.
absl::Status ValidateRecord(const Record &record) {
  bool commit_size_ok =
      record.commit.size() == kSha1Hex || record.commit.size() == kSha256Hex;
  if (!commit_size_ok || !AllOf(record.commit, IsLowerHex)) {
    return absl::InvalidArgumentError("commit is not 40 or 64 hex digits");
  }
  if (record.digest.size() != kSha256Hex || !AllOf(record.digest, IsLowerHex)) {
    return absl::InvalidArgumentError("digest is not 64 hex digits");
  }
  if (!IsDate(record.date)) {
    return absl::InvalidArgumentError("date is not YYYY-MM-DDTHH:MM:SSZ");
  }
  for (const auto &[name, value] : record.checks) {
    if (!AllOf(name, IsNameChar) || !AllOf(value, IsValueChar)) {
      return absl::InvalidArgumentError(
          absl::StrCat("check ", name, ":", value, " cannot be read back"));
    }
  }
  return ValidateTree(record);
}

std::string_view ResultText(Result result) {
  switch (result) {
    case Result::kPass:
      return kPass;
    case Result::kFail:
      return kFail;
    case Result::kFailDirty:
      return kFailDirty;
  }
  return kFail;
}

}  // namespace

absl::StatusOr<std::string> FormatRecord(const Record &record) {
  RETURN_IF_ERROR(ValidateRecord(record));
  if (record.tree == Tree::kUnknown) {
    return absl::InvalidArgumentError("the tree is not known");
  }
  std::vector<std::string> checks;
  checks.reserve(record.checks.size());
  for (const auto &[name, value] : record.checks) {
    checks.push_back(absl::StrCat(name, ":", value));
  }
  return absl::StrCat(
      kRecordTag, " ", kKeys[kCommit], record.commit, " ", kTreeKey,
      record.tree == Tree::kDirty ? kDirty : kClean,
      record.allow_dirty ? absl::StrCat(" ", kAllowDirty) : std::string(), " ",
      kKeys[kDigest], record.digest, " ", kKeys[kDate], record.date, " ",
      kKeys[kResult], ResultText(record.result), " ", kKeys[kChecks],
      absl::StrJoin(checks, ","));
}

namespace {

// The space-separated fields of a record line, taken in order.
class Fields {
 public:
  explicit Fields(std::string_view line) : fields_(absl::StrSplit(line, ' ')) {}

  std::string_view First() const { return fields_.front(); }

  // The next field with `key` removed, or an error.
  absl::StatusOr<std::string_view> Take(std::string_view key) {
    if (next_ >= fields_.size()) {
      return absl::InvalidArgumentError(absl::StrCat("no ", key, " field"));
    }
    std::string_view value = fields_[next_];
    if (!absl::ConsumePrefix(&value, key)) {
      return absl::InvalidArgumentError(
          absl::StrCat("expected ", key, " in field ", next_));
    }
    ++next_;
    return value;
  }

  // Takes the next field if it is exactly `text`.
  bool TakeIf(std::string_view text) {
    if (next_ >= fields_.size() || fields_[next_] != text) return false;
    ++next_;
    return true;
  }

  bool AtEnd() const { return next_ == fields_.size(); }

 private:
  std::vector<std::string_view> fields_;
  size_t next_ = 1;  // the tag was field 0
};

absl::StatusOr<Result> ParseResult(std::string_view text, bool v1) {
  if (text == kPass) return Result::kPass;
  if (text == kFail) return Result::kFail;
  if (text == kFailDirty && !v1) return Result::kFailDirty;
  return absl::InvalidArgumentError("result is not PASS, FAIL or FAIL-DIRTY");
}

std::vector<std::pair<std::string, std::string>> ParseChecks(
    std::string_view text) {
  std::vector<std::pair<std::string, std::string>> checks;
  if (text.empty()) return checks;
  for (std::string_view check : absl::StrSplit(text, ',')) {
    checks.push_back(absl::StrSplit(check, absl::MaxSplits(':', 1)));
  }
  return checks;
}

}  // namespace

absl::StatusOr<Record> ParseRecord(std::string_view line) {
  Fields fields(line);
  bool v1 = fields.First() == kRecordTagV1;
  if (!v1 && fields.First() != kRecordTag) {
    return absl::InvalidArgumentError("not a lane_acceptance record");
  }
  Record record;
  record.tree = Tree::kUnknown;
  ASSIGN_OR_RETURN(std::string_view commit, fields.Take(kKeys[kCommit]));
  record.commit = std::string(commit);
  if (!v1) {
    ASSIGN_OR_RETURN(std::string_view tree, fields.Take(kTreeKey));
    if (tree != kClean && tree != kDirty) {
      return absl::InvalidArgumentError("tree is neither clean nor dirty");
    }
    record.tree = tree == kDirty ? Tree::kDirty : Tree::kClean;
    record.allow_dirty = fields.TakeIf(kAllowDirty);
  }
  ASSIGN_OR_RETURN(std::string_view digest, fields.Take(kKeys[kDigest]));
  ASSIGN_OR_RETURN(std::string_view date, fields.Take(kKeys[kDate]));
  ASSIGN_OR_RETURN(std::string_view result, fields.Take(kKeys[kResult]));
  ASSIGN_OR_RETURN(std::string_view checks, fields.Take(kKeys[kChecks]));
  if (!fields.AtEnd()) return absl::InvalidArgumentError("trailing fields");
  record.digest = std::string(digest);
  record.date = std::string(date);
  ASSIGN_OR_RETURN(record.result, ParseResult(result, v1));
  record.checks = ParseChecks(checks);
  // Only what the writer would write (or, for /1, would have written) is a
  // record.
  RETURN_IF_ERROR(ValidateRecord(record));
  return record;
}

std::optional<Record> LastRecord(std::string_view contents) {
  std::optional<Record> last;
  for (std::string_view line : absl::StrSplit(contents, '\n')) {
    absl::StatusOr<Record> record = ParseRecord(line);
    if (record.ok()) last = *std::move(record);
  }
  return last;
}

bool IsStale(const std::optional<Record> &last, std::string_view digest) {
  return !last.has_value() || last->digest != digest ||
         last->result == Result::kFailDirty;
}

Result Decide(bool checks_passed, const WorkspaceState &state,
              bool allow_dirty) {
  if (!checks_passed) return Result::kFail;
  return state.clean || allow_dirty ? Result::kPass : Result::kFailDirty;
}

Record MakeRecord(const WorkspaceState &state, bool allow_dirty,
                  std::string digest, std::string date,
                  std::span<const CheckResult> results) {
  Record record{.commit = state.commit,
                .tree = state.clean ? Tree::kClean : Tree::kDirty,
                // Only a dirty tree is excused by the flag.
                .allow_dirty = allow_dirty && !state.clean,
                .digest = std::move(digest),
                .date = std::move(date),
                .result = Decide(AllPassed(results), state, allow_dirty)};
  for (const CheckResult &result : results) {
    record.checks.emplace_back(result.name, RecordValue(result));
  }
  return record;
}

std::vector<std::string> LauncherArgv(const LauncherSpec &spec,
                                      const Request &request) {
  std::vector<std::string> argv = {
      spec.launcher,
      absl::StrCat("--bwrap=", spec.bwrap),
      absl::StrCat("--lane=", spec.lane),
      absl::StrCat("--home=", spec.home),
      // The launcher's default is the user's own ~/.cache/bazel, read-write.
      absl::StrCat("--bazel_cache=", spec.bazel_cache),
      absl::StrCat("--gate_slots=", spec.gate_slots),
  };
  if (request.kvm) argv.emplace_back("--devices=/dev/kvm");
  if (request.status_stream) {
    argv.emplace_back(absl::StrCat("--json_status_fd=", kStatusFd));
  }
  argv.emplace_back("--");
  argv.insert(argv.end(), request.command.begin(), request.command.end());
  return argv;
}

std::vector<pid_t> Descendants(
    std::span<const std::pair<pid_t, pid_t>> processes, pid_t root) {
  std::vector<pid_t> found;
  std::deque<pid_t> queue = {root};
  while (!queue.empty()) {
    pid_t parent = queue.front();
    queue.pop_front();
    for (const auto &[pid, ppid] : processes) {
      if (ppid == parent && pid != root) {
        found.push_back(pid);
        queue.push_back(pid);
      }
    }
  }
  return found;
}

Facts GatherFacts(std::string_view lane, uid_t uid, gid_t gid,
                  const HostPaths &host) {
  Facts facts;
  facts.uid = uid;
  facts.gid = gid;
  facts.lane = std::string(lane);
  facts.host_has_cgroup = syscalls::stat(host.cgroup).ok();
  facts.host_has_kvm = syscalls::stat(host.kvm).ok();
  facts.host_has_bazel = syscalls::stat(host.bazel).ok();
  // No file, or one that holds no version, leaves it unset: BazelCheck says
  // why that is a failure.
  if (!host.bazel_version_file.empty()) {
    absl::StatusOr<std::string> text = ReadWholeFile(host.bazel_version_file);
    if (text.ok() && !absl::StripAsciiWhitespace(*text).empty()) {
      facts.bazel_version = std::string(absl::StripAsciiWhitespace(*text));
    }
  }
  return facts;
}

std::string RecordValue(const CheckResult &result) {
  switch (result.outcome) {
    case Outcome::kPass:
      return "pass";
    case Outcome::kFail:
      return "fail";
    case Outcome::kSkipped:
      return "skipped";
    case Outcome::kRecorded:
      return result.answer;
  }
  return "fail";
}

std::vector<CheckResult> RunChecks(Runner &runner, const Facts &facts,
                                   bool kvm) {
  Asker asker(runner);
  std::vector<CheckResult> results;
  results.push_back(
      RunsAndSays(asker, "shell", {"bash", "-c", "echo ok"}, "ok\n"));
  results.push_back(
      RunsAndSays(asker, "git", {"git", "--version"}, "git version "));
  results.push_back(
      RunsAndSays(asker, "python", {"python3", "-c", "print(1)"}, "1\n"));
  results.push_back(
      RunsAndSays(asker, "tar", {"tar", "--version"}, "tar (GNU tar)"));
  results.push_back(IdentityCheck(asker, facts));
  results.push_back(CgroupCheck(asker, facts));
  results.push_back(ExitCheck(asker));
  results.push_back(StatusCheck(asker));
  results.push_back(KillCheck(runner));
  results.push_back(BazelCheck(asker, facts));
  if (kvm) results.push_back(KvmCheck(asker, facts));
  return results;
}

bool AllPassed(std::span<const CheckResult> results) {
  return absl::c_none_of(results, [](const CheckResult &result) {
    return result.outcome == Outcome::kFail;
  });
}

}  // namespace dcfs::lane_acceptance
