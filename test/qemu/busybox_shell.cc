// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/busybox_shell.h"

#include <fcntl.h>
#include <spawn.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"

namespace dcfs::testonly {
namespace {

namespace fs = std::filesystem;

absl::Status FromError(std::string_view what, const std::error_code &error) {
  if (!error) return absl::OkStatus();
  return absl::InternalError(absl::StrCat(what, ": ", error.message()));
}

absl::Status ErrnoStatus(std::string_view what) {
  return FromError(what, std::error_code(errno, std::generic_category()));
}

}  // namespace

absl::StatusOr<BusyboxShell> BusyboxShell::Create(
    const std::vector<std::string> &applets) {
  const char *busybox = getenv("BUSYBOX");
  const char *tmp = getenv("TEST_TMPDIR");
  if (busybox == nullptr || tmp == nullptr) {
    return absl::FailedPreconditionError("BUSYBOX and TEST_TMPDIR are unset");
  }
  std::string pattern = absl::StrCat(tmp, "/shell.XXXXXX");
  if (mkdtemp(pattern.data()) == nullptr) {
    return absl::InternalError(absl::StrCat("mkdtemp ", pattern));
  }
  BusyboxShell shell(pattern);
  std::error_code error;
  fs::create_directory(shell.Path("bin"), error);
  if (error) return FromError("mkdir bin", error);
  fs::copy_file(fs::absolute(busybox), shell.Path("bin/busybox"), error);
  if (error) return FromError("copy busybox", error);
  for (const std::string &applet : applets) {
    fs::create_symlink("busybox", shell.Path(absl::StrCat("bin/", applet)),
                       error);
    if (error) return FromError(absl::StrCat("link ", applet), error);
  }
  return shell;
}

BusyboxShell::~BusyboxShell() {
  if (work_.empty()) return;
  std::error_code ignored;
  fs::remove_all(work_, ignored);
}

std::string BusyboxShell::Path(std::string_view name) const {
  return absl::StrCat(work_, "/", name);
}

absl::Status BusyboxShell::WriteFile(std::string_view name,
                                     std::string_view contents) {
  const fs::path path = Path(name);
  std::error_code error;
  fs::create_directories(path.parent_path(), error);
  if (error) return FromError(absl::StrCat("mkdir for ", name), error);
  std::ofstream out(path, std::ios::binary);
  out << contents;
  out.close();
  if (!out) return absl::InternalError(absl::StrCat("write ", name));
  return absl::OkStatus();
}

absl::Status BusyboxShell::AddCommand(std::string_view name,
                                      std::string_view body) {
  const std::string relative = absl::StrCat("bin/", name);
  absl::Status written = WriteFile(relative, body);
  if (!written.ok()) return written;
  std::error_code error;
  fs::permissions(Path(relative), fs::perms::owner_exec, fs::perm_options::add,
                  error);
  return FromError(absl::StrCat("chmod ", name), error);
}

void BusyboxShell::AddFunction(std::string_view name, std::string_view body) {
  absl::StrAppend(&functions_, name, "() {\n", body, "\n}\n");
}

absl::StatusOr<ShellRun> BusyboxShell::Sh(
    std::string_view script, const std::vector<std::string> &args,
    ShellCapture capture,
    const std::vector<std::pair<std::string, std::string>> &environment) {
  std::vector<std::string> argv_text = {"sh", "-c",
                                        absl::StrCat(functions_, script), "sh"};
  argv_text.insert(argv_text.end(), args.begin(), args.end());
  std::vector<std::string> env_text;
  for (const auto &[name, value] : environment) {
    env_text.push_back(absl::StrCat(name, "=", value));
  }
  env_text.push_back(absl::StrCat("PATH=", Path("bin")));
  auto pointers = [](std::vector<std::string> &text) {
    std::vector<char *> out;
    for (std::string &item : text) out.push_back(item.data());
    out.push_back(nullptr);
    return out;
  };
  std::vector<char *> argv = pointers(argv_text);
  std::vector<char *> envp = pointers(env_text);

  int pipe_fds[2];
  if (pipe2(pipe_fds, O_CLOEXEC) != 0) return ErrnoStatus("pipe2");
  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null",
                                   O_RDONLY, 0);
  posix_spawn_file_actions_adddup2(&actions, pipe_fds[1], STDOUT_FILENO);
  if (capture == ShellCapture::kOutput) {
    posix_spawn_file_actions_adddup2(&actions, pipe_fds[1], STDERR_FILENO);
  }
  pid_t pid = 0;
  const std::string busybox = Path("bin/busybox");
  int spawned = posix_spawn(&pid, busybox.c_str(), &actions, nullptr,
                            argv.data(), envp.data());
  posix_spawn_file_actions_destroy(&actions);
  close(pipe_fds[1]);
  if (spawned != 0) {
    close(pipe_fds[0]);
    return FromError("spawn busybox",
                     std::error_code(spawned, std::generic_category()));
  }
  ShellRun run;
  // chosen: 4 KiB, one page; the output read does not depend on it.
  constexpr size_t kChunkBytes = 4096;
  char buffer[kChunkBytes];
  ssize_t got = 0;
  while ((got = read(pipe_fds[0], buffer, sizeof(buffer))) != 0) {
    if (got < 0) {
      if (errno == EINTR) continue;
      break;
    }
    run.output.append(buffer, static_cast<size_t>(got));
  }
  const int read_error = got < 0 ? errno : 0;
  close(pipe_fds[0]);
  while (waitpid(pid, &run.wait_status, 0) < 0) {
    if (errno != EINTR) return ErrnoStatus("waitpid");
  }
  if (read_error != 0) {
    return FromError("read output",
                     std::error_code(read_error, std::generic_category()));
  }
  return run;
}

absl::StatusOr<std::string> BusyboxShell::Output(
    std::string_view script, const std::vector<std::string> &args,
    const std::vector<std::pair<std::string, std::string>> &environment) {
  absl::StatusOr<ShellRun> run =
      Sh(script, args, ShellCapture::kStdout, environment);
  if (!run.ok()) return run.status();
  return run->output;
}

absl::StatusOr<std::string> BusyboxShell::RunFunction(
    std::string_view quiet_lib, const std::vector<std::string> &libs,
    std::string_view function, const std::vector<std::string> &args,
    std::string_view stdin_path) {
  std::string script = "FAILED=0\n";
  if (!quiet_lib.empty()) {
    absl::StrAppend(&script, ". '", quiet_lib, "' >/dev/null 2>&1 || true\n");
  }
  for (const std::string &lib : libs) {
    absl::StrAppend(&script, ". '", lib, "'\nFAILED=0\n");
  }
  if (!stdin_path.empty())
    absl::StrAppend(&script, "exec <'", stdin_path, "'\n");
  absl::StrAppend(&script, "rc=0\n\"$@\" || rc=$?\necho \"rc=${rc}\"\n");
  std::vector<std::string> argv = {std::string(function)};
  argv.insert(argv.end(), args.begin(), args.end());
  return Output(script, argv);
}

}  // namespace dcfs::testonly
