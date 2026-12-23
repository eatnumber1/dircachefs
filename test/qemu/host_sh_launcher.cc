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
#include <cstdint>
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
#include "dcfs/span_of.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_process.h"
#include "test/qemu/environment.h"
#include "test/qemu/environment_of_this_process.h"

namespace {

constexpr int kUsageExit = 2;
constexpr int kNotRunExit = 127;
// Where the short names of the tools' directories live, under a directory of
// the user's own: the path a script's `#!` line names, which the kernel reads
// only up to BINPRM_BUF_SIZE (256, linux/binfmts.h) bytes.
constexpr std::string_view kLinkParent = "/tmp/dcfs-host-tools-";
constexpr mode_t kParentMode = 0700;
constexpr mode_t kUnsafeMode = 022;  // Group and other may write.
constexpr uint64_t kFnvOffset = 14695981039346656037ULL;
constexpr uint64_t kFnvPrime = 1099511628211ULL;

int Fail(const std::string &message, int code) {
  (void)std::fprintf(stderr, "host_sh_launcher: %s\n", message.c_str());
  return code;
}

// A name for `directory` that is as short as any other and the same on every
// run (FNV-1a, 64 bits): absl's hash is seeded per process.
std::string ShortName(std::string_view directory) {
  uint64_t hash = kFnvOffset;
  for (char c : directory) {
    hash = (hash ^ static_cast<unsigned char>(c)) * kFnvPrime;
  }
  return absl::StrFormat("%016x", hash);
}

// A link to `directory` at a path that does not grow with it, since the
// kernel reads a #! line only so far and a sandbox or a deep output base
// makes the directory's own path long: PATH, and so every `#!$PATH/sh` a
// script writes, is that link. The link's parent is the user's own and
// closed to others, so no one else can put a different directory behind it;
// a symlink in its place is refused, not followed. Links accumulate, one per
// distinct directory, and are never removed: a link whose directory is gone
// dangles, which harms nothing. Under Bazel's sandbox /tmp is each action's
// own, so nothing outlives a test there.
absl::StatusOr<std::string> ShortLink(const std::string &directory) {
  std::string parent = absl::StrCat(kLinkParent, dcfs::syscalls::geteuid());
  // An existing parent is the answer too; the checks below judge what is there.
  (void)dcfs::syscalls::mkdir(parent, kParentMode);
  absl::StatusOr<struct stat> made = dcfs::syscalls::stat(parent);
  if (!made.ok()) return made.status();
  // stat follows a symlink, which readlink alone says is one.
  if (dcfs::syscalls::readlink(parent).ok() || !S_ISDIR(made->st_mode) ||
      made->st_uid != dcfs::syscalls::geteuid() ||
      (made->st_mode & kUnsafeMode) != 0) {
    return absl::FailedPreconditionError(absl::StrCat(
        parent, " is not a directory of this user's alone; fix: ", "remove ",
        parent, " (another user or a stale run made it)"));
  }
  std::string link = absl::StrCat(parent, "/", ShortName(directory));
  // The name is the directory's hash, so what the link says is a function of
  // its name: symlink(2) makes it whole or not at all, and a run that loses
  // the race to another run of the same directory finds the same target. A
  // link that says another directory is a hash collision, refused.
  absl::Status made_link = dcfs::syscalls::symlink(directory, link);
  absl::StatusOr<std::string> current = dcfs::syscalls::readlink(link);
  if (!current.ok()) return made_link.ok() ? current.status() : made_link;
  if (*current != directory) {
    return absl::FailedPreconditionError(absl::StrCat(link, " names ", *current,
                                                      ", not ", directory,
                                                      "; fix: remove ", link));
  }
  return link;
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
  absl::StatusOr<std::string> link = ShortLink(directory);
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
