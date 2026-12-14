// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/spawn.h"

#include <fcntl.h>
#include <spawn.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"

namespace dcfs::testonly {
namespace {

absl::Status ErrnoStatus(std::string_view what, int error) {
  return absl::InternalError(absl::StrCat(
      what, ": ", std::error_code(error, std::generic_category()).message()));
}

// The test's own environment, `NAME=value` entries.
std::vector<std::string_view> EnvironmentEntries() {
  std::vector<std::string_view> entries;
  for (char **entry = environ; *entry != nullptr; ++entry) {
    entries.emplace_back(*entry);
  }
  return entries;
}

// The child's environment as `NAME=value` strings.
std::vector<std::string> EnvironmentOf(const SpawnOptions &options) {
  std::map<std::string, std::string> variables;
  if (!options.replace_environment) {
    for (std::string_view entry : EnvironmentEntries()) {
      std::pair<std::string, std::string> pair =
          absl::StrSplit(entry, absl::MaxSplits('=', 1));
      variables[pair.first] = pair.second;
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

// Pointers to the strings of `text`, ending in null, for the shape the exec
// family takes.
std::vector<char *> Pointers(std::vector<std::string> &text) {
  std::vector<char *> pointers;
  pointers.reserve(text.size() + 1);
  for (std::string &item : text) pointers.push_back(item.data());
  pointers.push_back(nullptr);
  return pointers;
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
void AddActions(posix_spawn_file_actions_t *actions,
                const SpawnOptions &options, int out) {
  if (!options.directory.empty()) {
    posix_spawn_file_actions_addchdir_np(
        actions, std::string(options.directory).c_str());
  }
  std::string input = options.stdin_file.empty()
                          ? "/dev/null"
                          : std::string(options.stdin_file);
  posix_spawn_file_actions_addopen(actions, STDIN_FILENO, input.c_str(),
                                   O_RDONLY, 0);
  if (options.capture != SpawnCapture::kNothing) {
    posix_spawn_file_actions_adddup2(actions, out, STDOUT_FILENO);
  }
  if (options.capture == SpawnCapture::kOutput) {
    posix_spawn_file_actions_adddup2(actions, out, STDERR_FILENO);
  }
}

}  // namespace

absl::StatusOr<SpawnResult> Spawn(std::string_view path,
                                  std::span<const std::string> argv_text,
                                  const SpawnOptions &options) {
  std::vector<std::string> argv_copy(argv_text.begin(), argv_text.end());
  std::vector<char *> argv = Pointers(argv_copy);
  std::vector<std::string> env_text = EnvironmentOf(options);
  std::vector<char *> envp = Pointers(env_text);
  bool capture = options.capture != SpawnCapture::kNothing;

  int pipe_fds[2] = {-1, -1};
  if (capture && pipe2(pipe_fds, O_CLOEXEC) != 0) {
    return ErrnoStatus("pipe2", errno);
  }
  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  AddActions(&actions, options, pipe_fds[1]);
  pid_t pid = 0;
  std::string program(path);
  int spawned = posix_spawn(&pid, program.c_str(), &actions, nullptr,
                            argv.data(), envp.data());
  posix_spawn_file_actions_destroy(&actions);
  if (capture) close(pipe_fds[1]);
  if (spawned != 0) {
    if (capture) close(pipe_fds[0]);
    return ErrnoStatus(absl::StrCat("spawn ", path), spawned);
  }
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

}  // namespace dcfs::testonly
