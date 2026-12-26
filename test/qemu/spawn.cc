// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/spawn.h"

#include <fcntl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/syscalls_process.h"
#include "test/qemu/environment.h"
#include "test/qemu/environment_of_this_process.h"

namespace dcfs {
namespace {

absl::Status ErrnoStatus(std::string_view what, int error) {
  return absl::InternalError(absl::StrCat(
      what, ": ", std::error_code(error, std::generic_category()).message()));
}

// The child's environment as `NAME=value` strings; the test's own is read with
// EnvironmentOfThisProcess, not environ.
absl::StatusOr<std::vector<std::string>> EnvironmentOf(
    const SpawnOptions &options) {
  absl::btree_map<std::string, std::string> variables;
  if (!options.replace_environment) {
    absl::StatusOr<Environment> own = EnvironmentOfThisProcess();
    if (!own.ok()) return own.status();
    for (const auto &[name, value] : own->Entries()) {
      variables[name] = value;
    }
  }
  for (const auto &[name, value] : options.environment) {
    variables[name] = value;
  }
  std::vector<std::string> text;
  text.reserve(variables.size());
  for (const auto &[name, value] : variables) {
    text.push_back(absl::StrCat(name, "=", value));
  }
  return text;
}

// Everything the pipe `fd` yields, then closes it.
absl::StatusOr<std::string> ReadAndClose(int fd) {
  // chosen: 4 KiB, one page; the output read does not depend on it.
  constexpr size_t kChunkBytes = 4096;
  char buffer[kChunkBytes];
  std::string output;
  ssize_t got = 0;
  while ((got = read(fd, buffer, sizeof(buffer))) != 0) {
    if (got < 0) {
      if (errno == EINTR) continue;
      break;
    }
    output.append(buffer, static_cast<size_t>(got));
  }
  int error = got < 0 ? errno : 0;
  close(fd);
  if (error != 0) return ErrnoStatus("read output", error);
  return output;
}

// The file actions that start the child in `options`' directory with its
// standard input and, per its capture, standard output and error as `out`.
std::vector<syscalls::SpawnAction> Actions(const SpawnOptions &options,
                                           int out) {
  std::vector<syscalls::SpawnAction> actions;
  if (!options.directory.empty()) {
    actions.push_back(
        syscalls::SpawnAction::Chdir(std::string(options.directory)));
  }
  std::string input = options.stdin_file.empty()
                          ? "/dev/null"
                          : std::string(options.stdin_file);
  actions.push_back(syscalls::SpawnAction::Open(STDIN_FILENO, input, O_RDONLY,
                                                /*mode=*/0));
  if (options.capture != SpawnCapture::kNothing) {
    actions.push_back(syscalls::SpawnAction::Dup2(out, STDOUT_FILENO));
  }
  if (options.capture == SpawnCapture::kOutput) {
    actions.push_back(syscalls::SpawnAction::Dup2(out, STDERR_FILENO));
  }
  return actions;
}

}  // namespace

absl::StatusOr<SpawnResult> Spawn(std::string_view path,
                                  std::span<const std::string> argv_text,
                                  const SpawnOptions &options) {
  absl::StatusOr<std::vector<std::string>> env_text = EnvironmentOf(options);
  if (!env_text.ok()) return env_text.status();
  bool capture = options.capture != SpawnCapture::kNothing;

  int pipe_fds[2] = {-1, -1};
  if (capture && pipe2(pipe_fds, O_CLOEXEC) != 0) {
    return ErrnoStatus("pipe2", errno);
  }
  absl::StatusOr<pid_t> spawned = syscalls::posix_spawn(
      path, Actions(options, pipe_fds[1]), argv_text, *env_text);
  if (capture) close(pipe_fds[1]);
  if (!spawned.ok()) {
    if (capture) close(pipe_fds[0]);
    return spawned.status();
  }
  pid_t pid = *spawned;
  SpawnResult result;
  absl::Status read_status = absl::OkStatus();
  if (capture) {
    absl::StatusOr<std::string> output = ReadAndClose(pipe_fds[0]);
    if (output.ok()) {
      result.output = *std::move(output);
    } else {
      read_status = output.status();
    }
  }
  while (waitpid(pid, &result.wait_status, 0) < 0) {
    if (errno != EINTR) return ErrnoStatus("waitpid", errno);
  }
  if (!read_status.ok()) return read_status;
  return result;
}

}  // namespace dcfs
