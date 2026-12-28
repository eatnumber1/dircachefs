// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/hooked_repo.h"

// WIFEXITED and WEXITSTATUS: misc-include-cleaner attributes the POSIX macros
// to this C header (docs/style.md, "A POSIX macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <stdlib.h>

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "bedrock/subprocess.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"
#include "weakens/process_runner.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

// As a shell reports a program that could not be run.
constexpr int kNotRun = 127;

}  // namespace

HookedRepo::HookedRepo(std::string_view name) {
  absl::StatusOr<std::string> root = ScriptNewDirectory(name);
  if (!root.ok()) {
    ADD_FAILURE() << root.status();
    return;
  }
  root_ = *root;
  Git({"init", "-q", "-b", "main"});
  Git({"remote", "add", "origin", root_});
  Run("mkdir", {"-p", "tools/githooks"});
  for (std::string_view hook : {"COMMIT_MSG", "REFERENCE_TRANSACTION"}) {
    Run("cp", {"-L", ScriptPathFromEnv(hook), "tools/githooks/"});
  }
  // A runfile is read-only where Bazel stages it, and the installer copies the
  // hooks with their mode, twice in some tests.
  Run("chmod", {"-R", "u+w", "tools"});
  // weakens_tool reads its config from the commits: the first commit of each
  // test has it.
  Run("cp", {"-L", ScriptPathFromEnv("WEAKENS_CONF"), "tools/"});
  Git({"add", "tools/weakens.conf"});
  InstallHooks();
}

std::string HookedRepo::Path(std::string_view relative) const {
  return absl::StrCat(root_, "/", relative);
}

std::string HookedRepo::InstalledHook() const {
  return Path(".git/dcfs-hooks/commit_msg_hook");
}

ScriptOutcome HookedRepo::Run(std::string_view program,
                              const std::vector<std::string> &args,
                              const HookRunOptions &options) const {
  std::string built = ScriptPathFromEnv("INSTALL_HOOKS");
  HookVariables variables = {
      {"GIT_CONFIG_NOSYSTEM", "1"},
      {"GIT_CONFIG_GLOBAL", "/dev/null"},
      // No background maintenance or gc in the scratch repository.
      {"GIT_CONFIG_COUNT", "2"},
      {"GIT_CONFIG_KEY_0", "maintenance.auto"},
      {"GIT_CONFIG_VALUE_0", "false"},
      {"GIT_CONFIG_KEY_1", "gc.auto"},
      {"GIT_CONFIG_VALUE_1", "0"},
      {"GIT_AUTHOR_NAME", "Test"},
      {"GIT_AUTHOR_EMAIL", "t@example.com"},
      {"GIT_COMMITTER_NAME", "Test"},
      {"GIT_COMMITTER_EMAIL", "t@example.com"},
      {"BUILD_WORKSPACE_DIRECTORY", ""},
      {"BUILT", built.substr(0, built.rfind("/tools/"))},
      {"FAKE_BAZEL_LOG", Path(".git/bazel.log")},
      {"FAKE_BAZEL_FAILS", bazel_fails_ ? "1" : ""}};
  variables.insert(variables.end(), options.environment.begin(),
                   options.environment.end());
  absl::StatusOr<std::string> path = ResolveProgram(program, ScriptEnv("PATH"));
  if (!path.ok()) {
    ADD_FAILURE() << path.status();
    return {.exit_code = kNotRun};
  }
  std::vector<std::string> argv = {*path};
  argv.insert(argv.end(), args.begin(), args.end());
  absl::StatusOr<ProgramRun> run =
      RunProgram(*path, argv, Capture::kOutput,
                 {.directory = options.directory.empty()
                                   ? std::string_view(root_)
                                   : std::string_view(options.directory),
                  .environment = variables,
                  .input = options.input.value_or("")});
  if (!run.ok()) {
    ADD_FAILURE() << run.status();
    return {.exit_code = kNotRun};
  }
  return {.exit_code = WIFEXITED(run->wait_status)
                           ? WEXITSTATUS(run->wait_status)
                           : kNotRun,
          .output = run->output};
}

ScriptOutcome HookedRepo::TryGit(const std::vector<std::string> &args,
                                 const HookRunOptions &options) const {
  return Run("git", args, options);
}

std::string HookedRepo::Git(const std::vector<std::string> &args,
                            const HookRunOptions &options) const {
  ScriptOutcome run = TryGit(args, options);
  EXPECT_EQ(run.exit_code, 0) << "git " << absl::StrJoin(args, " ") << "\n"
                              << run.output;
  return std::string(absl::StripTrailingAsciiWhitespace(run.output));
}

std::string HookedRepo::Rev(std::string_view revision) const {
  return Git({"rev-parse", std::string(revision)});
}

void HookedRepo::InstallHooks(const std::vector<std::string> &args,
                              const HookRunOptions &options) const {
  ScriptOutcome run = Run(ScriptPathFromEnv("INSTALL_HOOKS"), args, options);
  EXPECT_EQ(run.exit_code, 0) << run.output;
}

void HookedRepo::Write(std::string_view relative, std::string_view text) const {
  EXPECT_THAT(ScriptWriteFile(Path(relative), text), IsOk());
}

ScriptOutcome HookedRepo::CommitMessage(std::string_view message) const {
  return TryGit({"commit", "-q", "--allow-empty", "-F", "-"},
                {.input = message});
}

ScriptOutcome HookedRepo::CommitFiles(
    const std::vector<std::pair<std::string, std::string>> &files,
    std::string_view subject, std::string_view trailers) const {
  for (const auto &[path, text] : files) {
    Write(path, text);
    Git({"add", path});
  }
  return TryGit({"commit", "-q", "-F", "-"},
                {.input = GoodMessage(subject, trailers)});
}

void HookedRepo::PutBazel(bool fails) {
  bazel_fails_ = fails;
  Run("cp", {"-L", ScriptPathFromEnv("FAKE_BAZEL"), "tools/bazel"});
}

std::string HookedRepo::BazelLog() const {
  absl::StatusOr<std::string> log = ScriptReadFile(Path(".git/bazel.log"));
  return log.ok() ? *log : "";
}

ScriptOutcome HookedRepo::RunWithEachGitFailing(
    std::string_view program, const std::vector<std::string> &args, int refused,
    size_t calls) const {
  std::string path = ScriptEnv("PATH");
  absl::StatusOr<std::string> git = ResolveProgram("git", path);
  if (!git.ok()) {
    ADD_FAILURE() << git.status();
    return {.exit_code = kNotRun};
  }
  Run("mkdir", {"-p", ".git/faulty"});
  Run("ln", {"-sf", ScriptPathFromEnv("FAULTY_GIT"), ".git/faulty/git"});
  auto run = [&](size_t fail_at) {
    Write(".git/git-calls", "");
    return Run(
        program, args,
        {.environment = {{"PATH", absl::StrCat(Path(".git/faulty"), ":", path)},
                         {"REAL_GIT", *git},
                         {"GIT_CALLS", Path(".git/git-calls")},
                         {"FAIL_AT", absl::StrCat(fail_at)}}});
  };
  for (size_t fail_at = 1; fail_at <= calls; ++fail_at) {
    ScriptOutcome failed = run(fail_at);
    EXPECT_EQ(failed.exit_code, refused)
        << "with call " << fail_at << " of git failing: " << failed.output;
  }
  return run(0);
}

std::string GoodMessage(std::string_view subject, std::string_view trailers) {
  return absl::StrCat("25.1: ", subject, "\n\nBody.\n\n", trailers,
                      "Co-Authored-By: N/A\n");
}

}  // namespace dcfs
