// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/cut_removal.h"

#include <fcntl.h>
#include <linux/stat.h>
// include-cleaner looks for the SIG* macros in <signal.h>, not <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros' header
#include <signal.h>
#include <sys/inotify.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ret_check.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "dcfs/file_handle.h"
#include "test/qemu/guest/cthon04_test.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

std::string Errno(const absl::Status &status) {
  return absl::StrCat("errno ", StatusToErrno(status));
}

}  // namespace

absl::Status Removal::Run(std::string_view dir) const {
  std::string path = absl::StrCat(dir, "/", name);
  if (replaced.empty()) return BackingUnlinkat(DirFd::kCwd, path, flags);
  return syscalls::rename(path, absl::StrCat(dir, "/", replaced));
}

absl::Status MakeTree(const std::string &dir) {
  RETURN_IF_ERROR(Mkdir(dir));
  for (std::string_view name : kFiles) {
    if (name == "two") continue;
    RETURN_IF_ERROR(WriteFile(absl::StrCat(dir, "/", name),
                              absl::StrCat("the data of ", name)));
  }
  RETURN_IF_ERROR(BackingLinkat(DirFd::kCwd, absl::StrCat(dir, "/one"),
                                DirFd::kCwd, absl::StrCat(dir, "/two"), 0));
  return Mkdir(absl::StrCat(dir, "/dir"));
}

absl::StatusOr<Handles> HandlesOf(const std::string &dir) {
  Handles handles;
  for (std::string_view file : {"gone", "one", "old", "new", "kept", "dir"}) {
    ASSIGN_OR_RETURN(FileDescriptor fd,
                     BackingOpenat(DirFd::kCwd, absl::StrCat(dir, "/", file),
                                   O_PATH | O_NOFOLLOW));
    ASSIGN_OR_RETURN(handles[std::string(file)], FileHandle::FromFd(fd));
  }
  return handles;
}

std::string Seen(const absl::StatusOr<FileDescriptor> &fd) {
  if (!fd.ok()) return absl::StrCat("open: ", Errno(fd.status()));
  absl::StatusOr<struct statx> stx = BackingStatx(
      *fd, "", AT_EMPTY_PATH | AT_STATX_FORCE_SYNC, STATX_BASIC_STATS);
  std::string seen =
      stx.ok() ? absl::StrCat("mode ", absl::Hex(stx->stx_mode), " links ",
                              stx->stx_nlink, " size ", stx->stx_size)
               : absl::StrCat("stat: ", Errno(stx.status()));
  constexpr size_t kAFile = 64;  // Longer than any of the test.
  std::array<char, kAFile> data = {};
  absl::StatusOr<size_t> read = BackingPread(*fd, data.data(), data.size(), 0);
  return absl::StrCat(
      seen, ", read: ",
      read.ok() ? std::string_view(data.data(), *read) : Errno(read.status()));
}

absl::StatusOr<std::vector<std::string>> LookAt(const std::string &root,
                                                const std::string &dir,
                                                const Handles &handles) {
  ASSIGN_OR_RETURN(FileDescriptor mount_fd,
                   BackingOpenat(DirFd::kCwd, root, O_RDONLY | O_DIRECTORY));
  std::vector<std::string> lines;
  for (const auto &[file, handle] : handles) {
    lines.push_back(absl::StrCat("handle of ", file, ": ",
                                 Seen(handle.OpenOn(mount_fd, O_RDONLY))));
  }
  ASSIGN_OR_RETURN(std::vector<std::string> tree, Snapshot(dir));
  for (const std::string &line : tree) {
    lines.push_back(absl::StrCat("tree: ", line));
  }
  ASSIGN_OR_RETURN(struct stat st, BackingFstatat(DirFd::kCwd, dir, 0));
  lines.push_back(absl::StrCat("links of the directory: ", st.st_nlink));
  return lines;
}

absl::StatusOr<HeldRemoval> HeldRemoval::Start(const DaemonMount &dcfs,
                                               const Removal &removal,
                                               const std::string &dir,
                                               const std::string &backing_dir) {
  ASSIGN_OR_RETURN(FileDescriptor watch, syscalls::inotify_init1(0));
  RETURN_IF_ERROR(
      syscalls::inotify_add_watch(watch, backing_dir, IN_DELETE | IN_MOVED_TO)
          .status());
  ASSIGN_OR_RETURN(pid_t daemon, dcfs.Running());
  HeldRemoval held;
  ASSIGN_OR_RETURN(auto ends, syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  held.said_ = std::move(ends.first);
  // Longer than the guest may live, in microseconds.
  constexpr std::string_view kHold =
      "inject=unlinkat,renameat2:delay_exit=2000000000";
  std::vector<std::string> argv = {"/usr/bin/strace",
                                   "-f",
                                   "-o",
                                   "/dev/null",
                                   "-e",
                                   "trace=unlinkat,renameat2",
                                   "-e",
                                   std::string(kHold),
                                   "-p",
                                   absl::StrCat(daemon)};
  ASSIGN_OR_RETURN(held.strace_,
                   Background::Fork(
                       [&] {
                         LogIfFailed(syscalls::dup2(ends.second, STDERR_FILENO),
                                     "what strace says");
                         LogIfFailed(syscalls::execv(argv[0], argv), "strace");
                         syscalls::_exit(kExitExecFailed);
                       },
                       "strace", SIGKILL));
  ends.second = FileDescriptor();
  // strace says that it is attached after it has stopped the daemon (strace
  // 6.1, src/strace.c:startup_attach), which runs on with its syscalls traced.
  std::string said;
  while (!absl::StrContains(said, "attached")) {
    constexpr size_t kALine = 256;
    std::array<char, kALine> part = {};
    ASSIGN_OR_RETURN(size_t size,
                     BackingRead(held.said_, part.data(), part.size()));
    RET_CHECK_NE(size, 0u) << "strace ended: " << said;
    said.append(part.data(), size);
  }
  ASSIGN_OR_RETURN(held.program_,
                   Background::Fork(
                       [&] {
                         LogIfFailed(removal.Run(dir),
                                     "the answer: the daemon died first");
                       },
                       "removal", SIGKILL));
  constexpr size_t kEvents = 4096;
  std::array<char, kEvents> events = {};
  RETURN_IF_ERROR(BackingRead(watch, events.data(), events.size()).status());
  return held;
}

absl::Status HeldRemoval::Crash(DaemonMount &dcfs) {
  // Killed while it is held, so it never runs on. strace goes before the wait
  // for it: it does not let a process that it delays exit.
  RETURN_IF_ERROR(dcfs.Kill());
  strace_.reset();
  RETURN_IF_ERROR(dcfs.Crash());
  program_.reset();
  return absl::OkStatus();
}

}  // namespace dcfs
