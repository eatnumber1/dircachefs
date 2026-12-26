// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The program of a host_sh_test (host_sh.bzl, row F1523): PATH is a short
// link to the directory of the declared host tools, alone, and SHELL is that
// link's sh
// (a Debian dash): tar --to-command runs $SHELL, and a login shell may put the
// machine's PATH back. Usage: host_sh_launcher SCRIPT [ARG...]. DCFS_HOST_TOOLS
// names a file of that directory; without it the launcher exits 2. The
// script's exit status is the launcher's, since sh replaces it.
#include <sys/stat.h>

#include <cstddef>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "test/qemu/environment.h"
#include "test/qemu/environment_of_this_process.h"
#include "test/qemu/host_tools_link.h"

namespace {

constexpr int kUsageExit = 2;
constexpr int kNotRunExit = 127;
// Where the short names of the tools' directories live, under a directory of
// the user's own: the path a script's `#!` line names, which the kernel reads
// only up to BINPRM_BUF_SIZE (256, linux/binfmts.h) bytes.
constexpr std::string_view kLinkParent = "/tmp/dcfs-host-tools-";

int Fail(const std::string &message, int code) {
  absl::FPrintF(stderr, "host_sh_launcher: %s\n", message);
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
  if (absl::StatusOr<struct stat> marker = dcfs::syscalls::stat(*tools);
      !marker.ok()) {
    return Fail(absl::StrCat("DCFS_HOST_TOOLS names no file (",
                             marker.status().ToString(), "): ", *tools),
                kUsageExit);
  }
  std::string directory = tools->substr(0, tools->rfind('/'));

  // The directory itself may be long (a sandbox stages the tools under its
  // own directory, and an output base can be deep), so PATH names a short
  // link to it.
  absl::StatusOr<std::string> link = dcfs::HostToolsLink(
      absl::StrCat(kLinkParent, dcfs::syscalls::geteuid()), directory);
  if (!link.ok()) return Fail(absl::StrCat(link.status()), kUsageExit);
  directory = *std::move(link);

  std::vector<std::string> args = {"sh"};
  for (std::string_view argument :
       dcfs::SpanOf(argv, static_cast<size_t>(argc)).subspan(1)) {
    args.emplace_back(argument);
  }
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
