// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The commit-msg hook (githooks(5)): judges the message in the file git names
// as CI does, and the commit it makes (tools/commit_subjects_hook.h).

//   commit_msg_hook [--just-built | --just-installed] FILE

// tools/githooks/commit-msg starts the copy that `tools/bazel run
// //tools:install_hooks` puts in GIT_COMMON_DIR/dcfs-hooks, and with none there
// has Bazel build one and starts that (--just-built). A copy that is missing,
// or older than its sources in the checkout, is installed again, and Bazel's
// output is shown only if that fails. The guarded main checkout, whose hooks
// that would point back at the tree, only builds and starts it. No commit goes
// unjudged: what cannot be built or run refuses it. Bazel builds here and does
// not run: `run` would start the program under .bazelrc's --run_under, which
// takes only tests when root starts it.

#include <sys/stat.h>

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "bedrock/environment.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "tools/commit_subjects_hook.h"
#include "tools/git_hook.h"
#include "tools/text_files.h"
#include "weakens/process_runner.h"

namespace {

using dcfs::ProgramRun;
using dcfs::RunProgram;

constexpr char kUsage[] =
    "usage: commit_msg_hook [--just-built | --just-installed] FILE\n";
constexpr std::string_view kJustBuilt = "--just-built";
constexpr std::string_view kJustInstalled = "--just-installed";
constexpr std::string_view kBazel = "tools/bazel";
// The exit code of a hook that had no verdict; git refuses the commit.
constexpr int kNoVerdict = 2;

// Whether a source of the hook in the checkout, tracked or not, is newer than
// the copy at `installed`.
absl::StatusOr<bool> IsStale(std::string_view path,
                             const std::string &installed) {
  ASSIGN_OR_RETURN(struct stat copy, dcfs::syscalls::stat(installed));
  ASSIGN_OR_RETURN(
      std::string sources,
      dcfs::GitOutput(path, {"ls-files", "--cached", "--others", "--",
                             "tools/commit_msg_hook*", "tools/commit_subjects*",
                             "tools/git_hook.*"}));
  auto time = [](const struct stat &file) {
    return std::tuple(file.st_mtim.tv_sec, file.st_mtim.tv_nsec);
  };
  for (std::string_view source :
       absl::StrSplit(sources, '\n', absl::SkipEmpty())) {
    absl::StatusOr<struct stat> file = dcfs::syscalls::stat(source);
    // A tracked file that the checkout has deleted.
    if (absl::IsNotFound(file.status())) continue;
    RETURN_IF_ERROR(file.status());
    if (time(*file) > time(copy)) return true;
  }
  return false;
}

// Builds //tools:NAME of the checkout and gives the path of the program.
absl::StatusOr<std::string> Build(std::string_view name) {
  std::vector<std::string> argv = {
      std::string(kBazel), "build", "--config=remote",
      "--remote_download_outputs=toplevel", absl::StrCat("//tools:", name)};
  ASSIGN_OR_RETURN(ProgramRun run,
                   RunProgram(kBazel, argv, dcfs::Capture::kOutput));
  if (run.wait_status != 0) {
    return dcfs::InternalErrorBuilder()
           << run.output << "\n//tools:" << name << " could not be built";
  }
  return absl::StrCat("bazel-bin/tools/", name);
}

// Runs the hook's program `argv` and gives the exit code of this one.
absl::StatusOr<int> HandOver(const std::vector<std::string> &argv) {
  ASSIGN_OR_RETURN(ProgramRun run,
                   RunProgram(argv.front(), argv, dcfs::Capture::kNothing));
  return run.wait_status == 0 ? 0 : kNoVerdict;
}

// Installs the hooks' programs of the checkout.
absl::Status Install() {
  ASSIGN_OR_RETURN(std::string installer, Build("install_hooks"));
  ASSIGN_OR_RETURN(int exit_code, HandOver({installer}));
  if (exit_code == 0) return absl::OkStatus();
  return dcfs::InternalErrorBuilder() << installer << " failed";
}

absl::StatusOr<int> Judge(std::string_view path, const std::string &file) {
  ASSIGN_OR_RETURN(std::string raw, dcfs::ReadTextFile(file));
  // git-stripspace(1): an editor's template comments are no part of it.
  ASSIGN_OR_RETURN(
      std::string message,
      dcfs::GitOutput(path, {"stripspace", "--strip-comments"}, raw));
  dcfs::ProcessRunner runner{std::string(path)};
  dcfs::CommitHookResult result = dcfs::RunCommitMessageHook(
      runner, absl::StrCat("commit-msg\t", message, std::string_view("\0", 1)));
  absl::FPrintF(stderr, "%s", result.error_output);
  return result.exit_code;
}

absl::StatusOr<int> Run(std::string_view mode, const std::string &file) {
  ASSIGN_OR_RETURN(auto environment, dcfs::ReadEnvironment());
  const std::string &path = environment["PATH"];
  if (mode == kJustInstalled) return Judge(path, file);
  ASSIGN_OR_RETURN(std::string common, dcfs::GitCommonDirectory(path));
  std::string installed = absl::StrCat(common, "/dcfs-hooks/commit_msg_hook");
  ASSIGN_OR_RETURN(bool guarded, dcfs::GuardsMain(path));
  if (mode == kJustBuilt) {
    if (!guarded) RETURN_IF_ERROR(Install());
    return Judge(path, file);
  }
  ASSIGN_OR_RETURN(bool stale, IsStale(path, installed));
  if (!stale) return Judge(path, file);
  if (guarded) {
    absl::FPrintF(stderr, "commit-msg: %s is stale; building it again\n",
                  installed);
    ASSIGN_OR_RETURN(std::string built, Build("commit_msg_hook"));
    return HandOver({built, std::string(kJustBuilt), file});
  }
  absl::FPrintF(stderr,
                "commit-msg: %s is stale; installing it (%s run "
                "//tools:install_hooks)\n",
                installed, kBazel);
  RETURN_IF_ERROR(Install());
  return HandOver({installed, std::string(kJustInstalled), file});
}

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  // The one place argv gets a length (bedrock/span_of.h).
  std::span<char *absl_nonnull> argv_span =
      dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string_view> args(argv_span.begin(), argv_span.end());
  std::string_view mode;
  if (args.size() > 2 && (args[1] == kJustBuilt || args[1] == kJustInstalled)) {
    mode = args[1];
    args.erase(args.begin() + 1);
  }
  if (args.size() != 2) {
    absl::FPrintF(stderr, "%s", kUsage);
    return kNoVerdict;
  }
  absl::StatusOr<int> status = Run(mode, std::string(args[1]));
  if (!status.ok()) {
    absl::FPrintF(stderr, "commit-msg: %s\n", status.status().ToString());
    return kNoVerdict;
  }
  return *status;
}
