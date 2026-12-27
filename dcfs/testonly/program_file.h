// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TESTONLY_PROGRAM_FILE_H_
#define DCFS_TESTONLY_PROGRAM_FILE_H_

#include <string_view>

#include "absl/status/status.h"

namespace dcfs {

// Waits until the kernel lets the file at `path`, whose program has ended, be
// opened for writing. That can be after waitpid(2) has returned: the file is
// refused to writers (ETXTBSY) until the last user of the program's memory
// lets go of it (kernel/fork.c:__mmput, Linux v6.18), and whoever reads
// /proc/PID/status as the program ends is one (fs/proc/array.c:
// proc_pid_status), as the guest's mem_sampler does ten times a second.
//
// `path` is opened for writing and closed again, so it is the file's path on
// the backing: a wait through dcfs would hide an open that dcfs refuses.
absl::Status WaitUntilWritable(std::string_view path);

}  // namespace dcfs

#endif  // DCFS_TESTONLY_PROGRAM_FILE_H_
