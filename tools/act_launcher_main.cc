// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// nektos/act with this repository's settings (third_party/act/README.md):
//
//   bazel run //third_party/act -- -j presubmit
//
// The arguments go to act, whose exit code this ends with, or 2 when act could
// not be started. Docker on this machine may be a production system: act only
// makes containers and volumes of its own and removes them afterwards, and
// nothing here prunes or changes anything else.
#include <sys/stat.h>

#include <cerrno>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/files.h"
#include "tools/act_launcher.h"
#include "tools/script_test.h"

namespace {

constexpr int kNotRun = 2;

// The environment variable `name`, or `otherwise` if it is unset or empty.
std::string VariableOr(std::string_view name, std::string_view otherwise) {
  std::string value = dcfs::ScriptEnv(name);
  return value.empty() ? std::string(otherwise) : value;
}

// Runs `command`, whose program env(1) finds in $PATH.
absl::StatusOr<dcfs::ProgramRun> RunFromPath(std::vector<std::string> command,
                                             dcfs::Capture capture) {
  command.insert(command.begin(), "/usr/bin/env");
  return dcfs::RunProgram(command.front(), command, capture);
}

// Makes the directory `path` and those above it that are missing.
absl::Status MakeDirectories(const std::string &path) {
  // chosen: rwxr-xr-x, as mkdir(1) makes them under the usual umask.
  constexpr mode_t kMode = 0755;
  for (size_t end = path.find('/', 1);; end = path.find('/', end + 1)) {
    absl::Status made = dcfs::syscalls::mkdir(path.substr(0, end), kMode);
    if (!made.ok() && dcfs::StatusToErrno(made) != EEXIST) return made;
    if (end == std::string::npos) return absl::OkStatus();
  }
}

// Pulls the runner image unless docker has it: its digest cannot change.
absl::Status PullImage(const std::string &image) {
  ASSIGN_OR_RETURN(dcfs::ProgramRun present,
                   RunFromPath({"docker", "image", "inspect", image},
                               dcfs::Capture::kOutput));
  if (present.wait_status == 0) return absl::OkStatus();
  std::vector<std::string> pull = {"docker", "pull", image};
  ASSIGN_OR_RETURN(dcfs::ProgramRun pulled,
                   RunFromPath(pull, dcfs::Capture::kNothing));
  if (pulled.wait_status != 0) {
    return dcfs::InternalErrorBuilder() << "docker pull " << image << " failed";
  }
  return absl::OkStatus();
}

// The host's Bazel repository cache, or empty if there is none.
absl::StatusOr<std::string> RepositoryCache() {
  std::string home = dcfs::ScriptEnv("HOME");
  if (home.empty()) {
    return dcfs::InvalidArgumentErrorBuilder() << "HOME is not set";
  }
  std::string user = dcfs::ScriptEnv("USER");
  if (user.empty()) {
    ASSIGN_OR_RETURN(dcfs::ProgramRun id,
                     RunFromPath({"id", "-un"}, dcfs::Capture::kStdout));
    user = absl::StripAsciiWhitespace(id.output);
    if (id.wait_status != 0 || user.empty()) {
      return dcfs::InternalErrorBuilder() << "id -un names no user";
    }
  }
  std::string cache =
      absl::StrCat(home, "/.cache/bazel/_bazel_", user, "/cache/repos");
  absl::StatusOr<struct stat> st = dcfs::syscalls::stat(cache);
  return st.ok() && S_ISDIR(st->st_mode) ? cache : "";
}

// The absolute path of the runfile `name` of this program, started as `self`
// in the directory `here`. `bazel build` makes the manifest but not the tree.
absl::StatusOr<std::string> Runfile(const std::string &self,
                                    const std::string &here,
                                    std::string_view name) {
  std::string path = absl::StrCat(
      VariableOr("RUNFILES_DIR", absl::StrCat(self, ".runfiles")), "/", name);
  if (!dcfs::syscalls::stat(path).ok()) {
    ASSIGN_OR_RETURN(std::string manifest, dcfs::ReadFileToString(absl::StrCat(
                                               self, ".runfiles_manifest")));
    ASSIGN_OR_RETURN(path, dcfs::PathInManifest(manifest, name));
  }
  // act starts in the repository, where a relative path means something else.
  return path.starts_with('/') ? path : absl::StrCat(here, "/", path);
}

// Returns only on failure.
absl::Status Run(const std::string &self, std::span<const std::string> args) {
  ASSIGN_OR_RETURN(std::string here, dcfs::syscalls::getcwd());
  ASSIGN_OR_RETURN(std::string text,
                   dcfs::ReadFileToString(absl::StrCat(self, ".options")));
  ASSIGN_OR_RETURN(dcfs::ActFiles files, dcfs::ParseActFiles(text));
  ASSIGN_OR_RETURN(std::string act, Runfile(self, here, files.act));
  ASSIGN_OR_RETURN(std::string image_file,
                   Runfile(self, here, files.image_file));
  ASSIGN_OR_RETURN(std::string image, dcfs::ReadFileToString(image_file));
  // `bazel run` starts its program in the runfiles and says where it was
  // called; the program itself is called from the repository.
  std::string repository = VariableOr("BUILD_WORKSPACE_DIRECTORY", here);
  dcfs::ActSettings settings = {
      .act = act,
      .image = std::string(absl::StripAsciiWhitespace(image)),
      .state = VariableOr("DCFS_ACT_STATE", absl::StrCat(repository, "/.act")),
      // chosen: 6 GiB, what a presubmit job needs with room to spare.
      .memory = VariableOr("DCFS_ACT_MEMORY", "6g"),
      .ci_bazelrc = !dcfs::ScriptEnv("DCFS_CI_BAZELRC").empty()};
  RETURN_IF_ERROR(dcfs::syscalls::chdir(repository));
  for (std::string_view name : {"/actions", "/cache", "/artifacts"}) {
    RETURN_IF_ERROR(MakeDirectories(absl::StrCat(settings.state, name)));
  }
  RETURN_IF_ERROR(PullImage(settings.image));
  ASSIGN_OR_RETURN(settings.repository_cache, RepositoryCache());
  if (dcfs::ScriptEnv("DCFS_ACT_NO_KVM").empty()) {
    settings.kvm_group = dcfs::DeviceGroup("/dev/kvm");
  }
  absl::FPrintF(stderr, "%s", dcfs::ActKvmNote(settings));
  return dcfs::syscalls::execv(settings.act, dcfs::ActArgv(settings, args));
}

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  std::span<char *absl_nonnull> words =
      dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string> args(words.begin() + 1, words.end());
  absl::Status failed = Run(words.front(), args);
  absl::FPrintF(stderr, "act: %s\n", failed.ToString());
  return kNotRun;
}
