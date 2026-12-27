// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/slow_backing.h"

#include <sys/types.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/proc_file.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/testonly/process.h"

namespace dcfs {
namespace {

constexpr std::string_view kBench = "/test/data/dcfs_bench";
constexpr mode_t kDirectoryMode = 0755;
constexpr std::string_view kTargetStat = "/sys/block/dm-0/stat";

}  // namespace

absl::Status MountSlow(std::string_view device, std::string_view mountpoint,
                       int delay_ms, absl::FunctionRef<absl::Status()> fill) {
  RETURN_IF_ERROR(BackingMkdirat(DirFd::kCwd, mountpoint, kDirectoryMode));
  RETURN_IF_ERROR(BackingMount(std::string(device).c_str(), mountpoint, "ext4",
                               0, nullptr));
  RETURN_IF_ERROR(fill());
  RETURN_IF_ERROR(BackingUmount2(mountpoint, 0));
  ASSIGN_OR_RETURN(ProgramRun made,
                   RunProgram(kBench,
                              std::vector<std::string>{
                                  std::string(kBench), "dm-delay", "slow",
                                  std::string(device), absl::StrCat(delay_ms)},
                              Capture::kStdout));
  if (made.wait_status != 0) {
    return FailedPreconditionErrorBuilder()
           << "dcfs_bench dm-delay: " << DescribeWaitStatus(made.wait_status);
  }
  std::string node(absl::StripAsciiWhitespace(made.output));
  return BackingMount(node.c_str(), mountpoint, "ext4", 0, nullptr);
}

absl::Status UnmountSlow(std::string_view mountpoint) {
  return BackingUmount2(mountpoint, 0);
}

absl::StatusOr<uint64_t> SlowReads() {
  ASSIGN_OR_RETURN(std::string stat, ReadProcFile(kTargetStat));
  // Its first field is the reads completed (Documentation/block/stat.rst).
  std::vector<std::string_view> fields =
      absl::StrSplit(stat, ' ', absl::SkipEmpty());
  uint64_t reads = 0;
  if (fields.empty() || !absl::SimpleAtoi(fields.front(), &reads)) {
    return FailedPreconditionErrorBuilder()
           << kTargetStat << " has no count of reads: " << stat;
  }
  return reads;
}

absl::Status MakeBenchmarkTree(std::string_view directory, int entries,
                               int big) {
  return RunCommand({std::string(kBench), "mktree", std::string(directory),
                     absl::StrCat(entries), absl::StrCat(big)});
}

}  // namespace dcfs
