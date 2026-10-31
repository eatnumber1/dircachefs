// SPDX-License-Identifier: MIT
// lane_acceptance --record=FILE [--kvm] [--keep] [--scratch=DIR] [--commit=HEX]
//                 [--allow_dirty]
// lane_acceptance --stale --record=FILE
// The host-only acceptance check of the lane sandbox
// (docs/plan/notes/lane-acceptance-2026-10-28.md), run by hand with `bazel
// run`. Exit codes: 0 every check that gives a verdict passed, on a clean tree
// or with --allow_dirty (with --stale: the inputs changed, run it); 1 a check
// failed, or the tree was dirty without --allow_dirty (result=FAIL-DIRTY; with
// --stale: the record is current); 2 refused, usage or an error.
#include <fcntl.h>
#include <sys/stat.h>

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/flags/flag.h"
#include "absl/flags/parse.h"
#include "absl/flags/usage.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/time/clock.h"
#include "absl/time/time.h"
#include "dcfs/backing_syscalls.h"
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
ABSL_FLAG(bool, allow_dirty, false,
          "record PASS even if the workspace has uncommitted changes "
          "(`git status --porcelain` not empty). Without it such a run "
          "records result=FAIL-DIRTY and exits 1.");
ABSL_FLAG(std::string, commit, "",
          "the commit to record; default: git rev-parse HEAD of the "
          "workspace.");
// NOLINTEND(misc-use-internal-linkage)

namespace {

using dcfs::lane_acceptance::CheckResult;
using dcfs::lane_acceptance::Outcome;
using Environment = absl::flat_hash_map<std::string, std::string>;

constexpr std::string_view kUsage =
    "lane_acceptance --record=FILE [--kvm] [--keep] [--scratch=DIR] "
    "[--commit=HEX], or --stale --record=FILE: the host acceptance check of "
    "the lane sandbox.";
constexpr int kStaleExit = 0;
constexpr int kCurrentExit = 1;
constexpr int kFailedExit = 1;
constexpr int kErrorExit = 2;
constexpr mode_t kFileMode = 0644;
constexpr mode_t kDirectoryMode = 0755;
constexpr std::string_view kGit = "/usr/bin/git";
constexpr std::string_view kNotChecked =
    "Not checked here (later slices): nested Bazel, agent CLIs.";

// This process's own environment, read from /proc/self/environ rather than
// getenv, which the style checks refuse (char_pointer_string and
// concurrency-mt-unsafe; the same reading as lane_sandbox_launcher_test).
absl::StatusOr<Environment> OwnEnvironment() {
  ASSIGN_OR_RETURN(dcfs::FileDescriptor fd,
                   dcfs::syscalls::open("/proc/self/environ", O_RDONLY));
  ASSIGN_OR_RETURN(std::string text, dcfs::ReadAll(fd));
  Environment environment;
  for (std::string_view entry : absl::StrSplit(text, '\0', absl::SkipEmpty())) {
    size_t equals = entry.find('=');
    if (equals == std::string_view::npos) continue;
    environment.emplace(entry.substr(0, equals), entry.substr(equals + 1));
  }
  return environment;
}

std::optional<std::string> Lookup(const Environment &environment,
                                  std::string_view name) {
  auto found = environment.find(name);
  if (found == environment.end() || found->second.empty()) return std::nullopt;
  return found->second;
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

absl::StatusOr<Inputs> FindInputs(std::string_view argv0) {
  std::string error;
  std::unique_ptr<rules_cc::cc::runfiles::Runfiles> runfiles(
      rules_cc::cc::runfiles::Runfiles::Create(
          std::string(argv0), BAZEL_CURRENT_REPOSITORY, &error));
  if (runfiles == nullptr) {
    return absl::FailedPreconditionError(
        absl::StrCat("no runfiles (run it with bazel run): ", error));
  }
  Inputs inputs{
      .tar = runfiles->Rlocation(LANE_ACCEPTANCE_TAR_RLOCATION),
      .launcher = runfiles->Rlocation(LANE_ACCEPTANCE_LAUNCHER_RLOCATION),
      .bwrap = dcfs::lane_sandbox::PinnedBwrap(std::string(argv0))};
  if (inputs.tar.empty() || inputs.launcher.empty() || inputs.bwrap.empty()) {
    return absl::FailedPreconditionError("an input is not in the runfiles");
  }
  return inputs;
}

// The digest of the inputs; the tar's own hash is returned too, since the
// extractor wants it in a file. The wiring note (section 1) has the image's
// Bazel rule write lane_rootfs.tar.sha256; that rule does not exist yet, so
// the hash is computed here from the tar.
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
std::string FromWhereRun(const Environment &environment,
                         const std::string &path) {
  std::optional<std::string> start =
      Lookup(environment, "BUILD_WORKING_DIRECTORY");
  if (path.starts_with('/') || !start.has_value()) return path;
  return absl::StrCat(*start, "/", path);
}

absl::Status WriteWhole(const dcfs::FileDescriptor &fd, std::string_view text) {
  ASSIGN_OR_RETURN(size_t n,
                   dcfs::backing::Write(fd, text.data(), text.size()));
  if (n != text.size()) return absl::InternalError("short write");
  return absl::OkStatus();
}

absl::Status AppendLine(const std::string &path, std::string_view line) {
  ASSIGN_OR_RETURN(
      dcfs::FileDescriptor fd,
      dcfs::syscalls::open(path, O_WRONLY | O_CREAT | O_APPEND, kFileMode));
  return WriteWhole(fd, absl::StrCat(line, "\n"));
}

// The workspace `bazel run` was started from, asked through git for its commit
// (--commit overrides HEAD) and whether its tree is clean.
absl::StatusOr<dcfs::lane_acceptance::GitWorkspace> WorkspaceToRecord(
    const Environment &environment) {
  std::optional<std::string> workspace =
      Lookup(environment, "BUILD_WORKSPACE_DIRECTORY");
  if (!workspace.has_value()) {
    return absl::FailedPreconditionError(
        "no BUILD_WORKSPACE_DIRECTORY to ask git in");
  }
  return dcfs::lane_acceptance::GitWorkspace(std::string(kGit), *workspace,
                                             absl::GetFlag(FLAGS_commit));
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
  std::string watched;
  for (const Watch &watch : watches) {
    absl::StrAppend(&watched, " ", watch.path);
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
  return CheckResult{
      .name = "writes",
      .outcome = changes.empty() ? Outcome::kPass : Outcome::kFail,
      .detail =
          absl::StrCat("listed before and after (top level only):", watched,
                       "; changed: ", absl::StrJoin(changes, "; "))};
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

// Where everything the check writes goes: all of it below the scratch.
struct Layout {
  std::string cache;        // the lane rootfs is extracted into it
  std::string lane;         // the throwaway lane
  std::string bazel_cache;  // the launcher's default is the user's own
  std::string gate_slots;   // the launcher's default is the host gates' own
  std::string sha_file;     // the tar's hash, for the extractor
};

absl::StatusOr<Layout> MakeLayout(const std::string &scratch,
                                  const std::string &tar_sha256) {
  Layout layout{.cache = absl::StrCat(scratch, "/cache"),
                .lane = absl::StrCat(scratch, "/lane"),
                .bazel_cache = absl::StrCat(scratch, "/bazel-cache"),
                .gate_slots = absl::StrCat(scratch, "/gate-slots"),
                .sha_file = absl::StrCat(scratch, "/lane_rootfs.tar.sha256")};
  for (const std::string &dir :
       {layout.cache, layout.lane, layout.bazel_cache, layout.gate_slots}) {
    RETURN_IF_ERROR(dcfs::syscalls::mkdir(dir, kDirectoryMode));
  }
  ASSIGN_OR_RETURN(
      dcfs::FileDescriptor sha,
      dcfs::syscalls::open(layout.sha_file, O_WRONLY | O_CREAT, kFileMode));
  RETURN_IF_ERROR(WriteWhole(sha, absl::StrCat(tar_sha256, "  lane.tar\n")));
  return layout;
}

struct Run {
  std::string home;
  std::string scratch;
  const Inputs &inputs;
  const Digest &digest;
};

// Extracts the tar through the production path and runs the checks into
// `results`.
absl::Status ExtractAndCheck(const Run &run,
                             std::vector<CheckResult> &results) {
  ASSIGN_OR_RETURN(Layout layout,
                   MakeLayout(run.scratch, run.digest.tar_sha256));
  ASSIGN_OR_RETURN(std::string rootfs,
                   dcfs::lane_rootfs::Ensure({.tar_path = run.inputs.tar,
                                              .sha256_path = layout.sha_file,
                                              .cache_root = layout.cache}));
  ASSIGN_OR_RETURN(dcfs::lane_acceptance::Facts facts,
                   dcfs::lane_acceptance::GatherFacts(
                       rootfs, layout.lane, dcfs::syscalls::geteuid(),
                       dcfs::syscalls::getegid()));
  dcfs::lane_acceptance::LauncherRunner runner(
      {.launcher = run.inputs.launcher,
       .bwrap = run.inputs.bwrap,
       .home = run.home,
       .lane = layout.lane,
       .rootfs = rootfs,
       .bazel_cache = layout.bazel_cache,
       .gate_slots = layout.gate_slots});
  results =
      dcfs::lane_acceptance::RunChecks(runner, facts, absl::GetFlag(FLAGS_kvm));
  return absl::OkStatus();
}

dcfs::lane_acceptance::Record MakeRecord(
    const dcfs::lane_acceptance::WorkspaceState &state, const Digest &digest,
    const std::vector<CheckResult> &results) {
  return dcfs::lane_acceptance::MakeRecord(
      state, absl::GetFlag(FLAGS_allow_dirty), digest.digest,
      absl::FormatTime("%Y-%m-%dT%H:%M:%SZ", absl::Now(), absl::UTCTimeZone()),
      results);
}

// The record file's text; no file yet is an empty record.
absl::StatusOr<std::string> ReadRecordFile(const std::string &path) {
  absl::StatusOr<dcfs::FileDescriptor> fd =
      dcfs::syscalls::open(path, O_RDONLY);
  if (!fd.ok()) return std::string();
  return dcfs::ReadAll(*fd);
}

// --stale: exit 0 when the recorded digest differs from the current one.
int ReportStaleness(const std::string &record_path, const Digest &digest) {
  absl::StatusOr<std::string> recorded = ReadRecordFile(record_path);
  if (!recorded.ok()) return Refused(recorded.status());
  bool stale = dcfs::lane_acceptance::IsStale(
      dcfs::lane_acceptance::LastRecord(*recorded), digest.digest);
  absl::PrintF("lane_acceptance: %s (inputs %s)\n",
               stale ? "stale: run it" : "current", digest.digest);
  return stale ? kStaleExit : kCurrentExit;
}

// The directory the scratch is made in and the roots it must not lead into.
absl::StatusOr<std::string> MakeScratch(const Environment &environment,
                                        uid_t uid) {
  std::optional<std::string> home = Lookup(environment, "HOME");
  if (!home.has_value()) {
    return absl::FailedPreconditionError("HOME is not set");
  }
  std::vector<std::string> forbidden = {absl::StrCat(*home, "/.cache/dcfs"),
                                        absl::StrCat(*home, "/.cache/bazel")};
  if (std::optional<std::string> workspace =
          Lookup(environment, "BUILD_WORKSPACE_DIRECTORY")) {
    forbidden.push_back(*workspace);
  }
  std::string parent = absl::GetFlag(FLAGS_scratch);
  if (parent.empty()) parent = Lookup(environment, "TMPDIR").value_or("/tmp");
  return dcfs::lane_acceptance::MakeScratch(parent, uid, forbidden);
}

void Report(const dcfs::lane_acceptance::WorkspaceState &state,
            const Digest &digest, const std::string &scratch,
            const std::vector<CheckResult> &results) {
  absl::PrintF("lane_acceptance: commit %s, tree %s, inputs %s, scratch %s\n",
               state.commit, state.clean ? "clean" : "dirty", digest.digest,
               scratch);
  for (const CheckResult &result : results) Print(result);
  absl::PrintF("%s\n", kNotChecked);
}

int Check(const Environment &environment, const Inputs &inputs,
          const Digest &digest, const std::string &record_path) {
  // Everything that can refuse comes before anything is written.
  absl::StatusOr<dcfs::lane_acceptance::GitWorkspace> workspace =
      WorkspaceToRecord(environment);
  if (!workspace.ok()) return Refused(workspace.status());
  absl::StatusOr<dcfs::lane_acceptance::WorkspaceState> state =
      workspace->State();
  if (!state.ok()) return Refused(state.status());
  absl::StatusOr<std::string> scratch =
      MakeScratch(environment, dcfs::syscalls::geteuid());
  if (!scratch.ok()) return Refused(scratch.status());

  std::string home = Lookup(environment, "HOME").value_or("");
  std::vector<Watch> watches;
  if (std::optional<std::string> workspace =
          Lookup(environment, "BUILD_WORKSPACE_DIRECTORY")) {
    watches.push_back(Watching(*workspace));
  }
  watches.push_back(Watching(absl::StrCat(home, "/.cache/dcfs/lane-rootfs")));

  std::vector<CheckResult> results;
  absl::Status setup = ExtractAndCheck(
      {.home = home, .scratch = *scratch, .inputs = inputs, .digest = digest},
      results);
  if (!setup.ok()) {
    results.push_back(CheckResult{.name = "setup",
                                  .outcome = Outcome::kFail,
                                  .detail = setup.ToString()});
  }
  results.push_back(WritesConfined(watches));
  Report(*state, digest, *scratch, results);
  if (absl::GetFlag(FLAGS_keep)) {
    absl::PrintF("scratch kept: %s\n", *scratch);
  } else {
    dcfs::lane_rootfs::RemoveTree(*scratch);
  }

  dcfs::lane_acceptance::Record record = MakeRecord(*state, digest, results);
  absl::StatusOr<std::string> line =
      dcfs::lane_acceptance::FormatRecord(record);
  if (!line.ok()) return Refused(line.status());
  if (absl::Status appended = AppendLine(record_path, *line); !appended.ok()) {
    return Refused(appended);
  }
  absl::PrintF("record (%s):\n%s\n", record_path, *line);
  if (record.result == dcfs::lane_acceptance::Result::kFailDirty) {
    absl::PrintF(
        "the tree has uncommitted changes: commit them, or pass "
        "--allow_dirty.\n");
  }
  return record.result == dcfs::lane_acceptance::Result::kPass ? 0
                                                               : kFailedExit;
}

}  // namespace

// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char **argv) {
  absl::SetProgramUsageMessage(kUsage);
  absl::ParseCommandLine(argc, argv);
  if (absl::GetFlag(FLAGS_record).empty()) {
    absl::FPrintF(stderr, "%s\nlane_acceptance: --record=FILE is required\n",
                  kUsage);
    return kErrorExit;
  }
  // The effective and the real id: a set-uid root run is root's too.
  for (uid_t id : {dcfs::syscalls::geteuid(), dcfs::syscalls::getuid()}) {
    if (absl::Status root = dcfs::lane_acceptance::CheckInvokingUser(id);
        !root.ok()) {
      return Refused(root);
    }
  }
  absl::StatusOr<Environment> environment = OwnEnvironment();
  if (!environment.ok()) return Refused(environment.status());
  absl::StatusOr<Inputs> inputs = FindInputs(argv[0]);
  if (!inputs.ok()) return Refused(inputs.status());
  absl::StatusOr<Digest> digest = ComputeDigest(*inputs);
  if (!digest.ok()) return Refused(digest.status());
  std::string record_path =
      FromWhereRun(*environment, absl::GetFlag(FLAGS_record));
  if (absl::GetFlag(FLAGS_stale)) return ReportStaleness(record_path, *digest);
  return Check(*environment, *inputs, *digest, record_path);
}
