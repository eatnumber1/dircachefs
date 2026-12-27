// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/program_file.h"

#include <fcntl.h>
#include <sys/inotify.h>
#include <sys/poll.h>

#include <cerrno>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"

namespace dcfs {

absl::Status WaitUntilWritable(std::string_view path) {
  while (true) {
    // Watched before the open, so that a close after the open's refusal is
    // seen. The kernel closes the program's file after it has let writers in
    // (include/linux/fs.h:exe_file_allow_write_access, then fput).
    ASSIGN_OR_RETURN(FileDescriptor closes, syscalls::inotify_init1(0));
    RETURN_IF_ERROR(
        syscalls::inotify_add_watch(closes, path, IN_CLOSE_NOWRITE).status());
    absl::Status opened = syscalls::open(path, O_RDWR).status();
    if (StatusToErrno(opened) != ETXTBSY) return opened;
    constexpr int kNoTimeout = -1;
    RETURN_IF_ERROR(syscalls::poll(closes, POLLIN, kNoTimeout).status());
  }
}

}  // namespace dcfs
