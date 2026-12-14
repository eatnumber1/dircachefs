// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/busybox_shell.h"

// mkdtemp: misc-include-cleaner attributes it to this C header, not <cstdlib>
// (docs/style.md, "A POSIX macro" gives the same for the macros).
// NOLINTNEXTLINE(modernize-deprecated-headers): mkdtemp is declared here.
#include <stdlib.h>

#include <filesystem>
#include <fstream>
#include <ios>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "test/qemu/environment.h"
#include "test/qemu/environment_of_this_process.h"
#include "test/qemu/spawn.h"

namespace dcfs::testonly {
namespace {

namespace fs = std::filesystem;

absl::Status FromError(std::string_view what, const std::error_code &error) {
  if (!error) return absl::OkStatus();
  return absl::InternalError(absl::StrCat(what, ": ", error.message()));
}

}  // namespace

absl::StatusOr<BusyboxShell> BusyboxShell::Create(
    const std::vector<std::string> &applets) {
  ASSIGN_OR_RETURN(Environment environment, EnvironmentOfThisProcess());
  const std::optional<std::string> busybox = environment.Get("BUSYBOX");
  const std::optional<std::string> tmp = environment.Get("TEST_TMPDIR");
  if (!busybox || !tmp) {
    return absl::FailedPreconditionError("BUSYBOX and TEST_TMPDIR are unset");
  }
  std::string pattern = absl::StrCat(*tmp, "/shell.XXXXXX");
  if (mkdtemp(pattern.data()) == nullptr) {
    return absl::InternalError(absl::StrCat("mkdtemp ", pattern));
  }
  BusyboxShell shell(pattern);
  std::error_code error;
  fs::create_directory(shell.Path("bin"), error);
  if (error) return FromError("mkdir bin", error);
  fs::copy_file(fs::absolute(*busybox), shell.Path("bin/busybox"), error);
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
                                     std::string_view contents) const {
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
                                      std::string_view body) const {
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
  std::vector<std::pair<std::string, std::string>> env = environment;
  env.emplace_back("PATH", Path("bin"));
  absl::StatusOr<SpawnResult> spawned = Spawn(
      Path("bin/busybox"), argv_text,
      {.capture = capture == ShellCapture::kOutput ? SpawnCapture::kOutput
                                                   : SpawnCapture::kStdout,
       .environment = env,
       .replace_environment = true});
  if (!spawned.ok()) return spawned.status();
  return ShellRun{.wait_status = spawned->wait_status,
                  .output = std::move(spawned->output)};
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
  if (!stdin_path.empty()) {
    absl::StrAppend(&script, "exec <'", stdin_path, "'\n");
  }
  absl::StrAppend(&script, "rc=0\n\"$@\" || rc=$?\necho \"rc=${rc}\"\n");
  std::vector<std::string> argv = {std::string(function)};
  argv.insert(argv.end(), args.begin(), args.end());
  return Output(script, argv);
}

}  // namespace dcfs::testonly
