// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/git_hook.h"

// WIFEXITED and WEXITSTATUS: misc-include-cleaner attributes the POSIX macros
// to this C header (docs/style.md, "A POSIX macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <stdlib.h>
#include <sys/stat.h>

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "weakens/command_runner.h"
#include "weakens/process_runner.h"

namespace dcfs {
namespace {

absl::StatusOr<ProgramRun> Git(std::string_view path,
                               const std::vector<std::string> &args,
                               std::optional<std::string_view> input) {
  std::vector<std::string> argv = {"git"};
  argv.insert(argv.end(), args.begin(), args.end());
  ASSIGN_OR_RETURN(std::string git, ResolveProgram("git", path));
  return RunProgram(git, argv, Capture::kStdout, {.input = input});
}

}  // namespace

std::string HookManifestPath(std::string_view installed_program) {
  return absl::StrCat(installed_program, ".sources");
}

absl::StatusOr<std::string> HookSourceManifest(
    CommandRunner &runner, std::string_view workspace,
    std::span<const std::string_view> sources) {
  std::vector<std::string> list_argv = {
      "git", "ls-files", "--cached", "--others", "--exclude-standard", "--"};
  for (std::string_view pathspec : sources) {
    list_argv.emplace_back(pathspec);
  }
  ASSIGN_OR_RETURN(CommandResult listed, runner.Run(list_argv));
  if (listed.exit_code != 0) {
    return InternalErrorBuilder() << absl::StrJoin(list_argv, " ") << " failed";
  }
  absl::btree_set<std::string> unique_files;
  for (std::string_view file :
       absl::StrSplit(listed.output, '\n', absl::SkipEmpty())) {
    unique_files.emplace(file);
  }
  std::vector<std::string> existing;
  std::vector<std::string> hash_argv = {"git", "hash-object", "--no-filters",
                                        "--"};
  for (const std::string &file : unique_files) {
    std::string full_path =
        workspace == "." ? file : absl::StrCat(workspace, "/", file);
    absl::StatusOr<struct stat> info = syscalls::stat(full_path);
    // A tracked file that the checkout has deleted is no longer in the work
    // tree; omitting it makes its deletion differ from the recorded manifest.
    if (absl::IsNotFound(info.status())) continue;
    RETURN_IF_ERROR(info.status());
    existing.push_back(file);
    hash_argv.push_back(std::move(full_path));
  }
  if (existing.empty()) return std::string();
  ASSIGN_OR_RETURN(CommandResult hashed, runner.Run(hash_argv));
  if (hashed.exit_code != 0) {
    return InternalErrorBuilder() << absl::StrJoin(hash_argv, " ") << " failed";
  }
  std::vector<std::string_view> hashes =
      absl::StrSplit(hashed.output, '\n', absl::SkipEmpty());
  if (hashes.size() != existing.size()) {
    return InternalErrorBuilder()
           << "git hash-object returned " << hashes.size() << " hashes for "
           << existing.size() << " files";
  }
  std::string manifest;
  for (size_t i = 0; i < existing.size(); ++i) {
    absl::StrAppend(&manifest, hashes[i], " ", existing[i], "\n");
  }
  return manifest;
}

absl::StatusOr<std::string> GitOutput(std::string_view path,
                                      const std::vector<std::string> &args,
                                      std::optional<std::string_view> input) {
  ASSIGN_OR_RETURN(ProgramRun run, Git(path, args, input));
  if (run.wait_status != 0) {
    return InternalErrorBuilder()
           << "git " << absl::StrJoin(args, " ") << " failed";
  }
  return run.output;
}

absl::StatusOr<bool> GitSays(std::string_view path,
                             const std::vector<std::string> &args) {
  ASSIGN_OR_RETURN(ProgramRun run, Git(path, args, std::nullopt));
  if (run.wait_status == 0) return true;
  if (WIFEXITED(run.wait_status) && WEXITSTATUS(run.wait_status) == 1) {
    return false;
  }
  return InternalErrorBuilder()
         << "git " << absl::StrJoin(args, " ") << " failed";
}

absl::StatusOr<std::string> GitCommonDirectory(std::string_view path) {
  ASSIGN_OR_RETURN(std::string directory,
                   GitOutput(path, {"rev-parse", "--path-format=absolute",
                                    "--git-common-dir"}));
  return std::string(absl::StripTrailingAsciiWhitespace(directory));
}

absl::StatusOr<bool> GuardsMain(std::string_view path) {
  ASSIGN_OR_RETURN(std::string value,
                   GitOutput(path, {"config", "--type=bool", "--default=false",
                                    "dcfs.guardMain"}));
  return value == "true\n";
}

}  // namespace dcfs
