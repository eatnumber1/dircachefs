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
#include "third_party/debian/lane_rootfs_extract.h"
#include "third_party/debian/sha256.h"
#include "tools/agents/lane_sandbox.h"

namespace dcfs::lane_acceptance {
namespace {

// mkdtemp(3) makes the directory 0700; the check holds it to that.
constexpr mode_t kScratchMode = 0700;
constexpr std::string_view kScratchPattern = "dcfs-lane-acceptance.XXXXXX";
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
constexpr std::string_view kDivider = "---\n";
// Lines of the identity check's output, counting from 0: `id`, the uid, the
// gid, the owner of the file touched in the lane, the owner of bash.
constexpr size_t kOwnedLine = 3;
constexpr size_t kBashLine = 4;
constexpr size_t kUidMapLine = 5;
// /proc/PID/uid_map: ID-inside, ID-outside, length.
constexpr size_t kUidMapFields = 3;
constexpr int64_t kNanosPerSecond = 1000000000;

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

// The names in the directory at `path`, sorted.
absl::StatusOr<std::vector<std::string>> Names(std::string_view path) {
  absl::StatusOr<FileDescriptor> dir =
      syscalls::open(path, O_RDONLY | O_DIRECTORY);
  if (!dir.ok()) return Classify(dir.status());
  ASSIGN_OR_RETURN(std::vector<lane_rootfs::DirectoryEntry> entries,
                   lane_rootfs::ListDirectory(*dir));
  std::vector<std::string> names;
  names.reserve(entries.size());
  for (const lane_rootfs::DirectoryEntry &entry : entries) {
    names.push_back(entry.name);
  }
  return names;
}

std::string_view LineWith(std::string_view output, size_t index) {
  std::vector<std::string_view> lines = absl::StrSplit(output, '\n');
  return index < lines.size() ? lines[index] : std::string_view();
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

std::string DeviceAndInode(const struct stat &st) {
  return absl::StrCat(st.st_dev, ":", st.st_ino);
}

CheckResult LoaderCheck(Asker &asker, const Facts &facts) {
  // $$ is the shell; its /proc/PID/exe and the loader in its maps are what the
  // kernel resolved, so neither path holds a link.
  Request request =
      Bash("loader",
           "exe=$(readlink /proc/$$/exe); "
           "ld=$(grep -o '/[^ ]*ld-linux[^ ]*' /proc/$$/maps | head -n 1); "
           "echo \"$exe\"; echo \"$ld\"; "
           "stat -c %d:%i \"$exe\"; stat -c %d:%i \"$ld\"");
  Response response;
  if (auto failed = asker.Ask(request, &response)) return *failed;
  if (response.exit_status != 0) {
    return Verdict("loader", false, Describe(response));
  }
  std::string detail;
  bool ok = true;
  for (size_t i : {0, 1}) {
    std::string_view path = LineWith(response.output, i);
    std::string_view inside = LineWith(response.output, i + 2);
    std::string image = absl::StrCat(facts.rootfs, path);
    absl::StatusOr<struct stat> st =
        path.empty() ? absl::NotFoundError("no path") : syscalls::stat(image);
    bool same = st.ok() && DeviceAndInode(*st) == inside;
    absl::StrAppend(&detail, same ? "" : "NOT the image's: ", path, " is ",
                    inside, "; ", image, " is ",
                    st.ok() ? DeviceAndInode(*st) : "missing", "\n");
    ok = ok && same;
  }
  return Verdict("loader", ok, detail);
}

CheckResult UsrCheck(Asker &asker, const Facts &facts) {
  Request request{.name = "usr", .command = {"ls", "-A", "/usr"}};
  Response response;
  if (auto failed = asker.Ask(request, &response)) return *failed;
  std::vector<std::string> seen =
      absl::StrSplit(response.output, '\n', absl::SkipEmpty());
  absl::c_sort(seen);
  std::vector<std::string> expected = facts.usr;
  absl::c_sort(expected);
  return Verdict("usr", response.exit_status == 0 && seen == expected,
                 absl::StrCat("/usr shows: ", absl::StrJoin(seen, " "),
                              "; the image's: ", absl::StrJoin(expected, " ")));
}

CheckResult HostHiddenCheck(Asker &asker, const Facts &facts) {
  // Only a program the host has and the image lacks can show a leak: a file
  // made for the purpose would be somewhere the launcher never maps.
  if (facts.host_only_program.empty()) {
    return CheckResult{.name = "host-hidden",
                       .outcome = Outcome::kSkipped,
                       .detail =
                           "the host has no /usr/bin program the image "
                           "lacks"};
  }
  std::vector<std::string> paths = {
      absl::StrCat("/usr/bin/", facts.host_only_program)};
  Request request =
      Bash("host-hidden",
           "for p in \"$@\"; do if [ -e \"$p\" ] || [ -L \"$p\" ]; then "
           "echo \"VISIBLE $p\"; fi; done; echo done",
           paths);
  Response response;
  if (auto failed = asker.Ask(request, &response)) return *failed;
  return Verdict("host-hidden",
                 response.exit_status == 0 &&
                     !absl::StrContains(response.output, "VISIBLE") &&
                     absl::EndsWith(response.output, "done\n"),
                 absl::StrCat("looked for ", absl::StrJoin(paths, " "), ". ",
                              Describe(response)));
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
            LineWith(response.output, kBashLine) == ids;
  // The file the sandbox made is the user's on the host too.
  absl::StatusOr<struct stat> st = syscalls::stat(owned);
  bool host_owner =
      st.ok() && st->st_uid == facts.uid && st->st_gid == facts.gid;
  return Verdict("identity", ok && host_owner,
                 absl::StrCat(Describe(response), "; on the host ", owned,
                              host_owner ? " is the user's" : " is not"));
}

CheckResult EtcCheck(Asker &asker, const Facts &facts) {
  Request request = Bash(
      "etc",
      "for n in \"$@\"; do [ -e \"/etc/$n\" ] || [ -L \"/etc/$n\" ] || "
      "echo \"MISSING:$n\"; done; echo ---; cat /etc/resolv.conf 2>/dev/null",
      facts.etc);
  Response response;
  if (auto failed = asker.Ask(request, &response)) return *failed;
  size_t divider = response.output.find(kDivider);
  if (response.exit_status != 0 || divider == std::string::npos) {
    return Verdict("etc", false, Describe(response));
  }
  std::string_view missing =
      std::string_view(response.output).substr(0, divider);
  std::string_view resolv =
      std::string_view(response.output).substr(divider + kDivider.size());
  bool resolv_ok = !facts.resolv.has_value() || resolv == *facts.resolv;
  return Verdict(
      "etc", missing.empty() && resolv_ok,
      absl::StrCat("missing from /etc: ", absl::StripAsciiWhitespace(missing),
                   "; resolv.conf is the host's: ", resolv_ok ? "yes" : "no"));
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
    lane_rootfs::RemoveTree(scratch);
    return absl::InternalError(
        absl::StrCat(scratch, " is not mode 0700 as mkdtemp(3) promises"));
  }
  return scratch;
}

absl::StatusOr<DirectorySnapshot> SnapshotDirectory(std::string_view dir) {
  absl::StatusOr<FileDescriptor> fd =
      syscalls::open(dir, O_RDONLY | O_DIRECTORY);
  if (!fd.ok()) return Classify(fd.status());
  ASSIGN_OR_RETURN(std::vector<lane_rootfs::DirectoryEntry> entries,
                   lane_rootfs::ListDirectory(*fd));
  DirectorySnapshot snapshot;
  for (const lane_rootfs::DirectoryEntry &entry : entries) {
    ASSIGN_OR_RETURN(struct stat st,
                     backing::Fstatat(*fd, entry.name, AT_SYMLINK_NOFOLLOW));
    snapshot[entry.name] =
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
      absl::StrCat("--rootfs=", spec.rootfs),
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

absl::StatusOr<Facts> GatherFacts(std::string_view rootfs,
                                  std::string_view lane, uid_t uid, gid_t gid,
                                  const HostPaths &host) {
  Facts facts;
  facts.uid = uid;
  facts.gid = gid;
  facts.rootfs = std::string(rootfs);
  facts.lane = std::string(lane);
  ASSIGN_OR_RETURN(facts.usr, Names(absl::StrCat(rootfs, "/usr")));
  ASSIGN_OR_RETURN(std::vector<std::string> etc,
                   Names(absl::StrCat(rootfs, "/etc")));
  for (std::string &name : etc) {
    bool host_supplies =
        absl::c_any_of(lane_sandbox::kEtcHostFiles, [&](std::string_view file) {
          return file == absl::StrCat("/etc/", name);
        });
    if (!host_supplies) facts.etc.push_back(std::move(name));
  }
  ASSIGN_OR_RETURN(std::vector<std::string> host_programs, Names(host.usr_bin));
  absl::StatusOr<std::vector<std::string>> image_programs =
      Names(absl::StrCat(rootfs, "/usr/bin"));
  for (const std::string &name : host_programs) {
    if (!image_programs.ok() || !absl::c_binary_search(*image_programs, name)) {
      facts.host_only_program = name;
      break;
    }
  }
  absl::StatusOr<std::string> resolv = ReadWholeFile(host.resolv);
  if (resolv.ok()) facts.resolv = *std::move(resolv);
  facts.host_has_cgroup = syscalls::stat(host.cgroup).ok();
  facts.host_has_kvm = syscalls::stat(host.kvm).ok();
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
  results.push_back(LoaderCheck(asker, facts));
  results.push_back(UsrCheck(asker, facts));
  results.push_back(HostHiddenCheck(asker, facts));
  results.push_back(IdentityCheck(asker, facts));
  results.push_back(EtcCheck(asker, facts));
  results.push_back(CgroupCheck(asker, facts));
  results.push_back(ExitCheck(asker));
  results.push_back(StatusCheck(asker));
  results.push_back(KillCheck(runner));
  if (kvm) results.push_back(KvmCheck(asker, facts));
  return results;
}

bool AllPassed(std::span<const CheckResult> results) {
  return absl::c_none_of(results, [](const CheckResult &result) {
    return result.outcome == Outcome::kFail;
  });
}

}  // namespace dcfs::lane_acceptance
