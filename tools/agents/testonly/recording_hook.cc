// SPDX-License-Identifier: MIT
// A git hook for spool_git_test that records that it ran. The test links each
// hook's name (post-merge, reference-transaction) to this program; git runs it
// by that path, so the last part of the name it is run by is the hook's. It
// appends that name and a newline to hooks-ran in the directory it starts in,
// which git makes the root of the working tree ("Before Git invokes a hook,
// it changes its working directory to either $GIT_DIR in a bare repository or
// the root of the working tree in a non-bare repository", githooks(5)).

#include <fcntl.h>

#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"

namespace {

namespace syscalls = dcfs::syscalls;

// rw-r--r--.
constexpr mode_t kFileMode = 0644;

absl::Status Record(std::string_view path) {
  // The part after the last '/': all of it when there is none (npos + 1 is 0).
  std::string line = absl::StrCat(path.substr(path.rfind('/') + 1), "\n");
  ASSIGN_OR_RETURN(dcfs::FileDescriptor fd,
                   syscalls::open("hooks-ran", O_WRONLY | O_CREAT | O_APPEND,
                                  kFileMode));
  RETURN_IF_ERROR(dcfs::backing::Write(fd, line.data(), line.size()).status());
  return fd.Close();
}

}  // namespace

// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char **argv) {
  absl::Status recorded = Record(argc > 0 ? argv[0] : "");
  if (!recorded.ok()) {
    absl::FPrintF(stderr, "recording_hook: %s\n", recorded.ToString());
    return 1;
  }
  return 0;
}
