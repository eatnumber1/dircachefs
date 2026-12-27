// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/cov_lcov.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/testonly/files.h"

namespace dcfs {
namespace {

constexpr uint64_t kFirstArtifactCount = uint64_t{1} << 31;

// The field of the count in DA:<line>,<count>[,<checksum>] and in
// BRDA:<line>,<block>,<branch>,<count, or - for a line that never ran>.
constexpr std::size_t kLineCount = 1;
constexpr std::size_t kBranchCount = 3;

// The count `text` of the report's line `line`, if it is an artifact, with
// `what` before it, or "".
absl::StatusOr<std::string> Artifact(std::string_view what,
                                     std::string_view text,
                                     std::string_view line) {
  uint64_t count = 0;
  if (!absl::SimpleAtoi(text, &count)) {
    return InvalidArgumentErrorBuilder()
           << "the report has the line '" << line << "', which has no count";
  }
  if (count < kFirstArtifactCount) return "";
  return absl::StrCat(what, " count ", count, "\n");
}

// The profiles in `directory`, in order. An error names each that `profdata`
// cannot read: a process killed as it wrote one leaves it truncated.
absl::StatusOr<std::vector<std::string>> ReadableProfiles(
    const std::string &profdata, const std::string &directory) {
  ASSIGN_OR_RETURN(std::vector<std::string> names, ListDirectory(directory));
  std::vector<std::string> profiles;
  std::string unreadable;
  for (const std::string &name : names) {
    if (!absl::EndsWith(name, ".profraw")) continue;
    std::string path = absl::StrCat(directory, "/", name);
    ASSIGN_OR_RETURN(
        ProgramRun shown,
        RunProgram(profdata, std::vector<std::string>{profdata, "show", path},
                   Capture::kOutput));
    if (shown.wait_status != 0) {
      absl::StrAppend(&unreadable, "\nunreadable profile ", path);
    }
    profiles.push_back(path);
  }
  if (!unreadable.empty()) return InvalidArgumentErrorBuilder() << unreadable;
  return profiles;
}

// The standard output of `argv`. Its standard error is the caller's.
absl::StatusOr<std::string> OutputOf(const std::vector<std::string> &argv) {
  ASSIGN_OR_RETURN(ProgramRun ran,
                   RunProgram(argv.front(), argv, Capture::kStdout));
  if (ran.wait_status == 0) return ran.output;
  return InternalErrorBuilder()
         << argv[0] << " " << argv[1] << " failed (wait status "
         << ran.wait_status << ")";
}

// The compiler records paths under /proc/self/cwd, Bazel's compilation
// directory. The lcov files of the source tree say `bedrock/status.cc`.
std::string WithTreePaths(std::string_view exported) {
  std::string report;
  for (std::string_view line : absl::StrSplit(exported, '\n')) {
    if (absl::ConsumePrefix(&line, "SF:/proc/self/cwd/")) {
      absl::StrAppend(&report, "SF:");
    }
    absl::StrAppend(&report, line, "\n");
  }
  // The last line's end began one more.
  report.pop_back();
  return report;
}

}  // namespace

absl::StatusOr<std::string> CountArtifacts(std::string_view lcov) {
  std::string artifacts;
  std::string_view file;
  for (std::string_view line : absl::StrSplit(lcov, '\n')) {
    std::string_view value = line;
    if (absl::ConsumePrefix(&value, "SF:")) {
      file = value;
      continue;
    }
    bool is_branch = absl::ConsumePrefix(&value, "BRDA:");
    if (!is_branch && !absl::ConsumePrefix(&value, "DA:")) continue;
    std::vector<std::string_view> fields = absl::StrSplit(value, ',');
    std::size_t count = is_branch ? kBranchCount : kLineCount;
    if (fields.size() <= count) {
      return InvalidArgumentErrorBuilder()
             << "the report has the line '" << line << "', which has no count";
    }
    if (fields[count] == "-") continue;
    std::string what = is_branch
                           ? absl::StrCat(file, ":", fields[0], " branch ",
                                          fields[1], ".", fields[2])
                           : absl::StrCat(file, ":", fields[0], " line");
    ASSIGN_OR_RETURN(std::string artifact, Artifact(what, fields[count], line));
    artifacts += artifact;
  }
  return artifacts;
}

absl::Status ExportLcov(const LcovExport &wanted) {
  ASSIGN_OR_RETURN(std::vector<std::string> profiles,
                   ReadableProfiles(wanted.llvm_profdata, wanted.profiles));
  if (profiles.empty()) {
    absl::FPrintF(stderr,
                  "no .profraw in %s (no instrumented binary exited "
                  "normally)\n",
                  wanted.profiles);
    return WriteStringToFile(wanted.lcov, "");
  }
  if (wanted.objects.empty()) {
    return InvalidArgumentErrorBuilder() << "profiles, but of no binary";
  }
  std::string merged = absl::StrCat(wanted.profiles, "/merged.profdata");
  std::vector<std::string> merge = {wanted.llvm_profdata, "merge", "-sparse",
                                    "--failure-mode=all", "-o",    merged};
  merge.insert(merge.end(), profiles.begin(), profiles.end());
  RETURN_IF_ERROR(OutputOf(merge).status());

  std::vector<std::string> command = {
      wanted.llvm_cov, "export", "-format=lcov",
      absl::StrCat("-instr-profile=", merged),
      R"(-ignore-filename-regex=(^|/)external/|_test\.cc$|/testonly/)"};
  // llvm-cov takes the first binary by its place and the others by a flag.
  for (std::size_t index = 1; index < wanted.objects.size(); ++index) {
    command.push_back(absl::StrCat("-object=", wanted.objects[index]));
  }
  command.push_back(wanted.objects.front());
  ASSIGN_OR_RETURN(std::string exported, OutputOf(command));
  std::string report = WithTreePaths(exported);
  RETURN_IF_ERROR(WriteStringToFile(wanted.lcov, report));

  ASSIGN_OR_RETURN(std::string artifacts, CountArtifacts(report));
  if (artifacts.empty()) return absl::OkStatus();
  return FailedPreconditionErrorBuilder()
         << "counts that are counter-underflow artifacts, not counts "
            "(docs/coverage.md):\n"
         << artifacts;
}

}  // namespace dcfs
