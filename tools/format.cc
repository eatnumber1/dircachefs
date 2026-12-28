// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/format.h"

#include <initializer_list>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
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

// The command line of clang-format with `option` on `files`.
std::vector<std::string> CommandLine(
    const ClangFormat &clang_format, std::string_view root,
    const std::vector<std::string> &files,
    std::initializer_list<std::string> options) {
  std::vector<std::string> argv = {
      clang_format.program, absl::StrCat("--style=file:", clang_format.style)};
  argv.insert(argv.end(), options.begin(), options.end());
  for (const std::string &file : files) {
    argv.push_back(absl::StrCat(root, "/", file));
  }
  return argv;
}

}  // namespace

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
  ASSIGN_OR_RETURN(CommandResult tracked,
                   Git(runner, root, {"ls-files", "--", "*.c", "*.cc", "*.h"}));
  if (tracked.exit_code != 0) {
    return InternalErrorBuilder() << "git ls-files: " << tracked.output;
  }
  return OursOf(root, Lines(tracked.output));
}

absl::StatusOr<std::vector<std::string>> ChangedFilesToFormat(
    CommandRunner &runner, std::string_view root) {
  // A lane's origin is a checkout on this disk, and nothing else refreshes the
  // lane's origin/main. One that cannot be fetched leaves the ref as it is.
  ASSIGN_OR_RETURN(CommandResult origin,
                   Git(runner, root, {"remote", "get-url", "origin"}));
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
    CommandRunner &runner, const ClangFormat &clang_format,
    std::string_view root, const std::vector<std::string> &files) {
  // Without a file clang-format reads standard input.
  if (files.empty()) return FormatVerdict{.unformatted = {}, .output = ""};
  ASSIGN_OR_RETURN(CommandResult result,
                   runner.Run(CommandLine(clang_format, root, files,
                                          {"--dry-run", "-Werror"})));
  // clang-format names a file that would change "path:line:column: error: ".
  static const absl::NoDestructor<RE2> kDiagnostic(
      R"((?m)^(.+?):\d+:\d+: (?:warning|error): )");
  absl::btree_set<std::string> unformatted;
  std::string_view rest = result.output;
  std::string_view path;
  while (RE2::FindAndConsume(&rest, *kDiagnostic, &path)) {
    absl::ConsumePrefix(&path, absl::StrCat(root, "/"));
    unformatted.emplace(path);
  }
  if ((result.exit_code != 0) != !unformatted.empty()) {
    return InternalErrorBuilder() << "clang-format exited with "
                                  << result.exit_code << ": " << result.output;
  }
  return FormatVerdict{.unformatted = {unformatted.begin(), unformatted.end()},
                       .output = result.output};
}

absl::Status Format(CommandRunner &runner, const ClangFormat &clang_format,
                    std::string_view root,
                    const std::vector<std::string> &files) {
  // Without a file clang-format reads standard input.
  if (files.empty()) return absl::OkStatus();
  ASSIGN_OR_RETURN(CommandResult result,
                   runner.Run(CommandLine(clang_format, root, files, {"-i"})));
  if (result.exit_code != 0) {
    return InternalErrorBuilder() << "clang-format exited with "
                                  << result.exit_code << ": " << result.output;
  }
  return absl::OkStatus();
}

}  // namespace dcfs
