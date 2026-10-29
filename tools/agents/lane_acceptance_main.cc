// SPDX-License-Identifier: MIT
// lane_acceptance --record=FILE [--kvm] [--keep] [--scratch=DIR]
//                  [--commit=HEX]
// lane_acceptance --stale --record=FILE
//
// The host-only acceptance check of the lane sandbox
// (docs/plan/notes/lane-acceptance-2026-10-28.md): extracts the real lane
// tar into a scratch cache of its own, runs the real launcher with --rootfs as
// the invoking user, and appends one line to the record file. Run by hand,
// `bazel run //tools/agents:lane_acceptance -- --record=PATH`; never part of
// //... or CI. Exit codes: 0 every check that gives a verdict passed (with
// --stale: the recorded digest differs, so run it); 1 a check failed (with
// --stale: the record is current); 2 refused, usage or an error.
#include <fcntl.h>
#include <sys/stat.h>

#include <cstdlib>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/flags/flag.h"
#include "absl/flags/parse.h"
#include "absl/flags/usage.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/strip.h"
#include "absl/time/clock.h"
#include "absl/time/time.h"
#include "dcfs/fd.h"
#include "dcfs/subprocess.h"
#include "dcfs/syscalls.h"
#include "rules_cc/cc/runfiles/runfiles.h"
#include "third_party/debian/lane_rootfs_extract.h"
#include "third_party/debian/sha256.h"
#include "tools/agents/lane_acceptance.h"
#include "tools/agents/lane_acceptance_runner.h"
#include "tools/agents/lane_sandbox_pinned.h"

// NOLINTBEGIN(misc-use-internal-linkage): the flag objects ABSL_FLAG defines
// are looked up by name from other translation units.
ABSL_FLAG(std::string, record, "",
          "the file one line is appended to (required). A relative path is "
          "taken from where bazel run was started.");
ABSL_FLAG(bool, stale, false,
          "exit 0 if the last record's input digest differs from the current "
          "one (or there is no record): the check should be run again.");
ABSL_FLAG(bool, kvm, false,
          "also open /dev/kvm read-write inside the sandbox and record "
          "whether it opened, or EACCES, or ENOENT.");
ABSL_FLAG(bool, keep, false, "keep the scratch directory.");
ABSL_FLAG(std::string, scratch, "",
          "the directory to make the scratch directory in; default: $TMPDIR, "
          "or /tmp.");
ABSL_FLAG(std::string, commit, "",
          "the commit to record; default: git rev-parse HEAD of the "
          "workspace.");
// NOLINTEND(misc-use-internal-linkage)

namespace {

using dcfs::lane_acceptance::CheckResult;
using dcfs::lane_acceptance::Outcome;

constexpr std::string_view kUsage =
    "lane_acceptance --record=FILE [--kvm] [--keep] [--scratch=DIR] "
    "[--commit=HEX], or --stale --record=FILE: the host acceptance check of "
    "the lane sandbox.";
constexpr int kStaleExit = 0;
constexpr int kCurrentExit = 1;
constexpr int kFailedExit = 1;
constexpr int kErrorExit = 2;
constexpr mode_t kRecordMode = 0644;
constexpr mode_t kDirectoryMode = 0755;
constexpr std::string_view kGit = "/usr/bin/git";
constexpr std::string_view kNotChecked =
    "Not checked here (later slices): nested Bazel, agent CLIs.";

const char *Env(const char *name) {
  const char *value = std::getenv(name);
  return value != nullptr && *value != '\0' ? value : nullptr;
}

absl::StatusOr<std::string> HashFile(std::string_view path) {
  ASSIGN_OR_RETURN(dcfs::FileDescriptor fd,
                   dcfs::syscalls::open(path, O_RDONLY));
  ASSIGN_OR_RETURN(std::string contents, dcfs::ReadAll(fd));
  return dcfs::sha256::Hex(contents);
}

// The paths of the inputs, from the runfiles of this binary.
struct Inputs {
  std::string tar;
  std::string launcher;
  std::string bwrap;
};

absl::StatusOr<Inputs> FindInputs(const char *argv0) {
  std::string error;
  std::unique_ptr<rules_cc::cc::runfiles::Runfiles> runfiles(
      rules_cc::cc::runfiles::Runfiles::Create(argv0, BAZEL_CURRENT_REPOSITORY,
                                               &error));
  if (runfiles == nullptr) {
    return absl::FailedPreconditionError(
        absl::StrCat("no runfiles (run it with bazel run): ", error));
  }
  Inputs inputs{
      .tar = runfiles->Rlocation(LANE_ACCEPTANCE_TAR_RLOCATION),
      .launcher = runfiles->Rlocation(LANE_ACCEPTANCE_LAUNCHER_RLOCATION),
      .bwrap = dcfs::lane_sandbox::PinnedBwrap(argv0)};
  for (const std::string *path :
       {&inputs.tar, &inputs.launcher, &inputs.bwrap}) {
    if (path->empty()) {
      return absl::FailedPreconditionError("an input is not in the runfiles");
    }
  }
  return inputs;
}

// The digest of the inputs; the tar's own hash is returned too, since the
// extractor wants it in a file. Rule: lane_rootfs.tar.sha256, which the
// wiring note (section 1) has the image's Bazel rule write, does not exist
// yet, so the hash is computed here from the tar.
struct Digest {
  std::string digest;
  std::string tar_sha256;
};

absl::StatusOr<Digest> ComputeDigest(const Inputs &inputs) {
  Digest result;
  ASSIGN_OR_RETURN(result.tar_sha256, HashFile(inputs.tar));
  ASSIGN_OR_RETURN(std::string launcher, HashFile(inputs.launcher));
  ASSIGN_OR_RETURN(std::string bwrap, HashFile(inputs.bwrap));
  ASSIGN_OR_RETURN(std::string self, HashFile("/proc/self/exe"));
  result.digest = dcfs::lane_acceptance::InputDigest(
      std::vector<std::pair<std::string, std::string>>{
          {"lane_tar", result.tar_sha256},
          {"launcher", launcher},
          {"bwrap", bwrap},
          {"self", self}});
  return result;
}

// A relative path is relative to where `bazel run` was started: the binary
// itself runs in its runfiles.
std::string FromWhereRun(const std::string &path) {
  const char *start = Env("BUILD_WORKING_DIRECTORY");
  if (path.starts_with('/') || start == nullptr) return path;
  return absl::StrCat(start, "/", path);
}

absl::StatusOr<std::string> ReadRecordFile(const std::string &path) {
  absl::StatusOr<dcfs::FileDescriptor> fd =
      dcfs::syscalls::open(path, O_RDONLY);
  // No record yet is an empty one.
  if (!fd.ok()) return std::string();
  return dcfs::ReadAll(*fd);
}

absl::Status AppendLine(const std::string &path, std::string_view line) {
  ASSIGN_OR_RETURN(
      dcfs::FileDescriptor fd,
      dcfs::syscalls::open(path, O_WRONLY | O_CREAT | O_APPEND, kRecordMode));
  const std::string text = absl::StrCat(line, "\n");
  ASSIGN_OR_RETURN(size_t n,
                   dcfs::syscalls::write(fd, text.data(), text.size()));
  if (n != text.size()) return absl::InternalError("short write");
  return absl::OkStatus();
}

absl::StatusOr<std::string> CommitToRecord() {
  std::string commit = absl::GetFlag(FLAGS_commit);
  if (!commit.empty()) return commit;
  const char *workspace = Env("BUILD_WORKSPACE_DIRECTORY");
  if (workspace == nullptr) {
    return absl::FailedPreconditionError(
        "no --commit, and no BUILD_WORKSPACE_DIRECTORY to ask git in");
  }
  const std::vector<std::string> argv = {"git", "-C", workspace, "rev-parse",
                                         "HEAD"};
  ASSIGN_OR_RETURN(dcfs::ProgramRun run,
                   dcfs::RunProgram(kGit, argv, dcfs::Capture::kStdout));
  if (!WIFEXITED(run.wait_status) || WEXITSTATUS(run.wait_status) != 0) {
    return absl::FailedPreconditionError("git rev-parse HEAD failed");
  }
  return std::string(absl::StripAsciiWhitespace(run.output));
}

// A directory the check must leave alone, as it was before.
struct Watch {
  std::string path;
  std::optional<dcfs::lane_acceptance::DirectorySnapshot> before;
};

Watch Watching(std::string path) {
  Watch watch{.path = std::move(path)};
  absl::StatusOr<dcfs::lane_acceptance::DirectorySnapshot> snapshot =
      dcfs::lane_acceptance::SnapshotDirectory(watch.path);
  if (snapshot.ok()) watch.before = *std::move(snapshot);
  return watch;
}

// "Never writes elsewhere", as far as is cheap to see: the top level of the
// workspace (a walk would pay for .git and the bazel-* trees) and the shared
// lane-rootfs cache, listed before and after.
CheckResult WritesConfined(const std::vector<Watch> &watches) {
  std::vector<std::string> changes;
  for (const Watch &watch : watches) {
    absl::StatusOr<dcfs::lane_acceptance::DirectorySnapshot> after =
        dcfs::lane_acceptance::SnapshotDirectory(watch.path);
    if (!watch.before.has_value() && !after.ok()) continue;
    if (!watch.before.has_value() || !after.ok()) {
      changes.push_back(absl::StrCat(watch.path, " appeared or vanished"));
      continue;
    }
    for (const std::string &change :
         dcfs::lane_acceptance::Changes(*watch.before, *after)) {
      changes.push_back(absl::StrCat(watch.path, ": ", change));
    }
  }
  std::string watched;
  for (const Watch &watch : watches) absl::StrAppend(&watched, " ", watch.path);
  return CheckResult{
      .name = "writes",
      .outcome = changes.empty() ? Outcome::kPass : Outcome::kFail,
      .detail =
          absl::StrCat("listed before and after (top "
                       "level only):",
                       watched, "; changed: ", absl::StrJoin(changes, "; "))};
}

std::string OutcomeText(const CheckResult &result) {
  switch (result.outcome) {
    case Outcome::kPass:
      return "PASS";
    case Outcome::kFail:
      return "FAIL";
    case Outcome::kSkipped:
      return "SKIPPED";
    case Outcome::kRecorded:
      return absl::StrCat("RECORDED ", result.answer);
  }
  return "?";
}

// One line per check; the detail on one line too, since a check's output has
// its own line ends.
void Print(const CheckResult &result) {
  std::string detail = result.detail;
  for (char &c : detail) {
    if (c == '\n') c = ' ';
  }
  absl::PrintF("%-12s %s  %s\n", result.name, OutcomeText(result),
               absl::StripAsciiWhitespace(detail));
}

int Refused(const absl::Status &status) {
  absl::FPrintF(stderr, "lane_acceptance: %s\n", status.ToString());
  return kErrorExit;
}

}  // namespace

int main(int argc, char **argv) {
  absl::SetProgramUsageMessage(kUsage);
  absl::ParseCommandLine(argc, argv);
  const std::string record_flag = absl::GetFlag(FLAGS_record);
  if (record_flag.empty()) {
    absl::FPrintF(stderr, "%s\nlane_acceptance: --record=FILE is required\n",
                  kUsage);
    return kErrorExit;
  }
  const std::string record_path = FromWhereRun(record_flag);
  const uid_t uid = dcfs::syscalls::geteuid();
  // The effective and the real id: a set-uid root run is root's too.
  for (uid_t id : {uid, dcfs::syscalls::getuid()}) {
    if (absl::Status root = dcfs::lane_acceptance::CheckInvokingUser(id);
        !root.ok()) {
      return Refused(root);
    }
  }

  absl::StatusOr<Inputs> inputs = FindInputs(argv[0]);
  if (!inputs.ok()) return Refused(inputs.status());
  absl::StatusOr<Digest> digest = ComputeDigest(*inputs);
  if (!digest.ok()) return Refused(digest.status());

  if (absl::GetFlag(FLAGS_stale)) {
    absl::StatusOr<std::string> recorded = ReadRecordFile(record_path);
    if (!recorded.ok()) return Refused(recorded.status());
    const bool stale = dcfs::lane_acceptance::IsStale(
        dcfs::lane_acceptance::LastRecord(*recorded), digest->digest);
    absl::PrintF("lane_acceptance: %s (inputs %s)\n",
                 stale ? "stale: run it" : "current", digest->digest);
    return stale ? kStaleExit : kCurrentExit;
  }

  // Everything that can refuse comes before anything is written.
  absl::StatusOr<std::string> commit = CommitToRecord();
  if (!commit.ok()) return Refused(commit.status());

  const char *home = Env("HOME");
  if (home == nullptr) {
    return Refused(absl::FailedPreconditionError("HOME is not set"));
  }
  std::vector<std::string> forbidden = {absl::StrCat(home, "/.cache/dcfs"),
                                        absl::StrCat(home, "/.cache/bazel")};
  const char *workspace = Env("BUILD_WORKSPACE_DIRECTORY");
  if (workspace != nullptr) forbidden.emplace_back(workspace);
  std::string parent = absl::GetFlag(FLAGS_scratch);
  if (parent.empty()) {
    const char *tmpdir = Env("TMPDIR");
    parent = tmpdir != nullptr ? tmpdir : "/tmp";
  }
  absl::StatusOr<std::string> scratch =
      dcfs::lane_acceptance::MakeScratch(parent, uid, forbidden);
  if (!scratch.ok()) return Refused(scratch.status());

  std::vector<Watch> watches;
  if (workspace != nullptr) watches.push_back(Watching(workspace));
  watches.push_back(Watching(absl::StrCat(home, "/.cache/dcfs/lane-rootfs")));

  std::vector<CheckResult> results;
  absl::Status setup = [&]() -> absl::Status {
    // Everything below is in the scratch: the cache the tar is extracted
    // into, the lane, the Bazel cache the launcher would otherwise take from
    // HOME, the fake host /usr with the marker, the tar's hash file.
    const std::string cache = absl::StrCat(*scratch, "/cache");
    const std::string lane = absl::StrCat(*scratch, "/lane");
    const std::string bazel_cache = absl::StrCat(*scratch, "/bazel-cache");
    const std::string fake_usr = absl::StrCat(*scratch, "/fakehost/usr");
    for (const std::string &dir :
         {cache, lane, bazel_cache, absl::StrCat(*scratch, "/fakehost"),
          fake_usr}) {
      RETURN_IF_ERROR(dcfs::syscalls::mkdir(dir, kDirectoryMode));
    }
    const std::string marker = absl::StrCat(fake_usr, "/lane_host_marker");
    {
      ASSIGN_OR_RETURN(
          dcfs::FileDescriptor fd,
          dcfs::syscalls::open(marker, O_WRONLY | O_CREAT, kRecordMode));
    }
    const std::string sha_file =
        absl::StrCat(*scratch, "/lane_rootfs.tar.sha256");
    {
      ASSIGN_OR_RETURN(
          dcfs::FileDescriptor fd,
          dcfs::syscalls::open(sha_file, O_WRONLY | O_CREAT, kRecordMode));
      const std::string text = absl::StrCat(digest->tar_sha256, "  lane.tar\n");
      RETURN_IF_ERROR(
          dcfs::syscalls::write(fd, text.data(), text.size()).status());
    }
    // The production path, into the scratch cache.
    ASSIGN_OR_RETURN(std::string rootfs,
                     dcfs::lane_rootfs::Ensure({.tar_path = inputs->tar,
                                                .sha256_path = sha_file,
                                                .cache_root = cache}));
    ASSIGN_OR_RETURN(dcfs::lane_acceptance::Facts facts,
                     dcfs::lane_acceptance::GatherFacts(
                         rootfs, lane, marker, uid, dcfs::syscalls::getgid()));
    dcfs::lane_acceptance::LauncherRunner runner({.launcher = inputs->launcher,
                                                  .bwrap = inputs->bwrap,
                                                  .home = home,
                                                  .lane = lane,
                                                  .rootfs = rootfs,
                                                  .bazel_cache = bazel_cache});
    results = dcfs::lane_acceptance::RunChecks(runner, facts,
                                               absl::GetFlag(FLAGS_kvm));
    return absl::OkStatus();
  }();
  if (!setup.ok()) {
    results.push_back(CheckResult{.name = "setup",
                                  .outcome = Outcome::kFail,
                                  .detail = setup.ToString()});
  }
  results.push_back(WritesConfined(watches));

  absl::PrintF("lane_acceptance: commit %s, inputs %s, scratch %s\n", *commit,
               digest->digest, *scratch);
  for (const CheckResult &result : results) Print(result);
  absl::PrintF("%s\n", kNotChecked);

  dcfs::lane_acceptance::Record record{
      .commit = *commit,
      .digest = digest->digest,
      .date = absl::FormatTime("%Y-%m-%dT%H:%M:%SZ", absl::Now(),
                               absl::UTCTimeZone()),
      .passed = dcfs::lane_acceptance::AllPassed(results)};
  for (const CheckResult &result : results) {
    record.checks.emplace_back(result.name,
                               dcfs::lane_acceptance::RecordValue(result));
  }
  if (absl::GetFlag(FLAGS_keep)) {
    absl::PrintF("scratch kept: %s\n", *scratch);
  } else {
    dcfs::lane_rootfs::RemoveTree(*scratch);
  }
  absl::StatusOr<std::string> line =
      dcfs::lane_acceptance::FormatRecord(record);
  if (!line.ok()) return Refused(line.status());
  if (absl::Status appended = AppendLine(record_path, *line); !appended.ok()) {
    return Refused(appended);
  }
  absl::PrintF("record (%s):\n%s\n", record_path, *line);
  return record.passed ? 0 : kFailedExit;
}
