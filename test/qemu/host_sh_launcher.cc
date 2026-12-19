// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The program of a host_sh_test (host_sh.bzl, row F1523): PATH is the
// directory of the declared host tools alone, and SHELL is that directory's sh
// (a Debian dash): tar --to-command runs $SHELL, and a login shell may put the
// machine's PATH back. Usage: host_sh_launcher SCRIPT [ARG...]. DCFS_HOST_TOOLS
// names a file of that directory; without it the launcher exits 2. The
// script's exit status is the launcher's, since sh replaces it.
#include <sys/stat.h>

#include <cstdio>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_set.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_process.h"
#include "dcfs/testonly/files.h"
#include "test/qemu/environment.h"
#include "test/qemu/environment_of_this_process.h"

namespace {

constexpr int kUsageExit = 2;
constexpr int kNotRunExit = 127;
constexpr size_t kShebangLimit = 255;
constexpr size_t kShebangOverhead = 5;  // The two bytes of the marker and /sh.

int Fail(const std::string &message, int code) {
  (void)std::fprintf(stderr, "host_sh_launcher: %s\n", message.c_str());
  return code;
}

// The names in `directory` that host_tools did not declare there: anything
// but APPLETS, a name it lists, and a NAME.cfg beside a listed name. Bazel
// does not remove an output an earlier build declared, so a real tools
// directory may keep an applet that is no longer one.
absl::StatusOr<std::vector<std::string>> Undeclared(
    const std::string &directory) {
  absl::StatusOr<std::string> listed =
      dcfs::ReadFileToString(absl::StrCat(directory, "/APPLETS"));
  if (!listed.ok()) return listed.status();
  absl::flat_hash_set<std::string> declared = {"APPLETS"};
  for (std::string_view name :
       absl::StrSplit(*listed, '\n', absl::SkipEmpty())) {
    declared.insert(std::string(name));
    declared.insert(absl::StrCat(name, ".cfg"));
  }
  absl::StatusOr<std::vector<std::string>> names =
      dcfs::ListDirectory(directory);
  if (!names.ok()) return names.status();
  std::vector<std::string> undeclared;
  for (const std::string &name : *names) {
    if (!declared.contains(name)) undeclared.push_back(name);
  }
  return undeclared;
}

// The directory of the real path of `tools`, the one the staged links name,
// for when the staged directory is too long for a #! line: refused when it
// holds anything host_tools did not declare.
absl::StatusOr<std::string> RealDirectory(const std::string &tools) {
  // main has stat'd `tools`, so it resolves; realpath fails only as stat would.
  absl::StatusOr<std::string> real = dcfs::syscalls::realpath(tools);
  if (!real.ok()) return real.status();
  std::string directory = real->substr(0, real->rfind('/'));
  absl::StatusOr<std::vector<std::string>> undeclared = Undeclared(directory);
  if (!undeclared.ok()) return undeclared.status();
  if (!undeclared->empty()) {
    return absl::FailedPreconditionError(
        absl::StrCat("the tools directory ", directory,
                     " holds names APPLETS does not declare: ",
                     absl::StrJoin(*undeclared, " "),
                     "; fix: bazel clean, which removes them"));
  }
  return directory;
}

}  // namespace

int main(int argc, char **argv) {
  absl::StatusOr<dcfs::Environment> environment =
      dcfs::EnvironmentOfThisProcess();
  if (!environment.ok()) {
    return Fail(absl::StrCat(environment.status()), kUsageExit);
  }
  std::optional<std::string> tools = environment->Get("DCFS_HOST_TOOLS");
  if (!tools.has_value() || tools->empty()) {
    return Fail("DCFS_HOST_TOOLS is required (host_sh_test sets it)",
                kUsageExit);
  }
  if (argc < 2) return Fail("usage: host_sh_launcher SCRIPT [ARG...]", 2);

  if ((*tools)[0] != '/') {
    absl::StatusOr<std::string> here = dcfs::syscalls::getcwd();
    if (!here.ok()) return Fail(absl::StrCat(here.status()), kUsageExit);
    *tools = absl::StrCat(*here, "/", *tools);
  }
  if (absl::StatusOr<struct stat> marker = dcfs::syscalls::stat(*tools);
      !marker.ok()) {
    return Fail(absl::StrCat("DCFS_HOST_TOOLS names no file (",
                             marker.status().ToString(), "): ", *tools),
                kUsageExit);
  }
  std::string directory = tools->substr(0, tools->rfind('/'));

  // The line a script written for this sh begins with (its interpreter is
  // DIRECTORY/sh) is read by the kernel only up to BINPRM_BUF_SIZE (256,
  // linux/binfmts.h) bytes. A sandbox stages the tools as links under its own,
  // longer directory; the directory the files are in is then the one used.
  if (directory.size() + kShebangOverhead > kShebangLimit) {
    absl::StatusOr<std::string> real = RealDirectory(*tools);
    if (!real.ok()) return Fail(absl::StrCat(real.status()), kUsageExit);
    directory = *std::move(real);
  }
  if (directory.size() + kShebangOverhead > kShebangLimit) {
    return Fail("the tools directory is too long for a #! line: " + directory,
                kUsageExit);
  }

  std::vector<std::string> args = {"sh"};
  for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);
  std::vector<std::string> variables;
  for (const auto &[name, value] :
       environment->With("PATH", directory)
           .With("SHELL", absl::StrCat(directory, "/sh"))
           .Entries()) {
    variables.push_back(absl::StrCat(name, "=", value));
  }
  absl::Status status =
      dcfs::syscalls::execve(absl::StrCat(directory, "/sh"), args, variables);
  return Fail(absl::StrCat(status), kNotRunExit);
}
