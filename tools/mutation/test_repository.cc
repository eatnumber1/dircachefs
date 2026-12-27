// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/test_repository.h"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "tools/script_test.h"
#include "weakens/process_runner.h"

namespace dcfs {

absl::StatusOr<TestRepository> TestRepository::Create(std::string_view name) {
  ASSIGN_OR_RETURN(std::string path, ScriptNewDirectory(name));
  TestRepository repository(std::move(path));
  RETURN_IF_ERROR(repository.Git({"init", "-q"}).status());
  // In the repository, so that the git of the code under test has it too.
  RETURN_IF_ERROR(
      repository.Git({"config", "maintenance.auto", "false"}).status());
  RETURN_IF_ERROR(repository.Git({"config", "gc.auto", "0"}).status());
  return repository;
}

absl::StatusOr<std::string> TestRepository::Commit(
    const absl::btree_map<std::string, std::string> &files) {
  for (const auto &[file, text] : files) {
    RETURN_IF_ERROR(ScriptWriteFile(absl::StrCat(path_, "/", file), text));
  }
  RETURN_IF_ERROR(Git({"add", "-A"}).status());
  RETURN_IF_ERROR(Git({"commit", "-q", "-m", "c"}).status());
  return Git({"rev-parse", "HEAD"});
}

absl::StatusOr<std::string> TestRepository::Git(
    const std::vector<std::string> &arguments) {
  ASSIGN_OR_RETURN(std::string git, ResolveProgram("git", ScriptEnv("PATH")));
  std::vector<std::pair<std::string, std::string>> environment = {
      {"GIT_CONFIG_NOSYSTEM", "1"},   {"GIT_CONFIG_GLOBAL", "/dev/null"},
      {"GIT_AUTHOR_NAME", "Test"},    {"GIT_AUTHOR_EMAIL", "t@example.com"},
      {"GIT_COMMITTER_NAME", "Test"}, {"GIT_COMMITTER_EMAIL", "t@example.com"}};
  ASSIGN_OR_RETURN(ScriptOutcome run,
                   RunScript(git, arguments,
                             {.directory = path_, .environment = environment}));
  if (run.exit_code != 0) {
    return InternalErrorBuilder()
           << "git exited " << run.exit_code << ": " << run.output;
  }
  return std::string(absl::StripTrailingAsciiWhitespace(run.output));
}

}  // namespace dcfs
