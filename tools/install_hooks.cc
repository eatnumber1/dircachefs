// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Enable tracked hooks locally; run with `bazel run //tools:install_hooks`.
// `-- --guard-main`, in the main checkout only, also makes
// tools/githooks/reference-transaction refuse to move main over a range the
// presubmit (tools/presubmit_main.cc) has not passed. Then the hooks run
// from copies in GIT_COMMON_DIR/hooks, which a tip's work tree cannot replace
// before main moves (the hook's header says why and how they are refreshed),
// and the presubmit there is the binary built here: it runs BASE's own
// presubmit on a range, so a copy that is older than main is still the right
// judge.

// The commit-msg hook runs the commit_subjects binary this puts in
// GIT_COMMON_DIR/dcfs-hooks, in every checkout it installs the hooks in, and
// that runs the weakens_tool and grows_tool put beside it.

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/environment.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "tools/process_runner.h"

namespace {

namespace syscalls = dcfs::syscalls;

constexpr char kUsage[] = "usage: install_hooks [--guard-main]\n";

// Runs `argv` (argv[0] found on `path`) with its output the caller's own.
absl::Status Run(std::string_view path, const std::vector<std::string> &argv) {
  ASSIGN_OR_RETURN(std::string program,
                   dcfs::ResolveProgram(argv.front(), path));
  ASSIGN_OR_RETURN(dcfs::ProgramRun run,
                   dcfs::RunProgram(program, argv, dcfs::Capture::kNothing));
  if (run.wait_status != 0) {
    return dcfs::InternalErrorBuilder() << argv.front() << " failed";
  }
  return absl::OkStatus();
}

// `git ARGS`, standard output captured.
absl::StatusOr<std::string> Git(std::string_view path,
                                std::vector<std::string> args) {
  args.insert(args.begin(), "git");
  ASSIGN_OR_RETURN(std::string git, dcfs::ResolveProgram("git", path));
  ASSIGN_OR_RETURN(dcfs::ProgramRun run,
                   dcfs::RunProgram(git, args, dcfs::Capture::kStdout));
  if (run.wait_status != 0) {
    return dcfs::InternalErrorBuilder() << "git " << args[1] << " failed";
  }
  return std::string(absl::StripAsciiWhitespace(run.output));
}

// Puts a copy of `from` at `to` in one rename: a presubmit that is running
// keeps its own file.
absl::Status Install(std::string_view path, const std::string &from,
                     const std::string &to) {
  std::string staged = absl::StrCat(to, ".new");
  RETURN_IF_ERROR(Run(path, {"cp", "-L", from, staged}));
  RETURN_IF_ERROR(syscalls::chmod(staged, 0755));
  return syscalls::rename(staged, to);
}

absl::Status Install(std::string_view path, bool guard_main,
                     const std::string &tools) {
  if (!guard_main) {
    // Git's own message says what is wrong outside a checkout.
    RETURN_IF_ERROR(Run(path, {"git", "config", "--local", "core.hooksPath",
                               "tools/githooks"}));
  }
  ASSIGN_OR_RETURN(
      std::string common,
      Git(path, {"rev-parse", "--path-format=absolute", "--git-common-dir"}));
  std::string private_dir = absl::StrCat(common, "/dcfs-hooks");
  RETURN_IF_ERROR(Run(path, {"mkdir", "-p", private_dir}));
  for (std::string_view name :
       {"commit_subjects", "weakens_tool", "grows_tool"}) {
    RETURN_IF_ERROR(Install(path, absl::StrCat(tools, "/", name),
                            absl::StrCat(private_dir, "/", name)));
  }
  if (!guard_main) return absl::OkStatus();
  std::string hooks = absl::StrCat(common, "/hooks");
  RETURN_IF_ERROR(Run(path, {"mkdir", "-p", hooks}));
  RETURN_IF_ERROR(Run(path, {"cp", "-R", "tools/githooks/.", hooks + "/"}));
  RETURN_IF_ERROR(Install(path, absl::StrCat(tools, "/presubmit"),
                          absl::StrCat(hooks, "/presubmit")));
  // The programs this binary replaced: a copy left here would still run for
  // whoever types its old path.
  for (std::string_view old : {"history_gate", "history_gate.sh"}) {
    absl::Status removed = syscalls::unlink(absl::StrCat(hooks, "/", old));
    if (absl::IsNotFound(removed)) removed = absl::OkStatus();
    RETURN_IF_ERROR(removed);
  }
  RETURN_IF_ERROR(Run(path, {"git", "config", "--local", "--type=bool",
                             "dcfs.guardMain", "true"}));
  // pack-refs (which `git gc` runs) prunes main's loose ref in a transaction
  // the hook cannot tell from main's deletion, so this checkout packs no refs.
  RETURN_IF_ERROR(Run(path, {"git", "config", "--local", "--type=bool",
                             "gc.packRefs", "false"}));
  return Run(path, {"git", "config", "--local", "core.hooksPath", hooks});
}

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char **argv) {
  // The one place argv gets a length (bedrock/span_of.h).
  std::span<char *> argv_span = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string_view> args(argv_span.begin(), argv_span.end());
  std::string_view option = args.size() > 1 ? args[1] : "";
  if (args.size() > 2 || (!option.empty() && option != "--guard-main")) {
    absl::FPrintF(stderr, "%s", kUsage);
    return 2;
  }
  auto environment = dcfs::ReadEnvironment();
  if (!environment.ok()) {
    absl::FPrintF(stderr, "install_hooks: %s\n",
                  environment.status().ToString());
    return 2;
  }
  // The binaries this installs sit beside this one, in the output tree of
  // `bazel run` and in a test's runfiles.
  absl::StatusOr<std::string> self = syscalls::readlink("/proc/self/exe");
  if (!self.ok()) {
    absl::FPrintF(stderr, "install_hooks: %s\n", self.status().ToString());
    return 2;
  }
  std::string tools = self->substr(0, self->rfind('/'));
  // Bazel's run command sets BUILD_WORKSPACE_DIRECTORY to the invoking
  // checkout. git-config(1), core.hooksPath: relative paths use the hook's
  // working directory.
  auto workspace = environment->find("BUILD_WORKSPACE_DIRECTORY");
  if (workspace != environment->end() && !workspace->second.empty()) {
    if (absl::Status moved = syscalls::chdir(workspace->second); !moved.ok()) {
      absl::FPrintF(stderr, "install_hooks: %s\n", moved.ToString());
      return 2;
    }
  }
  absl::Status installed =
      Install((*environment)["PATH"], option == "--guard-main", tools);
  if (!installed.ok()) {
    absl::FPrintF(stderr, "install_hooks: %s\n", installed.ToString());
    return 1;
  }
  return 0;
}
