// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The program of a host_sh_test (host_sh.bzl, row F1523): PATH is the
// directory of the declared host tools alone, and SHELL is that directory's sh
// (a Debian dash): tar --to-command runs $SHELL, and a login shell may put the
// machine's PATH back. Usage: host_sh_launcher SCRIPT [ARG...]. DCFS_HOST_TOOLS
// names a file of that directory; without it the launcher exits 2. The
// script's exit status is the launcher's, since sh replaces it.
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_process.h"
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
  std::string directory = tools->substr(0, tools->rfind('/'));

  // The line a script written for this sh begins with (its interpreter is
  // DIRECTORY/sh) is read by the kernel only up to BINPRM_BUF_SIZE (256,
  // linux/binfmts.h) bytes. A sandbox stages the tools as links under its own,
  // longer directory; the directory the files are in is then the one used.
  if (directory.size() + kShebangOverhead > kShebangLimit) {
    absl::StatusOr<std::string> real = dcfs::syscalls::realpath(*tools);
    if (real.ok()) directory = real->substr(0, real->rfind('/'));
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
