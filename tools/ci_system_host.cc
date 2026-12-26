// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/ci_system_host.h"

// sigset_t is attributed to this header, and SIGINT, SIGTERM and sigaddset(3)
// to <signal.h>.
#include <bits/types/sigset_t.h>
// NOLINTNEXTLINE(modernize-deprecated-headers): the declarations' header.
#include <signal.h>
#include <sys/stat.h>
#include <sys/types.h>

// WIFSIGNALED, WTERMSIG and WEXITSTATUS: misc-include-cleaner attributes the
// POSIX macros to this C header (docs/style.md, "A POSIX macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <stdlib.h>

#include <cstddef>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "tools/ci_test_driver.h"
#include "tools/process_runner.h"

namespace dcfs {
absl::StatusOr<CiProcessResult> CiSystemHost::Run(
    std::span<const std::string> argv, bool capture_stdout) {
  if (argv.empty()) return InvalidArgumentErrorBuilder() << "no program";
  ASSIGN_OR_RETURN(std::string program, ResolveProgram(argv.front(), path_));
  // What this process wrote so far comes before what the child writes; a
  // failed flush loses output no more than a shell's would.
  (void)std::fflush(stdout);
  (void)std::fflush(stderr);
  ASSIGN_OR_RETURN(
      ProgramRun run,
      RunProgram(
          program, argv, capture_stdout ? Capture::kStdout : Capture::kNothing,
          {.forwarded_signals = signals_.has_value() ? &*signals_ : nullptr}));
  // As a shell reports it: 128 plus the signal for a death by signal (bash(1),
  // "Exit Status": 128+N for a fatal signal N).
  constexpr int kSignalStatusBase = 128;
  return CiProcessResult{
      .exit_code = WIFSIGNALED(run.wait_status)
                       ? kSignalStatusBase + WTERMSIG(run.wait_status)
                       : WEXITSTATUS(run.wait_status),
      .output = std::move(run.output)};
}

absl::Status CiSystemHost::MakeDirectories(std::string_view path) {
  std::string prefix = path.starts_with('/') ? "/" : "";
  for (std::string_view part : absl::StrSplit(path, '/', absl::SkipEmpty())) {
    absl::StrAppend(&prefix, part);
    // The mode mkdir -p gives the directories it makes, before the umask.
    constexpr mode_t kDirectoryMode = 0777;
    if (absl::Status made = syscalls::mkdir(prefix, kDirectoryMode);
        !made.ok() && !absl::IsAlreadyExists(made)) {
      return made;
    }
    absl::StrAppend(&prefix, "/");
  }
  ASSIGN_OR_RETURN(struct stat found, syscalls::stat(path));
  if (!S_ISDIR(found.st_mode)) {
    return FailedPreconditionErrorBuilder() << path << " is not a directory";
  }
  return absl::OkStatus();
}

absl::StatusOr<std::string> CiSystemHost::WriteTemporaryFile(
    std::string_view contents) {
  std::string path = absl::StrCat(temporary_directory_, "/tmp.XXXXXXXXXX");
  ASSIGN_OR_RETURN(FileDescriptor file, syscalls::mkstemp(path));
  while (!contents.empty()) {
    absl::StatusOr<size_t> written =
        BackingWrite(file, contents.data(), contents.size());
    if (!written.ok()) {
      // The file is of no use to the caller, who never learns its name.
      RemoveFile(path);
      return written.status();
    }
    contents.remove_prefix(*written);
  }
  return path;
}

void CiSystemHost::RemoveFile(std::string_view path) {
  syscalls::unlink(path).IgnoreError();
}

void CiSystemHost::Out(std::string_view text) {
  absl::FPrintF(stdout, "%s", text);
  (void)std::fflush(stdout);
}

void CiSystemHost::Err(std::string_view text) {
  absl::FPrintF(stderr, "%s", text);
  (void)std::fflush(stderr);
}

CiSystemHost CiHostFor(const CiVariables &variables) {
  auto path = variables.find("PATH");
  auto temporary = variables.find("TMPDIR");
  return {path == variables.end() ? "" : path->second,
          temporary == variables.end() || temporary->second.empty()
              ? "/tmp"
              : temporary->second};
}

CiEnvironment CiEnvironmentFor(const CiVariables &variables) {
  CiEnvironment environment;
  auto kvm = variables.find("DCFS_CI_KVM");
  environment.kvm = kvm != variables.end() && kvm->second == "1";
  auto profile = variables.find("DCFS_CI_PROFILE");
  if (profile != variables.end()) environment.profile = profile->second;
  return environment;
}

absl::Status CiEnterWorkspace(const CiVariables &variables) {
  auto workspace = variables.find("BUILD_WORKSPACE_DIRECTORY");
  if (workspace == variables.end() || workspace->second.empty()) {
    return absl::OkStatus();
  }
  return syscalls::chdir(workspace->second);
}

absl::Status CiForwardSignals(CiSystemHost &host) {
  sigset_t forwarded;
  sigemptyset(&forwarded);
  sigaddset(&forwarded, SIGINT);
  sigaddset(&forwarded, SIGTERM);
  RETURN_IF_ERROR(syscalls::pthread_sigmask(SIG_BLOCK, forwarded));
  ASSIGN_OR_RETURN(FileDescriptor signals, syscalls::signalfd(forwarded));
  host.ForwardSignals(std::move(signals));
  return absl::OkStatus();
}

}  // namespace dcfs
