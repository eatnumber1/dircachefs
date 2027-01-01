// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/format.h"

#include <cstddef>
#include <initializer_list>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/files.h"
#include "re2/re2.h"
#include "weakens/command_runner.h"

namespace dcfs {
namespace {

constexpr std::string_view kCarriedCopies = "tools/carried_copies.txt";

bool IsOurs(std::string_view path) {
  if (IsBazelFile(path)) return true;
  if (!path.ends_with(".c") && !path.ends_with(".cc") &&
      !path.ends_with(".h")) {
    return false;
  }
  // The known-bad fixtures of clang-format, the mutation run, and clang-tidy
  // and clang-query.
  return path != kFormatFixture &&
         !path.starts_with("tools/mutation/fixture") &&
         !(path.starts_with("tools/style_matchers/") &&
           path.ends_with("_bad.cc"));
}

// Whether the file at `path` decides how a file is formatted, or which are.
bool Decides(std::string_view path) {
  return path == ".clang-format" || path == "MODULE.bazel" ||
         path == "MODULE.bazel.lock" || path == kCarriedCopies ||
         path.starts_with("third_party/llvm/");
}

absl::StatusOr<CommandResult> Git(
    CommandRunner &runner, std::string_view root,
    std::initializer_list<std::string_view> arguments) {
  std::vector<std::string> argv = {"git", "-C", std::string(root)};
  argv.insert(argv.end(), arguments.begin(), arguments.end());
  return runner.Run(argv);
}

std::vector<std::string> Lines(std::string_view text) {
  return absl::StrSplit(text, '\n', absl::SkipEmpty());
}

absl::StatusOr<std::vector<std::string>> OursOf(
    std::string_view root, const std::vector<std::string> &paths) {
  ASSIGN_OR_RETURN(std::string carried,
                   ReadFileToString(absl::StrCat(root, "/", kCarriedCopies)));
  return FilesToFormat(paths, carried);
}

// One formatter and the files that are its own.
struct Run {
  std::string_view name;
  std::vector<std::string> check;   // the command line that changes nothing
  std::vector<std::string> format;  // the one that formats in place
  // Finds the path of a file that would change in what `check` prints.
  std::string_view unformatted;
};

// The runs that format `files`, below `root`. None for a formatter without a
// file, which would read standard input.
std::vector<Run> RunsOf(const Formatters &formatters, std::string_view root,
                        const std::vector<std::string> &files) {
  std::string style = absl::StrCat("--style=file:", formatters.style);
  Run cpp = {.name = "clang-format",
             .check = {formatters.clang_format, style, "--dry-run", "-Werror"},
             .format = {formatters.clang_format, style, "-i"},
             .unformatted = R"((?m)^(.+?):\d+:\d+: (?:warning|error): )"};
  // Without -config=off it reads a .buildifier.json of the checkout.
  Run bazel = {.name = "buildifier",
               .check = {formatters.buildifier, "-config=off", "-mode=check"},
               .format = {formatters.buildifier, "-config=off", "-mode=fix"},
               .unformatted = R"((?m)^(.+) # reformat$)"};
  size_t cpp_options = cpp.format.size();
  size_t bazel_options = bazel.format.size();
  for (const std::string &file : files) {
    Run &run = IsBazelFile(file) ? bazel : cpp;
    run.check.push_back(absl::StrCat(root, "/", file));
    run.format.push_back(run.check.back());
  }
  std::vector<Run> runs;
  if (cpp.format.size() > cpp_options) runs.push_back(std::move(cpp));
  if (bazel.format.size() > bazel_options) runs.push_back(std::move(bazel));
  return runs;
}

}  // namespace

bool IsBazelFile(std::string_view path) {
  std::string_view name = path.substr(path.rfind('/') + 1);
  return name.ends_with(".bazel") || name.ends_with(".bzl") ||
         name.ends_with(".BUILD") || name.starts_with("BUILD.") ||
         name == "BUILD";
}

std::vector<std::string> FilesToFormat(const std::vector<std::string> &paths,
                                       std::string_view carried_copies) {
  absl::flat_hash_set<std::string_view> unmodified;
  for (std::string_view line : absl::StrSplit(carried_copies, '\n')) {
    // path | status | ...; a comment has no such status.
    std::vector<std::string_view> fields = absl::StrSplit(line, '|');
    if (fields.size() > 1 && !line.starts_with('#') &&
        absl::StripAsciiWhitespace(fields[1]) == "unmodified") {
      unmodified.insert(absl::StripAsciiWhitespace(fields[0]));
    }
  }
  std::vector<std::string> files;
  absl::c_copy_if(paths, std::back_inserter(files),
                  [&](const std::string &path) {
                    return IsOurs(path) && !unmodified.contains(path);
                  });
  return files;
}

absl::StatusOr<std::vector<std::string>> TrackedFilesToFormat(
    CommandRunner &runner, std::string_view root) {
  ASSIGN_OR_RETURN(CommandResult tracked, Git(runner, root, {"ls-files"}));
  if (tracked.exit_code != 0) {
    return InternalErrorBuilder() << "git ls-files: " << tracked.output;
  }
  return OursOf(root, Lines(tracked.output));
}

absl::StatusOr<std::vector<std::string>> ChangedFilesToFormat(
    CommandRunner &runner, std::string_view root) {
  // A lane's origin is a checkout on this disk, and nothing else refreshes the
  // lane's origin/main. One that cannot be fetched leaves the ref as it is.
  // `remote get-url` complains of a checkout with no origin, and the runner
  // logs what git complains of. This one prints the word "origin" there, which
  // is no path, so nothing is fetched.
  ASSIGN_OR_RETURN(CommandResult origin,
                   Git(runner, root, {"ls-remote", "--get-url", "origin"}));
  // git may print a warning beside what it is asked for.
  if (origin.exit_code == 0 &&
      absl::c_any_of(Lines(origin.output), [](std::string_view line) {
        return line.starts_with('/');
      })) {
    RETURN_IF_ERROR(Git(runner, root,
                        {"fetch", "-q", "--no-tags", "origin",
                         "+refs/heads/main:refs/remotes/origin/main"})
                        .status());
  }
  ASSIGN_OR_RETURN(
      CommandResult start,
      Git(runner, root, {"merge-base", "HEAD", "refs/remotes/origin/main"}));
  if (start.exit_code != 0) return TrackedFilesToFormat(runner, root);
  // Against the files as they are, so staged or not makes no difference.
  ASSIGN_OR_RETURN(CommandResult differing,
                   Git(runner, root,
                       {"diff", "--name-only", "--no-renames", "--merge-base",
                        "refs/remotes/origin/main"}));
  ASSIGN_OR_RETURN(
      CommandResult added,
      Git(runner, root, {"ls-files", "--others", "--exclude-standard"}));
  if (differing.exit_code != 0 || added.exit_code != 0) {
    return InternalErrorBuilder()
           << "git cannot list what the branch changes: " << differing.output
           << added.output;
  }
  absl::btree_set<std::string> changed;
  for (std::string &path :
       Lines(absl::StrCat(differing.output, added.output))) {
    if (Decides(path)) return TrackedFilesToFormat(runner, root);
    // One the branch deletes is not there.
    if (syscalls::stat(absl::StrCat(root, "/", path)).ok()) {
      changed.insert(path);
    }
  }
  return OursOf(root, {changed.begin(), changed.end()});
}

absl::StatusOr<FormatVerdict> CheckFormat(
    CommandRunner &runner, const Formatters &formatters, std::string_view root,
    const std::vector<std::string> &files) {
  FormatVerdict verdict;
  absl::btree_set<std::string> unformatted;
  for (const Run &run : RunsOf(formatters, root, files)) {
    ASSIGN_OR_RETURN(CommandResult result, runner.Run(run.check));
    RE2 diagnostic(run.unformatted);
    std::string_view rest = result.output;
    std::string_view path;
    bool found = false;
    while (RE2::FindAndConsume(&rest, diagnostic, &path)) {
      absl::ConsumePrefix(&path, absl::StrCat(root, "/"));
      unformatted.emplace(path);
      found = true;
    }
    if ((result.exit_code != 0) != found) {
      return InternalErrorBuilder()
             << run.name << " exited with " << result.exit_code << ": "
             << result.output;
    }
    absl::StrAppend(&verdict.output, result.output);
  }
  verdict.unformatted = {unformatted.begin(), unformatted.end()};
  return verdict;
}

absl::Status Format(CommandRunner &runner, const Formatters &formatters,
                    std::string_view root,
                    const std::vector<std::string> &files) {
  for (const Run &run : RunsOf(formatters, root, files)) {
    ASSIGN_OR_RETURN(CommandResult result, runner.Run(run.format));
    if (result.exit_code != 0) {
      return InternalErrorBuilder()
             << run.name << " exited with " << result.exit_code << ": "
             << result.output;
    }
  }
  return absl::OkStatus();
}

}  // namespace dcfs
