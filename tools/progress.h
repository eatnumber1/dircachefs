// SPDX-License-Identifier: MIT
#ifndef TOOLS_PROGRESS_H_
#define TOOLS_PROGRESS_H_

#ifdef __cplusplus
#include <ctime>
#include <string>
#include <string_view>

namespace dcfs_tools {

// The line a guest script prints to mark a step of a boot: "PROGRESS <tag>
// <step> <seconds>.<nanoseconds>", the nanoseconds as nine digits, the
// format `date +%s.%N` printed.
std::string ProgressLine(std::string_view tag, std::string_view step,
                         const std::timespec &now);

}  // namespace dcfs_tools

extern "C" {
#endif

// testutil progress <tag> <step>...: prints one ProgressLine per step to
// stdout, stamped with the realtime clock. It takes no argument: it reads
// the command line from /proc/self/cmdline, so no `char *` string crosses
// from testutil.c. Returns the exit status.
int TestutilProgress(void);

#ifdef __cplusplus
}
#endif

#endif  // TOOLS_PROGRESS_H_
